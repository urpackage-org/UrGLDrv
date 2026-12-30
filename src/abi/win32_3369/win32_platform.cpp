#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../gl/urgl_config.h"
#include "win32_mode_select.h"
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

PIXELFORMATDESCRIPTOR LegacyFormat(BYTE stencilBits = 8) {
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = stencilBits;
    return pfd;
}

void EmitLog(LogFn log, const char* msg) {
    if (log && msg) log(msg);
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

bool UsablePixelFormat(HDC dc, int format, bool requireStencil,
                       PIXELFORMATDESCRIPTOR* outPfd = nullptr) {
    PIXELFORMATDESCRIPTOR pfd{};
    if (!DescribePixelFormat(dc, format, sizeof(pfd), &pfd)) return false;
    if (outPfd) *outPfd = pfd;
    PixelFormatSummary summary{};
    summary.drawToWindow = (pfd.dwFlags & PFD_DRAW_TO_WINDOW) != 0;
    summary.supportOpenGL = (pfd.dwFlags & PFD_SUPPORT_OPENGL) != 0;
    summary.doubleBuffer = (pfd.dwFlags & PFD_DOUBLEBUFFER) != 0;
    summary.rgba = (pfd.iPixelType == PFD_TYPE_RGBA);
    summary.colorBits = pfd.cColorBits;
    summary.depthBits = pfd.cDepthBits;
    summary.stencilBits = pfd.cStencilBits;
    return IsUsablePixelFormatSummary(summary, requireStencil);
}

// A window's pixel format can only ever be set once.
// When requiredStencilPresence >= 0 (0 = stencil-less, 1 = stencil >= 8), both existing and
// newly-selected pixel formats must match that stencil class so an existing HGLRC stays valid.
bool EnsurePixelFormat(HDC dc, LogFn log, bool requireStencil, bool preferStencil = true,
                       int preferredFormat = 0, int requiredStencilPresence = -1) {
    const auto matchesStencilClass = [&](const PIXELFORMATDESCRIPTOR& pfd) -> bool {
        if (requiredStencilPresence < 0) return true;
        return requiredStencilPresence > 0 ? (pfd.cStencilBits >= 8) : (pfd.cStencilBits == 0);
    };
    if (const int existing = GetPixelFormat(dc); existing != 0) {
        PIXELFORMATDESCRIPTOR pfd{};
        if (UsablePixelFormat(dc, existing, requireStencil, &pfd) && matchesStencilClass(pfd)) {
            return true;
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "UrGLDrv: existing pixel format %d incompatible (flags=0x%lx type=%u "
                      "color=%u depth=%u stencil=%u requireStencil=%d reqClass=%d)",
                      existing, static_cast<unsigned long>(pfd.dwFlags),
                      static_cast<unsigned>(pfd.iPixelType),
                      static_cast<unsigned>(pfd.cColorBits),
                      static_cast<unsigned>(pfd.cDepthBits),
                      static_cast<unsigned>(pfd.cStencilBits), requireStencil ? 1 : 0,
                      requiredStencilPresence);
        EmitLog(log, buf);
        return false;
    }
    if (preferredFormat > 0) {
        PIXELFORMATDESCRIPTOR prefPfd{};
        if (UsablePixelFormat(dc, preferredFormat, requireStencil, &prefPfd) &&
            matchesStencilClass(prefPfd) && SetPixelFormat(dc, preferredFormat, &prefPfd)) {
            return true;
        }
    }
    int format = 0;
    if (gWgl.choosePixelFormat) {
        const auto tryArb = [&](int alphaBits, int depthBits, int stencilBits) -> int {
            const int attribs[] = {
                kDrawToWindow, 1,         kSupportOpenGL, 1,
                kDoubleBuffer, 1,         kAcceleration,  kFullAcceleration,
                kPixelType,    kTypeRgba, kColorBits,     24,
                kAlphaBits,    alphaBits, kDepthBits,     depthBits,
                kStencilBits,  stencilBits, 0,
            };
            int picked = 0;
            UINT count = 0;
            if (!gWgl.choosePixelFormat(dc, attribs, nullptr, 1, &picked, &count) || !count) {
                return 0;
            }
            PIXELFORMATDESCRIPTOR pickedPfd{};
            return (UsablePixelFormat(dc, picked, requireStencil, &pickedPfd) &&
                    matchesStencilClass(pickedPfd))
                       ? picked
                       : 0;
        };
        if (preferStencil || requireStencil) {
            format = tryArb(8, 24, 8);
            if (!format && !requireStencil) format = tryArb(0, 24, 0);
            if (!format && !requireStencil) format = tryArb(0, 16, 0);
        } else {
            format = tryArb(0, 24, 0);
            if (!format) format = tryArb(0, 16, 0);
            if (!format) format = tryArb(8, 24, 8);
        }
    }
    PIXELFORMATDESCRIPTOR pfd = LegacyFormat((preferStencil || requireStencil) ? 8 : 0);
    if (!format) {
        format = ChoosePixelFormat(dc, &pfd);
        PIXELFORMATDESCRIPTOR chosen{};
        if (format &&
            (!UsablePixelFormat(dc, format, requireStencil, &chosen) ||
             !matchesStencilClass(chosen))) {
            format = 0;
        }
    }
    if (!format && !requireStencil) {
        pfd = LegacyFormat((preferStencil || requireStencil) ? 0 : 8);
        format = ChoosePixelFormat(dc, &pfd);
        PIXELFORMATDESCRIPTOR chosen{};
        if (format && (!UsablePixelFormat(dc, format, false, &chosen) ||
                       !matchesStencilClass(chosen))) {
            format = 0;
        }
    }
    if (!format) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "UrGLDrv: no usable OpenGL pixel format (requireStencil=%d, err=%lu)",
                      requireStencil ? 1 : 0, static_cast<unsigned long>(GetLastError()));
        EmitLog(log, buf);
        return false;
    }
    DescribePixelFormat(dc, format, sizeof(pfd), &pfd);
    if (!SetPixelFormat(dc, format, &pfd)) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "UrGLDrv: SetPixelFormat(%d) failed (err=%lu)", format,
                      static_cast<unsigned long>(GetLastError()));
        EmitLog(log, buf);
        return false;
    }
    return true;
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

