// Real Win32 HWND + WGL OpenGL 4.3+ Core + UrGLBackend test.
// Exercises context creation, lazy shader compilation, driver-switch stencil=0 window reuse,
// SwapBuffers verification, Rebind() onto a recreated HWND (both stencil=8 and stencil=0),
// 0x0 minimized resize recovery, and shutdown after the bound window is destroyed.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../src/abi/win32_3369/win32_platform.h"
#include "../src/gl/gl_backend.h"

namespace {

std::vector<std::string> g_logs;
int g_failures = 0;

void CaptureLog(const char* msg) {
    if (msg) g_logs.emplace_back(msg);
}

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);  \
            ++g_failures;                                                         \
            return false;                                                         \
        }                                                                         \
    } while (0)

struct ScopedHwnd {
    HWND handle = nullptr;
    ScopedHwnd() = default;
    explicit ScopedHwnd(HWND h) : handle(h) {}
    ScopedHwnd(const ScopedHwnd&) = delete;
    ScopedHwnd& operator=(const ScopedHwnd&) = delete;
    ~ScopedHwnd() {
        if (handle) DestroyWindow(handle);
    }
    explicit operator bool() const { return handle != nullptr; }
};

struct ScopedDc {
    HWND hwnd = nullptr;
    HDC dc = nullptr;
    ScopedDc(HWND h, HDC d) : hwnd(h), dc(d) {}
    ScopedDc(const ScopedDc&) = delete;
    ScopedDc& operator=(const ScopedDc&) = delete;
    ~ScopedDc() {
        if (hwnd && dc) ReleaseDC(hwnd, dc);
    }
    void Release() {
        if (hwnd && dc) {
            ReleaseDC(hwnd, dc);
            dc = nullptr;
        }
    }
    explicit operator bool() const { return dc != nullptr; }
};

HWND CreateHiddenWindow(const wchar_t* className, int w, int h) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = inst;
    wc.lpszClassName = className;
    RegisterClassW(&wc);
    RECT r{0, 0, w, h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, className, L"UrGLDrv WGL Test", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                           nullptr, nullptr, inst, nullptr);
}

// Independently probes whether this Windows host exposes a hardware OpenGL 4.3+ WGL driver
// (not Microsoft's 1.1 GDI Generic software renderer). Only when this probe returns false may
// the test skip (and only when URGL_REQUIRE_GL_TEST is unset); any failure inside WglContext
// on a capable host is always a real test failure.
bool HostSupportsOpenGL43Wgl(std::string* outReason) {
    ScopedHwnd probe(CreateHiddenWindow(L"UrGLWglProbeClass", 16, 16));
    if (!probe) {
        if (outReason) *outReason = "CreateWindowExW failed during host probe";
        return false;
    }
    ScopedDc dc(probe.handle, GetDC(probe.handle));
    if (!dc) {
        if (outReason) *outReason = "GetDC failed during host probe";
        return false;
    }
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    const int fmt = ChoosePixelFormat(dc.dc, &pfd);
    if (!fmt || !SetPixelFormat(dc.dc, fmt, &pfd)) {
        if (outReason) *outReason = "no basic OpenGL pixel format on host";
        return false;
    }
    HGLRC legacy = wglCreateContext(dc.dc);
    if (!legacy) {
        if (outReason) *outReason = "wglCreateContext failed on host";
        return false;
    }
    bool supported = false;
    if (wglMakeCurrent(dc.dc, legacy)) {
        const PROC createAttribs = wglGetProcAddress("wglCreateContextAttribsARB");
        const auto val = reinterpret_cast<std::intptr_t>(createAttribs);
        const bool hasCreateAttribs = (val < -1 || val > 3);
        using GlGetStringFn = const unsigned char*(APIENTRY*)(unsigned int);
        auto getString = reinterpret_cast<GlGetStringFn>(urgl_win32::GetGLProc("glGetString"));
        const char* ver = getString ? reinterpret_cast<const char*>(getString(0x1F02u)) : nullptr;
        const char* ren = getString ? reinterpret_cast<const char*>(getString(0x1F01u)) : nullptr;
        int major = 0;
        int minor = 0;
        if (ver) std::sscanf(ver, "%d.%d", &major, &minor);
        const bool isGdiGeneric = ren && std::strstr(ren, "GDI Generic") != nullptr;
        supported = hasCreateAttribs && !isGdiGeneric && (major > 4 || (major == 4 && minor >= 3));
        if (!supported && outReason) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "host OpenGL driver insufficient (version=%s, renderer=%s, arb=%d)",
                          ver ? ver : "null", ren ? ren : "null", hasCreateAttribs ? 1 : 0);
            *outReason = buf;
        }
        wglMakeCurrent(nullptr, nullptr);
    } else if (outReason) {
        *outReason = "wglMakeCurrent failed during host probe";
    }
    wglDeleteContext(legacy);
    return supported;
}

