// Run the Linux UT2004 device callbacks and GL backend without the engine, SDL or a GPU.
// GCC treats the included device class as a header shared by multiple TUs.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsubobject-linkage"
#endif
#include "../src/abi/linux_3374/UrGLRenderDevice.cpp"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include "fake_gl.h"
#include "ut2004_engine_stubs.h"

#include <unistd.h>

// Engine imports, including the base class inspected during static registration.
UClass::UClass(ENativeConstructor, DWORD, DWORD, UClass*, UClass*, FGuid, const TCHAR*,
               const TCHAR*, const TCHAR*, DWORD, void (*)(void*), void (UObject::*)()) {}
UClass UObject::PrivateStaticClass(EC_NativeConstructor, 0, 0, nullptr, nullptr, {}, nullptr,
                                   nullptr, nullptr, 0, nullptr, nullptr);
// Weak stubs keep ASan redzones out of the ELF sizes checked by the adapter.
[[gnu::weak]] UClass URenderDevice::PrivateStaticClass = UObject::PrivateStaticClass;
[[gnu::weak]] void* URenderDeviceVTable[kVtEntries]{};
void UObjectBaseConstructor(void*) {}
void URenderDeviceBaseDtor(void*) {}
void UObjectOperatorDelete(void*, std::size_t) {}
FOutputDevice* GLog = nullptr;
UBOOL GIsOpenGL = 0, GIsPixomatic = 0;
void FOutputDevice::Logf(const TCHAR*, ...) {}

struct SDL_Window {};
struct SDL_GLContextState {
    bool lost = false;
};
namespace {
int liveContexts = 0;
bool failCreate = false;
} // namespace

bool SDL_GL_LoadLibrary(const char*) { return true; }
void SDL_GL_UnloadLibrary() {}
void SDL_GL_ResetAttributes() {}
bool SDL_GL_SetAttribute(int, int) { return true; }
SDL_GLContextState* SDL_GL_CreateContext(SDL_Window*) {
    if (failCreate) return nullptr;
    ++liveContexts;
    return new SDL_GLContextState;
}
bool SDL_GL_DestroyContext(SDL_GLContextState* context) {
    --liveContexts;
    delete context;
    return true;
}
bool SDL_GL_MakeCurrent(SDL_Window*, SDL_GLContextState* context) { return !context->lost; }
bool SDL_GL_SetSwapInterval(int) { return true; }
bool SDL_GL_SwapWindow(SDL_Window*) { return true; }
const char* SDL_GetError() { return "UrGLDrv test: no context"; }
void (*SDL_GL_GetProcAddress(const char* proc))() {
    static const auto gl = FakeGL();
    return reinterpret_cast<void (*)()>(FindGLProc(gl, proc));
}
std::uint32_t SDL_GetPrimaryDisplay() { return 0; }
const SDL_DisplayMode* SDL_GetDesktopDisplayMode(std::uint32_t) { return nullptr; }
SDL_DisplayMode** SDL_GetFullscreenDisplayModes(std::uint32_t, int*) { return nullptr; }
void SDL_free(void*) {}

struct UViewport {
    void** vtable;
    BYTE pad[kViewportSizeXOffset - sizeof(void*)]{};
    INT width = 640, height = 480;
    SDL_Window window{};
    bool fullscreen = false;
    UBOOL saved = 0;
};
static_assert(offsetof(UViewport, height) == kViewportSizeYOffset);

namespace {
#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #expr);   \
            std::exit(1);                                                         \
        }                                                                         \
    } while (0)

struct Fixture {
    void* slots[kViewportGetWindowSlot + 1]{};
    UViewport viewport{slots};
    UUrGLRenderDevice device{};
    bool threw = false; // an exception reached the engine

    Fixture() {
        slots[kViewportGetWindowSlot] = reinterpret_cast<void*>(
            +[](UViewport* vp) -> void* { return &vp->window; });
        slots[kViewportResizeSlot] = reinterpret_cast<void*>(
            +[](UViewport* vp, DWORD flags, INT x, INT y, INT save) -> INT {
                vp->width = x;
                vp->height = y;
                vp->fullscreen = (flags & 1) != 0;
                vp->saved = save;
                return 1;
            });
        CHECK(DeviceInit(&device) && !caps());
        CHECK(setRes(640, 480, false) && caps() && lock());
        CHECK(liveContexts == 1);
    }
    ~Fixture() {
        DeviceExit(&device, &viewport);
        CHECK(liveContexts == 0 && !caps());
    }

