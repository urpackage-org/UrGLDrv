// Run the Linux UT2004 device callbacks and GL backend without the engine, SDL or a GPU.
#include "../src/abi/linux_3374/device_impl.h"
#include "fake_gl.h"
#include "ut2004_engine_stubs.h"

#include <fcntl.h>
#include <functional>
#include <memory>
#include <new>
#include <unistd.h>

// Engine imports, including the base class inspected by CheckedInstanceSize.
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
unsigned swaps = 0, blackClears = 0;
unsigned programs = 0, programsAtSwap = 0;
bool failSwap = false;
std::function<void()> onUnload;
} // namespace

bool SDL_GL_LoadLibrary(const char*) { return true; }
void SDL_GL_UnloadLibrary() {
    if (onUnload) onUnload();
}
#include "fake_sdl_gl.h"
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
bool SDL_GL_SwapWindow(SDL_Window*) {
    programsAtSwap = programs;
    ++swaps;
    return !failSwap;
}
const char* SDL_GetError() { return "UrGLDrv test: no context"; }
void (*SDL_GL_GetProcAddress(const char* proc))() {
    static const auto gl = [] {
        auto api = FakeGL();
        api.CreateProgram = [] {
            ++programs;
            return gNextGlId++;
        };
        api.Clear = [](urgl::GLbitfield mask) {
            if (mask == urgl::GL_COLOR_BUFFER_BIT) ++blackClears;
        };
        api.BlitFramebuffer = &RecordBlit;
        return api;
    }();
    return reinterpret_cast<void (*)()>(FindGLProc(gl, proc));
}
std::uint32_t SDL_GetPrimaryDisplay() { return 0; }
namespace {
SDL_DisplayMode desktop{1, 0, 1920, 1080};
SDL_DisplayMode smallMode{1, 0, 800, 600};
SDL_DisplayMode invalidMode{1, 0, 0, 1};
SDL_DisplayMode* modes[]{&desktop, &invalidMode, &smallMode, &smallMode, nullptr};
unsigned freedLists = 0;
} // namespace
const SDL_DisplayMode* SDL_GetDesktopDisplayMode(std::uint32_t) { return &desktop; }
SDL_DisplayMode** SDL_GetFullscreenDisplayModes(std::uint32_t, int* count) {
    *count = 4;
    return modes;
}
void SDL_free(void* ptr) {
    if (ptr == modes) ++freedLists;
}

struct [[gnu::visibility("hidden")]] UViewport {
    void** vtable;
    BYTE pad[kViewportSizeXOffset - sizeof(void*)]{};
    INT width = 640, height = 480;
    SDL_Window window{};
    bool fullscreen = false;
    UBOOL saved = 0;
    void (*onResize)(UViewport*) = nullptr;
    void (*onGetWindow)(UViewport*) = nullptr;
    UUrGLRenderDevice* device = nullptr;
    bool failResize = false;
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
    // SDL callbacks and Lock can retain these addresses until DeviceExit.
    void* slots[kViewportGetWindowSlot + 1]{};
    UUrGLRenderDevice device{};
    UViewport viewport{};
    bool threw = false; // an exception reached the engine

