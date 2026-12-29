// The v436 driver takes the retail engine and refuses v469f, which still has the retail class
// but crashes at exit with a device made from it.
#include <cstdio>
#include <cstring>

#define FindExport FakeExport // the driver looks the engine's functions up here
#include "../src/abi/ut99_469_win/UrGLRenderDevice.cpp"
#undef FindExport

#if !defined(URGL_UT99_436)
#error This test is for the v436 build.
#endif

namespace {
bool gIsV469 = false;
void* gExport[256];
} // namespace

void* urgl_win32::FakeExport(const wchar_t*, const char* name) {
    return gIsV469 || !std::strstr(name, "OldUnreal469") ? gExport : nullptr;
}

int main() {
    const bool takesRetail = ResolveImports();
    gIsV469 = true;
    const bool takesV469 = ResolveImports();
    if (!takesRetail) std::puts("FAIL: the v436 driver refuses the retail engine");
    if (takesV469) std::puts("FAIL: the v436 driver accepts the v469f engine");
    if (!takesRetail || takesV469) return 1;
    std::puts("test_win_imports: OK");
    return 0;
}
