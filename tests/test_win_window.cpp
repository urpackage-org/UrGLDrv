// CoverScreen() against real Win32 windows that behave like the games' own: in fullscreen WinDrv
// answers WM_SIZE by moving its window back to where it was. Needs no OpenGL and shows nothing.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <initializer_list>

#include "../src/abi/win32_3369/win32_platform.h"

namespace {

int g_failures = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);  \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

constexpr DWORD kFramed = WS_OVERLAPPEDWINDOW;
constexpr DWORD kFullscreen = kFramed & ~(WS_CAPTION | WS_THICKFRAME);
constexpr RECT kSaved{152, 152, 152 + 400, 152 + 300};

bool g_fullscreen = false; // the game's BLIT_Fullscreen
bool g_moving = false;     // the game moves the window itself
int g_messages = 0;        // seen by the game's window procedure

template <bool Unicode>
LRESULT CALLBACK GameProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (!g_moving) {
        ++g_messages;
        if (message == WM_SIZE && g_fullscreen && wParam == SIZE_RESTORED) {
            g_moving = true;
            MoveWindow(window, kSaved.left, kSaved.top, kSaved.right - kSaved.left,
                       kSaved.bottom - kSaved.top, TRUE);
            g_moving = false;
            return 0;
        }
    }
    if constexpr (Unicode) return DefWindowProcW(window, message, wParam, lParam);
    else return DefWindowProcA(window, message, wParam, lParam);
}

HWND OpenGameWindow(bool unicode, DWORD style, HWND parent = nullptr) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const int width = kSaved.right - kSaved.left, height = kSaved.bottom - kSaved.top;
    g_fullscreen = false;
    if (unicode) {
        WNDCLASSW wc{};
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = &GameProc<true>;
        wc.hInstance = instance;
        wc.lpszClassName = L"UrGLDrvGameW";
        RegisterClassW(&wc);
        return CreateWindowExW(0, wc.lpszClassName, L"game", style, kSaved.left, kSaved.top, width,
                               height, parent, nullptr, instance, nullptr);
    }
    WNDCLASSA wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = &GameProc<false>;
    wc.hInstance = instance;
    wc.lpszClassName = "UrGLDrvGameA";
    RegisterClassA(&wc);
    return CreateWindowExA(0, wc.lpszClassName, "game", style, kSaved.left, kSaved.top, width,
                           height, parent, nullptr, instance, nullptr);
}

// What WinDrv does before it hands the window back: no frame, no menu, but the old place.
void EnterFullscreen(HWND window) {
    g_fullscreen = true;
    SetWindowLongW(window, GWL_STYLE,
                   GetWindowLongW(window, GWL_STYLE) & ~(WS_CAPTION | WS_THICKFRAME));
}

RECT ClientOnScreen(HWND window) {
    RECT r{};
    POINT origin{0, 0};
    GetClientRect(window, &r);
    ClientToScreen(window, &origin);
    return {origin.x, origin.y, origin.x + r.right, origin.y + r.bottom};
}

bool Is(const RECT& r, int left, int top, int right, int bottom) {
    if (r.left == left && r.top == top && r.right == right && r.bottom == bottom) return true;
    std::fprintf(stderr, "  window at %ld,%ld to %ld,%ld\n", r.left, r.top, r.right, r.bottom);
    return false;
}

LONG_PTR ProcOf(HWND window, bool unicode) {
    return unicode ? GetWindowLongPtrW(window, GWLP_WNDPROC)
                   : GetWindowLongPtrA(window, GWLP_WNDPROC);
}

// The window ends up over the whole area although the game would have moved it back, the game saw
// none of it, and its window procedure works again afterwards.
void TestCoversTheScreen(bool unicode, DWORD extraStyle) {
    const HWND window = OpenGameWindow(unicode, kFramed | extraStyle);
    CHECK(window != nullptr);
    if (!window) return;
    CHECK((IsWindowUnicode(window) != FALSE) == unicode);
    const LONG_PTR proc = ProcOf(window, unicode);
    EnterFullscreen(window);
    g_messages = 0;
    CHECK(urgl_win32::CoverScreen(window, 640, 480));
    CHECK(Is(ClientOnScreen(window), 0, 0, 640, 480));
    CHECK(g_messages == 0);
    CHECK(ProcOf(window, unicode) == proc);
    CHECK((IsWindowUnicode(window) != FALSE) == unicode);

    // Another resolution in fullscreen, then the same one again: nothing left to do.
    CHECK(urgl_win32::CoverScreen(window, 800, 600));
    CHECK(Is(ClientOnScreen(window), 0, 0, 800, 600));
    CHECK(urgl_win32::CoverScreen(window, 800, 600));
    CHECK(g_messages == 0);

    // The stand-in really is as stubborn as the games: any other move is undone.
    SendMessageW(window, WM_NULL, 0, 0);
    CHECK(g_messages == 1);
    MoveWindow(window, 0, 0, 640, 480, FALSE);
    if (!extraStyle) CHECK(Is(ClientOnScreen(window), 152, 152, 552, 452));
    DestroyWindow(window);
}

