// Everything that needs <windows.h>, behind an interface free of Windows types so it can be
// used next to include/ue2_abi_3369_win32.h.
#pragma once

namespace urgl_win32 {

using LogFn = void (*)(const char*);

// GetProcAddress on an already loaded module; nullptr when either is missing.
void* FindExport(const wchar_t* module, const char* name);
void DebugOut(const char* message);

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
// anyone but the current owner.
FullscreenSnapshot SaveFullscreenState();
bool ApplyFullscreenMode(const void* owner, int width, int height, int bpp);
void RestoreFullscreenMode(const void* owner);
void RollbackFullscreenState(const void* caller, const FullscreenSnapshot& prev);
void DesktopSize(int* width, int* height);

// One OpenGL 4.5 Core context bound to one window.
class WglContext {
public:
    WglContext() = default;
    WglContext(const WglContext&) = delete;
    WglContext& operator=(const WglContext&) = delete;
    ~WglContext() { Destroy(); }

    bool Create(void* hwnd, LogFn log);
    // False when hwnd is not the window this context is bound to, or it died.
    bool MakeCurrent(void* hwnd);
    bool MakeCurrent() { return MakeCurrent(window_); }
    // Makes the existing context current on another window, so GL objects can be released.
    bool Rebind(void* hwnd);
    void Destroy();
    bool HasContext() const { return context_ != nullptr; }
    void SetSwapInterval(int interval);
    void Swap();

private:
    void ReleaseWindow();

    void* window_ = nullptr;  // HWND
    void* dc_ = nullptr;      // HDC
    void* context_ = nullptr; // HGLRC
    LogFn log_ = nullptr;     // from Create(), so Rebind() can report failures
};

} // namespace urgl_win32

// Implemented by the device; called from DllMain(DLL_PROCESS_ATTACH).
void UrGLDrvProcessAttach();
