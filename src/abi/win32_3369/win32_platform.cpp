#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../gl/urgl_config.h"
#include "win32_platform.h"

namespace urgl_win32 {

namespace {

// WGL_ARB_pixel_format / WGL_ARB_create_context tokens.
constexpr int kDrawToWindow = 0x2001, kAcceleration = 0x2003, kSupportOpenGL = 0x2010,
              kDoubleBuffer = 0x2011, kPixelType = 0x2013, kColorBits = 0x2014,
              kAlphaBits = 0x201B, kDepthBits = 0x2022, kStencilBits = 0x2023,
              kFullAcceleration = 0x2027, kTypeRgba = 0x202B;
constexpr int kMajorVersion = 0x2091, kMinorVersion = 0x2092, kProfileMask = 0x9126,
              kCoreProfileBit = 0x1;
constexpr int kContextFlags = 0x2094, kContextDebugBit = 0x1;

using ChoosePixelFormatFn = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);
using CreateContextFn = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
using SwapIntervalFn = BOOL(WINAPI*)(int);

struct WglExtensions {
    ChoosePixelFormatFn choosePixelFormat = nullptr;
    CreateContextFn createContext = nullptr;
    SwapIntervalFn swapInterval = nullptr;
};

WglExtensions gWgl;
const void* gModeOwner = nullptr; // device whose display mode is active
int gModeWidth = 0;
int gModeHeight = 0;
int gModeBpp = 0;
DWORD gModeRefresh = 0;

bool ValidProc(PROC proc) {
    const auto value = reinterpret_cast<std::intptr_t>(proc);
    return value < -1 || value > 3; // failures are 0, 1, 2, 3 or -1
}

template <typename T>
T WglProc(const char* name) {
    const PROC proc = wglGetProcAddress(name);
    return ValidProc(proc) ? reinterpret_cast<T>(proc) : nullptr;
}

PIXELFORMATDESCRIPTOR LegacyFormat() {
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    return pfd;
}

// The ARB entry points only resolve with a context current, so use a throwaway window.
bool LoadWglExtensions() {
    if (gWgl.createContext) return true;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"UrGLDrvBootstrap";
    bool registeredClass = false;
    if (RegisterClassW(&wc)) {
        registeredClass = true;
    } else if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const HWND window = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 1, 1,
                                        nullptr, nullptr, instance, nullptr);
    if (window) {
        if (const HDC dc = GetDC(window)) {
            const PIXELFORMATDESCRIPTOR pfd = LegacyFormat();
            const int format = ChoosePixelFormat(dc, &pfd);
            if (format && SetPixelFormat(dc, format, &pfd)) {
                if (const HGLRC context = wglCreateContext(dc)) {
                    if (wglMakeCurrent(dc, context)) {
                        gWgl.choosePixelFormat =
                            WglProc<ChoosePixelFormatFn>("wglChoosePixelFormatARB");
                        gWgl.createContext =
                            WglProc<CreateContextFn>("wglCreateContextAttribsARB");
                        gWgl.swapInterval = WglProc<SwapIntervalFn>("wglSwapIntervalEXT");
                        wglMakeCurrent(nullptr, nullptr);
                    }
                    wglDeleteContext(context);
                }
            }
            ReleaseDC(window, dc);
        }
        DestroyWindow(window);
    }
    if (registeredClass) UnregisterClassW(wc.lpszClassName, instance);
    return gWgl.createContext != nullptr;
}

bool UsablePixelFormat(HDC dc, int format) {
    PIXELFORMATDESCRIPTOR pfd{};
    if (!DescribePixelFormat(dc, format, sizeof(pfd), &pfd)) return false;
    constexpr DWORD kRequired = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    return (pfd.dwFlags & kRequired) == kRequired && pfd.iPixelType == PFD_TYPE_RGBA &&
           pfd.cColorBits >= 24 && pfd.cDepthBits >= 16 && pfd.cStencilBits >= 8;
}

// A window's pixel format can only ever be set once.
bool EnsurePixelFormat(HDC dc, LogFn log) {
    if (const int existing = GetPixelFormat(dc); existing != 0) {
        if (UsablePixelFormat(dc, existing)) return true;
        if (log) log("UrGLDrv: the window's existing pixel format is incompatible");
        return false;
    }
    int format = 0;
    if (gWgl.choosePixelFormat) {
        const int attribs[] = {
            kDrawToWindow, 1,  kSupportOpenGL, 1,         kDoubleBuffer, 1,
            kAcceleration, kFullAcceleration,  kPixelType, kTypeRgba,
            kColorBits,    24, kAlphaBits,     8,         kDepthBits,    24,
            kStencilBits,  8,  0,
        };
        UINT count = 0;
        if (!gWgl.choosePixelFormat(dc, attribs, nullptr, 1, &format, &count) || !count) {
            format = 0;
        }
    }
    PIXELFORMATDESCRIPTOR pfd = LegacyFormat();
    if (format && !UsablePixelFormat(dc, format)) format = 0;
    if (!format) format = ChoosePixelFormat(dc, &pfd);
    if (!format || !UsablePixelFormat(dc, format)) {
        if (log) log("UrGLDrv: no pixel format with RGBA, double buffer, depth and stencil");
        return false;
    }
    DescribePixelFormat(dc, format, sizeof(pfd), &pfd);
    return SetPixelFormat(dc, format, &pfd) != FALSE;
}

} // namespace