    bool setRes(INT x, INT y, bool fullscreen, UBOOL save = 0) {
        try {
            return DeviceSetRes(&device, &viewport, x, y, fullscreen, 4, save) != 0;
        } catch (...) {
            threw = true;
            return false;
        }
    }
    bool lock() {
        try {
            return DeviceLock(&device, &viewport, nullptr, nullptr) != nullptr;
        } catch (...) {
            threw = true;
            return false;
        }
    }
    bool caps() const {
        return ReadOffset<UBOOL>(&device, kRenderDeviceSupportsRenderTargetsOffset) != 0;
    }
    void loseContext() { device.Device->context->lost = true; }
    void* renderInterface() { return DeviceLock(&device, &viewport, nullptr, nullptr); }
};

void TestLostContext() {
    Fixture f;
    f.loseContext();
    failCreate = true;
    gGlDeletes = 0;
    CHECK(!f.lock() && !f.caps() && liveContexts == 0);
    CHECK(gGlDeletes == 0); // without a current context, no GL call is safe
    failCreate = false;
    CHECK(f.lock() && f.caps() && liveContexts == 1);
    CHECK(f.device.Device->backend.Ready());
}

// Setting up a new context can run out of memory. That must not reach the engine, and must not
// leave a half-made context that later frames would take for a working one.
void TestFailedContextSetup() {
    Fixture f;
    f.loseContext();
    gFailNextInit = true;
    CHECK(!f.lock() && !gFailNextInit);
    CHECK(!f.threw && !f.caps() && liveContexts == 0);
    CHECK(f.lock() && f.caps() && liveContexts == 1);

    f.loseContext();
    gFailNextInit = true;
    CHECK(!f.setRes(1024, 768, true, 1) && !gFailNextInit);
    CHECK(!f.threw && !f.caps() && liveContexts == 0);
    CHECK(f.viewport.width == 640 && f.viewport.height == 480 && !f.viewport.fullscreen);
    CHECK(f.lock() && f.caps() && liveContexts == 1);
    CHECK(f.setRes(1024, 768, true, 1) && f.viewport.fullscreen && f.viewport.saved);
    CHECK(f.lock() && f.device.Device->backend.Width() == 1024);
}

// The engine hands the bounding sphere of a mesh to EnableLighting as a pointer to a copy (its
// FSphere has a copy constructor), and stock keeps the sphere in the state it pushes and pops.
void TestLitSphere() {
    Fixture f;
    void* ri = f.renderInterface();
    CHECK(ri);
    void** slots = *static_cast<void***>(ri);
    const auto pushState = reinterpret_cast<void (*)(void*)>(slots[0]);
    const auto popState = reinterpret_cast<void (*)(void*)>(slots[1]);
    const auto enableLighting =
        reinterpret_cast<void (*)(void*, UBOOL, UBOOL, UBOOL, FBaseTexture*, UBOOL,
                                  const FSphere&)>(slots[9]);
    const auto setLight =
        reinterpret_cast<void (*)(void*, INT, const FDynamicLight*, FLOAT)>(slots[10]);
    const urgl::LightDesc& got = f.device.Device->backend.State().lights[3];

    FDynamicLight light{};
    light.ColorR = light.Alpha = 1.0f;
    light.Radius = 100.0f;
    const auto fade = [&] {
        setLight(ri, 3, &light, 1.0f);
        CHECK(got.enabled);
        return got.quadratic ? -1.0f : got.fadeConstant + got.fadeSlope * 40.0f;
    };
    CHECK(fade() == -1.0f); // nothing passed yet

    const FSphere sphere{0.0f, 40.0f, 0.0f, 20.0f};
    const FSphere point{0.0f, 0.0f, 40.0f, 0.0f};
    const FSphere none{0.0f, 0.0f, 0.0f, -1.0f};
    enableLighting(ri, 1, 0, 1, nullptr, 0, sphere);
    CHECK(std::fabs(fade() - 0.989245f) < 1e-3f);
    pushState(ri);
    enableLighting(ri, 1, 0, 1, nullptr, 0, point);
    CHECK(std::fabs(fade() - 0.771605f) < 1e-3f);
    popState(ri);
    CHECK(std::fabs(fade() - 0.989245f) < 1e-3f);
    enableLighting(ri, 1, 0, 1, nullptr, 0, none);
    CHECK(fade() == -1.0f);
}
} // namespace

int main() {
    unsetenv("HOME");
    for (char** var = environ; *var;) {
        const std::string name(*var, std::strcspn(*var, "="));
        if (name.rfind("URGL_", 0) == 0) unsetenv(name.c_str());
        else ++var;
    }
    TestLostContext();
    TestFailedContextSetup();
    TestLitSphere();
}
