// Loads the finished DLLs outside the game. They need no extra files, say which game they are
// made for, and leave their class unregistered. Usage: test_win_load DLL...
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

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

bool CheckDll(const char* path) {
    gDebugText.clear();
    const HMODULE dll = LoadLibraryA(path);
    if (!dll) {
        std::printf("FAIL: %s does not load (error %lu)\n", path, GetLastError());
        return false;
    }
    const auto* const renderClass =
        reinterpret_cast<void* const*>(GetProcAddress(dll, "autoclassUUrGLRenderDevice"));
    const bool unregistered = renderClass && !*renderClass;
    const bool explained = gDebugText.find("does not fit this game") != std::string::npos;
    FreeLibrary(dll);
    if (!unregistered) std::printf("FAIL: %s registered its class without a game\n", path);
    if (!explained) std::printf("FAIL: %s does not say that it is in the wrong game\n", path);
    return unregistered && explained;
}

} // namespace

int main(int argc, char** argv) {
    void* const handler = AddVectoredExceptionHandler(1, &CaptureDebugText);
    bool ok = handler && argc > 1;
    for (int i = 1; i < argc; ++i) ok = CheckDll(argv[i]) && ok;
    if (handler) RemoveVectoredExceptionHandler(handler);
    std::printf(ok ? "test_win_load: %d DLLs OK\n" : "test_win_load: FAILED (%d DLLs)\n", argc - 1);
    return ok ? 0 : 1;
}