static DisplayModeInfo DisplaySettings(DWORD which) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(nullptr, which, &dm)) return {};
    return {static_cast<int>(dm.dmPelsWidth), static_cast<int>(dm.dmPelsHeight),
            static_cast<int>(dm.dmBitsPerPel), static_cast<unsigned>(dm.dmDisplayFrequency)};
}

static bool SetFullscreenMode(const void* owner, int width, int height, int bpp,
                              std::optional<unsigned> rollbackHz, int* outWidth, int* outHeight,
                              LogFn log) {
    if (width <= 0 || height <= 0 || bpp <= 0) return false;
    // The WGL context is always 32-bit RGBA; modern Windows rejects 16bpp modes (UT99 v436 default).
    const int targetBpp = (bpp < 32) ? 32 : bpp;

    const bool allowSnap = !rollbackHz.has_value();
    const unsigned registryHz = allowSnap ? DisplaySettings(ENUM_REGISTRY_SETTINGS).refreshHz : 0;
    const unsigned currentHz = allowSnap && registryHz <= 1
                                   ? DisplaySettings(ENUM_CURRENT_SETTINGS).refreshHz
                                   : 0;
    const unsigned preferredHz = PreferredRefreshHz(registryHz, currentHz, rollbackHz);

    // Stream available display modes with zero heap allocation and snap to the closest mode
    // when allowSnap is true and the requested resolution (e.g. UT99 default 1024x768) is not
    // listed by the display driver.
    DisplayModeSelector selector(width, height, targetBpp, preferredHz);
    for (DWORD i = 0; allowSnap && i < 4096; ++i) {
        DEVMODEW candidate{};
        candidate.dmSize = sizeof(candidate);
        if (!EnumDisplaySettingsW(nullptr, i, &candidate)) break;
        if (candidate.dmPelsWidth == 0 || candidate.dmPelsHeight == 0) continue;
        selector.Consider(DisplayModeInfo{
            static_cast<int>(candidate.dmPelsWidth),
            static_cast<int>(candidate.dmPelsHeight),
            static_cast<int>(candidate.dmBitsPerPel),
            static_cast<unsigned>(candidate.dmDisplayFrequency),
        });
    }

    int targetWidth = width;
    int targetHeight = height;
    DWORD bestHz = preferredHz;
    const SelectedDisplayMode& selected = selector.Best();
    if (selected.found && allowSnap) {
        targetWidth = selected.width;
        targetHeight = selected.height;
        bestHz = static_cast<DWORD>(selected.refreshHz);
        if (!selected.exactSize && log) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "UrGLDrv: fullscreen mode %dx%d unavailable; snapping to %dx%d",
                          width, height, targetWidth, targetHeight);
            log(buf);
        }
    }

    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmPelsWidth = static_cast<DWORD>(targetWidth);
    mode.dmPelsHeight = static_cast<DWORD>(targetHeight);
    mode.dmBitsPerPel = static_cast<DWORD>(targetBpp);
    static_assert(DISP_CHANGE_SUCCESSFUL == 0);
    const LONG rc = ChangeDisplayMode(bestHz > 1, !allowSnap, [&](bool position, bool refresh) {
        // Match OldUnreal UT99 OpenGLDrv (DM_PELSWIDTH | DM_PELSHEIGHT | DM_POSITION, without
        // DM_BITSPERPEL which some Windows 10/11 drivers reject on mode transitions).
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        if (position) mode.dmFields |= DM_POSITION;
        if (refresh) mode.dmFields |= DM_DISPLAYFREQUENCY;
        mode.dmDisplayFrequency = refresh ? bestHz : 0;
        return ChangeDisplaySettingsW(&mode, CDS_FULLSCREEN);
    });
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        if (log) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "UrGLDrv: ChangeDisplaySettingsW(%dx%d) failed (rc=%ld)",
                          targetWidth, targetHeight, static_cast<long>(rc));
            log(buf);
        }
        return false;
    }
    // Query the actual active display frequency so rollback restores the real Hz even when
    // the driver-default retry cleared mode.dmDisplayFrequency to 0.
    DWORD actualHz = mode.dmDisplayFrequency;
    DEVMODEW actual{};
    actual.dmSize = sizeof(actual);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &actual) &&
        actual.dmDisplayFrequency > 1) {
        actualHz = actual.dmDisplayFrequency;
    }
    gModeRefresh = actualHz;
    gModeOwner = owner;
    gModeWidth = targetWidth;
    gModeHeight = targetHeight;
    gModeBpp = targetBpp;
    if (outWidth) *outWidth = targetWidth;
    if (outHeight) *outHeight = targetHeight;
    return true;
}

