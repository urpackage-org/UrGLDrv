// The last step of a frame on Linux: the finished picture stretched over a window of another size,
// and the brightness curve of the game this copy of the shared code is built for. Needs EGL and
// GL 4.3. The expected pixels are computed here and not taken from the renderer.
#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../src/gl/gl_backend.h"

using namespace urgl;

namespace {

int g_failures = 0;
std::string g_bad; // log lines that name an error
GLApi gl;

#define CHECK(x, ...)                                                       \
    do {                                                                    \
        if (!(x)) {                                                         \
            std::fprintf(stderr, "FAIL line %d: %s: ", __LINE__, #x);       \
            std::fprintf(stderr, __VA_ARGS__);                              \
            std::fputc('\n', stderr);                                       \
            ++g_failures;                                                   \
        }                                                                   \
    } while (0)

void CaptureLog(const char* line) {
    for (const char* word : {"GL debug", "GL error", "failed", "incomplete", "unavailable"}) {
        if (std::strstr(line, word)) g_bad += std::string(line) + "\n";
    }
}

// --- EGL ---------------------------------------------------------------------
using EGLint = std::int32_t;
void* (*g_getProc)(const char*) = nullptr;
void *g_display = nullptr, *g_config = nullptr, *g_context = nullptr, *g_surface = nullptr;
EGLint g_surfaceW = 0, g_surfaceH = 0;

template <typename Fn>
Fn Egl(const char* name) {
#if !defined(URGL_TEST_LINK_EGL)
    static void* lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL); // stays loaded
    (void)lib;
#endif
    return reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, name));
}

bool OpenDisplay() {
    g_getProc = Egl<void* (*)(const char*)>("eglGetProcAddress");
    if (!g_getProc) return false;
    using Platform = void* (*)(unsigned, void*, const EGLint*);
    const auto platform = reinterpret_cast<Platform>(g_getProc("eglGetPlatformDisplayEXT"));
    if (!platform) return false;
    if (const char* node = std::getenv("URGL_TEST_RENDER_NODE")) {
        const auto query = reinterpret_cast<unsigned (*)(EGLint, void**, EGLint*)>(
            g_getProc("eglQueryDevicesEXT"));
        const auto name = reinterpret_cast<const char* (*)(void*, EGLint)>(
            g_getProc("eglQueryDeviceStringEXT"));
        void* devices[64]{};
        EGLint count = 0;
        if (query && name && query(64, devices, &count)) {
            for (EGLint i = 0; i < count; ++i) {
                const char* path = name(devices[i], 0x3377);
                if (path && !std::strcmp(path, node)) g_display = platform(0x313F, devices[i], nullptr);
            }
        }
    } else {
        g_display = platform(0x31DD, nullptr, nullptr); // surfaceless
    }
    const EGLint config[] = {0x3033, 1, 0x3040, 8, 0x3024, 8, 0x3023, 8, 0x3022, 8,
                             0x3021, 8, 0x3025, 24, 0x3026, 8, 0x3038};
    const EGLint context[] = {0x3098, 4, 0x30FB, 3, 0x30FD, 1, 0x3038};
    EGLint count = 0;
    if (!g_display ||
        !Egl<unsigned (*)(void*, EGLint*, EGLint*)>("eglInitialize")(g_display, nullptr, nullptr) ||
        !Egl<unsigned (*)(unsigned)>("eglBindAPI")(0x30A2) ||
        !Egl<unsigned (*)(void*, const EGLint*, void**, EGLint, EGLint*)>("eglChooseConfig")(
            g_display, config, &g_config, 1, &count) || count < 1) {
        return false;
    }
    g_context = Egl<void* (*)(void*, void*, void*, const EGLint*)>("eglCreateContext")(
        g_display, g_config, nullptr, context);
    return g_context != nullptr;
}

// Framebuffer 0 of this size, like a window.
bool Window(int w, int h) {
    const auto current = Egl<unsigned (*)(void*, void*, void*, void*)>("eglMakeCurrent");
    const EGLint size[] = {0x3057, w, 0x3056, h, 0x3038};
    void* next = Egl<void* (*)(void*, void*, const EGLint*)>("eglCreatePbufferSurface")(
        g_display, g_config, size);
    if (!next || !current(g_display, next, next, g_context)) return false;
    if (g_surface) Egl<unsigned (*)(void*, void*)>("eglDestroySurface")(g_display, g_surface);
    g_surface = next;
    g_surfaceW = w;
    g_surfaceH = h;
    return true;
}

