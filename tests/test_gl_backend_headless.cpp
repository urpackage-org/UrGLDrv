// Headless golden-pixel tests for UrGLBackend on an offscreen EGL OpenGL 4.5 Core context.
// No EGL/GL headers needed. CMake links EGL when available. Other builds load it at runtime.
// Link with gl_loader.cpp, gl_shaders.cpp, gl_backend.cpp, urgl_config.cpp and -ldl.
// Without a usable context the test prints SKIP and returns 77, which CTest reports as skipped.
// With URGL_REQUIRE_GL_TEST=1 or URGL_TEST_RENDER_NODE=/dev/dri/renderD... it fails instead.

#include <dlfcn.h>

#include <chrono>
#include <cmath>
#include <compare>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../src/gl/gl_backend.h"
#include "fake_gl.h"

using namespace urgl;

namespace {

// --- Minimal EGL -----------------------------------------------------------------------

using EGLint = std::int32_t;
using EGLBoolean = unsigned int;
using EGLenum = unsigned int;

constexpr EGLint kEglNone = 0x3038, kEglSurfaceType = 0x3033, kEglPbufferBit = 0x0001,
                 kEglRenderableType = 0x3040, kEglOpenGLBit = 0x0008, kEglRedSize = 0x3024,
                 kEglGreenSize = 0x3023, kEglBlueSize = 0x3022, kEglAlphaSize = 0x3021,
                 kEglDepthSize = 0x3025, kEglStencilSize = 0x3026, kEglWidth = 0x3057,
                 kEglHeight = 0x3056, kEglContextMajor = 0x3098, kEglContextMinor = 0x30FB,
                 kEglContextProfileMask = 0x30FD, kEglContextCoreBit = 0x0001,
                 kEglContextDebug = 0x31B0;
constexpr EGLenum kEglOpenGLApi = 0x30A2, kEglPlatformSurfacelessMesa = 0x31DD;

using EglProc = void (*)();
#if defined(URGL_TEST_LINK_EGL)
extern "C" EglProc eglGetProcAddress(const char*);
#endif

struct EglApi {
    EglProc (*GetProcAddress)(const char*) = nullptr;
    void* (*GetDisplay)(void*) = nullptr;
    EGLBoolean (*Initialize)(void*, EGLint*, EGLint*) = nullptr;
    EGLBoolean (*Terminate)(void*) = nullptr;
    EGLBoolean (*BindAPI)(EGLenum) = nullptr;
    EGLBoolean (*ChooseConfig)(void*, const EGLint*, void**, EGLint, EGLint*) = nullptr;
    void* (*CreatePbufferSurface)(void*, void*, const EGLint*) = nullptr;
    void* (*CreateContext)(void*, void*, void*, const EGLint*) = nullptr;
    EGLBoolean (*MakeCurrent)(void*, void*, void*, void*) = nullptr;
    EGLBoolean (*DestroyContext)(void*, void*) = nullptr;
    EGLBoolean (*DestroySurface)(void*, void*) = nullptr;
    EGLBoolean (*ReleaseThread)() = nullptr;
};

EglApi egl;
void* g_eglLib = nullptr;
void* g_glLib = nullptr;
void* g_display = nullptr;
void* g_surface = nullptr;
void* g_context = nullptr;
bool g_debugContext = false;

template <typename Fn>
bool Sym(Fn& out, const char* name) {
    out = reinterpret_cast<Fn>(dlsym(g_eglLib ? g_eglLib : RTLD_DEFAULT, name));
    return out != nullptr;
}

// Every full-screen pass is one glDrawArrays.
void (*g_drawArrays)(GLenum, GLint, GLsizei) = nullptr;
int g_drawArraysCalls = 0;

void CountingDrawArrays(GLenum mode, GLint first, GLsizei count) {
    ++g_drawArraysCalls;
    g_drawArrays(mode, first, count);
}

void* GetGLProc(const char* name) {
    void* fn = reinterpret_cast<void*>(egl.GetProcAddress(name));
    if (!fn && g_glLib) fn = dlsym(g_glLib, name);
    if (!fn || std::strcmp(name, "glDrawArrays") != 0) return fn;
    g_drawArrays = reinterpret_cast<decltype(g_drawArrays)>(fn);
    return reinterpret_cast<void*>(&CountingDrawArrays);
}

void DestroyContext() {
    if (!g_display) return;
    egl.MakeCurrent(g_display, nullptr, nullptr, nullptr);
    if (g_context) egl.DestroyContext(g_display, g_context);
    if (g_surface) egl.DestroySurface(g_display, g_surface);
    egl.Terminate(g_display);
    egl.ReleaseThread();
    g_display = g_surface = g_context = nullptr;
}

void CloseLibraries() {
    DestroyContext();
    if (g_glLib) {
        dlclose(g_glLib);
        g_glLib = nullptr;
    }
    if (g_eglLib) {
        dlclose(g_eglLib);
        g_eglLib = nullptr;
    }
}

bool TryDisplay(void* display) {
    if (!display) return false;
    EGLint major = 0, minor = 0;
    if (!egl.Initialize(display, &major, &minor)) return false;
    g_display = display;

    const EGLint configAttribs[] = {kEglSurfaceType, kEglPbufferBit,
                                    kEglRenderableType, kEglOpenGLBit,
                                    kEglRedSize, 8, kEglGreenSize, 8,
                                    kEglBlueSize, 8, kEglAlphaSize, 8,
                                    kEglDepthSize, 24, kEglStencilSize, 8,
                                    kEglNone};
    void* config = nullptr;
    EGLint count = 0;
    if (!egl.BindAPI(kEglOpenGLApi) ||
        !egl.ChooseConfig(display, configAttribs, &config, 1, &count) || count < 1) {
        DestroyContext();
        return false;
    }
    const EGLint surfaceAttribs[] = {kEglWidth, 64, kEglHeight, 64, kEglNone};
    g_surface = egl.CreatePbufferSurface(display, config, surfaceAttribs);
    if (!g_surface) {
        DestroyContext();
        return false;
    }
    for (int debug = 1; debug >= 0 && !g_context; --debug) {
        const EGLint contextAttribs[] = {kEglContextMajor, 4, kEglContextMinor, 3,
                                         kEglContextProfileMask, kEglContextCoreBit,
                                         debug ? kEglContextDebug : kEglNone, 1,
                                         kEglNone};
        g_context = egl.CreateContext(display, config, nullptr, contextAttribs);
        g_debugContext = g_context && debug;
    }
    if (!g_context || !egl.MakeCurrent(display, g_surface, g_surface, g_context)) {
        DestroyContext();
        return false;
    }
    return true;
}

bool CreateContext() {
#if defined(URGL_TEST_LINK_EGL)
    // RTLD_DEFAULT finds the linked library's core functions, including on EGL
    // versions where eglGetProcAddress only resolves extension entry points.
    egl.GetProcAddress = &eglGetProcAddress;
#else
    g_eglLib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!g_eglLib) return false;
    if (!Sym(egl.GetProcAddress, "eglGetProcAddress")) {
        CloseLibraries();
        return false;
    }
#endif
    g_glLib = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL); // optional fallback
    if (!(Sym(egl.GetDisplay, "eglGetDisplay") &&
          Sym(egl.Initialize, "eglInitialize") && Sym(egl.Terminate, "eglTerminate") &&
          Sym(egl.BindAPI, "eglBindAPI") && Sym(egl.ChooseConfig, "eglChooseConfig") &&
          Sym(egl.CreatePbufferSurface, "eglCreatePbufferSurface") &&
          Sym(egl.CreateContext, "eglCreateContext") && Sym(egl.MakeCurrent, "eglMakeCurrent") &&
          Sym(egl.DestroyContext, "eglDestroyContext") &&
          Sym(egl.DestroySurface, "eglDestroySurface") &&
          Sym(egl.ReleaseThread, "eglReleaseThread"))) {
        CloseLibraries();
        return false;
    }

    using PlatformExtFn = void* (*)(EGLenum, void*, const EGLint*);
    using PlatformFn = void* (*)(EGLenum, void*, const std::intptr_t*);
    // Select by DRM render node instead of routing through Mesa's DRI_PRIME
    // display lookup, which leaks a device-name allocation on some drivers.
    // Never substitute a default GPU or software device for an explicit request.
    if (const char* requested = std::getenv("URGL_TEST_RENDER_NODE")) {
        using QueryFn = EGLBoolean (*)(EGLint, void**, EGLint*);
        using NameFn = const char* (*)(void*, EGLint);
        const auto query = reinterpret_cast<QueryFn>(egl.GetProcAddress("eglQueryDevicesEXT"));
        const auto name = reinterpret_cast<NameFn>(egl.GetProcAddress("eglQueryDeviceStringEXT"));
        const auto ext = reinterpret_cast<PlatformExtFn>(
            egl.GetProcAddress("eglGetPlatformDisplayEXT"));
        constexpr EGLint renderNode = 0x3377; // EGL_DRM_RENDER_NODE_FILE_EXT
        constexpr EGLenum platformDevice = 0x313F; // EGL_PLATFORM_DEVICE_EXT
        void* devices[64]{};
        EGLint count = 0;
        if (*requested && query && name && ext && query(64, devices, &count) &&
            count > 0 && count <= 64) {
            for (EGLint i = 0; i < count; ++i) {
                const char* path = name(devices[i], renderNode);
                if (path && std::strcmp(path, requested) == 0 &&
                    TryDisplay(ext(platformDevice, devices[i], nullptr))) {
                    std::printf("EGL render node: %s\n", path);
                    return true;
                }
            }
        }
        std::fprintf(stderr, "ERROR: requested EGL render node unavailable\n");
        CloseLibraries();
        return false;
    }
    if (const auto ext = reinterpret_cast<PlatformExtFn>(
            egl.GetProcAddress("eglGetPlatformDisplayEXT"))) {
        if (TryDisplay(ext(kEglPlatformSurfacelessMesa, nullptr, nullptr))) return true;
    }
    PlatformFn core = nullptr;
    if (Sym(core, "eglGetPlatformDisplay")) {
        if (TryDisplay(core(kEglPlatformSurfacelessMesa, nullptr, nullptr))) return true;
    }
    if (TryDisplay(egl.GetDisplay(nullptr))) return true;
    CloseLibraries();
    return false;
}

// --- Harness ---------------------------------------------------------------------------

GLApi gl; // the test's own entry points, for error checks
std::vector<std::string> g_errorLines;
int g_failures = 0;

void CaptureLog(const char* line) {
    for (const char* marker : {"GL debug", "GL error", "error", "failed", "incomplete",
                               "unavailable", "missing", "unsupported"}) {
        if (std::strstr(line, marker)) {
            g_errorLines.emplace_back(line);
            break;
        }
    }
}

#define CHECK(x)                                                            \
    do {                                                                    \
        if (!(x)) {                                                         \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);       \
            ++g_failures;                                                   \
        }                                                                   \
    } while (0)

void CheckNoErrors(UrGLBackend& b, const char* test) {
    gl.Finish();
    b.FlushDiagnostics();
    for (int i = 0; i < 16; ++i) {
        const GLenum err = gl.GetError();
        if (err == 0) break;
        std::fprintf(stderr, "FAIL %s: glGetError 0x%04x\n", test, err);
        ++g_failures;
    }
    for (const std::string& line : g_errorLines) {
        std::fprintf(stderr, "FAIL %s: log: %s\n", test, line.c_str());
        ++g_failures;
    }
    g_errorLines.clear();
}

struct Rgb {
    int r, g, b;
};

struct Image {
    std::vector<std::uint8_t> bgra = std::vector<std::uint8_t>(64 * 64 * 4);
    Rgb At(int x, int y) const { // top row first
        const std::size_t i = static_cast<std::size_t>(y * 64 + x) * 4;
        return {bgra[i + 2], bgra[i + 1], bgra[i]};
    }
};

Image Read(UrGLBackend& b) {
    Image img;
    b.ReadPixels(64, 64, img.bgra.data(), false);
    return img;
}

bool Near(int a, int b, int tol) { return std::abs(a - b) <= tol; }

void ExpectAt(const Image& img, int x, int y, int r, int g, int b, int line, int tol = 2) {
    const Rgb p = img.At(x, y);
    if (Near(p.r, r, tol) && Near(p.g, g, tol) && Near(p.b, b, tol)) return;
    std::fprintf(stderr, "FAIL line %d: pixel (%d,%d) = %d,%d,%d, expected %d,%d,%d +-%d\n", line,
                 x, y, p.r, p.g, p.b, r, g, b, tol);
    ++g_failures;
}
#define EXPECT_PIXEL(img, x, y, ...) ExpectAt(img, x, y, __VA_ARGS__)

// --- Scene helpers ---------------------------------------------------------------------

struct Vertex {
    float pos[3];
    float normal[3];
    std::uint32_t color; // BGRA
    float uv[2];
};

constexpr std::uint32_t kWhite = 0xffffffffu, kRed = 0xffff0000u, kGreen = 0xff00ff00u;

struct QuadDesc {
    float x0 = -1.0f, y0 = -1.0f, x1 = 1.0f, y1 = 1.0f, z = 0.0f;
    std::uint32_t color = kWhite;
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f; // (u0,v0) is the top-left corner
};

Vertex MakeVertex(float x, float y, float z, std::uint32_t color, float u, float v) {
    return Vertex{{x, y, z}, {0.0f, 0.0f, -1.0f}, color, {u, v}};
}

StreamLayout VertexLayout(std::uint64_t cacheId, GLuint vbo, std::int32_t offset) {
    StreamLayout layout{};
    layout.streamCount = 1;
    StreamBinding& s = layout.streams[0];
    s.cacheId = cacheId;
    s.vbo = vbo;
    s.stride = static_cast<std::int32_t>(sizeof(Vertex));
    s.baseOffset = offset;
    const auto add = [&s](VertexAttribFunc func, VertexAttribType type, std::size_t off) {
        s.attribs[s.attribCount++] = {static_cast<std::uint8_t>(func),
                                      static_cast<std::uint8_t>(type),
                                      static_cast<std::uint16_t>(off)};
    };
    add(VertexAttribFunc::Position, VertexAttribType::Float3, offsetof(Vertex, pos));
    add(VertexAttribFunc::Normal, VertexAttribType::Float3, offsetof(Vertex, normal));
    add(VertexAttribFunc::Diffuse, VertexAttribType::Color, offsetof(Vertex, color));
    add(VertexAttribFunc::TexCoord0, VertexAttribType::Float2, offsetof(Vertex, uv));
    return layout;
}

void DrawTriangles(UrGLBackend& b, const std::vector<Vertex>& v) {
    std::int32_t offset = 0;
    const GLuint vbo = b.UploadDynamicVertexBuffer(v.data(), v.size() * sizeof(Vertex), &offset);
    CHECK(vbo != 0);
    b.BindVertexStreams(VertexLayout(0, vbo, offset));
    b.BindIndexBuffer(0, 0, 2, 0);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, static_cast<std::int32_t>(v.size() / 3), 0,
                    static_cast<std::int32_t>(v.size()) - 1);
}

void DrawQuad(UrGLBackend& b, const QuadDesc& q = {}) {
    const Vertex tl = MakeVertex(q.x0, q.y1, q.z, q.color, q.u0, q.v0);
    const Vertex tr = MakeVertex(q.x1, q.y1, q.z, q.color, q.u1, q.v0);
    const Vertex br = MakeVertex(q.x1, q.y0, q.z, q.color, q.u1, q.v1);
    const Vertex bl = MakeVertex(q.x0, q.y0, q.z, q.color, q.u0, q.v1);
    DrawTriangles(b, {tl, tr, br, tl, br, bl});
}

MaterialDesc Flat(BlendMode blend = BlendMode::Overwrite) {
    MaterialDesc m;
    m.blendMode = blend;
    m.zTest = false;
    m.zWrite = false;
    m.twoSided = true;
    return m;
}

MaterialDesc Textured(std::uint64_t id) {
    MaterialDesc m = Flat();
    m.stages[0].texCacheId = id;
    m.stages[0].isValid = true;
    return m;
}

void Begin(UrGLBackend& b, int r, int g, int bl) {
    b.BeginFrame(64, 64);
    b.Clear(true, static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
            static_cast<float>(bl) / 255.0f, 1.0f, true, 1.0f, true, 0);
    b.SetMaterial(Flat());
}

GLuint Upload(UrGLBackend& b, std::uint64_t id, int w, int h, TexFormat format, const void* data,
              std::size_t size) {
    TextureUploadDesc d;
    d.cacheId = id;
    d.revision = 1;
    d.width = w;
    d.height = h;
    d.numMips = 1;
    d.format = format;
    d.uClamp = TexClamp::Clamp;
    d.vClamp = TexClamp::Clamp;
    d.mips[0][0].data = data;
    d.mips[0][0].size = size;
    d.mips[0][0].width = w;
    d.mips[0][0].height = h;
    return b.UploadTexture2D(d);
}

GLuint UploadSolid(UrGLBackend& b, std::uint64_t id, int r, int g, int bl) {
    std::vector<std::uint8_t> data;
    for (int i = 0; i < 16; ++i) {
        for (int c : {bl, g, r, 255}) data.push_back(static_cast<std::uint8_t>(c));
    }
    return Upload(b, id, 4, 4, TexFormat::RGBA8, data.data(), data.size());
}

// --- Tests -----------------------------------------------------------------------------

void TestLifecycle(UrGLBackend& b) {
    CHECK(b.Ready());
    CHECK(b.ShaderHandle() != 0);
    b.FlushDiagnostics();
    b.Shutdown();
    CHECK(!b.Ready());
    CHECK(b.Init(&GetGLProc));
    CHECK(b.ShaderHandle() != 0);

    if (g_debugContext) { // canary: a deliberate error must reach the log, or checks are blind
        CheckNoErrors(b, "before canary");
        gl.Enable(0xFFFF);
        gl.Finish();
        b.FlushDiagnostics();
        CHECK(gl.GetError() != 0);
        CHECK(!g_errorLines.empty());
        g_errorLines.clear();
    }
}

// Run immediately after lifecycle, before any other post programs are needed.
void TestGradeOnly(UrGLBackend& b) {
    b.SetMsaaSamples(0);
    b.SetToneMap(0, 1.0f);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetGtao(false, 0.75f, 24.0f);
    b.SetSsr(false, 1.0f);
    b.SetFxaa(false);
    b.SetSharpen(0.0f);
    b.SetColorCorrection(0.75f, 0.5f, 1.0f);
    Begin(b, 0, 0, 0);
    QuadDesc q;
    q.color = 0xff2040e0u;
    DrawQuad(b, q);
    b.EndFrame();
    // Neutral contrast and gamma leave just +0.25, clamped on blue.
    EXPECT_PIXEL(Read(b), 32, 32, 96, 128, 255, __LINE__);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);
}

void TestSolidQuad(UrGLBackend& b) {
    Begin(b, 0, 0, 255);
    QuadDesc q;
    q.x0 = q.y0 = -0.5f;
    q.x1 = q.y1 = 0.5f;
    q.color = kRed;
    DrawQuad(b, q);
    const Image img = Read(b);
    EXPECT_PIXEL(img, 32, 32, 255, 0, 0, __LINE__);
    EXPECT_PIXEL(img, 2, 2, 0, 0, 255, __LINE__);
    b.EndFrame();
    EXPECT_PIXEL(Read(b), 32, 32, 255, 0, 0, __LINE__); // saved copy after present
}

void TestBlendModes(UrGLBackend& b) {
    const auto blend = [&b](BlendMode mode, std::uint32_t color) {
        Begin(b, 128, 128, 128);
        b.SetMaterial(Flat(mode));
        QuadDesc q;
        q.color = color;
        DrawQuad(b, q);
        return Read(b);
    };
    EXPECT_PIXEL(blend(BlendMode::AlphaBlend, 0x80ff0000u), 32, 32, 192, 64, 64, __LINE__);
    EXPECT_PIXEL(blend(BlendMode::Translucent, 0xff008000u), 32, 32, 128, 192, 128, __LINE__);
    EXPECT_PIXEL(blend(BlendMode::Modulate, 0xffc04080u), 32, 32, 193, 64, 128, __LINE__);
    EXPECT_PIXEL(blend(BlendMode::Premultiplied, 0x80400000u), 32, 32, 128, 64, 64, __LINE__);
    // AlphaModulate = GL_ONE, GL_ONE_MINUS_SRC_ALPHA: src(64,0,0,a=0.5) + dst(128)*(1-0.5) = (128,64,64).
    EXPECT_PIXEL(blend(BlendMode::AlphaModulate, 0x80400000u), 32, 32, 128, 64, 64, __LINE__);
    // Brighten = GL_SRC_ALPHA, GL_ONE: src(255,0,0,a=0.5)*0.5 + dst(128) = (255,128,128).
    EXPECT_PIXEL(blend(BlendMode::Brighten, 0x80ff0000u), 32, 32, 255, 128, 128, __LINE__);
    // Additive = GL_ONE, GL_ONE: src(64,32,0) + dst(128) = (192,160,128).
    EXPECT_PIXEL(blend(BlendMode::Additive, 0xff402000u), 32, 32, 192, 160, 128, __LINE__);

    // VertexAttribType::ColorRGBA (UT2004 dynamic streams) vs Color (BGRA static/UT99 streams).
    // Bytes in memory (little-endian 0xff0040ffu): [0xff, 0x40, 0x00, 0xff].
    //   ColorRGBA -> R=255, G=64, B=0 (warm orange)
    //   Color     -> B=255, G=64, R=0 (blue)
    constexpr std::uint32_t kOrangeRGBA = 0xff0040ffu;
    const auto drawColorFormat = [&b](VertexAttribType colorType) {
        Begin(b, 0, 0, 0);
        b.SetMaterial(Flat());
        const Vertex verts[4] = {MakeVertex(-1.0f, 1.0f, 0.0f, kOrangeRGBA, 0.0f, 0.0f),
                                 MakeVertex(1.0f, 1.0f, 0.0f, kOrangeRGBA, 1.0f, 0.0f),
                                 MakeVertex(1.0f, -1.0f, 0.0f, kOrangeRGBA, 1.0f, 1.0f),
                                 MakeVertex(-1.0f, -1.0f, 0.0f, kOrangeRGBA, 0.0f, 1.0f)};
        std::int32_t offset = 0;
        const GLuint vbo = b.UploadDynamicVertexBuffer(verts, sizeof(verts), &offset);
        StreamLayout layout = VertexLayout(0, vbo, offset);
        for (std::uint32_t i = 0; i < layout.streams[0].attribCount; ++i) {
            if (layout.streams[0].attribs[i].func ==
                static_cast<std::uint8_t>(VertexAttribFunc::Diffuse)) {
                layout.streams[0].attribs[i].type = static_cast<std::uint8_t>(colorType);
            }
        }
        b.BindVertexStreams(layout);
        b.DrawQuads(0, 1);
        return Read(b);
    };
    EXPECT_PIXEL(drawColorFormat(VertexAttribType::ColorRGBA), 32, 32, 255, 64, 0, __LINE__);
    EXPECT_PIXEL(drawColorFormat(VertexAttribType::Color), 32, 32, 0, 64, 255, __LINE__);

    // DrawDynQuads rgbaColor=true (UT2004 GIsOpenGL=1 dynamic scratch) vs rgbaColor=false (BGRA).
    struct DynColorVert {
        float pos[3];
        std::uint32_t color;
    };
    const DynColorVert dynOrange[4] = {{{-1.0f, 1.0f, 0.0f}, kOrangeRGBA},
                                       {{1.0f, 1.0f, 0.0f}, kOrangeRGBA},
                                       {{1.0f, -1.0f, 0.0f}, kOrangeRGBA},
                                       {{-1.0f, -1.0f, 0.0f}, kOrangeRGBA}};
    const auto drawDynColor = [&](bool rgba) {
        Begin(b, 0, 0, 0);
        b.SetMaterial(Flat());
        std::uint8_t* scratch = nullptr;
        const int granted = b.LockScratch(&scratch, 4, static_cast<int>(sizeof(DynColorVert)));
        CHECK(granted == 4 && scratch != nullptr);
        if (granted == 4 && scratch) std::memcpy(scratch, dynOrange, sizeof(dynOrange));
        b.UnlockScratch();
        b.DrawDynQuads(1, static_cast<std::int32_t>(sizeof(DynColorVert)), 0x01u | 0x04u, rgba);
        return Read(b);
    };
    EXPECT_PIXEL(drawDynColor(true), 32, 32, 255, 64, 0, __LINE__);
    EXPECT_PIXEL(drawDynColor(false), 32, 32, 0, 64, 255, __LINE__);
}

void TestAlphaTestAndCutout(UrGLBackend& b) {
    // Left column opaque red, right column transparent blue (BGRA).
    const std::uint8_t texels[16] = {0, 0, 255, 255, 255, 0, 0, 0,
                                     0, 0, 255, 255, 255, 0, 0, 0};
    CHECK(Upload(b, 10, 2, 2, TexFormat::RGBA8, texels, sizeof(texels)) != 0);
    const auto draw = [&b](bool test, float cutout) {
        Begin(b, 0, 255, 0);
        MaterialDesc m = Textured(10);
        m.noSmooth = true;
        m.alphaTest = test;
        m.alphaRef = 128;
        m.alphaCutout = cutout;
        b.SetMaterial(m);
        DrawQuad(b);
        return Read(b);
    };
    const Image control = draw(false, 0.0f);
    EXPECT_PIXEL(control, 48, 32, 0, 0, 255, __LINE__);
    for (const Image& img : {draw(true, 0.0f), draw(false, 0.5f)}) {
        EXPECT_PIXEL(img, 16, 32, 255, 0, 0, __LINE__);
        EXPECT_PIXEL(img, 48, 32, 0, 255, 0, __LINE__);
    }
}

void TestFog(UrGLBackend& b) {
    const auto draw = [&b](BlendMode mode, std::uint32_t color, float end) {
        Begin(b, 128, 128, 128);
        b.SetFog(FogDesc{true, 0.0f, end, Color4f{1.0f, 0.0f, 0.0f, 1.0f}});
        b.SetMaterial(Flat(mode));
        QuadDesc q;
        q.z = 0.5f;
        q.color = color;
        DrawQuad(b, q);
        return Read(b);
    };
    EXPECT_PIXEL(draw(BlendMode::Overwrite, kWhite, 1.0f), 32, 32, 255, 128, 128, __LINE__);
    // Additive fades to black, so full fog leaves the background untouched.
    EXPECT_PIXEL(draw(BlendMode::Translucent, kWhite, 0.5f), 32, 32, 128, 128, 128, __LINE__);
    // AlphaModulate (GL_ONE, 1-SRC_ALPHA) is premultiplied: full red fog blends toward
    // fog*alpha + dst*(1-alpha) instead of turning opaque smoke dark.
    EXPECT_PIXEL(draw(BlendMode::AlphaModulate, 0x80000000u, 0.5f), 32, 32, 192, 64, 64, __LINE__,
                 4);
}

void DrawLit(UrGLBackend& b, std::uint32_t color, int cells = 1);

void TestDynamicLightFalloff(UrGLBackend& b) {
    // Cut into small squares, so that a corner sits right in the middle.
    const auto renderLit = [&b](const LightDesc& l0, const LightDesc* l1 = nullptr,
                                int cells = 32) {
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        b.SetLight(0, l0);
        if (l1) b.SetLight(1, *l1);
        b.SetMaterial(Flat());
        DrawLit(b, kWhite, cells);
        return Read(b).At(32, 32).r;
    };

    // 1 / (0.5 + distance), like a fixed-function GL light: it gets weaker but has no end.
    LightDesc fading{};
    fading.enabled = true;
    fading.position = Vec3{0.0f, 0.0f, -0.5f};
    fading.color = Vec3{0.5f, 0.5f, 0.5f};
    fading.fadeConstant = 0.5f;
    fading.fadeSlope = 1.0f;
    CHECK(Near(renderLit(fading), 128, 2));
    LightDesc fadingFar = fading;
    fadingFar.position.z = -1.5f;
    CHECK(Near(renderLit(fadingFar), 64, 2));

    // 1 / (1 + 8 * distance squared).
    LightDesc quad{};
    quad.enabled = true;
    quad.quadratic = true;
    quad.position = Vec3{0.0f, 0.0f, -0.5f};
    quad.color = Vec3{1.0f, 1.0f, 1.0f};
    quad.fadeSlope = 8.0f;
    CHECK(Near(renderLit(quad), 85, 2));
    LightDesc quadFar = quad;
    quadFar.position.z = -1.0f;
    CHECK(Near(renderLit(quadFar), 28, 2));

    // Without a constant part it is as bright as can be right at the light, and nothing breaks.
    LightDesc touching = quad;
    touching.fadeConstant = 0.0f;
    touching.position.z = -0.05f;
    CHECK(renderLit(touching) == 255);
    // A very dim one too, when it is close enough: 0.00002 / (0.0008 * 0.05 * 0.05) = 10.
    touching.color = Vec3{2e-5f, 2e-5f, 2e-5f};
    touching.fadeSlope = 8e-4f;
    CHECK(renderLit(touching) == 255);

    // Light is worked out at the corners and blended in between, as in fixed-function GL: a lamp
    // over the middle of one big square lights its four corners alike, and the middle no better.
    // Corners are 1.5 away at a slant of 1/3: 3 * 1/3 / (0.5 + 1.5).
    LightDesc over = fading;
    over.color = Vec3{3.0f, 3.0f, 3.0f};
    CHECK(Near(renderLit(over, nullptr, 1), 128, 2));

    // Each corner stops at full brightness before the blend: left 1 + 0.5, right 0 + 0.5.
    LightDesc half{};
    half.enabled = true;
    half.directional = true;
    half.direction = Vec3{0.0f, 0.0f, 1.0f};
    half.color = Vec3{0.5f, 0.5f, 0.5f};
    Begin(b, 0, 0, 0);
    b.SetLighting(true, true, false, 0, false);
    b.SetLight(0, half);
    b.SetMaterial(Flat());
    const Vertex topLeft = MakeVertex(-1, 1, 0, kWhite, 0, 0);
    const Vertex lowLeft = MakeVertex(-1, -1, 0, kWhite, 0, 1);
    const Vertex topRight = MakeVertex(1, 1, 0, 0xFF000000u, 1, 0);
    const Vertex lowRight = MakeVertex(1, -1, 0, 0xFF000000u, 1, 1);
    DrawTriangles(b, {topLeft, topRight, lowRight, topLeft, lowRight, lowLeft});
    CHECK(Near(Read(b).At(32, 32).r, 191, 4));

    // With a light picture too: twice full light on the left and none on the right is half in the
    // middle, on top of what the picture gives.
    constexpr std::uint64_t kDark = 259;
    CHECK(UploadSolid(b, kDark, 51, 51, 51) != 0);
    LightDesc strong = half;
    strong.color = Vec3{2.0f, 2.0f, 2.0f};
    std::vector<Vertex> turned{topLeft, topRight, lowRight, topLeft, lowRight, lowLeft};
    for (Vertex& v : turned) {
        v.color = kWhite;
        if (v.pos[0] > 0.0f) v.normal[2] = -v.normal[2];
    }
    Begin(b, 0, 0, 0);
    b.SetLighting(true, false, false, kDark, false);
    b.SetLight(0, strong);
    b.SetMaterial(Flat());
    DrawTriangles(b, turned);
    CHECK(Near(Read(b).At(32, 32).r, 179, 4));
    b.SetLighting(false, false, false, 0, false);

    // Negative light subtracts from positive light and clamps cleanly at 0.
    LightDesc posDir{};
    posDir.enabled = true;
    posDir.directional = true;
    posDir.direction = Vec3{0.0f, 0.0f, 1.0f};
    posDir.color = Vec3{0.8f, 0.8f, 0.8f};
    LightDesc negDir = posDir;
    negDir.color = Vec3{-0.5f, -0.5f, -0.5f};
    CHECK(Near(renderLit(posDir, &negDir), 77, 4));
    negDir.color = Vec3{-2.0f, -2.0f, -2.0f};
    CHECK(renderLit(posDir, &negDir) == 0);

    // Multi-stream binding: stream 0 holds positions, stream 1 holds UV0, stream 2 holds UV1.
    const std::uint8_t leftRedRightBlue[8] = {0, 0, 255, 255, 255, 0, 0, 255};
    CHECK(Upload(b, 260, 2, 1, TexFormat::RGBA8, leftRedRightBlue, sizeof(leftRedRightBlue)) != 0);
    const float pos[12] = {-1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f,
                           1.0f, -1.0f, 0.0f, -1.0f, -1.0f, 0.0f};
    const float uv0[8] = {0.1f, 0.5f, 0.1f, 0.5f, 0.1f, 0.5f, 0.1f, 0.5f}; // left (red)
    const float uv1[8] = {0.9f, 0.5f, 0.9f, 0.5f, 0.9f, 0.5f, 0.9f, 0.5f}; // right (blue)
    const std::uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    const GLuint vPos = b.UploadVertexBuffer(261, 1, pos, sizeof(pos));
    const GLuint vUv0 = b.UploadVertexBuffer(262, 1, uv0, sizeof(uv0));
    const GLuint vUv1 = b.UploadVertexBuffer(263, 1, uv1, sizeof(uv1));
    const GLuint ibo = b.UploadIndexBuffer(264, 1, idx, sizeof(idx), 2);
    CHECK(vPos && vUv0 && vUv1 && ibo);
    StreamLayout ms{};
    ms.streamCount = 3;
    ms.streams[0] = {261, vPos, 12, 0, 1, {{static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                            static_cast<std::uint8_t>(VertexAttribType::Float3), 0}}};
    ms.streams[1] = {262, vUv0, 8, 0, 1, {{static_cast<std::uint8_t>(VertexAttribFunc::TexCoord0),
                                           static_cast<std::uint8_t>(VertexAttribType::Float2), 0}}};
    ms.streams[2] = {263, vUv1, 8, 0, 1, {{static_cast<std::uint8_t>(VertexAttribFunc::TexCoord1),
                                           static_cast<std::uint8_t>(VertexAttribType::Float2), 0}}};
    Begin(b, 0, 0, 0);
    MaterialDesc m = Textured(260);
    m.noSmooth = true;
    m.stages[0].coordSource = 1;
    b.SetMaterial(m);
    b.BindVertexStreams(ms);
    b.BindIndexBuffer(264, ibo, 2, 0);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 3);
    EXPECT_PIXEL(Read(b), 32, 32, 0, 0, 255, __LINE__);
}

void TestSpotlightAndInvalidLight(UrGLBackend& b) {
    Begin(b, 0, 0, 0);
    b.SetLighting(true, false, false, 0, false);
    LightDesc spot{};
    spot.enabled = true;
    spot.position = {0.0f, 0.0f, -0.5f};
    spot.direction = {0.0f, 0.0f, 1.0f};
    spot.color = {0.5f, 0.25f, 0.75f};
    spot.spotCosCutoff = 0.9f;
    b.SetLight(0, spot);
    DrawLit(b, kWhite, 32);
    const Image cone = Read(b);
    EXPECT_PIXEL(cone, 32, 32, 127, 64, 190, __LINE__);
    EXPECT_PIXEL(cone, 48, 32, 0, 0, 0, __LINE__);

    // Without the cone the light reaches the outer sample too.
    spot.spotCosCutoff = 0.0f;
    b.SetLight(0, spot);
    DrawLit(b, kWhite, 32);
    const Image point = Read(b);
    CHECK(point.At(48, 32).r > 20);
    LightDesc invalid = spot;
    invalid.quadratic = true;
    invalid.position.x = std::numeric_limits<float>::quiet_NaN();
    Begin(b, 0, 0, 0);
    b.SetLighting(true, false, false, 0, false);
    b.SetAmbientLight({0.5f, 0.25f, 0.75f, 1.0f});
    DrawLit(b, kWhite);
    EXPECT_PIXEL(Read(b), 32, 32, 128, 64, 191, __LINE__);
    for (int bad = 0; bad < 3; ++bad) {
        b.SetLight(0, invalid);
        DrawLit(b, kWhite);
        EXPECT_PIXEL(Read(b), 32, 32, 128, 64, 191, __LINE__);
        invalid = spot;
        if (bad == 0) invalid.color.y = std::numeric_limits<float>::infinity();
        else invalid.fadeSlope = std::numeric_limits<float>::quiet_NaN();
    }
}

void TestNonFiniteInputs(UrGLBackend& b) {
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    static_assert(Color4f{nan, nan, nan, nan}.ToBGRA() == 0);
    static_assert(Color4f{nan, 1, nan, 1}.ToBGRA() == kGreen);

    Begin(b, 0, 0, 0);
    b.SetLighting(true, false, false, 0, false);
    LightDesc sun{};
    sun.enabled = sun.directional = true;
    sun.direction = {0, 0, -1}; // Only the +Z fallback normal faces this light.
    sun.color = {0.25f, 0.5f, 0.75f};
    b.SetLight(0, sun);
    std::vector<Vertex> tri{MakeVertex(-1, -1, 0, kWhite, 0, 0),
                            MakeVertex(1, -1, 0, kWhite, 1, 0),
                            MakeVertex(0, 1, 0, kWhite, 0, 1)};
    for (Vertex& v : tri) v.normal[0] = std::numeric_limits<float>::infinity();
    DrawTriangles(b, tri);
    EXPECT_PIXEL(Read(b), 32, 32, 64, 128, 191, __LINE__);

    Begin(b, 0, 0, 255);
    MaterialDesc m = Flat();
    m.alphaTest = true;
    m.alphaRef = 128;
    // Stage constants reach the fragment shader unchanged, unlike the sanitized tint.
    m.stages[1].hasConstColor = true;
    m.stages[1].constColor.a = 0.25f;
    b.SetMaterial(m);
    DrawQuad(b, QuadDesc{-1, -1, -0.5f, 1});
    m.stages[1].constColor.a = nan;
    b.SetMaterial(m);
    DrawQuad(b, QuadDesc{-0.5f, -1, 0.5f, 1});
    m.stages[1].constColor.a = 1.0f;
    b.SetMaterial(m);
    DrawQuad(b, QuadDesc{0.5f, -1, 1, 1});
    const Image img = Read(b);
    EXPECT_PIXEL(img, 8, 32, 0, 0, 255, __LINE__);
    EXPECT_PIXEL(img, 32, 32, 0, 0, 255, __LINE__);
    EXPECT_PIXEL(img, 56, 32, 255, 255, 255, __LINE__);
}

void TestDegenerateAndOddTextures(UrGLBackend& b) {
    Begin(b, 0, 0, 255);
    const Vertex v = MakeVertex(0, 0, 0, kWhite, 0, 0);
    DrawTriangles(b, {v, v, v, MakeVertex(-1, 0, 0, kWhite, 0, 0), v,
                      MakeVertex(1, 0, 0, kWhite, 1, 0)});
    EXPECT_PIXEL(Read(b), 32, 32, 0, 0, 255, __LINE__);
    constexpr std::uint64_t kTiny = 9103, kOdd = 9104;
    std::uint32_t odd[7][5]{};
    odd[3][2] = kGreen;
    CHECK(Upload(b, kTiny, 1, 1, TexFormat::RGBA8, &kRed, sizeof(kRed)));
    CHECK(Upload(b, kOdd, 5, 7, TexFormat::RGBA8, odd, sizeof(odd)));
    b.SetMaterial(Textured(kTiny));
    DrawQuad(b, QuadDesc{-1, -1, 0, 1});
    MaterialDesc m = Textured(kOdd);
    m.noSmooth = true;
    b.SetMaterial(m);
    DrawQuad(b, QuadDesc{0, -1, 1, 1});
    const Image img = Read(b);
    EXPECT_PIXEL(img, 16, 32, 255, 0, 0, __LINE__);
    EXPECT_PIXEL(img, 48, 32, 0, 255, 0, __LINE__);
    EXPECT_PIXEL(img, 56, 32, 0, 0, 0, __LINE__);
}

void TestClipPlane(UrGLBackend& b) {
    Begin(b, 0, 0, 255);
    b.SetClipPlane(true, 1.0f, 0.0f, 0.0f, 0.0f);
    QuadDesc q;
    q.color = kRed;
    DrawQuad(b, q);
    const Image img = Read(b);
    EXPECT_PIXEL(img, 16, 32, 0, 0, 255, __LINE__);
    EXPECT_PIXEL(img, 48, 32, 255, 0, 0, __LINE__);
}

void TestTextures(UrGLBackend& b) {
    const std::uint8_t dxt1[8] = {0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0}; // red
    const std::uint8_t dxt5[16] = {255, 255, 0, 0, 0, 0, 0, 0,         // opaque
                                   0x1F, 0x00, 0x1F, 0x00, 0, 0, 0, 0}; // blue
    const std::vector<std::uint8_t> l8(16, 100);
    CHECK(UploadSolid(b, 20, 255, 255, 0) != 0);
    CHECK(Upload(b, 21, 4, 4, TexFormat::DXT1, dxt1, sizeof(dxt1)) != 0);
    CHECK(Upload(b, 22, 4, 4, TexFormat::DXT5, dxt5, sizeof(dxt5)) != 0);
    CHECK(Upload(b, 23, 4, 4, TexFormat::L8, l8.data(), l8.size()) != 0);

    const auto draw = [&b](std::uint64_t id, bool noSmooth, const QuadDesc& q) {
        Begin(b, 0, 0, 0);
        MaterialDesc m = Textured(id);
        m.noSmooth = noSmooth;
        b.SetMaterial(m);
        DrawQuad(b, q);
        return Read(b);
    };
    EXPECT_PIXEL(draw(20, false, {}), 32, 32, 255, 255, 0, __LINE__);
    EXPECT_PIXEL(draw(21, false, {}), 32, 32, 255, 0, 0, __LINE__);
    EXPECT_PIXEL(draw(22, false, {}), 32, 32, 0, 0, 255, __LINE__);
    EXPECT_PIXEL(draw(23, false, {}), 32, 32, 100, 100, 100, __LINE__);

    std::vector<std::uint8_t> green;
    for (int i = 0; i < 8; ++i) green.insert(green.end(), {0, 255, 0, 255});
    CHECK(b.UpdateTextureRect(20, 2, 0, 2, 4, green.data()));
    const Image updated = draw(20, true, {});
    EXPECT_PIXEL(updated, 8, 32, 255, 255, 0, __LINE__);
    EXPECT_PIXEL(updated, 56, 32, 0, 255, 0, __LINE__);

    const std::uint8_t blackWhite[8] = {0, 0, 0, 255, 255, 255, 255, 255};
    CHECK(Upload(b, 24, 2, 1, TexFormat::RGBA8, blackWhite, sizeof(blackWhite)) != 0);
    QuadDesc q;
    q.u0 = q.u1 = 0.4f;
    q.v0 = q.v1 = 0.5f;
    EXPECT_PIXEL(draw(24, true, q), 32, 32, 0, 0, 0, __LINE__);
    EXPECT_PIXEL(draw(24, false, q), 32, 32, 76, 76, 76, __LINE__, 4);
}

// A camera-facing quad at world z = 0 with the eye at z = -0.5.
void DrawLit(UrGLBackend& b, std::uint32_t color, int cells) {
    Mat4 view = Mat4::Identity();
    view.m[14] = 0.5f;
    b.SetTransform(TransformType::WorldToCamera, view);
    if (cells == 1) {
        QuadDesc q;
        q.color = color;
        DrawQuad(b, q);
        return;
    }
    std::vector<Vertex> triangles;
    const auto corner = [&](int x, int y) {
        const float u = static_cast<float>(x) / cells, v = static_cast<float>(y) / cells;
        return MakeVertex(u * 2.0f - 1.0f, 1.0f - v * 2.0f, 0.0f, color, u, v);
    };
    for (int y = 0; y < cells; ++y) {
        for (int x = 0; x < cells; ++x) {
            for (const auto& [dx, dy] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}})
                triangles.push_back(corner(x + dx, y + dy));
        }
    }
    DrawTriangles(b, triangles);
}

constexpr std::uint64_t kAlbedo = 30, kFlatN = 31, kTiltN = 32, kOrmSmooth = 33, kOrmRough = 34,
                        kOrmMetal = 35;

void UploadPbrTextures(UrGLBackend& b) {
    CHECK(UploadSolid(b, kAlbedo, 128, 128, 128) != 0);
    CHECK(UploadSolid(b, kFlatN, 128, 128, 255) != 0);
    CHECK(UploadSolid(b, kTiltN, 218, 128, 218) != 0); // 45 degrees along the tangent
    CHECK(UploadSolid(b, kOrmSmooth, 255, 89, 0) != 0);
    CHECK(UploadSolid(b, kOrmRough, 255, 255, 0) != 0);
    CHECK(UploadSolid(b, kOrmMetal, 255, 255, 255) != 0);
}

MaterialDesc Pbr(std::uint64_t albedo, std::uint64_t normal, std::uint64_t orm) {
    MaterialDesc m = Textured(albedo);
    m.hasNormalMap = true;
    m.normalMapCacheId = normal;
    m.hasPbrOrm = true;
    m.pbrOrmCacheId = orm;
    return m;
}

void TestDynamicPbr(UrGLBackend& b) {
    UploadPbrTextures(b);
    const auto lum = [&b](const MaterialDesc& m) {
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.directional = true;
        light.direction = Vec3{0.0f, 0.0f, 1.0f};
        light.color = Vec3{0.6f, 0.6f, 0.6f};
        b.SetLight(0, light);
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        return Read(b).At(32, 32).g;
    };
    MaterialDesc diffuseOnly = Pbr(kAlbedo, kFlatN, kOrmSmooth);
    diffuseOnly.specularScale = 0.0f;

    // A light fades the same on a surface with a PBR pack as on one without.
    const auto lumAt = [&](float distance, bool quadratic) {
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.quadratic = quadratic;
        light.position = Vec3{0.0f, 0.0f, -distance};
        light.color = Vec3{1.0f, 1.0f, 1.0f};
        light.fadeSlope = quadratic ? 8.0f : 1.0f;
        b.SetLight(0, light);
        b.SetMaterial(diffuseOnly);
        DrawLit(b, kWhite);
        return Read(b).At(32, 32).g;
    };
    const int fadeOne = lumAt(1.0f, false); // 1/2
    CHECK(fadeOne > 45);
    CHECK(Near(lumAt(3.0f, false) * 2, fadeOne, 3));              // 1/4
    CHECK(Near(lumAt(0.5f, true) * 3, fadeOne * 2, 4));           // 1/3
    MaterialDesc tilted = diffuseOnly;
    tilted.normalMapCacheId = kTiltN;
    MaterialDesc skin = Pbr(kAlbedo, kFlatN, kOrmSmooth);
    skin.bareSkinMatte = true;

    const int flatDiffuse = lum(diffuseOnly);
    const int tiltedDiffuse = lum(tilted);
    const int glossy = lum(Pbr(kAlbedo, kFlatN, kOrmSmooth));
    const int matte = lum(skin);
    const int rough = lum(Pbr(kAlbedo, kFlatN, kOrmRough));
    const int metal = lum(Pbr(kAlbedo, kFlatN, kOrmMetal));
    std::printf("PBR green: flat %d tilted %d glossy %d skin %d rough %d metal %d\n", flatDiffuse,
                tiltedDiffuse, glossy, matte, rough, metal);
    CHECK(Near(flatDiffuse, 74, 4));
    CHECK(flatDiffuse - tiltedDiffuse >= 15);
    CHECK(glossy - flatDiffuse >= 40);
    CHECK(glossy - matte >= 40);
    CHECK(Near(matte, flatDiffuse, 8));
    CHECK(rough - metal >= 30);
}

void TestBakedPbr(UrGLBackend& b) {
    UploadPbrTextures(b);
    CHECK(UploadSolid(b, 36, 255, 255, 255) != 0);
    const auto lum = [&b](std::uint64_t normal, float specScale) {
        Begin(b, 0, 0, 0);
        MaterialDesc m = Pbr(36, normal, kOrmSmooth);
        m.ue1BakedPbr = true;
        m.specularScale = specScale;
        b.SetMaterial(m);
        DrawLit(b, 0xff808080u);
        return Read(b).At(32, 32).g;
    };
    const int flat = lum(kFlatN, 0.0f);
    const int tilted = lum(kTiltN, 0.0f);
    const int shiny = lum(kFlatN, 4.0f);
    std::printf("Baked PBR green: flat %d tilted %d specular %d\n", flat, tilted, shiny);
    CHECK(Near(flat, 128, 4));
    CHECK(std::abs(flat - tilted) >= 5);
    CHECK(shiny - flat >= 4);
}

void TestProjector(UrGLBackend& b) {
    constexpr std::uint64_t kSlide = 9101, kGradient = 9102;
    const std::uint32_t slide[] = {0x80c04000u, kGreen};
    const std::uint32_t gradient[] = {0x80800000u, 0x00000000u};
    CHECK(Upload(b, kSlide, 2, 1, TexFormat::RGBA8, slide, sizeof(slide)));
    CHECK(Upload(b, kGradient, 2, 1, TexFormat::RGBA8, gradient, sizeof(gradient)));
    MaterialDesc m = Textured(kSlide);
    m.mode = MaterialMode::Projector;
    m.noSmooth = true;
    m.stages[1].isValid = true;
    m.stages[1].texCacheId = kGradient;
    auto& slideStage = m.stages[0];
    slideStage.coordSource = 12; // TCS_ProjectorCoords
    slideStage.projected = true;
    slideStage.texCoordCount = 3;
    // At x=16, U is about 0.75. Only division by Z=2 (W=1) selects orange.
    slideStage.texMatrix.m[0] = 0.5f;
    slideStage.texMatrix.m[12] = 1.0f;
    for (BlendMode mode : {BlendMode::Modulate, BlendMode::Additive, BlendMode::AlphaBlend}) {
        Begin(b, 96, 96, 96);
        m.blendMode = mode;
        slideStage.texMatrix.m[14] = 2.0f;
        b.SetMaterial(m);
        DrawQuad(b, QuadDesc{-1, 0, 1, 1});
        slideStage.texMatrix.m[14] = -2.0f;
        b.SetMaterial(m);
        DrawQuad(b, QuadDesc{-1, -1, 1, 0});
        const Image img = Read(b);
        // Half gradient: modulate toward 0.5, add toward zero, or scale slide alpha.
        if (mode == BlendMode::Modulate)
            EXPECT_PIXEL(img, 16, 16, 120, 72, 48, __LINE__);
        else if (mode == BlendMode::Additive)
            EXPECT_PIXEL(img, 16, 16, 192, 128, 96, __LINE__);
        else
            EXPECT_PIXEL(img, 16, 16, 120, 88, 72, __LINE__);
        EXPECT_PIXEL(img, 48, 16, 96, 96, 96, __LINE__); // zero gradient
        EXPECT_PIXEL(img, 16, 48, 96, 96, 96, __LINE__); // behind projector
    }
}

// The surface a projector lands on takes part too: its mask, its own picture and the way it faces.
void TestProjectorSurface(UrGLBackend& b) {
    constexpr std::uint64_t kDark = 9111, kMask = 9112, kWall = 9113, kHalf = 9114, kSplit = 9115;
    const std::uint32_t dark = 0xff404040u, wall = 0xff804020u, half = 0x80808080u;
    const std::uint32_t mask[] = {0xffffffffu, 0x00ffffffu}, split[] = {0xffffffffu, 0xff808080u};
    CHECK(Upload(b, kDark, 1, 1, TexFormat::RGBA8, &dark, 4));
    CHECK(Upload(b, kWall, 1, 1, TexFormat::RGBA8, &wall, 4));
    CHECK(Upload(b, kHalf, 1, 1, TexFormat::RGBA8, &half, 4));
    CHECK(Upload(b, kMask, 2, 1, TexFormat::RGBA8, mask, sizeof(mask)));
    CHECK(Upload(b, kSplit, 2, 1, TexFormat::RGBA8, split, sizeof(split)));
    const auto projector = [](std::uint64_t picture, BlendMode blend) {
        MaterialDesc m = Textured(picture);
        m.mode = MaterialMode::Projector;
        m.blendMode = blend;
        m.useVertexColor = false;
        m.noSmooth = true;
        TexStageDesc& s = m.stages[0];
        s.coordSource = 12; // TCS_ProjectorCoords
        s.projected = true;
        s.texCoordCount = 3;
        s.texMatrix.m[14] = 4.0f; // in front of the projector, which looks along +z
        return m;
    };
    const auto draw = [&b](const MaterialDesc& m, float nx, float ny, float nz) {
        Begin(b, 96, 96, 96);
        b.SetMaterial(m);
        std::vector<Vertex> quad = {MakeVertex(-1, 1, 0, kWhite, 0, 0), MakeVertex(1, 1, 0, kWhite, 1, 0),
                                    MakeVertex(1, -1, 0, kWhite, 1, 1), MakeVertex(-1, 1, 0, kWhite, 0, 0),
                                    MakeVertex(1, -1, 0, kWhite, 1, 1), MakeVertex(-1, -1, 0, kWhite, 0, 1)};
        for (Vertex& v : quad) {
            v.normal[0] = nx;
            v.normal[1] = ny;
            v.normal[2] = nz;
        }
        DrawTriangles(b, quad);
        return Read(b);
    };

    // Mask: a shadow falls on the bars of a fence (left), not on the air between them (right).
    MaterialDesc shadow = projector(kDark, BlendMode::Modulate);
    MaterialDesc masked = shadow;
    masked.stages[2].isValid = true;
    masked.stages[2].texCacheId = kMask;
    Image img = draw(masked, 0, 0, -1);
    EXPECT_PIXEL(img, 16, 32, 48, 48, 48, __LINE__);
    EXPECT_PIXEL(img, 48, 32, 96, 96, 96, __LINE__);

    // Facing: full on a face that looks at the projector, half at 60 degrees, none from behind.
    shadow.projectorFacingFade = true;
    EXPECT_PIXEL(draw(shadow, 0, 0, -1), 32, 32, 48, 48, 48, __LINE__);
    EXPECT_PIXEL(draw(shadow, 0.8660254f, 0, -0.5f), 32, 32, 72, 72, 72, __LINE__);
    EXPECT_PIXEL(draw(shadow, 1, 0, 0), 32, 32, 96, 96, 96, __LINE__);
    EXPECT_PIXEL(draw(shadow, 0, 0, 1), 32, 32, 96, 96, 96, __LINE__);
    shadow.projectorFacingFade = false;
    EXPECT_PIXEL(draw(shadow, 0, 0, 1), 32, 32, 48, 48, 48, __LINE__);

    // Light spot that brings out the wall's own picture: background + 2 * wall * spot.
    MaterialDesc spot = projector(kHalf, BlendMode::Additive);
    spot.stages[3].isValid = true;
    spot.stages[3].texCacheId = kWall;
    spot.diffuseExprRef = kExprStageBase + 3;
    spot.projectorBaseBlend = kProjectorBaseModulate2X;
    EXPECT_PIXEL(draw(spot, 0, 0, -1), 32, 32, 224, 160, 128, __LINE__);

    // Alpha blend: wall (128,64,32) to picture (128,128,128) by its alpha, then onto the screen.
    spot.blendMode = BlendMode::AlphaBlend;
    spot.projectorBaseBlend = kProjectorBaseAlphaBlend;
    EXPECT_PIXEL(draw(spot, 0, 0, -1), 32, 32, 112, 96, 88, __LINE__);

    // Water caustics: two pictures multiplied, the second one half dark on its right side.
    MaterialDesc caustics = projector(kHalf, BlendMode::Additive);
    caustics.stages[4] = caustics.stages[0];
    caustics.stages[4].texCacheId = kSplit;
    caustics.stages[4].texMatrix = caustics.stages[0].texMatrix;
    caustics.stages[4].texMatrix.m[0] = 2.0f; // u = x / 2 + 0.5
    caustics.stages[4].texMatrix.m[12] = 2.0f;
    caustics.numCombineNodes = 1;
    caustics.combineNodes[0].op = CombineOp::Multiply;
    caustics.combineNodes[0].alphaOp = AlphaOp::UseAlphaMat1;
    caustics.combineNodes[0].arg1 = kExprStageBase;
    caustics.combineNodes[0].arg2 = kExprStageBase + 4;
    caustics.combinerExprRef = kExprNodeBase;
    img = draw(caustics, 0, 0, -1);
    EXPECT_PIXEL(img, 16, 32, 224, 224, 224, __LINE__);
    EXPECT_PIXEL(img, 48, 32, 160, 160, 160, __LINE__);
}

void TestShaderMaskExpressions(UrGLBackend& b) {
    Begin(b, 0, 0, 0);
    MaterialDesc m = Flat();
    m.mode = MaterialMode::Shader;
    m.useConstantColor = true;
    m.constantColor = {0, 0, 0, 1};
    m.stages[2].hasConstColor = m.stages[4].hasConstColor = true;
    m.stages[2].constColor = {1, 0, 0, 1};
    m.stages[4].constColor = {0, 1, 0, 1};
    m.extraConstColors[0] = {0, 0, 0, 0.5f};
    m.numCombineNodes = 2;
    auto& spec = m.combineNodes[0];
    spec.alphaOp = AlphaOp::Multiply;
    spec.arg1 = spec.arg2 = kExprConstBase;
    auto& emission = m.combineNodes[1];
    emission.alphaOp = AlphaOp::Add;
    emission.arg1 = emission.arg2 = kExprNodeBase;
    m.specMaskExpr = kExprNodeBase;
    m.selfIllumMaskExpr = kExprNodeBase + 1;
    b.SetMaterial(m);
    DrawQuad(b);
    // Half of the green self-illumination and a quarter of the red specular on top of it.
    EXPECT_PIXEL(Read(b), 32, 32, 64, 128, 0, __LINE__);
}

// The alpha of a Shader may be that of another of its pictures or mixes.
void TestShaderAlphaExpression(UrGLBackend& b) {
    MaterialDesc m = Flat(BlendMode::AlphaBlend);
    m.mode = MaterialMode::Shader;
    m.useConstantColor = true;
    m.constantColor = {1, 0, 0, 0.8f};
    m.stages[3].hasConstColor = true;
    m.stages[3].constColor = {0, 1, 0, 0.5f};
    m.extraConstColors[0] = {0, 1, 0, 0.5f};
    m.numCombineNodes = 1;
    m.combineNodes[0].alphaOp = AlphaOp::Multiply;
    m.combineNodes[0].arg1 = m.combineNodes[0].arg2 = kExprConstBase;
    const auto draw = [&](std::int32_t alphaExpr, int red, int line) {
        Begin(b, 0, 0, 255);
        m.alphaExpr = alphaExpr;
        b.SetMaterial(m);
        DrawQuad(b);
        EXPECT_PIXEL(Read(b), 32, 32, red, 0, 255 - red, line);
    };
    draw(kExprUnused, 204, __LINE__);
    draw(kExprStageBase + 3, 128, __LINE__);
    draw(kExprNodeBase, 64, __LINE__);
    m.alphaTest = true;
    m.alphaRef = 77;
    draw(kExprStageBase + 3, 128, __LINE__);
    draw(kExprNodeBase, 0, __LINE__);
    m.alphaTest = false;
    // Like the result of a mix it stops at 1, before a tint makes it less.
    m.extraConstColors[0].a = 2.0f;
    m.hasColorMod = true;
    m.colorModTint.a = 0.5f;
    draw(kExprNodeBase, 128, __LINE__);
    draw(kExprConstBase, 128, __LINE__);
    m.extraConstColors[0].a = 0.5f;
    m.colorModTint.a = 1.0f;
    m.hasColorMod = false;

    // A picture that is not there would read as white. The surface keeps its own alpha instead,
    // also when a step of a mix needs that picture.
    m.stages[3] = TexStageDesc{};
    m.stages[3].isValid = true;
    m.stages[3].texCacheId = 19946; // never uploaded
    draw(kExprStageBase + 3, 204, __LINE__);
    CombineNode& mix = m.combineNodes[0];
    mix.arg1 = kExprStageBase + 3;
    draw(kExprNodeBase, 204, __LINE__);
    mix.alphaOp = AlphaOp::Add;
    draw(kExprNodeBase, 204, __LINE__);
    mix.alphaOp = AlphaOp::UseAlphaMat1;
    draw(kExprNodeBase, 204, __LINE__);
    // Only the pictures that the alpha comes from count.
    mix.alphaOp = AlphaOp::UseAlphaMat2;
    draw(kExprNodeBase, 128, __LINE__);
    std::swap(mix.arg1, mix.arg2);
    draw(kExprNodeBase, 204, __LINE__);
    mix.alphaOp = AlphaOp::UseAlphaMat1;
    draw(kExprNodeBase, 128, __LINE__);
    mix.alphaOp = AlphaOp::Multiply;
    draw(kExprNodeBase, 204, __LINE__);
    mix.alphaOp = AlphaOp::UseMask;
    mix.mask = kExprStageBase + 3;
    draw(kExprNodeBase, 204, __LINE__);
    mix.mask = kExprConstBase;
    draw(kExprNodeBase, 128, __LINE__);
    // The same one step further on.
    m.numCombineNodes = 2;
    m.combineNodes[1].alphaOp = AlphaOp::UseAlphaMat1;
    m.combineNodes[1].arg1 = kExprNodeBase;
    m.combineNodes[1].arg2 = kExprStageBase + 3;
    draw(kExprNodeBase + 1, 128, __LINE__);
    mix.mask = kExprStageBase + 3;
    draw(kExprNodeBase + 1, 204, __LINE__);
}

void TestCombinerTree(UrGLBackend& b) {
    Begin(b, 0, 0, 0);
    MaterialDesc m = Flat();
    m.mode = MaterialMode::Combiner;
    m.extraConstColors[0] = Color4f{0.8f, 0.4f, 0.2f, 1.0f};
    m.extraConstColors[1] = Color4f{0.5f, 0.5f, 1.0f, 1.0f};
    m.extraConstColors[2] = Color4f{0.1f, 0.2f, 0.3f, 0.0f};
    m.numCombineNodes = 2;
    m.combineNodes[0].op = CombineOp::Multiply;
    m.combineNodes[0].arg1 = kExprConstBase;
    m.combineNodes[0].arg2 = kExprConstBase + 1;
    m.combineNodes[1].op = CombineOp::Add;
    m.combineNodes[1].arg1 = kExprNodeBase;
    m.combineNodes[1].arg2 = kExprConstBase + 2;
    m.combinerExprRef = kExprNodeBase + 1;
    b.SetMaterial(m);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 128, 102, 128, __LINE__);

    // UE2 CO_Add_With_Mask_Modulation (direct Combiner path): m1.rgb * maskVal + m2.rgb.
    // Matches AS_Vehicles_TX.SpaceFighter_Skaarj*_C (m1 = envmap, m2 = diffuse, mask = m2.a):
    // when mask.a == 0 (matte green pipes), m1 contributes 0 and m2 stays unattenuated.
    Begin(b, 0, 0, 0);
    MaterialDesc addMask = Flat();
    addMask.mode = MaterialMode::Combiner;
    addMask.combineOp = CombineOp::AddWithMaskMod;
    addMask.alphaOp = AlphaOp::UseAlphaMat1;
    addMask.stages[0].hasConstColor = true;
    addMask.stages[0].constColor = Color4f{1.0f, 1.0f, 1.0f, 1.0f};
    addMask.stages[1].hasConstColor = true;
    addMask.stages[1].constColor = Color4f{0.0f, 0.6f, 0.2f, 0.0f};
    addMask.stages[2].hasConstColor = true;
    addMask.stages[2].constColor = Color4f{0.0f, 0.6f, 0.2f, 0.0f};
    // Stale modulate2X on non-Multiply ops must be ignored (matches stock OpenGLDrv.so / D3D).
    addMask.modulate2X = true;
    b.SetMaterial(addMask);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 0, 153, 51, __LINE__);

    // CO_Add_With_Mask_Modulation with InvertMask and Material2 as the mask (node expression path).
    Begin(b, 0, 0, 0);
    MaterialDesc addMaskExpr = Flat();
    addMaskExpr.mode = MaterialMode::Combiner;
    addMaskExpr.extraConstColors[0] = Color4f{0.4f, 0.0f, 0.8f, 1.0f};
    addMaskExpr.extraConstColors[1] = Color4f{0.1f, 0.2f, 0.0f, 0.25f};
    addMaskExpr.numCombineNodes = 1;
    addMaskExpr.combineNodes[0].op = CombineOp::AddWithMaskMod;
    addMaskExpr.combineNodes[0].invertMask = true;
    addMaskExpr.combineNodes[0].marks = kCombineInvertAlpha2; // 1 - 0.25 = 0.75
    addMaskExpr.combineNodes[0].arg1 = kExprConstBase;
    addMaskExpr.combineNodes[0].arg2 = kExprConstBase + 1;
    addMaskExpr.combineNodes[0].mask = kExprConstBase + 1;
    addMaskExpr.combinerExprRef = kExprNodeBase;
    b.SetMaterial(addMaskExpr);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 102, 51, 153, __LINE__);

    // UE2 CO_Subtract evaluates Material2 - Material1 (verified against OpenGLDrv.so).
    Begin(b, 0, 0, 0);
    MaterialDesc sub = Flat();
    sub.mode = MaterialMode::Combiner;
    sub.combineOp = CombineOp::Subtract;
    sub.stages[0].hasConstColor = true;
    sub.stages[0].constColor = Color4f{0.2f, 0.4f, 0.1f, 1.0f};
    sub.stages[1].hasConstColor = true;
    sub.stages[1].constColor = Color4f{0.8f, 0.6f, 0.5f, 1.0f};
    b.SetMaterial(sub);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 153, 51, 102, __LINE__);

    // Modulate2X still scales CO_Multiply.
    Begin(b, 0, 0, 0);
    MaterialDesc mul2x = Flat();
    mul2x.mode = MaterialMode::Combiner;
    mul2x.combineOp = CombineOp::Multiply;
    mul2x.modulate2X = true;
    mul2x.stages[0].hasConstColor = true;
    mul2x.stages[0].constColor = Color4f{0.25f, 0.5f, 0.4f, 1.0f};
    mul2x.stages[1].hasConstColor = true;
    mul2x.stages[1].constColor = Color4f{0.5f, 0.5f, 0.5f, 1.0f};
    b.SetMaterial(mul2x);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 64, 128, 102, __LINE__);
}

void TestRenderTarget(UrGLBackend& b) {
    constexpr std::uint64_t kRt = 100;
    Begin(b, 0, 0, 0);
    CHECK(b.EnsureRenderTarget(kRt, 32, 32));
    CHECK(b.SetRenderTarget(kRt, 32, 32));
    b.Clear(true, 1.0f, 0.0f, 1.0f, 1.0f, true, 1.0f, true, 0);
    QuadDesc top; // also checks the offscreen flip: this must sample back at the top
    top.y0 = 0.0f;
    top.color = kGreen;
    DrawQuad(b, top);
    b.ResolveRenderTarget(kRt);
    CHECK(b.SetRenderTarget(0, 0, 0));
    b.SetMaterial(Textured(kRt));
    DrawQuad(b);
    const Image img = Read(b);
    EXPECT_PIXEL(img, 32, 12, 0, 255, 0, __LINE__);
    EXPECT_PIXEL(img, 32, 52, 255, 0, 255, __LINE__);

    Begin(b, 0, 0, 0);
    b.SetViewport(9, 13, 24, 16);
    CHECK(b.SetRenderTarget(kRt, 32, 32));
    CHECK(b.SetRenderTarget(0, 0, 0));
    DrawQuad(b);
    const Image pip = Read(b);
    EXPECT_PIXEL(pip, 9, 13, 255, 255, 255, __LINE__);
    EXPECT_PIXEL(pip, 32, 28, 255, 255, 255, __LINE__);
    EXPECT_PIXEL(pip, 8, 13, 0, 0, 0, __LINE__);
    EXPECT_PIXEL(pip, 33, 28, 0, 0, 0, __LINE__);
    EXPECT_PIXEL(pip, 9, 12, 0, 0, 0, __LINE__);
    EXPECT_PIXEL(pip, 32, 29, 0, 0, 0, __LINE__);
}

Mat4 MakePerspectiveZ(bool positiveZ, float zNear, float zFar) {
    Mat4 p{};
    p.m[0] = 1.0f;
    p.m[5] = 1.0f;
    const float A = (zFar + zNear) / (zFar - zNear);
    const float C = (-2.0f * zFar * zNear) / (zFar - zNear);
    if (positiveZ) {
        p.m[10] = A;
        p.m[11] = 1.0f;
        p.m[14] = C;
        p.m[15] = 0.0f;
    } else {
        p.m[10] = -A;
        p.m[11] = -1.0f;
        p.m[14] = C;
        p.m[15] = 0.0f;
    }
    return p;
}

// D3D-style [0,1] clip-Z perspective matrix (as UT2004 submits to CameraToScreen).
Mat4 MakeD3DPerspectiveZ(float zNear, float zFar) {
    Mat4 p{};
    p.m[0] = 1.0f;
    p.m[5] = 1.0f;
    p.m[10] = zFar / (zFar - zNear);
    p.m[11] = 1.0f;
    p.m[14] = (-zFar * zNear) / (zFar - zNear);
    p.m[15] = 0.0f;
    return p;
}

void TestPostProcess(UrGLBackend& b) {
    const auto square = [&b](bool perspective = false) {
        Begin(b, 0, 0, 0);
        if (perspective) {
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
            QuadDesc q{-0.5f, -0.5f, 0.5f, 0.5f, 2.0f, kWhite};
            DrawQuad(b, q);
        } else {
            QuadDesc q;
            q.x0 = q.y0 = -0.25f;
            q.x1 = q.y1 = 0.25f;
            DrawQuad(b, q);
        }
    };
    // Partially covered pixels along a slanted edge only exist with multisampling.
    const auto edgePixels = [&b] {
        Begin(b, 0, 0, 0);
        DrawTriangles(b, {MakeVertex(-0.8f, -0.8f, 0.0f, kWhite, 0.0f, 0.0f),
                          MakeVertex(0.8f, -0.8f, 0.0f, kWhite, 0.0f, 0.0f),
                          MakeVertex(-0.8f, 0.65f, 0.0f, kWhite, 0.0f, 0.0f)});
        const Image img = Read(b);
        int partial = 0;
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const int r = img.At(x, y).r;
                if (r > 20 && r < 235) ++partial;
            }
        }
        b.EndFrame();
        return partial;
    };

    square();
    EXPECT_PIXEL(Read(b), 42, 32, 0, 0, 0, __LINE__);
    CHECK(edgePixels() == 0);

    b.SetMsaaSamples(4);
    CHECK(edgePixels() > 0);
    b.SetBloom(true, 0.7f, 0.8f);
    square(true);
    const Image mid = Read(b); // composited on demand
    b.EndFrame();
    // Wipe default FBO 0 after EndFrame() so ReadPixels must return the saved copy, not FBO 0.
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    const Image presented = Read(b);
    for (const Image* img : {&mid, &presented}) {
        EXPECT_PIXEL(*img, 32, 32, 255, 255, 255, __LINE__);
        CHECK(img->At(42, 32).r > 2);
        CHECK(img->At(21, 32).r > 2);
        CHECK(img->At(2, 2).r <= 2);
    }
    b.SetMsaaSamples(0);
    b.SetBloom(false, 0.7f, 0.8f);

    const auto gray = [&b](float gamma) {
        b.SetColorCorrection(0.5f, 0.5f, gamma);
        Begin(b, 0, 0, 0);
        QuadDesc q;
        q.color = 0xff808080u;
        DrawQuad(b, q);
        b.EndFrame();
        return Read(b);
    };
    EXPECT_PIXEL(gray(2.0f), 32, 32, 181, 181, 181, __LINE__);
    EXPECT_PIXEL(gray(1.0f), 32, 32, 128, 128, 128, __LINE__);
    square();
    const Image plain = Read(b);
    EXPECT_PIXEL(plain, 32, 32, 255, 255, 255, __LINE__);
    EXPECT_PIXEL(plain, 42, 32, 0, 0, 0, __LINE__);
}

void TestStateAndResources(UrGLBackend& b) {
    // Push/Pop restores transform, clip and material.
    Begin(b, 0, 0, 255);
    Mat4 moved = Mat4::Identity();
    moved.m[12] = 0.5f;
    b.SetTransform(TransformType::LocalToWorld, moved);
    b.SetClipPlane(true, 1.0f, 0.0f, 0.0f, 0.0f);
    b.PushState();
    CHECK(b.StateDepth() == 1);
    b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
    b.SetClipPlane(false, 0.0f, 0.0f, 0.0f, 0.0f);
    b.SetMaterial(Flat(BlendMode::Translucent));
    b.PopState();
    CHECK(b.StateDepth() == 0);
    CHECK(b.State().model.m[12] == 0.5f);
    CHECK(b.State().clipPlaneEnabled);
    CHECK(b.State().material.blendMode == BlendMode::Overwrite);
    QuadDesc q;
    q.x0 = q.y0 = -0.25f;
    q.x1 = q.y1 = 0.25f;
    q.color = kRed;
    DrawQuad(b, q);
    Image img = Read(b);
    EXPECT_PIXEL(img, 48, 32, 255, 0, 0, __LINE__);
    EXPECT_PIXEL(img, 32, 32, 0, 0, 255, __LINE__);

    // DrawDynQuads from scratch memory: position, color, uv.
    struct DynVertex {
        float pos[3];
        std::uint32_t color;
        float uv[2];
    };
    const DynVertex dyn[4] = {{{-0.5f, 0.5f, 0.0f}, kGreen, {0.0f, 0.0f}},
                              {{0.5f, 0.5f, 0.0f}, kGreen, {1.0f, 0.0f}},
                              {{0.5f, -0.5f, 0.0f}, kGreen, {1.0f, 1.0f}},
                              {{-0.5f, -0.5f, 0.0f}, kGreen, {0.0f, 1.0f}}};
    Begin(b, 0, 0, 0);
    std::uint8_t* scratch = nullptr;
    const int granted = b.LockScratch(&scratch, 4, static_cast<int>(sizeof(DynVertex)));
    CHECK(granted == 4 && scratch != nullptr);
    if (granted == 4 && scratch) std::memcpy(scratch, dyn, sizeof(dyn));
    b.UnlockScratch();
    b.DrawDynQuads(1, static_cast<std::int32_t>(sizeof(DynVertex)), 0x01u | 0x04u | 0x10u);
    img = Read(b);
    EXPECT_PIXEL(img, 32, 32, 0, 255, 0, __LINE__);
    EXPECT_PIXEL(img, 2, 2, 0, 0, 0, __LINE__);

    // Cached vertex/index buffers, then FlushResource / FlushAllResources.
    const Vertex verts[4] = {MakeVertex(-0.5f, 0.5f, 0.0f, kRed, 0.0f, 0.0f),
                             MakeVertex(0.5f, 0.5f, 0.0f, kRed, 1.0f, 0.0f),
                             MakeVertex(0.5f, -0.5f, 0.0f, kRed, 1.0f, 1.0f),
                             MakeVertex(-0.5f, -0.5f, 0.0f, kRed, 0.0f, 1.0f)};
    const std::uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
    Begin(b, 0, 0, 0);
    const GLuint vbo = b.UploadVertexBuffer(200, 1, verts, sizeof(verts));
    const GLuint ibo = b.UploadIndexBuffer(201, 1, indices, sizeof(indices), 2);
    CHECK(vbo != 0 && ibo != 0);
    CHECK(UploadSolid(b, 202, 255, 255, 255) != 0);
    b.BindVertexStreams(VertexLayout(200, vbo, 0));
    b.BindIndexBuffer(201, ibo, 2, 0);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 3);
    EXPECT_PIXEL(Read(b), 32, 32, 255, 0, 0, __LINE__);
    for (std::uint64_t id : {200u, 201u, 202u}) {
        CHECK(b.ResourceCached(id));
        b.FlushResource(id);
        CHECK(!b.ResourceCached(id));
    }
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 3); // must be skipped safely
    CHECK(UploadSolid(b, 203, 255, 255, 255) != 0);
    b.FlushAllResources();
    CHECK(!b.ResourceCached(203));

    for (const auto& size : {Rect{0, 0, 64, 64}, Rect{0, 0, 96, 48}, Rect{0, 0, 64, 64}}) {
        b.Resize(size.w, size.h);
        CHECK(b.Width() == size.w && b.Height() == size.h);
        b.BeginFrame(size.w, size.h);
        b.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, true, 0);
        b.SetMaterial(Flat());
        DrawQuad(b);
        b.EndFrame();
    }
    EXPECT_PIXEL(Read(b), 32, 32, 255, 255, 255, __LINE__);
}

void TestPhase32Shading(UrGLBackend& b) {
    // 1. Split Stock vs PBR shader programs switch cleanly per draw (PBR compiles lazily on demand).
    CHECK(b.ShaderHandle() != 0);
    Begin(b, 0, 0, 0);
    b.SetMaterial(Flat());
    DrawQuad(b);
    CHECK(b.ActiveProgramHandle() == b.ShaderHandle());

    UploadPbrTextures(b);
    Begin(b, 0, 0, 0);
    b.SetMaterial(Pbr(kAlbedo, kFlatN, kOrmSmooth));
    DrawLit(b, kWhite);
    CHECK(b.PbrShaderHandle() != 0 && b.ShaderHandle() != b.PbrShaderHandle());
    CHECK(b.ActiveProgramHandle() == b.PbrShaderHandle());

    Begin(b, 0, 0, 0);
    b.SetMaterial(Flat());
    DrawQuad(b);
    CHECK(b.ActiveProgramHandle() == b.ShaderHandle());

    // 2. _D diffuse replacement stays on Stock shader and preserves alpha in stage 1.
    const std::uint8_t hiResGreen[16] = {0, 220, 0, 255, 0, 220, 0, 255,
                                         0, 220, 0, 255, 0, 220, 0, 255};
    const std::uint8_t origAlphaMask[16] = {0, 0, 255, 255, 0, 0, 255, 0,
                                            0, 0, 255, 255, 0, 0, 255, 0};
    CHECK(Upload(b, 300, 2, 2, TexFormat::RGBA8, hiResGreen, sizeof(hiResGreen)) != 0);
    CHECK(Upload(b, 301, 2, 2, TexFormat::RGBA8, origAlphaMask, sizeof(origAlphaMask)) != 0);
    Begin(b, 0, 0, 200);
    MaterialDesc diffMat = Textured(300);
    diffMat.stages[1].isValid = true;
    diffMat.stages[1].texCacheId = 301;
    diffMat.alphaTest = true;
    diffMat.alphaRef = 127;
    b.SetMaterial(diffMat);
    DrawQuad(b);
    CHECK(b.ActiveProgramHandle() == b.ShaderHandle());
    const Image diffImg = Read(b);
    EXPECT_PIXEL(diffImg, 16, 32, 0, 220, 0, __LINE__);
    EXPECT_PIXEL(diffImg, 48, 32, 0, 0, 200, __LINE__);

    // 3. POM height displacement: height=255 matches no-height bit-for-bit; height=0 shifts UV.
    const std::uint8_t splitRedBlue[16] = {0, 0, 255, 255, 255, 0, 0, 255,
                                           0, 0, 255, 255, 255, 0, 0, 255};
    const std::uint8_t ormHeight255[16] = {0, 140, 255, 255, 0, 140, 255, 255,
                                           0, 140, 255, 255, 0, 140, 255, 255};
    const std::uint8_t ormHeight0[16] = {0, 140, 255, 0, 0, 140, 255, 0,
                                         0, 140, 255, 0, 0, 140, 255, 0};
    CHECK(Upload(b, 302, 2, 2, TexFormat::RGBA8, splitRedBlue, sizeof(splitRedBlue)) != 0);
    CHECK(Upload(b, 303, 2, 2, TexFormat::RGBA8, ormHeight255, sizeof(ormHeight255)) != 0);
    CHECK(Upload(b, 304, 2, 2, TexFormat::RGBA8, ormHeight0, sizeof(ormHeight0)) != 0);
    const auto drawPom = [&](std::uint64_t ormId, std::uint8_t channels, bool pomOn) {
        b.SetPom(pomOn, 0.08f);
        Begin(b, 0, 0, 0);
        // Place camera at world (+0.8, 0, -0.5) while quad spans [-1, +1] (seam at x = 0),
        // giving a strong grazing tangent view angle right across the red/blue seam.
        Mat4 view = Mat4::Identity();
        view.m[12] = -0.8f;
        view.m[14] = 0.5f;
        b.SetTransform(TransformType::WorldToCamera, view);
        MaterialDesc m = Pbr(302, kFlatN, ormId);
        m.noSmooth = true;
        m.ormChannels = channels;
        b.SetMaterial(m);
        DrawQuad(b);
        return Read(b);
    };
    const Image pomOff = drawPom(303, 7, false);
    const Image pomFlat255 = drawPom(303, 7 | 8, true);
    CHECK(pomOff.bgra == pomFlat255.bgra); // height 255 matches no-height identically
    const Image pomDeep0 = drawPom(304, 7 | 8, true);
    // At the seam around x=30 (just left of the red/blue border), POM shifts UV into the right half.
    int pomDiffCount = 0;
    for (int x = 0; x < 64; ++x) {
        const Rgb a = pomFlat255.At(x, 32);
        const Rgb c = pomDeep0.At(x, 32);
        if (std::abs(a.r - c.r) > 30 || std::abs(a.b - c.b) > 30) ++pomDiffCount;
    }
    CHECK(pomDiffCount > 0);
    b.SetPom(false, 0.035f);

    // 4. Specular AA: flat normal unchanged; high-frequency alternating peak/tilted normals
    //    reduce harsh specular sparkle when SpecularAA is enabled.
    std::vector<std::uint8_t> checkerN(64 * 64 * 4);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const bool odd = ((x + y) & 1) != 0;
            const std::size_t off = static_cast<std::size_t>(y * 64 + x) * 4;
            checkerN[off + 0] = odd ? 255 : 210; // B = Z
            checkerN[off + 1] = 128;             // G = Y
            checkerN[off + 2] = odd ? 128 : 230; // R = X: alternates peak highlight vs tilted
            checkerN[off + 3] = 255;
        }
    }
    CHECK(Upload(b, 305, 64, 64, TexFormat::RGBA8, checkerN.data(), checkerN.size()) != 0);
    const auto renderSpecAA = [&](std::uint64_t normalId, bool aaOn) {
        b.SetSpecularAA(aaOn);
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.directional = true;
        light.direction = Vec3{0.0f, 0.0f, 1.0f};
        light.color = Vec3{0.8f, 0.8f, 0.8f};
        b.SetLight(0, light);
        MaterialDesc m = Pbr(kAlbedo, normalId, kOrmSmooth);
        m.roughness = 0.2f;
        m.metallic = 1.0f;
        m.ormChannels = 0; // use scalar glossy metal so specular sparkle is prominent
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        return Read(b);
    };
    const Image flatAaOff = renderSpecAA(kFlatN, false);
    const Image flatAaOn = renderSpecAA(kFlatN, true);
    CHECK(flatAaOff.bgra == flatAaOn.bgra); // flat surface bit-exact
    const Image bumpAaOff = renderSpecAA(305, false);
    const Image bumpAaOn = renderSpecAA(305, true);
    // At center-adjacent peak pixel (33, 32) where N == H == (0,0,-1), Specular AA clamps
    // the grazing-adjacent normal variance and damps the blinding GGX specular spike.
    CHECK(bumpAaOff.At(33, 32).g > 200);
    CHECK(bumpAaOn.At(33, 32).g + 40 < bumpAaOff.At(33, 32).g);
    b.SetSpecularAA(true);

    // 5. Soft Skin Wrap Lighting: terminator light (dot(n, ldir) = -0.15) wraps warm on skin only.
    const auto renderTerminator = [&](bool bareSkin, bool scatter) {
        b.SetSkinScatter(scatter);
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.directional = true;
        // Normal is (0,0,-1); ldir = -direction. Setting direction=(0.988, 0, -0.15) gives
        // ldir=(-0.988, 0, +0.15) -> dot(n, ldir) = -0.15 (inside shadow terminator!).
        light.direction = Vec3{0.988f, 0.0f, -0.15f};
        light.color = Vec3{1.0f, 1.0f, 1.0f};
        b.SetLight(0, light);
        MaterialDesc m = Pbr(kAlbedo, kFlatN, kOrmRough);
        m.bareSkinMatte = bareSkin;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        return Read(b).At(32, 32);
    };
    const Rgb nonSkinTerm = renderTerminator(false, true);
    const Rgb skinNoScatter = renderTerminator(true, false);
    const Rgb skinWrapped = renderTerminator(true, true);
    CHECK(nonSkinTerm.r == 0 && nonSkinTerm.g == 0 && nonSkinTerm.b == 0);
    CHECK(skinNoScatter.r == 0 && skinNoScatter.g == 0 && skinNoScatter.b == 0);
    CHECK(skinWrapped.r > skinWrapped.g && skinWrapped.g > skinWrapped.b && skinWrapped.b > 0);
    b.SetSkinScatter(true);

    // 6. Ambient Hemisphere IBL fallback: sky vs ground tint on glossy metallic PBR; normal-only
    //    and unlit surfaces unchanged.
    const auto renderIbl = [&](bool iblOn, Vec3 up, bool hasRm, bool lit = true, bool unlitFlag = false) {
        b.SetAmbientIbl(iblOn);
        Begin(b, 0, 0, 0);
        b.SetUpVector(up);
        b.SetLighting(lit, false, false, 0, false);
        b.SetAmbientLight({0.25f, 0.25f, 0.25f, 1.0f});
        MaterialDesc m = Pbr(kAlbedo, kFlatN, kOrmSmooth);
        m.ormChannels = 0; // use scalar roughness/metallic cleanly
        m.hasPbrRm = hasRm;
        m.unlit = unlitFlag;
        m.roughness = 0.1f;
        m.metallic = 1.0f;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        return Read(b).At(32, 32);
    };
    const Rgb iblOff = renderIbl(false, {0.0f, 0.0f, -1.0f}, true);
    const Rgb iblSky = renderIbl(true, {0.0f, 0.0f, -1.0f}, true);   // reflect(-V,n)=(0,0,-1) == up -> sky
    const Rgb iblGround = renderIbl(true, {0.0f, 0.0f, 1.0f}, true); // opposite up -> ground
    CHECK(iblSky.b > iblOff.b + 10);
    CHECK(iblSky.b > iblGround.b + 5); // sky reflection is brighter/cooler than ground
    const Rgb normOnlyOff = renderIbl(false, {0.0f, 0.0f, -1.0f}, false);
    const Rgb normOnlyOn = renderIbl(true, {0.0f, 0.0f, -1.0f}, false);
    CHECK(normOnlyOff.r == normOnlyOn.r && normOnlyOff.g == normOnlyOn.g &&
          normOnlyOff.b == normOnlyOn.b);
    // Unlit draw (no lights enabled, or mat.unlit=true) must suppress Ambient IBL completely.
    const Rgb unlitIblOff = renderIbl(false, {0.0f, 0.0f, -1.0f}, true, false, false);
    const Rgb unlitIblOn = renderIbl(true, {0.0f, 0.0f, -1.0f}, true, false, false);
    CHECK(unlitIblOff.r == unlitIblOn.r && unlitIblOff.g == unlitIblOn.g &&
          unlitIblOff.b == unlitIblOn.b);
    const Rgb flagUnlitOff = renderIbl(false, {0.0f, 0.0f, -1.0f}, true, true, true);
    const Rgb flagUnlitOn = renderIbl(true, {0.0f, 0.0f, -1.0f}, true, true, true);
    CHECK(flagUnlitOff.r == flagUnlitOn.r && flagUnlitOff.g == flagUnlitOn.g &&
          flagUnlitOff.b == flagUnlitOn.b);
    b.SetAmbientIbl(false);

    // 7. 4-Tap Bicubic Lightmap Filtering: smooth C1 difference vs bilinear, zero ringing,
    //    strict chart-bounds clamping (zero atlas bleed), and allowBicubic=false fallback.
    std::uint8_t lmDot[4 * 4 * 4]; // one black dot at (1, 1), white around it
    for (int i = 0; i < 64; ++i) lmDot[i] = (i / 4 == 5 && i % 4 != 3) ? 0 : 255;
    CHECK(Upload(b, 306, 4, 4, TexFormat::RGBA8, lmDot, sizeof(lmDot)) != 0);
    const auto renderLm = [&](bool bicubic, bool allowBicubic = true, bool clampBounds = false) {
        b.SetBicubicLightmaps(bicubic);
        Begin(b, 0, 0, 0);
        b.SetLighting(false, true, false, 306, false, allowBicubic);
        if (clampBounds) b.SetLightmapBounds(0.25f, 0.25f, 0.5f, 0.5f);
        b.SetMaterial(Flat());
        QuadDesc q;
        q.u0 = q.u1 = 0.375f;
        q.v0 = q.v1 = 0.375f; // exact center of the black texel: bilinear=0, B-spline blends neighbors!
        DrawQuad(b, q);
        return Read(b).At(32, 32).r;
    };
    const int lmLinear = renderLm(false);
    const int lmBicubic = renderLm(true);
    const int lmClamped = renderLm(true, true, true);
    const int lmAtlasedOff = renderLm(true, false, false);
    CHECK(lmLinear == 0 && lmBicubic > 20 && lmBicubic < 160);
    CHECK(lmClamped == 0);    // chart bounds prevent bleeding from adjacent white texels
    CHECK(lmAtlasedOff == 0); // allowBicubic=false disables bicubic cleanly

    // 8. POM with degenerate rank-one UV (u0 == u1): cotangentFrame rejects cleanly without NaN/crash.
    b.SetPom(true, 0.08f);
    Begin(b, 0, 0, 0);
    MaterialDesc degPom = Pbr(302, kFlatN, 304);
    degPom.ormChannels = 7 | 8;
    b.SetMaterial(degPom);
    QuadDesc degQ;
    degQ.u0 = degQ.u1 = 0.25f; // rank-one UV: du/dx = du/dy = 0
    degQ.v0 = 0.0f;
    degQ.v1 = 1.0f;
    DrawQuad(b, degQ);
    const Rgb degPx = Read(b).At(32, 32);
    CHECK(degPx.r > 200 && degPx.b < 30); // left (red) half renders cleanly with zero NaN corruption
    b.SetPom(false, 0.035f);

    // 9. UT99 explicit detail UV (detailUsesTexCoord=true) shifts proportionally with POM.
    const std::uint8_t detHalf[16] = {
        0, 0, 0, 255, 255, 255, 255, 255,
        0, 0, 0, 255, 255, 255, 255, 255,
    };
    CHECK(Upload(b, 307, 2, 2, TexFormat::RGBA8, detHalf, sizeof(detHalf)) != 0);
    const auto drawUt99DetailPom = [&](bool pomOn) {
        b.SetPom(pomOn, 0.08f);
        Begin(b, 0, 0, 0);
        Mat4 view = Mat4::Identity();
        view.m[12] = -0.8f;
        view.m[14] = 0.5f;
        b.SetTransform(TransformType::WorldToCamera, view);
        MaterialDesc m = Pbr(kAlbedo, kFlatN, 304);
        m.ormChannels = 7 | 8;
        m.hasDetail = true;
        m.detailCacheId = 307;
        m.detailUsesTexCoord = true;
        m.detailScale = 1.0f;
        m.detailScaleV = 1.0f;
        m.stages[5].coordSource = 0; // stage 5 reads same UV0 as diffuse
        b.SetMaterial(m);
        DrawQuad(b);
        return Read(b);
    };
    const Image detPomOff = drawUt99DetailPom(false);
    const Image detPomOn = drawUt99DetailPom(true);
    int detDiffCount = 0;
    for (int x = 0; x < 64; ++x) {
        if (std::abs(detPomOff.At(x, 32).g - detPomOn.At(x, 32).g) > 30) ++detDiffCount;
    }
    CHECK(detDiffCount > 0);
    b.SetPom(false, 0.035f);
}

void CheckHdrAndHud(UrGLBackend& b) {
    // 1. HDR unclamping: a 2.0 lit surface must be strictly brighter than a 1.0 surface under
    //    both ACES (mode 1) and AgX (mode 2), and Exposure must scale luminance.
    const auto renderHdrPair = [&](int mode, float exposure) {
        b.SetToneMap(mode, exposure);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        b.SetMsaaSamples(0);
        b.SetSoftParticles(false, 24.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        // Left half: ambient 0.5 * mod2X = 1.0. Right half: ambient 1.0 * mod2X = 2.0 (HDR!).
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.modulateLighting2X = true;
        m.useVertexColor = false;
        b.SetMaterial(m);

        b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
        b.SetLighting(true, false, true, 0, false); // ambient counts only with dynamic lighting
        QuadDesc left{-100.0f, -100.0f, 0.0f, 100.0f, 50.0f, kWhite};
        DrawQuad(b, left);

        b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f});
        QuadDesc right{0.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite};
        DrawQuad(b, right);

        b.EndFrame();
        return Read(b);
    };

    const Image aces1 = renderHdrPair(1, 1.0f);
    const Image agx1 = renderHdrPair(2, 1.0f);
    const Image acesHi = renderHdrPair(1, 2.5f);
    const Image acesLo = renderHdrPair(1, 0.4f);

    // 2.0 HDR right side must exceed 1.0 LDR left side under both ACES and AgX.
    CHECK(aces1.At(48, 32).r > aces1.At(16, 32).r + 10);
    CHECK(agx1.At(48, 32).r > agx1.At(16, 32).r + 10);
    // AgX produces valid in-range non-zero output.
    CHECK(agx1.At(16, 32).r > 100 && agx1.At(16, 32).r < 240);
    CHECK(agx1.At(48, 32).r > 150 && agx1.At(48, 32).r <= 255);
    // Exposure scales luminance.
    CHECK(acesHi.At(16, 32).r > acesLo.At(16, 32).r + 40);

    // 2. Clean HUD separation + affine heuristic + ReadPixels in all 3 phases.
    for (int mode : {1, 2}) {
        b.SetToneMap(mode, 1.0f);
        b.SetBloom(true, 0.8f, 0.8f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        MaterialDesc sceneMat = Flat(BlendMode::Overwrite);
        sceneMat.modulateLighting2X = true;
        b.SetMaterial(sceneMat);
        b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f});
        b.SetLighting(false, true, true, 0, false);
        QuadDesc brightScene{-100.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite};
        DrawQuad(b, brightScene);
        CHECK(b.HasPerspectiveDraw() && !b.InUiPhase());

        // Affine Invisible (skybox portal) and Additive/Translucent/Brighten (corona/spark)
        // must NOT enter the UI phase early.
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        for (BlendMode bm : {BlendMode::Invisible, BlendMode::Additive, BlendMode::Translucent,
                             BlendMode::Brighten}) {
            b.SetMaterial(Flat(bm));
            QuadDesc q{-0.2f, -0.2f, 0.2f, 0.2f, 0.0f, 0xff202020u};
            DrawQuad(b, q);
            CHECK(!b.InUiPhase());
        }

        // ReadPixels BEFORE UI phase must work and must NOT trigger UI phase.
        const Image preUi = Read(b);
        CHECK(!b.InUiPhase());
        CHECK(preUi.At(32, 32).r > 150);

        // Affine AlphaBlend/Overwrite HUD quad MUST trigger UI phase and preserve exact color
        // (un-tonemapped, un-bloomed).
        b.SetMaterial(Flat(BlendMode::Overwrite));
        QuadDesc hud{-0.5f, -0.5f, 0.5f, 0.5f, 0.0f, 0xff8040c0u}; // R=128, G=64, B=192
        DrawQuad(b, hud);
        CHECK(b.InUiPhase());

        // ReadPixels DURING UI phase must show exact HUD color.
        const Image midUi = Read(b);
        EXPECT_PIXEL(midUi, 32, 32, 128, 64, 192, __LINE__, 2);

        // EndFrame + ReadPixels AFTER present must preserve exact HUD color.
        b.EndFrame();
        const Image postPresent = Read(b);
        EXPECT_PIXEL(postPresent, 32, 32, 128, 64, 192, __LINE__, 2);
    }

    // 3. User gamma still applies to HUD pixels in UI phase.
    b.SetToneMap(1, 1.0f);
    b.SetBloom(true, 0.8f, 0.5f);
    b.SetColorCorrection(0.5f, 0.5f, 2.0f);
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
    DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite});
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
    b.SetMaterial(Flat(BlendMode::Overwrite));
    DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 0.0f, 0xff404040u}); // 64/255 ~= 0.25 -> sqrt(0.25)=0.5 -> ~128
    CHECK(b.InUiPhase());
    b.EndFrame();
    EXPECT_PIXEL(Read(b), 32, 32, 128, 128, 128, __LINE__, 4);

    // 4. Menu-only frame (0 perspective draws) skips both tone mapping and bloom.
    for (int mode : {1, 2}) {
        b.SetToneMap(mode, 1.5f);
        b.SetBloom(true, 0.5f, 1.0f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        Begin(b, 0, 0, 0);
        // Affine-only draw: white center square + colored lower strip; no perspective draw.
        b.SetMaterial(Flat(BlendMode::Overwrite));
        DrawQuad(b, QuadDesc{-0.25f, -0.25f, 0.25f, 0.25f, 0.0f, kWhite});
        DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, -0.5f, 0.0f, 0xff8040c0u});
        CHECK(!b.HasPerspectiveDraw());
        b.EndFrame();
        const Image menuImg = Read(b);
        // No bloom halo outside the white square.
        EXPECT_PIXEL(menuImg, 42, 32, 0, 0, 0, __LINE__, 1);
        // Exact un-tonemapped color preserved in lower strip (y=56 is bottom in top-down Read()).
        EXPECT_PIXEL(menuImg, 32, 56, 128, 64, 192, __LINE__, 2);
    }

    // 5. BlendMode::Translucent over a >1.0 HDR surface must NOT darken it (switches to additive
    //    in HDR scene, and restores LDR screen blend cleanly in UI phase).
    {
        b.SetToneMap(1, 1.0f);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        MaterialDesc bgMat = Flat(BlendMode::Overwrite);
        bgMat.modulateLighting2X = true;
        bgMat.useVertexColor = false;
        b.SetMaterial(bgMat);
        b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f});
        b.SetLighting(false, true, true, 0, false); // outputs 2.0 HDR across full viewport
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite});

        // Draw Translucent 0.5 gray over right half only: must brighten (>2.0 -> 2.5), never darken!
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(Flat(BlendMode::Translucent));
        DrawQuad(b, QuadDesc{0.0f, -100.0f, 100.0f, 100.0f, 40.0f, 0xff808080u});
        b.EndFrame();
        const Image hdrTr = Read(b);
        CHECK(hdrTr.At(48, 32).r > hdrTr.At(16, 32).r);
    }

}

void TestPhase33HdrAndHud(UrGLBackend& b) {
    CheckHdrAndHud(b);
    // 6. Linear-space bloom + ACES / AgX stays finite and well-behaved (even at extreme settings)
    //    and produces a clean linear glow without gamma-squared exaggeration or NaN corruption.
    for (int mode : {1, 2}) {
        const auto renderBloomScene = [&](bool bloomOn, float intensity, float exposure) {
            b.SetToneMap(mode, exposure);
            b.SetBloom(bloomOn, 0.8f, intensity);
            b.SetColorCorrection(0.5f, 0.5f, 1.0f);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
            MaterialDesc m = Flat(BlendMode::Overwrite);
            m.modulateLighting2X = true;
            m.useVertexColor = false;
            b.SetMaterial(m);
            b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f});
            b.SetLighting(false, true, true, 0, false); // 2.0 HDR square in center
            DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 2.0f, kWhite});
            b.EndFrame();
            return Read(b);
        };
        const Image noBloom = renderBloomScene(false, 0.0f, 1.0f);
        const Image withBloom = renderBloomScene(true, 0.8f, 1.0f);
        const Image extreme = renderBloomScene(true, 999.0f, 8.0f); // clamped intensity + max exposure
        // No bloom -> adjacent black pixel stays 0; with linear bloom -> visible glow halo.
        CHECK(noBloom.At(42, 32).r == 0);
        CHECK(withBloom.At(42, 32).r > 15 && withBloom.At(42, 32).r < 250);
        // Extreme finite HDR + bloom + exposure stays bright and finite (NaN would zero/corrupt).
        CHECK(extreme.At(32, 32).r > 200 && extreme.At(42, 32).r > 50);
    }

    // 6b. AgX (mode 2) dark-shadow toe: 0.0 stays pure black, dark shadows (0.02, 0.05) stay
    //     strictly non-zero and preserve gradient steps under UT99-like gamma instead of crushing.
    {
        b.SetToneMap(2, 1.0f);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetColorCorrection(0.5f, 0.5f, 1.7f); // UT99-like display gamma
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.useVertexColor = false;
        b.SetMaterial(m);
        b.SetLighting(true, false, false, 0, false);

        // Left strip: 0.02 (previously crushed to 0 by AgX's -0.00232 offset / minEv floor).
        b.SetAmbientLight({0.02f, 0.02f, 0.02f, 1.0f});
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, -20.0f, 100.0f, 50.0f, kWhite});

        // Middle strip: 0.05 (must be strictly brighter than 0.02, preserving shadow gradient).
        b.SetAmbientLight({0.05f, 0.05f, 0.05f, 1.0f});
        DrawQuad(b, QuadDesc{-20.0f, -100.0f, 20.0f, 100.0f, 50.0f, kWhite});

        // Right strip stays cleared black (0.0 -> must remain 0).
        b.EndFrame();
        const Image agxDark = Read(b);
        const Rgb darkLo = agxDark.At(8, 32);
        const Rgb darkHi = agxDark.At(32, 32);
        const Rgb pureBlack = agxDark.At(56, 32);
        CHECK(pureBlack.r == 0 && pureBlack.g == 0 && pureBlack.b == 0);
        CHECK(darkLo.r > 5 && darkLo.g > 5 && darkLo.b > 5);
        CHECK(Near(darkLo.r, darkLo.g, 1) && Near(darkLo.g, darkLo.b, 1));
        CHECK(darkHi.r > darkLo.r + 5);
        CHECK(Near(darkHi.r, darkHi.g, 1) && Near(darkHi.g, darkHi.b, 1));
    }

    // 6c. Letterboxed perspective viewport: bright HDR explosion touching the letterbox border
    //     must NEVER bleed bloom into the top or bottom black letterbox bars.
    for (int mode : {0, 1}) {
        b.SetToneMap(mode, 1.0f);
        b.SetBloom(true, 0.5f, 1.2f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetViewport(0, 16, 64, 32); // top bar y=[0..15], active y=[16..47], bottom bar y=[48..63]
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.modulateLighting2X = true;
        m.useVertexColor = false;
        b.SetMaterial(m);
        b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f});
        b.SetLighting(false, true, true, 0, false); // 2.0 HDR white filling the letterbox band
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite});
        b.EndFrame();
        const Image lb = Read(b);
        // Active band is bright white; letterbox bars remain crisp pure black right up to the border.
        CHECK(lb.At(32, 32).r > 200);
        EXPECT_PIXEL(lb, 32, 15, 0, 0, 0, __LINE__, 0);
        EXPECT_PIXEL(lb, 32, 8, 0, 0, 0, __LINE__, 0);
        EXPECT_PIXEL(lb, 32, 48, 0, 0, 0, __LINE__, 0);
        EXPECT_PIXEL(lb, 32, 56, 0, 0, 0, __LINE__, 0);
    }

    // 7. Resize + toggle back to neutral fast path cleanly.
    b.BeginFrame(32, 32);
    b.EndFrame();
    b.SetToneMap(0, 1.0f);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    b.SetMsaaSamples(0);
    b.SetSoftParticles(false, 24.0f);
    Begin(b, 0, 0, 255);
    DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 0.0f, kRed});
    b.EndFrame();
    EXPECT_PIXEL(Read(b), 32, 32, 255, 0, 0, __LINE__, 1);
    EXPECT_PIXEL(Read(b), 2, 2, 0, 0, 255, __LINE__, 1);
}

void TestPhase33SoftParticles(UrGLBackend& b) {
    for (int msaa : {0, 4}) {
        for (bool positiveZ : {true, false}) {
            const float sign = positiveZ ? 1.0f : -1.0f;
            b.SetMsaaSamples(msaa);
            b.SetBloom(false, 0.8f, 0.5f);
            b.SetToneMap(0, 1.0f);
            b.SetColorCorrection(0.5f, 0.5f, 1.0f);
            b.SetSoftParticles(true, 24.0f);

            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(positiveZ, 1.0f, 1000.0f));

            // Opaque dark-blue wall on left half (x < 0) at |z| = 100; right half is cleared sky.
            MaterialDesc wallMat = Flat(BlendMode::Overwrite);
            wallMat.zTest = true;
            wallMat.zWrite = true;
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, sign * 100.0f, 0xff000040u});

            // Soft additive red particle at |z| = 99 (delta = 1 << 24) across full width.
            MaterialDesc partMat = Flat(BlendMode::Additive);
            partMat.zTest = true;
            partMat.zWrite = false;
            partMat.softParticle = true;
            b.SetMaterial(partMat);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 200.0f, 200.0f, sign * 99.0f, 0xffff0000u});
            CHECK(b.ActiveProgramHandle() == b.SoftShaderHandle());

            b.EndFrame();
            const Image nearImg = Read(b);
            // Near the wall (left half): red is strongly faded out (smoothstep(1/24) ~= 0.005 -> ~1/255).
            CHECK(nearImg.At(16, 32).r < 15);
            CHECK(Near(nearImg.At(16, 32).b, 64, 3));
            // Over cleared sky (right half): red is full brightness (untouched!).
            EXPECT_PIXEL(nearImg, 48, 32, 255, 0, 0, __LINE__, 3);

            // Far in front of wall (|z| = 50, delta = 50 > 24): full brightness on BOTH halves.
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(positiveZ, 1.0f, 1000.0f));
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, sign * 100.0f, 0xff000040u});
            b.SetMaterial(partMat);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 200.0f, 200.0f, sign * 50.0f, 0xffff0000u});
            b.EndFrame();
            const Image farImg = Read(b);
            EXPECT_PIXEL(farImg, 16, 32, 255, 0, 64, __LINE__, 3);
            EXPECT_PIXEL(farImg, 48, 32, 255, 0, 0, __LINE__, 3);

            // AlphaBlend soft particle near wall also fades cleanly via alpha.
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(positiveZ, 1.0f, 1000.0f));
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, sign * 100.0f, 0xff000080u});
            MaterialDesc alphaPart = partMat;
            alphaPart.blendMode = BlendMode::AlphaBlend;
            b.SetMaterial(alphaPart);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 200.0f, 200.0f, sign * 99.0f, 0xff00ff00u});
            b.EndFrame();
            const Image alphaImg = Read(b);
            CHECK(alphaImg.At(16, 32).g < 15 && Near(alphaImg.At(16, 32).b, 128, 5));
            EXPECT_PIXEL(alphaImg, 48, 32, 0, 255, 0, __LINE__, 3);

            // Non-soft / opaque / HUD draws remain completely untouched near the wall.
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(positiveZ, 1.0f, 1000.0f));
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, sign * 100.0f, 0xff000040u});
            MaterialDesc nonSoft = partMat;
            nonSoft.softParticle = false;
            b.SetMaterial(nonSoft);
            DrawQuad(b, QuadDesc{-200.0f, -200.0f, 200.0f, 200.0f, sign * 99.0f, 0xffff0000u});
            CHECK(b.ActiveProgramHandle() == b.ShaderHandle());
            b.EndFrame();
            EXPECT_PIXEL(Read(b), 16, 32, 255, 0, 64, __LINE__, 3);
        }
    }

    // D3D-style [0,1] clip-Z projection matrix (matching UT2004) + interleaved opaque zWrite
    // invalidation + affine exclusion.
    b.SetMsaaSamples(0);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetToneMap(0, 1.0f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    b.SetSoftParticles(true, 24.0f);
    {
        const Mat4 d3dProj = MakeD3DPerspectiveZ(1.0f, 1000.0f);
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        MaterialDesc partMat = Flat(BlendMode::Additive);
        partMat.zTest = true;
        partMat.zWrite = false;
        partMat.softParticle = true;

        // 1. D3D-style projection: fades near wall (left half) and stays full over sky (right).
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, d3dProj);
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, 100.0f, 0xff000040u});
        b.SetMaterial(partMat);
        DrawQuad(b, QuadDesc{-200.0f, -200.0f, 200.0f, 200.0f, 99.0f, 0xffff0000u});
        CHECK(b.ActiveProgramHandle() == b.SoftShaderHandle());
        b.EndFrame();
        const Image d3dNear = Read(b);
        CHECK(d3dNear.At(16, 32).r < 15 && Near(d3dNear.At(16, 32).b, 64, 3));
        EXPECT_PIXEL(d3dNear, 48, 32, 255, 0, 0, __LINE__, 3);

        // 2. Interleaved opaque zWrite draw invalidates cached soft-particle depth snapshot so a
        //    second soft particle fades against the newly drawn right-half wall.
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, d3dProj);
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, 100.0f, 0xff000040u});
        // First soft particle populates softDepthValid_ while right half is still cleared sky.
        b.SetMaterial(partMat);
        DrawQuad(b, QuadDesc{-200.0f, -200.0f, 0.0f, 200.0f, 99.0f, 0xff00ff00u});
        // Interleaved opaque wall on the right half writes depth -> must invalidate snapshot!
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{0.0f, -200.0f, 200.0f, 200.0f, 100.0f, 0xff000040u});
        // Second soft particle on the right half at z=99 must fade against the new right wall.
        b.SetMaterial(partMat);
        DrawQuad(b, QuadDesc{0.0f, -200.0f, 200.0f, 200.0f, 99.0f, 0xffff0000u});
        b.EndFrame();
        const Image inter = Read(b);
        CHECK(inter.At(48, 32).r < 15 && Near(inter.At(48, 32).b, 64, 3));

        // 3. Affine draw with softParticle=true is excluded from soft-particle shader.
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(partMat);
        DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 0.0f, 0xffff0000u});
        CHECK(b.ActiveProgramHandle() == b.ShaderHandle());
        b.EndFrame();
    }

    b.SetMsaaSamples(0);
    b.SetSoftParticles(false, 24.0f);
}

void TestPhase34Gtao(UrGLBackend& b) {
    const auto resetAll = [&]() {
        b.SetMsaaSamples(0);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetToneMap(0, 1.0f);
        b.SetSoftParticles(false, 24.0f);
        b.SetGtao(false, 0.75f, 24.0f);
        b.SetSsr(false, 1.0f);
        b.SetFxaa(false);
        b.SetSharpen(0.0f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    };

    const auto renderCorner = [&](bool gtaoOn, bool positiveZ, int msaa, bool aoEligible,
                                  float baseDist) {
        resetAll();
        b.SetMsaaSamples(msaa);
        b.SetGtao(gtaoOn, 1.25f, 24.0f);
        Begin(b, 0, 0, 255); // cleared sky = pure blue
        b.SetAoEligible(aoEligible);
        const float sign = positiveZ ? 1.0f : -1.0f;
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(positiveZ, 1.0f, 10000.0f));

        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);

        // Back wall across full width, leaving top strip (y > 0.75 * baseDist) as cleared sky.
        const float span = baseDist * 1.2f;
        const float topY = baseDist * 0.75f;
        DrawQuad(b, QuadDesc{-span, -span, span, topY, sign * baseDist, 0xffc0c0c0u});

        // Protruding foreground step on the right half (x >= 0), 14 units closer (< R=24),
        // creating a 90-degree recessed corner along x = 0 on the back wall.
        const float stepDist = baseDist - 14.0f;
        DrawQuad(b, QuadDesc{0.0f, -span, span, topY, sign * stepDist, 0xffc0c0c0u});

        b.EndFrame();
        return Read(b);
    };

    // 1. +Z and -Z projections, MSAA 0 and 4:
    //    - Recessed corner darkens significantly
    //    - Flat left wall stays within 2/255 of 192
    //    - Cleared top sky stays bit-exact (0, 0, 255)
    //    - +Z and -Z produce matching results
    for (int msaa : {0, 4}) {
        const Image posRef = renderCorner(false, true, msaa, true, 80.0f);
        const Image posAo = renderCorner(true, true, msaa, true, 80.0f);
        const Image negAo = renderCorner(true, false, msaa, true, 80.0f);

        // Corner pixel just left of the step (x=29, y=32): must darken clearly.
        CHECK(posRef.At(29, 32).r == 192);
        CHECK(posAo.At(29, 32).r < 170);
        CHECK(negAo.At(29, 32).r < 170);
        CHECK(Near(posAo.At(29, 32).r, negAo.At(29, 32).r, 4));

        // Flat wall far from step (x=6, y=32): must stay within 2/255 of 192.
        CHECK(Near(posAo.At(6, 32).r, 192, 2));
        CHECK(Near(negAo.At(6, 32).r, 192, 2));

        // Cleared sky at top strip (x=32, y=2): must stay bit-exact (0, 0, 255).
        EXPECT_PIXEL(posAo, 32, 2, 0, 0, 255, __LINE__, 0);
        EXPECT_PIXEL(negAo, 32, 2, 0, 0, 255, __LINE__, 0);
    }

    // 2. Far wall (> 4000 view units): GTAO fades completely out -> unchanged!
    const Image farAo = renderCorner(true, true, 0, true, 4500.0f);
    CHECK(Near(farAo.At(29, 32).r, 192, 1));
    CHECK(Near(farAo.At(6, 32).r, 192, 1));

    // 3. UT99 skybox / child frame (SetAoEligible(false)): completely untouched!
    const Image skyboxAo = renderCorner(true, true, 0, false, 80.0f);
    CHECK(Near(skyboxAo.At(29, 32).r, 192, 1));

    // 4. GTAO ONLY (HDR=0, Bloom=0, FXAA=0, Sharpen=0) + two UT99-style HUD batches calling
    //    BeginUiPhase() while perspective projection stays bound -> AO applied EXACTLY ONCE.
    {
        const Image singleAo = renderCorner(true, true, 0, true, 80.0f);
        resetAll();
        b.SetGtao(true, 1.25f, 24.0f);
        Begin(b, 0, 0, 255);
        const Mat4 persp = MakePerspectiveZ(true, 1.0f, 10000.0f);
        b.SetTransform(TransformType::CameraToScreen, persp);
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        const float baseDist = 80.0f;
        const float span = baseDist * 1.2f;
        const float topY = baseDist * 0.75f;
        DrawQuad(b, QuadDesc{-span, -span, span, topY, baseDist, 0xffc0c0c0u});
        DrawQuad(b, QuadDesc{0.0f, -span, span, topY, baseDist - 14.0f, 0xffc0c0c0u});

        // Two UT99-style HUD batches calling BeginUiPhase() with perspective projection active.
        MaterialDesc hudMat = Flat(BlendMode::Overwrite);
        hudMat.zTest = false;
        hudMat.zWrite = false;
        b.BeginUiPhase();
        CHECK(b.InUiPhase());
        b.SetMaterial(hudMat);
        DrawQuad(b, QuadDesc{-span, topY, -span * 0.5f, span, baseDist, 0xffff8020u});
        b.BeginUiPhase();
        CHECK(b.InUiPhase());
        DrawQuad(b, QuadDesc{span * 0.5f, topY, span, span, baseDist, 0xff20d060u});
        b.EndFrame();
        const Image twoHudAo = Read(b);
        CHECK(twoHudAo.At(29, 32).r == singleAo.At(29, 32).r);
        CHECK(twoHudAo.At(29, 32).r < 170);
        EXPECT_PIXEL(twoHudAo, 4, 2, 255, 128, 32, __LINE__, 0);
        EXPECT_PIXEL(twoHudAo, 60, 2, 32, 208, 96, __LINE__, 0);
    }

    // 5. Bilateral upsample silhouette edge: foreground corner at z=60 next to far wall at z=400
    //    must NOT bleed a dark halo onto the far wall or sky across the depth discontinuity.
    {
        resetAll();
        b.SetGtao(true, 1.25f, 24.0f);
        Begin(b, 0, 0, 255);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        // Far uniform wall across full width (leaving top strip y > 0.75 * z as cleared sky).
        DrawQuad(b, QuadDesc{-480.0f, -480.0f, 480.0f, 300.0f, 400.0f, 0xffc0c0c0u});
        // Foreground corner on right half only (x >= 0): step at z=48 next to wall at z=60.
        DrawQuad(b, QuadDesc{0.0f, -72.0f, 72.0f, 45.0f, 60.0f, 0xffc0c0c0u});
        DrawQuad(b, QuadDesc{12.0f, -72.0f, 72.0f, 36.0f, 48.0f, 0xffc0c0c0u});
        b.EndFrame();
        const Image silAo = Read(b);
        // Far wall pixel immediately left of the foreground silhouette (x=31, y=32): no dark halo!
        CHECK(silAo.At(31, 32).r >= 184);
        CHECK(silAo.At(30, 32).r >= 188);
        // Cleared sky just above the foreground stays bit-exact (0, 0, 255).
        EXPECT_PIXEL(silAo, 40, 2, 0, 0, 255, __LINE__, 0);
    }

    // 6. Sub-viewport segment (e.g. menu 3D preview): skipped cleanly by GTAO.
    {
        resetAll();
        b.SetGtao(true, 1.25f, 24.0f);
        Begin(b, 0, 0, 255);
        b.SetViewport(8, 8, 48, 48);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 60.0f, 80.0f, 0xffc0c0c0u});
        DrawQuad(b, QuadDesc{0.0f, -96.0f, 96.0f, 60.0f, 66.0f, 0xffc0c0c0u});
        b.EndFrame();
        const Image subVpAo = Read(b);
        // Corner pixel inside the 48x48 sub-viewport (centered at x=32, y=32): untouched (192).
        CHECK(Near(subVpAo.At(29, 32).r, 192, 1));
    }

    // 7. Teleport / respawn > 2000u across frames ending in depth clear: recovers on next frame.
    {
        const auto renderAtEyeX = [&](float eyeX) {
            resetAll();
            b.SetGtao(true, 1.25f, 24.0f);
            Begin(b, 0, 0, 255);
            Mat4 view = Mat4::Identity();
            view.m[12] = -eyeX;
            b.SetTransform(TransformType::WorldToCamera, view);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
            MaterialDesc wallMat = Flat(BlendMode::Overwrite);
            wallMat.zTest = true;
            wallMat.zWrite = true;
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{eyeX - 96.0f, -96.0f, eyeX + 96.0f, 60.0f, 80.0f, 0xffc0c0c0u});
            DrawQuad(b, QuadDesc{eyeX, -96.0f, eyeX + 96.0f, 60.0f, 66.0f, 0xffc0c0c0u});
            // End main world segment with a depth clear (like UT2004 before weapon viewmodel).
            b.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
            b.EndFrame();
            return Read(b);
        };
        const Image preTele = renderAtEyeX(0.0f);
        CHECK(preTele.At(29, 32).r < 170);
        (void)renderAtEyeX(5000.0f); // teleport frame promotes frameEye_ -> lastWorldEye_
        const Image postTele = renderAtEyeX(5000.0f);
        CHECK(postTele.At(29, 32).r < 170);
    }

    resetAll();
}


void TestPhase34Ssr(UrGLBackend& b) {
    const auto resetAll = [&]() {
        b.SetMsaaSamples(0);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetToneMap(0, 1.0f);
        b.SetSoftParticles(false, 24.0f);
        b.SetGtao(false, 0.75f, 24.0f);
        b.SetSsr(false, 1.0f);
        b.SetFxaa(false);
        b.SetSharpen(0.0f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    };

    // Upload a dark gray albedo for the reflective PBR floor.
    CHECK(UploadSolid(b, 401, 32, 32, 32) != 0);

    const auto renderFloorScene = [&](bool ssrOn, int msaa, bool coverRightWithStock) {
        resetAll();
        b.SetMsaaSamples(msaa);
        b.SetSsr(ssrOn, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        // Bright red vertical back wall at z = 80 spanning y = [-10, 100].
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});

        // Reflective metallic PBR floor at y = -10, z = 20..80, normal = (0, +1, 0).
        MaterialDesc floorMat = Textured(401);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.ormChannels = 0; // use scalar roughness/metallic cleanly
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = 1.0f;
        b.SetMaterial(floorMat);

        auto floorVert = [](float x, float y, float z, float u, float v) {
            return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
        };
        const Vertex f0 = floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f);
        const Vertex f1 = floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f);
        const Vertex f2 = floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f);
        const Vertex f3 = floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f);
        DrawTriangles(b, {f0, f1, f2, f0, f2, f3});
        if (ssrOn) CHECK(b.ActiveProgramHandle() == b.PbrSsrShaderHandle());

        // Optional stock dark-gray quad drawn OVER the right half of the floor:
        // must overwrite gbuf mask to 0 and receive ZERO reflection!
        if (coverRightWithStock) {
            MaterialDesc stockMat = Flat(BlendMode::Overwrite);
            stockMat.zTest = true;
            stockMat.zWrite = true;
            b.SetMaterial(stockMat);
            const Vertex s0 = floorVert(  0.0f, -9.9f, 20.0f, 0.0f, 0.0f);
            const Vertex s1 = floorVert(100.0f, -9.9f, 20.0f, 1.0f, 0.0f);
            const Vertex s2 = floorVert(100.0f, -9.9f, 80.0f, 1.0f, 1.0f);
            const Vertex s3 = floorVert(  0.0f, -9.9f, 80.0f, 0.0f, 1.0f);
            DrawTriangles(b, {s0, s1, s2, s0, s2, s3});
            if (ssrOn) CHECK(b.ActiveProgramHandle() == b.StockSsrShaderHandle());
        }

        b.EndFrame();
        return Read(b);
    };

    for (int msaa : {0, 4}) {
        const Image noSsr = renderFloorScene(false, msaa, false);
        const Image withSsr = renderFloorScene(true, msaa, false);
        // Floor pixel around (20, 44) (bottom-left half): dark gray without SSR, red-tinted with SSR.
        CHECK(Near(noSsr.At(20, 44).r, noSsr.At(20, 44).g, 2));
        CHECK(withSsr.At(20, 44).r > withSsr.At(20, 44).g + 40);

        // Stock surface over right half (x=48, y=44) overwrites gbuf -> NO reflection!
        const Image masked = renderFloorScene(true, msaa, true);
        CHECK(masked.At(20, 44).r > masked.At(20, 44).g + 40);
        CHECK(Near(masked.At(48, 44).r, masked.At(48, 44).g, 2));
    }

    // Invisible depth-writing portal over right half clears gbuf underneath -> NO reflection!
    {
        resetAll();
        b.SetSsr(true, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});

        MaterialDesc floorMat = Textured(401);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.ormChannels = 0;
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = 1.0f;
        b.SetMaterial(floorMat);
        auto floorVert = [](float x, float y, float z, float u, float v) {
            return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
        };
        const Vertex f0 = floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f);
        const Vertex f1 = floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f);
        const Vertex f2 = floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f);
        const Vertex f3 = floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f);
        DrawTriangles(b, {f0, f1, f2, f0, f2, f3});

        MaterialDesc portalMat = Flat(BlendMode::Invisible);
        portalMat.zTest = true;
        portalMat.zWrite = true;
        b.SetMaterial(portalMat);
        const Vertex p0 = floorVert(  0.0f, -9.9f, 20.0f, 0.0f, 0.0f);
        const Vertex p1 = floorVert(100.0f, -9.9f, 20.0f, 1.0f, 0.0f);
        const Vertex p2 = floorVert(100.0f, -9.9f, 80.0f, 1.0f, 1.0f);
        const Vertex p3 = floorVert(  0.0f, -9.9f, 80.0f, 0.0f, 1.0f);
        DrawTriangles(b, {p0, p1, p2, p0, p2, p3});

        b.EndFrame();
        const Image portalImg = Read(b);
        CHECK(portalImg.At(20, 44).r > portalImg.At(20, 44).g + 40);
        CHECK(Near(portalImg.At(48, 44).r, portalImg.At(48, 44).g, 2));
    }

    // MSAA 4x exact sample-0 G-buffer resolve: a vertical metal/stock split right through the
    // center of pixel column x=32 (50% metal + 50% stock samples) must resolve to exact sample 0
    // (one orientation gives full metallic reflection, the mirrored orientation discards cleanly
    // with zero reflection — never averaging normals or masks!).
    {
        const auto renderSplit = [&](bool stockOnRight) {
            resetAll();
            b.SetMsaaSamples(4);
            b.SetSsr(true, 1.0f);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
            b.SetLighting(false, false, false, 0, false);

            MaterialDesc wallMat = Flat(BlendMode::Overwrite);
            wallMat.zTest = true;
            wallMat.zWrite = true;
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});

            MaterialDesc floorMat = Textured(401);
            floorMat.zTest = true;
            floorMat.zWrite = true;
            floorMat.twoSided = true;
            floorMat.hasPbrOrm = true;
            floorMat.ormChannels = 0;
            floorMat.hasPbrRm = true;
            floorMat.roughness = 0.05f;
            floorMat.metallic = 1.0f;
            b.SetMaterial(floorMat);
            auto floorVert = [](float x, float y, float z, float u, float v) {
                return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
            };
            const Vertex f0 = floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f);
            const Vertex f1 = floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f);
            const Vertex f2 = floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f);
            const Vertex f3 = floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f);
            DrawTriangles(b, {f0, f1, f2, f0, f2, f3});

            // Split along ndcX = +1.5/32.0 (exact center of pixel column x=33, directly sampled
            // by half-res ssrTrace texel hx=16): x = k * z.
            const float k = 1.5f / 32.0f;
            const float xNear = k * 20.0f;
            const float xFar = k * 80.0f;
            MaterialDesc stockMat = Flat(BlendMode::Overwrite);
            stockMat.zTest = true;
            stockMat.zWrite = true;
            stockMat.twoSided = true;
            b.SetMaterial(stockMat);
            const Vertex s0 = floorVert(stockOnRight ? xNear : -100.0f, -9.9f, 20.0f, 0.0f, 0.0f);
            const Vertex s1 = floorVert(stockOnRight ? 100.0f : xNear,  -9.9f, 20.0f, 1.0f, 0.0f);
            const Vertex s2 = floorVert(stockOnRight ? 100.0f : xFar,   -9.9f, 80.0f, 1.0f, 1.0f);
            const Vertex s3 = floorVert(stockOnRight ? xFar : -100.0f,  -9.9f, 80.0f, 0.0f, 1.0f);
            DrawTriangles(b, {s0, s1, s2, s0, s2, s3});

            b.EndFrame();
            return Read(b);
        };

        const Image splitRight = renderSplit(true);
        const Image splitLeft = renderSplit(false);
        const int diffA = static_cast<int>(splitRight.At(33, 44).r) -
                          static_cast<int>(splitRight.At(33, 44).g);
        const int diffB = static_cast<int>(splitLeft.At(33, 44).r) -
                          static_cast<int>(splitLeft.At(33, 44).g);
        // Exactly one side's sample 0 hits metal (strong red reflection) and the other hits stock
        // (zero reflection).
        CHECK(std::max(diffA, diffB) > 35);
        CHECK(std::min(std::abs(diffA), std::abs(diffB)) <= 2);
    }

    resetAll();
}


void TestPhase34FxaaAndCas(UrGLBackend& b) {
    const auto resetAll = [&]() {
        b.SetMsaaSamples(0);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetToneMap(0, 1.0f);
        b.SetSoftParticles(false, 24.0f);
        b.SetGtao(false, 0.75f, 24.0f);
        b.SetSsr(false, 1.0f);
        b.SetFxaa(false);
        b.SetSharpen(0.0f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    };

    // 1. FXAA smooths a high-contrast diagonal perspective edge.
    const auto renderDiagonal = [&](bool fxaaOn, bool perspective) {
        resetAll();
        b.SetFxaa(fxaaOn);
        Begin(b, 0, 0, 0);
        if (perspective) {
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        }
        b.SetMaterial(Flat(BlendMode::Overwrite));
        const float s = perspective ? 50.0f : 1.0f;
        const float z = perspective ? 50.0f : 0.0f;
        DrawTriangles(b, {MakeVertex(-s, -s, z, kWhite, 0.0f, 0.0f),
                          MakeVertex( s, -s, z, kWhite, 1.0f, 0.0f),
                          MakeVertex( s,  s, z, kWhite, 1.0f, 1.0f)});
        b.EndFrame();
        return Read(b);
    };

    const Image diagOff = renderDiagonal(false, true);
    const Image diagFxaa = renderDiagonal(true, true);
    int midOff = 0, midFxaa = 0;
    for (int y = 4; y < 60; ++y) {
        for (int x = 4; x < 60; ++x) {
            const int rOff = diagOff.At(x, y).r;
            const int rOn = diagFxaa.At(x, y).r;
            if (rOff > 10 && rOff < 245) ++midOff;
            if (rOn > 10 && rOn < 245) ++midFxaa;
        }
    }
    CHECK(midOff == 0 && midFxaa > 20);

    // 2. CAS increases local contrast on a soft edge.
    std::vector<std::uint8_t> softEdge(64 * 4 * 4);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 64; ++x) {
            std::uint8_t v = 60;
            if (x == 31) v = 100;
            else if (x == 32) v = 155;
            else if (x > 32) v = 195;
            const std::size_t idx = static_cast<std::size_t>(y * 64 + x) * 4u;
            softEdge[idx + 0] = v;
            softEdge[idx + 1] = v;
            softEdge[idx + 2] = v;
            softEdge[idx + 3] = 255;
        }
    }
    CHECK(Upload(b, 402, 64, 4, TexFormat::RGBA8, softEdge.data(), softEdge.size()) != 0);
    const auto renderSoftEdge = [&](float sharpen) {
        resetAll();
        b.SetSharpen(sharpen);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetMaterial(Textured(402));
        DrawQuad(b, QuadDesc{-50.0f, -50.0f, 50.0f, 50.0f, 50.0f, kWhite});
        b.EndFrame();
        return Read(b);
    };
    const Image casOff = renderSoftEdge(0.0f);
    const Image casOn = renderSoftEdge(1.0f);
    const int diffOff = casOff.At(32, 32).r - casOff.At(31, 32).r;
    const int diffOn = casOn.At(32, 32).r - casOn.At(31, 32).r;
    CHECK(diffOn > diffOff + 5);

    // 3. HUD pixels drawn after BeginUiPhase() remain BIT-EXACT with BOTH FXAA and CAS enabled.
    resetAll();
    b.SetToneMap(1, 1.0f);
    b.SetFxaa(true);
    b.SetSharpen(1.0f);
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
    b.SetMaterial(Flat(BlendMode::Overwrite));
    DrawQuad(b, QuadDesc{-50.0f, -50.0f, 50.0f, 50.0f, 50.0f, kWhite});
    CHECK(b.HasPerspectiveDraw() && !b.InUiPhase());

    // Draw high-contrast HUD seam (magenta left, cyan right) right through pixel boundary x=32.
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
    b.SetMaterial(Flat(BlendMode::Overwrite));
    DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.0f, 0.5f, 0.0f, 0xffc828b4u}); // (200, 40, 180)
    CHECK(b.InUiPhase());
    DrawQuad(b, QuadDesc{0.0f, -0.5f, 0.5f, 0.5f, 0.0f, 0xff1ed2dcu}); // (30, 210, 220)
    b.EndFrame();
    const Image hudImg = Read(b);
    // Bit-exact RIGHT AT THE HIGH-CONTRAST SEAM (x=31 and x=32): neither blurred nor rung!
    EXPECT_PIXEL(hudImg, 31, 32, 200, 40, 180, __LINE__, 0);
    EXPECT_PIXEL(hudImg, 32, 32, 30, 210, 220, __LINE__, 0);

    // 4. Menu-only frame (0 perspective draws) skips both FXAA and CAS cleanly.
    resetAll();
    b.SetFxaa(true);
    b.SetSharpen(1.0f);
    Begin(b, 0, 0, 0);
    b.SetMaterial(Flat(BlendMode::Overwrite));
    DrawTriangles(b, {MakeVertex(-1.0f, -1.0f, 0.0f, kWhite, 0.0f, 0.0f),
                      MakeVertex( 1.0f, -1.0f, 0.0f, kWhite, 1.0f, 0.0f),
                      MakeVertex( 1.0f,  1.0f, 0.0f, kWhite, 1.0f, 1.0f)});
    CHECK(!b.HasPerspectiveDraw());
    b.EndFrame();
    const Image menuDiag = Read(b);
    int menuMid = 0;
    for (int y = 4; y < 60; ++y) {
        for (int x = 4; x < 60; ++x) {
            const int r = menuDiag.At(x, y).r;
            if (r > 10 && r < 245) ++menuMid;
        }
    }
    CHECK(menuMid == 0);

    resetAll();
}


void TestPhase34CombinedStress(UrGLBackend& b) {
    // Enable EVERY v0.3.0 feature simultaneously with MSAA 4x, draw scene + PBR + particle + HUD,
    // resize mid-run, then toggle everything off back to the bit-exact neutral fast path.
    b.SetMsaaSamples(4);
    b.SetToneMap(1, 1.0f);
    b.SetBloom(true, 0.8f, 0.5f);
    b.SetSoftParticles(true, 24.0f);
    b.SetGtao(true, 0.75f, 24.0f);
    b.SetSsr(true, 1.0f);
    b.SetFxaa(true);
    b.SetSharpen(0.4f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);

    CHECK(UploadSolid(b, 403, 48, 48, 48) != 0);

    for (int sz : {64, 32, 64}) {
        b.BeginFrame(sz, sz);
        b.Clear(true, 0.0f, 0.0f, 0.5f, 1.0f, true, 1.0f, true, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc wall = Flat(BlendMode::Overwrite);
        wall.zTest = true;
        wall.zWrite = true;
        b.SetMaterial(wall);
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 80.0f, 0xffd08040u});

        MaterialDesc pbrMat = Textured(403);
        pbrMat.zTest = true;
        pbrMat.zWrite = true;
        pbrMat.hasPbrOrm = true;
        pbrMat.ormChannels = 0;
        pbrMat.hasPbrRm = true;
        pbrMat.roughness = 0.1f;
        pbrMat.metallic = 1.0f;
        b.SetMaterial(pbrMat);
        DrawQuad(b, QuadDesc{-60.0f, -60.0f, 0.0f, 0.0f, 60.0f, kWhite});

        MaterialDesc part = Flat(BlendMode::Additive);
        part.zTest = true;
        part.zWrite = false;
        part.softParticle = true;
        b.SetMaterial(part);
        DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 55.0f, 0xff40ff40u});

        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat(BlendMode::Overwrite));
        DrawQuad(b, QuadDesc{-0.25f, -0.25f, 0.25f, 0.25f, 0.0f, 0xff9050b0u});
        CHECK(b.InUiPhase());
        b.EndFrame();
    }
    const Image stressImg = Read(b);
    EXPECT_PIXEL(stressImg, 32, 32, 144, 80, 176, __LINE__, 0); // HUD pixel bit-exact!

    // Toggle every feature off -> neutral fast path, exact golden pixels.
    b.SetMsaaSamples(0);
    b.SetToneMap(0, 1.0f);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetSoftParticles(false, 24.0f);
    b.SetGtao(false, 0.75f, 24.0f);
    b.SetSsr(false, 1.0f);
    b.SetFxaa(false);
    b.SetSharpen(0.0f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);

    Begin(b, 0, 0, 255);
    DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 0.0f, kRed});
    b.EndFrame();
    EXPECT_PIXEL(Read(b), 32, 32, 255, 0, 0, __LINE__, 0);
    EXPECT_PIXEL(Read(b), 2, 2, 0, 0, 255, __LINE__, 0);
}

void TestReleaseGateAuditFixes(UrGLBackend& b) {
    const auto resetAll = [&]() {
        b.SetMsaaSamples(0);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetToneMap(0, 1.0f);
        b.SetSoftParticles(false, 24.0f);
        b.SetGtao(false, 0.75f, 24.0f);
        b.SetSsr(false, 1.0f);
        b.SetFxaa(false);
        b.SetSharpen(0.0f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    };
    const auto floorVert = [](float x, float y, float z, float u, float v) {
        return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
    };
    CHECK(UploadSolid(b, 411, 32, 32, 32) != 0);

    // H1: Blend factors from GTAO (DST_COLOR, ZERO) and SSR (ONE, ONE_MINUS_SRC_ALPHA) must not
    // leak into a subsequent AlphaBlend draw after an intervening opaque draw.
    for (bool withSsr : {false, true}) {
        resetAll();
        b.SetGtao(true, 1.0f, 24.0f);
        b.SetSsr(withSsr, 1.0f);
        Begin(b, 0, 0, 255);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc opaqueMat = Flat(BlendMode::Overwrite);
        opaqueMat.zTest = true;
        opaqueMat.zWrite = true;
        b.SetMaterial(opaqueMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        if (withSsr) {
            MaterialDesc floorMat = Textured(411);
            floorMat.zTest = true;
            floorMat.zWrite = true;
            floorMat.twoSided = true;
            floorMat.hasPbrOrm = true;
            floorMat.ormChannels = 0;
            floorMat.hasPbrRm = true;
            floorMat.roughness = 0.05f;
            floorMat.metallic = 1.0f;
            b.SetMaterial(floorMat);
            DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                              floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                              floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        }
        MaterialDesc alphaMat = Flat(BlendMode::AlphaBlend);
        alphaMat.zTest = true;
        alphaMat.zWrite = false;
        b.SetMaterial(alphaMat);
        DrawQuad(b, QuadDesc{-10.0f, 10.0f, 10.0f, 30.0f, 50.0f, 0x8000ff00u});

        // Depth clear flushes segment 1 (running GTAO and optionally SSR).
        b.Clear(true, 0.0f, 0.0f, 1.0f, 1.0f, true, 1.0f, false, 0);

        // Segment 2: opaque draw marks glState_.valid = true without changing blendMode;
        // next AlphaBlend draw must still re-apply SRC_ALPHA, ONE_MINUS_SRC_ALPHA.
        b.SetMaterial(opaqueMat);
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 80.0f, 0xff0000ffu});
        b.SetMaterial(alphaMat);
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 40.0f, 0x80ff0000u});
        b.EndFrame();
        const Image h1Img = Read(b);
        EXPECT_PIXEL(h1Img, 32, 32, 128, 0, 127, __LINE__, 2);
    }

    // M1: Depth-writing blended material (both stock and PBR) must overwrite SSR gbuf with 0
    // while still alpha-blending attachment 0.
    for (bool pbrBlended : {false, true}) {
        resetAll();
        b.SetSsr(true, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});

        MaterialDesc floorMat = Textured(411);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.ormChannels = 0;
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = 1.0f;
        b.SetMaterial(floorMat);
        DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});

        MaterialDesc blendZ = pbrBlended ? floorMat : Flat(BlendMode::AlphaBlend);
        blendZ.blendMode = BlendMode::AlphaBlend;
        blendZ.zTest = true;
        blendZ.zWrite = true;
        blendZ.twoSided = true;
        b.SetMaterial(blendZ);
        const std::uint32_t col = pbrBlended ? 0x80202020u : 0x800000ffu;
        const auto v = [col](float x, float y, float z, float u, float vt) {
            return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, col, {u, vt}};
        };
        DrawTriangles(b, {v(  0.0f, -9.9f, 20.0f, 0.0f, 0.0f),
                          v(100.0f, -9.9f, 20.0f, 1.0f, 0.0f),
                          v(100.0f, -9.9f, 80.0f, 1.0f, 1.0f),
                          v(  0.0f, -9.9f, 20.0f, 0.0f, 0.0f),
                          v(100.0f, -9.9f, 80.0f, 1.0f, 1.0f),
                          v(  0.0f, -9.9f, 80.0f, 0.0f, 1.0f)});
        b.EndFrame();
        const Image m1Img = Read(b);
        CHECK(m1Img.At(20, 44).r > m1Img.At(20, 44).g + 40); // uncovered left half reflects red
        CHECK(Near(m1Img.At(48, 44).r, m1Img.At(48, 44).g, 2)); // covered right half cleared gbuf
        if (!pbrBlended) {
            // Attachment 0 must still have alpha-blended blue over dark gray (32,32,32).
            CHECK(m1Img.At(48, 44).b > 100 && m1Img.At(48, 44).b < 190);
        }
    }

    // M2: MSAA=4 depth and SSR gbuf sample-0 resolves agree across a large depth discontinuity.
    {
        const auto renderMsaaSplit = [&](bool stockOnRight) {
            resetAll();
            b.SetMsaaSamples(4);
            b.SetSsr(true, 1.0f);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
            b.SetLighting(false, false, false, 0, false);

            MaterialDesc wallMat = Flat(BlendMode::Overwrite);
            wallMat.zTest = true;
            wallMat.zWrite = true;
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});

            MaterialDesc floorMat = Textured(411);
            floorMat.zTest = true;
            floorMat.zWrite = true;
            floorMat.twoSided = true;
            floorMat.hasPbrOrm = true;
            floorMat.ormChannels = 0;
            floorMat.hasPbrRm = true;
            floorMat.roughness = 0.05f;
            floorMat.metallic = 1.0f;
            b.SetMaterial(floorMat);
            DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                              floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                              floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});

            // Split through center of pixel column x=33 with a large depth step (y=-5.0 vs -10.0).
            const float k = 1.5f / 32.0f;
            const float xNear = k * 10.0f;
            const float xFar = k * 80.0f;
            MaterialDesc stockMat = Flat(BlendMode::Overwrite);
            stockMat.zTest = true;
            stockMat.zWrite = true;
            stockMat.twoSided = true;
            b.SetMaterial(stockMat);
            const auto sv = [](float x, float y, float z, float u, float vt) {
                return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, 0xff202020u, {u, vt}};
            };
            DrawTriangles(b, {sv(stockOnRight ? xNear : -100.0f, -5.0f, 10.0f, 0.0f, 0.0f),
                              sv(stockOnRight ? 100.0f : xNear,  -5.0f, 10.0f, 1.0f, 0.0f),
                              sv(stockOnRight ? 100.0f : xFar,   -5.0f, 80.0f, 1.0f, 1.0f),
                              sv(stockOnRight ? xNear : -100.0f, -5.0f, 10.0f, 0.0f, 0.0f),
                              sv(stockOnRight ? 100.0f : xFar,   -5.0f, 80.0f, 1.0f, 1.0f),
                              sv(stockOnRight ? xFar : -100.0f,  -5.0f, 80.0f, 0.0f, 1.0f)});
            b.EndFrame();
            return Read(b);
        };
        const Image r = renderMsaaSplit(true);
        const Image l = renderMsaaSplit(false);
        const int diffA = static_cast<int>(r.At(33, 44).r) - static_cast<int>(r.At(33, 44).g);
        const int diffB = static_cast<int>(l.At(33, 44).r) - static_cast<int>(l.At(33, 44).g);
        CHECK(std::max(diffA, diffB) > 35);
        CHECK(std::min(std::abs(diffA), std::abs(diffB)) <= 2);
    }

    // M3: Mixed eligible + ineligible depth-writing segment (and projection mismatch) skip
    // GTAO and SSR instead of applying them across incompatible depths.
    {
        // Mixed eligible + ineligible GTAO corner.
        resetAll();
        b.SetGtao(true, 1.25f, 24.0f);
        Begin(b, 0, 0, 255);
        b.SetAoEligible(true);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 60.0f, 80.0f, 0xffc0c0c0u});
        DrawQuad(b, QuadDesc{0.0f, -96.0f, 96.0f, 60.0f, 66.0f, 0xffc0c0c0u});
        b.SetAoEligible(false);
        DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 60.0f, 120.0f, 0xffc0c0c0u});
        b.EndFrame();
        CHECK(Near(Read(b).At(29, 32).r, 192, 1));

        // Mixed eligible + ineligible SSR scene.
        resetAll();
        b.SetSsr(true, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetAoEligible(true);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        MaterialDesc floorMat = Textured(411);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.ormChannels = 0;
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = 1.0f;
        b.SetMaterial(floorMat);
        DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        b.SetAoEligible(false);
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 120.0f, kRed});
        b.EndFrame();
        const Image m3Ssr = Read(b);
        CHECK(Near(m3Ssr.At(20, 44).r, m3Ssr.At(20, 44).g, 2));

        // Projection mismatch in same depth segment skips GTAO.
        resetAll();
        b.SetGtao(true, 1.25f, 24.0f);
        Begin(b, 0, 0, 255);
        b.SetAoEligible(true);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 60.0f, 80.0f, 0xffc0c0c0u});
        DrawQuad(b, QuadDesc{0.0f, -96.0f, 96.0f, 60.0f, 66.0f, 0xffc0c0c0u});
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 10.0f, 5000.0f));
        DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 60.0f, 120.0f, 0xffc0c0c0u});
        b.EndFrame();
        CHECK(Near(Read(b).At(29, 32).r, 192, 1));
    }

    // M4: Mid-frame ReadPixels() matches EndFrame() with GTAO + FXAA + CAS + grade enabled,
    // without mutating scene targets or double-applying effects when EndFrame() runs.
    for (int msaa : {0, 4}) {
        const auto setupGtaoFxaaCas = [&]() {
            resetAll();
            b.SetMsaaSamples(msaa);
            b.SetGtao(true, 1.25f, 24.0f);
            b.SetFxaa(true);
            b.SetSharpen(0.8f);
            b.SetColorCorrection(0.55f, 0.55f, 1.1f);
            Begin(b, 0, 0, 255);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
            MaterialDesc wallMat = Flat(BlendMode::Overwrite);
            wallMat.zTest = true;
            wallMat.zWrite = true;
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 60.0f, 80.0f, 0xffc0c0c0u});
            DrawQuad(b, QuadDesc{0.0f, -96.0f, 96.0f, 60.0f, 66.0f, 0xffc0c0c0u});
            DrawTriangles(b, {MakeVertex(-60.0f, -60.0f, 60.0f, kWhite, 0.0f, 0.0f),
                              MakeVertex(-10.0f, -60.0f, 60.0f, kWhite, 1.0f, 0.0f),
                              MakeVertex(-10.0f, -10.0f, 60.0f, kWhite, 1.0f, 1.0f)});
        };
        setupGtaoFxaaCas();
        const Image mid = Read(b);
        CHECK(!b.InUiPhase());
        b.EndFrame();
        const Image fin = Read(b);

        setupGtaoFxaaCas();
        b.EndFrame();
        const Image ref = Read(b);

        const int tolMid = (msaa == 0) ? 0 : 2;
        CHECK(mid.At(29, 32).r < 190); // GTAO darkened the corner mid-frame
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const auto pMid = mid.At(x, y);
                const auto pFin = fin.At(x, y);
                const auto pRef = ref.At(x, y);
                CHECK(Near(pMid.r, pRef.r, tolMid) && Near(pMid.g, pRef.g, tolMid) &&
                      Near(pMid.b, pRef.b, tolMid));
                CHECK(pFin.r == pRef.r && pFin.g == pRef.g && pFin.b == pRef.b);
            }
        }
    }

    // M4 with SSR (single-sample readbackHdrFbo_ scratch path): mid-frame == EndFrame, no double apply.
    {
        const auto setupSsr = [&]() {
            resetAll();
            b.SetSsr(true, 1.0f);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
            b.SetLighting(false, false, false, 0, false);
            MaterialDesc wallMat = Flat(BlendMode::Overwrite);
            wallMat.zTest = true;
            wallMat.zWrite = true;
            b.SetMaterial(wallMat);
            DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
            MaterialDesc floorMat = Textured(411);
            floorMat.zTest = true;
            floorMat.zWrite = true;
            floorMat.twoSided = true;
            floorMat.hasPbrOrm = true;
            floorMat.ormChannels = 0;
            floorMat.hasPbrRm = true;
            floorMat.roughness = 0.05f;
            floorMat.metallic = 1.0f;
            b.SetMaterial(floorMat);
            DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                              floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                              floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                              floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        };
        setupSsr();
        const Image mid = Read(b);
        b.EndFrame();
        const Image fin = Read(b);

        setupSsr();
        b.EndFrame();
        const Image ref = Read(b);

        CHECK(mid.At(20, 44).r > mid.At(20, 44).g + 40);
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const auto pMid = mid.At(x, y);
                const auto pFin = fin.At(x, y);
                const auto pRef = ref.At(x, y);
                CHECK(pMid.r == pRef.r && pMid.g == pRef.g && pMid.b == pRef.b);
                CHECK(pFin.r == pRef.r && pFin.g == pRef.g && pFin.b == pRef.b);
            }
        }
    }

    resetAll();
}


void WriteBits128Gl(std::uint8_t blk[16], int bitPos, int count, std::uint32_t val) {
    for (int i = 0; i < count; ++i) {
        const int p = bitPos + i;
        if ((val >> i) & 1u) blk[p >> 3] |= static_cast<std::uint8_t>(1u << (p & 7));
        else blk[p >> 3] &= static_cast<std::uint8_t>(~(1u << (p & 7)));
    }
}

void MakeBc7Mode6Solid(std::uint8_t blk[16], std::uint8_t r, std::uint8_t g, std::uint8_t b,
                       std::uint8_t a) {
    std::memset(blk, 0, 16);
    WriteBits128Gl(blk, 0, 7, 0x40u);
    WriteBits128Gl(blk, 7, 7, r >> 1);
    WriteBits128Gl(blk, 14, 7, r >> 1);
    WriteBits128Gl(blk, 21, 7, g >> 1);
    WriteBits128Gl(blk, 28, 7, g >> 1);
    WriteBits128Gl(blk, 35, 7, b >> 1);
    WriteBits128Gl(blk, 42, 7, b >> 1);
    WriteBits128Gl(blk, 49, 7, a >> 1);
    WriteBits128Gl(blk, 56, 7, a >> 1);
    WriteBits128Gl(blk, 63, 1, a & 1u);
    WriteBits128Gl(blk, 64, 1, a & 1u);
}

void TestCompressedSidecars(UrGLBackend& b) {
    UploadPbrTextures(b);
    const auto uploadComp = [&b](std::uint64_t id, TexFormat fmt, const void* data,
                                 std::size_t size) {
        TextureUploadDesc d;
        d.cacheId = id;
        d.revision = 1;
        d.width = 4;
        d.height = 4;
        d.numMips = 1;
        d.format = fmt;
        d.mips[0][0] = {data, size, 4, 4};
        return b.UploadTexture2D(d);
    };

    const std::uint8_t bc4Block[8] = {180, 180, 0, 0, 0, 0, 0, 0};
    const std::uint8_t bc5Flat[16] = {128, 128, 0, 0, 0, 0, 0, 0, 128, 128, 0, 0, 0, 0, 0, 0};
    const std::uint8_t bc5Tilt[16] = {245, 245, 0, 0, 0, 0, 0, 0, 128, 128, 0, 0, 0, 0, 0, 0};
    std::uint8_t bc7Albedo[16]{};
    MakeBc7Mode6Solid(bc7Albedo, 200, 200, 200, 255);
    std::uint8_t bc7Orm[16]{};
    MakeBc7Mode6Solid(bc7Orm, 255, 64, 0, 255);

    constexpr std::uint64_t kBc4Id = 9001;
    constexpr std::uint64_t kBc5FlatId = 9002;
    constexpr std::uint64_t kBc5TiltId = 9003;
    constexpr std::uint64_t kBc7AlbedoId = 9004;
    constexpr std::uint64_t kBc7OrmId = 9005;
    CHECK(uploadComp(kBc4Id, TexFormat::BC4, bc4Block, sizeof(bc4Block)) != 0);
    CHECK(uploadComp(kBc5FlatId, TexFormat::BC5, bc5Flat, sizeof(bc5Flat)) != 0);
    CHECK(uploadComp(kBc5TiltId, TexFormat::BC5, bc5Tilt, sizeof(bc5Tilt)) != 0);
    CHECK(uploadComp(kBc7AlbedoId, TexFormat::BC7, bc7Albedo, sizeof(bc7Albedo)) != 0);
    CHECK(uploadComp(kBc7OrmId, TexFormat::BC7, bc7Orm, sizeof(bc7Orm)) != 0);

    const auto renderLit = [&b](std::uint64_t albedoId, std::uint64_t normalId,
                                std::uint64_t ormId, float specScale) {
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.directional = true;
        light.direction = Vec3{0.0f, 0.0f, 1.0f};
        light.color = Vec3{0.6f, 0.6f, 0.6f};
        b.SetLight(0, light);
        MaterialDesc m = Pbr(albedoId, normalId, ormId);
        m.specularScale = specScale;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        return Read(b).At(32, 32).g;
    };

    // BC5 flat normal must match RGBA8 flat normal (proves Z = +1.0 reconstruction, not -1.0!).
    const int rgbaFlat = renderLit(kAlbedo, kFlatN, kOrmSmooth, 0.0f);
    const int bc5FlatLum = renderLit(kAlbedo, kBc5FlatId, kOrmSmooth, 0.0f);
    const int bc5TiltLum = renderLit(kAlbedo, kBc5TiltId, kOrmSmooth, 0.0f);
    const int bc7Glossy = renderLit(kBc7AlbedoId, kBc5FlatId, kBc7OrmId, 1.0f);
    std::printf("Compressed PBR green: rgbaFlat=%d bc5Flat=%d bc5Tilt=%d bc7Glossy=%d\n", rgbaFlat,
                bc5FlatLum, bc5TiltLum, bc7Glossy);
    CHECK(Near(bc5FlatLum, rgbaFlat, 3));
    CHECK(bc5FlatLum - bc5TiltLum >= 15);
    CHECK(bc7Glossy > bc5FlatLum + 30);
}

void TestV032PbrUpgrades(UrGLBackend& b) {
    auto uploadRgba = [&b](std::uint64_t id, int r, int g, int bl, int a) {
        std::vector<std::uint8_t> data;
        for (int i = 0; i < 16; ++i) {
            data.push_back(static_cast<std::uint8_t>(bl));
            data.push_back(static_cast<std::uint8_t>(g));
            data.push_back(static_cast<std::uint8_t>(r));
            data.push_back(static_cast<std::uint8_t>(a));
        }
        return Upload(b, id, 4, 4, TexFormat::RGBA8, data.data(), data.size());
    };
    constexpr std::uint64_t kDiff = 9501;
    constexpr std::uint64_t kEm = 9502;
    constexpr std::uint64_t kEmMask0 = 9503;
    constexpr std::uint64_t kEmMask1 = 9504;
    constexpr std::uint64_t kFlatN = 9505;
    constexpr std::uint64_t kOrmSkin0 = 9506;
    constexpr std::uint64_t kOrmSkin128 = 9507;
    constexpr std::uint64_t kOrmSkin255 = 9508;
    constexpr std::uint64_t kOrmAoHalf = 9509;
    CHECK(uploadRgba(kDiff, 20, 20, 20, 255) != 0);
    CHECK(uploadRgba(kEm, 64, 64, 64, 255) != 0);
    CHECK(uploadRgba(kEmMask0, 255, 255, 255, 0) != 0);
    CHECK(uploadRgba(kEmMask1, 255, 255, 255, 255) != 0);
    CHECK(uploadRgba(kFlatN, 128, 128, 255, 255) != 0);
    CHECK(uploadRgba(kOrmSkin0, 255, 32, 255, 0) != 0);
    CHECK(uploadRgba(kOrmSkin128, 255, 32, 255, 128) != 0);
    CHECK(uploadRgba(kOrmSkin255, 255, 32, 255, 255) != 0);
    CHECK(uploadRgba(kOrmAoHalf, 128, 128, 0, 255) != 0);

    // 1. EmissiveScale multiplies selfIllum only when selfIllumMask > 0, stays unclamped in HDR,
    //    and EmissiveScale=0 disables glow without blacking out lit diffuse underneath.
    const auto renderEmissive = [&](float scale, std::uint64_t maskId, bool hdr,
                                    std::uint64_t diffId) {
        b.SetToneMap(hdr ? 1 : 0, 1.0f);
        b.SetBloom(hdr, 0.9f, 0.5f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m{};
        m.mode = MaterialMode::Shader;
        m.blendMode = BlendMode::Overwrite;
        m.twoSided = true;
        m.stages[0].texCacheId = diffId;
        m.stages[0].isValid = true;
        m.stages[4].texCacheId = kEm;
        m.stages[4].isValid = true;
        m.stages[5].texCacheId = maskId;
        m.stages[5].isValid = true;
        m.emissiveScale = scale;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        b.EndFrame();
        return Read(b).At(32, 32).g;
    };
    const int emBase = renderEmissive(1.0f, kEmMask1, false, kDiff);
    const int emBoosted = renderEmissive(3.0f, kEmMask1, false, kDiff);
    const int emMaskedOff = renderEmissive(4.0f, kEmMask0, false, kDiff);
    const int emHdrBase = renderEmissive(1.0f, kEmMask1, true, kDiff);
    const int emHdrBoosted = renderEmissive(8.0f, kEmMask1, true, kDiff);
    const int emScaleZero = renderEmissive(0.0f, kEmMask1, false, kEm);
    const int emScaleZeroOff = renderEmissive(0.0f, kEmMask0, false, kEm);
    std::printf("v0.3.2 emissive: base=%d boosted=%d masked=%d hdrBase=%d hdrBoost=%d zero=%d\n",
                emBase, emBoosted, emMaskedOff, emHdrBase, emHdrBoosted, emScaleZero);
    CHECK(emBoosted > emBase + 80);
    CHECK(emMaskedOff < 30);
    CHECK(emHdrBoosted > emHdrBase + 60);
    CHECK(emScaleZero == emScaleZeroOff && emScaleZero >= 60);
    b.SetToneMap(0, 1.0f);
    b.SetBloom(false, 0.9f, 0.5f);

    // 2. A full skin mask matches bare skin. Zero disables the matte effect and half
    //    strength blends it. Ignore missing masks and never treat a skin mask as POM height.
    const auto renderSkinTerm = [&](bool bareSkin, bool skinInAlpha, bool ormHasSkinMask,
                                    std::uint64_t ormId, std::uint8_t channels) {
        b.SetSkinScatter(true);
        b.SetPom(true, 0.05f);
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.directional = true;
        light.direction = Vec3{0.988f, 0.0f, -0.15f};
        light.color = Vec3{1.0f, 1.0f, 1.0f};
        b.SetLight(0, light);
        MaterialDesc m = Pbr(kDiff, kFlatN, ormId);
        m.stages[0].texCacheId = kEm; // bright albedo so wrap tint is easy to measure
        m.ormChannels = channels;
        m.bareSkinMatte = bareSkin;
        m.skinMaskInOrmAlpha = skinInAlpha;
        m.ormHasSkinMask = ormHasSkinMask;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        b.EndFrame();
        return Read(b).At(32, 32);
    };
    const Rgb bareRef = renderSkinTerm(true, false, false, kOrmSkin0, 7);
    const Rgb offRef = renderSkinTerm(false, false, false, kOrmSkin255, 7);
    const Rgb mask0 = renderSkinTerm(false, true, true, kOrmSkin0, 7 | 8);
    const Rgb mask128 = renderSkinTerm(false, true, true, kOrmSkin128, 7 | 8);
    const Rgb mask255 = renderSkinTerm(false, true, true, kOrmSkin255, 7 | 8);
    const Rgb noProv255 = renderSkinTerm(false, true, false, kOrmSkin255, 7 | 8);
    CHECK(mask255.r == bareRef.r && mask255.g == bareRef.g && mask255.b == bareRef.b);
    CHECK(mask0.r == offRef.r && mask0.g == offRef.g && mask0.b == offRef.b);
    CHECK(mask0.r == 0 && mask0.g == 0 && mask0.b == 0);
    CHECK(noProv255.r == offRef.r && noProv255.g == offRef.g && noProv255.b == offRef.b);
    CHECK(mask128.r > 0 && mask128.r < mask255.r);
    b.SetPom(false, 0.0f);

    // 2b. Verify SkinMaskInOrmAlpha suppresses SSR when orm.a >= 0.5 and ormHasSkinMask=true.
    const auto renderSkinSsr = [&](std::uint64_t ormId, bool bareSkin, bool skinInAlpha,
                                   bool ormHasSkinMask) {
        b.SetSsr(true, 1.0f);
        b.SetAmbientIbl(false);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, true, false, 0, false);
        b.SetAmbientLight({0.25f, 0.25f, 0.25f, 1.0f});
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        MaterialDesc floorMat = Textured(kDiff);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.pbrOrmCacheId = ormId;
        floorMat.ormChannels = 7 | 8;
        floorMat.bareSkinMatte = bareSkin;
        floorMat.skinMaskInOrmAlpha = skinInAlpha;
        floorMat.ormHasSkinMask = ormHasSkinMask;
        b.SetMaterial(floorMat);
        auto floorVert = [](float x, float y, float z, float u, float v) {
            return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
        };
        const Vertex f0 = floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f);
        const Vertex f1 = floorVert(100.0f, -10.0f, 20.0f, 1.0f, 0.0f);
        const Vertex f2 = floorVert(100.0f, -10.0f, 80.0f, 1.0f, 1.0f);
        const Vertex f3 = floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f);
        DrawTriangles(b, {f0, f1, f2, f0, f2, f3});
        b.EndFrame();
        return Read(b).At(20, 44);
    };
    const Rgb ssrMetal = renderSkinSsr(kOrmSkin0, false, true, true);
    const Rgb ssrSkin = renderSkinSsr(kOrmSkin255, false, true, true);
    const Rgb ssrNoProv = renderSkinSsr(kOrmSkin255, false, true, false);
    const Rgb ssrBare = renderSkinSsr(kOrmSkin0, true, false, false);
    CHECK(ssrMetal.r > ssrSkin.r + 20);
    CHECK(ssrNoProv.r == ssrMetal.r && ssrNoProv.g == ssrMetal.g && ssrNoProv.b == ssrMetal.b);
    CHECK(ssrSkin.r == ssrBare.r && ssrSkin.g == ssrBare.g && ssrSkin.b == ssrBare.b);
    b.SetSsr(false, 1.0f);

    // 3. RimColor / RimStrength / RimPower on grazing PBR surface; zero on Modulate/Darken/Unlit;
    //    AO applied once (not ao^2) and gentle 0.05 dark-room floor.
    const auto renderRim = [&](Vec3 normal, Vec3 rimCol, float rimStr, float rimPow,
                               BlendMode blend, bool lit, float ambient = 0.25f,
                               std::uint64_t ormId = 0, std::uint8_t ormCh = 0,
                               bool useVertCol = true) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(lit, lit, false, 0, false);
        b.SetAmbientLight({ambient, ambient, ambient, 1.0f});
        MaterialDesc m = Textured(kDiff);
        m.useVertexColor = useVertCol;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = ormId;
        m.ormChannels = ormCh;
        m.blendMode = blend;
        m.rimColor = rimCol;
        m.rimStrength = rimStr;
        m.rimPower = rimPow;
        b.SetMaterial(m);
        const Vertex v0{{-1.0f, -1.0f, 0.5f}, {normal.x, normal.y, normal.z}, kWhite, {0.0f, 0.0f}};
        const Vertex v1{{1.0f, -1.0f, 0.5f}, {normal.x, normal.y, normal.z}, kWhite, {1.0f, 0.0f}};
        const Vertex v2{{1.0f, 1.0f, 0.5f}, {normal.x, normal.y, normal.z}, kWhite, {1.0f, 1.0f}};
        const Vertex v3{{-1.0f, 1.0f, 0.5f}, {normal.x, normal.y, normal.z}, kWhite, {0.0f, 1.0f}};
        DrawTriangles(b, {v0, v1, v2, v0, v2, v3});
        b.EndFrame();
        return Read(b).At(32, 32);
    };
    const Vec3 headOn{0.0f, 0.0f, -1.0f};
    const Vec3 grazing{0.96f, 0.0f, -0.28f};
    const Rgb rimNone = renderRim(grazing, {0.0f, 0.0f, 0.0f}, 0.0f, 2.0f, BlendMode::Overwrite, true);
    const Rgb rimHeadOn = renderRim(headOn, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, true);
    const Rgb rimGrazing = renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, true);
    const Rgb rimHighPow = renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 8.0f, BlendMode::Overwrite, true);
    const Rgb rimAlpha = renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::AlphaBlend, true);
    const Rgb rimMod = renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Modulate, true);
    const Rgb rimDark = renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Darken, true);
    const Rgb rimUnlit = renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, false);
    const Rgb rimModBase = renderRim(grazing, {0.0f, 0.0f, 0.0f}, 0.0f, 2.0f, BlendMode::Modulate, true);
    const Rgb rimDarkBase = renderRim(grazing, {0.0f, 0.0f, 0.0f}, 0.0f, 2.0f, BlendMode::Darken, true);
    const Rgb rimUnlitBase = renderRim(grazing, {0.0f, 0.0f, 0.0f}, 0.0f, 2.0f, BlendMode::Overwrite, false);
    const Rgb rimDarkRoom =
        renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, true, 0.0f, 0, 0,
                  false);
    const Rgb rimLitAmb =
        renderRim(grazing, {0.2f, 0.5f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, true, 0.25f, 0, 0,
                  false);
    const Rgb rimAoFull =
        renderRim(grazing, {0.0f, 0.0f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, true, 0.5f, 0, 0,
                  false);
    const Rgb rimAoHalf =
        renderRim(grazing, {0.0f, 0.0f, 1.0f}, 2.0f, 2.0f, BlendMode::Overwrite, true, 0.5f,
                  kOrmAoHalf, 1, false);
    const Rgb rimAoFullBase =
        renderRim(grazing, {0.0f, 0.0f, 0.0f}, 0.0f, 2.0f, BlendMode::Overwrite, true, 0.5f, 0, 0,
                  false);
    const Rgb rimAoHalfBase =
        renderRim(grazing, {0.0f, 0.0f, 0.0f}, 0.0f, 2.0f, BlendMode::Overwrite, true, 0.5f,
                  kOrmAoHalf, 1, false);
    const int deltaFull = rimAoFull.b - rimAoFullBase.b;
    const int deltaHalf = rimAoHalf.b - rimAoHalfBase.b;
    std::printf("v0.3.2 rim: litAmb=%d dark=%d aoFull=%d aoHalf=%d\n", rimLitAmb.b, rimDarkRoom.b,
                deltaFull, deltaHalf);
    CHECK(rimGrazing.b > rimNone.b + 20 && rimGrazing.b > rimGrazing.r);
    CHECK(rimGrazing.b > rimHeadOn.b + 20);
    CHECK(rimGrazing.b > rimHighPow.b + 5);
    CHECK(rimAlpha.b > rimNone.b + 20);
    CHECK(rimDarkRoom.b > 0 && rimDarkRoom.b <= 20 && rimDarkRoom.b < rimLitAmb.b / 3);
    CHECK(deltaFull > 100 && std::abs(deltaHalf * 2 - deltaFull) <= 8);
    CHECK(rimMod.r == rimModBase.r && rimMod.g == rimModBase.g && rimMod.b == rimModBase.b);
    CHECK(rimDark.r == rimDarkBase.r && rimDark.g == rimDarkBase.g && rimDark.b == rimDarkBase.b);
    CHECK(rimUnlit.r == rimUnlitBase.r && rimUnlit.g == rimUnlitBase.g && rimUnlit.b == rimUnlitBase.b);
}

void TestNeutralHdrAndPerfPasses(UrGLBackend& b) {
    const auto resetAll = [&]() {
        b.SetMsaaSamples(0);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetToneMap(0, 1.0f);
        b.SetSoftParticles(false, 24.0f);
        b.SetGtao(false, 0.75f, 24.0f);
        b.SetSsr(false, 1.0f);
        b.SetFxaa(false);
        b.SetSharpen(0.0f);
        b.SetAmbientIbl(false);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    };
    const auto floorVert = [](float x, float y, float z, float u, float v) {
        return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
    };

    // 1a. ToneMap=3 (Neutral HDR): SDR 0.25/0.50/0.75 match ToneMap=0 within +-1/255.
    const auto renderSdrStrips = [&](int toneMode) {
        resetAll();
        b.SetToneMap(toneMode, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.useVertexColor = false;
        b.SetMaterial(m);
        b.SetLighting(true, false, false, 0, false);

        b.SetAmbientLight({0.25f, 0.25f, 0.25f, 1.0f});
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, -30.0f, 100.0f, 50.0f, kWhite});
        b.SetAmbientLight({0.50f, 0.50f, 0.50f, 1.0f});
        DrawQuad(b, QuadDesc{-30.0f, -100.0f, 30.0f, 100.0f, 50.0f, kWhite});
        b.SetAmbientLight({0.75f, 0.75f, 0.75f, 1.0f});
        DrawQuad(b, QuadDesc{30.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite});

        b.EndFrame();
        return Read(b);
    };
    const Image sdrOff = renderSdrStrips(0);
    const Image sdrNeutral = renderSdrStrips(3);
    for (int x : {8, 32, 56}) {
        const Rgb a = sdrOff.At(x, 32);
        const Rgb c = sdrNeutral.At(x, 32);
        CHECK(Near(a.r, c.r, 1) && Near(a.g, c.g, 1) && Near(a.b, c.b, 1));
    }

    // 1b. ToneMap=3: ModulateLighting2X diffuse 2.0 clamps to 1.0 and does NOT bloom at threshold 1.0.
    {
        resetAll();
        b.SetToneMap(3, 1.0f);
        b.SetBloom(true, 1.0f, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.modulateLighting2X = true;
        m.useVertexColor = false;
        b.SetMaterial(m);
        b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f});
        b.SetLighting(false, true, true, 0, false); // diffuse * 2.0 -> clamped to 1.0 in Neutral HDR
        DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 2.0f, kWhite});
        b.EndFrame();
        const Image diffImg = Read(b);
        CHECK(diffImg.At(32, 32).r > 200);
        CHECK(diffImg.At(42, 32).r == 0); // zero false bloom halo on ordinary sunlit diffuse
    }

    // 1c. ToneMap=3: Emissive (emissiveScale=3.0) and PBR specular exceed 1.0, bloom cleanly,
    //     and compress smoothly without NaN.
    CHECK(UploadSolid(b, 9601, 20, 20, 20) != 0);
    CHECK(UploadSolid(b, 9602, 255, 255, 255) != 0);
    CHECK(UploadSolid(b, 9603, 128, 128, 255) != 0);
    {
        resetAll();
        b.SetToneMap(3, 1.0f);
        b.SetBloom(true, 1.0f, 0.8f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m{};
        m.mode = MaterialMode::Shader;
        m.blendMode = BlendMode::Overwrite;
        m.twoSided = true;
        m.stages[0].texCacheId = 9601;
        m.stages[0].isValid = true;
        m.stages[4].texCacheId = 9602;
        m.stages[4].isValid = true;
        m.emissiveScale = 3.0f;
        b.SetMaterial(m);
        DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 2.0f, kWhite});
        b.EndFrame();
        const Image emImg = Read(b);
        CHECK(emImg.At(32, 32).r > 235 && emImg.At(32, 32).r <= 255);
        CHECK(emImg.At(42, 32).r > 15 && emImg.At(42, 32).r < 250);
    }
    {
        resetAll();
        b.SetToneMap(3, 1.0f);
        b.SetBloom(true, 1.0f, 0.8f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(true, false, false, 0, false);
        LightDesc light;
        light.enabled = true;
        light.directional = true;
        light.direction = Vec3{0.0f, 0.0f, 1.0f};
        light.color = Vec3{0.5f, 0.5f, 0.5f};
        b.SetLight(0, light);
        MaterialDesc m = Textured(9602);
        m.hasNormalMap = true;
        m.normalMapCacheId = 9603;
        m.hasPbrOrm = true;
        m.ormChannels = 0;
        m.hasPbrRm = true;
        m.roughness = 0.45f;
        m.metallic = 1.0f;
        m.specularScale = 1.0f;
        b.SetMaterial(m);
        DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 2.0f, kWhite});
        b.EndFrame();
        const Image specImg = Read(b);
        CHECK(specImg.At(32, 32).r > 235 && specImg.At(32, 32).r <= 255);
        CHECK(specImg.At(42, 32).r > 15 && specImg.At(42, 32).r < 250);
    }

    // 2. Lazy SSR gbuf optimization: stock-only frame and normal-only PBR stay off MRT gbuf shaders;
    //    glossy PBR activates gbuf and subsequent stock occluder zeros it (M1 parity).
    CHECK(UploadSolid(b, 9604, 32, 32, 32) != 0);
    {
        resetAll();
        b.SetSsr(true, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc stockWall = Flat(BlendMode::Overwrite);
        stockWall.zTest = true;
        stockWall.zWrite = true;
        b.SetMaterial(stockWall);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        CHECK(b.ActiveProgramHandle() == b.ShaderHandle());

        // Normal-only PBR (no roughness/metallic) before glossy PBR uses pbrShader_, not pbrSsrShader_.
        MaterialDesc normOnly = Textured(9604);
        normOnly.zTest = true;
        normOnly.zWrite = true;
        normOnly.hasNormalMap = true;
        normOnly.normalMapCacheId = 9603;
        normOnly.hasPbrOrm = false;
        normOnly.hasPbrRm = false;
        b.SetMaterial(normOnly);
        DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        CHECK(b.ActiveProgramHandle() == b.PbrShaderHandle());

        b.EndFrame();
        const Image stockOnly = Read(b);
        CHECK(Near(stockOnly.At(20, 44).r, stockOnly.At(20, 44).g, 2));
    }
    {
        resetAll();
        b.SetSsr(true, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc stockWall = Flat(BlendMode::Overwrite);
        stockWall.zTest = true;
        stockWall.zWrite = true;
        b.SetMaterial(stockWall);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        CHECK(b.ActiveProgramHandle() == b.ShaderHandle()); // pre-PBR stock skips gbuf write

        MaterialDesc floorMat = Textured(9604);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.ormChannels = 0;
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = 1.0f;
        b.SetMaterial(floorMat);
        DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        CHECK(b.ActiveProgramHandle() == b.PbrSsrShaderHandle());

        // Occluder after glossy PBR must switch to stockSsrShader_ and zero gbuf on right half.
        b.SetMaterial(stockWall);
        DrawTriangles(b, {floorVert(  0.0f, -9.9f, 20.0f, 0.0f, 0.0f),
                          floorVert(100.0f, -9.9f, 20.0f, 1.0f, 0.0f),
                          floorVert(100.0f, -9.9f, 80.0f, 1.0f, 1.0f),
                          floorVert(  0.0f, -9.9f, 20.0f, 0.0f, 0.0f),
                          floorVert(100.0f, -9.9f, 80.0f, 1.0f, 1.0f),
                          floorVert(  0.0f, -9.9f, 80.0f, 0.0f, 1.0f)});
        CHECK(b.ActiveProgramHandle() == b.StockSsrShaderHandle());

        b.EndFrame();
        const Image lazySsr = Read(b);
        CHECK(lazySsr.At(20, 44).r > lazySsr.At(20, 44).g + 40);
        CHECK(Near(lazySsr.At(48, 44).r, lazySsr.At(48, 44).g, 2));
    }

    // 3. Final-segment resolved MSAA+GTAO+SSR + identity-grade ui_.fbo present + ReadPixels parity.
    {
        resetAll();
        b.SetMsaaSamples(4);
        b.SetGtao(true, 1.25f, 24.0f);
        b.SetSsr(true, 1.0f);
        b.SetToneMap(3, 1.0f);
        b.SetBloom(true, 1.0f, 0.5f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f); // identity grade -> Opt D fast blit + ui_.fbo read

        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);

        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        // Back wall (z=80) with red left-to-right base + protruding corner step on right (z=66).
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, 0xffd02020u});
        DrawQuad(b, QuadDesc{   0.0f,   0.0f, 100.0f, 100.0f, 66.0f, 0xffc0c0c0u});

        // Glossy metallic PBR floor at y=-10, z=20..80 reflecting the red back wall.
        MaterialDesc floorMat = Textured(9604);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasPbrOrm = true;
        floorMat.ormChannels = 0;
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = 1.0f;
        b.SetMaterial(floorMat);
        DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});

        const Image midImg = Read(b);
        CHECK(!b.InUiPhase());

        // Affine HUD quad in top-left quadrant triggers BeginUiPhase (Opt C resolve+GTAO+SSR).
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat(BlendMode::Overwrite));
        DrawQuad(b, QuadDesc{-1.0f, 0.5f, -0.5f, 1.0f, 0.0f, 0xff8040c0u});
        CHECK(b.InUiPhase());

        b.EndFrame();
        const Image postImg = Read(b);

        // Read FBO 0 directly to confirm the Opt D identity blit matches ui_.fbo ReadPixels exactly.
        Image fbo0Img;
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
        gl.ReadPixels(0, 0, 64, 64, GL_BGRA, GL_UNSIGNED_BYTE, fbo0Img.bgra.data());
        for (int y = 0; y < 32; ++y) {
            std::uint8_t* top = fbo0Img.bgra.data() + static_cast<std::size_t>(y) * 64u * 4u;
            std::uint8_t* bot =
                fbo0Img.bgra.data() + static_cast<std::size_t>(63 - y) * 64u * 4u;
            std::swap_ranges(top, top + 64u * 4u, bot);
        }
        for (std::size_t i = 3; i < fbo0Img.bgra.size(); i += 4) fbo0Img.bgra[i] = 0xff;
        CHECK(postImg.bgra == fbo0Img.bgra);

        // HUD exact color preserved; SSR + GTAO active and matching mid-frame ReadPixels.
        EXPECT_PIXEL(postImg, 8, 8, 128, 64, 192, __LINE__, 2);
        CHECK(postImg.At(20, 44).r > postImg.At(20, 44).g + 30);
        CHECK(Near(postImg.At(20, 44).r, midImg.At(20, 44).r, 2));
        CHECK(postImg.At(29, 20).r < postImg.At(20, 20).r - 10); // GTAO darkened corner step
        CHECK(Near(postImg.At(29, 20).r, midImg.At(29, 20).r, 2));

        // Follow-up frame with non-identity gamma must NOT reuse the ungraded ui_.fbo readback.
        b.SetColorCorrection(0.5f, 0.5f, 2.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 50.0f, kWhite});
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat(BlendMode::Overwrite));
        DrawQuad(b, QuadDesc{-0.5f, -0.5f, 0.5f, 0.5f, 0.0f, 0xff404040u});
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 32, 32, 128, 128, 128, __LINE__, 4);
        // Regression: a color Clear(a=1.0) on a clean gbuf must NOT leave stale SSR mask bits
        // behind on plain stock surfaces drawn BEFORE the first glossy PBR draw in the segment.
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        b.SetGtao(false, 0.75f, 24.0f);
        b.SetBloom(false, 1.0f, 0.0f);
        b.SetToneMap(0, 1.0f);
        b.BeginFrame(64, 64);
        b.SetViewport(0, 0, 64, 64);
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);
        // Clear with RGB encoding an upward normal + low roughness + alpha=1.0 (UT99-style clear).
        b.Clear(true, 0.5f, 0.75f, 0.05f, 1.0f, true, 1.0f, false, 0);
        b.SetMaterial(wallMat);
        // Bright red upper wall + dark plain stock floor on the left half drawn BEFORE any PBR.
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, 0xffd02020u});
        DrawTriangles(b, {floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert(  -2.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert(  -2.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert(  -2.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        // Glossy PBR floor on the right half triggers SSR in this segment.
        b.SetMaterial(floorMat);
        DrawTriangles(b, {floorVert(  2.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert(100.0f, -10.0f, 20.0f, 1.0f, 0.0f),
                          floorVert(100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(  2.0f, -10.0f, 20.0f, 0.0f, 0.0f),
                          floorVert(100.0f, -10.0f, 80.0f, 1.0f, 1.0f),
                          floorVert(  2.0f, -10.0f, 80.0f, 0.0f, 1.0f)});
        b.EndFrame();
        const Image preStockSsr = Read(b);
        // Right half (glossy PBR) reflects red; left half (stock drawn before PBR) must stay gray.
        CHECK(preStockSsr.At(48, 44).r > preStockSsr.At(48, 44).g + 30);
        CHECK(Near(preStockSsr.At(16, 44).r, preStockSsr.At(16, 44).g, 4));
    }

    resetAll();
}

void TestProjectorAndOverlayParity(UrGLBackend& b) {
    // 1. Projected shadow texture (dark center 64, neutral gray 128 border) projected with q = 100
    //    in matrix column 2 (coord.z == 100, coord.w == 1). Verifies both SDR (ToneMap=0) and
    //    Neutral HDR (ToneMap=3), unlit neutrality under dark ambient lighting, Gradient fade,
    //    behind-projector clipping (coord.z <= 0), and 3D TexCoord0 static projector streams.
    constexpr std::uint64_t kShadowTexId = 0x5501;
    constexpr std::uint64_t kGradTexId = 0x5502;
    constexpr std::uint64_t kSkinDiffId = 0x5503;
    constexpr std::uint64_t kSkinNormId = 0x5504;
    constexpr std::uint64_t kShieldTexId = 0x5505;
    std::vector<std::uint8_t> shadowData(8 * 8 * 4);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const bool inside = (x >= 2 && x <= 5 && y >= 2 && y <= 5);
            const std::uint8_t v = inside ? 64 : 128; // 0.25 shadow vs 0.5 neutral gray
            const std::size_t idx = static_cast<std::size_t>(y * 8 + x) * 4;
            shadowData[idx + 0] = v;
            shadowData[idx + 1] = v;
            shadowData[idx + 2] = v;
            shadowData[idx + 3] = 255;
        }
    }
    CHECK(Upload(b, kShadowTexId, 8, 8, TexFormat::RGBA8, shadowData.data(), shadowData.size()) != 0);

    // Gradient: left half alpha=255 (full shadow), right half alpha=0 (faded to neutral 0.5).
    std::vector<std::uint8_t> gradData(4 * 4 * 4);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const std::uint8_t a = (x < 2) ? 255 : 0;
            const std::size_t idx = static_cast<std::size_t>(y * 4 + x) * 4;
            gradData[idx + 0] = 255;
            gradData[idx + 1] = 255;
            gradData[idx + 2] = 255;
            gradData[idx + 3] = a;
        }
    }
    CHECK(Upload(b, kGradTexId, 4, 4, TexFormat::RGBA8, gradData.data(), gradData.size()) != 0);

    for (int tm : {0, 3}) {
        b.SetToneMap(tm, 1.0f);
        b.SetBloom(false, 0.8f, 0.5f);
        b.SetColorCorrection(0.5f, 0.5f, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());

        // Bright gray floor (200/255) across the full view at z = 10.
        MaterialDesc floorMat = Flat(BlendMode::Overwrite);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        b.SetMaterial(floorMat);
        b.SetLighting(false, false, false, 0, false);
        DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, 0xffc8c8c8u});

        // Turn on dark static lighting to verify MaterialMode::Projector stays unlit!
        b.SetAmbientLight({0.05f, 0.05f, 0.05f, 1.0f});
        b.SetLighting(false, true, false, 0, false);

        // Project world (x, y) in [-10, 10] onto UV [0, 1] with q = 100 in column 2 (coord.w = 1):
        // u*q = 5*x + 50, v*q = 5*y + 50, q = 100 -> (u, v) = (0.05*x + 0.5, 0.05*y + 0.5).
        MaterialDesc projMat{};
        projMat.mode = MaterialMode::Projector;
        projMat.blendMode = BlendMode::Modulate;
        projMat.unlit = true;
        projMat.useVertexColor = false;
        projMat.zTest = true;
        projMat.zWrite = false;
        projMat.twoSided = true;
        projMat.stages[0].isValid = true;
        projMat.stages[0].texCacheId = kShadowTexId;
        projMat.stages[0].coordSource = 12; // TCS_ProjectorCoords
        projMat.stages[0].projected = true;
        projMat.stages[0].texMatrix = Mat4::Identity();
        projMat.stages[0].texMatrix.m[0] = 5.0f;
        projMat.stages[0].texMatrix.m[5] = 5.0f;
        projMat.stages[0].texMatrix.m[10] = 0.0f;
        projMat.stages[0].texMatrix.m[12] = 50.0f;
        projMat.stages[0].texMatrix.m[13] = 50.0f;
        projMat.stages[0].texMatrix.m[14] = 100.0f; // q = 100.0 while coord.w == 1.0
        b.SetMaterial(projMat);
        DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, kWhite});
        b.EndFrame();

        const Image img = Read(b);
        // Center (x=0, y=0 -> uv=0.5,0.5) must darken to ~50% of floor (200 * 2 * 0.25 = 100).
        const Rgb center = img.At(32, 32);
        const Rgb border = img.At(4, 4);
        CHECK(center.r < 120 && center.r > 70);
        // Border (outside shadow texel -> 0.5 neutral) stays ~200 (never darkened by ambient 0.05!).
        CHECK(Near(border.r, 200, 6) && Near(border.g, 200, 6) && Near(border.b, 200, 6));
        CHECK(static_cast<float>(center.r) / static_cast<float>(border.r) < 0.62f);

        // Behind projector (q = -100): must neutralize to 0.5 so floor stays 200 everywhere!
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetMaterial(floorMat);
        b.SetLighting(false, false, false, 0, false);
        DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, 0xffc8c8c8u});
        projMat.stages[0].texMatrix.m[14] = -100.0f;
        b.SetMaterial(projMat);
        DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, kWhite});
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 32, 32, 200, 200, 200, __LINE__, 6);
    }

    // 2. Gradient stage fade: left half (x<0 -> u<0.5 -> alpha=1) darkens, right half (alpha=0) stays 200.
    b.SetToneMap(0, 1.0f);
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
    MaterialDesc floorMat = Flat(BlendMode::Overwrite);
    floorMat.zTest = true;
    floorMat.zWrite = true;
    b.SetMaterial(floorMat);
    b.SetLighting(false, false, false, 0, false);
    DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, 0xffc8c8c8u});

    MaterialDesc gradProj{};
    gradProj.mode = MaterialMode::Projector;
    gradProj.blendMode = BlendMode::Modulate;
    gradProj.unlit = true;
    gradProj.useVertexColor = false;
    gradProj.zTest = true;
    gradProj.zWrite = false;
    gradProj.twoSided = true;
    gradProj.stages[0].isValid = true;
    gradProj.stages[0].texCacheId = kShadowTexId;
    gradProj.stages[0].coordSource = 12;
    gradProj.stages[0].projected = true;
    gradProj.stages[0].texMatrix = Mat4::Identity();
    gradProj.stages[0].texMatrix.m[0] = 0.0f;
    gradProj.stages[0].texMatrix.m[5] = 0.0f;
    gradProj.stages[0].texMatrix.m[10] = 0.0f;
    gradProj.stages[0].texMatrix.m[12] = 50.0f;
    gradProj.stages[0].texMatrix.m[13] = 50.0f;
    gradProj.stages[0].texMatrix.m[14] = 100.0f; // always samples center dark texel (0.5, 0.5)
    gradProj.stages[1].isValid = true;
    gradProj.stages[1].texCacheId = kGradTexId;
    gradProj.stages[1].coordSource = 12;
    gradProj.stages[1].projected = false;
    gradProj.stages[1].texMatrix = Mat4::Identity();
    gradProj.stages[1].texMatrix.m[0] = 0.05f;
    gradProj.stages[1].texMatrix.m[12] = 0.5f; // u = 0.05*x + 0.5
    b.SetMaterial(gradProj);
    DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, kWhite});
    b.EndFrame();
    const Image gradImg = Read(b);
    CHECK(gradImg.At(16, 32).r < 120);
    EXPECT_PIXEL(gradImg, 48, 32, 200, 200, 200, __LINE__, 6);

    // 3. Static projector 3D TexCoord0 stream (u*q, v*q, q) + vertex alpha fade.
    struct StaticProjVert {
        float pos[3];
        std::uint32_t color; // BGRA
        float uvq[3];
    };
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
    b.SetMaterial(floorMat);
    b.SetLighting(false, false, false, 0, false);
    DrawQuad(b, QuadDesc{-20.0f, -20.0f, 20.0f, 20.0f, 10.0f, 0xffc8c8c8u});
    MaterialDesc statProj{};
    statProj.mode = MaterialMode::Projector;
    statProj.blendMode = BlendMode::Modulate;
    statProj.unlit = true;
    statProj.useVertexColor = true;
    statProj.zTest = true;
    statProj.zWrite = false;
    statProj.twoSided = true;
    statProj.stages[0].isValid = true;
    statProj.stages[0].texCacheId = kShadowTexId;
    statProj.stages[0].coordSource = 0;
    statProj.stages[0].projected = true;
    statProj.stages[0].texMatrix = Mat4::Identity();
    b.SetMaterial(statProj);
    // Left half: alpha=255, uvq=(25, 25, 50) -> uv=(0.5, 0.5) (dark shadow).
    // Right half: alpha=0 -> fades to neutral 0.5 (floor stays 200).
    const StaticProjVert sv[12] = {
        {{-20.0f,  20.0f, 10.0f}, 0xffffffffu, {25.0f, 25.0f, 50.0f}},
        {{  0.0f,  20.0f, 10.0f}, 0xffffffffu, {25.0f, 25.0f, 50.0f}},
        {{  0.0f, -20.0f, 10.0f}, 0xffffffffu, {25.0f, 25.0f, 50.0f}},
        {{-20.0f,  20.0f, 10.0f}, 0xffffffffu, {25.0f, 25.0f, 50.0f}},
        {{  0.0f, -20.0f, 10.0f}, 0xffffffffu, {25.0f, 25.0f, 50.0f}},
        {{-20.0f, -20.0f, 10.0f}, 0xffffffffu, {25.0f, 25.0f, 50.0f}},
        {{  0.0f,  20.0f, 10.0f}, 0x00ffffffu, {25.0f, 25.0f, 50.0f}},
        {{ 20.0f,  20.0f, 10.0f}, 0x00ffffffu, {25.0f, 25.0f, 50.0f}},
        {{ 20.0f, -20.0f, 10.0f}, 0x00ffffffu, {25.0f, 25.0f, 50.0f}},
        {{  0.0f,  20.0f, 10.0f}, 0x00ffffffu, {25.0f, 25.0f, 50.0f}},
        {{ 20.0f, -20.0f, 10.0f}, 0x00ffffffu, {25.0f, 25.0f, 50.0f}},
        {{  0.0f, -20.0f, 10.0f}, 0x00ffffffu, {25.0f, 25.0f, 50.0f}},
    };
    std::int32_t svOff = 0;
    const GLuint svVbo = b.UploadDynamicVertexBuffer(sv, sizeof(sv), &svOff);
    CHECK(svVbo != 0);
    StreamLayout svLayout{};
    svLayout.streamCount = 1;
    svLayout.streams[0].vbo = svVbo;
    svLayout.streams[0].stride = static_cast<std::int32_t>(sizeof(StaticProjVert));
    svLayout.streams[0].baseOffset = svOff;
    svLayout.streams[0].attribCount = 3;
    svLayout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                      static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    svLayout.streams[0].attribs[1] = {static_cast<std::uint8_t>(VertexAttribFunc::Diffuse),
                                      static_cast<std::uint8_t>(VertexAttribType::Color),
                                      static_cast<std::uint16_t>(offsetof(StaticProjVert, color))};
    svLayout.streams[0].attribs[2] = {static_cast<std::uint8_t>(VertexAttribFunc::TexCoord0),
                                      static_cast<std::uint8_t>(VertexAttribType::Float3),
                                      static_cast<std::uint16_t>(offsetof(StaticProjVert, uvq))};
    b.BindVertexStreams(svLayout);
    b.BindIndexBuffer(0, 0, 2, 0);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 4, 0, 11);
    b.EndFrame();
    const Image statImg = Read(b);
    CHECK(statImg.At(16, 32).r < 120);
    EXPECT_PIXEL(statImg, 48, 32, 200, 200, 200, __LINE__, 6);

    // 4. Overlay shader on PBR bare skin: preserveSpecularOverlay bypasses skin reflDamp (0.25)
    //    so PlayerShieldSh/WeaponUDamageShader glow at full brightness across armor and skin.
    CHECK(UploadSolid(b, kSkinDiffId, 40, 30, 25) != 0);
    CHECK(UploadSolid(b, kSkinNormId, 128, 128, 255) != 0);
    CHECK(UploadSolid(b, kShieldTexId, 240, 200, 0) != 0);
    const auto renderSkinSpec = [&](bool preserveOverlay) {
        b.SetToneMap(0, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetAmbientLight({0.4f, 0.4f, 0.4f, 1.0f});
        b.SetLighting(false, true, false, 0, false);
        MaterialDesc m{};
        m.mode = MaterialMode::Shader;
        m.blendMode = BlendMode::Overwrite;
        m.zTest = true;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kSkinNormId;
        m.bareSkinMatte = true;
        m.preserveSpecularOverlay = preserveOverlay;
        m.stages[0].isValid = true;
        m.stages[0].texCacheId = kSkinDiffId;
        m.stages[2].isValid = true;
        m.stages[2].texCacheId = kShieldTexId;
        m.stages[3].hasConstColor = true;
        m.stages[3].constColor = {1.0f, 1.0f, 1.0f, 1.0f};
        b.SetMaterial(m);
        DrawQuad(b, QuadDesc{-10.0f, -10.0f, 10.0f, 10.0f, 10.0f, kWhite});
        b.EndFrame();
        return Read(b).At(32, 32);
    };
    const Rgb damped = renderSkinSpec(false);
    const Rgb fullOv = renderSkinSpec(true);
    CHECK(damped.r < 110);
    CHECK(fullOv.r > 230 && fullOv.g > 190);

    // 5. Multi-pass pbrShader_ base + stock shader_ GL_LEQUAL overlay on identical tilted geometry
    //    must pass depth test at every pixel (invariant gl_Position).
    b.SetToneMap(0, 1.0f);
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
    b.SetAmbientLight({0.3f, 0.3f, 0.3f, 1.0f});
    b.SetLighting(false, true, false, 0, false);
    const std::vector<Vertex> tilted = {
        MakeVertex(-12.0f,  12.0f, 12.0f, kWhite, 0.0f, 0.0f),
        MakeVertex( 12.0f,  12.0f, 27.5f, kWhite, 1.0f, 0.0f),
        MakeVertex( 12.0f, -12.0f, 19.3f, kWhite, 1.0f, 1.0f),
        MakeVertex(-12.0f,  12.0f, 12.0f, kWhite, 0.0f, 0.0f),
        MakeVertex( 12.0f, -12.0f, 19.3f, kWhite, 1.0f, 1.0f),
        MakeVertex(-12.0f, -12.0f,  9.7f, kWhite, 0.0f, 1.0f),
    };
    MaterialDesc pbrBase{};
    pbrBase.mode = MaterialMode::Simple;
    pbrBase.blendMode = BlendMode::Overwrite;
    pbrBase.zTest = true;
    pbrBase.zWrite = true;
    pbrBase.twoSided = true;
    pbrBase.hasNormalMap = true;
    pbrBase.normalMapCacheId = kSkinNormId;
    pbrBase.stages[0].isValid = true;
    pbrBase.stages[0].texCacheId = kSkinDiffId;
    b.SetMaterial(pbrBase);
    DrawTriangles(b, tilted);

    MaterialDesc stockOverlay = Flat(BlendMode::Additive);
    stockOverlay.zTest = true;
    stockOverlay.zWrite = false;
    stockOverlay.useConstantColor = true;
    stockOverlay.constantColor = {0.0f, 0.8f, 0.9f, 1.0f};
    b.SetLighting(false, false, false, 0, false);
    b.SetMaterial(stockOverlay);
    DrawTriangles(b, tilted);
    b.EndFrame();
    const Image invImg = Read(b);
    for (int y : {22, 32, 42}) {
        for (int x : {22, 32, 42}) {
            CHECK(invImg.At(x, y).g > 180 && invImg.At(x, y).b > 200);
        }
    }
    b.SetLighting(false, false, false, 0, false);
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
}

void TestBspLightmapAndColorMod2XParity(UrGLBackend& b) {
    // 1. UT2004 BSP surfaces call EnableLighting(UseDynamic=false, UseStatic=false,
    //    Modulate2X=true, LightmapTexture!=null). Lightmap must be bound and sampled even
    //    when useStaticLighting is false, and doubled by Modulate2X.
    const std::uint64_t whiteTex = 0x71001u;
    const std::uint64_t lmTex = 0x71002u;
    UploadSolid(b, whiteTex, 255, 255, 255);
    UploadSolid(b, lmTex, 64, 32, 16); // * 2X -> (128, 64, 32)

    MaterialDesc bspMat = Textured(whiteTex);
    bspMat.useVertexColor = false;
    bspMat.modulateLighting2X = true;

    Begin(b, 0, 0, 0);
    b.SetAmbientLight({1.0f, 1.0f, 1.0f, 1.0f}); // must NOT override lightmap
    b.SetLighting(false, false, true, lmTex, false, false);
    b.SetMaterial(bspMat);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, kWhite});
    b.EndFrame();
    const Image bspImg = Read(b);
    EXPECT_PIXEL(bspImg, 32, 32, 128, 64, 32, __LINE__, 3);

    // 2. UColorModifier + SetGlobalColor with Modulate2X=true (UT2004 Terrain DecoLayers /
    //    foliage tufts) multiplies RGB by ColorMod * GlobalColor * 2.0 (matching stock
    //    OpenGLDrv.so GL_CONSTANT stage RGB_SCALE=2.0).
    MaterialDesc decoMat = bspMat;
    decoMat.hasColorMod = true;
    decoMat.colorModTint = {1.0f, 1.0f, 1.0f, 1.0f};
    Begin(b, 0, 0, 0);
    b.SetLighting(false, false, true, 0, false, false);
    b.SetMaterial(decoMat);
    b.SetGlobalColor({0.25f, 0.50f, 0.125f, 1.0f}); // * 2X -> (0.5, 1.0, 0.25) = (128, 255, 64)
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, kWhite});
    b.EndFrame();
    const Image decoImg = Read(b);
    EXPECT_PIXEL(decoImg, 32, 32, 128, 255, 64, __LINE__, 3);

    // Reset global color and release scratch textures.
    b.SetGlobalColor({1.0f, 1.0f, 1.0f, 1.0f});
    b.SetLighting(false, false, false, 0, false, false);
}

void TestMetallicIblSsrOverlayProjectorParity(UrGLBackend& b) {
    constexpr std::uint64_t kGold = 0x72001u, kGreen = 0x72002u, kGray = 0x72003u,
                            kBlack = 0x72004u, kNorm = 0x72005u, kProjTex = 0x72006u;
    CHECK(UploadSolid(b, kGold, 140, 115, 87) != 0);
    CHECK(UploadSolid(b, kGreen, 71, 122, 71) != 0);
    CHECK(UploadSolid(b, kGray, 128, 128, 128) != 0);
    CHECK(UploadSolid(b, kBlack, 0, 0, 0) != 0);
    CHECK(UploadSolid(b, kNorm, 128, 128, 255) != 0);
    CHECK(UploadSolid(b, kProjTex, 200, 160, 120) != 0);

    // 1. Metallic team-color IBL parity: neutral sky/ground + albedo-tinted ab.y + scalar
    //    energy conservation keep Gold warm and Green green-dominant under cool-blue lighting.
    const auto renderTeamIbl = [&](std::uint64_t tex, float metallic, float roughness,
                                   Vec3 ambient, Vec3 lightCol, bool iblOn) {
        b.SetToneMap(0, 1.0f);
        b.SetSsr(false, 1.0f);
        b.SetAmbientIbl(iblOn);
        Begin(b, 0, 0, 0);
        b.SetUpVector({0.0f, 0.0f, -1.0f});
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(true, false, false, 0, false);
        b.SetAmbientLight({ambient.x, ambient.y, ambient.z, 1.0f});
        LightDesc l;
        l.enabled = true;
        l.directional = true;
        l.direction = {0.5f, 0.0f, 0.866f};
        l.color = lightCol;
        b.SetLight(0, l);
        MaterialDesc m = Textured(tex);
        m.hasNormalMap = true;
        m.normalMapCacheId = kNorm;
        m.hasPbrRm = true;
        m.roughness = roughness;
        m.metallic = metallic;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        b.EndFrame();
        return Read(b).At(32, 32);
    };
    const Rgb goldCool = renderTeamIbl(kGold, 0.75f, 0.3f, {0.15f, 0.22f, 0.38f},
                                       {0.35f, 0.38f, 0.45f}, true);
    const Rgb greenCool = renderTeamIbl(kGreen, 0.72f, 0.35f, {0.15f, 0.22f, 0.38f},
                                        {0.35f, 0.38f, 0.45f}, true);
    const Rgb grayNeutral = renderTeamIbl(kGray, 1.0f, 0.1f, {0.25f, 0.25f, 0.25f},
                                          {0.0f, 0.0f, 0.0f}, true);
    CHECK(goldCool.r > goldCool.b);
    CHECK(greenCool.g > greenCool.r && greenCool.g > greenCool.b + 5);
    CHECK(Near(grayNeutral.r, grayNeutral.g, 1) && Near(grayNeutral.g, grayNeutral.b, 1));

    // 2. Metallic SSR tints reflections by surface chroma while dielectrics stay untinted.
    const auto renderSsrTint = [&](std::uint64_t floorTex, float metallic, std::uint32_t wallCol) {
        b.SetToneMap(0, 1.0f);
        b.SetAmbientIbl(false);
        b.SetSsr(true, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc wallMat = Flat(BlendMode::Overwrite);
        wallMat.zTest = true;
        wallMat.zWrite = true;
        b.SetMaterial(wallMat);
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, wallCol});
        MaterialDesc floorMat = Textured(floorTex);
        floorMat.zTest = true;
        floorMat.zWrite = true;
        floorMat.twoSided = true;
        floorMat.hasNormalMap = true;
        floorMat.normalMapCacheId = kNorm;
        floorMat.hasPbrRm = true;
        floorMat.roughness = 0.05f;
        floorMat.metallic = metallic;
        b.SetMaterial(floorMat);
        auto floorVert = [](float x, float y, float z, float u, float v) {
            return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {u, v}};
        };
        const Vertex f0 = floorVert(-100.0f, -10.0f, 20.0f, 0.0f, 0.0f);
        const Vertex f1 = floorVert( 100.0f, -10.0f, 20.0f, 1.0f, 0.0f);
        const Vertex f2 = floorVert( 100.0f, -10.0f, 80.0f, 1.0f, 1.0f);
        const Vertex f3 = floorVert(-100.0f, -10.0f, 80.0f, 0.0f, 1.0f);
        DrawTriangles(b, {f0, f1, f2, f0, f2, f3});
        b.EndFrame();
        return Read(b).At(20, 44);
    };
    const Rgb goldSsr = renderSsrTint(kGold, 1.0f, kWhite);
    const Rgb dielSsr = renderSsrTint(kGray, 0.0f, kWhite);
    const Rgb goldBlueSsr = renderSsrTint(kGold, 1.0f, 0xff2060ffu); // ARGB/BGRA-le -> bright blue wall
    const Rgb dielBlueSsr = renderSsrTint(kGray, 0.0f, 0xff2060ffu);
    std::printf("parity: goldCool=(%d,%d,%d) greenCool=(%d,%d,%d) gray=(%d,%d,%d) "
                "goldSsr=(%d,%d,%d) dielSsr=(%d,%d,%d) goldBlue=(%d,%d,%d) dielBlue=(%d,%d,%d)\n",
                goldCool.r, goldCool.g, goldCool.b, greenCool.r, greenCool.g, greenCool.b,
                grayNeutral.r, grayNeutral.g, grayNeutral.b, goldSsr.r, goldSsr.g, goldSsr.b,
                dielSsr.r, dielSsr.g, dielSsr.b, goldBlueSsr.r, goldBlueSsr.g, goldBlueSsr.b,
                dielBlueSsr.r, dielBlueSsr.g, dielBlueSsr.b);
    CHECK(goldSsr.r > 180 && goldSsr.r > goldSsr.g && goldSsr.g > goldSsr.b + 30);
    CHECK(dielSsr.r > 135 && Near(dielSsr.r, dielSsr.b, 2));
    // Tinted metallic reflection keeps gold warmth (far below untinted B-R > 120); dielectric stays blue.
    CHECK(goldBlueSsr.b - goldBlueSsr.r < 95 && goldBlueSsr.r > 55);
    CHECK(dielBlueSsr.b > dielBlueSsr.r + 15);
    b.SetSsr(false, 1.0f);

    // 3. Overlay shader suppresses AmbientIBL and RimColor; Translucent/Additive zero pbrSpec.
    const auto renderOverlay = [&](bool preserveOv, bool iblOn, float rimStr) {
        b.SetAmbientIbl(iblOn);
        Begin(b, 0, 0, 0);
        b.SetUpVector({0.0f, 0.0f, -1.0f});
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, true, false, 0, false);
        b.SetAmbientLight({0.25f, 0.25f, 0.25f, 1.0f});
        MaterialDesc m = Textured(kGray);
        m.hasNormalMap = true;
        m.normalMapCacheId = kNorm;
        m.hasPbrRm = true;
        m.roughness = 0.1f;
        m.metallic = 1.0f;
        m.preserveSpecularOverlay = preserveOv;
        m.rimColor = {1.0f, 0.2f, 0.2f};
        m.rimStrength = rimStr;
        m.rimPower = 1.0f;
        b.SetMaterial(m);
        const Vertex q0 = MakeVertex(-1.0f, -1.0f, 0.0f, kWhite, 0.0f, 0.0f);
        const Vertex q1 = MakeVertex( 1.0f, -1.0f, 0.0f, kWhite, 1.0f, 0.0f);
        const Vertex q2 = MakeVertex( 1.0f,  1.0f, 0.0f, kWhite, 1.0f, 1.0f);
        const Vertex q3 = MakeVertex(-1.0f,  1.0f, 0.0f, kWhite, 0.0f, 1.0f);
        auto tilted = [](Vertex v) {
            v.normal[0] = 0.866f;
            v.normal[1] = 0.0f;
            v.normal[2] = -0.5f;
            return v;
        };
        DrawTriangles(b, {tilted(q0), tilted(q1), tilted(q2), tilted(q0), tilted(q2), tilted(q3)});
        b.EndFrame();
        return Read(b).At(32, 32);
    };
    const Rgb nonOvWithFx = renderOverlay(false, true, 1.0f);
    const Rgb ovClean = renderOverlay(true, false, 0.0f);
    const Rgb ovWithFx = renderOverlay(true, true, 1.0f);
    CHECK(nonOvWithFx.r > ovClean.r + 10);
    CHECK(ovClean.r == ovWithFx.r && ovClean.g == ovWithFx.g && ovClean.b == ovWithFx.b);
    b.SetAmbientIbl(false);

    for (BlendMode bm : {BlendMode::Translucent, BlendMode::Additive}) {
        Begin(b, 20, 30, 40);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(true, false, false, 0, false);
        LightDesc l;
        l.enabled = true;
        l.directional = true;
        l.direction = {0.0f, 0.0f, 1.0f};
        l.color = {1.0f, 1.0f, 1.0f};
        b.SetLight(0, l);
        MaterialDesc m = Textured(kBlack);
        m.blendMode = bm;
        m.hasNormalMap = true;
        m.normalMapCacheId = kNorm;
        m.hasPbrRm = true;
        m.roughness = 0.1f;
        m.metallic = 0.0f;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 32, 32, 20, 30, 40, __LINE__, 1);
    }

    // 4. Unlit projector never gets colorMod 2X scaling on non-Modulate blend modes.
    for (BlendMode bm : {BlendMode::AlphaBlend, BlendMode::Additive}) {
        const auto renderProj = [&](bool mod2x) {
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, false, mod2x, 0, false);
            MaterialDesc m = Textured(kProjTex);
            m.mode = MaterialMode::Projector;
            m.unlit = true;
            m.blendMode = bm;
            m.hasColorMod = true;
            m.colorModTint = {0.4f, 0.4f, 0.4f, 1.0f};
            m.modulateLighting2X = mod2x;
            b.SetMaterial(m);
            DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, kWhite});
            b.EndFrame();
            return Read(b).At(32, 32);
        };
        const Rgb p1x = renderProj(false);
        const Rgb p2x = renderProj(true);
        CHECK(p1x.r == p2x.r && p1x.g == p2x.g && p1x.b == p2x.b);
    }

    b.SetAmbientIbl(false);
    b.SetSsr(false, 1.0f);
    b.SetLighting(false, false, false, 0, false);
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
}

void TestUe1MacroEmissive(UrGLBackend& b) {
    constexpr std::uint64_t diffuse = 19621, macro = 19622, emissive = 19623;
    CHECK(UploadSolid(b, diffuse, 200, 120, 80));
    CHECK(UploadSolid(b, macro, 128, 128, 128));
    const std::uint8_t glow[] = {0, 100, 0, 0, 0, 100, 0, 255};
    CHECK(Upload(b, emissive, 2, 1, TexFormat::RGBA8, glow, sizeof(glow)));
    for (float scale : {0.0f, 1.0f, 2.0f}) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(diffuse);
        m.mode = MaterialMode::Shader;
        m.useVertexColor = false;
        m.hasMacro = true;
        m.stages[2].isValid = m.stages[4].isValid = true;
        m.stages[2].texCacheId = macro;
        m.stages[4].texCacheId = emissive;
        m.legacySlotMask &= ~(1u << 2);
        m.selfIllumMaskExpr = kExprStageBase + 4;
        m.emissiveScale = scale;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        const auto image = Read(b);
        EXPECT_PIXEL(image, 8, 32, 100, 60, 40, __LINE__, 3);
        if (scale == 0) {
            EXPECT_PIXEL(image, 56, 32, 100, 60, 40, __LINE__, 3);
        } else {
            EXPECT_PIXEL(image, 56, 32, 0, static_cast<int>(100 * scale), 0, __LINE__, 3);
        }
    }
}

void TestUe1ParityAndRg8(UrGLBackend& b) {
    // 1. MacroTexture 1X parity: 0.5 gray macro darkens white diffuse to ~0.5x (not 1.0x).
    constexpr std::uint64_t kWhiteTex = 19601;
    constexpr std::uint64_t kHalfGrayTex = 19602;
    constexpr std::uint64_t kDarkGrayTex = 19603;
    constexpr std::uint64_t kDetailTex = 19604;
    constexpr std::uint64_t kEmissiveTex = 19605;
    constexpr std::uint64_t kBlueAlphaTex = 19606;
    constexpr std::uint64_t kFogMapRedHalf = 19607;
    constexpr std::uint64_t kBlackTex = 19608;
    constexpr std::uint64_t kFogMapFull = 19609;
    constexpr std::uint64_t kRg8Tex = 19610;
    constexpr std::uint64_t kRg8FlatNorm = 19611;

    const std::uint8_t whiteBgra[4] = {255, 255, 255, 255};
    const std::uint8_t halfGrayBgra[4] = {128, 128, 128, 255};
    const std::uint8_t darkGrayBgra[4] = {80, 80, 80, 255};
    const std::uint8_t detailBgra[4] = {192, 192, 192, 255};
    const std::uint8_t emissiveGreenBgra[4] = {0, 220, 0, 255};
    const std::uint8_t blueHalfAlphaBgra[4] = {200, 0, 0, 128}; // BGRA -> R=0, G=0, B=200, A=128
    const std::uint8_t fogMapRedHalfBgra[4] = {0, 0, 200, 128}; // BGRA -> R=200, G=0, B=0, A=128
    const std::uint8_t blackBgra[4] = {0, 0, 0, 255};
    const std::uint8_t fogMapFullBgra[4] = {0, 0, 255, 255};
    const std::uint8_t rg8Pixels[8] = {200, 100, 200, 100, 200, 100, 200, 100};
    const std::uint8_t rg8FlatPixels[8] = {128, 128, 128, 128, 128, 128, 128, 128};

    CHECK(Upload(b, kWhiteTex, 1, 1, TexFormat::RGBA8, whiteBgra, sizeof(whiteBgra)) != 0);
    CHECK(Upload(b, kHalfGrayTex, 1, 1, TexFormat::RGBA8, halfGrayBgra, sizeof(halfGrayBgra)) != 0);
    CHECK(Upload(b, kDarkGrayTex, 1, 1, TexFormat::RGBA8, darkGrayBgra, sizeof(darkGrayBgra)) != 0);
    CHECK(Upload(b, kDetailTex, 1, 1, TexFormat::RGBA8, detailBgra, sizeof(detailBgra)) != 0);
    CHECK(Upload(b, kEmissiveTex, 1, 1, TexFormat::RGBA8, emissiveGreenBgra,
                 sizeof(emissiveGreenBgra)) != 0);
    CHECK(Upload(b, kBlueAlphaTex, 1, 1, TexFormat::RGBA8, blueHalfAlphaBgra,
                 sizeof(blueHalfAlphaBgra)) != 0);
    CHECK(Upload(b, kFogMapRedHalf, 1, 1, TexFormat::RGBA8, fogMapRedHalfBgra,
                 sizeof(fogMapRedHalfBgra)) != 0);
    CHECK(Upload(b, kBlackTex, 1, 1, TexFormat::RGBA8, blackBgra, sizeof(blackBgra)) != 0);
    CHECK(Upload(b, kFogMapFull, 1, 1, TexFormat::RGBA8, fogMapFullBgra,
                 sizeof(fogMapFullBgra)) != 0);
    CHECK(Upload(b, kRg8Tex, 2, 2, TexFormat::RG8, rg8Pixels, sizeof(rg8Pixels)) != 0);
    CHECK(Upload(b, kRg8FlatNorm, 2, 2, TexFormat::RG8, rg8FlatPixels,
                 sizeof(rg8FlatPixels)) != 0);

    {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kWhiteTex);
        m.useVertexColor = false;
        m.hasMacro = true;
        m.stages[2].texCacheId = kHalfGrayTex;
        m.stages[2].isValid = true;
        m.stages[2].coordSource = 0;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 32, 32, 128, 128, 128, __LINE__, 3);
    }

    // 2. UE1 DetailTexture multi-octave (detailOctaves=2, detailUsesTexCoord=true) with
    //    simultaneous _E emissive on stages[4].
    {
        const auto renderDetailEmissive = [&](int octaves) {
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, false, false, 0, false);
            MaterialDesc m = Textured(kDarkGrayTex);
            m.mode = MaterialMode::Shader;
            m.useVertexColor = false;
            m.hasDetail = true;
            m.detailOctaves = octaves;
            m.detailCacheId = kDetailTex;
            m.detailUsesTexCoord = true;
            m.stages[5].coordSource = 0;
            m.stages[5].isValid = false;
            m.stages[4].texCacheId = kEmissiveTex;
            m.stages[4].isValid = true;
            m.stages[4].coordSource = 0;
            m.extraConstColors[0] = {0.0f, 0.0f, 0.0f, 0.5f};
            m.selfIllumMaskExpr = kExprConstBase + 0;
            b.SetMaterial(m);
            DrawQuad(b);
            b.EndFrame();
            return Read(b).At(32, 32);
        };
        const Rgb oct1 = renderDetailEmissive(1);
        const Rgb oct2 = renderDetailEmissive(2);
        // 1 octave: lit = 80 * (192/255 * 2.0) = 120.5; mix(120.5, (0,220,0), 0.5) = (60, 170, 60)
        // 2 octaves: lit = 80 * (192/255 * 2.0039)^2 = 182.2; mix(182.2, (0,220,0), 0.5) = (91, 201, 91)
        CHECK(oct2.r > oct1.r + 20);
        CHECK(Near(oct1.r, 60, 4) && Near(oct1.g, 170, 4));
        CHECK(Near(oct2.r, 91, 4) && Near(oct2.g, 201, 4));
    }

    // 3. applyLayeredFog on BlendMode::AlphaBlend (no alpha^2 attenuation) and BlendMode::Modulate (lerp toward 0.5).
    {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kBlueAlphaTex);
        m.blendMode = BlendMode::AlphaBlend;
        m.useVertexColor = false;
        m.hasFogMap = true;
        m.stages[3].texCacheId = kFogMapRedHalf;
        m.stages[3].isValid = true;
        m.stages[3].coordSource = 0;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        // Shader: rgb = (0,0,200/255)*(1-128/255) + (200/255,0,0) = (0.784, 0, 0.390).
        // Hardware SRC_ALPHA over black: * 128/255 -> R~100, G=0, B~50 (would be R~50 if alpha^2).
        EXPECT_PIXEL(Read(b), 32, 32, 100, 0, 50, __LINE__, 4);
    }
    {
        Begin(b, 128, 128, 128);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kBlackTex);
        m.blendMode = BlendMode::Modulate;
        m.useVertexColor = false;
        m.hasFogMap = true;
        m.stages[3].texCacheId = kFogMapFull;
        m.stages[3].isValid = true;
        m.stages[3].coordSource = 0;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        // Modulate fogA=1.0 lerps rgb toward 0.5; 2 * 0.5 * (128/255) = 128/255.
        EXPECT_PIXEL(Read(b), 32, 32, 128, 128, 128, __LINE__, 3);
    }

    // 4. TexFormat::RG8 upload, direct sampling, and 2-channel normal-map Z reconstruction.
    {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kRg8Tex);
        m.useVertexColor = false;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 32, 32, 200, 100, 0, __LINE__, 2);
    }
    {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(true, false, false, 0, false);
        LightDesc l;
        l.enabled = true;
        l.directional = true;
        l.direction = {0.0f, 0.0f, 1.0f};
        l.color = {1.0f, 1.0f, 1.0f};
        b.SetLight(0, l);
        MaterialDesc m = Textured(kWhiteTex);
        m.useVertexColor = false;
        m.hasNormalMap = true;
        m.normalMapCacheId = kRg8FlatNorm;
        m.hasPbrRm = true;
        m.roughness = 0.9f;
        m.metallic = 0.0f;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        b.EndFrame();
        // Flat RG8 normal (128,128) reconstructs +Z so front-facing light illuminates the quad.
        const Rgb lit = Read(b).At(32, 32);
        CHECK(lit.r > 180 && lit.g > 180 && lit.b > 180);
    }

    // 5. Claude #2: PF_Highlighted (BlendMode::Premultiplied) PBR specular alpha behavior.
    //    - Transparent texel (alpha=0) must produce 0 specular glow (both Gouraud and lightmapped).
    //    - Opaque texel (alpha=1) with premultiplied vertex alpha=0.5 scales linearly once (not squared).
    {
        UploadPbrTextures(b);
        constexpr std::uint64_t kTransBlackTex = 9950;
        constexpr std::uint64_t kOpaqueWhiteTex = 9951;
        constexpr std::uint64_t kHalfLmTex = 9952;
        const std::uint8_t transBlackBgra[4] = {0, 0, 0, 0};
        const std::uint8_t opaqueWhiteBgra[4] = {255, 255, 255, 255};
        const std::uint8_t halfLmBgra[4] = {128, 128, 128, 255};
        CHECK(Upload(b, kTransBlackTex, 1, 1, TexFormat::RGBA8, transBlackBgra,
                     sizeof(transBlackBgra)) != 0);
        CHECK(Upload(b, kOpaqueWhiteTex, 1, 1, TexFormat::RGBA8, opaqueWhiteBgra,
                     sizeof(opaqueWhiteBgra)) != 0);
        CHECK(Upload(b, kHalfLmTex, 1, 1, TexFormat::RGBA8, halfLmBgra, sizeof(halfLmBgra)) != 0);

        const auto renderPremulPbr = [&](std::uint64_t diffTex, std::uint32_t vcol, float specScale,
                                         std::uint64_t lmId, bool overbright = false) {
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, overbright, overbright, lmId, false);
            MaterialDesc m = Pbr(diffTex, kFlatN, kOrmSmooth);
            m.blendMode = BlendMode::Premultiplied;
            m.ue1BakedPbr = true;
            m.specularScale = specScale;
            b.SetMaterial(m);
            DrawLit(b, vcol);
            b.EndFrame();
            return Read(b).At(32, 32);
        };

        // Premultiplied transparent texel (0,0,0,0) with bright vertex color -> MUST be strictly (0,0,0)!
        // (Without multiplying pbrSpec by texture alpha, dielectric f0=0.04 produces ghost glow.)
        const Rgb transGouraud = renderPremulPbr(kTransBlackTex, 0xffffffffu, 4.0f, 0);
        CHECK(transGouraud.r == 0 && transGouraud.g == 0 && transGouraud.b == 0);

        // Premultiplied transparent texel (0,0,0,0) with lightmap -> MUST be strictly (0,0,0)!
        const Rgb transLm = renderPremulPbr(kTransBlackTex, 0xffffffffu, 4.0f, kHalfLmTex);
        CHECK(transLm.r == 0 && transLm.g == 0 && transLm.b == 0);

        // Opaque texel (alpha=1) with full alpha (light=0.5) vs premultiplied half alpha (light=0.25):
        // specular delta must scale by ~0.5x (linear once), NOT 0.25x (double-multiplied)!
        const int fullNoSpec = renderPremulPbr(kOpaqueWhiteTex, 0xff808080u, 0.0f, 0).g;
        const int fullSpec = renderPremulPbr(kOpaqueWhiteTex, 0xff808080u, 4.0f, 0).g;
        const int halfNoSpec = renderPremulPbr(kOpaqueWhiteTex, 0x80404040u, 0.0f, 0).g;
        const int halfSpec = renderPremulPbr(kOpaqueWhiteTex, 0x80404040u, 4.0f, 0).g;
        const int fullDelta = fullSpec - fullNoSpec;
        const int halfDelta = halfSpec - halfNoSpec;
        CHECK(fullSpec < 250 && fullDelta >= 10);
        CHECK(Near(halfSpec * 2, fullSpec, 6));
        CHECK(Near(halfDelta * 2, fullDelta, 4));

        // UT99's default lighting halves the packed RGB, then doubles it in the shader.
        const auto highlight = [&](std::uint32_t color) {
            const int on = renderPremulPbr(kOpaqueWhiteTex, color, 4.0f, 0, true).g;
            const int off = renderPremulPbr(kOpaqueWhiteTex, color, 0.0f, 0, true).g;
            CHECK(on < 250);
            return on - off;
        };
        const int full2x = highlight(0xff404040u), half2x = highlight(0x80202020u);
        std::printf("UT99 overbright highlight: full=%d half=%d\n", full2x, half2x);
        CHECK(full2x >= 10 && Near(half2x * 2, full2x, 4));
        CHECK(renderPremulPbr(kTransBlackTex, kWhite, 4.0f, 0, true).g == 0);
    }

    // 6. Codex M6: UpdateTextureRect on native TexFormat::L8 (GL_RED) and TexFormat::RG8 (GL_RG).
    {
        constexpr std::uint64_t kDynL8 = 9960;
        constexpr std::uint64_t kDynRg8 = 9961;
        const std::vector<std::uint8_t> initL8(4 * 4, 40);
        std::vector<std::uint8_t> initRg8;
        for (int i = 0; i < 4 * 4; ++i) initRg8.insert(initRg8.end(), {20, 40});
        CHECK(Upload(b, kDynL8, 4, 4, TexFormat::L8, initL8.data(), initL8.size()) != 0);
        CHECK(Upload(b, kDynRg8, 4, 4, TexFormat::RG8, initRg8.data(), initRg8.size()) != 0);

        const std::vector<std::uint8_t> patchL8(2 * 4, 200);
        CHECK(b.UpdateTextureRect(kDynL8, 2, 0, 2, 4, patchL8.data()));
        CHECK(!b.UpdateTextureRect(kDynL8, 3, 0, 2, 4, patchL8.data()));

        std::vector<std::uint8_t> patchRg8;
        for (int i = 0; i < 2 * 4; ++i) patchRg8.insert(patchRg8.end(), {180, 90});
        CHECK(b.UpdateTextureRect(kDynRg8, 2, 0, 2, 4, patchRg8.data()));
        CHECK(!b.UpdateTextureRect(kDynRg8, 3, 0, 2, 4, patchRg8.data()));

        const auto drawNearest = [&](std::uint64_t id) {
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, false, false, 0, false);
            MaterialDesc m = Textured(id);
            m.noSmooth = true;
            m.useVertexColor = false;
            b.SetMaterial(m);
            DrawQuad(b);
            b.EndFrame();
            return Read(b);
        };
        const Image imgL8 = drawNearest(kDynL8);
        EXPECT_PIXEL(imgL8, 8, 32, 40, 40, 40, __LINE__, 2);
        EXPECT_PIXEL(imgL8, 56, 32, 200, 200, 200, __LINE__, 2);

        const Image imgRg8 = drawNearest(kDynRg8);
        EXPECT_PIXEL(imgRg8, 8, 32, 20, 40, 0, __LINE__, 2);
        EXPECT_PIXEL(imgRg8, 56, 32, 180, 90, 0, __LINE__, 2);
    }

    b.SetLighting(false, false, false, 0, false);
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
}

void TestCharacterVisuals(UrGLBackend& b) {
    constexpr std::uint64_t gray = 9811, black = 9812, red = 9813, gradient = 9814;
    CHECK(UploadSolid(b, gray, 128, 128, 128) != 0);
    CHECK(UploadSolid(b, black, 0, 0, 0) != 0);
    CHECK(UploadSolid(b, red, 80, 8, 8) != 0);
    b.SetMsaaSamples(0);
    b.SetToneMap(0, 1.0f);
    b.SetAmbientIbl(false);
    b.SetSidecarPbr(true);
    b.SetMenuPreviewPbr(true);

    MaterialDesc base = Textured(gray);
    base.hasPbrOrm = base.hasPbrRm = true;
    base.ormChannels = 0; // scalar overrides only
    base.roughness = 0.9f;
    const auto lit = [&](const MaterialDesc& m, Vec3 direction, bool enabled = true,
                         bool collapseUv = false) {
        Begin(b, 0, 0, 0);
        b.SetLighting(true, false, false, 0, false);
        b.SetAmbientLight({0.0f, 0.0f, 0.0f, 1.0f});
        b.SetUpVector({1.0f, 0.0f, 0.0f}); // strand fallback for degenerate UVs
        LightDesc light;
        light.enabled = enabled;
        light.directional = true;
        light.direction = direction;
        light.color = {1.0f, 1.0f, 1.0f};
        b.SetLight(0, light);
        b.SetMaterial(m);
        if (collapseUv) {
            Mat4 view = Mat4::Identity();
            view.m[14] = 0.5f;
            b.SetTransform(TransformType::WorldToCamera, view);
            QuadDesc q;
            q.u1 = q.v1 = 0;
            DrawQuad(b, q);
        } else {
            DrawLit(b, kWhite);
        }
        return Read(b);
    };

    // DrawLit puts the eye half a unit from the quad. Aim the reflected key at
    // the center column or at x=56 (world x=49/64), respectively.
    const Vec3 key{-1.0f / 32.0f, 0.0f, 1.0f};
    const Vec3 grazing{-49.0f / 32.0f, 0.0f, 1.0f};
    const Vec3 terminator{0.988f, 0.0f, -0.15f};
    MaterialDesc skin = base;
    skin.bareSkinMatte = true;
    b.SetSkinScatter(false);
    EXPECT_PIXEL(lit(skin, terminator), 32, 32, 0, 0, 0, __LINE__);
    b.SetSkinScatter(true);
    const Rgb wrap = lit(skin, terminator).At(32, 32);
    CHECK(wrap.r > wrap.g && wrap.g > wrap.b && wrap.b > 0);

    // Black removes the wrapped diffuse contribution from the oil comparison.
    skin.stages[0].texCacheId = black;
    skin.roughness = 0.1f;
    b.SetSkinScatter(false);
    const int dry = lit(skin, grazing).At(56, 32).r;
    b.SetSkinScatter(true);
    const int oil = lit(skin, grazing).At(56, 32).r;
    skin.bareSkinMatte = false;
    const int glossy = lit(skin, grazing).At(56, 32).r;
    CHECK(oil > dry + 3 && oil < 48 && glossy > 5 * oil);

    EXPECT_PIXEL(lit(base, key, false), 32, 32, 0, 0, 0, __LINE__);
    MaterialDesc eye = base;
    eye.hasPbrOrm = eye.hasPbrRm = false; // the profile alone selects PBR
    eye.eyeProfile = true;
    EXPECT_PIXEL(lit(eye, key, false), 32, 32, 28, 28, 28, __LINE__); // 128 * 0.22
    const Image wet = lit(eye, key);
    CHECK(wet.At(32, 32).g > 220 && wet.At(36, 32).g < 150);
    eye.eyeAmbientLift = 0.0f;
    EXPECT_PIXEL(lit(eye, key, false), 32, 32, 0, 0, 0, __LINE__);
    CHECK(lit(eye, key).At(32, 32).g > 220);

    MaterialDesc hair = base;
    hair.hairProfile = true;
    hair.hairShift = 0.4f;
    // With valid UVs the strand axis must be the same with and without a flat normal map.
    CHECK(UploadSolid(b, 9816, 128, 128, 255) != 0);
    MaterialDesc flatHair = hair;
    flatHair.hasNormalMap = true;
    flatHair.normalMapCacheId = 9816;
    flatHair.normalStrength = 0.0f;
    const int noMap = lit(hair, key).At(47, 32).g;
    const int flatMap = lit(flatHair, key).At(47, 32).g;
    std::printf("Hair highlight: no map=%d flat map=%d\n", noMap, flatMap);
    CHECK(Near(noMap, flatMap, 2));
    const int isotropic = lit(base, key).At(47, 32).g;
    const int forward = lit(hair, key, true, true).At(47, 32).g;
    hair.hairShift = -0.4f;
    const int backward = lit(hair, key, true, true).At(47, 32).g;
    CHECK(forward > isotropic + 30 && forward > backward + 30);

    // Light and view on the same side give a grazing half-vector for Charlie sheen.
    const Vec3 side{1.5f, 0.0f, 1.0f};
    MaterialDesc cloth = base;
    cloth.sheenColor = {0.0f, 0.25f, 1.0f};
    cloth.sheenRoughness = 0.7f;
    const Rgb plain = lit(cloth, side).At(56, 32);
    cloth.sheen = 2.0f;
    const Rgb blue = lit(cloth, side).At(56, 32);
    CHECK(Near(blue.r, plain.r, 1) && blue.g > plain.g && blue.b > plain.b + 15);
    CHECK(blue.b > blue.g + 10);
    const Rgb front = lit(cloth, key).At(32, 32);
    CHECK(Near(front.b, lit(base, key).At(32, 32).b, 2) && front.b < 150);
    cloth.sheenRoughness = 0.05f;
    CHECK(lit(cloth, side).At(56, 32).b + 5 < blue.b);

    // An explicit cubemap disables ambient sheen. A zero specular scale isolates that
    // term from the direct sheen and the ordinary ambient reflection.
    {
        constexpr std::array<std::uint8_t, 4> cubeFace{0, 0, 0, 255};
        TextureUploadDesc cube;
        cube.cacheId = 9817;
        cube.revision = 1;
        cube.width = cube.height = cube.numMips = 1;
        cube.format = TexFormat::RGBA8;
        cube.isCubemap = true;
        for (auto& face : cube.mips) {
            face[0].data = cubeFace.data();
            face[0].size = cubeFace.size();
            face[0].width = face[0].height = 1;
        }
        CHECK(b.UploadCubemap(cube) != 0);

        MaterialDesc fabric = cloth;
        fabric.specularScale = 0.0f;
        fabric.sheenColor = {0.0f, 0.0f, 2.0f};
        const auto renderAmbientSheen = [&](bool ibl) {
            b.SetAmbientIbl(ibl);
            return lit(fabric, side).At(60, 32);
        };
        const Rgb noCubeOff = renderAmbientSheen(false);
        const Rgb noCubeOn = renderAmbientSheen(true);
        CHECK(Near(noCubeOn.r, noCubeOff.r, 1) && Near(noCubeOn.g, noCubeOff.g, 1));
        CHECK(noCubeOn.b > noCubeOff.b + 2);
        fabric.stages[2].texCacheId = cube.cacheId;
        fabric.stages[2].isCubemap = fabric.stages[2].isValid = true;
        fabric.legacySlotMask |= 1u << 2;
        const Rgb cubeOff = renderAmbientSheen(false);
        const Rgb cubeOn = renderAmbientSheen(true);
        CHECK(Near(cubeOff.b, noCubeOff.b, 1));
        CHECK(Near(cubeOn.r, cubeOff.r, 1) && Near(cubeOn.g, cubeOff.g, 1) &&
              Near(cubeOn.b, cubeOff.b, 1));
        b.SetAmbientIbl(false);
    }

    MaterialDesc lacquer = base;
    lacquer.stages[0].texCacheId = red;
    lacquer.clearcoatRoughness = 0.06f;
    const Rgb matte = lit(lacquer, key).At(32, 32);
    CHECK(matte.r > 65 && matte.r < 100 && matte.g < 20 && matte.b < 20);
    lacquer.clearcoat = 1.0f;
    const Image coated = lit(lacquer, key);
    EXPECT_PIXEL(coated, 32, 32, 255, 255, 255, __LINE__);
    CHECK(coated.At(36, 32).g < 25);
    // Skin and armor share the same material. Only the armor should reflect the clear coat.
    {
        constexpr std::uint64_t mask = 9815;
        std::uint8_t maskPixels[8 * 4]{};
        for (int x = 0; x < 8; ++x) {
            maskPixels[4 * x + 1] = 230;
            maskPixels[4 * x + 2] = 255;
            maskPixels[4 * x + 3] = x < 2 ? 0 : 255;
        }
        CHECK(Upload(b, mask, 8, 1, TexFormat::RGBA8, maskPixels, sizeof(maskPixels)) != 0);
        MaterialDesc mixed = lacquer;
        mixed.skinMaskInOrmAlpha = mixed.ormHasSkinMask = true;
        mixed.pbrOrmCacheId = mask;
        mixed.ormChannels = 7;
        const int skinCoat = lit(mixed, key).At(32, 32).g;
        const Vec3 armorKey{49.0f / 32.0f, 0.0f, 1.0f};
        CHECK(lit(mixed, armorKey).At(7, 32).g > 200);
        mixed.clearcoat = 0.0f;
        const int skinMatte = lit(mixed, key).At(32, 32).g;
        std::printf("Skin mask: coat=%d matte=%d\n", skinCoat, skinMatte);
        CHECK(skinMatte < 100 && Near(skinCoat, skinMatte, 1));
        const int plainEdge = lit(mixed, side).At(56, 32).b;
        mixed.eyeProfile = mixed.hairProfile = true;
        mixed.sheen = 2.0f;
        CHECK(Near(lit(mixed, side).At(56, 32).b, plainEdge, 1));
        CHECK(lit(mixed, key, false).At(32, 32).g == 0);
        mixed.bareSkinMatte = true;
        mixed.skinMaskInOrmAlpha = false;
        mixed.clearcoat = 1.0f;
        CHECK(Near(lit(mixed, key).At(32, 32).g, skinMatte, 1));
    }
    lacquer.clearcoatRoughness = 0.8f;
    CHECK(lit(lacquer, key).At(32, 32).g < 30);

    const auto preview = [&](bool baked, bool inset, std::uint32_t color,
                             bool staticLight = false, bool mod2X = false) {
        Begin(b, 0, 0, 0);
        if (baked && inset) {
            // A 2D menu followed by the UT99 mesh must enter the UI phase automatically.
            DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0xff000000u});
            CHECK(!b.InUiPhase());
        } else {
            b.BeginUiPhase();
        }
        if (inset) b.SetViewport(8, 8, 48, 48);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(false, staticLight, mod2X, 0, false);
        MaterialDesc m = base;
        m.zWrite = true;
        m.ue1BakedPbr = baked;
        m.eyeProfile = !baked;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, 2.0f, color});
        CHECK(b.InUiPhase());
        return Read(b);
    };
    CHECK(preview(false, true, kWhite).At(32, 32).g > 100);
    EXPECT_PIXEL(preview(false, true, 0xff000000u), 32, 32, 0, 0, 0, __LINE__, 0);
    constexpr std::uint32_t dim = 0xff333333u;
    const Rgb baked = preview(true, false, dim).At(32, 32);
    const Rgb studio = preview(true, true, dim).At(32, 32);
    CHECK(Near(baked.g, 26, 3) && studio.g > baked.g + 75);
    CHECK(Near(studio.g, preview(true, true, kWhite).At(32, 32).g, 1));
    // UT99 default OneXBlending=False uses staticLighting=true, mod2X=true on Gouraud meshes.
    const Rgb baked2x = preview(true, false, dim, true, true).At(32, 32);
    const Rgb studio2x = preview(true, true, dim, true, true).At(32, 32);
    CHECK(Near(studio2x.g, studio.g, 1) && studio2x.g > baked2x.g + 40);

    // UE1 baked EyeProfile black fadeout (vColor = 0) stays black, while dim sockets lift cleanly.
    const auto ue1Eye = [&](std::uint32_t color) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(false, true, true, 0, false);
        MaterialDesc m = base;
        m.ue1BakedPbr = true;
        m.eyeProfile = true;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, 2.0f, color});
        return Read(b).At(32, 32);
    };
    const Rgb eyeFadeBlack = ue1Eye(0xff000000u);
    CHECK(eyeFadeBlack.r == 0 && eyeFadeBlack.g == 0 && eyeFadeBlack.b == 0);
    const Rgb eyeDimSocket = ue1Eye(0xff101010u);
    CHECK(eyeDimSocket.g >= 20);
    // Even a metal or cloth shader must fade to black with the actor.
    const auto fade = [&](MaterialDesc m, bool ibl) {
        b.SetAmbientIbl(ibl);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(false, true, true, 0, false);
        m.ue1BakedPbr = true;
        b.SetMaterial(m);
        DrawQuad(b, {-2.0f, -2.0f, 2.0f, 2.0f, 2.0f, 0xff000000u});
        return Read(b).At(60, 60).g;
    };
    MaterialDesc faded = base;
    faded.metallic = 1.0f;
    faded.roughness = 0.15f;
    const int metalFade = fade(faded, true);
    faded = base;
    faded.sheen = 2.0f;
    faded.sheenColor = {2.0f, 2.0f, 2.0f};
    const int clothFade = fade(faded, true);
    faded = base;
    faded.rimColor = {1.0f, 1.0f, 1.0f};
    faded.rimStrength = 2.0f;
    faded.rimPower = 1.0f;
    const int rimFade = fade(faded, false);
    std::printf("UT99 black fade: metal=%d cloth=%d rim=%d\n", metalFade, clothFade, rimFade);
    CHECK(metalFade == 0 && clothFade == 0 && rimFade == 0);

    // At x=32 alpha is 128 and fwidth is 4 in byte units. A threshold just above
    // 128 rejects that column in hard mode and gives partial coverage with MSAA.
    std::array<std::uint8_t, 64 * 4> ramp{};
    ramp.fill(255);
    for (int x = 0; x < 64; ++x) ramp[4 * x + 3] = static_cast<std::uint8_t>(4 * x);
    CHECK(Upload(b, gradient, 64, 1, TexFormat::RGBA8, ramp.data(), ramp.size()) != 0);
    const auto edge = [&](int samples, bool enabled) {
        b.SetMsaaSamples(samples);
        b.SetAlphaToCoverage(enabled);
        Begin(b, 0, 0, 0);
        MaterialDesc m = Textured(gradient);
        m.noSmooth = true;
        m.alphaCutout = 128.25f / 255.0f;
        b.SetMaterial(m);
        DrawQuad(b);
        GLint active = 0;
        gl.GetIntegerv(GL_SAMPLE_ALPHA_TO_COVERAGE, &active);
        CHECK((active != 0) == (enabled && samples == 4));

        // Overwrite must cover every sample even with zero source alpha.
        b.SetMaterial(Flat());
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, -0.5f, 0.0f, 0x0000ff00u});
        gl.GetIntegerv(GL_SAMPLE_ALPHA_TO_COVERAGE, &active);
        CHECK(active == 0);
        const Image img = Read(b);
        EXPECT_PIXEL(img, 32, 56, 0, 255, 0, __LINE__);
        for (int x = 1; x < 63; ++x) {
            const int value = img.At(x, 32).r;
            if (x == 32 && enabled && samples == 4) CHECK(value > 30 && value < 225);
            else CHECK(value == (x <= 32 ? 0 : 255));
        }
    };
    edge(4, false);
    edge(4, true);
    edge(0, true);

    // Uniform alpha at the threshold is fully cut. Only a varying edge should leave
    // partial samples. Keep both the material and the engine cutoffs strict.
    {
        b.SetMsaaSamples(4);
        b.SetAlphaToCoverage(true);
        for (bool engineCutoff : {false, true}) {
            for (int alpha : {101, 102, 103}) {
                Begin(b, 0, 0, 0);
                b.SetLighting(false, false, false, 0, false);
                MaterialDesc m = Flat();
                m.useConstantColor = true;
                m.constantColor = {1.0f, 1.0f, 1.0f, static_cast<float>(alpha) / 255.0f};
                m.alphaTest = engineCutoff;
                m.alphaRef = engineCutoff ? 102 : 0;
                m.alphaCutout = engineCutoff ? 0.0f : 102.0f / 255.0f;
                b.SetMaterial(m);
                DrawQuad(b);
                GLint active = 0;
                gl.GetIntegerv(GL_SAMPLE_ALPHA_TO_COVERAGE, &active);
                CHECK(active != 0);
                const int expected = alpha > 102 ? 255 : 0;
                EXPECT_PIXEL(Read(b), 32, 32, expected, expected, expected, __LINE__, 0);
            }
        }
    }

    // AlphaToCoverage endpoint rejection: alphaCutout=1.0 rejects all pixels, and alphaTest with
    // alphaRef=0 still rejects zero-alpha pixels cleanly.
    {
        b.SetMsaaSamples(4);
        b.SetAlphaToCoverage(true);
        Begin(b, 0, 0, 0);
        MaterialDesc m = Textured(gradient);
        m.noSmooth = true;
        m.alphaCutout = 1.0f;
        b.SetMaterial(m);
        DrawQuad(b);
        EXPECT_PIXEL(Read(b), 60, 32, 0, 0, 0, __LINE__, 0);

        Begin(b, 0, 0, 0);
        MaterialDesc at = Textured(gradient);
        at.noSmooth = true;
        at.alphaTest = true;
        at.alphaRef = 0;
        b.SetMaterial(at);
        DrawQuad(b);
        const Image atImg = Read(b);
        EXPECT_PIXEL(atImg, 0, 32, 0, 0, 0, __LINE__, 0);
        EXPECT_PIXEL(atImg, 32, 32, 255, 255, 255, __LINE__, 0);
    }

    // Restore backend state cleanly so later tests see defaults.
    b.SetAlphaToCoverage(false);
    b.SetMsaaSamples(0);
    b.SetAmbientIbl(false);
    b.SetSkinScatter(true);
    b.SetUpVector({0.0f, 0.0f, 1.0f});
    b.SetAmbientLight({0.0f, 0.0f, 0.0f, 1.0f});
    b.SetLighting(false, false, false, 0, false);
    b.SetViewport(0, 0, 64, 64);
    b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
}

void TestMenuPreviewPbr(UrGLBackend& b) {
    const auto makePersp = [] {
        Mat4 p{};
        p.m[0] = 1.0f;
        p.m[5] = 1.0f;
        p.m[10] = -1.0f;
        p.m[11] = -1.0f;
        p.m[14] = -0.2f;
        p.m[15] = 0.0f;
        return p;
    };
    const auto solidBgra = [](std::uint8_t r, std::uint8_t g, std::uint8_t bl, std::uint8_t a) {
        std::vector<std::uint8_t> px(4 * 4 * 4);
        for (std::size_t i = 0; i < px.size(); i += 4) {
            px[i] = bl;
            px[i + 1] = g;
            px[i + 2] = r;
            px[i + 3] = a;
        }
        return px;
    };

    const auto albedo = solidBgra(180, 180, 180, 255);
    const auto rightNormal = solidBgra(218, 128, 224, 255); // tilted +X (toward upper-right key)
    const auto leftNormal = solidBgra(38, 128, 224, 255);   // tilted -X (away from key)
    const auto flatNormal = solidBgra(128, 128, 255, 255);
    const auto emissiveOrange = solidBgra(255, 64, 16, 255);
    const auto whiteMask = solidBgra(255, 255, 255, 255);
    const auto metalOrm = solidBgra(255, 51, 255, 255); // AO=1, roughness=0.2, metallic=1.0
    const auto matteOrm = solidBgra(255, 217, 0, 255);  // AO=1, roughness=0.85, metallic=0.0
    const auto darkAlbedo = solidBgra(100, 100, 100, 255);

    const std::uint64_t kAlbedo = 8801, kRightN = 8802, kLeftN = 8803, kFlatN = 8804;
    const std::uint64_t kMetalOrm = 8805, kMatteOrm = 8806, kEmissive = 8807, kMask = 8808;
    const std::uint64_t kDarkAlbedo = 8809;
    CHECK(Upload(b, kAlbedo, 4, 4, TexFormat::RGBA8, albedo.data(), albedo.size()) != 0);
    CHECK(Upload(b, kRightN, 4, 4, TexFormat::RGBA8, rightNormal.data(), rightNormal.size()) != 0);
    CHECK(Upload(b, kLeftN, 4, 4, TexFormat::RGBA8, leftNormal.data(), leftNormal.size()) != 0);
    CHECK(Upload(b, kFlatN, 4, 4, TexFormat::RGBA8, flatNormal.data(), flatNormal.size()) != 0);
    CHECK(Upload(b, kMetalOrm, 4, 4, TexFormat::RGBA8, metalOrm.data(), metalOrm.size()) != 0);
    CHECK(Upload(b, kMatteOrm, 4, 4, TexFormat::RGBA8, matteOrm.data(), matteOrm.size()) != 0);
    CHECK(Upload(b, kEmissive, 4, 4, TexFormat::RGBA8, emissiveOrange.data(), emissiveOrange.size()) != 0);
    CHECK(Upload(b, kMask, 4, 4, TexFormat::RGBA8, whiteMask.data(), whiteMask.size()) != 0);
    CHECK(Upload(b, kDarkAlbedo, 4, 4, TexFormat::RGBA8, darkAlbedo.data(), darkAlbedo.size()) != 0);

    const Mat4 persp = makePersp();
    const auto renderCase = [&](bool menuPbrCfg, bool sidecarPbrCfg, bool enterUi, bool usePersp,
                                bool isLit, bool matUnlit, bool zWrite, BlendMode blend,
                                bool alphaTest, std::uint64_t nId, std::uint64_t ormId,
                                bool iblOn = false, Vec3 rimColor = {0.0f, 0.0f, 0.0f},
                                float rimStrength = 0.0f, bool emissive = false,
                                float emissiveScale = 1.0f, std::uint64_t diffId = 8801,
                                float quadZ = -2.0f) {
        b.SetMenuPreviewPbr(menuPbrCfg);
        b.SetSidecarPbr(sidecarPbrCfg);
        b.SetAmbientIbl(iblOn);
        b.SetToneMap(3, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, usePersp ? persp : Mat4::Identity());
        if (enterUi) {
            b.BeginUiPhase();
            CHECK(b.InUiPhase());
        }
        b.SetLighting(isLit, false, false, 0, false);
        b.SetAmbientLight({0.25f, 0.25f, 0.25f, 1.0f});
        MaterialDesc m = Textured(diffId);
        m.blendMode = blend;
        m.zWrite = zWrite;
        m.zTest = false;
        m.twoSided = true;
        m.unlit = matUnlit;
        m.alphaTest = alphaTest;
        m.alphaRef = alphaTest ? 10 : 0;
        m.hasNormalMap = (nId != 0);
        m.normalMapCacheId = nId;
        m.hasPbrOrm = (ormId != 0);
        m.pbrOrmCacheId = ormId;
        m.ormChannels = (ormId != 0) ? 7 : 0;
        m.hasPbrRm = (ormId != 0);
        m.rimColor = rimColor;
        m.rimStrength = rimStrength;
        m.rimPower = 1.0f;
        if (emissive) {
            m.mode = MaterialMode::Shader;
            m.stages[4].texCacheId = kEmissive;
            m.stages[4].isValid = true;
            m.stages[5].texCacheId = kMask;
            m.stages[5].isValid = true;
            m.legacySlotMask = (1u << 0) | (1u << 4) | (1u << 5);
            m.emissiveScale = emissiveScale;
        }
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, usePersp ? quadZ : 0.0f});
        return Read(b).At(32, 32);
    };

    const auto eq = [](Rgb a, Rgb b) { return a.r == b.r && a.g == b.g && a.b == b.b; };

    // 1. Active in uiPhase_ + !affineMvp_ + !isLit + !unlit + zWrite + Overwrite:
    //    Right-tilted normal faces upper-right key light and must be brighter than left-tilted normal.
    const Rgb offFlat = renderCase(false, true, true, true, false, false, true,
                                   BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb onRight = renderCase(true, true, true, true, false, false, true,
                                   BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb onLeft = renderCase(true, true, true, true, false, false, true,
                                  BlendMode::Overwrite, false, kLeftN, kMatteOrm);
    CHECK(Near(offFlat.r, 180, 2) && Near(offFlat.g, 180, 2) && Near(offFlat.b, 180, 2));
    CHECK(onRight.r > onLeft.r + 25);
    std::printf("menuPreview: off=(%d,%d,%d) right=(%d,%d,%d) left=(%d,%d,%d)\n",
                offFlat.r, offFlat.g, offFlat.b, onRight.r, onRight.g, onRight.b,
                onLeft.r, onLeft.g, onLeft.b);

    // 2. Alpha-tested cutout (e.g. hair) with zWrite also activates studio PBR.
    const Rgb hairOff = renderCase(false, true, true, true, false, false, true,
                                   BlendMode::AlphaBlend, true, kRightN, kMatteOrm);
    const Rgb hairOn = renderCase(true, true, true, true, false, false, true,
                                  BlendMode::AlphaBlend, true, kRightN, kMatteOrm);
    CHECK(!eq(hairOff, hairOn));

    // 3. Strictly gated off for 2D affineMvp_, !uiPhase_ world bUnlit, mat.unlit, !zWrite,
    //    non-alphaTest AlphaBlend, Translucent FX, and SidecarPBR=false.
    const Rgb ui2dOff = renderCase(false, true, true, false, false, false, true,
                                   BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb ui2dOn = renderCase(true, true, true, false, false, false, true,
                                  BlendMode::Overwrite, false, kRightN, kMatteOrm);
    CHECK(eq(ui2dOff, ui2dOn) && Near(ui2dOn.r, 180, 2));

    const Rgb worldUnlitOff = renderCase(false, true, false, true, false, false, true,
                                         BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb worldUnlitOn = renderCase(true, true, false, true, false, false, true,
                                        BlendMode::Overwrite, false, kRightN, kMatteOrm);
    CHECK(eq(worldUnlitOff, worldUnlitOn) && Near(worldUnlitOn.r, 180, 2));

    const Rgb matUnlitOff = renderCase(false, true, true, true, false, true, true,
                                       BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb matUnlitOn = renderCase(true, true, true, true, false, true, true,
                                      BlendMode::Overwrite, false, kRightN, kMatteOrm);
    CHECK(eq(matUnlitOff, matUnlitOn));

    const Rgb noZWriteOff = renderCase(false, true, true, true, false, false, false,
                                       BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb noZWriteOn = renderCase(true, true, true, true, false, false, false,
                                      BlendMode::Overwrite, false, kRightN, kMatteOrm);
    CHECK(eq(noZWriteOff, noZWriteOn));

    const Rgb alphaNoTestOff = renderCase(false, true, true, true, false, false, true,
                                          BlendMode::AlphaBlend, false, kRightN, kMatteOrm);
    const Rgb alphaNoTestOn = renderCase(true, true, true, true, false, false, true,
                                         BlendMode::AlphaBlend, false, kRightN, kMatteOrm);
    CHECK(eq(alphaNoTestOff, alphaNoTestOn));

    const Rgb transOff = renderCase(false, true, true, true, false, false, true,
                                    BlendMode::Translucent, false, kRightN, kMatteOrm);
    const Rgb transOn = renderCase(true, true, true, true, false, false, true,
                                   BlendMode::Translucent, false, kRightN, kMatteOrm);
    CHECK(eq(transOff, transOn));

    const Rgb sidecarOff = renderCase(true, false, true, true, false, false, true,
                                      BlendMode::Overwrite, false, kRightN, kMatteOrm);
    CHECK(Near(sidecarOff.r, 180, 2));

    // 4. Lit draws are unchanged by MenuPreviewPBR toggle.
    const Rgb litOff = renderCase(false, true, true, true, true, false, true,
                                  BlendMode::Overwrite, false, kRightN, kMatteOrm);
    const Rgb litOn = renderCase(true, true, true, true, true, false, true,
                                 BlendMode::Overwrite, false, kRightN, kMatteOrm);
    CHECK(eq(litOff, litOn));

    // 5. Metallic vs matte shading, AmbientIBL activation, and RimColor activation on menu previews.
    const Rgb metalNoIbl = renderCase(true, true, true, true, false, false, true,
                                      BlendMode::Overwrite, false, kFlatN, kMetalOrm, false);
    const Rgb metalIbl = renderCase(true, true, true, true, false, false, true,
                                    BlendMode::Overwrite, false, kFlatN, kMetalOrm, true);
    CHECK(!eq(metalNoIbl, metalIbl));
    CHECK(!eq(metalNoIbl, onRight));

    // Sample off-center pixel at grazing view angle for RimColor check.
    b.SetMenuPreviewPbr(true);
    b.SetSidecarPbr(true);
    b.SetAmbientIbl(false);
    const auto renderRimAtEdge = [&](float rimStrength) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.BeginUiPhase();
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kDarkAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kFlatN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMatteOrm;
        m.ormChannels = 7;
        m.hasPbrRm = true;
        m.rimColor = {0.0f, 0.5f, 1.0f};
        m.rimStrength = rimStrength;
        m.rimPower = 1.0f;
        b.SetMaterial(m);
        DrawQuad(b, {-4.0f, -4.0f, 4.0f, 4.0f, -2.0f});
        return Read(b).At(60, 32);
    };
    const Rgb rimOff = renderRimAtEdge(0.0f);
    const Rgb rimOn = renderRimAtEdge(2.0f);
    CHECK(rimOn.b > rimOff.b + 15);

    // 6. Soft LDR shoulder keeps midtones untouched and tempers EmissiveScale=3.02 highlights
    //    without blowing out to flat white.
    const Rgb emLow = renderCase(true, true, true, true, false, false, true,
                                 BlendMode::Overwrite, false, kFlatN, kMatteOrm, false,
                                 {0.0f, 0.0f, 0.0f}, 0.0f, true, 3.02f);
    CHECK(emLow.r >= 245 && emLow.g < 220 && emLow.b < 100);
    // Neutral white emissive with scale 2.0 stays below 255 because of the luma shoulder.
    const auto emissiveWhite = solidBgra(255, 255, 255, 255);
    CHECK(Upload(b, 8810, 4, 4, TexFormat::RGBA8, emissiveWhite.data(), emissiveWhite.size()) != 0);
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, persp);
    b.BeginUiPhase();
    b.SetLighting(false, false, false, 0, false);
    MaterialDesc mw = Textured(kAlbedo);
    mw.mode = MaterialMode::Shader;
    mw.zTest = false;
    mw.zWrite = true;
    mw.twoSided = true;
    mw.hasNormalMap = true;
    mw.normalMapCacheId = kFlatN;
    mw.stages[4].texCacheId = 8810;
    mw.stages[4].isValid = true;
    mw.stages[5].texCacheId = kMask;
    mw.stages[5].isValid = true;
    mw.legacySlotMask = (1u << 0) | (1u << 4) | (1u << 5);
    mw.emissiveScale = 2.0f;
    b.SetMaterial(mw);
    DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
    const Rgb whiteEm = Read(b).At(32, 32);
    // luma=2.0 -> 2.0 / (1.0 + 1.15) = 0.930 -> ~237 (never clipped flat 255).
    CHECK(whiteEm.r >= 230 && whiteEm.r <= 245);

    // Midtone emissive below shoulder threshold (luma=0.70 <= 0.85) stays exact under menuPreviewPbr.
    mw.emissiveScale = 0.7f;
    mw.specularScale = 0.0f;
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, persp);
    b.BeginUiPhase();
    b.SetLighting(false, false, false, 0, false);
    b.SetMaterial(mw);
    DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
    const Rgb midOn = Read(b).At(32, 32);
    CHECK(Near(midOn.r, 179, 2) && Near(midOn.g, 179, 2) && Near(midOn.b, 179, 2));
    std::printf("menuPreview shoulder: white2x=(%d,%d,%d) orange3x=(%d,%d,%d) mid0.7=(%d,%d,%d)\n",
                whiteEm.r, whiteEm.g, whiteEm.b, emLow.r, emLow.g, emLow.b,
                midOn.r, midOn.g, midOn.b);

    // Midtone below shoulder threshold (luma <= 0.85) stays exact when disabled.
    const Rgb midOff = renderCase(false, true, true, true, false, false, true,
                                  BlendMode::Overwrite, false, kFlatN, kMatteOrm, false,
                                  {0.0f, 0.0f, 0.0f}, 0.0f, false, 1.0f, kDarkAlbedo);
    CHECK(Near(midOff.r, 100, 2));

    // A surface twice as bright as white: the shoulder gets all of it (2.1 becomes 0.94), and only
    // ModulateSpecular2X starts from a surface that stops at full brightness (100 / 255 * 2).
    const auto strongLight = [&](bool modulateSpecular) {
        b.SetMenuPreviewPbr(true);
        b.SetSidecarPbr(true);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.BeginUiPhase();
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(8810);
        m.mode = MaterialMode::Shader;
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kFlatN;
        m.specularScale = 0.0f;
        m.hasDetail = true;
        m.detailCacheId = 8810;
        m.detailScale = 1.0f;
        m.legacySlotMask = 1u << 0;
        if (modulateSpecular) {
            m.modulateSpecular2X = true;
            m.stages[2].texCacheId = kDarkAlbedo;
            m.stages[2].isValid = true;
            m.legacySlotMask |= 1u << 2;
        }
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        return Read(b).At(32, 32);
    };
    const Rgb strong = strongLight(false), strongShine = strongLight(true);
    std::printf("menuPreview strong light: (%d,%d,%d) with shine (%d,%d,%d)\n",
                strong.r, strong.g, strong.b, strongShine.r, strongShine.g, strongShine.b);
    CHECK(strong.r >= 234 && strong.g >= 234 && strong.b >= 234);
    CHECK(Near(strongShine.r, 200, 3) && Near(strongShine.g, 200, 3) &&
          Near(strongShine.b, 200, 3));

    // 7. Default UrGLDrv.ini path (scene_.fbo == 0: all FBO post/MSAA off, neutral grade):
    //    world !uiPhase_ bUnlit stays flat; 2D affine UI after a 3D draw opens uiPhase_
    //    without FBO overhead, activating MenuPreviewPBR on subsequent 3D menu previews.
    b.SetMenuPreviewPbr(true);
    b.SetSidecarPbr(true);
    b.SetAmbientIbl(false);
    b.SetMsaaSamples(0);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetToneMap(0, 1.0f);
    b.SetSoftParticles(false, 24.0f);
    b.SetGtao(false, 0.75f, 24.0f);
    b.SetSsr(false, 1.0f);
    b.SetFxaa(false);
    b.SetSharpen(0.0f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    {
        MaterialDesc mRight = Textured(kAlbedo);
        mRight.zTest = false;
        mRight.zWrite = true;
        mRight.twoSided = true;
        mRight.hasNormalMap = true;
        mRight.normalMapCacheId = kRightN;
        mRight.hasPbrOrm = true;
        mRight.pbrOrmCacheId = kMatteOrm;
        mRight.ormChannels = 7;
        mRight.hasPbrRm = true;
        MaterialDesc mLeft = mRight;
        mLeft.normalMapCacheId = kLeftN;

        Begin(b, 0, 0, 0);
        CHECK(!b.InUiPhase());
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(mRight);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Rgb worldNoFbo = Read(b).At(32, 32);
        CHECK(!b.InUiPhase() && Near(worldNoFbo.r, 180, 2));

        // Nested in-world affine sprite deeper than perspective scope must NOT open uiPhase_.
        b.PushState();
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat());
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        CHECK(!b.InUiPhase());
        b.PopState();

        // Outer-depth Modulate and Darken quads (decals/shadows) must NOT open uiPhase_.
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat(BlendMode::Modulate));
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        CHECK(!b.InUiPhase());
        b.SetMaterial(Flat(BlendMode::Darken));
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        CHECK(!b.InUiPhase());

        // Outer-depth opaque 2D UI draw opens uiPhase_ on the no-FBO path.
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat());
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        CHECK(b.InUiPhase());

        // Subsequent 3D preview draw activates MenuPreviewPBR with zero FBO.
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(mRight);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Rgb noFboRight = Read(b).At(32, 32);
        b.SetMaterial(mLeft);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Rgb noFboLeft = Read(b).At(32, 32);
        CHECK(noFboRight.r > noFboLeft.r + 25);

        // Next BeginFrame() resets uiPhase_ back to false.
        Begin(b, 0, 0, 0);
        CHECK(!b.InUiPhase());
    }

    // 8. SpecularScale=0.35 metallic preservation: conductors keep full studio reflection energy
    //    (matching SpecularScale=1.0), while dielectrics still obey SpecularScale=0.35.
    const auto renderSpecCase = [&](bool metallic, float specScale) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.BeginUiPhase();
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kFlatN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMetalOrm;
        m.ormChannels = 0; // isolate scalar roughness/metallic cleanly
        m.hasPbrRm = true;
        m.roughness = 0.45f;
        m.metallic = metallic ? 1.0f : 0.0f;
        m.specularScale = specScale;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        return Read(b).At(32, 32);
    };
    const Rgb metalS035 = renderSpecCase(true, 0.35f);
    const Rgb metalS100 = renderSpecCase(true, 1.0f);
    const Rgb dielS035 = renderSpecCase(false, 0.35f);
    const Rgb dielS100 = renderSpecCase(false, 1.0f);
    CHECK(Near(metalS035.r, metalS100.r, 1) && Near(metalS035.g, metalS100.g, 1) &&
          Near(metalS035.b, metalS100.b, 1));
    CHECK(metalS035.r > 110);
    CHECK(dielS035.r < dielS100.r);

    // 9. Extra gating regressions (M2/M3/M4):
    //    (a) Translucent, Additive, and Modulate with alphaTest=true must stay flat unlit.
    for (BlendMode bm : {BlendMode::Translucent, BlendMode::Additive, BlendMode::Modulate}) {
        const Rgb bmOff = renderCase(false, true, true, true, false, false, true,
                                     bm, true, kRightN, kMatteOrm);
        const Rgb bmOn = renderCase(true, true, true, true, false, false, true,
                                    bm, true, kRightN, kMatteOrm);
        CHECK(eq(bmOff, bmOn));
    }

    //    (b) offscreenTarget draw must NOT activate MenuPreviewPBR.
    {
        Begin(b, 0, 0, 0);
        b.SetMenuPreviewPbr(true);
        b.SetSidecarPbr(true);
        b.SetAmbientIbl(false);
        b.BeginUiPhase();
        CHECK(b.SetRenderTarget(8820, 64, 64));
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kRightN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMatteOrm;
        m.ormChannels = 7;
        m.hasPbrRm = true;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(b.SetRenderTarget(0, 0, 0));
        // Sample the offscreen RT back onto the main framebuffer (RT Y is flipped vs screen).
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Textured(8820));
        DrawQuad(b);
        const Rgb rtPx = Read(b).At(32, 32);
        CHECK(Near(rtPx.r, 180, 2) && Near(rtPx.g, 180, 2) && Near(rtPx.b, 180, 2));
    }

    //    (c) hasCube and preserveSpecularOverlay with AmbientIBL=0 get ZERO softbox double-reflection.
    const auto blackCubeFace = solidBgra(0, 0, 0, 255);
    TextureUploadDesc cubeDesc;
    cubeDesc.cacheId = 8821;
    cubeDesc.revision = 1;
    cubeDesc.width = 4;
    cubeDesc.height = 4;
    cubeDesc.numMips = 1;
    cubeDesc.isCubemap = true;
    cubeDesc.format = TexFormat::RGBA8;
    for (int f = 0; f < 6; ++f) {
        cubeDesc.mips[f][0].data = blackCubeFace.data();
        cubeDesc.mips[f][0].size = blackCubeFace.size();
        cubeDesc.mips[f][0].width = 4;
        cubeDesc.mips[f][0].height = 4;
    }
    CHECK(b.UploadCubemap(cubeDesc) != 0);
    const auto renderSoftboxGate = [&](bool withCube, bool withOverlay) {
        Begin(b, 0, 0, 0);
        b.SetMenuPreviewPbr(true);
        b.SetSidecarPbr(true);
        b.SetAmbientIbl(false);
        b.BeginUiPhase();
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.mode = MaterialMode::Shader;
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kFlatN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMetalOrm;
        m.ormChannels = 0;
        m.hasPbrRm = true;
        m.roughness = 0.45f;
        m.metallic = 1.0f;
        m.preserveSpecularOverlay = withOverlay;
        m.legacySlotMask = 1u << 0;
        if (withCube) {
            m.stages[2].texCacheId = 8821;
            m.stages[2].isCubemap = true;
            m.stages[2].isValid = true;
            m.legacySlotMask |= 1u << 2;
        }
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        return Read(b).At(32, 32);
    };
    const Rgb softboxOn = renderSoftboxGate(false, false);
    const Rgb softboxCube = renderSoftboxGate(true, false);
    const Rgb softboxOverlay = renderSoftboxGate(false, true);
    CHECK(softboxOn.r > softboxCube.r + 30);
    CHECK(softboxOn.r > softboxOverlay.r + 30);

    //    (d) Independent uView rotation (180 deg yaw), uProj[0][0] < 0, and uProj[1][1] < 0
    //        each keep the studio key light on camera-upper-right (no cancelling double flips).
    const auto renderAxis = [&](const Mat4& view, const Mat4& proj, std::uint64_t nId, float z) {
        Begin(b, 0, 0, 0);
        b.SetMenuPreviewPbr(true);
        b.SetSidecarPbr(true);
        b.SetAmbientIbl(false);
        b.BeginUiPhase();
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, view);
        b.SetTransform(TransformType::CameraToScreen, proj);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = nId;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMatteOrm;
        m.ormChannels = 7;
        m.hasPbrRm = true;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, z});
        return Read(b).At(32, 32);
    };
    {
        // Pure 180 deg Y rotation (unflipped persp): world -X is screen-right, so kLeftN faces key.
        Mat4 rotView = Mat4::Identity();
        rotView.m[0] = -1.0f;
        rotView.m[10] = -1.0f;
        CHECK(renderAxis(rotView, persp, kLeftN, 2.0f).r >
              renderAxis(rotView, persp, kRightN, 2.0f).r + 25);

        // Pure uProj[0][0] < 0 flip (identity view): world -X is screen-right, so kLeftN faces key.
        Mat4 flipX = persp;
        flipX.m[0] = -1.0f;
        CHECK(renderAxis(Mat4::Identity(), flipX, kLeftN, -2.0f).r >
              renderAxis(Mat4::Identity(), flipX, kRightN, -2.0f).r + 25);

        // Pure uProj[1][1] < 0 flip (identity view): DrawQuad v grows toward world -Y (= screen-up
        // under flipped Y), so kUpN faces screen-up key while unflipped Y favors kDownN.
        const auto upNormal = solidBgra(128, 218, 224, 255);
        const auto downNormal = solidBgra(128, 38, 224, 255);
        CHECK(Upload(b, 8822, 4, 4, TexFormat::RGBA8, upNormal.data(), upNormal.size()) != 0);
        CHECK(Upload(b, 8823, 4, 4, TexFormat::RGBA8, downNormal.data(), downNormal.size()) != 0);
        Mat4 flipY = persp;
        flipY.m[5] = -1.0f;
        CHECK(renderAxis(Mat4::Identity(), flipY, 8822, -2.0f).r >
              renderAxis(Mat4::Identity(), flipY, 8823, -2.0f).r + 25);
        CHECK(renderAxis(Mat4::Identity(), persp, 8823, -2.0f).r >
              renderAxis(Mat4::Identity(), persp, 8822, -2.0f).r + 25);
    }

    //    (e) Consecutive projection-only switches (2D -> 3D -> 2D) with the SAME bound material
    //        (no SetMaterial re-apply) toggle bit 256 cleanly both ways via stageMetaChanged.
    {
        Begin(b, 0, 0, 0);
        b.SetMenuPreviewPbr(true);
        b.SetSidecarPbr(true);
        b.SetAmbientIbl(false);
        b.BeginUiPhase();
        CHECK(b.InUiPhase());
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kRightN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMatteOrm;
        m.ormChannels = 7;
        m.hasPbrRm = true;
        b.SetMaterial(m);

        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, 0.0f});
        const Rgb p2dA = Read(b).At(32, 32);

        b.SetTransform(TransformType::CameraToScreen, persp);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Rgb p3d = Read(b).At(32, 32);

        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, 0.0f});
        const Rgb p2dB = Read(b).At(32, 32);

        CHECK(Near(p2dA.r, 180, 2) && Near(p2dB.r, 180, 2));
        CHECK(!Near(p3d.r, 180, 5));
    }

    //    (f) Metallic menu preview with black vertex color stays dark under both AmbientIBL=1 and 0.
    for (bool ibl : {true, false}) {
        Begin(b, 0, 0, 0);
        b.SetMenuPreviewPbr(true);
        b.SetSidecarPbr(true);
        b.SetAmbientIbl(ibl);
        b.BeginUiPhase();
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.useVertexColor = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kFlatN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMetalOrm;
        m.ormChannels = 0;
        m.hasPbrRm = true;
        m.roughness = 0.45f;
        m.metallic = 1.0f;
        m.rimColor = {1.0f, 1.0f, 1.0f};
        m.rimStrength = 2.0f;
        m.rimPower = 1.0f;
        b.SetMaterial(m);
        // Include a grazing-angle normal (kRightN) with nonzero rim strength so rimFloor cannot
        // leave a visible silhouette during a black vertex-color fadeout.
        m.normalMapCacheId = kRightN;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f, 0xff000000u});
        const Rgb blackTint = Read(b).At(32, 32);
        CHECK(blackTint.r == 0 && blackTint.g == 0 && blackTint.b == 0);
    }

    //    (g) Explicit BeginUiPhase() works on a 2D-only frame (hasPerspectiveDraw_ == false)
    //        even with no FBO (default UrGLDrv.ini).
    {
        b.SetToneMap(0, 1.0f);
        b.SetAmbientIbl(false);
        Begin(b, 0, 0, 0);
        CHECK(!b.HasPerspectiveDraw() && !b.InUiPhase());
        b.BeginUiPhase();
        CHECK(b.InUiPhase());
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = false;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kRightN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMatteOrm;
        m.ormChannels = 7;
        m.hasPbrRm = true;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Rgb rExplicit = Read(b).At(32, 32);
        m.normalMapCacheId = kLeftN;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Rgb lExplicit = Read(b).At(32, 32);
        CHECK(rExplicit.r > lExplicit.r + 25);
    }

    //    (h) 2D-first menu frame (e.g. UT2004 Entry.ut2 / Settings -> Player with bRenderWorld=False):
    //        opaque/alpha-blended 2D GUI draws first (hasPerspectiveDraw_ == false), followed by a
    //        depth-only sub-viewport clear and 3D SpinnyDude preview -> automatically promotes to
    //        uiPhase_, activates MenuPreviewPBR on both no-FBO and HDR+MSAA+Bloom FBO paths,
    //        preserves bright 2D UI colors un-tonemapped/un-bloomed through EndFrame(), preserves
    //        depth testing inside ui_.fbo, and rejects every non-preview negative case.
    for (int modeIdx = 0; modeIdx < 2; ++modeIdx) {
        const bool hdrMsaa = (modeIdx == 1);
        b.SetMsaaSamples(hdrMsaa ? 4 : 0);
        b.SetToneMap(hdrMsaa ? 3 : 0, 1.0f);
        b.SetBloom(hdrMsaa, 0.5f, 1.0f);
        b.SetAmbientIbl(false);
        Begin(b, 0, 0, 0);
        // Leading bright 2D GUI strip at top-left (would bloom & ACES-compress if treated as 3D)
        // plus dark adjacent margin to detect any bloom bleed.
        b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(Flat(BlendMode::AlphaBlend));
        DrawQuad(b, {-1.0f, 0.5f, -0.5f, 1.0f, 0.0f, 0xffffffffu});
        CHECK(!b.HasPerspectiveDraw() && !b.InUiPhase());

        // Depth-only sub-viewport clear (exact Canvas.DrawActorClipped sequence).
        b.SetViewport(16, 16, 32, 32);
        b.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
        b.SetTransform(TransformType::CameraToScreen, persp);
        MaterialDesc m = Textured(kAlbedo);
        m.zTest = true;
        m.zWrite = true;
        m.twoSided = true;
        m.hasNormalMap = true;
        m.normalMapCacheId = kRightN;
        m.hasPbrOrm = true;
        m.pbrOrmCacheId = kMatteOrm;
        m.ormChannels = 7;
        m.hasPbrRm = true;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(b.InUiPhase());
        // Verify depth test works cleanly in ui_.fbo after MSAA depth blit: a farther red quad
        // behind z=-2.0 must NOT overwrite the nearer menu preview quad.
        MaterialDesc backMat = Flat(BlendMode::Overwrite);
        backMat.zTest = true;
        backMat.zWrite = true;
        b.SetMaterial(backMat);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -4.0f, 0xffff0000u});
        const Image imgR = Read(b);
        CHECK(imgR.At(32, 32).g > 80); // nearer neutral preview survived farther red quad

        b.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
        m.normalMapCacheId = kLeftN;
        b.SetMaterial(m);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        const Image imgL = Read(b);
        CHECK(imgR.At(32, 32).r > imgL.At(32, 32).r + 25);

        b.SetViewport(0, 0, 64, 64);
        b.EndFrame();
        const Image presented = Read(b);
        // Bright 2D GUI survived un-tonemapped (255, not ACES-compressed) and dark neighbor has 0 bloom.
        EXPECT_PIXEL(presented, 4, 4, 255, 255, 255, __LINE__, 2);
        EXPECT_PIXEL(presented, 4, 48, 0, 0, 0, __LINE__, 2);
    }
    b.SetMsaaSamples(0);
    b.SetToneMap(0, 1.0f);
    b.SetBloom(false, 1.0f, 0.0f);

    // Negative guards for 2D-first promotion:
    {
        auto drawLeading2d = [&]() {
            b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, false, false, 0, false);
            b.SetMaterial(Flat(BlendMode::AlphaBlend));
            DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        };
        MaterialDesc solid3d = Flat(BlendMode::Overwrite);
        solid3d.zTest = true;
        solid3d.zWrite = true;
        MaterialDesc pbrPreview = Textured(kAlbedo);
        pbrPreview.zTest = true;
        pbrPreview.zWrite = true;
        pbrPreview.twoSided = true;
        pbrPreview.hasNormalMap = true;
        pbrPreview.normalMapCacheId = kRightN;
        pbrPreview.hasPbrOrm = true;
        pbrPreview.pbrOrmCacheId = kMatteOrm;
        pbrPreview.ormChannels = 7;
        pbrPreview.hasPbrRm = true;

        // 1) Full-viewport color clear wipes leading 2D state -> sub-viewport preview does NOT promote.
        Begin(b, 0, 0, 0);
        drawLeading2d();
        b.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
        b.SetViewport(16, 16, 32, 32);
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetMaterial(pbrPreview);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
        b.SetViewport(0, 0, 64, 64);
        b.EndFrame();

        // 2) Full-viewport !isLit && !mat.unlit 3D world draw must NOT promote.
        Begin(b, 0, 0, 0);
        drawLeading2d();
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetMaterial(pbrPreview);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
        b.EndFrame();

        // 3) Sub-viewport LIT 3D draw (split-screen/shrunken viewport) must NOT promote.
        Begin(b, 0, 0, 0);
        drawLeading2d();
        b.SetViewport(16, 16, 32, 32);
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
        b.SetLighting(true, false, false, 0, false);
        b.SetMaterial(pbrPreview);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
        b.SetViewport(0, 0, 64, 64);
        b.EndFrame();

        // 4) Sub-viewport translucent / invisible / !zWrite / mat.unlit 3D draws must NOT promote.
        for (int badKind = 0; badKind < 4; ++badKind) {
            Begin(b, 0, 0, 0);
            drawLeading2d();
            b.SetViewport(16, 16, 32, 32);
            b.SetTransform(TransformType::CameraToScreen, persp);
            MaterialDesc badMat = pbrPreview;
            if (badKind == 0) badMat.blendMode = BlendMode::Translucent;
            else if (badKind == 1) badMat.blendMode = BlendMode::Invisible;
            else if (badKind == 2) badMat.zWrite = false;
            else badMat.unlit = true;
            b.SetMaterial(badMat);
            DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
            CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
            b.SetViewport(0, 0, 64, 64);
            b.EndFrame();
        }

        // 5) Leading Additive/Modulate affine quad does NOT mark hasPreSceneUiDraw_.
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat(BlendMode::Additive));
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        b.SetMaterial(Flat(BlendMode::Modulate));
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.0f});
        b.SetViewport(16, 16, 32, 32);
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetMaterial(pbrPreview);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
        b.SetViewport(0, 0, 64, 64);
        b.EndFrame();

        // 6) Offscreen render target 2D draw does NOT mark main framebuffer hasPreSceneUiDraw_.
        Begin(b, 0, 0, 0);
        const std::uint64_t rtId = 0xfeedface1234ull;
        CHECK(b.EnsureRenderTarget(rtId, 32, 32));
        CHECK(b.SetRenderTarget(rtId, 32, 32));
        drawLeading2d();
        CHECK(b.SetRenderTarget(0, 0, 0));
        b.SetViewport(16, 16, 32, 32);
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetMaterial(pbrPreview);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
        b.SetViewport(0, 0, 64, 64);
        b.EndFrame();

        // 7) A pure 2D frame followed by a fresh 3D frame resets hasPreSceneUiDraw_ on BeginFrame().
        Begin(b, 0, 0, 0);
        drawLeading2d();
        CHECK(!b.InUiPhase());
        b.EndFrame();
        Begin(b, 0, 0, 0);
        b.SetViewport(16, 16, 32, 32);
        b.SetTransform(TransformType::CameraToScreen, persp);
        b.SetMaterial(pbrPreview);
        DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
        CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
        b.SetViewport(0, 0, 64, 64);
        b.EndFrame();

        // 8) H1 regression: unlit sub-viewport non-PBR mesh OR PBR mesh with MenuPreviewPBR=False
        //    must NOT promote into uiPhase_ or trap a subsequent lit world draw in UI mode.
        for (int h1Case = 0; h1Case < 2; ++h1Case) {
            b.SetMenuPreviewPbr(h1Case == 0);
            b.SetSidecarPbr(true);
            Begin(b, 0, 0, 0);
            drawLeading2d();
            b.SetViewport(16, 16, 32, 32);
            b.SetTransform(TransformType::CameraToScreen, persp);
            b.SetLighting(false, false, false, 0, false);
            b.SetMaterial(h1Case == 0 ? solid3d : pbrPreview);
            DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
            CHECK(!b.InUiPhase() && b.HasPerspectiveDraw());
            // Subsequent lit full-viewport world draw remains outside uiPhase_.
            b.SetViewport(0, 0, 64, 64);
            b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
            b.SetLighting(true, false, false, 0, false);
            b.SetMaterial(solid3d);
            DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
            CHECK(!b.InUiPhase());
            b.EndFrame();
        }
        b.SetMenuPreviewPbr(true);

        // 9) M1 regression: an ineligible auxiliary sub-viewport section (e.g. translucent hair/visor)
        //    drawn before the opaque PBR body must NOT prevent the body from promoting cleanly.
        {
            b.SetMsaaSamples(4);
            b.SetToneMap(3, 1.0f);
            b.SetBloom(true, 0.5f, 1.0f);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, false, false, 0, false);
            b.SetMaterial(Flat(BlendMode::AlphaBlend));
            DrawQuad(b, {-1.0f, 0.5f, -0.5f, 1.0f, 0.0f, 0xffffffffu});
            b.SetViewport(16, 16, 32, 32);
            b.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
            b.SetTransform(TransformType::CameraToScreen, persp);
            MaterialDesc aux = pbrPreview;
            aux.blendMode = BlendMode::Translucent;
            aux.zWrite = false;
            b.SetMaterial(aux);
            DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.5f});
            CHECK(!b.InUiPhase());
            b.SetMaterial(pbrPreview);
            DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
            CHECK(b.InUiPhase());
            b.SetViewport(0, 0, 64, 64);
            b.EndFrame();
            const Image m1Presented = Read(b);
            EXPECT_PIXEL(m1Presented, 4, 4, 255, 255, 255, __LINE__, 2);
            EXPECT_PIXEL(m1Presented, 4, 48, 0, 0, 0, __LINE__, 2);
            b.SetMsaaSamples(0);
            b.SetToneMap(0, 1.0f);
            b.SetBloom(false, 1.0f, 0.0f);
        }

        // 10) M2 regression: after FlushAllResources() clears vertex streams, rejected DrawPrimitive
        //     and DrawQuads calls must NOT mutate HasPerspectiveDraw() or InUiPhase().
        {
            Begin(b, 0, 0, 0);
            b.FlushAllResources();
            b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, persp);
            b.SetLighting(true, false, false, 0, false);
            b.SetMaterial(solid3d);
            b.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 3);
            b.DrawQuads(0, 1);
            CHECK(!b.HasPerspectiveDraw() && !b.InUiPhase());
            // A subsequent valid 2D -> PBR sub-viewport sequence still promotes cleanly.
            drawLeading2d();
            b.SetViewport(16, 16, 32, 32);
            b.SetTransform(TransformType::CameraToScreen, persp);
            b.SetLighting(false, false, false, 0, false);
            b.SetMaterial(pbrPreview);
            DrawQuad(b, {-1.5f, -1.5f, 1.5f, 1.5f, -2.0f});
            CHECK(b.InUiPhase());
            b.SetViewport(0, 0, 64, 64);
            b.EndFrame();
        }
    }

    // Restore all modified backend state cleanly so later tests see defaults.
    b.SetMenuPreviewPbr(true);
    b.SetSidecarPbr(true);
    b.SetAmbientIbl(false);
    b.SetMsaaSamples(0);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetToneMap(0, 1.0f);
    b.SetSoftParticles(false, 24.0f);
    b.SetGtao(false, 0.75f, 24.0f);
    b.SetSsr(false, 1.0f);
    b.SetFxaa(false);
    b.SetSharpen(0.0f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);
    b.SetRenderTarget(0, 0, 0);
    b.SetLighting(false, false, false, 0, false);
    b.SetTransform(TransformType::LocalToWorld, Mat4::Identity());
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
}

void TestLazyOptionalShadersAndZeroResize(UrGLBackend& b) {
    // Fresh Init() must compile only the core stock shader so cold first-run startup never
    // stalls the UI thread compiling unused PBR, SSR, or soft-particle shader variants.
    CHECK(b.ShaderHandle() != 0);
    CHECK(b.PbrShaderHandle() == 0);
    CHECK(b.StockSsrShaderHandle() == 0);
    CHECK(b.PbrSsrShaderHandle() == 0);
    CHECK(b.SoftShaderHandle() == 0);

    // Stock rendering must keep all optional shaders uncompiled, and ClearDefaultFramebufferBlack()
    // must keep cached GL state (colorMask/scissor/FBO) coherent without relying on BeginFrame().
    Begin(b, 255, 0, 0);
    b.SetMaterial(Flat());
    DrawQuad(b);
    // Clear the default framebuffer mid-frame and immediately draw without another BeginFrame().
    b.ClearDefaultFramebufferBlack();
    EXPECT_PIXEL(Read(b), 32, 32, 0, 0, 0, __LINE__);
    b.SetMaterial(Flat());
    DrawQuad(b);
    b.EndFrame();
    CHECK(b.ActiveProgramHandle() == b.ShaderHandle());
    CHECK(b.PbrShaderHandle() == 0);
    CHECK(b.StockSsrShaderHandle() == 0);
    CHECK(b.PbrSsrShaderHandle() == 0);
    CHECK(b.SoftShaderHandle() == 0);
    EXPECT_PIXEL(Read(b), 32, 32, 255, 255, 255, __LINE__);

    // Minimized / 0x0 viewport resize must not crash or emit GL errors, and must recover cleanly.
    b.Resize(0, 0);
    b.BeginFrame(0, 0);
    b.EndFrame();
    CHECK(b.Width() == 0 && b.Height() == 0);
    b.Resize(64, 64);
    Begin(b, 0, 0, 0);
    b.SetMaterial(Flat());
    DrawQuad(b);
    b.EndFrame();
    EXPECT_PIXEL(Read(b), 32, 32, 255, 255, 255, __LINE__);

    // Enabling SoftParticles compiles only the soft-particle shader lazily.
    b.SetSoftParticles(true, 24.0f);
    Begin(b, 0, 0, 0);
    b.SetMaterial(Flat());
    DrawQuad(b);
    b.EndFrame();
    CHECK(b.SoftShaderHandle() != 0);
    CHECK(b.StockSsrShaderHandle() == 0);
    CHECK(b.PbrShaderHandle() == 0);
    CHECK(b.PbrSsrShaderHandle() == 0);
    b.SetSoftParticles(false, 24.0f);

    // Enabling SSR compiles stockSsrShader_ lazily without compiling pbrSsrShader_ until PBR draws.
    b.SetSsr(true, 1.0f);
    Begin(b, 0, 0, 0);
    b.SetMaterial(Flat());
    DrawQuad(b);
    b.EndFrame();
    CHECK(b.StockSsrShaderHandle() != 0);
    CHECK(b.PbrSsrShaderHandle() == 0);
    CHECK(b.PbrShaderHandle() == 0);

    // Drawing a glossy PBR surface under SSR lazily compiles pbrSsrShader_ mid-frame and binds it.
    UploadPbrTextures(b);
    Begin(b, 0, 0, 0);
    MaterialDesc glossyPbr = Pbr(kAlbedo, kFlatN, kOrmSmooth);
    glossyPbr.blendMode = BlendMode::Overwrite;
    glossyPbr.zWrite = true;
    glossyPbr.ormChannels = 7;
    b.SetMaterial(glossyPbr);
    DrawQuad(b);
    CHECK(b.PbrSsrShaderHandle() != 0);
    CHECK(b.ActiveProgramHandle() == b.PbrSsrShaderHandle());
    b.EndFrame();
    b.SetSsr(false, 1.0f);
}

void ResetPostEffects(UrGLBackend& b) {
    b.SetMsaaSamples(0);
    b.SetToneMap(0, 1.0f);
    b.SetBloom(false, 0.8f, 0.5f);
    b.SetGtao(false, 0.75f, 24.0f);
    b.SetSsr(false, 1.0f);
    b.SetFxaa(false);
    b.SetSharpen(0.0f);
    b.SetSoftParticles(false, 24.0f);
    b.SetColorCorrection(0.5f, 0.5f, 1.0f);
}

// Identity projection apart from Z, so a quad can sit at any view depth and still be on screen.
void SetFlatViewAtDepth(UrGLBackend& b, float depth) {
    Mat4 view = Mat4::Identity();
    view.m[14] = depth;
    Mat4 proj = Mat4::Identity();
    proj.m[10] = 1e-4f;
    b.SetTransform(TransformType::WorldToCamera, view);
    b.SetTransform(TransformType::CameraToScreen, proj);
}

// Stock UT2004 draws the Modulate2X detail texture at every distance. Only UT99 fades it.
void TestDetailTextureDistance(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19701, kDetail = 19702;
    CHECK(UploadSolid(b, kBase, 80, 80, 80) != 0);
    CHECK(UploadSolid(b, kDetail, 192, 192, 192) != 0);
    const auto render = [&b](bool ue1, int octaves, float depth) {
        Begin(b, 0, 0, 0);
        SetFlatViewAtDepth(b, depth);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kBase);
        m.useVertexColor = false;
        m.hasDetail = true;
        m.detailCacheId = kDetail;
        m.detailUsesTexCoord = ue1;
        m.detailOctaves = octaves;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        return Read(b).At(32, 32).r;
    };
    // 80 * 2 * 192/255 = 120 with full detail, 80 without.
    CHECK(Near(render(false, 1, 0.0f), 120, 2));
    CHECK(Near(render(false, 1, 190.0f), 120, 2));
    CHECK(Near(render(false, 1, 5000.0f), 120, 2));
    CHECK(Near(render(true, 1, 0.0f), 120, 2));
    CHECK(Near(render(true, 1, 190.0f), 100, 2));
    CHECK(Near(render(true, 1, 1000.0f), 80, 2));
    CHECK(Near(render(true, 3, 1000.0f), 80, 2));
}

// Each further UT99 detail octave is 4.223 times finer and ends 4.223 times nearer. The fetches are
// skipped beyond that, so they bring their own gradients: every octave must still pick its own mip.
void TestDetailOctaves(UrGLBackend& b) {
    ResetPostEffects(b);
    // A 64 texel picture with one gray per mip.
    const auto upload = [&](std::uint64_t id, const std::array<std::uint8_t, 7>& grays) {
        std::vector<std::vector<std::uint8_t>> levels;
        TextureUploadDesc desc;
        desc.cacheId = id;
        desc.width = desc.height = 64;
        desc.numMips = 7;
        desc.format = TexFormat::RGBA8;
        for (int m = 0; m < 7; ++m) levels.emplace_back((64 >> m) * (64 >> m) * 4, grays[m]);
        for (int m = 0; m < 7; ++m) {
            desc.mips[0][m].data = levels[m].data();
            desc.mips[0][m].size = levels[m].size();
        }
        CHECK(b.UploadTexture2D(desc) != 0);
    };
    // The floor runs away from the viewer, from 0 at the left edge to `far` at the right one.
    const auto floor = [&](std::uint64_t base, std::uint64_t detail, int octaves, float far) {
        Begin(b, 0, 0, 0);
        SetFlatViewAtDepth(b, 0.0f);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(base);
        m.useVertexColor = false;
        m.hasDetail = true;
        m.detailCacheId = detail;
        m.detailUsesTexCoord = true;
        m.detailOctaves = octaves;
        b.SetMaterial(m);
        // 1.347 texels per pixel. OpenGL lets a driver take up to one level more than the exact one.
        // With the sampler's bias of -0.5 octave 1 stays in mips 0 and 1, octave 2 in 2 and 3, and
        // octave 3 in 4 to 6.
        constexpr float kEnd = 1.347f;
        const Vertex tl = MakeVertex(-1.0f, 1.0f, 0.0f, kWhite, 0.0f, 0.0f);
        const Vertex tr = MakeVertex(1.0f, 1.0f, far, kWhite, kEnd, 0.0f);
        const Vertex br = MakeVertex(1.0f, -1.0f, far, kWhite, kEnd, kEnd);
        const Vertex bl = MakeVertex(-1.0f, -1.0f, 0.0f, kWhite, 0.0f, kEnd);
        DrawTriangles(b, {tl, tr, br, tl, br, bl});
        b.EndFrame();
        return Read(b);
    };
    constexpr std::uint64_t kBase = 19821, kDetail = 19822;
    CHECK(UploadSolid(b, kBase, 80, 80, 80) != 0);
    upload(kDetail, {128, 128, 64, 64, 192, 192, 192});
    const float octaveGray[] = {128.0f, 64.0f, 192.0f};
    // An octave ends in the middle of a 2x2 pixel block at 175 (the second) and at 41 (the third). At
    // 1280 and 5120 the first pixel has more than half of an octave that its neighbour skips.
    for (const float far : {41.0f, 175.0f, 800.0f, 1280.0f, 5120.0f}) {
        for (int octaves = 1; octaves <= 3; ++octaves) {
            const Image img = floor(kBase, kDetail, octaves, far);
            for (int x = 0; x < 64; ++x) {
                const float depth = far * (static_cast<float>(x) + 0.5f) / 64.0f;
                const float gain = octaves > 1 ? 2.0039f : 2.0f;
                float want = 80.0f, end = 380.0f;
                for (int i = 0; i < octaves; ++i, end /= 4.223f)
                    want *= 1.0f + (octaveGray[i] * gain / 255.0f - 1.0f) *
                                       std::max(1.0f - depth / end, 0.0f);
                CHECK(Near(img.At(x, 20).r, static_cast<int>(std::lround(want)), 2));
                CHECK(Near(img.At(x, 45).r, static_cast<int>(std::lround(want)), 2));
            }
        }
    }
    // The gain is 2 for one octave and a little more for several. These grays tell the two apart:
    // 251.25 against 251.74, and 227.66 against 228.99.
    constexpr std::uint64_t kOne = 19823, kOneDetail = 19824, kThree = 19825, kThreeDetail = 19826;
    CHECK(UploadSolid(b, kOne, 215, 215, 215) != 0);
    CHECK(UploadSolid(b, kThree, 225, 225, 225) != 0);
    upload(kOneDetail, {149, 149, 149, 149, 149, 149, 149});
    upload(kThreeDetail, {128, 128, 128, 128, 128, 128, 128});
    EXPECT_PIXEL(floor(kOne, kOneDetail, 1, 0.0f), 32, 32, 251, 251, 251, __LINE__, 0);
    EXPECT_PIXEL(floor(kThree, kThreeDetail, 3, 0.0f), 32, 32, 229, 229, 229, __LINE__, 0);
}

// The fog picture of a UT99 surface is read after the holes of a cut-out picture are known. Every
// pixel beside a hole must still pick the same mip as in the surface without holes.
void TestFogMapBesideHoles(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kHoles = 19827, kFog = 19828;
    const auto isHole = [](int x, int y) { return (x + y) % 2 == 0; }; // two in every 2x2 block
    std::vector<std::uint8_t> board(64 * 64 * 4, 0);
    for (int i = 0; i < 64 * 64; ++i) board[i * 4 + 3] = isHole(i % 64, i / 64) ? 0 : 255;
    CHECK(Upload(b, kHoles, 64, 64, TexFormat::RGBA8, board.data(), board.size()) != 0);
    std::vector<std::vector<std::uint8_t>> levels;
    TextureUploadDesc desc;
    desc.cacheId = kFog;
    desc.width = desc.height = 64;
    desc.numMips = 7;
    desc.format = TexFormat::RGBA8;
    for (int m = 0; m < 7; ++m) {
        levels.emplace_back((64 >> m) * (64 >> m) * 4, 255);
        for (std::size_t i = 0; i < levels[m].size(); i += 4) { // BGRA: red first, then green
            levels[m][i] = 0;
            levels[m][i + (m == 0 ? 1 : 2)] = 0;
        }
    }
    for (int m = 0; m < 7; ++m) {
        desc.mips[0][m].data = levels[m].data();
        desc.mips[0][m].size = levels[m].size();
    }
    CHECK(b.UploadTexture2D(desc) != 0);
    const auto draw = [&](bool holes) {
        Begin(b, 0, 0, 255);
        SetFlatViewAtDepth(b, 0.0f);
        b.SetLighting(false, false, false, 0, false);
        MaterialDesc m = Textured(kHoles);
        m.useVertexColor = false;
        m.alphaTest = holes;
        m.alphaRef = 127;
        m.hasFogMap = true;
        m.stages[3].texCacheId = kFog;
        m.stages[3].isValid = true;
        m.stages[3].coordSource = 0;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        return Read(b);
    };
    const Image whole = draw(false), cut = draw(true);
    int wrong = 0;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const Rgb want = isHole(x, y) ? Rgb{0, 0, 255} : whole.At(x, y);
            const Rgb got = cut.At(x, y);
            wrong += got.r != want.r || got.g != want.g || got.b != want.b;
            CHECK(whole.At(x, y).r > 0); // the first mip has a part in it
        }
    }
    CHECK(wrong == 0);
    if (wrong != 0) std::fprintf(stderr, "  %d of 4096 pixels are wrong\n", wrong);
}

// UT99 packs the light of many surfaces into one page, so the smooth lightmap filter must stay
// inside each surface's own part. Neighbours in one plane share their edge dot and must meet without
// a step, and a surface cut by the screen or a BSP plane must look the same as the whole one.
void TestLightmapFilterEdges(UrGLBackend& b) {
    b.SetBicubicLightmaps(true);
    const auto page = [&](std::uint64_t id, const std::uint8_t (&light)[16], bool vertical) {
        std::uint8_t texels[32 * 4];
        for (int i = 0; i < 32; ++i) {
            const std::uint8_t v = light[vertical ? i / 2 : i % 16];
            texels[i * 4] = texels[i * 4 + 1] = texels[i * 4 + 2] = v;
            texels[i * 4 + 3] = 255;
        }
        CHECK(Upload(b, id, vertical ? 2 : 16, vertical ? 16 : 2, TexFormat::RGBA8, texels,
                     sizeof(texels)) != 0);
    };
    // Draws the part of a surface between screen shares a and c (0 to 1), lit by dots first to last.
    // Dots from own0 to own1 of the page belong to the surface.
    const auto strip = [&](std::uint64_t id, bool vertical, float a, float c, float first, float last,
                           float own0, float own1) {
        b.SetLighting(false, true, false, id, false, true);
        own0 /= 16.0f;
        own1 = (own1 + 1.0f) / 16.0f;
        const float lo = (first + 0.5f) / 16.0f;
        const float hi = (last + 0.5f) / 16.0f;
        QuadDesc q;
        if (vertical) {
            b.SetLightmapBounds(0.0f, own0, 1.0f, own1);
            q.y1 = 1.0f - 2.0f * a;
            q.y0 = 1.0f - 2.0f * c;
            q.u0 = 0.25f, q.u1 = 0.75f, q.v0 = lo, q.v1 = hi;
        } else {
            b.SetLightmapBounds(own0, 0.0f, own1, 1.0f);
            q.x0 = -1.0f + 2.0f * a;
            q.x1 = -1.0f + 2.0f * c;
            q.u0 = lo, q.u1 = hi, q.v0 = 0.25f, q.v1 = 0.75f;
        }
        b.SetMaterial(Flat());
        DrawQuad(b, q);
    };
    for (const bool vertical : {false, true}) {
        const auto at = [&](const Image& img, int i) {
            return static_cast<int>((vertical ? img.At(32, i) : img.At(i, 32)).r);
        };
        // Two neighbours: the light rises evenly over both, dot 7 of the first is dot 8 of the page.
        std::uint8_t ramp[16];
        for (int i = 0; i < 16; ++i) ramp[i] = static_cast<std::uint8_t>(16 * (i < 8 ? i : i - 1));
        const std::uint64_t rampId = vertical ? 19861 : 19860;
        page(rampId, ramp, vertical);
        Begin(b, 0, 0, 0);
        strip(rampId, vertical, 0.0f, 0.5f, 0.0f, 7.0f, 0.0f, 7.0f);
        strip(rampId, vertical, 0.5f, 1.0f, 8.0f, 15.0f, 8.0f, 15.0f);
        const Image both = Read(b);
        for (int i = 0; i < 64; ++i) {
            const int want = static_cast<int>(3.5f * (static_cast<float>(i) + 0.5f) + 0.5f);
            if (std::abs(at(both, i) - want) > 1) {
                std::fprintf(stderr, "FAIL: light step at %s %d: got %d want %d\n",
                             vertical ? "row" : "column", i, at(both, i), want);
                ++g_failures;
            }
        }
        // Whole surface on dots 2 to 13, between two white ones, against the same one cut at dot 7.4.
        const std::uint8_t soft[16] = {255, 255, 20,  30,  45,  70,  110, 150,
                                       180, 195, 200, 190, 170, 140, 255, 255};
        const std::uint64_t softId = vertical ? 19863 : 19862;
        page(softId, soft, vertical);
        Begin(b, 0, 0, 0);
        strip(softId, vertical, 0.0f, 1.0f, 2.0f, 13.0f, 2.0f, 13.0f);
        const Image whole = Read(b);
        CHECK(Near(at(whole, 0), 21, 1) && Near(at(whole, 63), 141, 2)); // no light from next door
        const float cut = 5.4f / 11.0f;
        Begin(b, 0, 0, 0);
        strip(softId, vertical, 0.0f, cut, 2.0f, 7.4f, 2.0f, 13.0f);
        strip(softId, vertical, cut, 1.0f, 7.4f, 13.0f, 2.0f, 13.0f);
        const Image parts = Read(b);
        for (int i = 0; i < 64; ++i) {
            if (std::abs(at(parts, i) - at(whole, i)) > 1) {
                std::fprintf(stderr, "FAIL: cut surface at %s %d: got %d want %d\n",
                             vertical ? "row" : "column", i, at(parts, i), at(whole, i));
                ++g_failures;
            }
        }
    }
    b.SetLighting(false, false, false, 0, false);
}

// v469 HUD tiles: the picture gets more contrast, and its brightness hides what is behind it.
void TestUe1AlphaHud(UrGLBackend& b) {
    const auto put = [&](std::uint64_t id, std::uint8_t blue, std::uint8_t green, std::uint8_t red,
                         std::uint8_t alpha) {
        const std::uint8_t texel[4] = {blue, green, red, alpha};
        Upload(b, id, 1, 1, TexFormat::RGBA8, texel, 4);
    };
    put(19850, 32, 64, 128, 255);
    put(19851, 40, 100, 250, 3); // above the 0.01 alpha limit
    put(19852, 40, 100, 250, 2); // below it: not drawn at all
    const float back[3] = {0.2f, 0.4f, 0.6f};
    const auto draw = [&](std::uint64_t id, std::uint32_t color, bool hud) {
        Begin(b, 51, 102, 153);
        MaterialDesc m = Textured(id);
        m.blendMode = hud ? BlendMode::Premultiplied : BlendMode::Translucent;
        m.zWrite = false;
        m.alphaHud = hud;
        b.State().material = m;
        DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, color});
        return Read(b);
    };
    const auto expect = [&](const float (&tex)[3], const float (&tint)[3], int (&out)[3]) {
        const float hide = std::min(std::max({tex[0], tex[1], tex[2]}) * 1.25f, 1.0f) *
                           std::max({tint[0], tint[1], tint[2]});
        for (int i = 0; i < 3; ++i) {
            const float lit = std::pow(tex[i], 1.3f) * 1.3f * tint[i];
            out[i] = static_cast<int>(std::lround(
                std::min(lit + back[i] * (1.0f - hide), 1.0f) * 255.0f));
        }
    };
    const float dim[3] = {128 / 255.0f, 64 / 255.0f, 32 / 255.0f};
    const float bright[3] = {250 / 255.0f, 100 / 255.0f, 40 / 255.0f};
    const float white[3] = {1.0f, 1.0f, 1.0f};
    const float tint[3] = {128 / 255.0f, 64 / 255.0f, 26 / 255.0f};
    int want[3]{};
    expect(dim, white, want);
    EXPECT_PIXEL(draw(19850, 0xffffffffu, true), 32, 32, want[0], want[1], want[2], __LINE__);
    expect(dim, tint, want);
    EXPECT_PIXEL(draw(19850, 0xff80401au, true), 32, 32, want[0], want[1], want[2], __LINE__);
    expect(bright, white, want);
    EXPECT_PIXEL(draw(19851, 0xffffffffu, true), 32, 32, want[0], want[1], want[2], __LINE__);
    EXPECT_PIXEL(draw(19852, 0xffffffffu, true), 32, 32, 51, 102, 153, __LINE__);
    // The next draw without it is a plain see-through picture again.
    EXPECT_PIXEL(draw(19850, 0xffffffffu, false), 32, 32, 128 + 51 * 127 / 255,
                 64 + 102 * 191 / 255, 32 + 153 * 223 / 255, __LINE__);
}

// Stock UT2004 lights a surface, caps it at full brightness and lays the detail over the result, so
// its grain still shows where the light is too strong for the picture.
void TestDetailOverBrightSurface(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19790, kDetail = 19791, kLight = 19792;
    CHECK(UploadSolid(b, kBase, 160, 60, 20) != 0);
    CHECK(UploadSolid(b, kDetail, 96, 96, 96) != 0);
    CHECK(UploadSolid(b, kLight, 255, 255, 255) != 0);
    const auto render = [&](MaterialMode mode, bool ue1, bool lightmap, int toneMap) {
        b.SetToneMap(toneMap, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, !lightmap, true, lightmap ? kLight : 0, false, false);
        MaterialDesc m = Textured(kBase);
        m.mode = mode;
        m.zTest = m.zWrite = true;
        m.useVertexColor = !lightmap;
        m.vertexColorIsLight = !lightmap;
        m.hasDetail = true;
        m.detailCacheId = kDetail;
        m.detailScale = 1.0f;
        m.detailUsesTexCoord = ue1;
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        return Read(b);
    };
    // Twice the light: 320, 120, 40, capped to 255, 120, 40. The detail takes that times 192/255.
    for (const MaterialMode mode : {MaterialMode::Simple, MaterialMode::Shader}) {
        for (const bool lightmap : {false, true}) {
            EXPECT_PIXEL(render(mode, false, lightmap, 0), 32, 32, 192, 90, 30, __LINE__);
            // UT99 multiplies everything and caps once.
            EXPECT_PIXEL(render(mode, true, lightmap, 0), 32, 32, 241, 90, 30, __LINE__);
        }
    }
    b.SetToneMap(0, 1.0f);
    b.SetLighting(false, false, false, 0, false);
}

// The same cap comes before a tint, the glow and the shine of a surface.
void TestLitColorStopsBeforeTint(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19790, kDetail = 19791, kDark = 19793, kBright = 19794;
    constexpr std::uint64_t kLightDetail = 19797;
    CHECK(UploadSolid(b, kBase, 160, 60, 20) != 0);
    CHECK(UploadSolid(b, kDetail, 96, 96, 96) != 0);
    CHECK(UploadSolid(b, kLightDetail, 192, 192, 192) != 0);
    CHECK(UploadSolid(b, kDark, 100, 30, 10) != 0);
    CHECK(UploadSolid(b, kBright, 200, 200, 0) != 0);
    const auto render = [&](const MaterialDesc& desc) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, true, true, 0, false, false);
        b.SetMaterial(desc);
        DrawQuad(b);
        b.EndFrame();
        return Read(b);
    };
    const auto lit = [](std::uint64_t id, MaterialMode mode) {
        MaterialDesc m = Textured(id);
        m.mode = mode;
        m.zTest = m.zWrite = true;
        m.useVertexColor = m.vertexColorIsLight = true;
        return m;
    };
    const auto tint = [](MaterialDesc m, float value) {
        m.hasColorMod = true; // doubled with the light
        m.colorModTint = {value, value, value, 1.0f};
        return m;
    };
    // 320, 120, 40 capped to 255, 120, 40, then a tint of twice a quarter.
    for (const MaterialMode mode :
         {MaterialMode::Simple, MaterialMode::Shader, MaterialMode::Combiner}) {
        EXPECT_PIXEL(render(tint(lit(kBase, mode), 0.25f)), 32, 32, 128, 60, 20, __LINE__);
    }
    // A simple material gets its detail after the tint: 255, 120, 40 times 1/2 times 384/255.
    MaterialDesc m = tint(lit(kBase, MaterialMode::Simple), 0.25f);
    m.hasDetail = true;
    m.detailCacheId = kLightDetail;
    m.detailScale = 1.0f;
    EXPECT_PIXEL(render(m), 32, 32, 192, 90, 30, __LINE__);
    // Twice 100 and twice again stops at 255 before a detail of 192 / 255.
    m = tint(lit(kDark, MaterialMode::Simple), 1.0f);
    m.hasDetail = true;
    m.detailCacheId = kDetail;
    m.detailScale = 1.0f;
    EXPECT_PIXEL(render(m), 32, 32, 192, 90, 30, __LINE__);
    // A shader gets it before: 320 is capped to 255, the detail makes that 192, the tint 96.
    m = tint(lit(kBase, MaterialMode::Shader), 0.25f);
    m.hasDetail = true;
    m.detailCacheId = kDetail;
    m.detailScale = 1.0f;
    EXPECT_PIXEL(render(m), 32, 32, 96, 45, 15, __LINE__);
    // Shine on top of the light stops at 255 too, before the tint.
    m = tint(lit(kDark, MaterialMode::Shader), 0.25f);
    m.stages[2].texCacheId = kBright;
    m.stages[2].isValid = true;
    m.legacySlotMask = (1u << 0) | (1u << 2);
    EXPECT_PIXEL(render(m), 32, 32, 128, 128, 10, __LINE__);
    // So does the ground.
    EXPECT_PIXEL(render(tint(lit(kBase, MaterialMode::Terrain), 0.25f)), 32, 32, 128, 60, 20,
                 __LINE__);
    // Black glow with a half mask leaves half of the capped light.
    m = lit(kBase, MaterialMode::Shader);
    const std::vector<std::uint8_t> black{0, 0, 0, 255};
    const std::vector<std::uint8_t> half{0, 0, 0, 128};
    CHECK(Upload(b, 19795, 1, 1, TexFormat::RGBA8, black.data(), black.size()) != 0);
    CHECK(Upload(b, 19796, 1, 1, TexFormat::RGBA8, half.data(), half.size()) != 0);
    m.stages[4].texCacheId = 19795;
    m.stages[4].isValid = true;
    m.stages[5].texCacheId = 19796;
    m.stages[5].isValid = true;
    m.legacySlotMask = (1u << 0) | (1u << 4) | (1u << 5);
    EXPECT_PIXEL(render(m), 32, 32, 127, 60, 20, __LINE__);
    b.SetLighting(false, false, false, 0, false);
}

// Stock UT2004 lays a shader's parts over each other: the lit surface, the glow, the detail and
// then the shine. A glow that needs a pass of its own takes the detail along.
void TestGlowDetailShineOrder(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19790, kDetail = 19791, kDark = 19793, kHalf = 19796,
                            kGlow = 19798;
    const std::uint8_t half[4] = {0, 0, 0, 128};
    CHECK(UploadSolid(b, kBase, 160, 60, 20) != 0);
    CHECK(UploadSolid(b, kDetail, 96, 96, 96) != 0);
    CHECK(UploadSolid(b, kDark, 100, 30, 10) != 0);
    CHECK(UploadSolid(b, kGlow, 160, 160, 80) != 0);
    CHECK(Upload(b, kHalf, 1, 1, TexFormat::RGBA8, half, sizeof(half)) != 0);
    const auto render = [&](const MaterialDesc& desc) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, true, true, 0, false, false);
        b.SetMaterial(desc);
        DrawQuad(b);
        b.EndFrame();
        return Read(b);
    };
    // The lit surface is 320, 120, 40, capped to 255, 120, 40. The detail is times 192 / 255.
    const auto shader = [](std::uint64_t mask, std::uint64_t shine, bool detail) {
        MaterialDesc m = Textured(kBase);
        m.mode = MaterialMode::Shader;
        m.zTest = m.zWrite = true;
        m.useVertexColor = m.vertexColorIsLight = true;
        m.stages[4].texCacheId = kGlow;
        m.stages[4].isValid = true;
        m.legacySlotMask = (1u << 0) | (1u << 4);
        const auto add = [&m](std::size_t slot, std::uint64_t id) {
            if (!id) return;
            m.stages[slot].texCacheId = id;
            m.stages[slot].isValid = true;
            m.legacySlotMask |= 1u << slot;
        };
        add(5, mask);
        add(2, shine);
        m.hasDetail = detail;
        m.detailCacheId = kDetail;
        m.detailScale = 1.0f;
        return m;
    };
    // The detail lies over the glow, all of it or half of it.
    EXPECT_PIXEL(render(shader(0, 0, true)), 32, 32, 120, 120, 60, __LINE__);
    EXPECT_PIXEL(render(shader(kHalf, 0, true)), 32, 32, 156, 106, 45, __LINE__);
    // The shine adds to both and is not hidden by the glow.
    EXPECT_PIXEL(render(shader(0, kDark, false)), 32, 32, 255, 190, 90, __LINE__);
    EXPECT_PIXEL(render(shader(0, kDark, true)), 32, 32, 220, 150, 70, __LINE__);
    EXPECT_PIXEL(render(shader(kHalf, kDark, true)), 32, 32, 255, 136, 55, __LINE__);
    // ModulateSpecular2X: times twice the shine.
    MaterialDesc m = shader(0, kDark, true);
    m.modulateSpecular2X = true;
    EXPECT_PIXEL(render(m), 32, 32, 94, 28, 5, __LINE__);
    // The tint comes last: twice a quarter of 220, 150, 70.
    m = shader(0, kDark, true);
    m.hasColorMod = true;
    m.colorModTint = {0.25f, 0.25f, 0.25f, 1.0f};
    EXPECT_PIXEL(render(m), 32, 32, 110, 75, 35, __LINE__);

    // Only the glow has the detail when stock draws it in a pass of its own.
    m = shader(kHalf, 0, true);
    m.detailOnGlow = true;
    EXPECT_PIXEL(render(m), 32, 32, 187, 120, 50, __LINE__);
    m = shader(kHalf, kDark, true);
    m.detailOnGlow = true;
    EXPECT_PIXEL(render(m), 32, 32, 255, 150, 60, __LINE__);
    m.detailOnGlow = false; // and the next material is not stuck with it
    EXPECT_PIXEL(render(m), 32, 32, 255, 136, 55, __LINE__);

    // UT99 has no such glow. The one of a texture pack covers the surface with its detail.
    m = shader(kHalf, 0, true);
    m.detailUsesTexCoord = true;
    EXPECT_PIXEL(render(m), 32, 32, 200, 125, 55, __LINE__);

    // A glow boosted by EmissiveScale may be brighter than the surface before the tint dims it.
    m = shader(0, 0, false);
    m.emissiveScale = 2.0f;
    m.hasColorMod = true;
    m.colorModTint = {0.25f, 0.25f, 0.25f, 1.0f};
    EXPECT_PIXEL(render(m), 32, 32, 160, 160, 80, __LINE__);

    b.SetLighting(false, false, false, 0, false);
}

// The Neutral tone map gets the colors stock shows: every step that stops at white there stops at
// white here. Only a glow with an EmissiveScale and the specular of a PBR pack are brighter.
void TestNeutralStopsLikeStock(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19790, kDark = 19793, kDetail = 19797, kGlow = 19798,
                            kWhite = 19799, kFlatNormal = 19801, kBlack = 19802, kQuarter = 19803,
                            kFaint = 19804, kRed = 19805, kPink = 19806, kMost = 19807,
                            kEmber = 19808, kFlame = 19809, kShine = 19810;
    std::uint64_t nextId = 19900;
    CHECK(UploadSolid(b, kBase, 160, 60, 20) != 0);
    CHECK(UploadSolid(b, kDark, 100, 30, 10) != 0);
    CHECK(UploadSolid(b, kDetail, 192, 192, 192) != 0);
    CHECK(UploadSolid(b, kGlow, 160, 160, 80) != 0);
    CHECK(UploadSolid(b, kWhite, 255, 255, 255) != 0);
    CHECK(UploadSolid(b, kFlatNormal, 128, 128, 255) != 0);
    const auto render = [&b](const MaterialDesc& m, int toneMap) {
        b.SetToneMap(toneMap, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(false, m.vertexColorIsLight, m.vertexColorIsLight, 0, false, false);
        b.SetMaterial(m);
        DrawQuad(b, {-20.0f, -20.0f, 20.0f, 20.0f, 10.0f});
        b.EndFrame();
        return Read(b).At(32, 32);
    };
    const auto unlit = [](std::uint64_t id) {
        MaterialDesc m = Textured(id);
        m.useVertexColor = false;
        return m;
    };
    const auto check = [&](const MaterialDesc& m, int line) {
        const Rgb stock = render(m, 0);
        CHECK(UploadSolid(b, nextId, stock.r, stock.g, stock.b) != 0);
        const Rgb want = render(unlit(nextId++), 3), got = render(m, 3);
        if (Near(got.r, want.r, 2) && Near(got.g, want.g, 2) && Near(got.b, want.b, 2)) return;
        std::fprintf(stderr, "FAIL %s:%d: Neutral shows %d,%d,%d instead of %d,%d,%d\n", __FILE__,
                     line, got.r, got.g, got.b, want.r, want.g, want.b);
        ++g_failures;
    };
    // Twice the light, and a tint of twice its value.
    const auto lit = [](std::uint64_t id, MaterialMode mode, float tint = 0.0f) {
        MaterialDesc m = Textured(id);
        m.mode = mode;
        m.useVertexColor = m.vertexColorIsLight = true;
        m.hasColorMod = tint > 0.0f;
        if (m.hasColorMod) m.colorModTint = {tint, tint, tint, 1.0f};
        m.legacySlotMask = 1u;
        return m;
    };
    const auto add = [](MaterialDesc m, std::size_t slot, std::uint64_t id) {
        m.stages[slot].texCacheId = id;
        m.stages[slot].isValid = true;
        m.legacySlotMask |= 1u << slot;
        return m;
    };
    const auto detailed = [](MaterialDesc m, bool ue1 = false) {
        m.hasDetail = true;
        m.detailCacheId = kDetail;
        m.detailScale = 1.0f;
        m.detailUsesTexCoord = ue1;
        return m;
    };
    for (const float tint : {0.0f, 0.25f, 1.0f}) {
        check(lit(kBase, MaterialMode::Simple, tint), __LINE__);
        check(detailed(lit(kBase, MaterialMode::Simple, tint)), __LINE__);
        check(detailed(lit(kDark, MaterialMode::Simple, tint)), __LINE__);
        check(lit(kBase, MaterialMode::Combiner, tint), __LINE__);
        check(lit(kBase, MaterialMode::LightingOnly, tint), __LINE__);
        check(lit(kBase, MaterialMode::Terrain, tint), __LINE__);
        check(detailed(lit(kBase, MaterialMode::Shader, tint)), __LINE__);
        MaterialDesc shiny = add(lit(kDark, MaterialMode::Shader, tint), 2, kBase);
        check(shiny, __LINE__);
        check(detailed(shiny), __LINE__);
        check(detailed(add(shiny, 4, kGlow)), __LINE__);
        check(detailed(add(shiny, 4, kWhite)), __LINE__);
        shiny.modulateSpecular2X = true;
        check(add(shiny, 2, kWhite), __LINE__);
    }
    for (const MaterialMode mode : {MaterialMode::Simple, MaterialMode::Shader}) {
        check(detailed(lit(kBase, mode), true), __LINE__); // UT99
    }
    // Worked out by hand: full light, half the tint, 1.5 times the detail. Neutral leaves
    // everything below 219 alone.
    const Rgb dim = render(detailed(lit(kBase, MaterialMode::Simple, 0.25f)), 3);
    CHECK(Near(dim.r, 192, 2) && Near(dim.g, 90, 2) && Near(dim.b, 30, 2));

    // White itself is rolled off a little, so there is room above it.
    const int white = render(unlit(kWhite), 3).r;
    CHECK(white < 245);
    for (const float tint : {0.0f, 0.25f}) {
        MaterialDesc glow = add(lit(kDark, MaterialMode::Shader, tint), 4, kGlow);
        glow.emissiveScale = 4.0f;
        CHECK(render(glow, 3).r > white + 5);
        glow.blendMode = BlendMode::AlphaBlend;
        glow.selfIllumPass = glow.overlayPassTwoSided = true;
        CHECK(render(glow, 3).r > white + 5);
    }
    // A faint mask does not dim a boosted glow of its own: a quarter of 1.5 over black.
    CHECK(UploadSolid(b, kBlack, 0, 0, 0) != 0);
    const std::uint8_t quarter[4] = {255, 255, 255, 64};
    CHECK(Upload(b, kQuarter, 1, 1, TexFormat::RGBA8, quarter, sizeof(quarter)) != 0);
    MaterialDesc faint = add(add(lit(kBlack, MaterialMode::Shader), 4, kWhite), 5, kQuarter);
    faint.emissiveScale = 1.5f;
    faint.blendMode = BlendMode::AlphaBlend;
    faint.selfIllumPass = faint.overlayPassTwoSided = true;
    CHECK(Near(render(faint, 3).r, 96, 2));

    // The detail brightens a boosted glow before white stops it: 0.4 * 2 * 0.75 * 2 over black is
    // 1.2, like twice the glow without a detail. Times twice a quarter of shine that is 0.6.
    const std::uint8_t most[4] = {255, 255, 255, 191};
    CHECK(Upload(b, kMost, 1, 1, TexFormat::RGBA8, most, sizeof(most)) != 0);
    CHECK(UploadSolid(b, kEmber, 102, 102, 102) != 0);
    CHECK(UploadSolid(b, kFlame, 204, 204, 204) != 0);
    CHECK(UploadSolid(b, kShine, 64, 64, 64) != 0);
    MaterialDesc ember = add(add(lit(kBlack, MaterialMode::Shader), 5, kMost), 4, kFlame);
    ember.emissiveScale = 2.0f;
    const int flame = render(ember, 3).r;
    ember = detailed(add(ember, 4, kEmber));
    ember.detailCacheId = kWhite;
    CHECK(flame > white + 3 && Near(render(ember, 3).r, flame, 1));
    ember = add(ember, 2, kShine);
    ember.modulateSpecular2X = true;
    CHECK(Near(render(ember, 0).r, 153, 2) && Near(render(ember, 3).r, 153, 2));
    // A detail that takes the boost away leaves no room above white for the shine.
    MaterialDesc dull = detailed(add(add(lit(kBlack, MaterialMode::Shader), 4, kWhite), 2, kWhite));
    dull.emissiveScale = 2.0f;
    dull.detailCacheId = kShine;
    CHECK(Near(render(dull, 3).r, white, 1));
    // A glow with a pass of its own has the detail in it already: 0.4 * 1.5 * 1.5 is below white.
    dull = detailed(add(dull, 4, kEmber));
    dull.emissiveScale = 1.5f;
    dull.detailOnGlow = true;
    CHECK(Near(render(dull, 3).r, white, 1));

    // The glow of a terrain layer goes on top of the lit ground, which is white at most.
    CHECK(UploadSolid(b, kFaint, 40, 40, 40) != 0);
    const auto ground = [&](std::uint64_t id, std::uint64_t glow, float tint = 0.0f) {
        return render(add(lit(id, MaterialMode::Terrain, tint), 4, glow), 3).r;
    };
    CHECK(ground(kBase, kGlow) > white + 5);
    CHECK(Near(ground(kBase, kFaint), ground(kWhite, kFaint), 1));
    CHECK(Near(ground(kBase, kFaint, 0.25f), ground(kWhite, kFaint, 0.25f), 1));

    // Where a boosted glow is black, or has none of one color, a tint lifts nothing above white.
    CHECK(UploadSolid(b, kRed, 255, 0, 0) != 0);
    CHECK(UploadSolid(b, kPink, 255, 102, 102) != 0); // 2.5 times that: white, and more red
    const auto boosted = [&](MaterialMode mode, std::uint64_t glow, float tint) {
        MaterialDesc m = add(lit(kWhite, mode, tint), 4, glow);
        if (mode == MaterialMode::Shader) m = add(m, 5, kQuarter);
        m.emissiveScale = 2.5f;
        return render(m, 3);
    };
    for (const MaterialMode mode : {MaterialMode::Shader, MaterialMode::Terrain}) {
        const Rgb dark = boosted(mode, kBlack, 1.0f);
        CHECK(Near(dark.r, white, 2) && Near(dark.g, white, 2) && Near(dark.b, white, 2));
        const Rgb red = boosted(mode, kRed, 1.0f);
        const Rgb want = boosted(mode, mode == MaterialMode::Shader ? kPink : kRed, 0.0f);
        CHECK(red.r > white + 5);
        CHECK(Near(red.r, want.r, 2) && Near(red.g, want.g, 2) && Near(red.b, want.b, 2));
    }

    const auto shine = [&](float tint) {
        MaterialDesc metal = unlit(kWhite);
        metal.hasNormalMap = metal.hasPbrOrm = metal.hasPbrRm = true;
        metal.normalMapCacheId = kFlatNormal;
        metal.roughness = 0.45f;
        metal.metallic = 1.0f;
        metal.hasColorMod = true;
        metal.colorModTint = {tint, tint, tint, 1.0f};
        LightDesc light;
        light.enabled = light.directional = true;
        light.direction = Vec3{0.0f, 0.0f, 1.0f};
        light.color = Vec3{1.0f, 1.0f, 1.0f};
        b.SetToneMap(3, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetLighting(true, false, false, 0, false);
        b.SetLight(0, light);
        b.SetMaterial(metal);
        DrawQuad(b, {-20.0f, -20.0f, 20.0f, 20.0f, 10.0f});
        b.EndFrame();
        return Read(b).At(32, 32).r;
    };
    CHECK(shine(0.5f) > white + 5 && shine(0.05f) < white);
    ResetPostEffects(b);
    b.SetLighting(false, false, false, 0, false);
}

// A detail texture with its own coordinates ignores those of the surface.
void TestDetailOwnCoordinates(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19705, kDetail = 19706;
    // Left half dark, right half bright; 100 * 2 * (64 or 128) / 255.
    const std::uint8_t halves[8] = {64, 64, 64, 255, 128, 128, 128, 255};
    CHECK(UploadSolid(b, kBase, 100, 100, 100) != 0);
    CHECK(Upload(b, kDetail, 2, 1, TexFormat::RGBA8, halves, sizeof(halves)) != 0);
    MaterialDesc m = Textured(kBase);
    m.useVertexColor = false;
    m.noSmooth = false;
    m.hasDetail = true;
    m.detailCacheId = kDetail;
    m.detailScale = 1.0f;
    const auto render = [&b](const MaterialDesc& mat) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(mat);
        DrawQuad(b);
        b.EndFrame();
        return Read(b);
    };
    EXPECT_PIXEL(render(m), 4, 32, 50, 50, 50, __LINE__);
    EXPECT_PIXEL(render(m), 60, 32, 100, 100, 100, __LINE__);

    // Flipped sideways: u' = 1 - u.
    for (const int stage : {5, 2}) {
        MaterialDesc own = m;
        own.detailCoordStage = stage;
        own.stages[stage].texMatrix.m[0] = -1.0f;
        own.stages[stage].texMatrix.m[8] = 1.0f;
        EXPECT_PIXEL(render(own), 4, 32, 100, 100, 100, __LINE__);
        EXPECT_PIXEL(render(own), 60, 32, 50, 50, 50, __LINE__);
        // The surface's own coordinates and DetailScale no longer matter.
        own.stages[0].texMatrix.m[8] = 0.5f;
        own.detailScale = 7.0f;
        EXPECT_PIXEL(render(own), 4, 32, 100, 100, 100, __LINE__);
    }
}

// The engine leaves the last mesh's ambient light set when it goes on to sprites and dynamic
// lights on BSP. Stock switches GL lighting off for those and shows the vertex colour alone.
void TestAmbientNeedsDynamicLighting(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kWhiteTex = 19707, kNormal = 19708;
    const std::uint8_t flat[4] = {255, 128, 128, 255};
    CHECK(UploadSolid(b, kWhiteTex, 255, 255, 255) != 0);
    CHECK(Upload(b, kNormal, 1, 1, TexFormat::RGBA8, flat, sizeof(flat)) != 0);
    const auto render = [&b](const MaterialDesc& mat, bool dynamic, bool isStatic, bool twice) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
        b.SetLighting(dynamic, isStatic, twice, 0, false);
        b.SetMaterial(mat);
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 0xFF404040u});
        b.EndFrame();
        b.SetAmbientLight({0.0f, 0.0f, 0.0f, 1.0f});
        b.SetLighting(false, false, false, 0, false);
        return Read(b);
    };
    MaterialDesc plain = Textured(kWhiteTex);
    MaterialDesc bumpy = plain;
    bumpy.hasNormalMap = true;
    bumpy.normalMapCacheId = kNormal;
    for (const MaterialDesc& m : {plain, bumpy}) {
        EXPECT_PIXEL(render(m, false, true, false), 32, 32, 64, 64, 64, __LINE__);
        EXPECT_PIXEL(render(m, false, true, true), 32, 32, 128, 128, 128, __LINE__);
        EXPECT_PIXEL(render(m, true, true, false), 32, 32, 191, 191, 191, __LINE__, 3);
        EXPECT_PIXEL(render(m, true, false, false), 32, 32, 128, 128, 128, __LINE__, 3);
        // No stored colors: stock draws with plain white.
        MaterialDesc bare = m;
        bare.useVertexColor = false;
        EXPECT_PIXEL(render(bare, false, true, false), 32, 32, 255, 255, 255, __LINE__);
        EXPECT_PIXEL(render(bare, true, true, false), 32, 32, 128, 128, 128, __LINE__, 3);
    }
}

// UT2004 stores baked light in the vertex colors. Drawn without static lighting they must not
// darken the picture (water surfaces are black there). UT99 bakes its final colors instead.
void TestStoredColorIsLight(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kPicture = 19716, kNormal = 19717;
    const std::uint8_t flat[4] = {255, 128, 128, 255};
    CHECK(UploadSolid(b, kPicture, 200, 100, 40) != 0);
    CHECK(Upload(b, kNormal, 1, 1, TexFormat::RGBA8, flat, sizeof(flat)) != 0);
    const auto render = [&b](MaterialDesc mat, bool stored, bool dynamic, bool isStatic,
                             std::uint32_t color) {
        Begin(b, 0, 0, 200);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
        b.SetLighting(dynamic, isStatic, false, 0, false);
        mat.blendMode = BlendMode::AlphaBlend;
        mat.vertexColorIsLight = stored;
        b.SetMaterial(mat);
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, color});
        b.EndFrame();
        b.SetAmbientLight({0.0f, 0.0f, 0.0f, 1.0f});
        b.SetLighting(false, false, false, 0, false);
        return Read(b);
    };
    MaterialDesc simple = Textured(kPicture);
    MaterialDesc shader = simple;
    shader.mode = MaterialMode::Shader;
    MaterialDesc combiner = simple;
    combiner.mode = MaterialMode::Combiner;
    combiner.combineOp = CombineOp::UseMat1;
    combiner.alphaOp = AlphaOp::UseAlphaMat1;
    MaterialDesc bumpy = shader;
    bumpy.hasNormalMap = true;
    bumpy.normalMapCacheId = kNormal;
    constexpr std::uint32_t kBlackHalf = 0x80000000u, kBlackClear = 0u, kGrayHalf = 0x80808080u;
    for (const MaterialDesc& m : {simple, shader, combiner, bumpy}) {
        EXPECT_PIXEL(render(m, true, false, false, kBlackHalf), 32, 32, 200, 100, 40, __LINE__);
        EXPECT_PIXEL(render(m, true, false, false, kBlackClear), 32, 32, 200, 100, 40, __LINE__);
        EXPECT_PIXEL(render(m, false, false, false, kBlackHalf), 32, 32, 0, 0, 100, __LINE__);
        for (const bool stored : {true, false}) {
            EXPECT_PIXEL(render(m, stored, false, true, kBlackHalf), 32, 32, 0, 0, 100, __LINE__);
            EXPECT_PIXEL(render(m, stored, false, true, kGrayHalf), 32, 32, 50, 25, 110, __LINE__);
        }
        // Dynamic light: ambient (and the stored light, if on), always solid.
        EXPECT_PIXEL(render(m, true, true, false, kBlackHalf), 32, 32, 100, 50, 20, __LINE__, 3);
        EXPECT_PIXEL(render(m, true, true, true, kBlackHalf), 32, 32, 100, 50, 20, __LINE__, 3);
        EXPECT_PIXEL(render(m, false, true, true, kBlackHalf), 32, 32, 50, 25, 110, __LINE__, 3);
        // Two draws that differ only in the light flags.
        Begin(b, 0, 0, 200);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        MaterialDesc two = m;
        two.vertexColorIsLight = true;
        two.blendMode = BlendMode::AlphaBlend;
        b.SetMaterial(two);
        b.SetLighting(false, true, false, 0, false);
        DrawQuad(b, {-1.0f, -1.0f, 0.0f, 1.0f, 0.5f, kBlackHalf});
        b.SetLighting(false, false, false, 0, false);
        DrawQuad(b, {0.0f, -1.0f, 1.0f, 1.0f, 0.5f, kBlackHalf});
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 16, 32, 0, 0, 100, __LINE__);
        EXPECT_PIXEL(Read(b), 48, 32, 200, 100, 40, __LINE__);
        // Opacity from the pictures alone: the stored light still counts, its alpha does not.
        MaterialDesc solid = m;
        solid.ignoreVertexAlpha = true;
        EXPECT_PIXEL(render(solid, true, false, true, kGrayHalf), 32, 32, 100, 50, 20, __LINE__);
    }
    // Terrain layers follow the same rule. Projectors and particles use the color as a fade.
    MaterialDesc terrain = simple;
    terrain.mode = MaterialMode::Terrain;
    EXPECT_PIXEL(render(terrain, true, false, false, kBlackHalf), 32, 32, 200, 100, 40, __LINE__);
    EXPECT_PIXEL(render(terrain, true, false, true, kGrayHalf), 32, 32, 100, 50, 20, __LINE__);
    MaterialDesc particle = simple;
    particle.mode = MaterialMode::Particle;
    EXPECT_PIXEL(render(particle, true, false, false, kGrayHalf), 32, 32, 50, 25, 110, __LINE__);
}

// A Combiner without a Shader around it: OpenGLDrv SetSimpleMaterial multiplies only texture stage
// 0 by the light and the vertex alpha, so just the picture it draws first gets them. The others go
// in as they are, which is what makes stock waterfalls and lava glow.
void TestCombinerLightsFirstPicture(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kFirst = 19760, kSecond = 19761, kMask = 19762, kNormal = 19763,
                            kLightmap = 19764;
    const std::uint8_t first[4] = {40, 100, 200, 255}, second[4] = {120, 80, 40, 64},
                       mask[4] = {0, 0, 0, 191}, flat[4] = {255, 128, 128, 255};
    CHECK(Upload(b, kFirst, 1, 1, TexFormat::RGBA8, first, sizeof(first)) != 0);
    CHECK(Upload(b, kSecond, 1, 1, TexFormat::RGBA8, second, sizeof(second)) != 0);
    CHECK(Upload(b, kMask, 1, 1, TexFormat::RGBA8, mask, sizeof(mask)) != 0);
    CHECK(Upload(b, kNormal, 1, 1, TexFormat::RGBA8, flat, sizeof(flat)) != 0);
    CHECK(UploadSolid(b, kLightmap, 128, 128, 128) != 0);

    enum Route { kFixed, kNodes, kFixedBumpy, kNodesBumpy };
    constexpr Route kRoutes[] = {kFixed, kNodes, kFixedBumpy, kNodesBumpy};
    const auto material = [](Route route, CombineOp op, AlphaOp alphaOp, std::uint64_t maskId,
                             bool invertMask, std::uint8_t marks) {
        MaterialDesc m = Textured(kFirst);
        m.mode = MaterialMode::Combiner;
        m.vertexColorIsLight = true;
        m.combinerLightsFirst = true;
        m.stages[1].isValid = m.stages[2].isValid = true;
        m.stages[1].texCacheId = kSecond;
        m.stages[2].texCacheId = maskId;
        m.hasNormalMap = route == kFixedBumpy || route == kNodesBumpy;
        m.normalMapCacheId = m.hasNormalMap ? kNormal : 0;
        if (route == kFixed || route == kFixedBumpy) {
            m.combineOp = op;
            m.alphaOp = alphaOp;
            m.invertMask = invertMask;
            m.combineMarks = marks;
        } else {
            CombineNode& n = m.combineNodes[0];
            n.op = op;
            n.alphaOp = alphaOp;
            n.invertMask = invertMask;
            n.marks = marks;
            n.arg1 = kExprStageBase;
            n.arg2 = kExprStageBase + 1;
            n.mask = kExprStageBase + 2;
            m.numCombineNodes = 1;
            m.combinerExprRef = kExprNodeBase;
        }
        return m;
    };
    struct Light {
        bool dynamic = false;
        bool isStatic = true;
        bool twice = false;
        std::uint64_t lightmap = 0;
        std::uint32_t color = 0x80808080u;
    };
    const auto render = [&b](const MaterialDesc& mat, const Light& light) {
        Begin(b, 0, 0, 200);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
        b.SetLighting(light.dynamic, light.isStatic, light.twice, light.lightmap, false);
        b.SetMaterial(mat);
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, light.color});
        b.EndFrame();
        b.SetAmbientLight({0.0f, 0.0f, 0.0f, 1.0f});
        b.SetLighting(false, false, false, 0, false);
        return Read(b);
    };

    using Op = CombineOp;
    using Alpha = AlphaOp;
    struct Case {
        Op op;
        Alpha alphaOp;
        std::uint64_t maskId;
        bool invertMask;
        std::uint8_t marks;
        bool blended;
        Rgb want;
    };
    // Light 0.5. First picture (200,100,40) solid, second (40,80,120) alpha 1/4, own mask 3/4.
    const Case cases[] = {
        {Op::UseMat1, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1, false, {100, 50, 20}},
        {Op::UseMat2, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1, false, {40, 80, 120}},
        {Op::Multiply, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1, false, {16, 16, 9}},
        {Op::Add, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1, false, {140, 130, 140}},
        {Op::Subtract, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1, false, {0, 30, 100}},
        {Op::AlphaBlendWithMask, Alpha::UseMask, kMask, false, kCombineLitArg1, false, {55, 73, 95}},
        {Op::AlphaBlendWithMask, Alpha::UseMask, kMask, true, kCombineLitArg1, false, {85, 58, 45}},
        {Op::AlphaBlendWithMask, Alpha::UseMask, kSecond, false, kCombineLitArg1, false, {85, 58, 45}},
        // The first picture as its own mask: its alpha comes with the vertex alpha.
        {Op::AlphaBlendWithMask, Alpha::UseMask, kFirst, false, kCombineLitArg1 | kCombineLitMask, false, {70, 65, 70}},
        {Op::AlphaBlendWithMask, Alpha::UseMask, kFirst, true, kCombineLitArg1 | kCombineLitMask, false, {100, 50, 20}},
        // Material2 drawn first.
        {Op::Add, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg2, false, {220, 140, 100}},
        // Alpha, over a blue (200) background.
        {Op::UseMat2, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1, true, {20, 40, 160}},
        {Op::UseMat1, Alpha::UseAlphaMat2, kMask, false, kCombineLitArg1, true, {25, 13, 155}},
        {Op::UseMat1, Alpha::Multiply, kMask, false, kCombineLitArg1, true, {13, 6, 177}},
        {Op::UseMat1, Alpha::Add, kMask, false, kCombineLitArg1, true, {76, 38, 65}},
        {Op::UseMat1, Alpha::UseMask, kMask, false, kCombineLitArg1, true, {75, 38, 65}},
        // An inverted mask that is one of the two pictures turns that picture's alpha around.
        {Op::UseMat1, Alpha::UseAlphaMat1, kFirst, true, kCombineLitArg1 | kCombineInvertAlpha1, true, {0, 0, 200}},
        {Op::UseMat1, Alpha::UseAlphaMat2, kSecond, true, kCombineLitArg1 | kCombineInvertAlpha2, true, {75, 38, 65}},
    };
    for (const Route route : kRoutes) {
        for (const Case& c : cases) {
            MaterialDesc m = material(route, c.op, c.alphaOp, c.maskId, c.invertMask, c.marks);
            if (c.blended) m.blendMode = BlendMode::AlphaBlend;
            const int before = g_failures;
            EXPECT_PIXEL(render(m, {}), 32, 32, c.want.r, c.want.g, c.want.b, __LINE__, 3);
            if (g_failures != before) {
                std::printf("  route %d, case %d\n", static_cast<int>(route),
                            static_cast<int>(&c - cases));
            }
        }

        const MaterialDesc add =
            material(route, Op::Add, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1);
        EXPECT_PIXEL(render(add, {true, false}), 32, 32, 140, 130, 140, __LINE__, 3);
        EXPECT_PIXEL(render(add, {false, false}), 32, 32, 240, 180, 160, __LINE__, 3);
        // Walls: the lightmap comes last and lights the mix.
        EXPECT_PIXEL(render(add, {false, false, false, kLightmap}), 32, 32, 120, 90, 80, __LINE__, 3);
        // The lit picture saturates before it is mixed.
        const Light bright{false, true, true, 0, 0xFFFFFFFFu};
        EXPECT_PIXEL(render(add, bright), 32, 32, 255, 255, 200, __LINE__, 3);
        const MaterialDesc sub =
            material(route, Op::Subtract, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1);
        EXPECT_PIXEL(render(sub, bright), 32, 32, 0, 0, 40, __LINE__, 3);

        // Add_With_Mask_Modulation reads Material2's alpha, never the mask, and keeps the light
        // for the whole mix (HandleCombinedMaterial 0x33e1f).
        MaterialDesc glow =
            material(route, Op::AddWithMaskMod, Alpha::UseMask, kMask, false, 0);
        glow.combinerLightsFirst = false;
        glow.ignoreVertexAlpha = true;
        EXPECT_PIXEL(render(glow, {}), 32, 32, 45, 53, 65, __LINE__, 3);
        glow.blendMode = BlendMode::AlphaBlend;
        EXPECT_PIXEL(render(glow, {}), 32, 32, 34, 40, 99, __LINE__, 3);
        glow = material(route, Op::AddWithMaskMod, Alpha::UseAlphaMat1, kSecond, true, kCombineInvertAlpha2);
        glow.combinerLightsFirst = false;
        EXPECT_PIXEL(render(glow, {}), 32, 32, 95, 78, 75, __LINE__, 3);
    }

    // Two levels: (second - first * light) + a constant.
    for (const Route route : {kNodes, kNodesBumpy}) {
        MaterialDesc nested =
            material(route, Op::Subtract, Alpha::UseAlphaMat1, kMask, false, kCombineLitArg1);
        nested.extraConstColors[0] = {10.0f / 255.0f, 20.0f / 255.0f, 30.0f / 255.0f, 1.0f};
        nested.combineNodes[1].op = Op::Add;
        nested.combineNodes[1].arg1 = kExprNodeBase;
        nested.combineNodes[1].arg2 = kExprConstBase;
        nested.numCombineNodes = 2;
        nested.combinerExprRef = kExprNodeBase + 1;
        EXPECT_PIXEL(render(nested, {}), 32, 32, 10, 50, 130, __LINE__, 3);
    }
}

// Generated coordinates on a flat picture, as OpenGLDrv SetMaterialBlending sets them up: the raw
// reflection or position without scaling to 0..1. A shift sits in matrix row 2 and counts once;
// 3D coordinates add their z on top of it. Projected ones divide by z.
void TestGeneratedCoordinates(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kColumns = 19718, kNormal = 19719;
    // Four columns: red, green, blue, white (BGRA).
    const std::uint8_t columns[16] = {0,   0, 255, 255, 0,   255, 0,   255,
                                      255, 0, 0,   255, 255, 255, 255, 255};
    const std::uint8_t flat[4] = {255, 128, 128, 255};
    TextureUploadDesc up{};
    up.cacheId = kColumns;
    up.width = 4;
    up.height = 1;
    up.numMips = 1;
    up.mips[0][0] = {columns, sizeof(columns), 4, 1};
    CHECK(b.UploadTexture2D(up) != 0);
    CHECK(Upload(b, kNormal, 1, 1, TexFormat::RGBA8, flat, sizeof(flat)) != 0);

    struct Case {
        int source;
        int count;
        bool projected;
        float shift;
        Rgb perVertex; // reflection worked out per vertex, then interpolated
        Rgb perPixel;  // same with a normal map, worked out per pixel
    };
    const Rgb red{255, 0, 0}, green{0, 255, 0}, blue{0, 0, 255}, white{255, 255, 255};
    // Pixel 45 is x = 0.422 on a quad at z = 0.5 facing the camera at 0. The reflection there is
    // (0.281, y, -0.333) interpolated and (0.645, y, -0.764) exact.
    const Case cases[] = {
        {10, 3, false, 0.0f, green, blue},   {11, 3, false, 0.0f, green, blue},
        {10, 2, false, 0.0f, green, blue},   {11, 2, false, 0.0f, green, blue},
        {10, 2, false, 0.55f, white, red},   {11, 2, false, 0.55f, white, red},
        {10, 3, false, 0.55f, blue, white},  {11, 3, false, 0.55f, blue, white},
        {10, 3, true, 0.0f, red, red},       {11, 3, true, 0.0f, red, red},
        {8, 2, false, 0.0f, green, green},   {9, 2, false, 0.0f, green, green},
        {8, 2, false, 0.5f, white, white},   {9, 2, false, 0.5f, white, white},
        {8, 3, false, 0.5f, red, red},       {9, 3, false, 0.5f, red, red},
        {8, 3, true, 0.0f, white, white},    {9, 3, true, 0.0f, white, white},
    };
    for (const Case& c : cases) {
        for (const bool bumpy : {false, true}) {
            MaterialDesc m = Textured(kColumns);
            m.useVertexColor = false;
            m.noSmooth = true;
            m.hasNormalMap = bumpy;
            m.normalMapCacheId = bumpy ? kNormal : 0;
            TexStageDesc& stage = m.stages[0];
            stage.coordSource = c.source;
            stage.texCoordCount = static_cast<std::uint8_t>(c.count);
            stage.projected = c.projected;
            stage.texMatrix.m[8] = c.shift;
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            b.SetLighting(false, false, false, 0, false);
            b.SetMaterial(m);
            DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 0xFFFFFFFFu});
            b.EndFrame();
            const Rgb want = bumpy ? c.perPixel : c.perVertex;
            const int before = g_failures;
            EXPECT_PIXEL(Read(b), 45, 32, want.r, want.g, want.b, __LINE__);
            if (g_failures != before) {
                std::printf("  source %d, count %d, projected %d, shift %.2f, normal map %d\n",
                            c.source, c.count, c.projected ? 1 : 0, c.shift, bumpy ? 1 : 0);
            }
        }
    }

    // A terrain layer has a full 3D matrix: cliffs are mapped from the side, along the height.
    for (const bool bumpy : {false, true}) {
        MaterialDesc layer = Textured(kColumns);
        layer.mode = MaterialMode::Terrain;
        layer.useVertexColor = false;
        layer.noSmooth = true;
        layer.hasNormalMap = bumpy;
        layer.normalMapCacheId = bumpy ? kNormal : 0;
        TexStageDesc& stage = layer.stages[0];
        stage.coordSource = 8;
        stage.texMatrix.m[0] = 0.0f;
        stage.texMatrix.m[8] = 1.0f;
        stage.texMatrix.m[12] = 0.1f;
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(layer);
        DrawQuad(b, {-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 0xFFFFFFFFu});
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 45, 32, 0, 0, 255, __LINE__); // 0.5 + 0.1: third column
    }
}

// Stock UShader.ModulateSpecular2X multiplies the lit surface by the specular input at 2X and
// ignores the specular mask. Without the flag the masked specular is added.
void TestSpecularModulate2X(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19711, kSpec = 19712, kClearMask = 19713;
    const std::uint8_t clear[4] = {255, 255, 255, 0};
    CHECK(UploadSolid(b, kBase, 100, 100, 100) != 0);
    CHECK(UploadSolid(b, kSpec, 64, 128, 192) != 0);
    CHECK(Upload(b, kClearMask, 1, 1, TexFormat::RGBA8, clear, sizeof(clear)) != 0);

    const auto render = [&b](const MaterialDesc& m) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(false, false, false, 0, false);
        b.SetMaterial(m);
        DrawQuad(b);
        b.EndFrame();
        return Read(b);
    };
    MaterialDesc m = Textured(kBase);
    m.mode = MaterialMode::Shader;
    m.useVertexColor = false;
    m.stages[2].texCacheId = kSpec;
    m.stages[2].isValid = true;
    EXPECT_PIXEL(render(m), 32, 32, 164, 228, 255, __LINE__);

    m.modulateSpecular2X = true;
    EXPECT_PIXEL(render(m), 32, 32, 50, 100, 151, __LINE__);

    MaterialDesc masked = m;
    masked.stages[3].texCacheId = kClearMask;
    masked.stages[3].isValid = true;
    EXPECT_PIXEL(render(masked), 32, 32, 50, 100, 151, __LINE__);
    masked.modulateSpecular2X = false;
    EXPECT_PIXEL(render(masked), 32, 32, 100, 100, 100, __LINE__);

    MaterialDesc expr = m;
    expr.specularExprRef = kExprStageBase + 2;
    EXPECT_PIXEL(render(expr), 32, 32, 50, 100, 151, __LINE__);

    // Nothing to multiply by: the surface must not turn black.
    MaterialDesc none = Textured(kBase);
    none.mode = MaterialMode::Shader;
    none.useVertexColor = false;
    none.modulateSpecular2X = true;
    EXPECT_PIXEL(render(none), 32, 32, 100, 100, 100, __LINE__);
}

// Stock SetShaderMaterial draws a Shader with an Opacity in up to three passes: the surface, the
// masked self-illumination (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) and the specular (ONE, ONE, or times
// 2 * specular with ModulateSpecular2X). Only the first one gets light, tint, OutputBlending, alpha
// test and a fade by vertex alpha.
void TestOverlayPasses(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kBase = 19771, kShine = 19772, kHalf = 19773, kQuarter = 19774,
                            kHole = 19775, kGlow = 19776, kNear = 19777;
    const std::uint8_t half[4] = {255, 255, 255, 128}, quarter[4] = {255, 255, 255, 64};
    const std::uint8_t hole[8] = {255, 255, 255, 255, 255, 255, 255, 0}; // right half is cut out
    CHECK(UploadSolid(b, kBase, 80, 40, 120) != 0);
    CHECK(UploadSolid(b, kShine, 60, 90, 30) != 0);
    CHECK(UploadSolid(b, kGlow, 200, 0, 40) != 0);
    CHECK(UploadSolid(b, kNear, 10, 20, 30) != 0);
    CHECK(Upload(b, kHalf, 1, 1, TexFormat::RGBA8, half, sizeof(half)) != 0);
    CHECK(Upload(b, kQuarter, 1, 1, TexFormat::RGBA8, quarter, sizeof(quarter)) != 0);
    CHECK(Upload(b, kHole, 2, 1, TexFormat::RGBA8, hole, sizeof(hole)) != 0);

    const auto stage = [](MaterialDesc& m, int i, std::uint64_t id) {
        m.stages[i].texCacheId = id;
        m.stages[i].isValid = true;
    };
    const auto shader = [&](BlendMode blend, std::uint64_t opacity) {
        MaterialDesc m = Textured(kBase);
        m.mode = MaterialMode::Shader;
        m.blendMode = blend;
        m.useVertexColor = false;
        stage(m, 1, opacity);
        stage(m, 2, kShine);
        m.specularPass = true;
        m.overlayPassTwoSided = true;
        return m;
    };
    const auto begin = [&b](float z = 1.0f) {
        Begin(b, 100, 100, 100);
        SetFlatViewAtDepth(b, z);
        b.SetLighting(false, false, false, 0, false);
        b.SetFog(FogDesc{});
    };
    const auto render = [&](const MaterialDesc& m, std::uint32_t color = kWhite) {
        begin();
        b.SetMaterial(m);
        QuadDesc q;
        q.color = color;
        DrawQuad(b, q);
        b.EndFrame();
        return Read(b);
    };

    // Glass: 25% of the surface, all of the shine, or as much as its own mask lets through.
    const MaterialDesc glass = shader(BlendMode::AlphaBlend, kQuarter);
    EXPECT_PIXEL(render(glass), 32, 32, 155, 175, 135, __LINE__);
    MaterialDesc maskedGlass = glass;
    stage(maskedGlass, 3, kHalf);
    EXPECT_PIXEL(render(maskedGlass), 32, 32, 125, 130, 120, __LINE__);

    // The surface may darken or modulate what is behind it. The shine still only adds (the oil rig
    // lamps of DM-Sulphur).
    EXPECT_PIXEL(render(shader(BlendMode::Darken, kQuarter)), 32, 32, 129, 174, 83, __LINE__);
    EXPECT_PIXEL(render(shader(BlendMode::Modulate, kQuarter)), 32, 32, 123, 121, 124, __LINE__);
    EXPECT_PIXEL(render(shader(BlendMode::Additive, kQuarter)), 32, 32, 240, 230, 250, __LINE__);

    // ModulateSpecular2X multiplies everything on screen, the background too. No mask.
    MaterialDesc times = shader(BlendMode::Additive, kQuarter);
    times.modulateSpecular2X = true;
    stage(times, 3, kHalf);
    EXPECT_PIXEL(render(times), 32, 32, 85, 99, 52, __LINE__);

    // Tint, vertex alpha, light and detail stop at the surface.
    MaterialDesc tinted = glass;
    tinted.hasColorMod = true;
    tinted.colorModTint = {0.0f, 0.0f, 0.0f, 0.0f};
    EXPECT_PIXEL(render(tinted), 32, 32, 160, 190, 130, __LINE__);
    MaterialDesc faded = glass;
    faded.useVertexColor = true;
    EXPECT_PIXEL(render(faded, 0x00ffffffu), 32, 32, 160, 190, 130, __LINE__);
    MaterialDesc litSpec = glass;
    litSpec.useVertexColor = true;
    litSpec.vertexColorIsLight = true;
    begin();
    b.SetLighting(false, true, false, 0, false);
    b.SetMaterial(litSpec);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0xff000000u});
    EXPECT_PIXEL(Read(b), 32, 32, 135, 165, 105, __LINE__);
    b.SetLighting(false, false, false, 0, false);

    // Cut-out: the hole has no surface, but the shine goes by its own mask alone.
    MaterialDesc cutout = shader(BlendMode::Overwrite, kHole);
    cutout.noSmooth = true;
    cutout.alphaTest = true;
    cutout.alphaRef = 127;
    cutout.zTest = cutout.zWrite = true;
    const Image cut = render(cutout);
    EXPECT_PIXEL(cut, 8, 32, 140, 130, 150, __LINE__);
    EXPECT_PIXEL(cut, 56, 32, 160, 190, 130, __LINE__);
    MaterialDesc sidecarCutout = cutout;
    sidecarCutout.alphaTest = false;
    sidecarCutout.alphaCutout = 0.5f;
    EXPECT_PIXEL(render(sidecarCutout), 56, 32, 160, 190, 130, __LINE__);

    // Glow with a mask: covers mask * opacity of what is there, then the shine goes on top.
    MaterialDesc glow = shader(BlendMode::AlphaBlend, kHalf);
    glow.specularPass = false;
    glow.stages[2] = TexStageDesc{};
    glow.selfIllumPass = true;
    stage(glow, 4, kGlow);
    stage(glow, 5, kHalf);
    EXPECT_PIXEL(render(glow), 32, 32, 118, 52, 92, __LINE__);
    glow.specularPass = true;
    stage(glow, 2, kShine);
    EXPECT_PIXEL(render(glow), 32, 32, 178, 142, 122, __LINE__);
    glow.emissiveScale = 0.0f; // sidecar INI can switch the glow off
    EXPECT_PIXEL(render(glow), 32, 32, 150, 160, 140, __LINE__);

    // A shine or glow picture that could not be uploaded leaves the surface as it is, also when it
    // is only a part of a mix.
    constexpr std::uint64_t kMissing = 19778;
    stage(times, 2, kMissing);
    glow.emissiveScale = 1.0f;
    stage(glow, 4, kMissing);
    glow.selfIllumMaskExpr = kExprStageBase + 5;
    MaterialDesc onePass = glow; // no Opacity
    onePass.selfIllumPass = onePass.specularPass = false;
    onePass.stages[1] = onePass.stages[2] = TexStageDesc{};
    onePass.blendMode = BlendMode::Overwrite;
    enum Place { kAlone, kAsMask, kFirst, kSecond };
    const auto redMix = [](MaterialDesc& m, std::int32_t picture, Place place) {
        m.extraConstColors[0] = Color4f{1.0f, 0.0f, 0.0f, 1.0f};
        m.numCombineNodes = 2;
        CombineNode& mix = m.combineNodes[0];
        mix.op = place == kAsMask ? CombineOp::AlphaBlendWithMask : CombineOp::Multiply;
        mix.mask = place == kAsMask ? picture : kExprUnused;
        mix.arg1 = place == kFirst ? picture : kExprConstBase;
        mix.arg2 = place == kSecond ? picture : kExprConstBase;
        m.combineNodes[1].arg1 = kExprNodeBase;
        return kExprNodeBase + 1;
    };
    for (const Place place : {kAlone, kAsMask, kFirst, kSecond}) {
        if (place != kAlone) {
            times.specularExprRef = redMix(times, kExprStageBase + 2, place);
            glow.selfIllumExprRef = redMix(glow, kExprStageBase + 4, place);
            onePass.selfIllumExprRef = redMix(onePass, kExprStageBase + 4, place);
            onePass.specularExprRef = onePass.selfIllumExprRef;
        }
        EXPECT_PIXEL(render(times), 32, 32, 180, 140, 220, __LINE__);
        EXPECT_PIXEL(render(glow), 32, 32, 150, 160, 140, __LINE__);
        EXPECT_PIXEL(render(onePass), 32, 32, 80, 40, 120, __LINE__);
    }
    CHECK(UploadSolid(b, kMissing, 200, 0, 40) != 0);
    EXPECT_PIXEL(render(glow), 32, 32, 178, 142, 112, __LINE__);

    // The same goes for a mask of its own. ModulateSpecular2X has none.
    constexpr std::uint64_t kNoMask = 19779;
    maskedGlass = glass;
    stage(maskedGlass, 3, kNoMask);
    MaterialDesc maskedGlow = shader(BlendMode::AlphaBlend, kHalf);
    maskedGlow.specularPass = false;
    maskedGlow.stages[2] = TexStageDesc{};
    maskedGlow.selfIllumPass = true;
    stage(maskedGlow, 4, kGlow);
    stage(maskedGlow, 5, kNoMask);
    MaterialDesc onePassGlow = maskedGlow, onePassShine = maskedGlass; // no Opacity
    for (MaterialDesc* m : {&onePassGlow, &onePassShine}) {
        m->selfIllumPass = m->specularPass = false;
        m->stages[1] = TexStageDesc{};
        m->blendMode = BlendMode::Overwrite;
    }
    MaterialDesc timesMask = shader(BlendMode::Additive, kQuarter);
    timesMask.modulateSpecular2X = true;
    stage(timesMask, 3, kNoMask);
    for (const bool expression : {false, true}) {
        if (expression) {
            maskedGlass.specMaskExpr = onePassShine.specMaskExpr = timesMask.specMaskExpr =
                kExprStageBase + 3;
            maskedGlow.selfIllumMaskExpr = onePassGlow.selfIllumMaskExpr = kExprStageBase + 5;
        }
        EXPECT_PIXEL(render(maskedGlass), 32, 32, 95, 85, 105, __LINE__);
        EXPECT_PIXEL(render(maskedGlow), 32, 32, 90, 70, 110, __LINE__);
        EXPECT_PIXEL(render(onePassShine), 32, 32, 80, 40, 120, __LINE__);
        EXPECT_PIXEL(render(onePassGlow), 32, 32, 80, 40, 120, __LINE__);
        EXPECT_PIXEL(render(timesMask), 32, 32, 85, 99, 52, __LINE__);
    }

    // The picture that is being drawn into cannot be read, so a mix with it is left out as well.
    constexpr std::uint64_t kTarget = 19780;
    MaterialDesc mirror = shader(BlendMode::Overwrite, 0);
    mirror.stages[1] = TexStageDesc{};
    mirror.specularPass = false;
    stage(mirror, 2, kTarget);
    mirror.specularExprRef = redMix(mirror, kExprStageBase + 2, kSecond);
    begin();
    CHECK(b.EnsureRenderTarget(kTarget, 64, 64) && b.SetRenderTarget(kTarget, 64, 64));
    b.SetMaterial(mirror);
    DrawQuad(b);
    b.ResolveRenderTarget(kTarget);
    CHECK(b.SetRenderTarget(0, 0, 0));
    MaterialDesc copy = Textured(kTarget);
    copy.useVertexColor = false;
    b.SetMaterial(copy);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 80, 40, 120, __LINE__);

    // Fog: far away the surface takes the fog color and the shine is gone.
    begin(500.0f);
    b.SetFog(FogDesc{true, 10.0f, 100.0f, Color4f{0.0f, 1.0f, 0.0f, 1.0f}});
    b.SetMaterial(glass);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 75, 139, 75, __LINE__);
    b.SetFog(FogDesc{});

    // Depth: hidden behind something nearer, tested even when a FinalBlend turned the surface's
    // own test off, and never written.
    MaterialDesc solid = Textured(kNear);
    solid.useVertexColor = false;
    solid.zTest = solid.zWrite = true;
    MaterialDesc onTop = glass;
    onTop.zTest = false;
    begin();
    b.SetMaterial(solid);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 0.0f, 1.0f, -0.5f});
    b.SetMaterial(onTop);
    DrawQuad(b);
    const Image hidden = Read(b);
    EXPECT_PIXEL(hidden, 16, 32, 28, 25, 52, __LINE__);
    EXPECT_PIXEL(hidden, 48, 32, 155, 175, 135, __LINE__);
    begin();
    b.SetMaterial(glass);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, -0.5f});
    b.SetMaterial(solid);
    DrawQuad(b);
    EXPECT_PIXEL(Read(b), 32, 32, 10, 20, 30, __LINE__);

    // The surface may be two-sided through its FinalBlend while the Shader is not.
    MaterialDesc oneSided = glass;
    oneSided.overlayPassTwoSided = false;
    for (const bool front : {true, false}) {
        begin();
        b.State().cullMode = static_cast<int>(front ? CullMode::CCW : CullMode::CW);
        b.SetMaterial(oneSided);
        DrawQuad(b);
        const Image img = Read(b);
        if (front) EXPECT_PIXEL(img, 32, 32, 155, 175, 135, __LINE__);
        else EXPECT_PIXEL(img, 32, 32, 95, 85, 105, __LINE__);
    }
    b.State().cullMode = static_cast<int>(CullMode::CW);

    // The material is itself again afterwards, for this and for other draws.
    begin();
    b.SetMaterial(glass);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 0.0f, 1.0f});
    DrawQuad(b, QuadDesc{0.0f, -1.0f, 1.0f, 1.0f});
    const Image twice = Read(b);
    EXPECT_PIXEL(twice, 16, 32, 155, 175, 135, __LINE__);
    EXPECT_PIXEL(twice, 48, 32, 155, 175, 135, __LINE__);
    CHECK(b.State().material.blendMode == BlendMode::AlphaBlend && !b.State().material.zTest);

    // Lighting-only draws have no pictures and so no shine.
    begin();
    b.SetMaterial(litSpec);
    b.SetLighting(false, true, false, 0, true);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0xff000000u});
    EXPECT_PIXEL(Read(b), 32, 32, 0, 0, 0, __LINE__);
    b.SetLighting(false, false, false, 0, false);

    // Sprites and quads go through the same passes.
    const Vertex verts[4] = {MakeVertex(-1.0f, 1.0f, 0.0f, kWhite, 0.0f, 0.0f),
                             MakeVertex(1.0f, 1.0f, 0.0f, kWhite, 1.0f, 0.0f),
                             MakeVertex(1.0f, -1.0f, 0.0f, kWhite, 1.0f, 1.0f),
                             MakeVertex(-1.0f, -1.0f, 0.0f, kWhite, 0.0f, 1.0f)};
    begin();
    b.SetMaterial(glass);
    std::int32_t offset = 0;
    const GLuint vbo = b.UploadDynamicVertexBuffer(verts, sizeof(verts), &offset);
    b.BindVertexStreams(VertexLayout(0, vbo, offset));
    b.DrawQuads(0, 1);
    EXPECT_PIXEL(Read(b), 32, 32, 155, 175, 135, __LINE__);
    begin();
    b.SetMaterial(glass);
    std::uint8_t* scratch = nullptr;
    CHECK(b.LockScratch(&scratch, 4, static_cast<int>(sizeof(Vertex))) == 4 && scratch);
    if (scratch) std::memcpy(scratch, verts, sizeof(verts));
    b.UnlockScratch();
    b.DrawDynQuads(1, static_cast<std::int32_t>(sizeof(Vertex)), 0x01u | 0x02u | 0x04u | 0x10u);
    EXPECT_PIXEL(Read(b), 32, 32, 155, 175, 135, __LINE__);
    b.EndFrame();
}

// The MSAA depth resolve draws with GL_ALWAYS. A draw without depth testing right after it must
// not make the backend believe the old depth function is still in place.
void TestDepthFuncAfterMsaaResolve(UrGLBackend& b) {
    for (const int samples : {0, 4}) {
        for (const bool uiPhase : {false, true}) {
            ResetPostEffects(b);
            b.SetMsaaSamples(samples);
            b.SetGtao(true, 0.75f, 24.0f);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
            MaterialDesc solid = Flat();
            solid.zTest = solid.zWrite = true;
            b.SetMaterial(solid);
            DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 90.0f, 0xff404040u});
            if (uiPhase) {
                b.BeginUiPhase();
            } else {
                b.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
            }
            b.SetMaterial(Flat()); // no depth test, no depth write
            DrawQuad(b, QuadDesc{-90.0f, 80.0f, -80.0f, 90.0f, 90.0f, kWhite});
            b.SetMaterial(solid);
            DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 20.0f, kRed});
            DrawQuad(b, QuadDesc{-100.0f, -100.0f, 100.0f, 100.0f, 40.0f, kGreen});
            GLint func = 0;
            gl.GetIntegerv(0x0B74 /* GL_DEPTH_FUNC */, &func);
            CHECK(func == 0x0203 /* GL_LEQUAL */);
            b.EndFrame();
            EXPECT_PIXEL(Read(b), 32, 32, 255, 0, 0, __LINE__);
        }
    }
    ResetPostEffects(b);
}

// A surface that passes behind the camera must be fogged by the depth of the visible part, the
// same as if the engine had cut it at the near plane first.
void TestFogAcrossCameraPlane(UrGLBackend& b) {
    ResetPostEffects(b);
    const auto render = [&b](float zStart) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetFog(FogDesc{true, 0.0f, 100.0f, Color4f{1.0f, 0.0f, 0.0f, 1.0f}});
        b.SetMaterial(Flat());
        // y = z - 10, so the screen centre looks at depth 10.
        const auto v = [](float x, float z) { return MakeVertex(x, z - 10.0f, z, 0xff000000u, 0, 0); };
        DrawTriangles(b, {v(-200, zStart), v(200, zStart), v(200, 100), v(-200, zStart), v(200, 100),
                          v(-200, 100)});
        b.EndFrame();
        return Read(b);
    };
    const Image clipped = render(1.0f);
    const Image crossing = render(-100.0f);
    CHECK(Near(clipped.At(32, 32).r, 25, 4));
    for (const int y : {12, 20, 32, 40}) {
        CHECK(Near(crossing.At(32, y).r, clipped.At(32, y).r, 2));
    }
    b.SetFog(FogDesc{});
}

// Bloom without tone mapping keeps the stock screen blend and the stock 0..1 range.
void TestBloomKeepsStockBlending(UrGLBackend& b) {
    const auto render = [&b](bool bloom, BlendMode blend) {
        ResetPostEffects(b);
        b.SetBloom(bloom, 1.0f, 0.5f); // threshold 1: nothing in this scene blooms
        Begin(b, 128, 128, 128);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetMaterial(Flat(blend));
        QuadDesc q{-10.0f, -10.0f, 10.0f, 10.0f, 2.0f, 0xff808080u};
        DrawQuad(b, q);
        b.EndFrame();
        return Read(b);
    };
    EXPECT_PIXEL(render(false, BlendMode::Translucent), 32, 32, 192, 192, 192, __LINE__);
    EXPECT_PIXEL(render(true, BlendMode::Translucent), 32, 32, 192, 192, 192, __LINE__);

    // Two overbright layers: stock clamps after each draw, so 2 * white * 0.5 is white, not 2x.
    const auto overbright = [&b](bool bloom) {
        ResetPostEffects(b);
        b.SetBloom(bloom, 1.0f, 0.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        const QuadDesc full{-10.0f, -10.0f, 10.0f, 10.0f, 2.0f, kWhite};
        MaterialDesc bright = Flat();
        bright.hasColorMod = true;
        bright.colorModTint = {2.0f, 2.0f, 2.0f, 1.0f};
        b.SetMaterial(bright);
        DrawQuad(b, full);
        QuadDesc dark = full;
        dark.color = 0xff404040u;
        b.SetMaterial(Flat(BlendMode::Modulate));
        DrawQuad(b, dark);
        b.EndFrame();
        return Read(b);
    };
    EXPECT_PIXEL(overbright(false), 32, 32, 128, 128, 128, __LINE__);
    EXPECT_PIXEL(overbright(true), 32, 32, 128, 128, 128, __LINE__);
    ResetPostEffects(b);
}

// A UT99 script can ask for any flash color. Stock's glColor4f stops it at 0 and 1.
void TestScreenFlashLimits(UrGLBackend& b) {
    for (const int toneMap : {0, 3}) {
        ResetPostEffects(b);
        b.SetToneMap(toneMap, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetMaterial(Flat());
        DrawQuad(b, {-10.0f, -10.0f, 10.0f, 10.0f, 2.0f, 0xff646464u});
        b.BeginUiPhase();
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        MaterialDesc flash = Flat(BlendMode::Premultiplied);
        flash.useConstantColor = true;
        flash.useVertexColor = flash.zTest = flash.zWrite = false;
        const auto over = [&](Color4f color) {
            flash.constantColor = color;
            b.SetMaterial(flash);
            DrawQuad(b);
        };
        over({2.0f, -1.0f, 0.25f, 0.5f}); // half of the grey 100 stays
        EXPECT_PIXEL(Read(b), 32, 32, 255, 50, 114, __LINE__);
        over({-1.0f, 0.0f, 0.0f, 0.5f}); // a flash above white would still show here
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 32, 32, 128, 25, 57, __LINE__);
    }
    ResetPostEffects(b);
}

// Bloom works on its own and stays off the HUD, with and without MSAA.
void TestBloomAloneGlows(UrGLBackend& b) {
    for (const int samples : {0, 4}) {
        ResetPostEffects(b);
        b.SetMsaaSamples(samples);
        b.SetBloom(true, 0.5f, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        b.SetMaterial(Flat());
        DrawQuad(b, {-2.0f, -2.0f, -1.0f, 2.0f, 2.0f, kWhite}); // columns 0 to 15
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        DrawQuad(b, {0.5f, -1.0f, 1.0f, 1.0f, 0.0f, kWhite}); // HUD, columns 48 to 63
        b.EndFrame();
        const Image img = Read(b);
        EXPECT_PIXEL(img, 8, 32, 255, 255, 255, __LINE__);
        CHECK(img.At(17, 32).r > 40);
        EXPECT_PIXEL(img, 46, 32, 0, 0, 0, __LINE__);
        EXPECT_PIXEL(img, 56, 32, 255, 255, 255, __LINE__);
    }
    ResetPostEffects(b);
}

// AlphaModulate is premultiplied, so a fully transparent texel adds no PBR highlight.
void TestAlphaModulatePbrHighlight(UrGLBackend& b) {
    ResetPostEffects(b);
    constexpr std::uint64_t kClear = 19721, kNormal = 19722, kOrm = 19723;
    const std::uint8_t clear[4] = {0, 0, 0, 0};
    CHECK(Upload(b, kClear, 1, 1, TexFormat::RGBA8, clear, sizeof(clear)) != 0);
    CHECK(UploadSolid(b, kNormal, 128, 128, 255) != 0);
    CHECK(UploadSolid(b, kOrm, 255, 89, 0) != 0);
    for (const BlendMode blend : {BlendMode::Premultiplied, BlendMode::AlphaModulate}) {
        Begin(b, 64, 64, 64);
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetLighting(true, false, false, 0, false);
        LightDesc l;
        l.enabled = true;
        l.directional = true;
        l.direction = {0.0f, 0.0f, 1.0f};
        l.color = {1.0f, 1.0f, 1.0f};
        b.SetLight(0, l);
        MaterialDesc m = Pbr(kClear, kNormal, kOrm);
        m.blendMode = blend;
        m.specularScale = 4.0f;
        b.SetMaterial(m);
        DrawLit(b, kWhite);
        EXPECT_PIXEL(Read(b), 32, 32, 64, 64, 64, __LINE__);
        b.SetLight(0, LightDesc{});
    }
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetLighting(false, false, false, 0, false);
}

// Saved states keep drawing from the ring slot they were bound to, however often the ring wraps.
void TestDynamicRingKeepsPushedState(UrGLBackend& b) {
    ResetPostEffects(b);
    Begin(b, 0, 0, 0);
    b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
    b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
    b.SetLighting(false, false, false, 0, false);
    b.SetMaterial(Flat());

    const auto quad = [](float x0, float x1, std::uint32_t color) {
        return std::vector<Vertex>{
            MakeVertex(x0, 1.0f, 0.5f, color, 0, 0), MakeVertex(x1, 1.0f, 0.5f, color, 1, 0),
            MakeVertex(x1, -1.0f, 0.5f, color, 1, 1), MakeVertex(x0, -1.0f, 0.5f, color, 0, 1)};
    };
    const std::uint16_t order[6] = {0, 1, 2, 0, 2, 3};
    const auto bind = [&](const std::vector<Vertex>& v) {
        std::int32_t vOff = 0, iOff = 0;
        const GLuint vbo = b.UploadDynamicVertexBuffer(v.data(), v.size() * sizeof(Vertex), &vOff);
        const GLuint ibo = b.UploadDynamicIndexBuffer(order, sizeof(order), 2, &iOff);
        CHECK(vbo != 0 && ibo != 0);
        b.BindVertexStreams(VertexLayout(0, vbo, vOff));
        b.BindIndexBuffer(0, ibo, 2, 0, iOff);
    };
    // Five nested scopes: more than the ring has slots, each followed by enough data to wrap it.
    constexpr int kScopes = 5;
    const std::uint32_t colors[kScopes] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffff00u,
                                           0xffff00ffu};
    std::vector<Vertex> filler;
    const std::vector<Vertex> white = quad(-1.0f, 1.0f, kWhite);
    while (filler.size() * sizeof(Vertex) < 5u * 1024u * 1024u)
        filler.insert(filler.end(), white.begin(), white.end());
    const std::vector<std::uint16_t> fillerIndices(768u * 1024u, 0);
    for (int i = 0; i < kScopes; ++i) {
        const float x0 = -1.0f + 2.0f * static_cast<float>(i) / kScopes;
        bind(quad(x0, x0 + 2.0f / kScopes, colors[i]));
        b.PushState();
        for (int wrap = 0; wrap < 3; ++wrap) {
            std::int32_t off = 0;
            CHECK(b.UploadDynamicVertexBuffer(filler.data(), filler.size() * sizeof(Vertex),
                                              &off) != 0);
            CHECK(b.UploadDynamicIndexBuffer(fillerIndices.data(), fillerIndices.size() * 2, 2,
                                             &off) != 0);
        }
    }
    for (int i = 0; i < kScopes; ++i) {
        b.PopState();
        b.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 3);
    }
    b.EndFrame();
    const Image img = Read(b);
    for (int i = 0; i < kScopes; ++i) {
        const int x = static_cast<int>(64.0f * (static_cast<float>(i) + 0.5f) / kScopes);
        EXPECT_PIXEL(img, x, 32, static_cast<int>((colors[i] >> 16) & 255u),
                     static_cast<int>((colors[i] >> 8) & 255u), static_cast<int>(colors[i] & 255u),
                     __LINE__);
    }
}

// A frame that is only 2D (menus, loading screens) is never tone mapped, so it must blend and
// clamp the way stock does.
void TestToneMappedMenusKeepStockBlending(UrGLBackend& b) {
    for (const int toneMap : {0, 1, 2, 3}) {
        ResetPostEffects(b);
        b.SetToneMap(toneMap, 1.0f);
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        const QuadDesc grey{-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 0xff808080u};
        b.SetMaterial(Flat());
        DrawQuad(b, grey);
        b.SetMaterial(Flat(BlendMode::Translucent));
        DrawQuad(b, grey);
        // Left half: an overbright tile under a 2X modulate stays clamped between the draws.
        MaterialDesc bright = Flat();
        bright.hasColorMod = true;
        bright.colorModTint = {2.0f, 2.0f, 2.0f, 1.0f};
        b.SetMaterial(bright);
        DrawQuad(b, QuadDesc{-1.0f, -1.0f, 0.0f, 1.0f, 0.5f, kWhite});
        b.SetMaterial(Flat(BlendMode::Modulate));
        DrawQuad(b, QuadDesc{-1.0f, -1.0f, 0.0f, 1.0f, 0.5f, 0xff404040u});
        b.EndFrame();
        const Image img = Read(b);
        EXPECT_PIXEL(img, 48, 32, 192, 192, 192, __LINE__);
        EXPECT_PIXEL(img, 16, 32, 128, 128, 128, __LINE__);
    }
    ResetPostEffects(b);
}

std::vector<std::string> g_allLines;
void CaptureAll(const char* line) { g_allLines.emplace_back(line); }
std::size_t CountLines(const char* text) {
    return static_cast<std::size_t>(
        std::count_if(g_allLines.begin(), g_allLines.end(), [text](const std::string& line) {
            return line.find(text) != std::string::npos;
        }));
}

// A fake driver, for what the real one cannot be told to do.
GLint g_fakeMinorVersion = 3;
const char* g_fakeExtension = nullptr;
GLfloat g_fakeMaxAnisotropy = 0.0f;
std::unordered_map<GLuint, GLfloat> g_anisotropy; // by sampler
GLuint g_fakeSampler = 0;                          // on texture unit 0

void* FakeProc(const char* name) {
    static const GLApi fake = [] {
        GLApi api = FakeGL();
        api.GetIntegerv = [](GLenum pname, GLint* out) {
            *out = pname == GL_MAJOR_VERSION ? 4 : pname == GL_MINOR_VERSION ? g_fakeMinorVersion :
                   pname == GL_NUM_EXTENSIONS && g_fakeExtension ? 1 : 0;
        };
        api.GetStringi = [](GLenum, GLuint) {
            return reinterpret_cast<const GLubyte*>(g_fakeExtension);
        };
        api.GetFloatv = [](GLenum, GLfloat* out) { *out = g_fakeMaxAnisotropy; };
        api.SamplerParameterf = [](GLuint sampler, GLenum pname, GLfloat value) {
            if (pname == GL_TEXTURE_MAX_ANISOTROPY) g_anisotropy[sampler] = value;
        };
        api.BindSampler = [](GLuint unit, GLuint sampler) {
            if (unit == 0) g_fakeSampler = sampler;
        };
        return api;
    }();
    return FindGLProc(fake, name);
}

// The FPS summary must survive adapters that flush diagnostics every frame. The handles of a lost
// context are only forgotten: a delete could hit another context, and it is no driver fault.
void TestDiagnosticsLog(UrGLBackend&) {
    setenv("URGL_FPS_LOG", "1", 1);
    for (const bool contextLost : {false, true}) {
        g_allLines.clear();
        {
            UrGLBackend c(&CaptureAll);
            CHECK(c.Init(&FakeProc));
            CHECK(UploadSolid(c, 19725, 10, 20, 30) != 0);
            for (int i = 0; i < 90; ++i) {
                if (i == 65) std::this_thread::sleep_for(std::chrono::milliseconds(130));
                if (i == 70 && !contextLost) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1010));
                }
                c.BeginFrame(64, 64);
                c.EndFrame();
                c.FlushDiagnostics();
            }
            CHECK(CountLines("FPS summary") == 0);
            CHECK(CountLines("FPS slow frame:") >= 1);
            CHECK(CountLines("ending at frame 66") == 1);
            if (!contextLost) CHECK(CountLines("FPS gap:") >= 1);
            gGlDeletes = 0;
            if (contextLost) CHECK(!c.Init(nullptr));
            else c.Shutdown();
            CHECK(CountLines("FPS slow frames:") == 1);
            CHECK(CountLines("FPS summary") == 1);
        }
        CHECK(CountLines("FPS summary") == 1 && CountLines("missing") == 0);
        CHECK((gGlDeletes == 0) == contextLost);
    }
    unsetenv("URGL_FPS_LOG");
}

// Standalone callers that never call ApplyConfig() still get URGL_ANISOTROPY, if the driver has it.
void TestAnisotropyFromEnvironment(UrGLBackend&) {
    setenv("URGL_ANISOTROPY", "4", 1);
    struct Case {
        GLint minorVersion;
        const char* extension;
        GLfloat limit, expected; // 0: not set
    };
    constexpr const char* kExtension = "GL_EXT_texture_filter_anisotropic";
    for (const Case& t : {Case{6, nullptr, 16, 4}, Case{6, nullptr, 2, 2}, Case{6, nullptr, 1, 0},
                          Case{3, kExtension, 16, 4}, Case{3, nullptr, 16, 0}}) {
        g_fakeMinorVersion = t.minorVersion;
        g_fakeExtension = t.extension;
        g_fakeMaxAnisotropy = t.limit;
        g_anisotropy.clear();
        UrGLBackend c(&CaptureLog);
        CHECK(c.Init(&FakeProc));
        Begin(c, 0, 0, 0);
        CHECK(UploadSolid(c, 19731, 10, 20, 30) != 0);
        c.SetMaterial(Textured(19731));
        DrawQuad(c);
        CHECK(g_fakeSampler != 0 && std::is_eq(g_anisotropy[g_fakeSampler] <=> t.expected));
        c.EndFrame();
        c.Shutdown();
    }
    g_fakeMinorVersion = 3;
    g_fakeExtension = nullptr;
    unsetenv("URGL_ANISOTROPY");
}

// Stock UT99 PF_NoSmooth: nearest texels, but still mipmapped in the distance.
void TestNoSmoothKeepsMipmaps(UrGLBackend& b) {
    ResetPostEffects(b);
    std::vector<std::vector<std::uint8_t>> levels;
    for (int size = 64; size > 0; size /= 2) {
        std::vector<std::uint8_t> level;
        for (int i = 0; i < size * size; ++i) {
            const bool top = size == 64;
            level.insert(level.end(), {0, static_cast<std::uint8_t>(top ? 0 : 255),
                                       static_cast<std::uint8_t>(top ? 255 : 0), 255});
        }
        levels.push_back(std::move(level));
    }
    std::uint64_t id = 19741;
    for (const TexClamp u : {TexClamp::Wrap, TexClamp::Clamp}) {
        for (const TexClamp v : {TexClamp::Wrap, TexClamp::Clamp}) {
            TextureUploadDesc desc;
            desc.cacheId = id;
            desc.width = desc.height = 64;
            desc.numMips = static_cast<std::int32_t>(levels.size());
            desc.format = TexFormat::RGBA8;
            desc.uClamp = u;
            desc.vClamp = v;
            for (std::size_t m = 0; m < levels.size(); ++m) {
                desc.mips[0][m].data = levels[m].data();
                desc.mips[0][m].size = levels[m].size();
            }
            CHECK(b.UploadTexture2D(desc) != 0);
            Begin(b, 0, 0, 0);
            b.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
            b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
            MaterialDesc m = Textured(id++);
            m.noSmooth = true;
            b.SetMaterial(m);
            DrawQuad(b, QuadDesc{-1.0f, -1.0f, 0.0f, 1.0f, 0.5f, kWhite, 0.0f, 0.0f, 0.25f, 0.5f});
            DrawQuad(b, QuadDesc{0.5f, 0.5f, 0.75f, 0.75f, 0.5f, kWhite, 0.0f, 0.0f, 1.0f, 1.0f});
            b.EndFrame();
            const Image img = Read(b);
            EXPECT_PIXEL(img, 16, 32, 255, 0, 0, __LINE__);
            EXPECT_PIXEL(img, 52, 12, 0, 255, 0, __LINE__);
        }
    }
}

bool g_failShaderCreation = false;
GLuint (*g_realCreateShader)(GLenum) = nullptr;
GLuint FailingCreateShader(GLenum type) {
    return g_failShaderCreation ? 0 : g_realCreateShader(type);
}

bool g_failUploads = false;
bool g_failExtraMips = false;
GLsizeiptr g_failFrom = 0; // only buffers of this many bytes and up
GLenum g_injectedError = 0;
void (*g_realTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,
                         const void*) = nullptr;
void (*g_realBufferData)(GLenum, GLsizeiptr, const void*, GLenum) = nullptr;
GLenum (*g_realGetError)() = nullptr;
void FailingTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei w, GLsizei h,
                       GLint border, GLenum format, GLenum type, const void* data) {
    if (g_failUploads || (g_failExtraMips && level > 0)) g_injectedError = 0x0505; // GL_OUT_OF_MEMORY
    else g_realTexImage2D(target, level, internalFormat, w, h, border, format, type, data);
}
const char* g_testVendor = nullptr;
bool g_failLayoutBuffer = false;
unsigned g_layoutDraws = 0, g_lineDraws = 0;
unsigned g_meshParticles = 0, g_reflectionMasks = 0, g_twoSidedSkins = 0;
const UrGLBackend* g_warmupProbe = nullptr;
GLuint g_warmupArray = 0; // the scratch vertex array of the warm-up
std::vector<GLuint> g_warmupBuffers; // made after that array
unsigned g_addProjectors = 0, g_modulateProjectors = 0, g_addParticles = 0;
const GLubyte* (*g_realGetString)(GLenum) = nullptr;
const GLubyte* TestGetString(GLenum name) {
    if (g_testVendor && name == GL_VENDOR) return reinterpret_cast<const GLubyte*>(g_testVendor);
    return g_realGetString(name);
}
unsigned g_depthWritingOverlays = 0, g_shadowDraws = 0;
unsigned g_terrainBlends = 0, g_projectedBlends = 0, g_specularBlends = 0;
GLint g_overlayTarget = -1; // none yet, 0 is the window

// --- What a draw sees ------------------------------------------------------------------

// Queries that GLApi does not load.
struct StateQueries {
    GLboolean(URGL_APIENTRY* IsEnabledi)(GLenum, GLuint) = nullptr;
    void(URGL_APIENTRY* GetIntegeri_v)(GLenum, GLuint, GLint*) = nullptr;
    void(URGL_APIENTRY* GetVertexAttribiv)(GLuint, GLenum, GLint*) = nullptr;
    void(URGL_APIENTRY* GetVertexAttribfv)(GLuint, GLenum, GLfloat*) = nullptr;
    void(URGL_APIENTRY* GetVertexAttribPointerv)(GLuint, GLenum, void**) = nullptr;
    void(URGL_APIENTRY* GetAttachmentiv)(GLenum, GLenum, GLenum, GLint*) = nullptr;
    GLboolean(URGL_APIENTRY* IsFramebuffer)(GLuint) = nullptr;
    GLboolean(URGL_APIENTRY* IsVertexArray)(GLuint) = nullptr;
    GLboolean(URGL_APIENTRY* IsBuffer)(GLuint) = nullptr;
    void(URGL_APIENTRY* GetBufferParameteriv)(GLenum, GLenum, GLint*) = nullptr;
    void(URGL_APIENTRY* GetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint*) = nullptr;
};

const StateQueries& Queries() {
    static const StateQueries loaded = [] {
        const auto load = [](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(GetGLProc(name));
            CHECK(function != nullptr);
        };
        StateQueries q;
        load(q.IsEnabledi, "glIsEnabledi");
        load(q.GetIntegeri_v, "glGetIntegeri_v");
        load(q.GetVertexAttribiv, "glGetVertexAttribiv");
        load(q.GetVertexAttribfv, "glGetVertexAttribfv");
        load(q.GetVertexAttribPointerv, "glGetVertexAttribPointerv");
        load(q.GetAttachmentiv, "glGetFramebufferAttachmentParameteriv");
        load(q.IsFramebuffer, "glIsFramebuffer");
        load(q.IsVertexArray, "glIsVertexArray");
        load(q.IsBuffer, "glIsBuffer");
        load(q.GetBufferParameteriv, "glGetBufferParameteriv");
        load(q.GetTexLevelParameteriv, "glGetTexLevelParameteriv");
        return q;
    }();
    return loaded;
}

constexpr GLenum kDrawTarget = 0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */,
                 kCurrentProgram = 0x8B8D /* GL_CURRENT_PROGRAM */;
constexpr GLuint kDrawBuffers = 8; // the fewest that OpenGL 4.3 allows
constexpr unsigned kAllAttachments = (1u << kDrawBuffers) - 1u;

GLint GetInt(GLenum name) {
    GLint values[4]{}; // some names return up to four
    gl.GetIntegerv(name, values);
    return values[0];
}

GLint GetAttribInt(GLuint index, GLenum name) {
    GLint value = 0;
    Queries().GetVertexAttribiv(index, name, &value);
    return value;
}

GLint AttachmentInt(GLenum attachment, GLenum name) {
    GLint value = 0;
    Queries().GetAttachmentiv(GL_DRAW_FRAMEBUFFER, attachment, name, &value);
    return value;
}

// What the draw target is made of: for each attachment the kind of object and its bits.
std::string TargetFormat() {
    if (GetInt(kDrawTarget) == 0) return "window";
    std::string format;
    for (const GLenum attachment : {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                    static_cast<GLenum>(0x8D00) /* GL_DEPTH_ATTACHMENT */,
                                    static_cast<GLenum>(0x8D20) /* GL_STENCIL_ATTACHMENT */}) {
        const GLint type = AttachmentInt(attachment, 0x8CD0 /* ..._OBJECT_TYPE */);
        format += std::to_string(type) + ':';
        if (type == GL_NONE) continue;
        for (GLenum bits = 0x8212; bits <= 0x8217; ++bits) // ..._RED_SIZE to ..._STENCIL_SIZE
            format += std::to_string(AttachmentInt(attachment, bits)) + ' ';
    }
    return format;
}

// Bit i is set while color attachment i blends.
unsigned BlendingAttachments() {
    unsigned bits = 0;
    for (GLuint i = 0; i < kDrawBuffers; ++i) {
        if (Queries().IsEnabledi(GL_BLEND, i)) bits |= 1u << i;
    }
    return bits;
}

// Bit i is set while color attachment i is written. Nothing here masks single channels.
unsigned WrittenAttachments() {
    unsigned bits = 0;
    for (GLuint i = 0; i < kDrawBuffers; ++i) {
        GLint mask[4]{};
        Queries().GetIntegeri_v(0x0C23 /* GL_COLOR_WRITEMASK */, i, mask);
        const int channels = mask[0] + mask[1] + mask[2] + mask[3];
        CHECK(channels == 0 || channels == 4);
        if (channels) bits |= 1u << i;
    }
    return bits;
}

struct BlendFunc {
    const char* name;
    GLenum src, dst, srcAlpha, dstAlpha;
};

// Every blend function of the surface blend modes. Translucent has one of its own in HDR, and
// AlphaModulate shares one with Premultiplied.
constexpr BlendFunc kBlendFuncs[] = {
    {"alpha", GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    {"modulate", GL_DST_COLOR, GL_SRC_COLOR, GL_DST_ALPHA, GL_SRC_ALPHA},
    {"premultiplied", GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    {"translucent", GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    {"translucent HDR", GL_ONE, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    {"darken", GL_ZERO, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE},
    {"brighten", GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE},
    {"additive", GL_ONE, GL_ONE, GL_ZERO, GL_ONE}};

std::string BlendFuncName() {
    const auto src = GetInt(0x80C9 /* GL_BLEND_SRC_RGB */);
    const auto dst = GetInt(0x80C8 /* GL_BLEND_DST_RGB */);
    const auto srcAlpha = GetInt(0x80CB /* GL_BLEND_SRC_ALPHA */);
    const auto dstAlpha = GetInt(0x80CA /* GL_BLEND_DST_ALPHA */);
    const bool adds = GetInt(0x8009 /* GL_BLEND_EQUATION_RGB */) == GL_FUNC_ADD &&
                      GetInt(0x883D /* GL_BLEND_EQUATION_ALPHA */) == GL_FUNC_ADD;
    for (const BlendFunc& f : kBlendFuncs) {
        if (adds && src == GLint(f.src) && dst == GLint(f.dst) && srcAlpha == GLint(f.srcAlpha) &&
            dstAlpha == GLint(f.dstAlpha))
            return f.name;
    }
    char text[80];
    std::snprintf(text, sizeof(text), "blend %x %x %x %x%s", src, dst, srcAlpha, dstAlpha,
                  adds ? "" : ", not added");
    return text;
}

// The name of a program for surfaces, or nothing for any other program.
std::string SurfaceProgram(const UrGLBackend& b, GLint program) {
    for (const bool mixing : {false, true}) {
        const std::pair<const char*, GLuint> programs[] = {
            {"stock", b.ShaderHandle(mixing)},
            {"soft", b.SoftShaderHandle(mixing)},
            {"PBR", b.PbrShaderHandle(mixing)},
            {"stock reflection", b.StockSsrShaderHandle(mixing)},
            {"PBR reflection", b.PbrSsrShaderHandle(mixing)}};
        for (const auto& [name, handle] : programs) {
            if (handle && handle == static_cast<GLuint>(program))
                return std::string(name) + (mixing ? " mixing" : "");
        }
    }
    return {};
}

// The enabled vertex attributes as "name format@offset/stride" and a letter for the buffer.
std::string VertexAttributes() {
    static constexpr const char* kNames[] = {"P", "N", "D", "S", "T0", "T1"};
    std::string text;
    std::vector<GLint> buffers;
    for (GLuint i = 0; i < 16; ++i) {
        if (!GetAttribInt(i, 0x8622 /* GL_VERTEX_ATTRIB_ARRAY_ENABLED */)) continue;
        const GLint size = GetAttribInt(i, 0x8623 /* GL_VERTEX_ATTRIB_ARRAY_SIZE */);
        const GLint type = GetAttribInt(i, 0x8625 /* GL_VERTEX_ATTRIB_ARRAY_TYPE */);
        const GLint buffer = GetAttribInt(i, 0x889F /* GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING */);
        const bool normalized = GetAttribInt(i, 0x886A /* GL_VERTEX_ATTRIB_ARRAY_NORMALIZED */);
        std::string format = "?";
        if (type == GL_FLOAT && !normalized) format = std::to_string(size) + "f";
        if (type == GL_UNSIGNED_BYTE && normalized && size == 4) format = "rgba";
        if (type == GL_UNSIGNED_BYTE && normalized && size == GLint(GL_BGRA)) format = "bgra";
        void* offset = nullptr;
        Queries().GetVertexAttribPointerv(i, 0x8645 /* GL_VERTEX_ATTRIB_ARRAY_POINTER */, &offset);
        auto owner = std::find(buffers.begin(), buffers.end(), buffer);
        if (owner == buffers.end()) owner = buffers.insert(owner, buffer);
        if (!text.empty()) text += ' ';
        text += i < std::size(kNames) ? std::string(kNames[i]) : 'A' + std::to_string(i);
        text += ' ' + format + '@' + std::to_string(reinterpret_cast<std::uintptr_t>(offset)) + '/' +
                std::to_string(GetAttribInt(i, 0x8624 /* GL_VERTEX_ATTRIB_ARRAY_STRIDE */));
        text += static_cast<char>('a' + (owner - buffers.begin()));
    }
    return text;
}

// Whether the buffers of the enabled attributes hold that many vertices.
bool ArraysHold(GLint vertices) {
    constexpr GLenum spare = 0x8F36 /* GL_COPY_READ_BUFFER */; // the renderer never uses it
    bool enough = true;
    for (GLuint i = 0; i < 16; ++i) {
        if (!GetAttribInt(i, 0x8622 /* GL_VERTEX_ATTRIB_ARRAY_ENABLED */)) continue;
        const GLint size = GetAttribInt(i, 0x8623 /* GL_VERTEX_ATTRIB_ARRAY_SIZE */);
        const GLint type = GetAttribInt(i, 0x8625 /* GL_VERTEX_ATTRIB_ARRAY_TYPE */);
        const GLint stride = GetAttribInt(i, 0x8624 /* GL_VERTEX_ATTRIB_ARRAY_STRIDE */);
        void* offset = nullptr;
        Queries().GetVertexAttribPointerv(i, 0x8645 /* GL_VERTEX_ATTRIB_ARRAY_POINTER */, &offset);
        const auto end = static_cast<GLint>(reinterpret_cast<std::uintptr_t>(offset)) +
                         (vertices - 1) * stride + (type == GL_FLOAT ? 4 * size : 4);
        gl.BindBuffer(spare, static_cast<GLuint>(
                                 GetAttribInt(i, 0x889F /* ..._ARRAY_BUFFER_BINDING */)));
        GLint held = 0;
        Queries().GetBufferParameteriv(spare, 0x8764 /* GL_BUFFER_SIZE */, &held);
        enough = enough && end <= held;
    }
    gl.BindBuffer(spare, 0);
    return enough;
}

// Lines bring all of their modes. The usual ones stay out of the text, except for depth writes.
std::string LineKind(const UrGLBackend& b) {
    std::string kind = "lines";
    if (GetInt(0x0B72 /* GL_DEPTH_WRITEMASK */)) kind += ", depth writes";
    if (!GetInt(GL_DEPTH_TEST) || GetInt(0x0B74 /* GL_DEPTH_FUNC */) != GL_LEQUAL)
        kind += ", odd depth test";
    if (GetInt(GL_CULL_FACE)) kind += ", culled";
    if (SurfaceProgram(b, GetInt(kCurrentProgram)) == "soft") {
        const GLint active = GetInt(0x84E0 /* GL_ACTIVE_TEXTURE */);
        gl.ActiveTexture(GL_TEXTURE0 + kSoftDepthTexUnit);
        GLint format = 0;
        Queries().GetTexLevelParameteriv(GL_TEXTURE_2D, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */,
                                         &format);
        if (format != GL_DEPTH24_STENCIL8 || GetInt(0x8919 /* GL_SAMPLER_BINDING */))
            kind += ", no scene depth to read";
        gl.ActiveTexture(static_cast<GLenum>(active));
    }
    return kind;
}

// --- The draws of the shader warm-up ---------------------------------------------------

struct WarmupLayout {
    const char* name;
    const char* attributes;
};

// The vertex layouts of the game that the warm-up covers.
constexpr WarmupLayout kWarmupLayouts[] = {
    {"terrain", "P 3f@0/36a N 3f@12/36a D bgra@24/36a T0 2f@28/36a"},
    {"water", "P 3f@0/36a N 3f@12/36a D rgba@24/36a T0 2f@28/36a"},
    {"lava", "P 3f@0/44a N 3f@12/44a D bgra@24/44a T0 2f@28/44a T1 2f@36/44a"},
    {"lightmapped BSP", "P 3f@0/40a N 3f@12/40a T0 2f@24/40a T1 2f@32/40a"},
    {"skin", "P 3f@0/32a N 3f@12/32a T0 2f@24/32a"},
    {"dynamic", "P 3f@0/32a D rgba@12/32a T0 2f@16/32a T1 2f@24/32a"},
    {"projected", "P 3f@0/28a D rgba@12/28a T0 3f@16/28a"},
    {"sprite", "P 3f@0/24a D rgba@12/24a T0 2f@16/24a"},
    {"projector", "P 3f@0/36a D rgba@12/36a T0 3f@16/36a T1 2f@28/36a"},
    {"mesh", "P 3f@0/24a N 3f@12/24a T0 2f@0/8b"},
    {"mesh, second UV", "P 3f@0/24a N 3f@12/24a T0 2f@0/8b T1 2f@0/8c"},
    {"lit mesh", "P 3f@0/24a N 3f@12/24a S bgra@0/4b T0 2f@0/8c"},
    {"lit mesh, second UV", "P 3f@0/24a N 3f@12/24a S bgra@0/4b T0 2f@0/8c T1 2f@0/8d"},
    {"colored mesh", "P 3f@0/24a N 3f@12/24a D bgra@0/4b S bgra@0/4c T0 2f@0/8d"},
    {"colored mesh, second UV",
     "P 3f@0/24a N 3f@12/24a D bgra@0/4b S bgra@0/4c T0 2f@0/8d T1 2f@0/8e"}};

// One draw as text. blends and writes have bit i set for color attachment i.
std::string WarmupDrawText(GLint colorBits, const std::string& program, const std::string& layout,
                           const std::string& pass, unsigned blends, unsigned writes,
                           const std::string& kind) {
    char attachments[48];
    std::snprintf(attachments, sizeof(attachments), ", blends %02x, writes %02x, ", blends, writes);
    return std::to_string(colorBits) + " bits, " + program + ", " + layout + ", " + pass +
           attachments + kind;
}

struct WarmupDraw {
    GLint target;
    std::string text;
    std::string format; // of the target
};
std::vector<WarmupDraw> g_warmupDraws;
bool g_strayBlending = false; // turn blending on for every attachment after each masked draw
using DrawCounts = std::map<std::string, unsigned>;

// The draw that the current state would make.
std::string CurrentDraw(const UrGLBackend& b, const std::string& layout,
                        const std::string& kind) {
    std::string program = SurfaceProgram(b, GetInt(kCurrentProgram));
    if (program.empty()) program = "another program";
    const unsigned blends = BlendingAttachments();
    // TryDisplay() asks for a window with 8 bits.
    const GLint colorBits =
        GetInt(kDrawTarget) == 0
            ? 8
            : AttachmentInt(GL_COLOR_ATTACHMENT0, 0x8212 /* GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE */);
    return WarmupDrawText(colorBits, program, layout, blends ? BlendFuncName() : "opaque", blends,
                          WrittenAttachments(), kind);
}

// Anything that a warm-up draw should not do becomes part of its text, so that it matches none
// of the expected ones.
void RecordWarmupDraw(const std::string& kind, GLsizei vertices) {
    const std::string attributes = VertexAttributes();
    std::string layout = "[" + attributes + "]";
    for (const WarmupLayout& known : kWarmupLayouts) {
        if (attributes == known.attributes) layout = known.name;
    }
    GLint box[4]{};
    gl.GetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
    const bool clipped = GetInt(GL_SCISSOR_TEST) && box[2] == 0 && box[3] == 0;
    g_warmupDraws.push_back(
        {GetInt(kDrawTarget),
         CurrentDraw(*g_warmupProbe, layout, kind) + (clipped ? "" : ", visible") +
             (ArraysHold(vertices) ? "" : ", past the end of a buffer"),
         TargetFormat()});
}

// The recorded draws with the names of their targets.
DrawCounts WarmupDraws(GLint scene, GLint ldr) {
    DrawCounts draws;
    for (const WarmupDraw& draw : g_warmupDraws) {
        const char* const where = draw.target == scene ? "scene, "
                                  : draw.target == ldr ? "LDR, "
                                                       : "lost, ";
        ++draws[where + draw.text];
    }
    return draws;
}

// What the warm-up has to draw, worked out from its design. Every program draws every layout once
// opaque, once with the scene colors masked off and once per blend function. The stock and PBR
// programs repeat all of these draws on an RGBA8 target like those of in-game
// screens: the HUD target, or a scratch one. The draws with depth, culling or stencil modes of
// their own follow. There are PBR programs only with a texture pack.
DrawCounts ExpectedWarmup(bool ssr, bool hdr, bool pack, bool soft) {
    DrawCounts draws;
    const auto add = [&](bool ldr, const std::string& program, const char* layout,
                         const char* pass, const char* kind = "indexed") {
        const bool masked = std::strcmp(pass, "masked") == 0;
        const bool blended = !masked && std::strcmp(pass, "opaque") != 0;
        // Attachment 1 takes the reflection data. It never blends, and only the reflection
        // programs write to it.
        const unsigned blends = !blended ? 0u : ssr ? 1u : kAllAttachments;
        unsigned writes = kAllAttachments;
        if (masked) writes &= ~1u;
        if (ssr && program.find("reflection") == std::string::npos) writes &= ~2u;
        ++draws[(ldr ? "LDR, " : "scene, ") +
                WarmupDrawText(hdr && !ldr ? 16 : 8, program, layout, blended ? pass : "opaque",
                               blends, writes, kind)];
    };
    for (const WarmupLayout& layout : kWarmupLayouts) {
        for (const bool mixing : {false, true}) {
            for (const char* name : {"stock", "soft", "PBR", "stock reflection", "PBR reflection"}) {
                const bool reflection = std::strstr(name, "reflection") != nullptr;
                if (reflection && !ssr) continue;
                if (std::strstr(name, "PBR") && !pack) continue;
                if (std::strcmp(name, "soft") == 0 && !soft) continue;
                const std::string program = std::string(name) + (mixing ? " mixing" : "");
                add(false, program, layout.name, "opaque");
                add(false, program, layout.name, "masked");
                for (const BlendFunc& f : kBlendFuncs) add(false, program, layout.name, f.name);
                if (reflection || std::strcmp(name, "soft") == 0) continue;
                add(true, program, layout.name, "opaque");
                add(true, program, layout.name, "masked");
                for (const BlendFunc& f : kBlendFuncs) add(true, program, layout.name, f.name);
            }
        }
    }
    add(false, "stock mixing", "projector", "additive");
    add(false, "stock", "projector", "modulate");
    if (soft) { // particles
        add(false, "soft", "sprite", "additive");
        add(false, "soft", "mesh", "additive");
    }
    for (const char* receiver : {"terrain", "projected", "lit mesh"}) { // shadows on the world
        add(false, "stock", receiver, "modulate");
    }
    add(false, "stock", "skin", "alpha"); // two-sided skin
    add(true, "stock mixing", "sprite", "alpha", "arrays"); // overlay
    add(true, "stock", "skin", "alpha");                    // skinned shadow
    if (ssr) add(false, "stock reflection", "sprite", "masked", "arrays"); // stencil pass
    // Lines of the HUD, which has a target of its own with these effects, and sparks in the scene.
    // Sparks can be opaque or have any blend function, and then either program may draw them.
    add(ssr || hdr, "stock", "sprite", "opaque", "lines, depth writes");
    add(false, "stock", "sprite", "opaque", "lines");
    for (const BlendFunc& f : kBlendFuncs) {
        add(false, "stock", "sprite", f.name, "lines");
        if (soft) add(false, "soft", "sprite", f.name, "lines");
    }
    return draws;
}

bool SameDraws(const DrawCounts& drawn, const DrawCounts& expected) {
    int shown = 0;
    const auto report = [&shown](const std::string& draw, unsigned got, unsigned wanted) {
        if (++shown <= 8)
            std::fprintf(stderr, "drawn %u times instead of %u: %s\n", got, wanted, draw.c_str());
    };
    for (const auto& [draw, wanted] : expected) {
        const auto found = drawn.find(draw);
        const unsigned got = found == drawn.end() ? 0u : found->second;
        if (got != wanted) report(draw, got, wanted);
    }
    for (const auto& [draw, got] : drawn) {
        if (expected.find(draw) == expected.end()) report(draw, got, 0);
    }
    if (shown > 8) std::fprintf(stderr, "and %d more differences\n", shown - 8);
    return drawn == expected;
}

// In place of a warm-up draw. OpenGL lets a draw change the current value of each attribute that it
// reads from an array.
bool g_spoilAttributes = false;
void SpoilAttributes() {
    for (GLuint i = 1; i < kMaxVertexAttribs; ++i) {
        if (GetAttribInt(i, 0x8622 /* GL_VERTEX_ATTRIB_ARRAY_ENABLED */))
            gl.VertexAttrib4f(i, 0.5f, 0.25f, 0.125f, 0.75f);
    }
}

// Called before every draw that is not part of the warm-up, with its mode and vertex count.
std::function<void(GLenum, GLsizei)> g_watchDraw;
std::function<void()> g_onVertexArray; // called before a vertex array is made

// The warm-up draws from a scratch vertex array, and nothing else does.
bool IsWarmupDraw() {
    return g_warmupProbe && g_warmupArray &&
           GetInt(0x85B5 /* GL_VERTEX_ARRAY_BINDING */) == static_cast<GLint>(g_warmupArray);
}

void InspectWarmupDraw(bool indexed) {
    using GetAttrib = void (URGL_APIENTRY*)(GLuint, GLenum, GLint*);
    const auto get = reinterpret_cast<GetAttrib>(GetGLProc("glGetVertexAttribiv"));
    const auto attr = [&](VertexAttribFunc f, GLenum field) {
        GLint value = 0;
        if (get) get(static_cast<GLuint>(f), field, &value);
        return value;
    };
    constexpr GLenum enabled = 0x8622, size = 0x8623, stride = 0x8624;
    using F = VertexAttribFunc;
    if (!attr(F::TexCoord0, enabled)) return;
    const auto bytes = attr(F::Position, stride);
    const bool diffuse = attr(F::Diffuse, enabled) != 0;
    const bool normal = attr(F::Normal, enabled) != 0;
    const bool uv1 = attr(F::TexCoord1, enabled) != 0;
    const auto uvSize = attr(F::TexCoord0, size);
    const bool sprite = bytes == 24 && diffuse && !normal && uvSize == 2 && !uv1;
    const bool skin = bytes == 32 && !diffuse && normal && uvSize == 2 && !uv1;
    const bool projector = bytes == 36 && diffuse && !normal && uvSize == 3 && uv1 &&
                           attr(F::TexCoord1, size) == 2;
    const bool terrain = bytes == 36 && diffuse && normal && uvSize == 2 && !uv1;
    const bool mesh = bytes == 24 && !diffuse && normal && !uv1 && uvSize == 2 &&
                      attr(F::TexCoord0, stride) == 8;
    const bool projected = bytes == 28 && diffuse && !normal && uvSize == 3 && !uv1;
    if (!sprite && !skin && !projector && !terrain && !mesh && !projected) return;

    const auto state = [](GLenum param) {
        GLint value = 0;
        gl.GetIntegerv(param, &value);
        return value;
    };
    const auto program = static_cast<GLuint>(state(0x8B8D /* GL_CURRENT_PROGRAM */));
    const auto clipped = [&] {
        GLint box[4]{};
        gl.GetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
        return state(GL_SCISSOR_TEST) && box[2] == 0 && box[3] == 0;
    };
    if (!state(GL_BLEND)) {
        if (!indexed && sprite && program && program == g_warmupProbe->StockSsrShaderHandle() &&
            state(GL_STENCIL_TEST) && clipped()) {
            using Query = void (URGL_APIENTRY*)(GLenum, GLuint, GLint*);
            const auto query = reinterpret_cast<Query>(GetGLProc("glGetIntegeri_v"));
            CHECK(query != nullptr);
            GLint scene[4]{}, reflections[4]{};
            query(0x0C23 /* GL_COLOR_WRITEMASK */, 0, scene);
            query(0x0C23, 1, reflections);
            for (int i = 0; i < 4; ++i) CHECK(!scene[i] && reflections[i]);
            CHECK(!state(GL_CULL_FACE) && state(GL_DEPTH_TEST) && state(0x0B72));
            CHECK(state(0x0B74 /* GL_DEPTH_FUNC */) == GL_ALWAYS);
            CHECK(state(0x0B92 /* GL_STENCIL_FUNC */) == GL_NOTEQUAL);
            CHECK(state(0x0B97 /* GL_STENCIL_REF */) == 1 && state(0x0B93) == 1);
            CHECK(state(0x0B98 /* GL_STENCIL_WRITEMASK */) == 0);
            CHECK(state(0x0B96 /* GL_STENCIL_PASS_DEPTH_PASS */) == GL_INCR_WRAP);
            ++g_reflectionMasks;
        }
        return;
    }
    const auto src = state(0x80C9 /* GL_BLEND_SRC_RGB */);
    const auto dst = state(0x80C8 /* GL_BLEND_DST_RGB */);
    const auto srcAlpha = state(0x80CB /* GL_BLEND_SRC_ALPHA */);
    const auto dstAlpha = state(0x80CA /* GL_BLEND_DST_ALPHA */);
    const bool additive = src == GL_ONE && dst == GL_ONE && srcAlpha == GL_ZERO && dstAlpha == GL_ONE;
    if (projector && indexed) {
        if (additive && program == g_warmupProbe->ShaderHandle(true)) ++g_addProjectors;
        if (program == g_warmupProbe->ShaderHandle() && src == GL_DST_COLOR &&
            dst == GL_SRC_COLOR && srcAlpha == GL_DST_ALPHA && dstAlpha == GL_SRC_ALPHA)
            ++g_modulateProjectors;
        return;
    }
    if (!state(GL_DEPTH_TEST)) return;
    const bool writesDepth = state(0x0B72 /* GL_DEPTH_WRITEMASK */) != 0;
    const bool cull = state(GL_CULL_FACE) != 0;
    if (indexed && cull && !writesDepth && state(0x0B45 /* GL_CULL_FACE_MODE */) == GL_BACK) {
        if (program && program == g_warmupProbe->ShaderHandle() && src == GL_DST_COLOR &&
            dst == GL_SRC_COLOR && srcAlpha == GL_DST_ALPHA && dstAlpha == GL_SRC_ALPHA) {
            const bool offset = state(GL_POLYGON_OFFSET_FILL) != 0;
            if (terrain && !offset) ++g_terrainBlends;
            if (projected && offset) ++g_projectedBlends;
            if (mesh && !offset && attr(F::Specular, enabled) && attr(F::Specular, stride) == 4)
                ++g_specularBlends;
        }
    }
    if (indexed && mesh && !attr(F::Specular, enabled) && additive && cull && !writesDepth &&
        program && program == g_warmupProbe->SoftShaderHandle() && clipped()) {
        CHECK(state(0x0B45) == GL_BACK && state(0x0B74) == GL_LEQUAL);
        CHECK(!state(GL_POLYGON_OFFSET_FILL) && !state(GL_STENCIL_TEST));
        CHECK(state(0x84E0 /* GL_ACTIVE_TEXTURE */) == GLint(GL_TEXTURE0 + kSoftDepthTexUnit));
        CHECK(state(0x8919 /* GL_SAMPLER_BINDING */) == 0);
        CHECK(state(GL_TEXTURE_BINDING_2D) != 0);
        using Query = void (URGL_APIENTRY*)(GLenum, GLint, GLenum, GLint*);
        const auto query = reinterpret_cast<Query>(GetGLProc("glGetTexLevelParameteriv"));
        CHECK(query != nullptr);
        GLint format = 0;
        query(GL_TEXTURE_2D, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &format);
        CHECK(format == GL_DEPTH24_STENCIL8);
        ++g_meshParticles;
    }
    // Draws without modes of their own keep the depth function of the first surface.
    if (indexed && sprite && additive && !cull && !writesDepth && program &&
        program == g_warmupProbe->SoftShaderHandle() && clipped() &&
        state(0x0B74 /* GL_DEPTH_FUNC */) == GL_LEQUAL)
        ++g_addParticles;
    const auto target = state(0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */);
    if (src != GL_SRC_ALPHA || dst != GL_ONE_MINUS_SRC_ALPHA ||
        srcAlpha != GL_ONE || dstAlpha != GL_ONE_MINUS_SRC_ALPHA) return;
    if (!indexed && sprite && writesDepth && !cull && program == g_warmupProbe->ShaderHandle(true)) {
        g_overlayTarget = target;
        ++g_depthWritingOverlays;
    }
    if (indexed && skin && cull && !writesDepth && program == g_warmupProbe->ShaderHandle() &&
        target == g_overlayTarget && state(0x0B45 /* GL_CULL_FACE_MODE */) == GL_FRONT)
        ++g_shadowDraws;
    if (indexed && skin && !cull && !writesDepth && program == g_warmupProbe->ShaderHandle() &&
        target != g_overlayTarget && clipped() && state(GL_DEPTH_TEST) &&
        state(0x0B74 /* GL_DEPTH_FUNC */) == GL_LEQUAL)
        ++g_twoSidedSkins;
}
void (*g_realDrawArrays)(GLenum, GLint, GLsizei) = nullptr;
bool g_checkSsrWarmup = false;
unsigned g_ssrWarmupDraws = 0;
void CountOverlayDraws(GLenum mode, GLint first, GLsizei count) {
    const bool warmup = IsWarmupDraw();
    if (!warmup && g_watchDraw) g_watchDraw(mode, count);
    if (mode == GL_LINES) ++g_lineDraws;
    if (g_checkSsrWarmup) {
        GLint enabled = 0, box[4]{};
        gl.GetIntegerv(GL_SCISSOR_TEST, &enabled);
        gl.GetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
        CHECK(mode == GL_TRIANGLES && count == 3);
        CHECK(enabled && box[2] == 0 && box[3] == 0);
        ++g_ssrWarmupDraws;
    }
    if (warmup) {
        const bool triangle = mode == GL_TRIANGLES && first == 0 && count == 3;
        const bool line = mode == GL_LINES && first == 0 && count == 2;
        RecordWarmupDraw(triangle ? "arrays" : line ? LineKind(*g_warmupProbe) : "odd arrays", count);
        if (triangle) InspectWarmupDraw(false);
    }
    if (warmup && g_spoilAttributes) SpoilAttributes();
    else g_realDrawArrays(mode, first, count);
}
void (*g_realDrawBase)(GLenum, GLsizei, GLenum, const void*, GLint) = nullptr;
void CountLayoutDraws(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint base) {
    const bool warmup = IsWarmupDraw();
    if (!warmup && g_watchDraw) g_watchDraw(mode, count);
    if (count == 3) ++g_layoutDraws;
    if (warmup) {
        const bool triangle = mode == GL_TRIANGLES && type == GL_UNSIGNED_SHORT && count == 3;
        RecordWarmupDraw(triangle && !indices && !base ? "indexed" : "odd indexed", count);
        if (triangle) InspectWarmupDraw(true);
    }
    if (warmup && g_spoilAttributes) SpoilAttributes();
    else g_realDrawBase(mode, count, type, indices, base);
    if (warmup && g_strayBlending && !(WrittenAttachments() & 1u)) gl.Enable(GL_BLEND);
}
void (*g_realDrawElements)(GLenum, GLsizei, GLenum, const void*) = nullptr;
void WatchDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    if (IsWarmupDraw()) RecordWarmupDraw("odd elements", count);
    else if (g_watchDraw) g_watchDraw(mode, count);
    g_realDrawElements(mode, count, type, indices);
}
void (*g_realGenVertexArrays)(GLsizei, GLuint*) = nullptr;
void WatchGenVertexArrays(GLsizei count, GLuint* arrays) {
    if (g_onVertexArray) g_onVertexArray();
    g_realGenVertexArrays(count, arrays);
    if (g_warmupProbe && !g_warmupArray) g_warmupArray = arrays[0];
}
void (*g_realGenBuffers)(GLsizei, GLuint*) = nullptr;
void WatchGenBuffers(GLsizei count, GLuint* buffers) {
    g_realGenBuffers(count, buffers);
    if (g_warmupProbe && g_warmupArray)
        g_warmupBuffers.insert(g_warmupBuffers.end(), buffers, buffers + count);
}
int g_ringAllocations = 0;
void FailingBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    if (target == GL_ARRAY_BUFFER && usage == GL_DYNAMIC_DRAW && !data) ++g_ringAllocations;
    if (g_failLayoutBuffer && target == GL_ARRAY_BUFFER && usage == GL_STATIC_DRAW) {
        g_injectedError = 0x0505;
        return;
    }
    if (g_failUploads && size >= g_failFrom) g_injectedError = 0x0505;
    else g_realBufferData(target, size, data, usage);
}
GLenum InjectedGetError() {
    const GLenum injected = g_injectedError;
    g_injectedError = 0;
    return injected ? injected : g_realGetError();
}
bool g_failStreamStorage = false;
bool g_failStreamUpdate = false;
bool g_failStagingMap = false;
bool g_failBufferStorage = false, g_failPersistentOnly = false;
decltype(gl.BufferStorage) g_realBufferStorage = nullptr;
void TestBufferStorage(GLenum target, GLsizeiptr size, const void* data, GLbitfield flags) {
    if (g_failBufferStorage && target == GL_PIXEL_UNPACK_BUFFER) {
        g_injectedError = 0x0505;
        return;
    }
    g_realBufferStorage(target, size, data, flags);
}
bool g_failStreamFence = false;
bool g_holdUploadFences = false;
unsigned g_failUploadPollAt = 0;
unsigned g_uploadFences = 0;
decltype(gl.ClientWaitSync) g_realClientWait = nullptr;
GLenum TestClientWait(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    if (g_holdUploadFences) {
        CHECK(timeout == 0);
        if (g_failUploadPollAt && !--g_failUploadPollAt) return GL_WAIT_FAILED;
        return GL_TIMEOUT_EXPIRED;
    }
    return g_realClientWait(sync, flags, timeout);
}

unsigned g_streamAllocations = 0;
unsigned g_realPersistentStagingMaps = 0;
unsigned g_realTransientStagingMaps = 0;
std::size_t g_streamBytes = 0;
decltype(GLApi::MapBufferRange) g_realMapBufferRange = nullptr;
decltype(GLApi::FenceSync) g_realFenceSync = nullptr;
decltype(GLApi::TexStorage2D) g_realTexStorage2D = nullptr;
decltype(GLApi::TexSubImage2D) g_realTexSubImage2D = nullptr;
decltype(GLApi::CompressedTexSubImage2D) g_realCompressedTexSubImage2D = nullptr;

void TestTexStorage2D(GLenum target, GLsizei levels, GLenum format, GLsizei w, GLsizei h) {
    ++g_streamAllocations;
    if (g_failStreamStorage) g_injectedError = 0x0505;
    else g_realTexStorage2D(target, levels, format, w, h);
}
void TestTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                       GLenum format, GLenum type, const void* data) {
    if (format == GL_BGRA && type == GL_UNSIGNED_BYTE)
        g_streamBytes += static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4;
    if (g_failStreamUpdate) g_injectedError = 0x0505;
    else g_realTexSubImage2D(target, level, x, y, w, h, format, type, data);
}
void TestCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w,
                                 GLsizei h, GLenum format, GLsizei size, const void* data) {
    g_streamBytes += static_cast<std::size_t>(size);
    g_realCompressedTexSubImage2D(target, level, x, y, w, h, format, size, data);
}

void* TestMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    if (target == GL_PIXEL_UNPACK_BUFFER) {
        if (access & GL_MAP_PERSISTENT_BIT) ++g_realPersistentStagingMaps;
        else ++g_realTransientStagingMaps;
        if (g_failStagingMap || (g_failPersistentOnly && (access & GL_MAP_PERSISTENT_BIT))) {
            g_injectedError = 0x0505;
            return nullptr;
        }
    }
    return g_realMapBufferRange(target, offset, length, access);
}

GLsync TestFenceSync(GLenum condition, GLbitfield flags) {
    ++g_uploadFences;
    if (g_failStreamFence) {
        g_injectedError = 0x0505;
        return nullptr;
    }
    return g_realFenceSync(condition, flags);
}

void* FaultyProc(const char* name) {
    void* const real = GetGLProc(name);
    if (real && std::strcmp(name, "glBufferStorage") == 0) {
        g_realBufferStorage = reinterpret_cast<decltype(g_realBufferStorage)>(real);
        return reinterpret_cast<void*>(&TestBufferStorage);
    }
    if (std::strcmp(name, "glGetString") == 0) {
        g_realGetString = reinterpret_cast<decltype(g_realGetString)>(real);
        return reinterpret_cast<void*>(&TestGetString);
    }
    if (std::strcmp(name, "glDrawArrays") == 0) {
        g_realDrawArrays = reinterpret_cast<decltype(g_realDrawArrays)>(real);
        return reinterpret_cast<void*>(&CountOverlayDraws);
    }
    if (std::strcmp(name, "glDrawElementsBaseVertex") == 0) {
        g_realDrawBase = reinterpret_cast<decltype(g_realDrawBase)>(real);
        return reinterpret_cast<void*>(&CountLayoutDraws);
    }
    if (std::strcmp(name, "glDrawElements") == 0) {
        g_realDrawElements = reinterpret_cast<decltype(g_realDrawElements)>(real);
        return reinterpret_cast<void*>(&WatchDrawElements);
    }
    if (std::strcmp(name, "glGenVertexArrays") == 0) {
        g_realGenVertexArrays = reinterpret_cast<decltype(g_realGenVertexArrays)>(real);
        return reinterpret_cast<void*>(&WatchGenVertexArrays);
    }
    if (std::strcmp(name, "glGenBuffers") == 0) {
        g_realGenBuffers = reinterpret_cast<decltype(g_realGenBuffers)>(real);
        return reinterpret_cast<void*>(&WatchGenBuffers);
    }
    if (std::strcmp(name, "glCreateShader") == 0) {
        g_realCreateShader = reinterpret_cast<decltype(g_realCreateShader)>(real);
        return reinterpret_cast<void*>(&FailingCreateShader);
    }
    if (std::strcmp(name, "glTexImage2D") == 0) {
        g_realTexImage2D = reinterpret_cast<decltype(g_realTexImage2D)>(real);
        return reinterpret_cast<void*>(&FailingTexImage2D);
    }
    if (std::strcmp(name, "glBufferData") == 0) {
        g_realBufferData = reinterpret_cast<decltype(g_realBufferData)>(real);
        return reinterpret_cast<void*>(&FailingBufferData);
    }
    if (std::strcmp(name, "glMapBufferRange") == 0) {
        g_realMapBufferRange = reinterpret_cast<decltype(g_realMapBufferRange)>(real);
        return reinterpret_cast<void*>(&TestMapBufferRange);
    }
    if (std::strcmp(name, "glClientWaitSync") == 0) {
        g_realClientWait = reinterpret_cast<decltype(g_realClientWait)>(real);
        return reinterpret_cast<void*>(&TestClientWait);
    }
    if (std::strcmp(name, "glFenceSync") == 0) {
        g_realFenceSync = reinterpret_cast<decltype(g_realFenceSync)>(real);
        return reinterpret_cast<void*>(&TestFenceSync);
    }
    if (std::strcmp(name, "glTexStorage2D") == 0) {
        g_realTexStorage2D = reinterpret_cast<decltype(g_realTexStorage2D)>(real);
        return reinterpret_cast<void*>(&TestTexStorage2D);
    }
    if (std::strcmp(name, "glTexSubImage2D") == 0) {
        g_realTexSubImage2D = reinterpret_cast<decltype(g_realTexSubImage2D)>(real);
        return reinterpret_cast<void*>(&TestTexSubImage2D);
    }
    if (std::strcmp(name, "glCompressedTexSubImage2D") == 0) {
        g_realCompressedTexSubImage2D =
            reinterpret_cast<decltype(g_realCompressedTexSubImage2D)>(real);
        return reinterpret_cast<void*>(&TestCompressedTexSubImage2D);
    }
    if (std::strcmp(name, "glGetError") == 0) {
        g_realGetError = reinterpret_cast<decltype(g_realGetError)>(real);
        return reinterpret_cast<void*>(&InjectedGetError);
    }
    return real;
}

void TestSidecarShaderWarmup(UrGLBackend& b) {
    b.Shutdown();
    g_allLines.clear();
    UrGLBackend c(&CaptureAll);
    CHECK(c.Init(&FaultyProc));
    c.SetSoftParticles(true, 24.0f);
    c.SetSidecarPbr(false);
    c.WarmupShaders(true);
    c.SetSidecarPbr(true);
    c.WarmupShaders(false);
    CHECK(c.SoftShaderHandle() != 0 && c.SoftShaderHandle(true) != 0);
    c.SetSoftParticles(false, 24.0f);
    CHECK(c.PbrShaderHandle() == 0);
    CHECK(c.StockSsrShaderHandle() == 0);
    CHECK(c.PbrSsrShaderHandle() == 0);

    // A failed optional program must leave the stock draw path usable without retrying.
    c.SetSsr(true, 0.0f);
    g_failShaderCreation = true;
    c.WarmupShaders(true);
    g_failShaderCreation = false;
    CHECK(c.Ready() && c.PbrShaderHandle() == 0);
    CHECK(CountLines("PBR shader init failed") == 1);
    c.WarmupShaders(true);
    UploadPbrTextures(c);
    Begin(c, 0, 0, 0);
    c.SetMaterial(Pbr(kAlbedo, kFlatN, kOrmSmooth));
    DrawQuad(c);
    CHECK(c.ActiveProgramHandle() == c.ShaderHandle());
    CHECK(c.PbrShaderHandle() == 0);
    CHECK(c.StockSsrShaderHandle() == 0 && c.PbrSsrShaderHandle() == 0);
    c.EndFrame();

    // The next context may try both variants again, before the first draw.
    c.Shutdown();
    CHECK(c.Init(&FaultyProc));
    CHECK(c.PbrShaderHandle() == 0);
    c.WarmupShaders(true);
    const GLuint plain = c.PbrShaderHandle();
    const GLuint mixing = c.PbrShaderHandle(true);
    CHECK(plain != 0 && mixing != 0 && mixing != plain);
    CHECK(c.StockSsrShaderHandle() == 0 && c.PbrSsrShaderHandle() == 0);
    c.SetSsr(true, 1.0f);
    c.WarmupShaders(true);
    CHECK(c.PbrShaderHandle() == plain && c.PbrShaderHandle(true) == mixing);
    CHECK(c.StockSsrShaderHandle() != 0);
    CHECK(c.StockSsrShaderHandle(true) != c.StockSsrShaderHandle());
    const GLuint pbrSsr = c.PbrSsrShaderHandle();
    CHECK(pbrSsr != 0 && c.PbrSsrShaderHandle(true) != pbrSsr);
    CHECK(c.SoftShaderHandle() == 0);

    UploadPbrTextures(c);
    Begin(c, 0, 0, 0);
    MaterialDesc glossy = Pbr(kAlbedo, kFlatN, kOrmSmooth);
    glossy.blendMode = BlendMode::Overwrite;
    glossy.zWrite = true;
    glossy.ormChannels = 7;
    c.SetMaterial(glossy);
    DrawQuad(c);
    CHECK(c.ActiveProgramHandle() == pbrSsr);
    c.EndFrame();
    c.Shutdown();
    CHECK(CountLines("GL debug") == 0 && CountLines("GL error") == 0);

    // An invisible pass can cache face and depth modes before warmup. A
    // two-sided sprite then triggers warmup with both tests disabled.
    {
        UrGLBackend probe(&CaptureAll);
        CHECK(probe.Init(&FaultyProc));
        probe.SetToneMap(1, 1.0f);
        probe.SetSidecarPbr(true);
        g_testVendor = "ATI Technologies Inc.";
        probe.WarmupShaders(true, true);
        g_testVendor = nullptr;
        Begin(probe, 0, 0, 0);
        probe.State().cullMode = static_cast<int>(CullMode::CW);
        auto surface = Flat(BlendMode::Invisible);
        surface.twoSided = false;
        surface.zWrite = true;
        probe.SetMaterial(surface);
        DrawQuad(probe);
        const auto initial = g_layoutDraws;
        probe.SetMaterial(Flat());
        DrawQuad(probe);
        CHECK(g_layoutDraws > initial);
        surface.blendMode = BlendMode::Overwrite;
        probe.SetMaterial(surface);
        DrawQuad(probe);
        GLint face = 0, depth = 0;
        gl.GetIntegerv(0x0B45 /* GL_CULL_FACE_MODE */, &face);
        gl.GetIntegerv(0x0B74 /* GL_DEPTH_FUNC */, &depth);
        CHECK(face == GL_BACK);
        CHECK(depth == GL_ALWAYS);
        probe.EndFrame();
        probe.Shutdown();
    }

    // Only the first frame may pay for SSR. The multisample path also resolves
    // the reflection mask and adds the reflections to the resolved picture too. The
    // HUD target takes one more pass. No warmup draw may write into the scene.
    const auto checkSsr = [](int samples, bool amd, bool sidecars, bool ssr, bool prime) {
        UrGLBackend probe(&CaptureAll);
        CHECK(probe.Init(&FaultyProc));
        probe.SetMsaaSamples(samples);
        probe.SetSsr(ssr, 1.0f);
        probe.SetSidecarPbr(true);
        g_testVendor = amd ? "ATI Technologies Inc." : "NVIDIA Corporation";
        probe.WarmupShaders(sidecars, prime);
        g_testVendor = nullptr;
        // A minimized window may have no render targets at startup.
        if (samples) {
            probe.BeginFrame(0, 0);
            probe.EndFrame();
        }
        for (int i = 0; i < 2; ++i) {
            g_ssrWarmupDraws = 0;
            g_checkSsrWarmup = true;
            Begin(probe, 40, 80, 120);
            g_checkSsrWarmup = false;
            const bool hud = i == 0 && amd && ssr && prime;
            const bool warm = hud && sidecars;
            CHECK(g_ssrWarmupDraws == (hud ? 1u : 0u) + (warm ? (samples ? 4u : 2u) : 0u));
            GLint box[4]{};
            gl.GetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
            CHECK(box[0] == 0 && box[1] == 0 && box[2] == 64 && box[3] == 64);
            probe.EndFrame();
        }
        probe.Shutdown();
    };
    checkSsr(0, true, true, true, true);
    checkSsr(4, true, true, true, true);
    checkSsr(4, false, true, true, true);
    checkSsr(4, true, false, true, true);
    checkSsr(4, true, true, false, true);
    checkSsr(4, true, true, true, false);
    CHECK(CountLines("GL debug") == 0 && CountLines("GL error") == 0);

    // Compare every pixel with and without warmup, including a non-default
    // viewport, a repeated draw, soft particles, and failed scratch storage.
    const auto render = [&](bool prime, bool fail, bool indexed = false,
                            bool ssr = false, bool radeon = true, bool hdr = false,
                            BlendMode firstBlend = BlendMode::Overwrite,
                            BlendMode secondBlend = BlendMode::Overwrite, bool pack = true,
                            bool soft = true) {
        const auto backend = std::make_unique<UrGLBackend>(&CaptureAll);
        auto& probe = *backend;
        CHECK(probe.Init(&FaultyProc));
        probe.SetSsr(ssr, 1.0f);
        if (hdr) probe.SetToneMap(1, 1.0f);
        probe.SetSidecarPbr(true);
        probe.SetSoftParticles(soft, 24.0f);
        const auto warmup = [&] {
            g_testVendor = radeon ? "ATI Technologies Inc." : "NVIDIA Corporation";
            probe.WarmupShaders(pack, prime);
            g_testVendor = nullptr;
            if (!pack) CHECK(!probe.PbrShaderHandle() && !probe.PbrSsrShaderHandle());
        };
        warmup();
        UploadPbrTextures(probe);
        Begin(probe, 40, 80, 120);
        probe.SetViewport(9, 7, 44, 42);
        auto surface = pack ? Pbr(kAlbedo, kFlatN, kOrmSmooth) : Textured(kAlbedo);
        surface.zWrite = ssr;
        surface.blendMode = firstBlend;
        surface.ormChannels = 7;
        probe.SetMaterial(surface);
        const auto initial = g_layoutDraws;
        g_overlayTarget = -1;
        g_shadowDraws = g_depthWritingOverlays = 0;
        g_meshParticles = g_reflectionMasks = g_twoSidedSkins = 0;
        g_warmupProbe = backend.get();
        g_warmupArray = 0;
        g_addProjectors = g_modulateProjectors = g_addParticles = 0;
        g_terrainBlends = g_projectedBlends = g_specularBlends = 0;
        g_warmupDraws.clear();
        GLint scene = -1; // the target of the surface itself
        g_watchDraw = [&](GLenum, GLsizei) { scene = GetInt(kDrawTarget); };
        if (indexed) {
            const Vertex vertices[]{
                MakeVertex(-1, 1, 0, kWhite, 0, 0), MakeVertex(1, 1, 0, kWhite, 1, 0),
                MakeVertex(1, -1, 0, kWhite, 1, 1), MakeVertex(-1, -1, 0, kWhite, 0, 1)};
            const std::uint16_t order[] = {0, 1, 2, 0, 2, 3};
            std::int32_t vOff = 0, iOff = 0;
            const auto vbo = probe.UploadDynamicVertexBuffer(vertices, sizeof(vertices), &vOff);
            const auto ibo = probe.UploadDynamicIndexBuffer(order, sizeof(order), 2, &iOff);
            CHECK(vbo && ibo);
            auto layout = VertexLayout(0, vbo, vOff);
            layout.streams[0].attribCount = 1; // position only, use every default
            probe.BindVertexStreams(layout);
            probe.BindIndexBuffer(0, ibo, 2, 0, iOff);
            probe.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 3);
        } else {
            g_failLayoutBuffer = fail;
            DrawQuad(probe);
            g_failLayoutBuffer = false;
        }
        CHECK(probe.ActiveProgramHandle() == (!pack ? probe.ShaderHandle()
                                              : ssr ? probe.PbrSsrShaderHandle()
                                                    : probe.PbrShaderHandle()));
        const auto after = g_layoutDraws;
        g_warmupProbe = nullptr;
        g_watchDraw = nullptr;
        const unsigned expected = prime && !fail && radeon ? 1u : 0u;
        CHECK(g_depthWritingOverlays == expected);
        CHECK(g_shadowDraws == expected);
        // Only these effects have a HUD target. The scratch target must be gone again.
        if (expected)
            CHECK((Queries().IsFramebuffer(static_cast<GLuint>(g_overlayTarget)) == GL_TRUE) ==
                  (ssr || hdr));
        CHECK(g_twoSidedSkins == expected);
        CHECK(g_addParticles == (soft ? expected : 0u) && g_meshParticles == g_addParticles);
        CHECK(g_reflectionMasks == (ssr ? expected : 0u));
        CHECK(g_terrainBlends == expected && g_projectedBlends == expected &&
              g_specularBlends == expected);
        // Each projector blend comes once from the draws for projectors and twice from those that
        // every layout gets, on the scene and on the RGBA8 target.
        const unsigned projectors = expected * 3u;
        CHECK(g_addProjectors == projectors && g_modulateProjectors == projectors);
        CHECK((after > initial) == (prime && !fail && radeon));
        if (prime && !fail && radeon) {
            // Two programs for stock surfaces and two for PBR, each with two more for reflections,
            // and two for soft particles. In each of the 15 layouts a program draws once opaque,
            // once masked and once per blend function. The stock and PBR programs repeat all of them
            // on the RGBA8 target.
            const unsigned surfaces = pack ? 4 : 2;
            const unsigned programs = surfaces * (ssr ? 2 : 1) + (soft ? 2 : 0);
            const unsigned perLayout = programs * (1 + 1 + 8) + surfaces * (1 + 1 + 8);
            // Seven more have modes of their own: two projectors, three shadow receivers, a
            // two-sided skin and a skinned shadow. Soft particles add a sprite and a mesh.
            CHECK(after - initial == 15 * perLayout + 7 + (soft ? 2 : 0));
        }
        CHECK(SameDraws(WarmupDraws(scene, g_overlayTarget),
                        expected ? ExpectedWarmup(ssr, hdr, pack, soft) : DrawCounts{}));
        const auto first = Read(probe);
        if (!hdr) EXPECT_PIXEL(first, 1, 1, 40, 80, 120, __LINE__);
        warmup();
        auto overlay = Flat();
        overlay.blendMode = secondBlend;
        probe.SetMaterial(overlay);
        QuadDesc q;
        q.color = kRed;
        q.x1 = 0.0f;
        DrawQuad(probe, q);
        CHECK(g_layoutDraws == after && probe.ActiveProgramHandle() == probe.ShaderHandle());
        const auto second = Read(probe);
        if (!hdr && secondBlend == BlendMode::Overwrite)
            EXPECT_PIXEL(second, 18, 30, 255, 0, 0, __LINE__);
        CHECK(first.bgra != second.bgra);
        probe.EndFrame();
        probe.Shutdown();
        return std::array{first.bgra, second.bgra};
    };
    g_allLines.clear();
    const auto reference = render(false, false);
    CHECK(render(true, false) == reference);
    CHECK(render(true, false, false, false, false) == reference);
    const auto reflections = render(false, false, false, true);
    CHECK(render(true, false, false, true) == reflections);
    const auto hdr = render(false, false, false, true, true, true);
    CHECK(render(true, false, false, true, true, true) == hdr);
    const auto modulated = render(false, false, false, false, true, false, BlendMode::Modulate);
    CHECK(render(true, false, false, false, true, false, BlendMode::Modulate) == modulated);
    CHECK(modulated[0] != reference[0]);
    const auto additive = [&](bool prime) {
        return render(prime, false, false, false, true, false,
                      BlendMode::Overwrite, BlendMode::Additive);
    };
    const auto added = additive(false);
    CHECK(additive(true) == added);
    CHECK(added[1] != reference[1]);
    const auto positionsOnly = render(false, false, true);
    CHECK(render(true, false, true) == positionsOnly);
    // The stock programs stall as well, so AMD gets the warm-up without a texture pack too. With
    // plain settings it goes straight to the window.
    const auto stock = [&](bool prime, bool ssr, bool hdrScene, bool soft, bool radeon = true) {
        return render(prime, false, false, ssr, radeon, hdrScene, BlendMode::Overwrite,
                      BlendMode::Overwrite, false, soft);
    };
    const auto plainSettings = stock(false, false, false, false);
    CHECK(stock(true, false, false, false) == plainSettings);
    CHECK(stock(true, false, false, false, false) == plainSettings);
    CHECK(stock(true, true, false, false) == stock(false, true, false, false));
    CHECK(stock(true, false, true, false) == stock(false, false, true, false));
    CHECK(stock(true, true, true, true) == stock(false, true, true, true));

    // It runs once per context, and again for the first PBR programs. Both times it ends with
    // seven surfaces that have modes of their own and ten lines: one of the HUD, one opaque spark
    // and one spark for each of the eight blend functions.
    {
        UrGLBackend probe(&CaptureAll);
        const auto warmupDraws = [&](bool sidecars, const char* vendor = "ATI Technologies Inc.") {
            g_testVendor = vendor;
            probe.WarmupShaders(sidecars, true);
            g_testVendor = nullptr;
            Begin(probe, 0, 0, 0);
            const auto initial = g_layoutDraws + g_lineDraws;
            DrawQuad(probe);
            probe.EndFrame();
            return g_layoutDraws + g_lineDraws - initial;
        };
        for (int context = 0; context < 2; ++context) {
            CHECK(probe.Init(&FaultyProc));
            probe.SetSidecarPbr(false); // the pack alone must not bring the PBR programs in
            CHECK(warmupDraws(true) == 15 * 2 * (10 + 10) + 7 + 10);
            CHECK(warmupDraws(true) == 0 && warmupDraws(false) == 0);
            CHECK(probe.PbrShaderHandle() == 0);
            probe.SetSidecarPbr(true);
            CHECK(warmupDraws(true) == 15 * 4 * (10 + 10) + 7 + 10);
            CHECK(warmupDraws(true) == 0);
            probe.Shutdown();
        }
        // AMD's drivers name their maker in three ways. Nobody else's driver needs the warm-up.
        for (const char* const vendor :
             {"ATI Technologies Inc.", "Advanced Micro Devices, Inc.", "AMD", "Intel"}) {
            CHECK(probe.Init(&FaultyProc));
            const unsigned draws = warmupDraws(false, vendor);
            const unsigned wanted =
                std::strcmp(vendor, "Intel") == 0 ? 0u : 15u * 2u * (10u + 10u) + 7u + 10u;
            if (draws != wanted) std::fprintf(stderr, "%s: %u warm-up draws\n", vendor, draws);
            CHECK(draws == wanted);
            probe.Shutdown();
        }
    }
    CHECK(CountLines("GL debug") == 0 && CountLines("GL error") == 0);
    CHECK(render(true, true) == reference);
    CHECK(CountLines("0x0505") == 1);
    g_allLines.clear();
    CHECK(b.Init(&GetGLProc));
}

// The state that draws and clears depend on, one line per item. The modes of a test that is off
// are left out, because the renderer sets them again when it turns that test on. Object names
// differ from one backend to the next, so they are optional.
std::vector<std::string> DrawState(const UrGLBackend& b, bool names) {
    std::vector<std::string> lines;
    const auto add = [&lines](std::string line, std::initializer_list<GLint> values) {
        for (const GLint value : values) line += ' ' + std::to_string(value);
        lines.push_back(std::move(line));
    };
    const auto addBox = [&add](const char* name, GLenum box) {
        GLint v[4]{};
        gl.GetIntegerv(box, v);
        add(name, {v[0], v[1], v[2], v[3]});
    };
    const unsigned blends = BlendingAttachments();
    lines.push_back("program " + SurfaceProgram(b, GetInt(kCurrentProgram)));
    add("blending attachments", {static_cast<GLint>(blends)});
    if (blends) lines.push_back("blend function " + BlendFuncName());
    add("written attachments", {static_cast<GLint>(WrittenAttachments())});
    add("depth writes", {GetInt(0x0B72 /* GL_DEPTH_WRITEMASK */)});
    add("stencil write masks", {GetInt(0x0B98 /* GL_STENCIL_WRITEMASK */),
                                GetInt(0x8CA5 /* GL_STENCIL_BACK_WRITEMASK */)});
    add("polygon mode", {GetInt(0x0B40 /* GL_POLYGON_MODE */)});
    addBox("viewport", 0x0BA2 /* GL_VIEWPORT */);
    if (GetInt(GL_SCISSOR_TEST)) addBox("scissor", 0x0C10 /* GL_SCISSOR_BOX */);
    if (GetInt(GL_DEPTH_TEST)) add("depth function", {GetInt(0x0B74 /* GL_DEPTH_FUNC */)});
    if (GetInt(GL_CULL_FACE)) {
        add("culling", {GetInt(0x0B45 /* GL_CULL_FACE_MODE */), GetInt(0x0B46 /* GL_FRONT_FACE */)});
    }
    if (GetInt(GL_STENCIL_TEST)) {
        // Function, reference, mask and the three operations.
        add("stencil front", {GetInt(0x0B92), GetInt(0x0B97), GetInt(0x0B93), GetInt(0x0B94),
                              GetInt(0x0B95), GetInt(0x0B96)});
        add("stencil back", {GetInt(0x8800), GetInt(0x8CA3), GetInt(0x8CA4), GetInt(0x8801),
                             GetInt(0x8802), GetInt(0x8803)});
    }
    if (GetInt(GL_POLYGON_OFFSET_FILL)) {
        add("depth offset", {GetInt(0x8038 /* GL_POLYGON_OFFSET_FACTOR */),
                             GetInt(0x2A00 /* GL_POLYGON_OFFSET_UNITS */)});
    }
    add("line offset, coverage, clip plane",
        {GetInt(GL_POLYGON_OFFSET_LINE), GetInt(GL_SAMPLE_ALPHA_TO_COVERAGE),
         GetInt(GL_CLIP_DISTANCE0)});
    lines.push_back("attributes " + VertexAttributes());
    for (GLuint i = 1; i < kMaxVertexAttribs; ++i) { // constants in place of missing arrays
        if (GetAttribInt(i, 0x8622 /* GL_VERTEX_ATTRIB_ARRAY_ENABLED */)) continue;
        GLfloat v[4]{};
        Queries().GetVertexAttribfv(i, 0x8626 /* GL_CURRENT_VERTEX_ATTRIB */, v);
        char text[96];
        std::snprintf(text, sizeof(text), "attribute %u is %g %g %g %g", i, static_cast<double>(v[0]),
                      static_cast<double>(v[1]), static_cast<double>(v[2]),
                      static_cast<double>(v[3]));
        lines.emplace_back(text);
    }
    if (!names) return lines;

    add("program and vertex array", {GetInt(kCurrentProgram),
                                     GetInt(0x85B5 /* GL_VERTEX_ARRAY_BINDING */)});
    add("draw and read target", {GetInt(kDrawTarget),
                                 GetInt(0x8CAA /* GL_READ_FRAMEBUFFER_BINDING */)});
    add("vertex and index buffer", {GetInt(0x8894 /* GL_ARRAY_BUFFER_BINDING */),
                                    GetInt(0x8895 /* GL_ELEMENT_ARRAY_BUFFER_BINDING */)});
    for (GLuint i = 0; i < 4; ++i) {
        GLint buffer = 0;
        Queries().GetIntegeri_v(0x8A28 /* GL_UNIFORM_BUFFER_BINDING */, i, &buffer);
        add("uniform buffer " + std::to_string(i) + " is", {buffer});
    }
    const GLint active = GetInt(0x84E0 /* GL_ACTIVE_TEXTURE */);
    add("active texture", {active});
    for (GLuint i = 0; i < 16; ++i) {
        gl.ActiveTexture(GL_TEXTURE0 + i);
        add("texture unit " + std::to_string(i) + " has",
            {GetInt(GL_TEXTURE_BINDING_2D), GetInt(0x8514 /* GL_TEXTURE_BINDING_CUBE_MAP */),
             GetInt(0x9104 /* GL_TEXTURE_BINDING_2D_MULTISAMPLE */),
             GetInt(0x8919 /* GL_SAMPLER_BINDING */)});
    }
    gl.ActiveTexture(static_cast<GLenum>(active));
    return lines;
}

bool SameState(const std::vector<std::string>& state, const std::vector<std::string>& wanted) {
    for (std::size_t i = 0; i < std::max(state.size(), wanted.size()); ++i) {
        const char* const a = i < state.size() ? state[i].c_str() : "nothing";
        const char* const b = i < wanted.size() ? wanted[i].c_str() : "nothing";
        if (std::strcmp(a, b) == 0) continue;
        std::fprintf(stderr, "GL state: \"%s\" instead of \"%s\"\n", a, b);
        return false;
    }
    return true;
}

// The warm-up changes most of the GL state. The draw that started it has to find everything as it
// was, and later draws must not rely on modes that the renderer remembers from before.
void TestWarmupState(UrGLBackend&) {
    g_allLines.clear();
    struct Frame {
        std::vector<std::vector<std::string>> draws;
        std::vector<std::uint8_t> pixels;
    };
    enum class Fail { Nothing, Buffers, Target };
    // pack stands for a texture pack and soft particles.
    const auto render = [](bool ssr, bool hdr, bool prime, Fail fail = Fail::Nothing,
                           bool pack = true) {
        const auto owned = std::make_unique<UrGLBackend>(&CaptureAll);
        UrGLBackend& c = *owned;
        CHECK(c.Init(&FaultyProc));
        c.SetSsr(ssr, 1.0f);
        if (hdr) c.SetToneMap(1, 1.0f);
        c.SetSidecarPbr(pack);
        c.SetSoftParticles(pack, 24.0f);
        g_testVendor = "ATI Technologies Inc.";
        c.WarmupShaders(pack, prime);
        g_testVendor = nullptr;
        UploadPbrTextures(c);

        Frame frame;
        GLint target = 0;
        std::vector<std::string> latest; // with the object names
        std::vector<WarmupDraw> surfaces;
        g_watchDraw = [&](GLenum mode, GLsizei count) {
            if (count == 3) return; // a full-screen pass
            target = GetInt(kDrawTarget);
            latest = DrawState(c, true);
            frame.draws.push_back(DrawState(c, false));
            // "terrain" is the layout of a Vertex, "sprite" that of a LineVertex.
            surfaces.push_back({target,
                                mode == GL_LINES ? CurrentDraw(c, "sprite", LineKind(c))
                                                 : CurrentDraw(c, "terrain", "indexed"),
                                TargetFormat()});
        };
        constexpr std::uint64_t kScreen = 8900;
        const QuadDesc ahead{-10.0f, -10.0f, 10.0f, 10.0f, 10.0f};
        const auto draw = [&](const MaterialDesc& material, const QuadDesc& quad) {
            c.SetMaterial(material);
            DrawQuad(c, quad);
        };
        struct LineVertex {
            float pos[3];
            std::uint32_t color; // RGBA
            float uv[2];
        };
        // From one corner of the quad to the other, without indices, as the game draws them.
        const auto drawLine = [&](const MaterialDesc& material, const QuadDesc& quad) {
            const LineVertex ends[] = {{{quad.x0, quad.y0, quad.z}, kWhite, {0.0f, 0.0f}},
                                       {{quad.x1, quad.y1, quad.z}, kWhite, {1.0f, 1.0f}}};
            std::int32_t offset = 0;
            const GLuint vbo = c.UploadDynamicVertexBuffer(ends, sizeof(ends), &offset);
            CHECK(vbo != 0);
            StreamLayout layout = VertexLayout(0, vbo, offset);
            StreamBinding& s = layout.streams[0];
            s.stride = static_cast<std::int32_t>(sizeof(LineVertex));
            s.attribCount = 0;
            const auto add = [&s](VertexAttribFunc func, VertexAttribType type, std::size_t off) {
                s.attribs[s.attribCount++] = {static_cast<std::uint8_t>(func),
                                              static_cast<std::uint8_t>(type),
                                              static_cast<std::uint16_t>(off)};
            };
            add(VertexAttribFunc::Position, VertexAttribType::Float3, offsetof(LineVertex, pos));
            add(VertexAttribFunc::Diffuse, VertexAttribType::ColorRGBA, offsetof(LineVertex, color));
            add(VertexAttribFunc::TexCoord0, VertexAttribType::Float2, offsetof(LineVertex, uv));
            c.SetMaterial(material);
            c.BindVertexStreams(layout);
            c.BindIndexBuffer(0, 0, 2, 0);
            c.DrawPrimitive(PrimitiveType::LineList, 0, 1, 0, 1);
        };
        const auto setModes = [&c](CullMode cull, bool on) {
            StencilDesc stencil;
            if (on) { // replace the value by 5, in seven bits
                stencil.ref = 5;
                stencil.passOp = 3;
                stencil.writeMask = 0x7f;
            }
            c.SetStencil(stencil);
            c.State().zBias = on ? 3 : 0;
            c.State().cullMode = static_cast<int>(cull);
        };
        MaterialDesc solid = Flat();
        solid.twoSided = false;
        solid.zWrite = true;

        // A loading screen can come first. It is part of the HUD, and the warm-up waits for a
        // surface of the scene.
        Begin(c, 40, 80, 120);
        c.BeginUiPhase();
        const unsigned drawsBefore = g_layoutDraws + g_lineDraws;
        draw(Flat(), {});
        CHECK(g_layoutDraws + g_lineDraws == drawsBefore);
        c.EndFrame();

        // Before the warm-up the renderer learns a blend function from an in-game screen, and the
        // other modes from an invisible surface. Neither of them starts the warm-up.
        Begin(c, 40, 80, 120);
        c.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        c.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        CHECK(c.SetRenderTarget(kScreen, 32, 32));
        draw(Flat(BlendMode::AlphaBlend), ahead);
        CHECK(c.SetRenderTarget(0, 0, 0));
        c.SetViewport(9, 7, 44, 42);
        setModes(CullMode::CCW, true);
        MaterialDesc hidden = solid;
        hidden.blendMode = BlendMode::Invisible;
        draw(hidden, ahead);

        // The first visible draw starts it, with all of those tests off. In HDR it writes depth,
        // because the last draws of the warm-up do not. A scratch vertex array is the first thing
        // that the warm-up makes.
        setModes(CullMode::CCW, false);
        std::vector<std::vector<std::string>> before;
        g_onVertexArray = [&] { before.push_back(DrawState(c, true)); };
        g_warmupDraws.clear();
        g_overlayTarget = -1;
        g_warmupProbe = owned.get();
        g_warmupArray = 0;
        g_warmupBuffers.clear();
        g_failLayoutBuffer = fail == Fail::Buffers;
        g_failUploads = fail == Fail::Target; // textures, and buffers of this size
        g_failFrom = g_failUploads ? 1 << 20 : 0;
        g_spoilAttributes = true; // the draws themselves are part of the test before this one
        // Blending may even be on for every attachment when the warm-up gets to a blended draw.
        g_strayBlending = ssr;
        MaterialDesc first = Flat();
        first.zWrite = hdr;
        draw(first, ahead);
        g_strayBlending = g_spoilAttributes = g_failLayoutBuffer = g_failUploads = false;
        g_failFrom = 0;
        g_warmupProbe = nullptr;
        g_onVertexArray = nullptr;
        CHECK(before.size() == (prime ? 1u : 0u));
        if (!before.empty()) CHECK(SameState(latest, before.front()));
        // Its vertex array and its buffers must be gone again, even if it could not use them.
        CHECK((g_warmupArray != 0) == prime && g_warmupBuffers.empty() == !prime);
        CHECK(!Queries().IsVertexArray(g_warmupArray));
        for (const GLuint buffer : g_warmupBuffers) CHECK(!Queries().IsBuffer(buffer));
        // It has to end with another blend function than the one that the renderer knows. Otherwise
        // the next draws could not show that the renderer sets its own again.
        if (!g_warmupDraws.empty())
            CHECK(g_warmupDraws.back().text.find(", alpha, blends") == std::string::npos);
        const GLint scene = target;
        surfaces.clear();

        // The same modes again, then others.
        setModes(CullMode::CCW, true);
        draw(solid, ahead);
        setModes(CullMode::CCW, false);
        for (const BlendMode mode :
             {BlendMode::AlphaBlend, BlendMode::Modulate, BlendMode::Translucent, BlendMode::Darken,
              BlendMode::Brighten, BlendMode::Premultiplied, BlendMode::Additive}) {
            draw(Flat(mode), ahead);
        }
        setModes(CullMode::CW, false);
        solid.zTest = true;
        draw(solid, ahead);
        MaterialDesc mirror = pack ? Pbr(kAlbedo, kFlatN, kOrmSmooth) : Textured(kAlbedo);
        mirror.zWrite = true;
        mirror.ormChannels = 7;
        draw(mirror, ahead);
        MaterialDesc smoke = Flat(BlendMode::Additive);
        smoke.zTest = true;
        smoke.softParticle = true;
        draw(smoke, ahead);
        CHECK(c.ActiveProgramHandle() == (pack ? c.SoftShaderHandle() : c.ShaderHandle()));
        // Sparks of every style. Some cannot fade near surfaces, and in a scene that soft particles
        // leave alone none can. The stock program draws those.
        for (const bool canFade : {true, false}) {
            c.SetAoEligible(canFade);
            for (const BlendMode mode :
                 {BlendMode::Overwrite, BlendMode::Modulate, BlendMode::Darken,
                  BlendMode::AlphaBlend, BlendMode::AlphaModulate, BlendMode::Premultiplied,
                  BlendMode::Brighten, BlendMode::Translucent, BlendMode::Additive}) {
                MaterialDesc sparks = smoke;
                sparks.blendMode = mode;
                drawLine(sparks, ahead);
                const bool fades = pack && canFade && mode != BlendMode::Overwrite &&
                                   mode != BlendMode::Modulate && mode != BlendMode::Darken;
                CHECK(c.ActiveProgramHandle() ==
                      (fades ? c.SoftShaderHandle() : c.ShaderHandle()));
            }
        }
        c.SetAoEligible(true);
        CHECK(c.SetRenderTarget(kScreen, 32, 32));
        draw(Flat(BlendMode::Modulate), ahead);
        draw(solid, ahead);
        CHECK(c.SetRenderTarget(0, 0, 0));
        c.BeginUiPhase();
        c.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        draw(Flat(BlendMode::AlphaBlend), {});
        const GLint hud = target;
        draw(solid, {});
        MaterialDesc hudLine = Flat();
        hudLine.zTest = hudLine.zWrite = true;
        drawLine(hudLine, {});
        CHECK(target == hud && surfaces.back().text.ends_with("lines, depth writes"));
        g_watchDraw = nullptr;

        DrawCounts expected;
        if (prime && fail != Fail::Buffers) expected = ExpectedWarmup(ssr, hdr, pack, pack);
        if (fail == Fail::Target) {
            std::erase_if(expected, [](const auto& d) { return d.first.starts_with("LDR"); });
        }
        CHECK(SameDraws(WarmupDraws(scene, g_overlayTarget), expected));
        if (g_overlayTarget >= 0 && hud != scene) CHECK(g_overlayTarget == hud);
        // Every surface after the warm-up must find its own program, blending, masks and kind of
        // target there. An in-game screen cannot if the RGBA8 target failed.
        for (const WarmupDraw& surface : surfaces) {
            const bool known = std::any_of(
                g_warmupDraws.begin(), g_warmupDraws.end(), [&](const WarmupDraw& d) {
                    return d.text == surface.text && d.format == surface.format;
                });
            const bool covered =
                fail == Fail::Nothing || (fail == Fail::Target && surface.target == scene);
            if (known == (prime && covered)) continue;
            std::fprintf(stderr, "%s the warm-up: %s on %s\n", known ? "in" : "not in",
                         surface.text.c_str(), surface.format.c_str());
            CHECK(false);
        }
        c.EndFrame();
        frame.pixels = Read(c).bgra;
        c.Shutdown();
        return frame;
    };
    const auto same = [](const Frame& frame, const Frame& wanted) {
        CHECK(frame.draws.size() == wanted.draws.size());
        for (std::size_t i = 0; i < std::min(frame.draws.size(), wanted.draws.size()); ++i) {
            CHECK(SameState(frame.draws[i], wanted.draws[i]));
        }
        CHECK(frame.pixels == wanted.pixels);
    };
    // Reflections add a second color attachment.
    same(render(false, true, true), render(false, true, false));
    // Plain settings without a texture pack draw straight to the window, the HUD as well.
    const Frame plain = render(false, false, false, Fail::Nothing, false);
    same(render(false, false, true, Fail::Nothing, false), plain);
    const Frame cold = render(true, false, false);
    same(render(true, false, true), cold);
    CHECK(CountLines("GL debug") == 0 && CountLines("GL error") == 0);
    // Nothing may change either when the warm-up cannot get its buffers or its RGBA8 target.
    same(render(true, false, true, Fail::Buffers), cold);
    CHECK(CountLines("0x0505") == 1);
    same(render(false, false, true, Fail::Target, false), plain);
    CHECK(CountLines("0x0505") == 2 && CountLines("render target FBO incomplete") == 1);
    g_allLines.clear();
}

// The full-screen passes of the warm-up. Two of their draws come up late in a game otherwise. One is
// the last reflection pass into the resolved picture, for mirrors that end a world with MSAA. The
// other is the composite pass straight to the HUD target. With either FXAA or sharpening on, only
// frames without a world have that one. The draws of real frames must match the prepared ones.
void TestPassWarmup(UrGLBackend&) {
    g_allLines.clear();
    struct Pass {
        GLint program, target;
        std::string text;
        bool operator==(const Pass&) const = default;
    };
    struct Run {
        std::vector<Pass> warm, world, menu;
        std::vector<std::string> surface; // what the first surface sees
        std::vector<std::uint8_t> worldPixels, menuPixels;
    };
    const auto clipped = [] {
        GLint box[4]{};
        gl.GetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
        return GetInt(GL_SCISSOR_TEST) && box[2] == 0 && box[3] == 0;
    };
    const auto start = [](UrGLBackend& c, bool pack, bool prime) {
        CHECK(c.Init(&FaultyProc));
        c.SetSidecarPbr(pack);
        g_testVendor = "ATI Technologies Inc.";
        c.WarmupShaders(pack, prime);
        g_testVendor = nullptr;
    };
    const auto run = [&](int samples, bool ssr, bool fxaa, bool sharpen, bool prime) {
        UrGLBackend c(&CaptureAll);
        c.SetMsaaSamples(samples);
        c.SetSsr(ssr, 1.0f);
        if (ssr) c.SetToneMap(1, 1.0f);
        c.SetFxaa(fxaa);
        c.SetSharpen(sharpen ? 0.5f : 0.0f);
        start(c, true, prime);
        UploadPbrTextures(c);
        Run r;
        std::vector<Pass>* passes = &r.warm;
        g_watchDraw = [&](GLenum mode, GLsizei count) {
            if (passes != &r.warm && clipped()) return; // the layouts have a test of their own
            if (count != 3) {
                if (r.surface.empty()) r.surface = DrawState(c, false);
                return;
            }
            const unsigned blends = BlendingAttachments();
            const bool tests = GetInt(GL_DEPTH_TEST) || GetInt(GL_STENCIL_TEST) ||
                               GetInt(GL_CULL_FACE);
            char modes[64];
            std::snprintf(modes, sizeof(modes), ", blends %02x, writes %02x%s%s%s", blends,
                          WrittenAttachments(), mode == GL_TRIANGLES ? "" : ", odd primitive",
                          tests ? ", tested" : "",
                          VertexAttributes().empty() ? "" : ", attributes");
            const std::string samplesHere = std::to_string(GetInt(0x80A9 /* GL_SAMPLES */));
            passes->push_back({GetInt(kCurrentProgram), GetInt(kDrawTarget),
                               TargetFormat() + 'x' + samplesHere + ", " +
                                   (blends ? BlendFuncName() : "opaque") + modes});
            CHECK(clipped() == (passes == &r.warm));
        };
        // A world that ends with a mirror, then a frame without one.
        Begin(c, 40, 80, 120);
        if (!r.warm.empty()) CHECK(GetInt(kCurrentProgram) == 0 && !GetInt(GL_BLEND));
        GLint box[4]{};
        gl.GetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
        CHECK(box[0] == 0 && box[1] == 0 && box[2] == 64 && box[3] == 64);
        passes = &r.world;
        c.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        c.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        MaterialDesc mirror = Pbr(kAlbedo, kFlatN, kOrmSmooth);
        mirror.zTest = mirror.zWrite = true;
        mirror.ormChannels = 7;
        c.SetMaterial(mirror);
        DrawQuad(c, {-10.0f, -10.0f, 10.0f, 10.0f, 10.0f});
        c.EndFrame();
        r.worldPixels = Read(c).bgra;
        passes = &r.menu;
        Begin(c, 40, 80, 120);
        DrawQuad(c);
        c.EndFrame();
        g_watchDraw = nullptr;
        r.menuPixels = Read(c).bgra;
        c.Shutdown();
        return r;
    };
    // Textures have type 5890 and renderbuffers 36161. The HUD target has 8 bits per color, 24 of
    // depth and 8 of stencil. The resolved scene has 16 bits per color in HDR and nothing else. The
    // reflections are added with ONE, ONE_MINUS_SRC_ALPHA and leave the alpha alone: ZERO, ONE.
    const std::string hudPass = "5890:8 8 8 8 0 0 0:36161:0 0 0 0 24 8 36161:0 0 0 0 24 8 x0, "
                                "opaque, blends 00, writes ff";
    const std::string blend = ", blend 1 303 0 1, blends ff, writes ff";
    const std::string resolvedPass = "5890:16 16 16 16 0 0 0:0:0:x0" + blend;
    const std::string multisampledPass = "36161:16 16 16 16 0 0 0:0:0:x4" + blend;
    const auto check = [&](int samples, bool ssr, bool fxaa, bool sharpen) {
        const Run with = run(samples, ssr, fxaa, sharpen, true);
        const Run without = run(samples, ssr, fxaa, sharpen, false);
        CHECK(without.warm.empty());
        CHECK(with.worldPixels == without.worldPixels && with.menuPixels == without.menuPixels);
        CHECK(!with.surface.empty() && SameState(with.surface, without.surface));
        // One composite pass if there is a HUD target. Reflections take a trace and an apply pass.
        // With MSAA they also resolve the mask and repeat the apply pass on the resolved picture.
        const bool hud = ssr || fxaa || sharpen;
        const std::size_t wanted = (hud ? 1 : 0) + (ssr ? samples ? 4 : 2 : 0);
        CHECK(with.warm.size() == wanted);
        if (!hud || with.warm.size() != wanted) return;
        const auto shows = [](const Pass& pass, const std::string& text) {
            if (pass.text != text)
                std::fprintf(stderr, "pass \"%s\" instead of \"%s\"\n", pass.text.c_str(),
                             text.c_str());
            return pass.text == text;
        };
        const auto times = [](const std::vector<Pass>& passes, const Pass& pass) {
            return std::count(passes.begin(), passes.end(), pass);
        };
        // The frame without a world has this pass and no other. One with a world has it too, unless
        // exactly one of FXAA and sharpening comes after it.
        const Pass& composite = with.warm.front();
        CHECK(shows(composite, hudPass));
        CHECK(with.menu.size() == 1 && times(with.menu, composite) == 1);
        CHECK(times(with.world, composite) == (fxaa != sharpen ? 0 : 1));
        if (!ssr) return;
        const Pass& apply = with.warm.back();
        CHECK(shows(apply, resolvedPass));
        CHECK(times(with.world, apply) == 1);
        if (!samples) return;
        const Pass& early = with.warm[3]; // for mirrors with something see-through after them
        CHECK(shows(early, multisampledPass));
        CHECK(early.program == apply.program && times(with.world, early) == 0);
    };
    check(4, true, true, false);
    check(0, true, false, true);
    check(4, true, false, false);
    check(4, false, false, true);
    check(0, false, true, false);
    check(0, false, true, true);
    check(4, false, false, false);

    // The HUD target can come later, for example when the player turns FXAA on.
    UrGLBackend c(&CaptureAll);
    start(c, false, true);
    std::size_t draws = 0;
    g_watchDraw = [&](GLenum, GLsizei) { draws += clipped() ? 1 : 0; };
    for (const std::size_t wanted : {0u, 1u, 1u}) {
        Begin(c, 40, 80, 120);
        c.EndFrame();
        CHECK(draws == wanted);
        c.SetFxaa(true);
    }
    g_watchDraw = nullptr;
    c.Shutdown();
    CHECK(CountLines("GL debug") == 0 && CountLines("GL error") == 0);
    g_allLines.clear();
}

// With reflections on, attachment 1 takes the reflection data and never blends. AMD builds another
// variant of a program once blending is on for all attachments together. No surface may be drawn
// like that, on any target, even if the target has one attachment only.
void TestReflectionBlending(UrGLBackend&) {
    g_allLines.clear();
    constexpr BlendMode kModes[] = {
        BlendMode::AlphaBlend, BlendMode::AlphaModulate, BlendMode::Translucent, BlendMode::Darken,
        BlendMode::Brighten, BlendMode::Premultiplied, BlendMode::Additive, BlendMode::Modulate};
    std::set<std::string> functions;
    for (const bool hdr : {false, true}) {
        UrGLBackend c(&CaptureAll);
        CHECK(c.Init(&FaultyProc));
        c.SetSidecarPbr(true);
        UploadPbrTextures(c);

        // Without effects a blended draw turns blending on for every attachment. It stays on into
        // the next frame, whose first draw has to deal with it.
        Begin(c, 0, 0, 0);
        c.SetMaterial(Flat(BlendMode::AlphaBlend));
        DrawQuad(c);
        c.EndFrame();
        c.SetSsr(true, 1.0f);
        if (hdr) c.SetToneMap(1, 1.0f);
        Begin(c, 0, 0, 0);
        CHECK(BlendingAttachments() == kAllAttachments);

        // Counts the blended draws by blend function and returns where they went.
        const auto blended = [&](const DrawCounts& expected, const std::function<void()>& draws) {
            DrawCounts seen;
            std::set<GLint> targets;
            g_watchDraw = [&](GLenum, GLsizei) {
                const unsigned blends = BlendingAttachments();
                if (!blends) return;
                if (SurfaceProgram(c, GetInt(kCurrentProgram)).empty()) {
                    // A full-screen pass may: nothing else uses its program.
                    const GLint second =
                        AttachmentInt(GL_COLOR_ATTACHMENT1, 0x8CD0 /* ..._OBJECT_TYPE */);
                    ++seen[second == GL_NONE ? "pass on one attachment" : "pass on two attachments"];
                    return;
                }
                const std::string function = BlendFuncName();
                functions.insert(function);
                targets.insert(GetInt(kDrawTarget));
                ++seen[function + (blends == 1 ? "" : " on the wrong attachments")];
            };
            draws();
            g_watchDraw = nullptr;
            CHECK(SameDraws(seen, expected));
            CHECK(targets.size() == 1);
            return targets.empty() ? -1 : *targets.begin();
        };
        QuadDesc quad{-10.0f, -10.0f, 10.0f, 10.0f, 10.0f};
        const auto everyMode = [&] {
            for (const BlendMode mode : kModes) {
                c.SetMaterial(Flat(mode));
                DrawQuad(c, quad);
            }
            // Canvas text and particles come from scratch memory, with another kind of draw.
            const Vertex corners[] = {MakeVertex(quad.x0, quad.y1, quad.z, kWhite, 0, 0),
                                      MakeVertex(quad.x1, quad.y1, quad.z, kWhite, 1, 0),
                                      MakeVertex(quad.x1, quad.y0, quad.z, kWhite, 1, 1),
                                      MakeVertex(quad.x0, quad.y0, quad.z, kWhite, 0, 1)};
            std::uint8_t* scratch = nullptr;
            CHECK(c.LockScratch(&scratch, 4, static_cast<int>(sizeof(Vertex))) == 4 && scratch);
            if (scratch) std::memcpy(scratch, corners, sizeof(corners));
            c.UnlockScratch();
            c.SetMaterial(Flat(BlendMode::AlphaBlend));
            c.DrawDynQuads(1, static_cast<std::int32_t>(sizeof(Vertex)), 0x01u | 0x02u | 0x04u | 0x10u);
        };
        // One draw per mode and the scratch quad. AlphaModulate and Premultiplied are the same.
        const DrawCounts plain{{"alpha", 2}, {"premultiplied", 2}, {"translucent", 1},
                               {"darken", 1}, {"brighten", 1}, {"additive", 1}, {"modulate", 1}};
        DrawCounts world = plain;
        if (hdr) {
            world.erase("translucent");
            world["translucent HDR"] = 1;
        }

        c.SetTransform(TransformType::WorldToCamera, Mat4::Identity());
        c.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 100.0f));
        const GLint scene = blended(world, everyMode);
        // The reflections of a mirror are added before the smoke in front of it.
        const auto smokeOnMirror = [&] {
            MaterialDesc mirror = Pbr(kAlbedo, kFlatN, kOrmSmooth);
            mirror.zWrite = true;
            mirror.ormChannels = 7;
            c.SetMaterial(mirror);
            DrawQuad(c, quad);
            CHECK(c.ActiveProgramHandle() == c.PbrSsrShaderHandle());
            c.SetMaterial(Flat(BlendMode::AlphaBlend));
            DrawQuad(c, quad);
        };
        CHECK(blended({{"alpha", 1}, {"pass on one attachment", 1}}, smokeOnMirror) == scene);

        constexpr std::uint64_t kScreen = 8901;
        CHECK(c.SetRenderTarget(kScreen, 32, 32)); // a new target
        const GLint offscreen = blended(plain, everyMode);
        CHECK(c.SetRenderTarget(0, 0, 0));
        CHECK(blended(world, everyMode) == scene);
        CHECK(c.SetRenderTarget(kScreen, 32, 32)); // the same one again
        CHECK(blended(plain, everyMode) == offscreen);
        CHECK(c.SetRenderTarget(0, 0, 0));

        c.BeginUiPhase();
        CHECK(c.InUiPhase());
        c.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        quad = QuadDesc{};
        const GLint hud = blended(plain, everyMode);
        CHECK(scene != offscreen && scene != hud && offscreen != hud);
        c.EndFrame();
        c.Shutdown();
    }
    // These are the functions that the warm-up has to cover, no more and no less.
    std::set<std::string> known;
    for (const BlendFunc& f : kBlendFuncs) known.insert(f.name);
    CHECK(functions == known);
    CHECK(CountLines("GL debug") == 0 && CountLines("GL error") == 0);
    g_allLines.clear();
}

void TestDynamicWarmup(UrGLBackend&) {
    UrGLBackend c(&CaptureAll);
    CHECK(c.Init(&FaultyProc));
    const std::vector<std::uint8_t> vertices(2u * 1024u * 1024u);
    const std::vector<std::uint8_t> indices(1024u * 1024u);
    std::int32_t offset = -1;
    g_ringAllocations = 0;
    Begin(c, 0, 0, 0);
    CHECK(g_ringAllocations == 6);
    for (int i = 0; i < 4; ++i) {
        CHECK(c.UploadDynamicVertexBuffer(vertices.data(), vertices.size(), &offset) && !offset);
        CHECK(c.UploadDynamicIndexBuffer(indices.data(), indices.size(), 2, &offset) && !offset);
        CHECK(g_ringAllocations == (i == 3 ? 8 : 6));
    }
    c.EndFrame();
    c.Shutdown();

    // The caller can bind this upload during the first frame. Check its contents,
    // not just the handle, since orphaning would leave the handle unchanged.
    CHECK(c.Init(&FaultyProc));
    const std::array<std::uint8_t, 4> early{17, 40, 190, 23};
    const auto handle = c.UploadDynamicVertexBuffer(early.data(), early.size(), &offset);
    CHECK(handle && !offset);
    g_ringAllocations = 0;
    Begin(c, 0, 0, 0);
    CHECK(g_ringAllocations == 5);
    using ReadBufferFn = void (*)(GLenum, GLintptr, GLsizeiptr, void*);
    const auto readBuffer = reinterpret_cast<ReadBufferFn>(GetGLProc("glGetBufferSubData"));
    CHECK(readBuffer);
    std::array<std::uint8_t, 4> saved{};
    gl.BindBuffer(GL_ARRAY_BUFFER, handle);
    readBuffer(GL_ARRAY_BUFFER, 0, saved.size(), saved.data());
    CHECK(saved == early);
    c.EndFrame();
    c.Shutdown();

    // Failed spare slots retry on demand when the simulated memory shortage ends.
    CHECK(c.Init(&FaultyProc));
    const auto first = c.UploadDynamicVertexBuffer(vertices.data(), 32, &offset);
    CHECK(first && !offset);
    g_failFrom = 1 << 20;
    g_failUploads = true;
    Begin(c, 0, 0, 0);
    CHECK(c.UploadDynamicVertexBuffer(vertices.data(), 32, &offset) == first && offset == 32);
    CHECK(!c.UploadDynamicVertexBuffer(vertices.data(), vertices.size(), &offset));
    CHECK(!c.UploadDynamicIndexBuffer(indices.data(), indices.size(), 2, &offset));
    g_failUploads = false;
    g_failFrom = 0;
    CHECK(c.UploadDynamicVertexBuffer(vertices.data(), vertices.size(), &offset) && !offset);
    CHECK(c.UploadDynamicIndexBuffer(indices.data(), indices.size(), 2, &offset) && !offset);
    c.EndFrame();
    c.Shutdown();
}

// A large mesh in one map must not set the working size for every later map.
void TestDynamicOverflowAfterFlush(UrGLBackend&) {
    UrGLBackend c(&CaptureAll);
    CHECK(c.Init(&FaultyProc));
    using IsBufferFn = GLboolean (*)(GLuint);
    const auto isBuffer = reinterpret_cast<IsBufferFn>(GetGLProc("glIsBuffer"));
    CHECK(isBuffer);
    constexpr int mib = 1024 * 1024;
    const std::vector<std::uint8_t> data(2 * mib, 17);
    for (bool smallLast : {true, false}) {
        Begin(c, 0, 0, 0);
        std::array<GLuint, 6> vertices{}, indices{};
        std::int32_t offset = -1;
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            const bool small = smallLast && i + 1 == vertices.size();
            vertices[i] = c.UploadDynamicVertexBuffer(data.data(), small ? 64 : 2 * mib, &offset);
            CHECK(vertices[i] && !offset);
            c.BindVertexStreams(VertexLayout(0, vertices[i], offset));
            indices[i] = c.UploadDynamicIndexBuffer(data.data(), small ? 16 : mib, 2, &offset);
            CHECK(indices[i] && !offset);
            c.BindIndexBuffer(0, indices[i], 2, 0, offset);
            c.PushState();
        }
        const auto live = [&](const auto& names) {
            return std::count_if(names.begin(), names.end(), isBuffer);
        };
        c.FlushAllResources();
        CHECK(live(vertices) == 6 && live(indices) == 6);
        for (std::size_t i = 0; i < vertices.size(); ++i) c.PopState();
        c.EndFrame();
        Begin(c, 0, 0, 0);
        std::printf("post-flush pool: %d vertex and %d index buffers\n",
                    static_cast<int>(live(vertices)), static_cast<int>(live(indices)));
        CHECK(live(vertices) == 3 && live(indices) == 3);
        const auto vb = c.UploadDynamicVertexBuffer(data.data(), 64, &offset);
        CHECK(vb && (smallLast ? vb == vertices.back() && offset == 64 : offset == 0));
        const auto ib = c.UploadDynamicIndexBuffer(data.data(), 16, 2, &offset);
        CHECK(ib && (smallLast ? ib == indices.back() && offset == 16 : offset == 0));
        c.EndFrame();
    }
    c.Shutdown();
}

void TestDynamicRingAfterFlush(UrGLBackend&) {
    UrGLBackend c(&CaptureAll);
    CHECK(c.Init(&FaultyProc));
    using SizeFn = void (*)(GLenum, GLenum, GLint*);
    const auto query = reinterpret_cast<SizeFn>(GetGLProc("glGetBufferParameteriv"));
    CHECK(query);
    const auto capacity = [&](GLuint handle) {
        constexpr GLenum bufferSize = 0x8764;
        GLint bytes = 0;
        gl.BindBuffer(GL_ARRAY_BUFFER, handle);
        query(GL_ARRAY_BUFFER, bufferSize, &bytes);
        return bytes;
    };
    constexpr GLint mib = 1024 * 1024;
    const std::vector<std::uint8_t> data(8 * mib, 23);
    std::int32_t offset = -1;
    Begin(c, 0, 0, 0);
    const auto largeVb = c.UploadDynamicVertexBuffer(data.data(), 8 * mib, &offset);
    CHECK(largeVb && !offset);
    const auto largeIb = c.UploadDynamicIndexBuffer(data.data(), 4 * mib, 2, &offset);
    CHECK(largeIb && !offset);
    c.EndFrame();
    c.FlushAllResources();
    // Existing uploads must survive until their slots are safe to rotate.
    CHECK(capacity(largeVb) == 8 * mib && capacity(largeIb) == 4 * mib);
    Begin(c, 0, 0, 0);
    bool sawVb = false, sawIb = false;
    for (int i = 0; i < 4; ++i) {
        const auto vb = c.UploadDynamicVertexBuffer(data.data(), 2 * mib, &offset);
        CHECK(vb && !offset);
        const auto ib = c.UploadDynamicIndexBuffer(data.data(), mib, 2, &offset);
        CHECK(ib && !offset);
        const GLint v = capacity(vb), j = capacity(ib);
        if (i == 0) std::printf("post-flush dynamic buffers: %d and %d bytes\n", v, j);
        CHECK(v == 2 * mib && j == mib);
        sawVb |= largeVb == vb;
        sawIb |= largeIb == ib;
    }
    CHECK(sawVb && sawIb);
    c.EndFrame();
    c.Shutdown();
}

// A texture the driver had no memory for must not be cached as if it were there.
void TestFailedUploadIsRetried(UrGLBackend&) {
    g_allLines.clear();
    {
        UrGLBackend c(&CaptureAll);
        CHECK(c.Init(&FaultyProc));
        Begin(c, 0, 0, 0);
        g_failUploads = true;
        CHECK(UploadSolid(c, 19751, 10, 200, 30) == 0);
        CHECK(c.LookupTexture(19751) == 0);
        CHECK(!c.UpdateTextureRect(19751, 0, 0, 1, 1, "\0\0\0"));
        CHECK(CountLines("0x0505") == 1);
        // Not hammered: the next draws neither decode, upload nor log it again.
        CHECK(c.IsTextureCached(19751, 1));
        CHECK(c.ResourceCached(19751));
        CHECK(UploadSolid(c, 19751, 10, 200, 30) == 0);
        CHECK(CountLines("0x0505") == 1);
        g_failUploads = false;
        c.EndFrame();
        GLuint tex = 0;
        for (int frame = 0; frame < 120 && !tex; ++frame) {
            Begin(c, 0, 0, 0);
            CHECK(c.ResourceCached(19751) == c.IsTextureCached(19751, 1));
            tex = UploadSolid(c, 19751, 10, 200, 30);
            if (tex) {
                c.SetMaterial(Textured(19751));
                DrawQuad(c);
            }
            c.EndFrame();
        }
        CHECK(tex != 0);
        EXPECT_PIXEL(Read(c), 32, 32, 10, 200, 30, __LINE__);

        // The base level fits. Adding the next smaller level needs new storage.
        for (bool cube : {false, true}) {
            TextureUploadDesc d{};
            d.cacheId = cube ? 19753 : 19752;
            d.width = d.height = 2;
            d.revision = d.numMips = 1;
            d.isCubemap = cube;
            std::array<std::uint8_t, 16> pixels{};
            for (auto& face : d.mips) {
                face[0] = {pixels.data(), 16, 2, 2};
                face[1] = {pixels.data(), 4, 1, 1};
            }
            const auto send = [&] { return cube ? c.UploadCubemap(d) : c.UploadTexture2D(d); };
            CHECK(send() != 0);
            d.revision = d.numMips = 2;
            g_failExtraMips = true;
            CHECK(send() == 0);
            g_failExtraMips = false;
            CHECK(!c.LookupTexture(d.cacheId));
            CHECK(c.IsTextureCached(d.cacheId, 2) && c.ResourceCached(d.cacheId));
            for (int frame = 0; frame < 60; ++frame) {
                Begin(c, 0, 0, 0);
                c.EndFrame();
            }
            CHECK(!c.IsTextureCached(d.cacheId, 2) && !c.ResourceCached(d.cacheId));
            CHECK(send() != 0 && c.IsTextureCached(d.cacheId, 2));
        }

        // Buffers: nothing may be drawn from storage that was never allocated.
        const std::vector<std::uint8_t> bytes(64, 0);
        const std::vector<std::uint8_t> big(9u * 1024u * 1024u, 0);
        std::int32_t offset = -1;
        const GLuint ringBefore = c.UploadDynamicVertexBuffer(bytes.data(), bytes.size(), &offset);
        CHECK(ringBefore != 0);
        g_failUploads = true;
        CHECK(c.UploadVertexBuffer(501, 1, bytes.data(), bytes.size()) == 0);
        CHECK(!c.IsBufferCached(501, 1, false, bytes.size()));
        CHECK(c.UploadIndexBuffer(502, 1, bytes.data(), bytes.size(), 2) == 0);
        CHECK(!c.IsBufferCached(502, 1, true, bytes.size()));
        CHECK(!c.ResourceCached(501) && !c.ResourceCached(502));
        CHECK(!c.LookupBuffer(501, false) && !c.LookupBuffer(502, true));
        CHECK(c.UploadDynamicVertexBuffer(big.data(), big.size(), &offset) == 0);
        CHECK(c.UploadDynamicIndexBuffer(big.data(), big.size(), 2, &offset) == 0);
        // Small uploads still fit in the slot the ring stayed on.
        CHECK(c.UploadDynamicVertexBuffer(bytes.data(), bytes.size(), &offset) == ringBefore);
        g_failUploads = false;
        CHECK(c.UploadVertexBuffer(501, 1, bytes.data(), bytes.size()) != 0);
        CHECK(c.IsBufferCached(501, 1, false, bytes.size()));
        CHECK(c.UploadIndexBuffer(502, 1, bytes.data(), bytes.size(), 2) != 0);
        CHECK(c.IsBufferCached(502, 1, true, bytes.size()));
        CHECK(c.ResourceCached(501) && c.ResourceCached(502));
        CHECK(c.UploadDynamicVertexBuffer(big.data(), big.size(), &offset) != 0 && offset == 0);
        CHECK(c.UploadDynamicIndexBuffer(big.data(), big.size(), 2, &offset) != 0 && offset == 0);
        // The other slots still have to grow, and that can fail too.
        g_failUploads = true;
        CHECK(c.UploadDynamicVertexBuffer(big.data(), big.size(), &offset) == 0);
        CHECK(c.UploadDynamicIndexBuffer(big.data(), big.size(), 2, &offset) == 0);
        g_failUploads = false;
        for (int slot = 0; slot < 4; ++slot) {
            CHECK(c.UploadDynamicVertexBuffer(big.data(), big.size(), &offset) != 0 && offset == 0);
            CHECK(c.UploadDynamicIndexBuffer(big.data(), big.size(), 2, &offset) != 0 &&
                  offset == 0);
        }
        CHECK(gl.GetError() == 0);
        c.Shutdown();

        // There may be no room for the ring right from the start.
        g_failUploads = true;
        g_failFrom = 1 << 20;
        CHECK(c.Init(&FaultyProc));
        CHECK(c.UploadDynamicVertexBuffer(bytes.data(), bytes.size(), &offset) == 0);
        CHECK(c.UploadDynamicIndexBuffer(bytes.data(), bytes.size(), 2, &offset) == 0);
        g_failUploads = false;
        g_failFrom = 0;
        CHECK(c.UploadDynamicVertexBuffer(bytes.data(), bytes.size(), &offset) != 0 && !offset);
        CHECK(c.UploadDynamicIndexBuffer(bytes.data(), bytes.size(), 2, &offset) != 0 && !offset);
        CHECK(gl.GetError() == 0);
        c.Shutdown();
    }
    g_allLines.clear();
}

GLenum g_fakeStagingPoll = GL_ALREADY_SIGNALED;
unsigned g_fakeStagingMaps = 0, g_fakeStagingSyncDeletes = 0;
unsigned g_fakePersistentAllocations = 0, g_fakePersistentMaps = 0, g_fakeStagingUnmaps = 0;
unsigned g_failPersistentMapAt = 0;
GLint g_fakeStagingMinorVersion = 3;
bool g_fakeStagingStorageProc = false, g_fakeStagingStorageExt = false;
constexpr std::size_t kTestStagingCapacity = 1024 * 1024;
constexpr GLbitfield kPersistentMapFlags =
    GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
void* StreamingFakeProc(const char* name) {
    static const GLApi fake = [] {
        GLApi api = FakeGL();
        api.GetIntegerv = [](GLenum name, GLint* out) {
            *out = name == GL_MAJOR_VERSION ? 4 :
                name == GL_MINOR_VERSION ? g_fakeStagingMinorVersion :
                name == GL_NUM_EXTENSIONS && g_fakeStagingStorageExt ? 1 : 0;
        };
        api.GetStringi = [](GLenum, GLuint) {
            return reinterpret_cast<const GLubyte*>("GL_ARB_buffer_storage");
        };
        api.MapBufferRange = [](GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield flags)
            -> void* {
            CHECK(target == GL_PIXEL_UNPACK_BUFFER && offset == 0);
            if (flags & GL_MAP_PERSISTENT_BIT) {
                static std::array<std::uint8_t, kTestStagingCapacity> mapped{};
                CHECK(flags == kPersistentMapFlags);
                CHECK(length == static_cast<GLsizeiptr>(mapped.size()));
                return ++g_fakePersistentMaps == g_failPersistentMapAt ? nullptr : mapped.data();
            }
            static std::array<std::uint8_t, 64> bytes{};
            CHECK(flags == (GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT));
            CHECK(length > 0 && length <= static_cast<GLsizeiptr>(bytes.size()));
            ++g_fakeStagingMaps;
            return bytes.data();
        };
        api.UnmapBuffer = [](GLenum target) {
            CHECK(target == GL_PIXEL_UNPACK_BUFFER);
            ++g_fakeStagingUnmaps;
            return GL_TRUE;
        };
        api.FenceSync = [](GLenum condition, GLbitfield flags) {
            CHECK(condition == GL_SYNC_GPU_COMMANDS_COMPLETE && flags == 0);
            return reinterpret_cast<GLsync>(static_cast<std::uintptr_t>(gNextGlId++));
        };
        api.ClientWaitSync = [](GLsync fence, GLbitfield flags, GLuint64 timeout) {
            CHECK(fence && flags == GL_SYNC_FLUSH_COMMANDS_BIT && timeout == 0);
            return g_fakeStagingPoll;
        };
        api.DeleteSync = [](GLsync fence) {
            CHECK(fence);
            ++g_fakeStagingSyncDeletes;
        };
        return api;
    }();
    if (std::strcmp(name, "glBufferStorage") == 0 && g_fakeStagingStorageProc) {
        static const decltype(GLApi::BufferStorage) allocate =
            [](GLenum target, GLsizeiptr length, const void* data, GLbitfield flags) {
                CHECK(target == GL_PIXEL_UNPACK_BUFFER &&
                      length == static_cast<GLsizeiptr>(kTestStagingCapacity));
                CHECK(!data && flags == (kPersistentMapFlags | GL_CLIENT_STORAGE_BIT));
                ++g_fakePersistentAllocations;
            };
        return reinterpret_cast<void*>(allocate);
    }
    return FindGLProc(fake, name);
}

void CheckStreamedTexturePixels(UrGLBackend& c, GLuint externalPbo, std::uint64_t& nextId,
                                bool checkRevision = false) {
    using Status = UrGLBackend::StreamResult;
    using ReadTextureFn = void(URGL_APIENTRY*)(GLenum, GLint, GLenum, GLenum, void*);
    const auto readTexture = reinterpret_cast<ReadTextureFn>(GetGLProc("glGetTexImage"));
    CHECK(readTexture != nullptr);
    if (!readTexture) return;
    for (TexFormat format : {TexFormat::RGBA8, TexFormat::BC4, TexFormat::BC5, TexFormat::BC7,
                             TexFormat::DXT1, TexFormat::DXT3, TexFormat::DXT5}) {
        const bool s3tc = format == TexFormat::DXT1 || format == TexFormat::DXT3 ||
                          format == TexFormat::DXT5;
        if (s3tc && !c.SupportsS3tc()) continue;
        const bool compressed = format != TexFormat::RGBA8;
        const std::size_t blockBytes = format == TexFormat::BC4 || format == TexFormat::DXT1
            ? 8 : 16;
        constexpr int levels = 4;
        std::array<std::vector<std::uint8_t>, levels> source;
        TextureUploadDesc d{};
        d.cacheId = nextId++;
        d.revision = 1;
        d.width = 9;
        d.height = 11;
        d.numMips = levels;
        d.format = format;
        d.uClamp = TexClamp::Clamp;

        std::size_t totalBytes = 0;
        for (int m = 0; m < levels; ++m) {
            const int w = std::max(1, d.width >> m);
            const int h = std::max(1, d.height >> m);
            auto& data = source[static_cast<std::size_t>(m)];
            if (compressed) {
                const int blocks = ((w + 3) / 4) * ((h + 3) / 4);
                data.assign(static_cast<std::size_t>(blocks) * blockBytes, 0);
                for (int i = 0; i < blocks; ++i) {
                    auto* block = data.data() + static_cast<std::size_t>(i) * blockBytes;
                    const auto color = static_cast<std::uint8_t>(40 + i * 13 + m * 10);
                    block[0] = color;
                    block[1] = static_cast<std::uint8_t>(25 + m * 36);
                    if (format == TexFormat::BC7) {
                        block[0] = 0x40; // mode 6
                        block[2] = color;
                    } else if (blockBytes == 16) {
                        block[8] = color;
                        block[9] = static_cast<std::uint8_t>(125 - m * 20);
                    }
                }
            } else {
                data.resize(static_cast<std::size_t>(w * h) * 4);
                for (std::size_t i = 0; i < data.size(); ++i)
                    data[i] = static_cast<std::uint8_t>((i * 31 + m * 23) % 256);
            }
            d.mips[0][m] = {data.data(), data.size(), w, h};
            totalBytes += data.size();
        }
        const GLuint control = c.UploadTexture2D(d);
        CHECK(control != 0);

        d.cacheId = nextId++;
        const std::size_t budget = compressed ? 3 * blockBytes + 5 : 53;
        const unsigned allocationsBefore = g_streamAllocations;
        std::size_t sent = 0;
        auto status = Status::Pending;
        int steps = 0;
        const auto getInteger = [](GLenum state) {
            GLint value = 0;
            gl.GetIntegerv(state, &value);
            return value;
        };
        while (status == Status::Pending && steps < 256) {
            CHECK(!c.ResourceCached(d.cacheId));
            CHECK(!c.LookupTexture(d.cacheId) && !c.IsTextureCached(d.cacheId, d.revision));
            Begin(c, 0, 0, 0);
            const auto previousBinding = getInteger(GL_TEXTURE_BINDING_2D);
            gl.BindTexture(GL_TEXTURE_2D, control);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 8);
            gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 16);
            gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 1);
            gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 2);
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, externalPbo);

            // The description is resupplied every frame with fresh, short-lived byte storage.
            const auto bytesThisFrame = source;
            for (int m = 0; m < levels; ++m)
                d.mips[0][m].data = bytesThisFrame[static_cast<std::size_t>(m)].data();
            g_streamBytes = 0;
            status = c.StreamTexture2D(d, budget);
            CHECK(g_streamBytes <= budget);
            // This tight test loop has no display interval. Let a real transfer
            // finish when a nonblocking fence poll made no progress.
            if (status == Status::Pending && !g_streamBytes) gl.Finish();
            sent += g_streamBytes;
            ++steps;
            CHECK(getInteger(GL_TEXTURE_BINDING_2D) == static_cast<GLint>(control));
            CHECK(getInteger(GL_UNPACK_ALIGNMENT) == 8);
            CHECK(getInteger(GL_UNPACK_ROW_LENGTH) == 16);
            CHECK(getInteger(GL_UNPACK_SKIP_ROWS) == 1);
            CHECK(getInteger(GL_UNPACK_SKIP_PIXELS) == 2);
            CHECK(getInteger(GL_PIXEL_UNPACK_BUFFER_BINDING) == static_cast<GLint>(externalPbo));
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            gl.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousBinding));
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            c.EndFrame();
        }
        CHECK(steps > 1 && status == Status::Ready && sent == totalBytes);
        CHECK(g_streamAllocations == allocationsBefore + 1);
        const GLuint streamed = c.LookupTexture(d.cacheId);
        CHECK(streamed != 0 && c.ResourceCached(d.cacheId) && c.IsTextureCached(d.cacheId, 1));
        if (!control || !streamed) continue;

        GLint previous = 0, packAlignment = 4;
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        gl.GetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
        gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
        for (int m = 0; m < levels; ++m) {
            const auto size = static_cast<std::size_t>(d.mips[0][m].width * d.mips[0][m].height) * 4;
            std::vector<std::uint8_t> expected(size), actual(size);
            gl.BindTexture(GL_TEXTURE_2D, control);
            readTexture(GL_TEXTURE_2D, m, GL_BGRA, GL_UNSIGNED_BYTE, expected.data());
            gl.BindTexture(GL_TEXTURE_2D, streamed);
            readTexture(GL_TEXTURE_2D, m, GL_BGRA, GL_UNSIGNED_BYTE, actual.data());
            CHECK(actual == expected);
            if (!compressed) CHECK(actual == source[static_cast<std::size_t>(m)]);
        }
        // A later full upload must replace immutable storage. If a mip fails,
        // callers must still be able to read the previous complete revision.
        if (checkRevision && (format == TexFormat::RGBA8 || format == TexFormat::BC4)) {
            const auto pixels = [&](GLuint handle) {
                std::vector<std::uint8_t> result(static_cast<std::size_t>(d.width * d.height) * 4);
                gl.BindTexture(GL_TEXTURE_2D, handle);
                readTexture(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_BYTE, result.data());
                return result;
            };
            const auto before = pixels(streamed);
            for (int m = 0; m < levels; ++m) {
                auto& data = source[static_cast<std::size_t>(m)];
                data[0] ^= 0xff;
                d.mips[0][m].data = data.data();
            }
            d.revision = 2;
            if (!compressed) {
                g_failExtraMips = true;
                CHECK(!c.UploadTexture2D(d));
                g_failExtraMips = false;
                CHECK(c.IsTextureCached(d.cacheId, 1) && !c.IsTextureCached(d.cacheId, 2));
                CHECK(c.LookupTexture(d.cacheId) == streamed && pixels(streamed) == before);
            }
            const GLuint updated = c.UploadTexture2D(d);
            CHECK(updated && updated != streamed && c.IsTextureCached(d.cacheId, 2));
            CHECK(!c.IsTextureCached(d.cacheId, 1) && c.LookupTexture(d.cacheId) == updated);
            if (updated) {
                const auto after = pixels(updated);
                CHECK(after != before);
                if (!compressed) CHECK(after == source[0]);
            }
        }
        gl.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
        gl.PixelStorei(GL_PACK_ALIGNMENT, packAlignment);
        CHECK(gl.GetError() == 0);
    }
}

void CheckCompressedUploads(UrGLBackend& c, GLuint externalPbo, std::uint64_t& nextId) {
    using ReadFn = void(URGL_APIENTRY*)(GLenum, GLint, void*);
    const auto read = reinterpret_cast<ReadFn>(GetGLProc("glGetCompressedTexImage"));
    CHECK(read != nullptr);
    if (!read) return;
    using Status = UrGLBackend::StreamResult;
    TextureUploadDesc d{};
    d.revision = 1;
    d.width = d.height = 64;
    d.numMips = 2;
    d.format = TexFormat::BC5;
    std::array<std::uint8_t, 4096> base{};
    std::array<std::uint8_t, 1024> tail{};
    d.mips[0][0] = {base.data(), base.size(), 64, 64};
    d.mips[0][1] = {tail.data(), tail.size(), 32, 32};

    gl.Finish();
    const auto fences = g_uploadFences;
    std::array<GLuint, 3> textures{};
    for (unsigned i = 0; i < textures.size(); ++i) {
        d.cacheId = nextId++;
        base.fill(static_cast<std::uint8_t>(11 + i));
        tail.fill(static_cast<std::uint8_t>(91 + i));
        textures[i] = c.UploadTexture2D(d);
        CHECK(textures[i] != 0);
        GLint binding = -1;
        gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &binding);
        CHECK(binding == 0);
        g_holdUploadFences = true;
    }
    // The third upload must fall back immediately. Sidecars still have a slot.
    CHECK(g_uploadFences == fences + 2);
    d.cacheId = nextId++;
    CHECK(c.StreamTexture2D(d, 4096) == Status::Pending);
    CHECK(g_uploadFences == fences + 3);
    // Slot zero is busy. A failed poll of the independent upload in slot
    // one may retire that slot, but must not cancel the first stream batch.
    g_failUploadPollAt = 2;
    CHECK(c.StreamTexture2D(d, 4096) == Status::Pending);
    CHECK(g_failUploadPollAt == 0);
    g_failUploadPollAt = 0;
    g_holdUploadFences = false;
    gl.Finish();
    CHECK(c.StreamTexture2D(d, 8192) == Status::Ready);
    for (unsigned i = 0; i < textures.size(); ++i) {
        gl.BindTexture(GL_TEXTURE_2D, textures[i]);
        decltype(base) actualBase{};
        decltype(tail) actualTail{};
        read(GL_TEXTURE_2D, 0, actualBase.data());
        read(GL_TEXTURE_2D, 1, actualTail.data());
        base.fill(static_cast<std::uint8_t>(11 + i));
        tail.fill(static_cast<std::uint8_t>(91 + i));
        CHECK(actualBase == base && actualTail == tail);
    }
    gl.BindTexture(GL_TEXTURE_2D, 0);

    // A caller-owned unpack buffer makes the input pointer a byte offset.
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, externalPbo);
    gl.BufferData(GL_PIXEL_UNPACK_BUFFER, base.size() + 16, nullptr, GL_STREAM_DRAW);
    gl.BufferSubData(GL_PIXEL_UNPACK_BUFFER, 16, base.size(), base.data());
    d.cacheId = nextId++;
    d.numMips = 1;
    d.mips[0][0].data = reinterpret_cast<const void*>(16);
    const auto fromOffset = c.UploadTexture2D(d);
    CHECK(fromOffset != 0);
    GLint binding = 0;
    gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &binding);
    CHECK(binding == static_cast<GLint>(externalPbo));
    CHECK(g_uploadFences == fences + 4);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    gl.BindTexture(GL_TEXTURE_2D, fromOffset);
    decltype(base) data{};
    read(GL_TEXTURE_2D, 0, data.data());
    CHECK(data == base);
    gl.BindTexture(GL_TEXTURE_2D, 0);

    d.cacheId = nextId++;
    d.mips[0][0].data = base.data();
    g_failStreamFence = true;
    const auto unfenced = c.UploadTexture2D(d);
    g_failStreamFence = false;
    CHECK(unfenced && c.LookupTexture(d.cacheId) == unfenced);
    CHECK(g_uploadFences == fences + 5);
    CHECK(g_injectedError == 0 && gl.GetError() == 0);
}

void TestStreamedTextures(UrGLBackend&) {
    using Status = UrGLBackend::StreamResult;
    g_allLines.clear();
    UrGLBackend c(&CaptureAll);
    CHECK(c.Init(&FaultyProc));
    GLuint externalPbo = 0;
    gl.GenBuffers(1, &externalPbo);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, externalPbo);
    gl.BufferData(GL_PIXEL_UNPACK_BUFFER, 256, nullptr, GL_STREAM_DRAW);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    constexpr std::uint64_t idBase = 0xF5DC000000000000ull;
    std::uint64_t nextId = idBase;
    CheckStreamedTexturePixels(c, externalPbo, nextId, true);
    CHECK(CountLines("0x0505") == 1); // injected failure replacing an immutable texture
    g_allLines.clear();

    GLint major = 0, minor = 0, extensionCount = 0;
    gl.GetIntegerv(GL_MAJOR_VERSION, &major);
    gl.GetIntegerv(GL_MINOR_VERSION, &minor);
    gl.GetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
    bool supportsStorage = major > 4 || (major == 4 && minor >= 4);
    for (GLint i = 0; i < extensionCount && !supportsStorage; ++i) {
        const auto* ext = reinterpret_cast<const char*>(gl.GetStringi(GL_EXTENSIONS, i));
        supportsStorage = ext && std::strcmp(ext, "GL_ARB_buffer_storage") == 0;
    }
    if (supportsStorage && gl.BufferStorage) {
        c.Shutdown();
        CHECK(c.Init(&FaultyProc));
        const auto persistentMaps = g_realPersistentStagingMaps;
        const auto transientMaps = g_realTransientStagingMaps;
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, externalPbo);
        c.WarmupTextureStreaming();
        GLint binding = 0;
        gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &binding);
        CHECK(binding == static_cast<GLint>(externalPbo));
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        CheckStreamedTexturePixels(c, externalPbo, nextId);
        CHECK(g_realPersistentStagingMaps == persistentMaps + 3);
        CHECK(g_realTransientStagingMaps == transientMaps);
        c.Shutdown();
        CHECK(c.Init(&FaultyProc));
        c.WarmupTextureStreaming();
        // UT2004 starts geometry, textures and the scene before the first present.
        for (int i = 0; i < 3; ++i) Begin(c, 0, 0, 0);
        TextureUploadDesc loading{};
        loading.cacheId = nextId++;
        loading.revision = 1;
        loading.width = loading.height = 64;
        loading.numMips = 1;
        loading.format = TexFormat::BC5;
        std::array<std::uint8_t, 4096> pixels{};
        loading.mips[0][0] = {pixels.data(), pixels.size(), 64, 64};
        const auto fences = g_uploadFences;
        CHECK(c.UploadTexture2D(loading) != 0);
        CHECK(g_uploadFences == fences);
        g_injectedError = 0x0500; // still checked at the first EndFrame
        c.EndFrame();
        CHECK(g_injectedError == 0);
        Begin(c, 0, 0, 0);
        c.EndFrame();
        CheckCompressedUploads(c, externalPbo, nextId);
        CHECK(CountLines("0x0505") == 1); // failed fence after a successful upload
        g_allLines.clear();
        // Lose the first slot, then fail either step of its replacement.
        // Read every streamed mip back through the real GL implementation.
        for (bool failStorage : {false, true}) {
            c.Shutdown();
            CHECK(c.Init(&FaultyProc));
            c.WarmupTextureStreaming();
            TextureUploadDesc lost{};
            std::array<std::uint8_t, 16> data{};
            lost.cacheId = nextId++;
            lost.width = lost.height = 2;
            lost.revision = lost.numMips = 1;
            lost.mips[0][0] = {data.data(), data.size(), 2, 2};
            g_failStreamFence = true;
            CHECK(c.StreamTexture2D(lost, 16) == Status::Failed);
            g_failStreamFence = false;
            const auto before = g_realTransientStagingMaps;
            g_failBufferStorage = failStorage;
            g_failPersistentOnly = !failStorage;
            CheckStreamedTexturePixels(c, externalPbo, nextId);
            g_failBufferStorage = g_failPersistentOnly = false;
            CHECK(g_realTransientStagingMaps > before);
        }
        CHECK(CountLines("0x0505") == 4); // two lost fences and two failed replacements
        g_allLines.clear();
        c.Shutdown();
        CHECK(c.Init(&FaultyProc));
    }

    TextureUploadDesc d{};
    std::array<std::uint8_t, 16> pixels{};
    d.cacheId = nextId++;
    d.width = d.height = 2;
    d.revision = d.numMips = 1;
    d.mips[0][0] = {pixels.data(), pixels.size(), 2, 2};

    CHECK(c.StreamTexture2D(d, 7) == Status::Failed);
    auto malformed = d;
    malformed.mips[0][0].size--;
    CHECK(c.StreamTexture2D(malformed, 16) == Status::Failed);
    CHECK(!c.ResourceCached(d.cacheId));

    const GLuint priorBinding = UploadSolid(c, nextId++, 20, 40, 60);
    CHECK(priorBinding != 0);
    gl.BindTexture(GL_TEXTURE_2D, priorBinding);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 8);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 10);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, externalPbo);
    const auto checkBindings = [priorBinding, externalPbo] {
        GLint value = 0;
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &value);
        CHECK(value == static_cast<GLint>(priorBinding));
        gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &value);
        CHECK(value == 8);
        gl.GetIntegerv(GL_UNPACK_ROW_LENGTH, &value);
        CHECK(value == 10);
        gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &value);
        CHECK(value == static_cast<GLint>(externalPbo));
    };

    g_failStreamStorage = true;
    CHECK(c.StreamTexture2D(d, 8) == Status::Failed);
    g_failStreamStorage = false;
    checkBindings();
    CHECK(!c.ResourceCached(d.cacheId));
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    g_failStreamUpdate = true;
    CHECK(c.StreamTexture2D(d, 8) == Status::Failed);
    g_failStreamUpdate = false;
    checkBindings();
    CHECK(!c.ResourceCached(d.cacheId));
    g_failStagingMap = true;
    CHECK(c.StreamTexture2D(d, 16) == Status::Failed);
    g_failStagingMap = false;
    checkBindings();
    g_failStreamFence = true;
    CHECK(c.StreamTexture2D(d, 16) == Status::Failed);
    g_failStreamFence = false;
    checkBindings();
    CHECK(!c.ResourceCached(d.cacheId));

    auto status = c.StreamTexture2D(d, 16);
    CHECK(status == Status::Pending && !c.ResourceCached(d.cacheId));
    // The real fence is polled with a zero timeout. A busy loop can exhaust
    // thousands of attempts before the driver gets scheduled.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (status == Status::Pending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        status = c.StreamTexture2D(d, 16);
    }
    CHECK(status == Status::Ready && c.ResourceCached(d.cacheId));
    CHECK(CountLines("0x0505") == 4);
    checkBindings();
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    gl.DeleteBuffers(1, &externalPbo);
    CHECK(gl.GetError() == 0);
    c.Shutdown();
    g_allLines.clear();

    // Hold every fence unsignaled and verify a full staging ring skips a frame.
    CHECK(c.Init(&StreamingFakeProc));
    g_fakeStagingPoll = GL_TIMEOUT_EXPIRED;
    auto taller = d;
    std::array<std::uint8_t, 32> tallerPixels{};
    taller.cacheId = nextId++;
    taller.height = 4;
    taller.mips[0][0] = {tallerPixels.data(), tallerPixels.size(), 2, 4};
    const auto mapsBefore = g_fakeStagingMaps;
    for (int i = 0; i < 3; ++i) CHECK(c.StreamTexture2D(taller, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == mapsBefore + 3);
    CHECK(c.StreamTexture2D(taller, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == mapsBefore + 3 && !c.ResourceCached(taller.cacheId));
    g_fakeStagingPoll = GL_ALREADY_SIGNALED;
    CHECK(c.StreamTexture2D(taller, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == mapsBefore + 4 && !c.ResourceCached(taller.cacheId));
    g_fakeStagingPoll = GL_TIMEOUT_EXPIRED;
    CHECK(c.StreamTexture2D(taller, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == mapsBefore + 4 && !c.ResourceCached(taller.cacheId));
    g_fakeStagingPoll = GL_WAIT_FAILED;
    CHECK(c.StreamTexture2D(taller, 8) == Status::Failed);
    CHECK(!c.ResourceCached(taller.cacheId));
    g_fakeStagingPoll = GL_ALREADY_SIGNALED;
    c.Shutdown();

    // A fake context lets us check exact deletes when the real context would be gone.
    CHECK(c.Init(&StreamingFakeProc));
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    CHECK(!c.UploadTexture2D(d));
    auto other = d;
    other.cacheId = nextId++;
    CHECK(c.StreamTexture2D(other, 8) == Status::Failed);
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    CHECK(c.StreamTexture2D(d, 8) == Status::Ready);
    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    auto changed = other;
    ++changed.revision;
    CHECK(c.StreamTexture2D(changed, 8) == Status::Failed);
    CHECK(!c.ResourceCached(other.cacheId));
    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    int deletes = gGlDeletes;
    c.CancelStream();
    c.CancelStream();
    CHECK(gGlDeletes == deletes + 1 && !c.ResourceCached(other.cacheId));

    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    deletes = gGlDeletes;
    c.FlushResource(other.cacheId);
    CHECK(gGlDeletes == deletes + 1 && !c.ResourceCached(other.cacheId));
    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    deletes = gGlDeletes;
    const auto syncDeletes = g_fakeStagingSyncDeletes;
    c.FlushAllResources();
    CHECK(g_fakeStagingSyncDeletes == syncDeletes);
    CHECK(gGlDeletes == deletes + 2 && !c.ResourceCached(other.cacheId) &&
          !c.ResourceCached(d.cacheId));

    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    deletes = gGlDeletes;
    const auto lostContextSyncDeletes = g_fakeStagingSyncDeletes;
    CHECK(!c.Init(nullptr));
    CHECK(g_fakeStagingSyncDeletes == lostContextSyncDeletes);
    c.CancelStream();
    CHECK(!c.ResourceCached(other.cacheId) && gGlDeletes == deletes);
    CHECK(c.Init(&StreamingFakeProc));
    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    CHECK(c.StreamTexture2D(other, 8) == Status::Pending);
    CHECK(c.StreamTexture2D(other, 8) == Status::Ready);
    CHECK(c.ResourceCached(other.cacheId));
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    c.Shutdown();
    CHECK(!c.ResourceCached(other.cacheId) && !c.ResourceCached(d.cacheId));
    g_allLines.clear();
}

void TestPersistentTextureStaging(UrGLBackend&) {
    using Status = UrGLBackend::StreamResult;
    UrGLBackend c;
    TextureUploadDesc d{};
    std::array<std::uint8_t, 32> pixels{};
    d.cacheId = 0xF5DD000000000001ull;
    d.width = 2;
    d.height = 4;
    d.revision = d.numMips = 1;
    d.mips[0][0] = {pixels.data(), pixels.size(), 2, 4};

    // On GL 4.3, a loader symbol alone cannot authorize persistent mapping.
    g_fakeStagingMinorVersion = 3;
    g_fakeStagingStorageProc = true;
    g_fakeStagingStorageExt = false;
    CHECK(c.Init(&StreamingFakeProc));
    unsigned allocations = g_fakePersistentAllocations;
    c.WarmupTextureStreaming();
    CHECK(g_fakePersistentAllocations == allocations);
    auto transient = g_fakeStagingMaps;
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == transient + 1);
    c.Shutdown();

    // Advertised support with a missing entry point must still boot and use the fallback.
    g_fakeStagingStorageProc = false;
    g_fakeStagingStorageExt = true;
    CHECK(c.Init(&StreamingFakeProc));
    c.WarmupTextureStreaming();
    CHECK(g_fakePersistentAllocations == allocations);
    transient = g_fakeStagingMaps;
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == transient + 1);
    c.Shutdown();

    // Failing halfway through warmup discards even the successfully mapped first slot.
    g_fakeStagingStorageProc = true;
    CHECK(c.Init(&StreamingFakeProc));
    g_failPersistentMapAt = g_fakePersistentMaps + 2;
    auto deletes = gGlDeletes;
    c.WarmupTextureStreaming();
    CHECK(g_fakePersistentAllocations == allocations + 2 && gGlDeletes == deletes + 2);
    g_failPersistentMapAt = 0;
    allocations = g_fakePersistentAllocations;
    c.WarmupTextureStreaming();
    CHECK(g_fakePersistentAllocations == allocations);
    transient = g_fakeStagingMaps;
    CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
    CHECK(g_fakeStagingMaps == transient + 1);
    c.Shutdown();

    for (const bool core : {false, true}) {
        g_fakeStagingMinorVersion = core ? 4 : 3;
        g_fakeStagingStorageExt = !core;
        CHECK(c.Init(&StreamingFakeProc));
        allocations = g_fakePersistentAllocations;
        auto maps = g_fakePersistentMaps;
        transient = g_fakeStagingMaps;
        const auto unmaps = g_fakeStagingUnmaps;
        c.WarmupTextureStreaming();
        c.WarmupTextureStreaming();
        CHECK(g_fakePersistentAllocations == allocations + 3 && g_fakePersistentMaps == maps + 3);

        g_fakeStagingPoll = GL_TIMEOUT_EXPIRED;
        for (int i = 0; i < 3; ++i) CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
        CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
        CHECK(!c.ResourceCached(d.cacheId));
        const auto syncDeletes = g_fakeStagingSyncDeletes;
        deletes = gGlDeletes;
        c.FlushAllResources();
        CHECK(gGlDeletes == deletes + 1 && g_fakeStagingSyncDeletes == syncDeletes);
        CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
        CHECK(g_fakePersistentMaps == maps + 3 && g_fakeStagingMaps == transient);

        g_fakeStagingPoll = GL_ALREADY_SIGNALED;
        for (int i = 0; i < 4; ++i) CHECK(c.StreamTexture2D(d, 8) == Status::Pending);
        g_fakeStagingPoll = GL_TIMEOUT_EXPIRED;
        CHECK(c.StreamTexture2D(d, 8) == Status::Pending && !c.ResourceCached(d.cacheId));
        g_fakeStagingPoll = GL_ALREADY_SIGNALED;
        CHECK(c.StreamTexture2D(d, 8) == Status::Ready && c.ResourceCached(d.cacheId));
        CHECK(g_fakePersistentAllocations == allocations + 3);
        CHECK(g_fakePersistentMaps == maps + 3 && g_fakeStagingMaps == transient);
        CHECK(g_fakeStagingUnmaps == unmaps);

        // Lose a slot and fail its persistent replacement. The next texture
        // should finish via a transient map without losing its first batch.
        auto replacement = d;
        ++replacement.cacheId;
        CHECK(c.StreamTexture2D(replacement, 32) == Status::Pending);
        g_fakeStagingPoll = GL_WAIT_FAILED;
        CHECK(c.StreamTexture2D(replacement, 32) == Status::Failed);
        g_fakeStagingPoll = GL_ALREADY_SIGNALED;
        g_failPersistentMapAt = g_fakePersistentMaps + 1;
        CHECK(c.StreamTexture2D(replacement, 32) == Status::Pending);
        g_failPersistentMapAt = 0;
        CHECK(g_fakeStagingMaps == transient + 1 && g_fakeStagingUnmaps == unmaps + 1);
        CHECK(c.StreamTexture2D(replacement, 32) == Status::Ready && c.ResourceCached(replacement.cacheId));

        if (core) {
            deletes = gGlDeletes;
            const auto lostSyncDeletes = g_fakeStagingSyncDeletes;
            CHECK(!c.Init(nullptr));
            c.Shutdown();
            CHECK(gGlDeletes == deletes && g_fakeStagingSyncDeletes == lostSyncDeletes);
        } else {
            c.Shutdown();
            CHECK(!c.ResourceCached(d.cacheId));
        }
    }
    g_fakeStagingMinorVersion = 3;
    g_fakeStagingStorageProc = g_fakeStagingStorageExt = false;
}

// GTAO and SSR belong to the solid surfaces. Smoke, glass and coronas in front of them keep their
// own colour, and no surface gets the effects twice.
void TestEffectsStayBehindForeground(UrGLBackend& b) {
    const float kSpan = 96.0f;
    const auto solid = [] {
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.zTest = m.zWrite = true;
        return m;
    };
    const auto seeThrough = [](BlendMode mode) {
        MaterialDesc m = Flat(mode);
        m.zTest = true;
        return m;
    };
    const auto begin = [&](int msaa, bool gtao, bool ssr) {
        ResetPostEffects(b);
        b.SetMsaaSamples(msaa);
        b.SetGtao(gtao, 1.25f, 24.0f);
        b.SetSsr(ssr, 1.0f);
        Begin(b, 0, 0, 255);
        b.SetLighting(false, false, false, 0, false);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
    };
    // A wall with a step on the right: the wall is dark along x = 0, around pixel column 29.
    const auto corner = [&](std::uint32_t color) {
        b.SetMaterial(solid());
        DrawQuad(b, QuadDesc{-kSpan, -kSpan, kSpan, kSpan, 80.0f, color});
        DrawQuad(b, QuadDesc{0.0f, -kSpan, kSpan, kSpan, 66.0f, color});
    };
    const auto coverLowerHalf = [&](BlendMode mode, std::uint32_t color) {
        b.SetMaterial(seeThrough(mode));
        DrawQuad(b, QuadDesc{-kSpan, -kSpan, kSpan, 0.0f, 40.0f, color});
    };
    constexpr std::uint64_t kBlackTex = 19781, kGrayTex = 19782, kShineTex = 19783;
    CHECK(UploadSolid(b, kBlackTex, 0, 0, 0) != 0);
    CHECK(UploadSolid(b, kGrayTex, 128, 128, 128) != 0);
    CHECK(UploadSolid(b, kShineTex, 64, 64, 64) != 0);
    constexpr std::uint32_t kGray = 0xff808080u;
    constexpr int kTop = 20;    // not covered
    constexpr int kBottom = 44; // covered

    for (int msaa : {0, 4}) {
        begin(msaa, true, false);
        corner(kGray);
        b.EndFrame();
        const Image bare = Read(b);
        const int dark = bare.At(29, kBottom).r;
        CHECK(dark < 110);
        CHECK(Near(bare.At(29, kTop).r, dark, 1));

        const struct {
            BlendMode mode;
            std::uint32_t color;
            int expected;
        } covers[] = {
            {BlendMode::AlphaBlend, 0xffffffffu, 255},
            {BlendMode::AlphaBlend, 0x80ffffffu, 128 + dark * 127 / 255},
            {BlendMode::Premultiplied, 0xffc0c0c0u, 192},
            {BlendMode::AlphaModulate, 0xffc0c0c0u, 192},
            {BlendMode::Additive, 0xff404040u, dark + 64},
            {BlendMode::Brighten, 0xff404040u, dark + 64},
        };
        for (const auto& cover : covers) {
            begin(msaa, true, false);
            corner(kGray);
            coverLowerHalf(cover.mode, cover.color);
            b.EndFrame();
            const Image img = Read(b);
            EXPECT_PIXEL(img, 29, kBottom, cover.expected, cover.expected, cover.expected,
                         __LINE__, 2);
            CHECK(Near(img.At(29, kTop).r, dark, 1)); // the bare part keeps its contact shadow
        }

        // A Shader that only darkens or modulates can still add a shine or a glow of its own.
        for (const BlendMode mode : {BlendMode::Darken, BlendMode::Modulate}) {
            for (const bool shine : {true, false}) {
                // Neither surface changes what is behind it.
                MaterialDesc m = Textured(mode == BlendMode::Darken ? kBlackTex : kGrayTex);
                m.mode = MaterialMode::Shader;
                m.blendMode = mode;
                m.zTest = m.overlayPassTwoSided = true;
                m.useVertexColor = false;
                m.stages[shine ? 2 : 4].texCacheId = kShineTex;
                m.stages[shine ? 2 : 4].isValid = true;
                (shine ? m.specularPass : m.selfIllumPass) = true;
                begin(msaa, true, false);
                corner(kGray);
                b.SetMaterial(m);
                DrawQuad(b, QuadDesc{-kSpan, -kSpan, kSpan, 0.0f, 40.0f});
                b.EndFrame();
                const int expected = shine ? dark + 64 : 64;
                EXPECT_PIXEL(Read(b), 29, kBottom, expected, expected, expected, __LINE__, 2);
            }
        }

        // Screen-space sprites (coronas) come without a perspective transform.
        begin(msaa, true, false);
        corner(kGray);
        b.PushState();
        b.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        b.SetMaterial(Flat(BlendMode::Additive));
        DrawQuad(b, QuadDesc{-1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 0xff404040u});
        b.PopState();
        b.EndFrame();
        const Image corona = Read(b);
        EXPECT_PIXEL(corona, 29, kBottom, dark + 64, dark + 64, dark + 64, __LINE__, 2);
        CHECK(Near(corona.At(29, kTop).r, dark, 1));

        // Solid geometry after the see-through draw still gets its own contact shadows, and the
        // surfaces that already have theirs do not get darker. A read in mid-frame agrees.
        const auto lateBox = [&] {
            b.SetMaterial(solid());
            DrawQuad(b, QuadDesc{-40.0f, 5.0f, -20.0f, 40.0f, 50.0f, kGray});
            DrawQuad(b, QuadDesc{-24.0f, 4.0f, -16.0f, 32.0f, 40.0f, kGray});
        };
        begin(msaa, true, false);
        corner(kGray);
        lateBox();
        b.EndFrame();
        const Image solidOnly = Read(b);
        begin(msaa, true, false);
        corner(kGray);
        coverLowerHalf(BlendMode::AlphaBlend, 0xffffffffu);
        lateBox();
        const Image midFrame = Read(b);
        b.EndFrame();
        const Image lateSolid = Read(b);
        int darkest = 255;
        for (int y = 2; y < 28; ++y) {
            for (int x = 2; x < 62; ++x) {
                darkest = std::min<int>(darkest, solidOnly.At(x, y).r);
                // The wall does not get the shadow of a box that came later, hence the tolerance.
                CHECK(Near(lateSolid.At(x, y).r, solidOnly.At(x, y).r, 4));
                CHECK(Near(midFrame.At(x, y).r, lateSolid.At(x, y).r, 1));
            }
        }
        CHECK(darkest < 110);
        CHECK(solidOnly.At(11, 14).r < 120); // the late box has a corner of its own
        EXPECT_PIXEL(lateSolid, 29, kBottom, 255, 255, 255, __LINE__, 1);
        EXPECT_PIXEL(midFrame, 29, kBottom, 255, 255, 255, __LINE__, 1);

        // Smoke in front of the late box is not darkened by the shadows of the box either.
        begin(msaa, true, false);
        corner(kGray);
        coverLowerHalf(BlendMode::AlphaBlend, 0xffffffffu);
        lateBox();
        MaterialDesc smoke = seeThrough(BlendMode::AlphaBlend);
        smoke.softParticle = true;
        b.SetMaterial(smoke);
        DrawQuad(b, QuadDesc{-30.0f, 0.0f, 0.0f, 30.0f, 30.0f, 0xffffffffu});
        b.EndFrame();
        EXPECT_PIXEL(Read(b), 11, 14, 255, 255, 255, __LINE__, 1);
    }

    // The effects read their pictures from texture units 0 to 3. The next surface gets its own
    // back: a shine whose mask, in unit 3, hides it.
    constexpr std::uint64_t kMaskTex = 19784;
    const std::vector<std::uint8_t> hidden(4 * 4 * 4, 0);
    CHECK(Upload(b, kMaskTex, 4, 4, TexFormat::RGBA8, hidden.data(), hidden.size()) != 0);
    MaterialDesc shiny = Textured(kGrayTex);
    shiny.mode = MaterialMode::Shader;
    shiny.zTest = shiny.zWrite = true;
    shiny.useVertexColor = false;
    shiny.stages[2].texCacheId = kShineTex;
    shiny.stages[3].texCacheId = kMaskTex;
    shiny.stages[2].isValid = shiny.stages[3].isValid = true;
    begin(0, true, false);
    b.SetMaterial(shiny);
    DrawQuad(b, QuadDesc{-kSpan, -kSpan, 0.0f, kSpan, 80.0f});
    coverLowerHalf(BlendMode::Additive, 0xff000000u);
    b.SetMaterial(shiny);
    DrawQuad(b, QuadDesc{0.0f, -kSpan, kSpan, kSpan, 80.0f});
    b.EndFrame();
    const Image twoHalves = Read(b);
    EXPECT_PIXEL(twoHalves, 16, kTop, 128, 128, 128, __LINE__, 1);
    EXPECT_PIXEL(twoHalves, 48, kTop, 128, 128, 128, __LINE__, 1);

    // A see-through draw before any solid one, and one that belongs to the sky zone's camera,
    // must not use up the effects.
    for (const bool skyCamera : {false, true}) {
        begin(0, true, false);
        b.SetMaterial(solid());
        if (skyCamera) DrawQuad(b, QuadDesc{-kSpan, -kSpan, kSpan, kSpan, 80.0f, kGray});
        b.PushState();
        if (skyCamera) {
            Mat4 view = Mat4::Identity();
            view.m[12] = 5000.0f;
            b.SetTransform(TransformType::WorldToCamera, view);
            Mat4 model = Mat4::Identity();
            model.m[12] = -5000.0f;
            b.SetTransform(TransformType::LocalToWorld, model);
        }
        coverLowerHalf(BlendMode::Additive, 0xff000000u);
        b.PopState();
        corner(kGray);
        b.EndFrame();
        CHECK(Read(b).At(29, kTop).r < 110);
    }

    // SSR: a white cover over a mirror floor stays white; the floor around it, and a mirror drawn
    // later, still reflect the red wall.
    CHECK(UploadSolid(b, 401, 32, 32, 32) != 0);
    const auto mirror = [&](float x0, float x1, float y) {
        MaterialDesc m = Textured(401);
        m.zTest = m.zWrite = m.twoSided = true;
        m.hasPbrOrm = m.hasPbrRm = true;
        m.ormChannels = 0;
        m.roughness = 0.05f;
        m.metallic = 1.0f;
        b.SetMaterial(m);
        const auto v = [&](float x, float z) {
            return Vertex{{x, y, z}, {0.0f, 1.0f, 0.0f}, kWhite, {0.5f, 0.5f}};
        };
        DrawTriangles(b, {v(x0, 20.0f), v(x1, 20.0f), v(x1, 80.0f),
                          v(x0, 20.0f), v(x1, 80.0f), v(x0, 80.0f)});
    };
    for (int msaa : {0, 4}) {
        begin(msaa, false, true);
        b.SetMaterial(solid());
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        mirror(-100.0f, 0.0f, -10.0f);
        b.SetMaterial(seeThrough(BlendMode::AlphaBlend));
        DrawQuad(b, QuadDesc{-20.0f, -20.0f, -5.0f, 20.0f, 15.0f, 0xffffffffu});
        mirror(0.0f, 100.0f, -10.0f);
        b.EndFrame();
        const Image img = Read(b);
        EXPECT_PIXEL(img, 12, 44, 255, 255, 255, __LINE__, 1); // cover
        CHECK(img.At(26, 44).r > img.At(26, 44).g + 40);        // first mirror
        CHECK(img.At(48, 44).r > img.At(48, 44).g + 40);        // later mirror

        // After the first transparent mesh, finish the second mirror before drawing the
        // surface and its shine. Letting the shine go first stalls some AMD drivers.
        begin(msaa, false, true);
        b.SetMaterial(solid());
        DrawQuad(b, QuadDesc{-100.0f, -10.0f, 100.0f, 100.0f, 80.0f, kRed});
        mirror(-100.0f, 0.0f, -10.0f);
        coverLowerHalf(BlendMode::Additive, 0xff000000u);
        mirror(0.0f, 100.0f, -10.0f);
        MaterialDesc overlay = Textured(kBlackTex);
        overlay.mode = MaterialMode::Shader;
        overlay.blendMode = BlendMode::AlphaBlend;
        overlay.zTest = overlay.overlayPassTwoSided = true;
        overlay.zWrite = overlay.useVertexColor = false;
        overlay.stages[2].texCacheId = kShineTex;
        overlay.stages[2].isValid = overlay.specularPass = true;
        b.SetMaterial(overlay);
        const int beforeOverlay = g_drawArraysCalls;
        DrawQuad(b, QuadDesc{5.0f, -20.0f, 20.0f, 20.0f, 15.0f});
        CHECK(g_drawArraysCalls - beforeOverlay > 2); // SSR plus the two Shader draws
        b.EndFrame();
        const Image covered = Read(b);
        EXPECT_PIXEL(covered, 48, 44, 64, 64, 64, __LINE__, 2);
        CHECK(covered.At(26, 44).r > covered.At(26, 44).g + 40);
        CHECK(covered.At(38, 44).r > covered.At(38, 44).g + 40);
    }
    ResetPostEffects(b);
}

// Solid things that appear after the first see-through draw get a GTAO pass that skips the parts of
// the screen without a change. What they look like must not depend on that: compare every pixel of
// theirs with a frame that has nothing see-through and so just one pass over everything.
void TestLateGtaoMatchesOnePass(UrGLBackend& b) {
    const auto solid = [] {
        MaterialDesc m = Flat(BlendMode::Overwrite);
        m.zTest = m.zWrite = true;
        return m;
    };
    const auto frame = [&](int w, int h, bool seeThrough, const std::function<void()>& things) {
        ResetPostEffects(b);
        b.SetGtao(true, 1.25f, 24.0f);
        b.BeginFrame(w, h);
        b.Clear(true, 0.0f, 0.0f, 1.0f, 1.0f, true, 1.0f, true, 0);
        b.SetLighting(false, false, false, 0, false);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 10000.0f));
        b.SetMaterial(solid());
        DrawQuad(b, QuadDesc{-96.0f, -96.0f, 96.0f, 96.0f, 80.0f, 0xffc06060u});
        for (int i = -4; i < 4; ++i) { // steps, so that the wall has contact shadows too
            const float x = 20.0f * static_cast<float>(i);
            DrawQuad(b, QuadDesc{x, -96.0f, x + 9.0f, 96.0f, 72.0f, 0xffc06060u});
        }
        if (seeThrough) {
            MaterialDesc nothing = Flat(BlendMode::Additive);
            nothing.zTest = true;
            b.SetMaterial(nothing);
            DrawQuad(b, QuadDesc{-9.0f, -9.0f, 9.0f, 9.0f, 30.0f, 0xff000000u});
        }
        if (things) {
            b.SetMaterial(solid());
            things();
        }
        b.EndFrame();
        std::vector<std::uint8_t> bgra(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
                                       4);
        b.ReadPixels(w, h, bgra.data(), false);
        return bgra;
    };
    struct Difference {
        int things = 0, shaded = 0, wrongThings = 0, wrongWall = 0, darkest = 255;
    };
    const auto compare = [&](int w, int h, const std::vector<std::uint8_t>& wall,
                             const std::function<void()>& things) {
        const int before = g_drawArraysCalls;
        const auto onePass = frame(w, h, false, things);
        const int between = g_drawArraysCalls;
        const auto twoPasses = frame(w, h, true, things);
        // The see-through quad, two draws to find the changed parts, and the four draws of a pass.
        CHECK((g_drawArraysCalls - between) - (between - before) == 1 + 2 + 4);
        Difference d;
        for (std::size_t i = 0; i < wall.size(); i += 4) {
            const bool thing = onePass[i + 1] > onePass[i + 2]; // green, the wall is red
            const auto& expected = thing ? onePass : wall;
            bool same = true;
            for (std::size_t c = i; c < i + 3; ++c) same &= Near(twoPasses[c], expected[c], 1);
            if (thing) {
                ++d.things;
                d.shaded += onePass[i + 1] < 0xb0;
                d.darkest = std::min<int>(d.darkest, twoPasses[i + 1]);
                d.wrongThings += !same;
            } else {
                d.wrongWall += !same; // keeps the shadows it had
            }
        }
        return d;
    };

    // Many things of all sizes.
    const auto crowd = [&b] {
        std::uint32_t seed = 7;
        const auto random = [&seed](float from, float to) {
            seed = seed * 1664525u + 1013904223u;
            return from + (to - from) * static_cast<float>(seed >> 16) / 65535.0f;
        };
        for (int i = 0; i < 60; ++i) {
            const float z = random(40.0f, 60.0f);
            const float x = random(-z, z), y = random(-z, z);
            const float size = random(0.2f, 9.0f);
            DrawQuad(b, QuadDesc{x, y, x + size, y + size, z, 0xff60c060u});
            DrawQuad(b, QuadDesc{x + size * 0.6f, y - 1.0f, x + size + 1.0f, y + size, z - 5.0f,
                                 0xff60c060u});
        }
    };
    const struct {
        int w, h;
    } sizes[] = {{321, 203}, {640, 361}, {97, 33}};
    for (const auto& size : sizes) {
        const Difference d = compare(size.w, size.h, frame(size.w, size.h, false, nullptr), crowd);
        CHECK(d.things > size.w * size.h / 12 && d.shaded > d.things / 12);
        CHECK(d.wrongThings == 0);
        CHECK(d.wrongWall == 0);
        if (d.wrongThings || d.wrongWall) {
            std::fprintf(stderr, "  %dx%d: %d things (%d shaded), wrong %d, wall wrong %d\n",
                         size.w, size.h, d.things, d.shaded, d.wrongThings, d.wrongWall);
        }
    }

    // One thing of 6x6 pixels in each block of 8x8. Nothing else marks its part of the screen, and
    // the last blocks lie beyond the last whole tile of 32x32.
    constexpr int kWide = 127, kHigh = 63;
    const auto wall = frame(kWide, kHigh, false, nullptr);
    int missed = 0, flat = 0;
    for (int top = 1; top < kHigh; top += 8) {
        for (int left = 1; left < kWide; left += 8) {
            const auto quad = [&b](int x0, int y0, int x1, int y1, float z) {
                const auto across = [z](int x) { return z * (2.0f * x / kWide - 1.0f); };
                const auto up = [z](int y) { return z * (1.0f - 2.0f * y / kHigh); };
                DrawQuad(b, QuadDesc{across(x0), up(y1), across(x1), up(y0), z, 0xff60c060u});
            };
            const Difference d = compare(kWide, kHigh, wall, [&] {
                quad(left, top, left + 6, top + 6, 60.0f);
                quad(left, top, left + 3, top + 6, 48.0f);
            });
            CHECK(d.things == 6 * 6);
            flat += d.darkest > 0xbe; // drawn as 0xc0
            missed += d.wrongThings != 0 || d.wrongWall != 0;
        }
    }
    CHECK(flat == 0);
    CHECK(missed == 0);
    if (flat || missed) {
        std::fprintf(stderr, "  small things: %d without a shadow, %d differ\n", flat, missed);
    }
    ResetPostEffects(b);
}

// The surface program that can mix pictures is too big to draw everything with. Only materials with
// a list of steps or a reference to a picture use it, in every kind of the program, and a list
// that changes nothing draws the same as none.
void TestMixedMaterialsHaveTheirOwnProgram(UrGLBackend& b) {
    ResetPostEffects(b);
    UploadPbrTextures(b);
    constexpr std::uint64_t kPicture = 19790, kShine = 19791, kGlow = 19792;
    CHECK(UploadSolid(b, kPicture, 100, 60, 30) != 0);
    CHECK(UploadSolid(b, kShine, 20, 40, 60) != 0);
    CHECK(UploadSolid(b, kGlow, 10, 50, 20) != 0);
    enum Kind { kStock, kStockSsr, kPbr, kPbrSsr, kSoft };
    GLuint used = 0;
    const auto render = [&](Kind kind, MaterialDesc mat, bool lightingOnly = false) {
        const bool ssr = kind == kStockSsr || kind == kPbrSsr;
        b.SetSsr(ssr, 0.0f);
        b.SetSsr(ssr, 1.0f);
        b.SetSoftParticles(kind == kSoft, 24.0f);
        Begin(b, 0, 0, 90);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        b.SetLighting(false, false, false, 0, lightingOnly);
        MaterialDesc far = Flat(BlendMode::Overwrite);
        if (ssr) { // the first glossy thing of a frame makes the others write reflections too
            far = Pbr(kAlbedo, kFlatN, kOrmSmooth);
            far.hasPbrRm = true;
        }
        far.zTest = far.zWrite = true;
        b.SetMaterial(far);
        DrawQuad(b, QuadDesc{-400.0f, -400.0f, 400.0f, 400.0f, 300.0f, 0xff305070u});
        mat.zTest = true;
        mat.zWrite = kind != kSoft;
        mat.softParticle = kind == kSoft;
        if (kind == kSoft) mat.blendMode = BlendMode::AlphaBlend;
        b.SetMaterial(mat);
        DrawQuad(b, QuadDesc{-60.0f, -60.0f, 60.0f, 60.0f, 100.0f, 0xffffffffu});
        used = b.ActiveProgramHandle();
        b.EndFrame();
        return Read(b);
    };
    const auto handle = [&](Kind kind, bool mixing) {
        switch (kind) {
        case kStock: return b.ShaderHandle(mixing);
        case kStockSsr: return b.StockSsrShaderHandle(mixing);
        case kPbr: return b.PbrShaderHandle(mixing);
        case kPbrSsr: return b.PbrSsrShaderHandle(mixing);
        default: return b.SoftShaderHandle(mixing);
        }
    };
    for (const Kind kind : {kStock, kStockSsr, kPbr, kPbrSsr, kSoft}) {
        for (const MaterialMode mode : {MaterialMode::Simple, MaterialMode::Shader}) {
            const bool pbr = kind == kPbr || kind == kPbrSsr;
            MaterialDesc m = pbr ? Pbr(kPicture, kFlatN, kOrmSmooth) : Textured(kPicture);
            m.hasPbrRm = pbr && kind == kPbrSsr;
            m.mode = mode;
            if (mode == MaterialMode::Shader) {
                m.stages[2].texCacheId = kShine;
                m.stages[4].texCacheId = kGlow;
                m.stages[2].isValid = m.stages[4].isValid = true;
            }
            const Image plain = render(kind, m);
            CHECK(handle(kind, false) != 0 && used == handle(kind, false));
            CHECK(plain.At(32, 32).r > 60);

            MaterialDesc listed = m;
            listed.numCombineNodes = 1;
            listed.combineNodes[0].arg1 = kExprStageBase;
            const Image mixed = render(kind, listed);
            CHECK(handle(kind, true) != handle(kind, false) && used == handle(kind, true));
            CHECK(mixed.bgra == plain.bgra);

            if (mode == MaterialMode::Shader) {
                MaterialDesc named = m; // the same pictures, by reference
                named.diffuseExprRef = kExprStageBase;
                named.specularExprRef = kExprStageBase + 2;
                named.selfIllumExprRef = kExprStageBase + 4;
                const Image same = render(kind, named);
                CHECK(used == handle(kind, true));
                CHECK(same.bgra == plain.bgra);
            }
            render(kind, m);
            CHECK(used == handle(kind, false));
        }
    }

    // Any reference will do, except for a pass that shows only the light.
    std::int32_t MaterialDesc::*const refs[] = {
        &MaterialDesc::diffuseExprRef,   &MaterialDesc::specularExprRef,
        &MaterialDesc::selfIllumExprRef, &MaterialDesc::combinerExprRef,
        &MaterialDesc::specMaskExpr,     &MaterialDesc::selfIllumMaskExpr,
        &MaterialDesc::alphaExpr};
    for (const auto ref : refs) {
        MaterialDesc m = Textured(kPicture);
        m.mode = MaterialMode::Shader;
        m.*ref = kExprStageBase;
        render(kStock, m);
        CHECK(used == b.ShaderHandle(true));
        render(kStock, m, true);
        CHECK(used == b.ShaderHandle());
    }
    ResetPostEffects(b);
}

// UParticleMaterial, checked against OpenGLDrv SetParticleMaterial: sprite sheets blend two frames
// by vertex alpha, Modulated fades toward gray, and no particle is ever lit.
void TestParticleMaterial(UrGLBackend& b) {
    constexpr std::uint64_t kFrames = 0x76001u, kDark = 0x76002u, kTan = 0x76003u;
    const std::uint8_t frames[8] = {0, 0, 255, 255, 0, 255, 0, 128}; // opaque red, half clear green
    CHECK(Upload(b, kFrames, 2, 1, TexFormat::RGBA8, frames, sizeof(frames)) != 0);
    CHECK(UploadSolid(b, kDark, 64, 64, 64) != 0);
    CHECK(UploadSolid(b, kTan, 200, 100, 50) != 0);
    b.SetMsaaSamples(0);
    ResetPostEffects(b);

    struct SpriteVertex { // like the engine: the second UV set is the next frame of the sheet
        float pos[3];
        std::uint32_t color;
        float uv0[2], uv1[2];
    };
    const auto drawSprite = [&b](std::uint32_t color, float z = 0.0f, float half = 1.0f,
                                 bool withColor = true) {
        const auto v = [&](float x, float y) {
            return SpriteVertex{{x * half, y * half, z}, color, {0.1f, 0.5f}, {0.9f, 0.5f}};
        };
        const SpriteVertex quad[6] = {v(-1, 1), v(1, 1), v(1, -1), v(-1, 1), v(1, -1), v(-1, -1)};
        std::int32_t offset = 0;
        const GLuint vbo = b.UploadDynamicVertexBuffer(quad, sizeof(quad), &offset);
        CHECK(vbo != 0);
        StreamLayout layout{};
        layout.streamCount = 1;
        StreamBinding& s = layout.streams[0];
        s.vbo = vbo;
        s.stride = static_cast<std::int32_t>(sizeof(SpriteVertex));
        s.baseOffset = offset;
        const auto add = [&s](VertexAttribFunc func, VertexAttribType type, std::size_t off) {
            s.attribs[s.attribCount++] = {static_cast<std::uint8_t>(func),
                                          static_cast<std::uint8_t>(type),
                                          static_cast<std::uint16_t>(off)};
        };
        add(VertexAttribFunc::Position, VertexAttribType::Float3, offsetof(SpriteVertex, pos));
        if (withColor)
            add(VertexAttribFunc::Diffuse, VertexAttribType::Color, offsetof(SpriteVertex, color));
        add(VertexAttribFunc::TexCoord0, VertexAttribType::Float2, offsetof(SpriteVertex, uv0));
        add(VertexAttribFunc::TexCoord1, VertexAttribType::Float2, offsetof(SpriteVertex, uv1));
        b.BindVertexStreams(layout);
        b.BindIndexBuffer(0, 0, 2, 0);
        b.DrawPrimitive(PrimitiveType::TriangleList, 0, 2, 0, 5);
    };
    const auto particle = [](std::uint64_t tex, BlendMode blend) {
        MaterialDesc m = Textured(tex);
        m.mode = MaterialMode::Particle;
        m.blendMode = blend;
        m.unlit = true;
        return m;
    };

    // Blended frames: vertex alpha mixes the two frames. It is not the opacity, which comes from
    // the frames alone.
    MaterialDesc blended = particle(kFrames, BlendMode::AlphaBlend);
    blended.stages[1] = blended.stages[0];
    blended.stages[1].coordSource = 1;
    blended.particleBlendFrames = true;
    const auto overBlue = [&](const MaterialDesc& m, std::uint32_t color) {
        Begin(b, 0, 0, 255);
        b.SetMaterial(m);
        drawSprite(color);
        return Read(b);
    };
    EXPECT_PIXEL(overBlue(blended, 0x00ffffffu), 32, 32, 255, 0, 0, __LINE__);
    EXPECT_PIXEL(overBlue(blended, 0x40ffffffu), 32, 32, 167, 56, 32, __LINE__);
    EXPECT_PIXEL(overBlue(blended, 0xffffffffu), 32, 32, 0, 128, 127, __LINE__);
    EXPECT_PIXEL(overBlue(blended, 0xff808080u), 32, 32, 0, 64, 127, __LINE__);
    // Without blended frames the vertex alpha is the opacity.
    EXPECT_PIXEL(overBlue(particle(kFrames, BlendMode::AlphaBlend), 0x40ffffffu), 32, 32, 64, 0,
                 191, __LINE__);

    // Modulated: vertex alpha goes from the color (which the engine fades to neutral gray) to the
    // texture, so a faded particle leaves the picture behind it alone.
    const auto modulated = [&](std::uint32_t color) {
        Begin(b, 100, 150, 200);
        b.SetMaterial(particle(kDark, BlendMode::Modulate));
        drawSprite(color);
        return Read(b);
    };
    EXPECT_PIXEL(modulated(0xff7f7f7fu), 32, 32, 50, 75, 100, __LINE__);
    EXPECT_PIXEL(modulated(0x807f7f7fu), 32, 32, 75, 112, 150, __LINE__);
    EXPECT_PIXEL(modulated(0x007f7f7fu), 32, 32, 100, 150, 200, __LINE__);

    // Unlit: neither the ambient light, dynamic lights nor Modulate2X reach a particle. Sprites
    // take the vertex color and mesh particles the global color, never both.
    LightDesc sun{};
    sun.enabled = true;
    sun.directional = true;
    sun.direction = {0.0f, 0.0f, 1.0f};
    sun.color = {1.0f, 1.0f, 1.0f};
    const auto lit = [&](const MaterialDesc& m, bool withColor) {
        Begin(b, 0, 0, 0);
        b.SetLighting(true, true, true, 0, false);
        b.SetAmbientLight({0.5f, 0.5f, 0.5f, 1.0f});
        b.SetLight(0, sun);
        b.SetMaterial(m);
        b.SetGlobalColor({0.5f, 1.0f, 0.25f, 0.5f});
        drawSprite(0xff808080u, 0.0f, 1.0f, withColor);
        const Image img = Read(b);
        b.SetGlobalColor({1.0f, 1.0f, 1.0f, 1.0f});
        b.SetLighting(false, false, false, 0, false);
        b.SetAmbientLight({0.0f, 0.0f, 0.0f, 1.0f});
        b.SetLight(0, LightDesc{});
        return img;
    };
    EXPECT_PIXEL(lit(particle(kTan, BlendMode::Overwrite), true), 32, 32, 100, 50, 25, __LINE__);
    MaterialDesc mesh = particle(kTan, BlendMode::Overwrite);
    mesh.particleTintFromGlobal = true;
    EXPECT_PIXEL(lit(mesh, false), 32, 32, 100, 100, 13, __LINE__);
    mesh.blendMode = BlendMode::AlphaBlend; // the global alpha fades the particle
    EXPECT_PIXEL(lit(mesh, false), 32, 32, 50, 50, 6, __LINE__);

    // The soft particle shader knows blended frames too, and still fades close to a wall.
    b.SetSoftParticles(true, 24.0f);
    const auto soft = [&](float z) {
        Begin(b, 0, 0, 0);
        b.SetTransform(TransformType::CameraToScreen, MakePerspectiveZ(true, 1.0f, 1000.0f));
        MaterialDesc wall = Flat();
        wall.zTest = wall.zWrite = true;
        b.SetMaterial(wall);
        DrawQuad(b, QuadDesc{-200.0f, -200.0f, 200.0f, 200.0f, 100.0f, 0xff000040u});
        MaterialDesc m = blended;
        m.zTest = m.softParticle = true;
        b.SetMaterial(m);
        drawSprite(0x40ffffffu, z, 200.0f);
        CHECK(b.ActiveProgramHandle() == b.SoftShaderHandle());
        b.EndFrame();
        return Read(b);
    };
    EXPECT_PIXEL(soft(50.0f), 32, 32, 167, 56, 8, __LINE__, 3);
    EXPECT_PIXEL(soft(99.0f), 32, 32, 0, 0, 64, __LINE__, 6);
    b.SetSoftParticles(false, 24.0f);
}

// Stock keeps one constant color (GL_TEXTURE_ENV_COLOR) per material. SetMaterial loads it from the
// ColorModifier, a later SetGlobalColor replaces it, and materials without one never read it. The
// engine relies on that: UMeshEmitter sets every particle's color even when it is not to be used.
void TestGlobalColorNeedsColorModifier(UrGLBackend& b) {
    constexpr std::uint64_t kTan = 0x76011u;
    CHECK(UploadSolid(b, kTan, 200, 100, 50) != 0);
    b.SetMsaaSamples(0);
    ResetPostEffects(b);
    const Color4f tint{0.25f, 1.0f, 0.5f, 0.0f};
    const auto draw = [&](const MaterialDesc& m, bool setGlobal) {
        Begin(b, 0, 0, 0);
        b.SetMaterial(m);
        if (setGlobal) b.SetGlobalColor(tint);
        DrawQuad(b);
        return Read(b);
    };
    MaterialDesc plain = Textured(kTan);
    EXPECT_PIXEL(draw(plain, true), 32, 32, 200, 100, 50, __LINE__);
    plain.alphaTest = true; // a faded color must not cut the mesh away either
    EXPECT_PIXEL(draw(plain, true), 32, 32, 200, 100, 50, __LINE__);

    MaterialDesc modifier = Textured(kTan);
    modifier.hasColorMod = true;
    modifier.colorModTint = {0.5f, 0.5f, 0.5f, 1.0f};
    EXPECT_PIXEL(draw(modifier, false), 32, 32, 100, 50, 25, __LINE__);
    EXPECT_PIXEL(draw(modifier, true), 32, 32, 50, 100, 25, __LINE__);
    EXPECT_PIXEL(draw(modifier, false), 32, 32, 100, 50, 25, __LINE__); // SetMaterial resets it

    // PushState and PopState bring the modifier's own color back.
    Begin(b, 0, 0, 0);
    b.SetMaterial(modifier);
    b.PushState();
    b.SetGlobalColor(tint);
    DrawQuad(b, QuadDesc{-1.0f, -1.0f, 0.0f, 1.0f});
    b.PopState();
    DrawQuad(b, QuadDesc{0.0f, -1.0f, 1.0f, 1.0f});
    const Image popped = Read(b);
    EXPECT_PIXEL(popped, 16, 32, 50, 100, 25, __LINE__);
    EXPECT_PIXEL(popped, 48, 32, 100, 50, 25, __LINE__);
    b.SetGlobalColor({1.0f, 1.0f, 1.0f, 1.0f});
}

} // namespace

int main() {
    setenv("URGL_GL_DEBUG", "1", 1);
    // Keep the caller's player settings from changing golden pixels.
    for (const char* name : {"URGL_MSAA", "URGL_ALPHA_TO_COVERAGE", "URGL_BLOOM", "URGL_BLOOM_THRESHOLD",
                             "URGL_BLOOM_INTENSITY", "URGL_ANISOTROPY", "URGL_SIDECAR_PBR",
                             "URGL_SIDECAR_DIFFUSE", "URGL_MENU_PREVIEW_PBR", "URGL_POM", "URGL_POM_SCALE",
                             "URGL_SPECULAR_AA", "URGL_SKIN_SCATTER", "URGL_AMBIENT_IBL",
                             "URGL_BICUBIC_LIGHTMAPS", "URGL_TONEMAP", "URGL_EXPOSURE",
                             "URGL_SOFT_PARTICLES", "URGL_SOFT_PARTICLE_DEPTH",
                             "URGL_GTAO", "URGL_GTAO_STRENGTH", "URGL_GTAO_RADIUS",
                             "URGL_SSR", "URGL_SSR_STRENGTH", "URGL_FXAA", "URGL_SHARPEN",
                             "URGL_ONE_X_BLENDING", "URGL_DETAIL_MAX", "URGL_SHADER_ALPHA_HUD",
                             "URGL_TRACE_DRAWS", "URGL_FPS_LOG"}) {
        unsetenv(name);
    }

    const char* require = std::getenv("URGL_REQUIRE_GL_TEST");
    const bool required = std::getenv("URGL_TEST_RENDER_NODE") ||
        (require && (std::strcmp(require, "1") == 0 || std::strcmp(require, "true") == 0));
    // Local CPU-only machines may lack EGL. A required GPU run must fail here
    // instead of reporting a pass without executing any pixel comparisons.
    if (!CreateContext()) {
        if (required) {
            std::fprintf(stderr, "ERROR: headless GL 4.3+ context unavailable and required\n");
            return 1;
        }
        std::printf("SKIP: headless GL 4.3+ context unavailable\n");
        return 77;
    }
    if (const char* missing = LoadGL(gl, &GetGLProc)) {
        std::fprintf(stderr, "ERROR: missing OpenGL function %s\n", missing);
        DestroyContext();
        return 1;
    }
    std::printf("GL_RENDERER %s (debug context: %d)\n",
                reinterpret_cast<const char*>(gl.GetString(GL_RENDERER)), g_debugContext ? 1 : 0);

    struct Test {
        const char* name;
        void (*run)(UrGLBackend&);
    };
    const Test tests[] = {{"lazy optional shaders and zero resize", TestLazyOptionalShadersAndZeroResize},
                          {"lifecycle", TestLifecycle},
                          {"sidecar shader warmup", TestSidecarShaderWarmup},
                          {"GL state after the warmup", TestWarmupState},
                          {"full-screen passes of the warmup", TestPassWarmup},
                          {"blending with reflections", TestReflectionBlending},
                          {"grade only", TestGradeOnly},
                          {"projector", TestProjector},
                          {"projector surface", TestProjectorSurface},
                          {"shader mask expressions", TestShaderMaskExpressions},
                          {"shader alpha expression", TestShaderAlphaExpression},
                          {"spotlight and invalid light", TestSpotlightAndInvalidLight},
                          {"non-finite inputs", TestNonFiniteInputs},
                          {"degenerate and odd textures", TestDegenerateAndOddTextures},
                          {"bsp lightmap and colormod 2x", TestBspLightmapAndColorMod2XParity},
                          {"solid quad", TestSolidQuad},
                          {"blend modes", TestBlendModes},
                          {"alpha test", TestAlphaTestAndCutout},
                          {"fog", TestFog},
                          {"dynamic light falloff", TestDynamicLightFalloff},
                          {"clip plane", TestClipPlane},
                          {"textures", TestTextures},
                          {"dynamic PBR", TestDynamicPbr},
                          {"baked PBR", TestBakedPbr},
                          {"phase 3.2 shading", TestPhase32Shading},
                          {"phase 3.3 HDR and HUD", TestPhase33HdrAndHud},
                          {"phase 3.3 soft particles", TestPhase33SoftParticles},
                          {"phase 3.4 GTAO", TestPhase34Gtao},
                          {"phase 3.4 SSR", TestPhase34Ssr},
                          {"phase 3.4 FXAA and CAS", TestPhase34FxaaAndCas},
                          {"phase 3.4 combined stress", TestPhase34CombinedStress},
                          {"release gate audit fixes", TestReleaseGateAuditFixes},
                          {"compressed sidecars and BC5 normal", TestCompressedSidecars},
                          {"v0.3.2 PBR upgrades", TestV032PbrUpgrades},
                          {"menu preview PBR", TestMenuPreviewPbr},
                          {"character visuals", TestCharacterVisuals},
                          {"neutral HDR and perf passes", TestNeutralHdrAndPerfPasses},
                          {"projector and overlay parity", TestProjectorAndOverlayParity},
                          {"metallic IBL, SSR, overlay, and projector parity",
                           TestMetallicIblSsrOverlayProjectorParity},
                          {"UE1 parity and RG8", TestUe1ParityAndRg8},
                          {"UE1 macro and emissive", TestUe1MacroEmissive},
                          {"ambient needs dynamic lighting", TestAmbientNeedsDynamicLighting},
                          {"stored colors are light", TestStoredColorIsLight},
                          {"combiner lights first picture", TestCombinerLightsFirstPicture},
                          {"generated coordinates", TestGeneratedCoordinates},
                          {"detail texture distance", TestDetailTextureDistance},
                          {"detail octaves", TestDetailOctaves},
                          {"fog picture beside holes", TestFogMapBesideHoles},
                          {"UE1 alpha HUD", TestUe1AlphaHud},
                          {"lightmap filter at surface edges", TestLightmapFilterEdges},
                          {"detail own coordinates", TestDetailOwnCoordinates},
                          {"detail over a bright surface", TestDetailOverBrightSurface},
                          {"lit color stops before tint", TestLitColorStopsBeforeTint},
                          {"glow, detail and shine", TestGlowDetailShineOrder},
                          {"Neutral stops like stock", TestNeutralStopsLikeStock},
                          {"specular modulate 2X", TestSpecularModulate2X},
                          {"glow and shine passes", TestOverlayPasses},
                          {"depth function after MSAA resolve", TestDepthFuncAfterMsaaResolve},
                          {"fog across the camera plane", TestFogAcrossCameraPlane},
                          {"bloom keeps stock blending", TestBloomKeepsStockBlending},
                          {"screen flash stops at black and white", TestScreenFlashLimits},
                          {"bloom alone glows, but not on the HUD", TestBloomAloneGlows},
                          {"AlphaModulate PBR highlight", TestAlphaModulatePbrHighlight},
                          {"dynamic ring keeps pushed state", TestDynamicRingKeepsPushedState},
                          {"tone mapped menus blend like stock", TestToneMappedMenusKeepStockBlending},
                          {"effects stay behind see-through draws", TestEffectsStayBehindForeground},
                          {"late GTAO matches one pass", TestLateGtaoMatchesOnePass},
                          {"mixed materials have their own program",
                           TestMixedMaterialsHaveTheirOwnProgram},
                          {"no-smooth keeps mipmaps", TestNoSmoothKeepsMipmaps},
                          {"diagnostics log", TestDiagnosticsLog},
                          {"anisotropy from environment", TestAnisotropyFromEnvironment},
                          {"dynamic buffer warmup", TestDynamicWarmup},
                          {"dynamic buffers after flush", TestDynamicRingAfterFlush},
                          {"dynamic overflow after flush", TestDynamicOverflowAfterFlush},
                          {"failed upload is retried", TestFailedUploadIsRetried},
                          {"streamed textures", TestStreamedTextures},
                          {"persistent texture staging", TestPersistentTextureStaging},
                          {"particle material", TestParticleMaterial},
                          {"global color needs a ColorModifier", TestGlobalColorNeedsColorModifier},
                          {"combiner tree", TestCombinerTree},
                          {"render target", TestRenderTarget},
                          {"post process", TestPostProcess},
                          {"state and resources", TestStateAndResources}};
    {
        UrGLBackend backend(&CaptureLog);
        if (!backend.Init(&GetGLProc)) {
            for (const std::string& line : g_errorLines) std::fprintf(stderr, "%s\n", line.c_str());
            std::fprintf(stderr, "FAIL: UrGLBackend::Init\n");
            CloseLibraries();
            return 1;
        }
        // Share the live backend to expose state left by an earlier draw. Drain the
        // GL errors after each case so the report names the case that produced them.
        for (const Test& test : tests) {
            const int before = g_failures;
            test.run(backend);
            CheckNoErrors(backend, test.name);
            std::printf("%s: %s\n", g_failures == before ? "PASS" : "FAIL", test.name);
        }
        backend.Shutdown();
        CheckNoErrors(backend, "shutdown");
    }
    CloseLibraries();

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all GL backend tests passed\n");
    return 0;
}