bool ApplyFullscreenMode(const void* owner, int width, int height, int bpp,
                         int* outWidth, int* outHeight, LogFn log) {
    return SetFullscreenMode(owner, width, height, bpp, std::nullopt, outWidth, outHeight, log);
}

bool RestoreFullscreenMode(const void* owner, LogFn log, bool releaseOwnerOnFailure) {
    if (!owner || gModeOwner != owner) return true;
    const LONG rc = ChangeDisplaySettingsW(nullptr, 0);
    if (rc == DISP_CHANGE_SUCCESSFUL) {
        gModeOwner = nullptr;
        gModeWidth = 0;
        gModeHeight = 0;
        gModeBpp = 0;
        gModeRefresh = 0;
        return true;
    }
    if (log) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "UrGLDrv: ChangeDisplaySettingsW(desktop restore) failed (rc=%ld)",
                      static_cast<long>(rc));
        log(buf);
    }
    if (releaseOwnerOnFailure) {
        gModeOwner = nullptr;
        gModeWidth = 0;
        gModeHeight = 0;
        gModeBpp = 0;
        gModeRefresh = 0;
    }
    return false;
}

bool RollbackFullscreenState(const void* caller, const FullscreenSnapshot& prev, LogFn log) {
    if (prev.owner != nullptr && prev.width > 0 && prev.height > 0 && prev.bpp > 0) {
        // Restore the previous fullscreen owner's exact mode (including when caller took over
        // fullscreen from another device instance). Never silently snap during rollback.
        if (gModeOwner != caller && gModeOwner != nullptr) return true;
        if (SetFullscreenMode(prev.owner, prev.width, prev.height, prev.bpp, prev.refreshHz,
                              nullptr, nullptr, log)) {
            return true;
        }
        EmitLog(log, "UrGLDrv: rollback failed to restore previous fullscreen mode; restoring desktop");
        const LONG rc = ChangeDisplaySettingsW(nullptr, 0);
        if (rc == DISP_CHANGE_SUCCESSFUL) {
            gModeOwner = nullptr;
            gModeWidth = 0;
            gModeHeight = 0;
            gModeBpp = 0;
            gModeRefresh = 0;
        } else if (log) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "UrGLDrv: ChangeDisplaySettingsW(rollback desktop) failed (rc=%ld)",
                          static_cast<long>(rc));
            log(buf);
        }
        return false;
    }
    if (gModeOwner == caller) {
        return RestoreFullscreenMode(caller, log);
    }
    return true;
}

void DesktopSize(int* width, int* height, const void* requester) {
    if (!width || !height) return;
    DisplayModeInfo owned{};
    if (requester && requester == gModeOwner) owned = {gModeWidth, gModeHeight};
    const auto mode = SelectDesktopMode(DisplaySettings(ENUM_CURRENT_SETTINGS),
                                        DisplaySettings(ENUM_REGISTRY_SETTINGS),
                                        {GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)},
                                        owned);
    *width = mode.width;
    *height = mode.height;
}