void CloseDisplay() {
    using Destroy = unsigned (*)(void*, void*);
    Egl<unsigned (*)(void*, void*, void*, void*)>("eglMakeCurrent")(g_display, nullptr, nullptr, nullptr);
    Egl<Destroy>("eglDestroyContext")(g_display, g_context);
    Egl<Destroy>("eglDestroySurface")(g_display, g_surface);
    Egl<unsigned (*)(void*)>("eglTerminate")(g_display);
    Egl<unsigned (*)()>("eglReleaseThread")();
}

// --- The calls that fill framebuffer 0 ---------------------------------------
struct Blit {
    GLint dstX, dstY, dstW, dstH;
    GLenum filter;
    bool scissor, allColours;
};
std::vector<Blit> g_blits;
decltype(GLApi::BlitFramebuffer) g_realBlit = nullptr;

void RecordingBlit(GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h,
                   GLbitfield mask, GLenum filter) {
    GLint target = -1;
    gl.GetIntegerv(0x8CA6, &target); // GL_DRAW_FRAMEBUFFER_BINDING
    if (target == 0) {
        GLint scissor = 0, colour[4]{};
        gl.GetIntegerv(0x0C11, &scissor); // GL_SCISSOR_TEST
        gl.GetIntegerv(0x0C23, colour);   // GL_COLOR_WRITEMASK
        g_blits.push_back({e, f, g, h, filter, scissor != 0,
                           colour[0] && colour[1] && colour[2] && colour[3]});
    }
    g_realBlit(a, b, c, d, e, f, g, h, mask, filter);
}

void* GetGL(const char* name) {
    void* fn = g_getProc(name);
    if (std::strcmp(name, "glBlitFramebuffer")) return fn;
    g_realBlit = reinterpret_cast<decltype(g_realBlit)>(fn);
    return reinterpret_cast<void*>(&RecordingBlit);
}

// --- Pictures ----------------------------------------------------------------
constexpr int kW = 64, kH = 48, kBlock = 8;

struct Image {
    int w = 0, h = 0;
    std::vector<std::uint8_t> bgra;
    const std::uint8_t* At(int x, int y) const { return &bgra[static_cast<std::size_t>(y * w + x) * 4]; }
};

// Blocks of stock's own colours and grey steps; no two neighbours are alike.
void Colour(int bx, int by, int out[3]) {
    const int i = by * (kW / kBlock) + bx;
    out[0] = (i * 53 + 17) % 256;
    out[1] = (i * 29 + 90) % 256;
    out[2] = (i * 97 + 5) % 256;
}

void OtherColour(int bx, int by, int out[3]) {
    Colour(bx, by, out);
    for (int c = 0; c < 3; ++c) out[c] = (out[c] + 128) % 256;
}

void Draw(UrGLBackend& b, void (*colour)(int, int, int*) = &Colour) {
    b.BeginFrame(kW, kH);
    b.Clear(true, 0, 0, 0, 1, true, 1.0f, true, 0);
    for (int y = 0; y < kH; y += kBlock) {
        for (int x = 0; x < kW; x += kBlock) {
            int c[3];
            colour(x / kBlock, y / kBlock, c);
            b.SetViewport(x, y, kBlock, kBlock);
            b.Clear(true, static_cast<float>(c[0]) / 255.0f, static_cast<float>(c[1]) / 255.0f,
                    static_cast<float>(c[2]) / 255.0f, 1.0f, false, 1.0f, false, 0);
        }
    }
    b.SetViewport(0, 0, kW, kH);
}

Image Saved(UrGLBackend& b) { // what SHOT stores, here with the lowest row first like GL
    Image i{kW, kH, std::vector<std::uint8_t>(kW * kH * 4)};
    b.ReadPixels(kW, kH, i.bgra.data(), true);
    return i;
}