void* FindExport(const wchar_t* module, const char* name) {
    const HMODULE handle = GetModuleHandleW(module);
    return handle ? reinterpret_cast<void*>(GetProcAddress(handle, name)) : nullptr;
}

void DebugOut(const char* message) {
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

void* GetGLProc(const char* name) {
    const PROC proc = wglGetProcAddress(name);
    if (ValidProc(proc)) return reinterpret_cast<void*>(proc);
    return FindExport(L"opengl32.dll", name);
}

void Utf8ToWide(const char* text, wchar_t* out, int capacity) {
    if (!out || capacity <= 0) return;
    if (!text) {
        out[0] = 0;
        return;
    }
    // UTF-16 never needs more units than UTF-8 has bytes, so clamping the input is enough.
    std::size_t bytes = std::strlen(text);
    const auto limit = static_cast<std::size_t>(capacity - 1);
    if (bytes > limit) {
        bytes = limit;
        while (bytes && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) --bytes;
    }
    const int written = bytes ? MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(bytes), out,
                                                    capacity - 1)
                              : 0;
    out[written] = 0;
}

FullscreenSnapshot SaveFullscreenState() {
    return FullscreenSnapshot{gModeOwner, gModeWidth, gModeHeight, gModeBpp,
                              static_cast<unsigned>(gModeRefresh)};
}

static bool SetFullscreenMode(const void* owner, int width, int height, int bpp, DWORD preferredHz) {
    if (width <= 0 || height <= 0 || bpp <= 0) return false;
    // The WGL context is always 32-bit RGBA; modern Windows rejects 16bpp modes (UT99 v436 default).
    const int targetBpp = (bpp < 32) ? 32 : bpp;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmPelsWidth = static_cast<DWORD>(width);
    mode.dmPelsHeight = static_cast<DWORD>(height);
    mode.dmBitsPerPel = static_cast<DWORD>(targetBpp);
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    DEVMODEW cur{};
    cur.dmSize = sizeof(cur);
    if (!preferredHz && EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &cur)) {
        preferredHz = cur.dmDisplayFrequency;
    }

    // Prefer the current rate, otherwise the closest enumerated rate for this mode.
    // Values 0 and 1 mean the driver's default, not a physical refresh rate.
    DWORD bestHz = 0;
    DWORD bestDistance = MAXDWORD;
    for (DWORD i = 0; ; ++i) {
        DEVMODEW candidate{};
        candidate.dmSize = sizeof(candidate);
        if (!EnumDisplaySettingsW(nullptr, i, &candidate)) break;
        const DWORD hz = candidate.dmDisplayFrequency;
        if (candidate.dmPelsWidth != mode.dmPelsWidth || candidate.dmPelsHeight != mode.dmPelsHeight ||
            candidate.dmBitsPerPel != mode.dmBitsPerPel || hz <= 1) continue;
        const DWORD distance = hz > preferredHz ? hz - preferredHz : preferredHz - hz;
        if (preferredHz <= 1 || distance < bestDistance) {
            bestHz = hz;
            bestDistance = distance;
            if (preferredHz <= 1 || !distance) break;
        }
    }
    if (bestHz) {
        mode.dmDisplayFrequency = bestHz;
        mode.dmFields |= DM_DISPLAYFREQUENCY;
    }
    if (ChangeDisplaySettingsW(&mode, CDS_FULLSCREEN) != DISP_CHANGE_SUCCESSFUL) {
        if (!bestHz) return false;
        // Some drivers reject an explicitly enumerated frequency. Retry with their default.
        mode.dmFields &= ~DM_DISPLAYFREQUENCY;
        mode.dmDisplayFrequency = 0;
        if (ChangeDisplaySettingsW(&mode, CDS_FULLSCREEN) != DISP_CHANGE_SUCCESSFUL) return false;
    }
    gModeRefresh = mode.dmDisplayFrequency;
    gModeOwner = owner;
    gModeWidth = width;
    gModeHeight = height;
    gModeBpp = targetBpp;
    return true;
}

bool ApplyFullscreenMode(const void* owner, int width, int height, int bpp) {
    return SetFullscreenMode(owner, width, height, bpp, 0);
}

void RestoreFullscreenMode(const void* owner) {
    if (!owner || gModeOwner != owner) return;
    if (ChangeDisplaySettingsW(nullptr, 0) == DISP_CHANGE_SUCCESSFUL) {
        gModeOwner = nullptr;
        gModeWidth = 0;
        gModeHeight = 0;
        gModeBpp = 0;
        gModeRefresh = 0;
    }
}