static bool CoversScreen(HWND window, int width, int height) {
    RECT client{};
    POINT origin{0, 0};
    return GetClientRect(window, &client) && ClientToScreen(window, &origin) && origin.x == 0 &&
           origin.y == 0 && client.right == width && client.bottom == height;
}

bool CoverScreen(void* hwnd, int width, int height, bool dropMaximized) {
    const HWND window = static_cast<HWND>(hwnd);
    if (!IsWindow(window) || width <= 0 || height <= 0) return false;
    const LONG style = GetWindowLongW(window, GWL_STYLE);
    if (style & WS_CHILD) return false;
    const bool maximized = dropMaximized && (style & WS_MAXIMIZE);
    if (!maximized && CoversScreen(window, width, height)) return true;

    // In fullscreen the game answers WM_SIZE by moving its window back, so keep this move from it.
    // WinDrv does the same when it moves the window: its messages go to the default procedure.
    const bool unicode = IsWindowUnicode(window) != FALSE; // the A and W calls would change it
    const auto setProcedure = [window, unicode](LONG_PTR procedure) {
        return unicode ? SetWindowLongPtrW(window, GWLP_WNDPROC, procedure)
                       : SetWindowLongPtrA(window, GWLP_WNDPROC, procedure);
    };
    const LONG_PTR gameProcedure =
        setProcedure(reinterpret_cast<LONG_PTR>(unicode ? &DefWindowProcW : &DefWindowProcA));
    if (!gameProcedure) return false;
    if (maximized) SetWindowLongW(window, GWL_STYLE, style & ~WS_MAXIMIZE);
    SetWindowPos(window, nullptr, 0, 0, width, height,
                 SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    setProcedure(gameProcedure);
    return CoversScreen(window, width, height);
}

bool WglContext::Create(void* hwnd, LogFn log, bool requireStencil) {
    Destroy();
    log_ = log;
    requireStencil_ = requireStencil;
    makeCurrentFailCount_ = 0;
    swapFailCount_ = 0;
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
        char buf[128];
        std::snprintf(buf, sizeof(buf), "UrGLDrv: GetDC failed (err=%lu)",
                      static_cast<unsigned long>(GetLastError()));
        emitLog(buf);
        return false;
    }
    window_ = window;
    dc_ = dc;
    if (!EnsurePixelFormat(dc, log_, requireStencil_)) {
        emitLog("UrGLDrv: no usable pixel format");
        Destroy();
        return false;
    }
    pixelFormat_ = GetPixelFormat(dc);
    PIXELFORMATDESCRIPTOR chosenPfd{};
    if (pixelFormat_ > 0 && DescribePixelFormat(dc, pixelFormat_, sizeof(chosenPfd), &chosenPfd)) {
        stencilBits_ = static_cast<int>(chosenPfd.cStencilBits);
    } else {
        stencilBits_ = requireStencil_ ? 8 : -1;
    }
    const int attribs[] = {
        kMajorVersion, 4, kMinorVersion, 3, kProfileMask, kCoreProfileBit,
        kContextFlags, urgl::EnvFlagSet("URGL_GL_DEBUG") ? kContextDebugBit : 0, 0,
    };
    context_ = gWgl.createContext(dc, nullptr, attribs);
    if (!context_ || !wglMakeCurrent(dc, static_cast<HGLRC>(context_))) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "UrGLDrv: cannot create/bind OpenGL 4.3 Core context (ctx=%d err=%lu)",
                      context_ ? 1 : 0, static_cast<unsigned long>(GetLastError()));
        emitLog(buf);
        Destroy();
        return false;
    }
    return true;
}

void WglContext::LogMakeCurrentFailure(const char* reason) {
    constexpr unsigned kMaxLogged = 5;
    ++makeCurrentFailCount_;
    if (log_ && makeCurrentFailCount_ <= kMaxLogged) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "UrGLDrv: MakeCurrent failed (%s, err=%lu, count=%u)",
                      reason, static_cast<unsigned long>(GetLastError()), makeCurrentFailCount_);
        log_(buf);
    }
}