Image OnScreen() {
    Image i{g_surfaceW, g_surfaceH,
            std::vector<std::uint8_t>(static_cast<std::size_t>(g_surfaceW * g_surfaceH) * 4)};
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.ReadPixels(0, 0, i.w, i.h, GL_BGRA, GL_UNSIGNED_BYTE, i.bgra.data());
    return i;
}

Image Stretched(const Image& src, int w, int h, bool smooth) {
    Image out{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w * h) * 4)};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double u = (x + 0.5) * src.w / w, v = (y + 0.5) * src.h / h;
            for (int c = 0; c < 4; ++c) {
                double value;
                if (smooth) {
                    const int x0 = static_cast<int>(std::floor(u - 0.5)), y0 = static_cast<int>(std::floor(v - 0.5));
                    const double fx = u - 0.5 - x0, fy = v - 0.5 - y0;
                    const auto at = [&](int px, int py) {
                        return static_cast<double>(src.At(std::clamp(px, 0, src.w - 1),
                                                          std::clamp(py, 0, src.h - 1))[c]);
                    };
                    value = (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) +
                            (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
                } else {
                    value = src.At(static_cast<int>(u), static_cast<int>(v))[c];
                }
                out.bgra[static_cast<std::size_t>(y * w + x) * 4 + static_cast<std::size_t>(c)] =
                    static_cast<std::uint8_t>(value + 0.5);
            }
        }
    }
    return out;
}

int Worst(const Image& a, const Image& b) { // alpha of a window means nothing
    if (a.w != b.w || a.h != b.h) return 999;
    int worst = 0;
    for (std::size_t i = 0; i < a.bgra.size(); ++i) {
        if (i % 4 != 3) worst = std::max(worst, std::abs(int(a.bgra[i]) - int(b.bgra[i])));
    }
    return worst;
}

void Settings(UrGLBackend& b, bool effects, bool graded) {
    b.SetBloom(effects, 0.8f, 0.5f);
    if (graded) b.SetColorCorrection(0.8f, 0.5f, 1.1f);
    else b.SetColorCorrection(0.5f, 0.5f, 1.0f);
}