// The size may be right already, or the frame may be all that is left to go.
void TestPlaceOrFrameWrong() {
    const HWND window = OpenGameWindow(true, kFullscreen);
    CHECK(window != nullptr);
    if (!window) return;
    const auto place = [window](DWORD style, int x, int y) {
        g_moving = true;
        SetWindowLongW(window, GWL_STYLE, static_cast<LONG>(style));
        SetWindowPos(window, nullptr, x, y, 640, 480, SWP_NOZORDER | SWP_FRAMECHANGED);
        g_moving = false;
    };
    place(kFullscreen, 30, 40);
    g_fullscreen = true;
    CHECK(Is(ClientOnScreen(window), 30, 40, 670, 520));
    CHECK(urgl_win32::CoverScreen(window, 640, 480));
    CHECK(Is(ClientOnScreen(window), 0, 0, 640, 480));

    // A failure is reported, and the game has its window procedure back all the same.
    place(kFramed, 0, 0);
    const LONG_PTR proc = ProcOf(window, true);
    g_messages = 0;
    CHECK(!urgl_win32::CoverScreen(window, 640, 480)); // the game keeps its frame
    CHECK(g_messages == 0 && ProcOf(window, true) == proc);
    SendMessageW(window, WM_NULL, 0, 0);
    CHECK(g_messages == 1);
    EnterFullscreen(window);
    CHECK(urgl_win32::CoverScreen(window, 640, 480));
    CHECK(Is(ClientOnScreen(window), 0, 0, 640, 480));
    DestroyWindow(window);
}

// UT2004 v3369 goes to fullscreen when its window is maximised. Windows would maximise the window
// again as soon as the desktop has its own size back, and the game would return to fullscreen.
void TestDropsMaximized() {
    for (const bool unicode : {true, false}) {
        const HWND window = OpenGameWindow(unicode, kFramed | WS_MAXIMIZE);
        CHECK(window != nullptr);
        if (!window) return;
        EnterFullscreen(window);
        CHECK(IsZoomed(window));
        CHECK(urgl_win32::CoverScreen(window, 640, 480)); // the other games come back maximised
        CHECK(IsZoomed(window));
        g_messages = 0;
        CHECK(urgl_win32::CoverScreen(window, 640, 480, true)); // in place, but still maximised
        CHECK(!IsZoomed(window) && g_messages == 0);
        CHECK(Is(ClientOnScreen(window), 0, 0, 640, 480));
        CHECK(urgl_win32::CoverScreen(window, 800, 600, true));
        CHECK(!IsZoomed(window) && g_messages == 0);
        CHECK(Is(ClientOnScreen(window), 0, 0, 800, 600));
        DestroyWindow(window);
    }
}

void TestLeavesOthersAlone() {
    CHECK(!urgl_win32::CoverScreen(nullptr, 640, 480));
    const HWND window = OpenGameWindow(true, kFullscreen);
    CHECK(window != nullptr);
    if (!window) return;
    const RECT before = ClientOnScreen(window);
    CHECK(!urgl_win32::CoverScreen(window, 0, 480));
    CHECK(!urgl_win32::CoverScreen(window, 640, -1));
    CHECK(Is(ClientOnScreen(window), before.left, before.top, before.right, before.bottom));

    // A view inside another window, as in a map editor.
    const HWND view = OpenGameWindow(true, WS_CHILD, window);
    CHECK(view != nullptr);
    const RECT inside = ClientOnScreen(view);
    CHECK(!urgl_win32::CoverScreen(view, 640, 480));
    CHECK(Is(ClientOnScreen(view), inside.left, inside.top, inside.right, inside.bottom));
    DestroyWindow(window);
    CHECK(!urgl_win32::CoverScreen(window, 640, 480)); // a window that is gone
}

} // namespace

int main() {
    TestCoversTheScreen(true, 0);
    TestCoversTheScreen(false, 0);
    TestCoversTheScreen(true, WS_MAXIMIZE);
    TestCoversTheScreen(false, WS_MAXIMIZE);
    TestPlaceOrFrameWrong();
    TestDropsMaximized();
    TestLeavesOthersAlone();
    if (g_failures) {
        std::fprintf(stderr, "FAIL: %d window check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("Windows fullscreen window tests passed");
    return 0;
}
