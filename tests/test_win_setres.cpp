// SetRes() of each Windows driver, called by a stand-in for a game that leaves its fullscreen
// window where it was and moves it back there on WM_SIZE. The window has to cover the screen before
// OpenGL is set up on it, and UT2004's switches have to be right before the game does its part.
// The display mode stays as it is, the window is hidden and OpenGL is a fake.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

#include "fake_gl.h"

// The parts that would touch the display or a real OpenGL.
#define SaveFullscreenState FakeSaveFullscreenState
#define ApplyFullscreenMode FakeApplyFullscreenMode
#define RestoreFullscreenMode FakeRestoreFullscreenMode
#define RollbackFullscreenState FakeRollbackFullscreenState
#define WglContext FakeWglContext
#define GetGLProc FakeGetGLProc
#if defined(URGL_TEST_UT99_WIN)
#include "../src/abi/ut99_469_win/UrGLRenderDevice.cpp"
#elif defined(_WIN64)
#include "../src/abi/linux_3374/material_translate.cpp"
#include "../src/abi/win64_3374/UrGLRenderDevice.cpp"
#else
#include "../src/abi/linux_3374/material_translate.cpp"
#include "../src/abi/win32_3369/UrGLRenderDevice.cpp"
#endif
#undef SaveFullscreenState
#undef ApplyFullscreenMode
#undef RestoreFullscreenMode
#undef RollbackFullscreenState
#undef WglContext
#undef GetGLProc

// <windows.h> does not go together with the engine's own names.
extern "C" {
__declspec(dllimport) void* __stdcall CreateWindowExW(unsigned, const wchar_t*, const wchar_t*,
                                                      unsigned, int, int, int, int, void*, void*,
                                                      void*, void*);
__declspec(dllimport) int __stdcall DestroyWindow(void*);
__declspec(dllimport) int __stdcall GetClientRect(void*, int*);
__declspec(dllimport) int __stdcall ClientToScreen(void*, int*);
__declspec(dllimport) int __stdcall MoveWindow(void*, int, int, int, int, int);
__declspec(dllimport) int __stdcall IsZoomed(void*);
__declspec(dllimport) std::intptr_t __stdcall DefWindowProcW(void*, unsigned, std::uintptr_t,
                                                             std::intptr_t);
#if defined(_WIN64)
__declspec(dllimport) std::intptr_t __stdcall SetWindowLongPtrW(void*, int, std::intptr_t);
#else
__declspec(dllimport) long __stdcall SetWindowLongW(void*, int, long);
#endif
}

namespace {

int g_failures = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);  \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

struct Place {
    int x = -1, y = -1, width = -1, height = -1;
    bool operator==(const Place&) const = default;
};
constexpr Place kSaved{152, 152, 400, 300};

Place PlaceOf(void* window) {
    int client[4] = {}, origin[2] = {};
    GetClientRect(window, client);
    ClientToScreen(window, origin);
    return {origin[0], origin[1], client[2], client[3]};
}

struct Game {
    void* window = nullptr;
    bool hasOpenGL = true;
#if !defined(URGL_TEST_UT99_WIN)
    UUrGLRenderDevice* closing = nullptr;
    int shutdownCallbacks = 0;
#endif
    UUrGLRenderDevice* exitOnResize = nullptr;
    UUrGLRenderDevice* exitOnWindow = nullptr;
    UUrGLRenderDevice* exitOnRestore = nullptr;
    bool refusesResize = false;
    bool refusesMode = false;    // Windows has no such display mode
    bool refusesDesktop = false; // nor does it go back to the desktop's own
    bool windowThrows = false; // the next GetWindow() does
    bool moving = false;       // the game moves its window itself
    Place whenOpenGLCame;      // the window when the driver set up OpenGL on it
    int resizes = 0;
    bool fullscreen = false; // asked for in the last ResizeViewport
    urgl_win32::FullscreenSnapshot display{}; // no owner: the desktop's own mode
    bool switchesRight = true;
    int contextsEnded = 0;
    int deletesBefore = 0;   // gGlDeletes when the last context ended
    INT isOpenGL = 0;        // as a Direct3D or Pixomatic driver leaves them
    INT isPixomatic = 1;
} game;

