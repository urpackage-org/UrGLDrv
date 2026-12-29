// Everything that needs <windows.h>, behind an interface free of Windows types so it can be
// used next to include/ue2_abi_3369_win32.h.
#pragma once

#include <cstdio>

namespace urgl_win32 {

using LogFn = void (*)(const char*);

// GetProcAddress on an already loaded module; nullptr when either is missing.
void* FindExport(const wchar_t* module, const char* name);
void DebugOut(const char* message);

// Imports are resolved inside DllMain, before we can rely on the engine logger.
inline void ReportMissingExport(const char* name, LogFn debugOut = DebugOut,
                                std::FILE* errors = stderr) {
    debugOut("UrGLDrv: missing engine export:");
    debugOut(name);
    if (errors) std::fprintf(errors, "UrGLDrv: missing engine export: %s\n", name);
}

// Every download holds a file called UrGLDrv.dll, so say it when the wrong one is in place.
inline void ReportWrongGame(const char* madeFor, LogFn log) {
    char line[256];
    std::snprintf(line, sizeof(line),
                  "UrGLDrv: this UrGLDrv.dll is made for %s and does not fit this game. Use the "
                  "download for your game version.",
                  madeFor);
    log(line);
}

// wglGetProcAddress with the opengl32.dll fallback for GL 1.x names.
void* GetGLProc(const char* name);

// Converts UTF-8 to UTF-16, truncating on a character boundary. Always terminates out.
void Utf8ToWide(const char* text, wchar_t* out, int capacity);
// Full path to the UrGLDrv.dll binary; false on failure. Always terminates out if capacity > 0.
bool ModuleFilePath(wchar_t* out, int capacity);

// Snapshot of the current fullscreen mode owner and dimensions for SetRes() rollback.
struct FullscreenSnapshot {
    const void* owner = nullptr;
    int width = 0;
    int height = 0;
    int bpp = 0;
    unsigned refreshHz = 0; // Zero lets Windows choose.
};

// CDS_FULLSCREEN mode switch, owned by the device that made it. Restore is a no-op for
// anyone but the current owner. When outWidth/outHeight are non-null, writes the actual
// (possibly snapped) display mode dimensions applied.
FullscreenSnapshot SaveFullscreenState();
bool ApplyFullscreenMode(const void* owner, int width, int height, int bpp,
                         int* outWidth = nullptr, int* outHeight = nullptr,
                         LogFn log = nullptr);
bool RestoreFullscreenMode(const void* owner, LogFn log = nullptr,
                           bool releaseOwnerOnFailure = false);
bool RollbackFullscreenState(const void* caller, const FullscreenSnapshot& prev,
                             LogFn log = nullptr);
// After a failed switch, size the viewport to the active display. For a new desktop-sized
// request, pass the requesting device to ignore its own temporary fullscreen mode.
void DesktopSize(int* width, int* height, const void* requester = nullptr);

// Puts a fullscreen window over the whole screen. WinDrv does that itself only for the drivers it
// knows: by class name in UT99 v436 and UT2004 v3369, by GIsOpenGL in v3374. Any other window stays
// where it was, so the picture is shifted and the desktop shows. False for a view inside another
// window (map editors) and when the window could not be placed.
// `dropMaximized` is for v3369, which goes to fullscreen when its window is maximised. Windows
// maximises such a window again once the display has its own size back, and the game would return
// to fullscreen at once.
bool CoverScreen(void* hwnd, int width, int height, bool dropMaximized = false);

// One OpenGL 4.3+ Core context bound to one window.
class WglContext {
public:
    WglContext() = default;
    WglContext(const WglContext&) = delete;
    WglContext& operator=(const WglContext&) = delete;
    ~WglContext() { Destroy(); }

    bool Create(void* hwnd, LogFn log, bool requireStencil = true);
    // False when hwnd is not the window this context is bound to, or it died.
    bool MakeCurrent(void* hwnd);
    bool MakeCurrent() { return MakeCurrent(window_); }
    // Makes the existing context current on another window, so GL objects can be released.
    bool Rebind(void* hwnd);
    void Destroy();
    bool HasContext() const { return context_ != nullptr; }
    bool IsBoundTo(void* hwnd) const { return context_ != nullptr && hwnd != nullptr && hwnd == window_; }
    void SetSwapInterval(int interval);
    bool Swap();

private:
    void ReleaseWindow();
    void LogMakeCurrentFailure(const char* reason);

    void* window_ = nullptr;  // HWND
    void* dc_ = nullptr;      // HDC
    void* context_ = nullptr; // HGLRC
    LogFn log_ = nullptr;     // from Create(), so Rebind()/MakeCurrent()/Swap() can report failures
    bool requireStencil_ = true;
    int pixelFormat_ = 0;     // pixel format index used when creating context_
    int stencilBits_ = -1;    // actual stencil depth of context_'s original window
    unsigned makeCurrentFailCount_ = 0;
    unsigned swapFailCount_ = 0;
};

} // namespace urgl_win32

// Implemented by the device; called from DllMain(DLL_PROCESS_ATTACH).
void UrGLDrvProcessAttach();
