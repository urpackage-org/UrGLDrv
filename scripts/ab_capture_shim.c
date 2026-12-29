/*
 * Sandbox-only LD_PRELOAD capture & frame-pacing shim for head-to-head
 * stock OpenGLDrv vs UrGLDrv visual A/B and benchmark comparisons.
 *
 * Intercepts SDL_GL_SwapWindow (SDL3) without modifying any game binary or
 * renderer:
 *   - AB_TIMING_CSV:  path to write per-frame delta_us CSV
 *   - AB_MEM_CSV:     path to write periodic RSS/VmSize (KB) CSV
 *   - AB_DUMP_DIR:    directory to write frame_NNNN.ppm via glReadPixels(FBO 0)
 *   - AB_DUMP_FRAMES: comma-separated 1-based frame numbers to dump (e.g. "30,60")
 *   - AB_EXIT_FRAME:  1-based frame number after which to send SIGINT for clean exit
 *   - AB_EXIT_MARKER: path to write the frame number before sending SIGINT
 *   - AB_WIDTH / AB_HEIGHT: fallback capture dimensions if viewport query fails
 *
 * UT2004 keeps its log in memory until it exits. The shim writes it out while the
 * game runs, so that the harness can wait for a log line.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef unsigned int GLenum;
typedef int GLint;
typedef int GLsizei;
typedef void (*GlGetIntegervFn)(GLenum, GLint*);
typedef void (*GlBindFramebufferFn)(GLenum, unsigned int);
typedef void (*GlReadBufferFn)(GLenum);
typedef void (*GlPixelStoreiFn)(GLenum, GLint);
typedef void (*GlReadPixelsFn)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
typedef void* (*SdlGlGetProcAddressFn)(const char*);
typedef int (*SdlGlSwapWindowFn)(void*);
typedef int (*SdlGetWindowSizeInPixelsFn)(void*, int*, int*);
typedef void (*FlushLogFn)(void*);

#define GL_VIEWPORT 0x0BA2
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_PACK_ROW_LENGTH 0x0D02
#define GL_PACK_SKIP_ROWS 0x0D03
#define GL_PACK_SKIP_PIXELS 0x0D04
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define GL_READ_BUFFER 0x0C02
#define GL_BACK 0x0405
#define GL_RGB 0x1907
#define GL_UNSIGNED_BYTE 0x1401

static int g_inited = 0;
static SdlGlSwapWindowFn g_real_swap = NULL;
static SdlGlGetProcAddressFn g_get_proc = NULL;
static SdlGetWindowSizeInPixelsFn g_get_win_size = NULL;
static GlGetIntegervFn g_glGetIntegerv = NULL;
static GlBindFramebufferFn g_glBindFramebuffer = NULL;
static GlReadBufferFn g_glReadBuffer = NULL;
static GlPixelStoreiFn g_glPixelStorei = NULL;
static GlReadPixelsFn g_glReadPixels = NULL;
static FlushLogFn g_flush_log = NULL;
static void** g_log = NULL;

static FILE* g_timing_fp = NULL;
static FILE* g_mem_fp = NULL;
static const char* g_dump_dir = NULL;
static int g_dump_frames[64];
static int g_dump_count = 0;
static int g_exit_frame = 0;
static int g_mem_every = 30;
static int g_fallback_w = 1280;
static int g_fallback_h = 720;

static uint64_t g_frame = 0;
static uint64_t g_last_ns = 0;
static uint64_t g_last_flush_ns = 0;
static int g_sent_sigint = 0;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void parse_dump_frames(const char* s) {
    if (!s || !*s) return;
    const char* p = s;
    while (*p && g_dump_count < 64) {
        char* end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p) {
            p++;
            continue;
        }
        if (v > 0) g_dump_frames[g_dump_count++] = (int)v;
        p = end;
        if (*p == ',') p++;
    }
}

static int should_dump(uint64_t frame) {
    for (int i = 0; i < g_dump_count; ++i) {
        if ((uint64_t)g_dump_frames[i] == frame) return 1;
    }
    return 0;
}

static void log_memory(uint64_t frame) {
    if (!g_mem_fp) return;
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return;
    long vmsize = 0, vmrss = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "VmSize:", 7) == 0) {
            sscanf(line + 7, "%ld", &vmsize);
        } else if (strncmp(line, "VmRSS:", 6) == 0) {
            sscanf(line + 6, "%ld", &vmrss);
        }
    }
    fclose(f);
    fprintf(g_mem_fp, "%llu,%ld,%ld\n", (unsigned long long)frame, vmrss, vmsize);
    fflush(g_mem_fp);
}

static void init_shim(void) {
    if (g_inited) return;
    g_inited = 1;
    g_real_swap = (SdlGlSwapWindowFn)dlvsym(RTLD_NEXT, "SDL_GL_SwapWindow", "SDL3_0.0.0");
    if (!g_real_swap) g_real_swap = (SdlGlSwapWindowFn)dlsym(RTLD_NEXT, "SDL_GL_SwapWindow");
    g_get_proc = (SdlGlGetProcAddressFn)dlvsym(RTLD_NEXT, "SDL_GL_GetProcAddress", "SDL3_0.0.0");
    if (!g_get_proc) g_get_proc = (SdlGlGetProcAddressFn)dlsym(RTLD_NEXT, "SDL_GL_GetProcAddress");
    g_get_win_size = (SdlGetWindowSizeInPixelsFn)dlvsym(RTLD_NEXT, "SDL_GetWindowSizeInPixels", "SDL3_0.0.0");
    if (!g_get_win_size) g_get_win_size = (SdlGetWindowSizeInPixelsFn)dlsym(RTLD_NEXT, "SDL_GetWindowSizeInPixels");

    g_flush_log = (FlushLogFn)dlsym(RTLD_DEFAULT, "_Z11appFlushLogP13FOutputDevice");
    g_log = (void**)dlsym(RTLD_DEFAULT, "GLog");

    const char* timing_path = getenv("AB_TIMING_CSV");
    if (timing_path && *timing_path) {
        g_timing_fp = fopen(timing_path, "w");
        if (g_timing_fp) fprintf(g_timing_fp, "frame,dt_us\n");
    }
    const char* mem_path = getenv("AB_MEM_CSV");
    if (mem_path && *mem_path) {
        g_mem_fp = fopen(mem_path, "w");
        if (g_mem_fp) fprintf(g_mem_fp, "frame,rss_kb,vmsize_kb\n");
    }
    g_dump_dir = getenv("AB_DUMP_DIR");
    parse_dump_frames(getenv("AB_DUMP_FRAMES"));
    const char* exit_s = getenv("AB_EXIT_FRAME");
    if (exit_s && *exit_s) g_exit_frame = atoi(exit_s);
    const char* mem_s = getenv("AB_MEM_EVERY");
    if (mem_s && *mem_s) {
        int v = atoi(mem_s);
        if (v > 0) g_mem_every = v;
    }
    const char* w_s = getenv("AB_WIDTH");
    if (w_s && *w_s) {
        int v = atoi(w_s);
        if (v > 0) g_fallback_w = v;
    }
    const char* h_s = getenv("AB_HEIGHT");
    if (h_s && *h_s) {
        int v = atoi(h_s);
        if (v > 0) g_fallback_h = v;
    }
}

static void resolve_gl(void) {
    if (g_glReadPixels) return;
    if (g_get_proc) {
        g_glGetIntegerv = (GlGetIntegervFn)g_get_proc("glGetIntegerv");
        g_glBindFramebuffer = (GlBindFramebufferFn)g_get_proc("glBindFramebuffer");
        g_glReadBuffer = (GlReadBufferFn)g_get_proc("glReadBuffer");
        g_glPixelStorei = (GlPixelStoreiFn)g_get_proc("glPixelStorei");
        g_glReadPixels = (GlReadPixelsFn)g_get_proc("glReadPixels");
    }
    if (!g_glReadPixels) {
        g_glGetIntegerv = (GlGetIntegervFn)dlsym(RTLD_DEFAULT, "glGetIntegerv");
        g_glBindFramebuffer = (GlBindFramebufferFn)dlsym(RTLD_DEFAULT, "glBindFramebuffer");
        g_glReadBuffer = (GlReadBufferFn)dlsym(RTLD_DEFAULT, "glReadBuffer");
        g_glPixelStorei = (GlPixelStoreiFn)dlsym(RTLD_DEFAULT, "glPixelStorei");
        g_glReadPixels = (GlReadPixelsFn)dlsym(RTLD_DEFAULT, "glReadPixels");
    }
}

static void dump_frame(void* window, uint64_t frame) {
    if (!g_dump_dir || !*g_dump_dir) return;
    resolve_gl();
    if (!g_glReadPixels || !g_glGetIntegerv) return;

    int w = g_fallback_w;
    int h = g_fallback_h;
    if (g_get_win_size && window) {
        int ww = 0, hh = 0;
        if (g_get_win_size(window, &ww, &hh) && ww > 0 && hh > 0) {
            w = ww;
            h = hh;
        }
    }
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return;

    GLint prev_read_fbo = 0;
    GLint prev_read_buf = GL_BACK;
    GLint prev_align = 4, prev_rowlen = 0, prev_skip_rows = 0, prev_skip_pix = 0;
    if (g_glBindFramebuffer) g_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read_fbo);
    g_glGetIntegerv(GL_READ_BUFFER, &prev_read_buf);
    g_glGetIntegerv(GL_PACK_ALIGNMENT, &prev_align);
    g_glGetIntegerv(GL_PACK_ROW_LENGTH, &prev_rowlen);
    g_glGetIntegerv(GL_PACK_SKIP_ROWS, &prev_skip_rows);
    g_glGetIntegerv(GL_PACK_SKIP_PIXELS, &prev_skip_pix);

    if (g_glBindFramebuffer && prev_read_fbo != 0) g_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    if (g_glReadBuffer) g_glReadBuffer(GL_BACK);
    if (g_glPixelStorei) {
        g_glPixelStorei(GL_PACK_ALIGNMENT, 1);
        g_glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        g_glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        g_glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    }

    size_t row_bytes = (size_t)w * 3;
    unsigned char* buf = (unsigned char*)malloc(row_bytes * (size_t)h);
    if (buf) {
        g_glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, buf);
        char path[1024];
        snprintf(path, sizeof(path), "%s/frame_%04llu.ppm", g_dump_dir, (unsigned long long)frame);
        FILE* f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y) {
                fwrite(buf + (size_t)y * row_bytes, 1, row_bytes, f);
            }
            fclose(f);
        }
        free(buf);
    }

    if (g_glPixelStorei) {
        g_glPixelStorei(GL_PACK_ALIGNMENT, prev_align);
        g_glPixelStorei(GL_PACK_ROW_LENGTH, prev_rowlen);
        g_glPixelStorei(GL_PACK_SKIP_ROWS, prev_skip_rows);
        g_glPixelStorei(GL_PACK_SKIP_PIXELS, prev_skip_pix);
    }
    if (g_glBindFramebuffer && prev_read_fbo != 0) {
        g_glBindFramebuffer(GL_READ_FRAMEBUFFER, (unsigned int)prev_read_fbo);
    }
    if (g_glReadBuffer && prev_read_buf != GL_BACK) {
        g_glReadBuffer((GLenum)prev_read_buf);
    }
}

int SDL_GL_SwapWindow(void* window) {
    init_shim();
    g_frame++;

    if (should_dump(g_frame)) {
        dump_frame(window, g_frame);
    }

    int rc = g_real_swap ? g_real_swap(window) : 0;

    uint64_t t = now_ns();
    if (g_last_ns != 0 && g_timing_fp) {
        uint64_t dt_us = (t - g_last_ns) / 1000ULL;
        fprintf(g_timing_fp, "%llu,%llu\n", (unsigned long long)g_frame, (unsigned long long)dt_us);
    }
    g_last_ns = t;

    if (g_flush_log && g_log && *g_log && t - g_last_flush_ns >= 100000000ULL) {
        g_flush_log(*g_log);
        g_last_flush_ns = t;
    }

    if (g_mem_fp && (g_frame == 1 || (g_frame % (uint64_t)g_mem_every) == 0)) {
        log_memory(g_frame);
    }

    if (g_exit_frame > 0 && g_frame >= (uint64_t)g_exit_frame && !g_sent_sigint) {
        g_sent_sigint = 1;
        if (g_timing_fp) fflush(g_timing_fp);
        if (g_mem_fp) fflush(g_mem_fp);
        const char* marker = getenv("AB_EXIT_MARKER");
        if (marker && *marker) {
            FILE* f = fopen(marker, "w");
            if (f) {
                fprintf(f, "%llu\n", (unsigned long long)g_frame);
                fclose(f);
            }
        }
        raise(SIGINT);
    }
    return rc;
}