struct QuadVert {
    float x, y, z;
    std::uint32_t color;
};

void DrawSolidQuad(urgl::UrGLBackend& backend, std::uint32_t bgra) {
    const QuadVert verts[6] = {
        {-1.0f, -1.0f, 0.0f, bgra}, {1.0f, -1.0f, 0.0f, bgra}, {1.0f, 1.0f, 0.0f, bgra},
        {-1.0f, -1.0f, 0.0f, bgra}, {1.0f, 1.0f, 0.0f, bgra},  {-1.0f, 1.0f, 0.0f, bgra},
    };
    backend.SetViewport(0, 0, backend.Width(), backend.Height());
    backend.SetTransform(urgl::TransformType::LocalToWorld, urgl::Mat4::Identity());
    backend.SetTransform(urgl::TransformType::WorldToCamera, urgl::Mat4::Identity());
    backend.SetTransform(urgl::TransformType::CameraToScreen, urgl::Mat4::Identity());
    backend.SetLighting(false, false, false, 0, false);
    backend.SetFog({false, 0.0f, 1.0f, {0.0f, 0.0f, 0.0f, 1.0f}});
    backend.SetClipPlane(false, 0.0f, 0.0f, 0.0f, 0.0f);
    backend.SetGlobalColor({1.0f, 1.0f, 1.0f, 1.0f});

    urgl::MaterialDesc mat{};
    mat.mode = urgl::MaterialMode::Simple;
    mat.blendMode = urgl::BlendMode::Overwrite;
    mat.useVertexColor = true;
    mat.zTest = false;
    mat.zWrite = false;
    mat.twoSided = true;
    backend.SetMaterial(mat);

    std::int32_t offset = 0;
    const urgl::GLuint vbo = backend.UploadDynamicVertexBuffer(verts, sizeof(verts), &offset);
    if (!vbo) return;
    urgl::StreamLayout layout{};
    layout.streamCount = 1;
    urgl::StreamBinding& sb = layout.streams[0];
    sb.vbo = vbo;
    sb.stride = static_cast<std::int32_t>(sizeof(QuadVert));
    sb.baseOffset = offset;
    sb.attribs[sb.attribCount++] = {
        static_cast<std::uint8_t>(urgl::VertexAttribFunc::Position),
        static_cast<std::uint8_t>(urgl::VertexAttribType::Float3),
        static_cast<std::uint16_t>(offsetof(QuadVert, x)),
    };
    sb.attribs[sb.attribCount++] = {
        static_cast<std::uint8_t>(urgl::VertexAttribFunc::Diffuse),
        static_cast<std::uint8_t>(urgl::VertexAttribType::Color),
        static_cast<std::uint16_t>(offsetof(QuadVert, color)),
    };
    backend.BindVertexStreams(layout);
    backend.BindIndexBuffer(0, 0, 2, 0, 0, false);
    backend.DrawPrimitive(urgl::PrimitiveType::TriangleList, 0, 2, 0, 5);
}