void TestStretch(UrGLBackend& b) {
    // Sizes at which no sample falls exactly between two blocks. Cards may round that either way.
    const int windows[][2] = {{192, 144}, {104, 90}, {200, 50}, {40, 30}, {24, 100}, {64, 46}};
    for (int mode = 0; mode < 4; ++mode) {
        const bool effects = (mode & 1) != 0, graded = (mode & 2) != 0;
        Settings(b, effects, graded);
        // Without a size and with the picture's own size: the same calls, the same bytes.
        CHECK(Window(kW, kH), "window");
        b.SetWindowSize(0, 0, true);
        Draw(b);
        g_blits.clear();
        b.EndFrame();
        const std::size_t calls = g_blits.size();
        const Image before = OnScreen(), plain = Saved(b);
        b.SetWindowSize(kW, kH, true);
        Draw(b);
        g_blits.clear();
        b.EndFrame();
        CHECK(g_blits.size() == calls && Worst(OnScreen(), before) == 0, "mode %d", mode);
        CHECK(Saved(b).bgra == plain.bgra && Worst(plain, before) == 0, "mode %d", mode);
        for (const auto& size : windows) {
            for (const bool smooth : {false, true}) {
                // Another picture first, without effects, so that nothing old can pass for the right one.
                Settings(b, false, false);
                CHECK(Window(kW, kH), "window");
                b.SetWindowSize(0, 0, smooth);
                Draw(b, &OtherColour);
                b.EndFrame();
                Settings(b, effects, graded);
                CHECK(Window(size[0], size[1]), "window");
                const Image want = Stretched(plain, size[0], size[1], smooth);
                for (int frame = 0; frame < 2; ++frame) {
                    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
                    gl.Disable(GL_SCISSOR_TEST);
                    gl.ClearColor(1, 0, 1, 1);
                    gl.Clear(GL_COLOR_BUFFER_BIT);
                    b.SetWindowSize(size[0], size[1], smooth); // before BeginFrame, like DeviceLock
                    Draw(b);
                    gl.ColorMask(0, 1, 0, 1); // as a last draw may leave it
                    b.SetWindowSize(size[0], size[1], smooth); // and at EndFrame for mid-frame resizes
                    g_blits.clear();
                    b.EndFrame();
                    CHECK(!g_blits.empty() && g_blits.back().dstX == 0 && g_blits.back().dstY == 0 &&
                              g_blits.back().dstW == size[0] && g_blits.back().dstH == size[1] &&
                              g_blits.back().filter == (smooth ? GL_LINEAR : GL_NEAREST) &&
                              !g_blits.back().scissor && g_blits.back().allColours,
                          "mode %d, %dx%d: last copy into the window", mode, size[0], size[1]);
                    // Cards place the samples of a smooth blit in steps of 1/256 of a pixel.
                    const int worst = Worst(want, OnScreen());
                    CHECK(worst <= (smooth ? 3 : 0), "mode %d, frame %d, %dx%d, smooth %d: %d away",
                          mode, frame, size[0], size[1], smooth, worst);
                }
                CHECK(Saved(b).bgra == plain.bgra, "mode %d, %dx%d: saved picture changed", mode,
                      size[0], size[1]);
            }
        }
    }
    // Odd and 1x1 windows: verify smooth stretch and clean saved readback (nearest center falls on a block seam).
    Settings(b, false, false);
    CHECK(Window(kW, kH), "window");
    b.SetWindowSize(0, 0, true);
    Draw(b);
    b.EndFrame();
    const Image plainOdd = Saved(b);
    const int oddWindows[][2] = {{65, 47}, {1, 1}};
    for (const auto& size : oddWindows) {
        CHECK(Window(size[0], size[1]), "window %dx%d", size[0], size[1]);
        b.SetWindowSize(size[0], size[1], true);
        Draw(b);
        g_blits.clear();
        b.EndFrame();
        CHECK(!g_blits.empty() && g_blits.back().dstW == size[0] && g_blits.back().dstH == size[1] &&
                  g_blits.back().filter == GL_LINEAR,
              "odd %dx%d blit", size[0], size[1]);
        const int worst = Worst(Stretched(plainOdd, size[0], size[1], true), OnScreen());
        CHECK(worst <= 3, "odd %dx%d smooth: %d away", size[0], size[1], worst);
        CHECK(Saved(b).bgra == plainOdd.bgra, "odd %dx%d saved picture changed", size[0], size[1]);
    }
    b.SetWindowSize(0, 0, true);
    CHECK(Window(kW, kH), "window");
}

// A frame without a clear, like some loading screens, goes on with the last picture.
void TestPartialFrame(UrGLBackend& b) {
    for (const bool graded : {false, true}) {
        Settings(b, false, graded);
        CHECK(Window(192, 144), "window");
        b.SetWindowSize(192, 144, false);
        for (int frame = 0; frame < 2; ++frame) {
            Draw(b);
            b.EndFrame();
        }
        Image want = Saved(b);
        b.BeginFrame(kW, kH);
        b.SetViewport(0, kH - kBlock, kBlock, kBlock); // the lowest row comes first in want
        b.Clear(true, 0, 0, 0, 1, false, 1.0f, false, 0);
        b.SetViewport(0, 0, kW, kH);
        b.EndFrame();
        const Image got = Saved(b);
        for (int y = 0; y < kBlock; ++y) {
            for (int x = 0; x < kBlock; ++x) {
                std::copy_n(got.At(0, 0), 4, &want.bgra[static_cast<std::size_t>(y * kW + x) * 4]);
            }
        }
        CHECK(Worst(want, got) == 0 && Worst(Stretched(want, 192, 144, false), OnScreen()) == 0,
              "graded %d", graded);
        CHECK(graded || (got.bgra[0] == 0 && got.bgra[1] == 0 && got.bgra[2] == 0), "black block");
    }
    b.SetWindowSize(0, 0, true);
    CHECK(Window(kW, kH), "window");
}