    explicit Fixture(bool start = true) {
        viewport.vtable = slots;
        viewport.device = &device;
        slots[kViewportGetWindowSlot] = reinterpret_cast<void*>(
            +[](UViewport* vp) -> void* {
                if (vp->onGetWindow) vp->onGetWindow(vp);
                return &vp->window;
            });
        slots[kViewportResizeSlot] = reinterpret_cast<void*>(
            +[](UViewport* vp, DWORD flags, INT x, INT y, INT save) -> INT {
                vp->width = x;
                vp->height = y;
                vp->fullscreen = (flags & 1) != 0;
                vp->saved = save;
                if (vp->onResize) vp->onResize(vp);
                return vp->failResize ? 0 : 1;
            });
        CHECK(DeviceInit(&device) && !caps());
        if (!start) return;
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

// Model nested callbacks on different devices, including deletion of an
// outer owner and an unusually deep Exit while every call slot is occupied.
void TestNestedDeviceCalls() {
    struct Owner { int calls = 0; };
    struct State { int cleanups = 0; };
    using Call = urgl::DeviceCall<Owner, State>;
    const auto owners = std::make_unique<Owner[]>(65);
    const auto states = std::make_unique<State[]>(65);
    const auto cleanup = +[](Owner* owner, State* state) {
        CHECK(Call::Active(owner));
        ++state->cleanups;
        if (Call::OwnerAlive(owner)) ++owner->calls;
    };
    const auto nest = [&](auto& self, int index) -> int {
        CHECK(index < 64);
        auto* device = &owners[index];
        if (Call::Active(device)) {
            CHECK(index > 1);
            Call::ForgetOwner(&owners[0]);
            Call::DeferCleanup(device, &states[index], cleanup);
            CHECK(states[index].cleanups == 1 && device->calls == 0);
            return index;
        }
        Call call(device, cleanup);
        CHECK(!call.Cancelled() && Call::Active(device));
        Call::DeferCleanup(device, &states[index], cleanup);
        CHECK(call.Cancelled() && states[index].cleanups == 0);
        const int depth = self(self, index + 1);
        CHECK(!Call::OwnerAlive(&owners[0]));
        CHECK(states[index].cleanups == 0);
        return depth;
    };
    const int depth = nest(nest, 0);
    for (int i = 0; i < depth; ++i) {
        CHECK(!Call::Active(&owners[i]) && states[i].cleanups == 1);
        CHECK(owners[i].calls == (i == 0 ? 0 : 1));
    }
    // Entries are reusable and an owner's old cancellation cannot carry over.
    Call::DeferCleanup(&owners[0], &states[0], cleanup);
    CHECK(owners[0].calls == 1 && states[0].cleanups == 2);
}

void TestReusedDeviceAddress() {
    const auto f = std::make_unique<Fixture>(false);
    {
        DeviceCall outer(&f->device, &CleanupDetachedDevice);
        DeviceExit(&f->device, &f->viewport);
        DeviceCall::ForgetOwner(&f->device);
        CHECK(outer.Cancelled() && !f->device.Device);
        // A replacement may occupy the same address before the old call returns.
        std::destroy_at(&f->device);
        ::new (static_cast<void*>(&f->device)) UUrGLRenderDevice{};
        CHECK(!DeviceInit(&f->device));
        CHECK(!f->device.Device && !f->setRes(640, 480, false));
    }
    CHECK(DeviceInit(&f->device) && f->setRes(640, 480, false));
}

void TestFirstFullscreenPresent() {
    namespace fs = std::filesystem;
    char dir[] = "/tmp/urgl-initial-swap-XXXXXX";
    CHECK(mkdtemp(dir));
    const fs::path root(dir);
    const auto texture = root / "Test_N.tga";
    // Startup only indexes filenames. No texture should be opened by the warmup.
    const int marker = ::open(texture.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    CHECK(marker >= 0 && ::close(marker) == 0);
    for (bool active : {false, true}) {
        for (bool pbr : {false, true}) {
            for (bool fullscreen : {false, true}) {
                const auto f = std::make_unique<Fixture>(false);
                auto& state = *f->device.Device;
                state.config.sidecarPbr = pbr;
                state.config.vsync = fullscreen;
                state.backend.ApplyConfig(state.config);
                state.sidecars.Configure(active ? root : root / "absent", {});
                swaps = blackClears = 0;
                failCreate = true;
                CHECK(!f->setRes(1920, 1080, fullscreen) && !f->threw && !swaps);
                failCreate = false;
                const unsigned prior = intervalChanges;
                failSwap = true;
                CHECK(f->setRes(1920, 1080, fullscreen) && f->caps());
                failSwap = false;
                CHECK(RequestedCoreContext());
                CHECK(intervalChanges > prior && requestedInterval == (fullscreen ? 1 : 0));
                const unsigned expected = active && pbr && fullscreen ? 1u : 0u;
                CHECK(swaps == expected && blackClears == expected);
                if (expected) CHECK(programsAtSwap < programs);
                CHECK(f->setRes(1280, 720, true) && f->lock());
                CHECK(swaps == expected);
                DevicePresent(&f->device, &f->viewport);
                CHECK(swaps == expected + 1);
                f->loseContext();
                CHECK(f->lock() && swaps == expected + 1);
            }
        }
    }
    fs::remove(texture);
    fs::remove(root);
}

void TestPrecacheRequest() {
    static_assert(kRenderDevicePrecacheOnFlipOffset == 0x74);
    const auto f = std::make_unique<Fixture>(false);
    auto requested = [&] { return ReadOffset<UBOOL>(&f->device, kRenderDevicePrecacheOnFlipOffset); };
    auto consume = [&] { WriteOffset<UBOOL>(&f->device, kRenderDevicePrecacheOnFlipOffset, 0); };
    DeviceFlush(&f->device, &f->viewport);
    CHECK(!requested());
    failCreate = true;
    CHECK(!f->setRes(640, 480, false) && !f->threw && !requested());
    failCreate = false;
    CHECK(f->setRes(640, 480, false) && requested() == 1);
    consume(); // UGameEngine::Draw clears the request before running the two passes.
    CHECK(f->lock() && !requested());
    CHECK(f->setRes(800, 600, true) && !requested());
    DeviceFlushResource(&f->device, 123);
    CHECK(!requested());
    const auto detail = ReadOffset<UBOOL>(&f->device, kRenderDeviceDetailTexturesOffset);
    const auto cubes = ReadOffset<UBOOL>(&f->device, kRenderDeviceSupportsCubemapsOffset);
    DeviceFlush(&f->device, &f->viewport);
    CHECK(requested() == 1);
    CHECK(ReadOffset<UBOOL>(&f->device, kRenderDeviceDetailTexturesOffset) == detail);
    CHECK(ReadOffset<UBOOL>(&f->device, kRenderDeviceSupportsCubemapsOffset) == cubes);
    consume();
    f->loseContext();
    DeviceFlush(&f->device, &f->viewport);
    CHECK(f->device.Device->pendingFlushAll && requested() == 1);
    consume();
    CHECK(f->lock() && !requested() && !f->device.Device->pendingFlushAll);
    DeviceFlush(&f->device, &f->viewport);
    DeviceExit(&f->device, &f->viewport);
    CHECK(!requested());
}

void TestExitDuringSetRes() {
    const auto exitViewport = +[](UViewport* vp) {
        DeviceExit(vp->device, vp);
        CHECK(!vp->device->Device);
        CHECK(!DeviceInit(vp->device));
    };
    // Window queries are engine callbacks, even outside a mode switch.
    for (int op = 0; op != 3; ++op) {
        const auto f = std::make_unique<Fixture>();
        f->viewport.onGetWindow = exitViewport;
        const auto oldSwaps = swaps;
        if (op == 0) CHECK(!f->lock() && !f->threw);
        if (op == 1) DevicePresent(&f->device, &f->viewport);
        if (op == 2) {
            FColor pixel{};
            DeviceReadPixels(&f->device, &f->viewport, &pixel, 0);
        }
        CHECK(!f->device.Device && !f->caps() && liveContexts == 0 && swaps == oldSwaps);
    }
    for (bool failResize : {false, true}) {
        const auto f = std::make_unique<Fixture>();
        f->viewport.onResize = exitViewport;
        f->viewport.failResize = failResize;
        CHECK(!f->setRes(800, 600, true) && !f->threw);
        CHECK(!f->device.Device && !f->caps() && liveContexts == 0);
        f->viewport.onResize = nullptr;
        f->viewport.failResize = false;
        // A direct SetRes after the Exit has unwound may create the next device.
        CHECK(f->setRes(640, 480, false) && f->caps() && liveContexts == 1);
    }
    {
        const auto f = std::make_unique<Fixture>();
        f->viewport.onGetWindow = exitViewport;
        CHECK(!f->setRes(800, 600, true) && !f->threw);
        CHECK(!f->device.Device && !f->caps() && liveContexts == 0);
    }
    {
        const auto f = std::make_unique<Fixture>();
        f->loseContext();
        failCreate = true;
        f->viewport.onResize = +[](UViewport* vp) {
            if (vp->width == 640) {
                DeviceExit(vp->device, vp);
                CHECK(!vp->device->Device);
            }
        };
        CHECK(!f->setRes(800, 600, true) && !f->threw);
        failCreate = false;
        CHECK(f->viewport.width == 640 && !f->device.Device && !f->caps() && liveContexts == 0);
    }
}

void TestDestroyDuringExit() {
    const auto f = std::make_shared<Fixture>();
    onUnload = [f] {
        CHECK(!f->device.Device);
        DeviceDestroy(&f->device);
    };
    DeviceExit(&f->device, &f->viewport);
    onUnload = nullptr;
    CHECK(!f->device.Device && !f->caps() && liveContexts == 0);
    CHECK(!DeviceInit(&f->device) && !f->setRes(640, 480, false));
}

void TestPassiveCallbacksAfterExit() {
    const auto f = std::make_unique<Fixture>();
    DeviceExit(&f->device, &f->viewport);
    FColor pixel{};
    auto check = [&] { CHECK(!f->device.Device && !f->caps() && liveContexts == 0); };
    DevicePresent(&f->device, &f->viewport);
    check();
    DeviceReadPixels(&f->device, &f->viewport, &pixel, 0);
    check();
    DeviceUpdateGamma(&f->device, &f->viewport);
    check();
    CHECK(DeviceGetRenderCaps(&f->device));
    check();
}

void TestRepeatedInit() {
    const auto f = std::make_unique<Fixture>();
    CHECK(DeviceInit(&f->device));
    CHECK(f->caps() && f->lock() && f->caps());
    CHECK(liveContexts == 1);
}

// The renderer learns the size of the window and stretches smoothly, like stock.
void TestWindowSize() {
    const auto f = std::make_unique<Fixture>();
    const int sizes[][2] = {{3840, 2160}, {320, 200}, {640, 200}, {640, 480}, {0, 0}};
    for (const auto& [w, h] : sizes) {
        windowWidth = w;
        windowHeight = h;
        CHECK(f->lock());
        lastBlit = {};
        DevicePresent(&f->device, &f->viewport);
        CHECK(lastBlit.width == (w ? w : 640) && lastBlit.height == (h ? h : 480));
        CHECK((lastBlit.filter == urgl::GL_LINEAR) == (h != 0 && h != 480));
    }
}

void TestLostContext() {
    const auto f = std::make_unique<Fixture>();
    f->loseContext();
    failCreate = true;
    gGlDeletes = 0;
    CHECK(!f->lock() && !f->caps() && liveContexts == 0);
    CHECK(gGlDeletes == 0); // without a current context, no GL call is safe
    failCreate = false;
    CHECK(f->lock() && f->caps() && liveContexts == 1);
    CHECK(f->device.Device->backend.Ready());
}

// Setting up a new context can run out of memory. That must not reach the engine, and must not
// leave a half-made context that later frames would take for a working one.
void TestFailedContextSetup() {
    const auto f = std::make_unique<Fixture>();
    f->loseContext();
    gFailNextInit = true;
    CHECK(!f->lock() && !gFailNextInit);
    CHECK(!f->threw && !f->caps() && liveContexts == 0);
    CHECK(f->lock() && f->caps() && liveContexts == 1);

    f->loseContext();
    gFailNextInit = true;
    CHECK(!f->setRes(1024, 768, true, 1) && !gFailNextInit);
    CHECK(!f->threw && !f->caps() && liveContexts == 0);
    CHECK(f->viewport.width == 640 && f->viewport.height == 480 && !f->viewport.fullscreen);
    CHECK(f->lock() && f->caps() && liveContexts == 1);
    CHECK(f->setRes(1024, 768, true, 1) && f->viewport.fullscreen && f->viewport.saved);
    CHECK(f->lock() && f->device.Device->backend.Width() == 1024);
}

// The engine hands the bounding sphere of a mesh to EnableLighting as a pointer to a copy (its
// FSphere has a copy constructor), and stock keeps the sphere in the state it pushes and pops.
void TestLitSphere() {
    const auto f = std::make_unique<Fixture>();
    void* ri = f->renderInterface();
    CHECK(ri);
    void** slots = *static_cast<void***>(ri);
    const auto pushState = reinterpret_cast<void (*)(void*)>(slots[0]);
    const auto popState = reinterpret_cast<void (*)(void*)>(slots[1]);
    const auto enableLighting =
        reinterpret_cast<void (*)(void*, UBOOL, UBOOL, UBOOL, FBaseTexture*, UBOOL,
                                  const FSphere&)>(slots[9]);
    const auto setLight =
        reinterpret_cast<void (*)(void*, INT, const FDynamicLight*, FLOAT)>(slots[10]);
    const urgl::LightDesc& got = f->device.Device->backend.State().lights[3];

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
    CHECK(CheckedInstanceSize() == sizeof(UUrGLRenderDevice));
    unsetenv("HOME");
    for (char** var = environ; *var;) {
        const std::string name(*var, std::strcspn(*var, "="));
        if (name.rfind("URGL_", 0) == 0) unsetenv(name.c_str());
        else ++var;
    }
    CHECK(DisplayResolutions() == L"800x600 1920x1080" && freedLists == 1);
    TestNestedDeviceCalls();
    TestReusedDeviceAddress();
    TestFirstFullscreenPresent();
    TestPrecacheRequest();
    TestExitDuringSetRes();
    TestDestroyDuringExit();
    TestPassiveCallbacksAfterExit();
    TestRepeatedInit();
    TestWindowSize();
    TestLostContext();
    TestFailedContextSetup();
    TestLitSphere();
}