bool TestFreshWindowLazyInitAndSwap() {
    ScopedHwnd hwnd(CreateHiddenWindow(L"UrGLWglTestClass", 128, 128));
    CHECK(hwnd.handle != nullptr);

    urgl_win32::WglContext ctx;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(ctx.Create(hwnd.handle, &CaptureLog, /*requireStencil=*/false));

    urgl::UrGLBackend backend(&CaptureLog);
    CHECK(backend.Init(&urgl_win32::GetGLProc));
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - t0)
                               .count();
    std::printf("WGL Init + stock shader ready in %lld ms\n", static_cast<long long>(elapsedMs));

    // Lazy shader compilation: Init() must only compile the lean stock shader.
    CHECK(backend.ShaderHandle() != 0);
    CHECK(backend.PbrShaderHandle() == 0);
    CHECK(backend.StockSsrShaderHandle() == 0);
    CHECK(backend.PbrSsrShaderHandle() == 0);
    CHECK(backend.SoftShaderHandle() == 0);

    // Initial black clear + swap must succeed cleanly.
    backend.Resize(128, 128);
    backend.ClearDefaultFramebufferBlack();
    CHECK(ctx.Swap());

    // Draw bright green quad, verify ReadPixels + SwapBuffers().
    backend.BeginFrame(128, 128);
    backend.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    DrawSolidQuad(backend, 0xFF00FF00u); // BGRA: B=0, G=255, R=0, A=255
    backend.EndFrame();
    std::vector<std::uint8_t> px(128u * 128u * 4u, 0);
    backend.ReadPixels(128, 128, px.data(), false);
    const std::size_t mid = (64u * 128u + 64u) * 4u;
    CHECK(px[mid + 0] <= 2 && px[mid + 1] >= 253 && px[mid + 2] <= 2);
    CHECK(ctx.Swap());

    // Minimized 0x0 resize + recovery must not break rendering or swapping.
    backend.Resize(0, 0);
    backend.BeginFrame(0, 0);
    backend.EndFrame();
    backend.Resize(128, 128);
    backend.BeginFrame(128, 128);
    backend.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    DrawSolidQuad(backend, 0xFFFF0000u); // BGRA: B=0, G=0, R=255, A=255
    backend.EndFrame();
    backend.ReadPixels(128, 128, px.data(), false);
    CHECK(px[mid + 0] <= 2 && px[mid + 1] <= 2 && px[mid + 2] >= 253);
    CHECK(ctx.Swap());

    // Mismatched HWND must return false and log diagnostics.
    const std::size_t logsBefore = g_logs.size();
    CHECK(!ctx.MakeCurrent(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x1234))));
    CHECK(g_logs.size() > logsBefore);
    CHECK(ctx.MakeCurrent(hwnd.handle));

    // Rebind onto a newly created HWND (simulates UT99 RecreateWindow) must keep rendering.
    ScopedHwnd hwndRebind(CreateHiddenWindow(L"UrGLWglRebindClass", 128, 128));
    CHECK(hwndRebind.handle != nullptr);
    CHECK(ctx.Rebind(hwndRebind.handle));
    backend.BeginFrame(128, 128);
    backend.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    DrawSolidQuad(backend, 0xFF0000FFu); // BGRA: B=255, G=0, R=0, A=255
    backend.EndFrame();
    backend.ReadPixels(128, 128, px.data(), false);
    CHECK(px[mid + 0] >= 253 && px[mid + 1] <= 2 && px[mid + 2] <= 2);
    CHECK(ctx.Swap());

    // UT2004 can destroy the viewport window before asking the renderer to exit.
    CHECK(DestroyWindow(hwndRebind.handle));
    hwndRebind.handle = nullptr;
    CHECK(ctx.HasContext());
    const std::size_t logsBeforeClose = g_logs.size();
    CHECK(!ctx.MakeCurrent());
    CHECK(g_logs.size() > logsBeforeClose);
    CHECK(g_logs[logsBeforeClose].find("MakeCurrent failed (window destroyed") != std::string::npos);
    backend.FlushDiagnostics();
    CHECK(!backend.Init(nullptr));
    CHECK(!backend.Ready() && backend.ShaderHandle() == 0);
    ctx.Destroy();
    CHECK(!ctx.HasContext() && wglGetCurrentContext() == nullptr);

    ScopedHwnd reopened(CreateHiddenWindow(L"UrGLWglRebindClass", 128, 128));
    CHECK(reopened.handle != nullptr);
    CHECK(ctx.Create(reopened.handle, &CaptureLog, /*requireStencil=*/false));
    CHECK(backend.Init(&urgl_win32::GetGLProc));
    backend.BeginFrame(128, 128);
    backend.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    DrawSolidQuad(backend, 0xFFFF00FFu); // BGRA: B=255, G=0, R=255, A=255
    backend.EndFrame();
    backend.ReadPixels(128, 128, px.data(), false);
    CHECK(px[mid + 0] >= 253 && px[mid + 1] <= 2 && px[mid + 2] >= 253);
    CHECK(ctx.Swap());

    backend.Shutdown();
    ctx.Destroy();
    return true;
}

int FindHardwareStencilZeroFormat(HDC dc, PIXELFORMATDESCRIPTOR* outPfd) {
    PIXELFORMATDESCRIPTOR pfd{};
    const int count = DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    for (int i = 1; i <= count; ++i) {
        pfd = {};
        if (!DescribePixelFormat(dc, i, sizeof(pfd), &pfd)) continue;
        const DWORD reqFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        if ((pfd.dwFlags & reqFlags) != reqFlags) continue;
        if (pfd.dwFlags & PFD_GENERIC_FORMAT) continue;
        if (pfd.iPixelType != PFD_TYPE_RGBA) continue;
        if (pfd.cColorBits >= 24 && pfd.cDepthBits >= 16 && pfd.cStencilBits == 0) {
            if (outPfd) *outPfd = pfd;
            return i;
        }
    }
    return 0;
}