#if defined(URGL_UT99_469)
// Left: the untouched colour. Right: the same pixels in pictures of the game's own renderer on Linux at
// Brightness 0.1, 0.3, 0.5, 0.7 and 1.0 (GammaOffset 0.1, medians of 49 and more pixels).
constexpr float kLevels[5] = {0.1f, 0.3f, 0.5f, 0.7f, 1.0f};
constexpr int kStock[15][6][3] = {
    {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}},
    {{14, 9, 5}, {4, 3, 2}, {11, 8, 4}, {18, 12, 7}, {24, 16, 10}, {33, 22, 13}},
    {{26, 18, 10}, {7, 5, 3}, {20, 14, 8}, {32, 23, 13}, {42, 30, 18}, {57, 41, 24}},
    {{38, 38, 31}, {10, 10, 9}, {28, 28, 24}, {45, 45, 37}, {59, 59, 49}, {79, 79, 65}},
    {{50, 49, 40}, {13, 13, 11}, {36, 36, 30}, {58, 57, 47}, {75, 73, 61}, {99, 97, 81}},
    {{64, 56, 49}, {17, 15, 13}, {46, 40, 36}, {73, 64, 57}, {92, 81, 72}, {121, 107, 95}},
    {{76, 66, 58}, {20, 17, 15}, {53, 47, 42}, {85, 75, 66}, {106, 94, 83}, {138, 121, 108}},
    {{91, 73, 60}, {23, 19, 16}, {63, 51, 43}, {100, 82, 68}, {123, 100, 84}, {157, 128, 108}},
    {{103, 84, 68}, {26, 21, 18}, {70, 58, 48}, {112, 93, 77}, {136, 113, 93}, {171, 142, 117}},
    {{115, 93, 76}, {29, 24, 20}, {78, 64, 53}, {124, 102, 85}, {148, 122, 102}, {184, 151, 126}},
    {{128, 101, 84}, {32, 25, 22}, {86, 69, 58}, {136, 110, 93}, {161, 130, 110}, {197, 159, 134}},
    {{146, 117, 96}, {36, 29, 24}, {96, 79, 66}, {153, 125, 105}, {177, 145, 121}, {212, 174, 145}},
    {{171, 137, 113}, {41, 34, 28}, {111, 91, 77}, {177, 145, 122}, {198, 162, 136}, {229, 188, 158}},
    {{183, 148, 121}, {44, 36, 30}, {118, 98, 81}, {189, 155, 130}, {208, 171, 143}, {236, 195, 162}},
    {{0, 0, 255}, {0, 0, 59}, {0, 0, 160}, {0, 0, 255}, {0, 0, 255}, {0, 0, 255}}};

void StockColour(int bx, int by, int out[3]) {
    const int i = by * (kW / kBlock) + bx;
    for (int c = 0; c < 3; ++c) {
        constexpr int kStep[3] = {8, 3, 5}; // each channel is the strongest in every third colour
        out[c] = i < 15 ? kStock[i][0][c] : std::min(255, (i - 15) * kStep[(c + i) % 3]);
    }
}

int Formula(const int in[3], int channel, double brightness) {
    const double w = 2 * brightness, m = std::max({in[0], in[1], in[2]}) / 255.0;
    double x = in[channel] / 255.0;
    x = w > 1 ? std::min(x * (1 + (1 - m) * (w - 1)), 1.0) : x * w;
    return static_cast<int>(std::pow(x, 1 / 1.1) * 255 + 0.5);
}