#if defined(_WIN64)
#define GAME_CALL
#define GAME_EDX
#else
#define GAME_CALL __fastcall // `this` in ecx, the rest on the stack
#define GAME_EDX , void*
#endif

void MoveGameWindow(int width, int height) {
    game.moving = true;
    MoveWindow(game.window, kSaved.x, kSaved.y, width, height, 1);
    game.moving = false;
}

std::intptr_t __stdcall GameProc(void* window, unsigned message, std::uintptr_t wParam,
                                 std::intptr_t lParam) {
    constexpr unsigned kWmSize = 5;
    if (message == kWmSize && game.fullscreen && !game.moving) {
        MoveGameWindow(kSaved.width, kSaved.height);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

constexpr unsigned kPopup = 0x80000000u, kMaximized = 0x01000000u;

void OpenGameWindow(unsigned style = kPopup) {
    constexpr int kWindowProc = -4;
    game.window = CreateWindowExW(0, L"STATIC", L"game", style, kSaved.x, kSaved.y, kSaved.width,
                                  kSaved.height, nullptr, nullptr, nullptr, nullptr);
    if (!game.window) return;
#if defined(_WIN64)
    SetWindowLongPtrW(game.window, kWindowProc, reinterpret_cast<std::intptr_t>(&GameProc));
#else
    SetWindowLongW(game.window, kWindowProc, reinterpret_cast<long>(&GameProc));
#endif
}

void ExitOnce(UUrGLRenderDevice*& callback) {
    auto* device = std::exchange(callback, nullptr);
    if (!device) return;
#if defined(URGL_TEST_UT99_WIN)
#if defined(_WIN64)
    DeviceExit(device);
#else
    DeviceExit(device, nullptr);
#endif
#elif defined(_WIN64)
    DeviceExit(device, nullptr);
#else
    DeviceExit(device, nullptr, nullptr);
#endif
    CHECK(!device->Device);
}

INT GAME_CALL ResizeViewport(UViewport* self GAME_EDX, DWORD flags, INT x, INT y, INT) {
    ++game.resizes;
    ExitOnce(game.exitOnResize);
    if (game.isOpenGL != 1 || game.isPixomatic != 0) game.switchesRight = false;
    if (game.refusesResize) return 0;
    game.fullscreen = (flags & 1) != 0;
    x += x & 1; // the games only take even widths
    std::memcpy(reinterpret_cast<char*>(self) + kViewportSizeXOffset, &x, sizeof(x));
    std::memcpy(reinterpret_cast<char*>(self) + kViewportSizeYOffset, &y, sizeof(y));
    if (!game.fullscreen) MoveGameWindow(x, y);
    return 1;
}

void* GAME_CALL GetWindow(UViewport*) {
    ExitOnce(game.exitOnWindow);
    if (std::exchange(game.windowThrows, false)) throw 1;
    return game.window;
}

struct Viewport {
    void** vtable;
    char fields[0x1000];
};
static_assert(kViewportResizeSlot < 64 && kViewportGetWindowSlot < 64);

} // namespace

urgl_win32::FullscreenSnapshot urgl_win32::FakeSaveFullscreenState() { return game.display; }
bool urgl_win32::FakeApplyFullscreenMode(const void* owner, int width, int height, int bpp,
                                         int* outWidth, int* outHeight, LogFn) {
    if (game.refusesMode) return false;
    game.display = {owner, width, height, bpp, 60};
    if (outWidth) *outWidth = width;
    if (outHeight) *outHeight = height;
    return true;
}
bool urgl_win32::FakeRestoreFullscreenMode(const void* owner, LogFn, bool releaseOwner) {
    if (releaseOwner && game.exitOnRestore) {
        CHECK(!game.exitOnRestore->Device);
        ExitOnce(game.exitOnRestore);
    }
#if !defined(URGL_TEST_UT99_WIN)
    if (releaseOwner && game.closing) {
        // Simulate an engine callback during desktop restoration.
        ++game.shutdownCallbacks;
        CHECK(!game.closing->Device);
        CHECK(!ReadOffset<UBOOL>(game.closing, kRenderDeviceSupportsRenderTargetsOffset));
#if defined(_WIN64)
        CHECK(!DeviceInit(game.closing));
#else
        CHECK(!DeviceInit(game.closing, nullptr));
#endif
        CHECK(!game.closing->Device);
    }
#endif
    if (game.display.owner != owner) return true; // nothing to put back
    if (game.refusesDesktop) return false;
    game.display = {};
    return true;
}
bool urgl_win32::FakeRollbackFullscreenState(const void* caller, const FullscreenSnapshot& before,
                                             LogFn) {
    // Like the real one, this leaves a mode alone that somebody else has set.
    if (game.display.owner == caller || (before.owner && !game.display.owner)) {
        game.display = before;
    }
    return true;
}
void* urgl_win32::FakeGetGLProc(const char* name) {
    static const urgl::GLApi gl = FakeGL();
    return FindGLProc(gl, name);
}
bool urgl_win32::FakeWglContext::Create(void* window, LogFn, bool) {
    game.whenOpenGLCame = PlaceOf(window);
    window_ = game.hasOpenGL ? window : nullptr;
    context_ = window_;
    return game.hasOpenGL;
}
bool urgl_win32::FakeWglContext::MakeCurrent(void* window) {
    return game.hasOpenGL && IsBoundTo(window);
}
bool urgl_win32::FakeWglContext::Rebind(void*) { return false; }
void urgl_win32::FakeWglContext::Destroy() {
    if (context_) {
        ++game.contextsEnded;
        game.deletesBefore = gGlDeletes;
    }
    window_ = context_ = nullptr;
}
void urgl_win32::FakeWglContext::SetSwapInterval(int) {}
bool urgl_win32::FakeWglContext::Swap() { return true; }

namespace {

UBOOL SetRes(UUrGLRenderDevice* device, UViewport* viewport, int width, int height, bool full) {
#if defined(URGL_TEST_UT99_WIN)
    device->Viewport = viewport;
#if defined(_WIN64)
    return DeviceSetRes(device, width, height, 4, full);
#else
    return DeviceSetRes(device, nullptr, width, height, 4, full);
#endif
#elif defined(_WIN64)
    return DeviceSetRes(device, viewport, width, height, full, 32, 1);
#else
    return DeviceSetRes(device, nullptr, viewport, width, height, full, 32, 1);
#endif
}

#if !defined(URGL_TEST_UT99_WIN)
#if defined(_WIN64)
#define DEVICE_ARGS device
#else
#define DEVICE_ARGS device, nullptr
#endif

void CheckCaps(UUrGLRenderDevice* device, UBOOL ready) {
    CHECK(ReadOffset<UBOOL>(device, kRenderDeviceSupportsRenderTargetsOffset) == ready);
    CHECK(ReadOffset<UBOOL>(device, kRenderDeviceSupportsAuxRenderTargetsOffset) == ready);
#if defined(_WIN64)
    CHECK(ReadOffset<UBOOL>(device, kRenderDeviceSupportsNpotOffset) == ready);
#endif
}

void CheckShutdown(UUrGLRenderDevice* device, UViewport* viewport) {
    CheckCaps(device, 1);
    CHECK(DeviceInit(DEVICE_ARGS)); // repeated Init must preserve a working context
    CheckCaps(device, 1);
    CHECK(SetRes(device, viewport, 640, 480, true));
    DeviceFlush(DEVICE_ARGS, viewport);
    CHECK(ReadOffset<UBOOL>(device, kRenderDevicePrecacheOnFlipOffset) == 1);
    game.hasOpenGL = false; // shutdown after losing the current context
    game.closing = device;
    DeviceExit(DEVICE_ARGS, viewport);
    game.closing = nullptr;
    CHECK(game.shutdownCallbacks == 1);
    CHECK(!device->Device && !game.display.owner);
    CHECK(!ReadOffset<UBOOL>(device, kRenderDevicePrecacheOnFlipOffset));
    CheckCaps(device, 0);
    DeviceExit(DEVICE_ARGS, viewport);
    CHECK(DeviceGetRenderCaps(DEVICE_ARGS) != nullptr);
    CHECK(!device->Device);
    game.hasOpenGL = true;

    // Exit is reversible. Destroy is final, even if the engine queries caps again.
    CHECK(DeviceInit(DEVICE_ARGS));
    CheckCaps(device, 0);
    CHECK(SetRes(device, viewport, kSaved.width, kSaved.height, false));
    CheckCaps(device, 1);
    DeviceDestroy(DEVICE_ARGS);
    CheckCaps(device, 0);
    CHECK(!device->Device);
    CHECK(DeviceGetRenderCaps(DEVICE_ARGS) != nullptr);
    CHECK(!device->Device);
    DeviceUpdateGamma(DEVICE_ARGS, viewport);
    DevicePresent(DEVICE_ARGS, viewport);
    DeviceReadPixels(DEVICE_ARGS, viewport, nullptr, 0);
    CHECK(!device->Device);
    CHECK(!DeviceInit(DEVICE_ARGS));
    CHECK(!SetRes(device, viewport, 640, 480, false));
    CHECK(!device->Device);
    CheckCaps(device, 0);
}
#endif

void Run() {
    void* vtable[64] = {};
    vtable[kViewportResizeSlot] = reinterpret_cast<void*>(&ResizeViewport);
    vtable[kViewportGetWindowSlot] = reinterpret_cast<void*>(&GetWindow);
    static Viewport storage{};
    storage.vtable = vtable;
    UViewport* const viewport = reinterpret_cast<UViewport*>(&storage);
    alignas(16) static char deviceStorage[sizeof(UUrGLRenderDevice)] = {};
    UUrGLRenderDevice* const device = reinterpret_cast<UUrGLRenderDevice*>(deviceStorage);
#if !defined(URGL_TEST_UT99_WIN)
    gImports.isOpenGL = &game.isOpenGL;
    gImports.isPixomatic = &game.isPixomatic;
#else
    game.isOpenGL = 1; // UT99 has no such switches
    game.isPixomatic = 0;
#endif
    const INT oldOpenGL = game.isOpenGL, oldPixomatic = game.isPixomatic;
    OpenGameWindow();
    CHECK(game.window != nullptr);
    if (!game.window) return;
    CHECK(PlaceOf(game.window) == kSaved);

    // No usable OpenGL: the game goes on to its next driver and finds its switches as they were.
    game.hasOpenGL = false;
    CHECK(!SetRes(device, viewport, 640, 480, true));
#if !defined(URGL_TEST_UT99_WIN)
    auto requested = [&] { return ReadOffset<UBOOL>(device, kRenderDevicePrecacheOnFlipOffset); };
    CHECK(!requested());
    DeviceFlush(DEVICE_ARGS, viewport);
    CHECK(!requested());
#endif
    CHECK(game.resizes > 0 && game.switchesRight);
    CHECK((game.whenOpenGLCame == Place{0, 0, 640, 480}));
    CHECK(game.isOpenGL == oldOpenGL && game.isPixomatic == oldPixomatic);
    CHECK(!game.display.owner);
    // There is no earlier size to go back to. The next driver gives the window its own.
    CHECK(game.resizes == 1 && (PlaceOf(game.window) == Place{0, 0, 640, 480}));
    DestroyWindow(game.window);

    // Start in a window, which stays where the game put it.
    OpenGameWindow();
    game.hasOpenGL = true;
    CHECK(SetRes(device, viewport, kSaved.width, kSaved.height, false));
#if !defined(URGL_TEST_UT99_WIN)
    CHECK(requested() == 1);
    WriteOffset<UBOOL>(device, kRenderDevicePrecacheOnFlipOffset, 0); // engine consumes it
#endif
    CHECK(!game.fullscreen && game.whenOpenGLCame == kSaved);
    CHECK(PlaceOf(game.window) == kSaved && !game.display.owner);
    CHECK(game.isOpenGL == 1 && game.isPixomatic == 0);

    // To fullscreen, and there to another size, which the game makes even.
    CHECK(SetRes(device, viewport, 640, 480, true));
#if !defined(URGL_TEST_UT99_WIN)
    CHECK(!requested());
    DeviceFlushResource(DEVICE_ARGS, 123);
    CHECK(!requested());
    DeviceFlush(DEVICE_ARGS, viewport);
    CHECK(requested() == 1);
    WriteOffset<UBOOL>(device, kRenderDevicePrecacheOnFlipOffset, 0);
#endif
    CHECK(game.fullscreen && game.display.owner && game.display.width == 640);
    CHECK((PlaceOf(game.window) == Place{0, 0, 640, 480}));
    CHECK(SetRes(device, viewport, 801, 600, true));
    static constexpr Place kBig{0, 0, 802, 600};
    CHECK(PlaceOf(game.window) == kBig);

    // A switch that fails leaves the last good size on the screen, however far it got.
    const auto stillBig = [viewport] {
        return game.display.owner && game.display.width == 801 && game.display.height == 600 &&
               game.fullscreen && ViewportInt(viewport, kViewportSizeXOffset) == kBig.width &&
               ViewportInt(viewport, kViewportSizeYOffset) == kBig.height &&
               PlaceOf(game.window) == kBig;
    };
    game.refusesResize = true;
    CHECK(!SetRes(device, viewport, 640, 480, true));
    CHECK(stillBig());
    game.refusesResize = false;
    game.windowThrows = true;
    CHECK(!SetRes(device, viewport, 640, 480, true));
    CHECK(!game.windowThrows && stillBig());
    game.hasOpenGL = false;
    CHECK(!SetRes(device, viewport, 640, 480, true));
    CHECK((game.whenOpenGLCame == Place{0, 0, 640, 480}));
    CHECK(stillBig());
    game.hasOpenGL = game.refusesDesktop = true;
    CHECK(!SetRes(device, viewport, kSaved.width, kSaved.height, false));
    CHECK(stillBig() && game.isOpenGL == 1 && game.isPixomatic == 0);
    // Neither the new mode nor the desktop's. The switches stay as another driver has set them.
    game.refusesMode = true;
    game.isOpenGL = 0;
    game.isPixomatic = 1;
    CHECK(!SetRes(device, viewport, 640, 480, true));
    CHECK(stillBig() && game.isOpenGL == 0 && game.isPixomatic == 1);
    game.isOpenGL = 1;
    game.isPixomatic = 0;
    game.refusesDesktop = false;

    // A mode that Windows does not have: the game fills the desktop as it is.
    CHECK(SetRes(device, viewport, 640, 480, true));
    Place desktop{0, 0};
    urgl_win32::DesktopSize(&desktop.width, &desktop.height);
    desktop.width += desktop.width & 1;
    CHECK(game.fullscreen && !game.display.owner && PlaceOf(game.window) == desktop);

    // Back to the window, and once more. The desktop has its own mode, so there is no way back
    // from it that could fail.
    game.refusesDesktop = true;
    CHECK(SetRes(device, viewport, kSaved.width, kSaved.height, false));
    CHECK(!game.fullscreen && PlaceOf(game.window) == kSaved && !game.display.owner);
    CHECK(SetRes(device, viewport, 640, 480, true));
    CHECK(game.fullscreen && !game.display.owner && PlaceOf(game.window) == desktop);
    game.refusesMode = game.refusesDesktop = false;
    CHECK(SetRes(device, viewport, kSaved.width, kSaved.height, false));
    CHECK(!game.fullscreen && PlaceOf(game.window) == kSaved && !game.display.owner);
    CHECK(game.switchesRight && game.isOpenGL == 1 && game.isPixomatic == 0);

    // From a window a failed switch to fullscreen goes back to the window.
    game.hasOpenGL = false;
    CHECK(!SetRes(device, viewport, 640, 480, true));
    CHECK(!game.fullscreen && PlaceOf(game.window) == kSaved && !game.display.owner);
    game.hasOpenGL = true;
    DestroyWindow(game.window);

    // From a maximised window. Only v3369 takes that for fullscreen, so there the window must not
    // stay maximised: Windows would blow it up on the way back, and the game would turn round.
    OpenGameWindow(kPopup | kMaximized);
    CHECK(SetRes(device, viewport, 640, 480, true));
    CHECK((PlaceOf(game.window) == Place{0, 0, 640, 480}));
#if defined(URGL_TEST_UT99_WIN) || defined(_WIN64)
    CHECK(IsZoomed(game.window));
#else
    CHECK(!IsZoomed(game.window));
#endif

    // Engine callbacks can shut down the renderer inside SetRes. In either
    // outcome, a dead transaction must not restore its old display mode.
    for (int which = 0; which < 3; ++which) {
        if (which < 2) game.exitOnResize = device;
        else game.exitOnWindow = device;
        game.refusesResize = which == 1;
        game.exitOnRestore = device; // restoration itself can re-enter Exit
        CHECK(!SetRes(device, viewport, 640, 480, true));
        game.refusesResize = false;
        CHECK(!game.exitOnResize && !game.exitOnWindow && !game.exitOnRestore);
        CHECK(!device->Device && !game.display.owner);
        CHECK(SetRes(device, viewport, 640, 480, true));
    }

#if defined(URGL_TEST_UT99_WIN)
    game.exitOnWindow = device;
    FColor pixel{};
#if defined(_WIN64)
    DeviceReadPixels(device, &pixel);
#else
    DeviceReadPixels(device, nullptr, &pixel);
#endif
    CHECK(!game.exitOnWindow && !device->Device && !game.display.owner);

    // A context ends with the renderer or when the game has a new window. Its objects go before it,
    // except in v436, where AMD's driver would crash. Either way the next context starts anew.
    for (const bool newWindow : {false, true, false}) {
        CHECK(SetRes(device, viewport, 640, 480, true));
        CHECK(device->Device && device->Device->gl.HasContext() && device->Device->backend.Ready());
        gGlDeletes = game.contextsEnded = 0;
        if (newWindow) {
            DestroyWindow(game.window);
            OpenGameWindow();
            CHECK(SetRes(device, viewport, 640, 480, true));
            CHECK(device->Device && device->Device->gl.HasContext() &&
                  device->Device->backend.Ready());
        } else {
            DeleteDevice(device);
            CHECK(!device->Device);
        }
        CHECK(game.contextsEnded == 1);
#if defined(URGL_UT99_436)
        CHECK(game.deletesBefore == 0);
#else
        CHECK(game.deletesBefore > 0);
#endif
    }
#else
    for (int op = 0; op != 3; ++op) {
        game.exitOnWindow = device;
        if (op == 0) CHECK(!DeviceLock(DEVICE_ARGS, viewport, nullptr, nullptr));
        if (op == 1) DevicePresent(DEVICE_ARGS, viewport);
        if (op == 2) {
            FColor pixel{};
            DeviceReadPixels(DEVICE_ARGS, viewport, &pixel, 0);
        }
        CHECK(!game.exitOnWindow && !device->Device && !game.display.owner);
        CHECK(SetRes(device, viewport, 640, 480, true));
    }
#undef DEVICE_ARGS
    CheckShutdown(device, viewport);
#endif
    DestroyWindow(game.window);
}

} // namespace

int main() {
    Run();
    if (g_failures) {
        std::fprintf(stderr, "FAIL: %d SetRes check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("Windows SetRes tests passed");
    return 0;
}
