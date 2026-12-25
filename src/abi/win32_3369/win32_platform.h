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

// CDS_FULLSCREEN mode switch. Restore is a no-op when nothing was changed.
bool SetFullscreenMode(int width, int height);
void RestoreDisplayMode();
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
};

} // namespace urgl_win32

// Implemented by the device; called from DllMain(DLL_PROCESS_ATTACH).
void UrGLDrvProcessAttach();