void TestCurve(UrGLBackend& b) {
    CHECK(std::fabs(kUt99GammaOffset - 0.1f) < 1e-6f, "%f", static_cast<double>(kUt99GammaOffset));
    for (int level = 0; level < 5; ++level) {
        Image pictures[2];
        for (const bool effects : {false, true}) {
            b.SetBloom(effects, 0.8f, 0.5f);
            b.SetColorCorrection(kLevels[level], 0.5f, 1.0f + kUt99GammaOffset);
            Draw(b, &StockColour);
            b.EndFrame();
            const Image got = pictures[effects] = Saved(b);
            CHECK(Worst(got, OnScreen()) == 0, "window and saved picture");
            for (int i = 0; i < (kW / kBlock) * (kH / kBlock); ++i) {
                const int x = i % (kW / kBlock), y = i / (kW / kBlock);
                int in[3];
                StockColour(x, y, in);
                const std::uint8_t* p = got.At(x * kBlock + 4, kH - 1 - (y * kBlock + 4));
                for (int c = 0; c < 3; ++c) {
                    const double brightness = static_cast<double>(kLevels[level]);
                    CHECK(std::abs(p[2 - c] - Formula(in, c, brightness)) <= 1,
                          "brightness %.1f, colour %d,%d,%d, channel %d: %d, formula %d", brightness,
                          in[0], in[1], in[2], c, p[2 - c], Formula(in, c, brightness));
                    if (i < 15) {
                        CHECK(std::abs(p[2 - c] - kStock[i][level + 1][c]) <= 2,
                              "brightness %.1f, colour %d,%d,%d, channel %d: %d, stock %d", brightness,
                              in[0], in[1], in[2], c, p[2 - c], kStock[i][level + 1][c]);
                    }
                }
            }
        }
        CHECK(Worst(pictures[0], pictures[1]) == 0, "effects change the brightness");
    }
    // Extreme/negative brightness must stay clamped and finite (zero NaN/ACO corruption).
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetColorCorrection(-0.5f, 0.5f, 1.0f + kUt99GammaOffset);
    Draw(b, &StockColour);
    b.EndFrame();
    const Image neg = Saved(b);
    for (int i = 0; i < (kW / kBlock) * (kH / kBlock); ++i) {
        const int x = i % (kW / kBlock), y = i / (kW / kBlock);
        const std::uint8_t* p = neg.At(x * kBlock + 4, kH - 1 - (y * kBlock + 4));
        CHECK(p[0] == 0 && p[1] == 0 && p[2] == 0, "negative brightness not black: %d,%d,%d", p[2], p[1], p[0]);
    }
    b.SetColorCorrection(1e38f, 0.5f, 1.0f + kUt99GammaOffset);
    Draw(b, &StockColour);
    b.EndFrame();
    const Image huge = Saved(b);
    for (int i = 0; i < (kW / kBlock) * (kH / kBlock); ++i) {
        const int x = i % (kW / kBlock), y = i / (kW / kBlock);
        int in[3];
        StockColour(x, y, in);
        const std::uint8_t* p = huge.At(x * kBlock + 4, kH - 1 - (y * kBlock + 4));
        for (int c = 0; c < 3; ++c) {
            CHECK(std::abs(p[2 - c] - Formula(in, c, 1.5)) <= 1,
                  "huge brightness colour %d,%d,%d ch %d: %d, formula %d", in[0], in[1], in[2], c,
                  p[2 - c], Formula(in, c, 1.5));
        }
    }
}
#endif

} // namespace

int main() {
    for (const char* v : {"URGL_BLOOM", "URGL_TONE_MAP", "URGL_FXAA", "URGL_SHARPEN", "URGL_MSAA",
                          "URGL_GTAO", "URGL_SSR", "URGL_SOFT_PARTICLES", "URGL_AMBIENT_IBL",
                          "URGL_SPECULAR_AA", "URGL_SKIN_SCATTER", "URGL_BICUBIC_LIGHTMAPS"}) {
        unsetenv(v);
    }
    const char* require = std::getenv("URGL_REQUIRE_GL_TEST");
    if (!OpenDisplay() || !Window(kW, kH)) {
        const bool required = std::getenv("URGL_TEST_RENDER_NODE") || (require && *require == '1');
        std::fprintf(stderr, "%s: headless GL 4.3 unavailable\n", required ? "ERROR" : "SKIP");
        return required ? 1 : 77;
    }
    {
        UrGLBackend b(&CaptureLog);
        if (LoadGL(gl, &GetGL) || !b.Init(&GetGL)) {
            std::fprintf(stderr, "ERROR: backend Init failed\n");
            return 1;
        }
        std::printf("GL_RENDERER %s\n", reinterpret_cast<const char*>(gl.GetString(GL_RENDERER)));
        TestStretch(b);
        TestPartialFrame(b);
#if defined(URGL_UT99_469)
        TestCurve(b);
#endif
        CHECK(gl.GetError() == 0, "GL error");
        CHECK(g_bad.empty(), "%s", g_bad.c_str());
        b.Shutdown();
    }
    CloseDisplay();
    if (g_failures) std::fprintf(stderr, "%d checks failed\n", g_failures);
    else std::printf("PASS: present\n");
    return g_failures ? 1 : 0;
}