void RollbackFullscreenState(const void* caller, const FullscreenSnapshot& prev) {
    if (prev.owner == caller && prev.width > 0 && prev.height > 0 && prev.bpp > 0) {
        SetFullscreenMode(prev.owner, prev.width, prev.height, prev.bpp, prev.refreshHz);
    } else {
        RestoreFullscreenMode(caller);
    }
}

void DesktopSize(int* width, int* height) {
    if (!width || !height) return;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_REGISTRY_SETTINGS, &dm) &&
        dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
        *width = static_cast<int>(dm.dmPelsWidth);
        *height = static_cast<int>(dm.dmPelsHeight);
        return;
    }
    dm = {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) &&
        dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
        *width = static_cast<int>(dm.dmPelsWidth);
        *height = static_cast<int>(dm.dmPelsHeight);
        return;
    }
    *width = GetSystemMetrics(SM_CXSCREEN);
    *height = GetSystemMetrics(SM_CYSCREEN);
}

bool WglContext::Create(void* hwnd, LogFn log) {
    Destroy();
    log_ = log;
    const auto emitLog = [log](const char* msg) {
        if (log) log(msg);
    };
    if (!hwnd) {
        emitLog("UrGLDrv: null window handle");
        return false;
    }
    if (!LoadWglExtensions()) {
        emitLog("UrGLDrv: wglCreateContextAttribsARB is not available");
        return false;
    }
    const HWND window = static_cast<HWND>(hwnd);
    const HDC dc = GetDC(window);
    if (!dc) {
        emitLog("UrGLDrv: GetDC failed");
        return false;
    }
    window_ = window;
    dc_ = dc;
    if (!EnsurePixelFormat(dc, log_)) {
        emitLog("UrGLDrv: no usable pixel format");
        Destroy();
        return false;
    }
    const int attribs[] = {
        kMajorVersion, 4, kMinorVersion, 3, kProfileMask, kCoreProfileBit,
        kContextFlags, urgl::EnvFlagSet("URGL_GL_DEBUG") ? kContextDebugBit : 0, 0,
    };
    context_ = gWgl.createContext(dc, nullptr, attribs);
    if (!context_ || !wglMakeCurrent(dc, static_cast<HGLRC>(context_))) {
        emitLog("UrGLDrv: cannot create an OpenGL 4.3 Core context");
        Destroy();
        return false;
    }
    return true;
}

bool WglContext::MakeCurrent(void* hwnd) {
    if (!context_ || !hwnd || hwnd != window_ || !IsWindow(static_cast<HWND>(hwnd))) return false;
    const HDC dc = static_cast<HDC>(dc_);
    if (!dc) return false;
    // Guard against recycled HWND/HDC handles belonging to a different window.
    if (WindowFromDC(dc) != static_cast<HWND>(window_)) return false;
    if (GetPixelFormat(dc) == 0) return false;
    if (wglGetCurrentContext() == context_ && wglGetCurrentDC() == dc) return true;
    return wglMakeCurrent(dc, static_cast<HGLRC>(context_)) != FALSE;
}

bool WglContext::Rebind(void* hwnd) {
    if (!context_ || !hwnd) return false;
    const HWND window = static_cast<HWND>(hwnd);
    const HDC dc = GetDC(window);
    if (!dc) return false;
    if (!EnsurePixelFormat(dc, log_) ||!wglMakeCurrent(dc, static_cast<HGLRC>(context_))) {
        ReleaseDC(window, dc);
        return false;
    }
    ReleaseWindow();
    window_ = window;
    dc_ = dc;
    return true;
}

void WglContext::ReleaseWindow() {
    if (window_ && dc_) ReleaseDC(static_cast<HWND>(window_), static_cast<HDC>(dc_));
    window_ = nullptr;
    dc_ = nullptr;
}

void WglContext::Destroy() {
    if (context_) {
        if (wglGetCurrentContext() == context_) wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(static_cast<HGLRC>(context_));
        context_ = nullptr;
    }
    ReleaseWindow();
}

void WglContext::SetSwapInterval(int interval) {
    if (gWgl.swapInterval) gWgl.swapInterval(interval);
}

void WglContext::Swap() {
    if (dc_) SwapBuffers(static_cast<HDC>(dc_));
}

HINSTANCE gModuleInstance = nullptr;

bool ModuleFilePath(wchar_t* out, int capacity) {
    if (!out || capacity <= 0) return false;
    out[0] = 0;
    if (!gModuleInstance) return false;
    const DWORD n = GetModuleFileNameW(gModuleInstance, out, static_cast<DWORD>(capacity));
    if (n == 0 || n >= static_cast<DWORD>(capacity)) {
        out[0] = 0;
        return false;
    }
    out[n] = 0;
    return true;
}

} // namespace urgl_win32

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        urgl_win32::gModuleInstance = instance;
        DisableThreadLibraryCalls(instance);
        // Core and Engine are already loaded; the class must exist before LoadLibrary returns.
        UrGLDrvProcessAttach();
    }
    return TRUE;
}