bool TestDriverSwitchStencilZeroWindow() {
    // Simulates switching from stock OldUnreal OpenGLDrv (which sets cStencilBits=0) on a reused
    // HWND: UT99 (requireStencil=false) must succeed, render non-blank pixels, AND Rebind() cleanly
    // onto a replacement HWND without picking an incompatible stencil pixel format.
    ScopedHwnd hwnd(CreateHiddenWindow(L"UrGLWglStencil0Class", 128, 128));
    CHECK(hwnd.handle != nullptr);
    ScopedDc dc(hwnd.handle, GetDC(hwnd.handle));
    CHECK(dc.dc != nullptr);

    PIXELFORMATDESCRIPTOR pfd{};
    int fmt = FindHardwareStencilZeroFormat(dc.dc, &pfd);
    const bool foundExplicitZero = (fmt != 0);
    if (!foundExplicitZero) {
        pfd = {};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cDepthBits = 24;
        pfd.cStencilBits = 0;
        fmt = ChoosePixelFormat(dc.dc, &pfd);
        CHECK(fmt != 0);
        DescribePixelFormat(dc.dc, fmt, sizeof(pfd), &pfd);
    }
    CHECK(SetPixelFormat(dc.dc, fmt, &pfd) != FALSE);
    PIXELFORMATDESCRIPTOR actual{};
    CHECK(DescribePixelFormat(dc.dc, GetPixelFormat(dc.dc), sizeof(actual), &actual) != 0);
    if (foundExplicitZero) {
        CHECK(actual.cStencilBits == 0);
        std::printf("Verified explicit stencil=0 pixel format %d\n", fmt);
    } else {
        std::printf("Driver exposes no hardware stencil=0 format (got stencil=%u on fmt=%d)\n",
                    static_cast<unsigned>(actual.cStencilBits), fmt);
    }
    dc.Release();

    urgl_win32::WglContext ctx;
    CHECK(ctx.Create(hwnd.handle, &CaptureLog, /*requireStencil=*/false));
    urgl::UrGLBackend backend(&CaptureLog);
    CHECK(backend.Init(&urgl_win32::GetGLProc));
    backend.Resize(128, 128);
    backend.BeginFrame(128, 128);
    backend.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    DrawSolidQuad(backend, 0xFF00FFFFu); // BGRA: B=255, G=255, R=0, A=255 (cyan)
    backend.EndFrame();
    std::vector<std::uint8_t> px(128u * 128u * 4u, 0);
    backend.ReadPixels(128, 128, px.data(), false);
    const std::size_t mid = (64u * 128u + 64u) * 4u;
    CHECK(px[mid + 0] >= 253 && px[mid + 1] >= 253 && px[mid + 2] <= 2);
    CHECK(ctx.Swap());

    // Rebind the stencil=0 context onto a fresh replacement HWND and verify continued rendering.
    ScopedHwnd hwndRebind(CreateHiddenWindow(L"UrGLWglStencil0RebindClass", 128, 128));
    CHECK(hwndRebind.handle != nullptr);
    CHECK(ctx.Rebind(hwndRebind.handle));
    backend.BeginFrame(128, 128);
    backend.Clear(true, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    DrawSolidQuad(backend, 0xFFFFFF00u); // BGRA: B=0, G=255, R=255, A=255 (yellow)
    backend.EndFrame();
    backend.ReadPixels(128, 128, px.data(), false);
    CHECK(px[mid + 0] <= 2 && px[mid + 1] >= 253 && px[mid + 2] >= 253);
    CHECK(ctx.Swap());

    backend.Shutdown();
    ctx.Destroy();
    return true;
}

} // namespace

int main() {
    const char* reqEnv = std::getenv("URGL_REQUIRE_GL_TEST");
    const bool required =
        reqEnv && (std::strcmp(reqEnv, "1") == 0 || std::strcmp(reqEnv, "true") == 0);

    std::string probeReason;
    if (!HostSupportsOpenGL43Wgl(&probeReason)) {
        if (required) {
            std::fprintf(stderr, "ERROR: OpenGL 4.3+ WGL unavailable and required (%s)\n",
                         probeReason.c_str());
            return 1;
        }
        std::printf("SKIP: %s\n", probeReason.c_str());
        return 0;
    }

    const bool ok1 = TestFreshWindowLazyInitAndSwap();
    const bool ok2 = TestDriverSwitchStencilZeroWindow();
    if (!ok1 || !ok2 || g_failures > 0) {
        for (const std::string& line : g_logs) std::fprintf(stderr, "  %s\n", line.c_str());
        std::fprintf(stderr, "FAIL: %d WGL check(s) failed\n", g_failures);
        return 1;
    }

    for (const std::string& line : g_logs) {
        if (line.find("OpenGL error") != std::string::npos ||
            line.find("GL error") != std::string::npos ||
            line.find("GL debug") != std::string::npos ||
            line.find("SwapBuffers failed") != std::string::npos ||
            line.find("Rebind") != std::string::npos) {
            std::fprintf(stderr, "FAIL: unexpected GL/Swap/Rebind error logged: %s\n",
                         line.c_str());
            return 1;
        }
    }

    std::puts("Windows live WGL OpenGL 4.3+ tests passed");
    return 0;
}