bool WglContext::MakeCurrent(void* hwnd) {
    if (!context_) {
        LogMakeCurrentFailure("no context");
        return false;
    }
    if (!hwnd || hwnd != window_) {
        LogMakeCurrentFailure("window handle mismatch");
        return false;
    }
    if (!IsWindow(static_cast<HWND>(hwnd))) {
        LogMakeCurrentFailure("window destroyed");
        return false;
    }
    const HDC dc = static_cast<HDC>(dc_);
    if (!dc) {
        LogMakeCurrentFailure("null DC");
        return false;
    }
    // Guard against recycled HWND/HDC handles belonging to a different window.
    if (WindowFromDC(dc) != static_cast<HWND>(window_)) {
        LogMakeCurrentFailure("stale DC");
        return false;
    }
    if (GetPixelFormat(dc) == 0) {
        LogMakeCurrentFailure("pixel format unset");
        return false;
    }
    if (wglGetCurrentContext() == context_ && wglGetCurrentDC() == dc) {
        if (makeCurrentFailCount_ > 0) {
            if (log_) log_("UrGLDrv: MakeCurrent recovered");
            makeCurrentFailCount_ = 0;
        }
        return true;
    }
    if (wglMakeCurrent(dc, static_cast<HGLRC>(context_)) == FALSE) {
        LogMakeCurrentFailure("wglMakeCurrent returned FALSE");
        return false;
    }
    if (makeCurrentFailCount_ > 0) {
        if (log_) log_("UrGLDrv: MakeCurrent recovered");
        makeCurrentFailCount_ = 0;
    }
    return true;
}

bool WglContext::Rebind(void* hwnd) {
    if (!context_ || !hwnd) return false;
    const HWND window = static_cast<HWND>(hwnd);
    const HDC dc = GetDC(window);
    if (!dc) {
        if (log_) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "UrGLDrv: Rebind GetDC failed (err=%lu)",
                          static_cast<unsigned long>(GetLastError()));
            log_(buf);
        }
        return false;
    }
    const bool preferStencil = (stencilBits_ != 0);
    const int reqStencilClass = (stencilBits_ >= 0) ? (stencilBits_ > 0 ? 1 : 0) : -1;
    if (!EnsurePixelFormat(dc, log_, requireStencil_, preferStencil, pixelFormat_,
                           reqStencilClass)) {
        if (log_) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "UrGLDrv: Rebind pixel format failed (err=%lu)",
                          static_cast<unsigned long>(GetLastError()));
            log_(buf);
        }
        ReleaseDC(window, dc);
        return false;
    }
    if (!wglMakeCurrent(dc, static_cast<HGLRC>(context_))) {
        if (log_) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "UrGLDrv: Rebind wglMakeCurrent failed (err=%lu)",
                          static_cast<unsigned long>(GetLastError()));
            log_(buf);
        }
        ReleaseDC(window, dc);
        return false;
    }
    ReleaseWindow();
    window_ = window;
    dc_ = dc;
    pixelFormat_ = GetPixelFormat(dc);
    makeCurrentFailCount_ = 0;
    swapFailCount_ = 0;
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
    pixelFormat_ = 0;
    stencilBits_ = -1;
    makeCurrentFailCount_ = 0;
    swapFailCount_ = 0;
}

void WglContext::SetSwapInterval(int interval) {
    if (gWgl.swapInterval) gWgl.swapInterval(interval);
}

bool WglContext::Swap() {
    constexpr unsigned kMaxLogged = 5;
    const HDC dc = static_cast<HDC>(dc_);
    if (!dc) {
        ++swapFailCount_;
        if (log_ && swapFailCount_ <= kMaxLogged) {
            log_("UrGLDrv: SwapBuffers skipped (null DC)");
        }
        return false;
    }
    if (SwapBuffers(dc) == FALSE) {
        ++swapFailCount_;
        if (log_ && swapFailCount_ <= kMaxLogged) {
            const DWORD err = GetLastError();
            const HWND hwnd = static_cast<HWND>(window_);
            char buf[224];
            std::snprintf(buf, sizeof(buf),
                          "UrGLDrv: SwapBuffers failed (err=%lu, isWindow=%d, dcMatch=%d, count=%u)",
                          static_cast<unsigned long>(err), hwnd && IsWindow(hwnd) ? 1 : 0,
                          (WindowFromDC(dc) == hwnd) ? 1 : 0, swapFailCount_);
            log_(buf);
        }
        return false;
    }
    if (swapFailCount_ > 0) {
        if (log_) log_("UrGLDrv: SwapBuffers recovered");
        swapFailCount_ = 0;
    }
    return true;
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

#ifndef URGL_NO_DLLMAIN
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        urgl_win32::gModuleInstance = instance;
        // Keep thread notifications for the static CRT used by the sidecar worker.
        // Core and Engine are already loaded; the class must exist before LoadLibrary returns.
        UrGLDrvProcessAttach();
    }
    return TRUE;
}
#endif
