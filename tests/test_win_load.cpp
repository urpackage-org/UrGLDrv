// Loads the finished DLLs outside the game. They need no extra files, say which game they are
// made for, and leave their class unregistered. Build the DLLs first and run this from the
// repository folder.
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

struct Build {
    const char* path;
    const char* game;
};
#if defined(_WIN64)
constexpr Build kBuilds[] = {{"build_win64\\UrGLDrv.dll", "UT2004 v3374 (64-bit)"},
                             {"build_ut99_win64\\UrGLDrv.dll", "UT99 v469f (64-bit)"}};
#else
constexpr Build kBuilds[] = {{"build_win32\\UrGLDrv.dll", "UT2004 v3369 (32-bit)"},
                             {"build_ut99_win32\\UrGLDrv.dll", "UT99 v469f (32-bit)"},
                             {"build_ut99_436_win32\\UrGLDrv.dll", "UT99 v436 (32-bit)"}};
#endif

std::string gDebugText;

// OutputDebugStringA raises an exception that carries the text.
LONG CALLBACK CaptureDebugText(EXCEPTION_POINTERS* info) {
    constexpr DWORD kPrintException = 0x40010006;
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    if (record.ExceptionCode != kPrintException || record.NumberParameters < 2) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    gDebugText += reinterpret_cast<const char*>(record.ExceptionInformation[1]);
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool CheckDll(const Build& build) {
    gDebugText.clear();
    const HMODULE dll = LoadLibraryA(build.path);
    if (!dll) {
        std::printf("FAIL: %s does not load (error %lu)\n", build.path, GetLastError());
        return false;
    }
    const auto* const renderClass =
        reinterpret_cast<void* const*>(GetProcAddress(dll, "autoclassUUrGLRenderDevice"));
    const bool unregistered = renderClass && !*renderClass;
    const std::string expected =
        std::string("is made for ") + build.game + " and does not fit this game";
    const bool explained = gDebugText.find(expected) != std::string::npos;
    FreeLibrary(dll);
    if (!unregistered) std::printf("FAIL: %s registered its class without a game\n", build.path);
    if (!explained) std::printf("FAIL: %s does not say \"%s\"\n", build.path, expected.c_str());
    return unregistered && explained;
}

} // namespace

int main() {
    void* const handler = AddVectoredExceptionHandler(1, &CaptureDebugText);
    bool ok = handler != nullptr;
    for (const Build& build : kBuilds) ok = CheckDll(build) && ok;
    if (handler) RemoveVectoredExceptionHandler(handler);
    std::puts(ok ? "test_win_load: all DLLs OK" : "test_win_load: FAILED");
    return ok ? 0 : 1;
}
