// Run the Linux UT99 callbacks and GL backend without the engine, SDL or a GPU.
#include "../src/abi/ut99_469_linux/device_impl.h"
#include "fake_gl.h"
#include "test_temp_dir.h"

#include <compare>
#include <fstream>
#include <memory>
#include <unistd.h>

// Engine imports, including the base class inspected by CheckedInstanceSize.
UClass::UClass(ENativeConstructor, DWORD, DWORD, UClass*, UClass*, FGuid, const TCHAR*,
               const TCHAR*, const TCHAR*, DWORD, void (*)(void*), void (UObject::*)()) {}
UClass UObject::PrivateStaticClass(EC_NativeConstructor, 0, 0, nullptr, nullptr, {}, nullptr,
                                   nullptr, nullptr, 0, nullptr, nullptr);
// Weak stubs keep ASan redzones out of the ELF sizes checked by the adapter.
[[gnu::weak]] UClass URenderDeviceOldUnreal469::PrivateStaticClass = UObject::PrivateStaticClass;
[[gnu::weak]] void* URenderDevice469VTable[kVtEntries]{};
void UObjectBaseConstructor(void*) {}
void URenderDevice469D2(void*) {}
void UObjectOperatorDelete(void*, std::size_t) {}
const TCHAR* UObject::GetFullName(TCHAR*) const { return L"Texture Pkg.Test"; }
void FTextureInfo::Load() {}
void FTextureInfo::Unload() {}
FOutputDevice* GLog = nullptr;
UBOOL GIsEditor = 0;
void FOutputDevice::Logf(const TCHAR*, ...) {}

namespace {
using namespace urgl;

const MaterialDesc* activeMaterial = nullptr;
MaterialDesc lastMaterial;
int uploads = 0;
bool failTextureUpload = false;
GLenum textureUploadError = 0;
int draws = 0;
int clears = 0;
bool depthMask = false;
bool lastDrawWroteDepth = false;
float lowestLodBias = 0;
GLuint drawTarget = 0;
std::vector<GLuint> tileTargets;
int contextAttempts = 0;
int contextDestroys = 0;
int libraryUnloads = 0;
void (*onUnload)() = nullptr;
bool failCreate = false, failBind = false;
GLfloat grade[3]{}; // brightness, contrast, gamma of the last pass

GLApi SpyGL() {
    GLApi gl = FakeGL();
    gl.DepthMask = [](GLboolean enabled) { depthMask = enabled; };
    gl.SamplerParameterf = [](GLuint, GLenum name, GLfloat value) {
        if (name == GL_TEXTURE_LOD_BIAS) lowestLodBias = std::min(lowestLodBias, value);
    };
    gl.TexImage2D = [](GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,
                       const void* data) {
        if (data) {
            ++uploads;
            if (failTextureUpload) textureUploadError = 0x0505u; // GL_OUT_OF_MEMORY
        }
    };
    gl.GetError = [] {
        const GLenum error = textureUploadError;
        textureUploadError = 0;
        return error;
    };
    gl.CompressedTexImage2D = [](GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei,
                                 const void* data) {
        if (data) ++uploads;
    };
    gl.Clear = [](GLbitfield) { ++clears; };
    gl.BindFramebuffer = [](GLenum target, GLuint id) {
        if (target != GL_READ_FRAMEBUFFER) drawTarget = id;
    };
    gl.DrawArrays = [](GLenum mode, GLint, GLsizei count) {
        ++draws;
        if (activeMaterial) lastMaterial = *activeMaterial;
        lastDrawWroteDepth = depthMask;
        if (mode == GL_TRIANGLES && count == 6) tileTargets.push_back(drawTarget);
    };
    gl.Uniform4fv = [](GLint, GLsizei count, const GLfloat* v) {
        if (count == 3) std::copy_n(v, 3, grade); // only the last pass sets three at once
    };
    return gl;
}
} // namespace

struct SDL_Window {};
struct SDL_GLContextState {};
std::uint32_t SDL_GetPrimaryDisplay() { return 0; }
std::uint32_t SDL_GetDisplayForWindow(SDL_Window*) { return 0; }
const SDL_DisplayMode* SDL_GetDesktopDisplayMode(std::uint32_t) { return nullptr; }
std::uint64_t SDL_GetWindowFlags(SDL_Window*) { return 0; }
bool SDL_GL_LoadLibrary(const char*) { return true; }
void SDL_GL_UnloadLibrary() {
    ++libraryUnloads;
    if (onUnload) onUnload();
}
#include "fake_sdl_gl.h"
SDL_GLContextState* SDL_GL_CreateContext(SDL_Window*) {
    ++contextAttempts;
    if (failCreate) return nullptr;
    static SDL_GLContextState context;
    return &context;
}
bool SDL_GL_DestroyContext(SDL_GLContextState*) {
    ++contextDestroys;
    return true;
}
bool SDL_GL_MakeCurrent(SDL_Window*, SDL_GLContextState*) { return !failBind; }
bool SDL_GL_SwapWindow(SDL_Window*) { return true; }
const char* SDL_GetError() { return "Unexpected SDL error"; }
void (*SDL_GL_GetProcAddress(const char* proc))() {
    static const auto gl = [] {
        auto api = SpyGL();
        api.BlitFramebuffer = &RecordBlit;
        return api;
    }();
    return reinterpret_cast<void (*)()>(FindGLProc(gl, proc));
}

struct UTexture : UObject {
    BYTE data[kTextureRealtimeChangeCountOffset + sizeof(INT)]{};
};

struct UViewport {
    void** vtable;
    BYTE pad[kViewportSizeXOffset - sizeof(void*)]{};
    INT width = 640, height = 480;
    BYTE pad2[kViewportHitTestingOffset - kViewportSizeYOffset - sizeof(INT)]{};
    INT hitTesting = 0, hitX = 0, hitY = 0, hitXL = 1, hitYL = 1;
    SDL_Window window{};
    bool hasWindow = true;
};
static_assert(offsetof(UViewport, height) == kViewportSizeYOffset);
static_assert(offsetof(UViewport, hitYL) == kViewportHitYLOffset);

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
    DeviceState s;
    FSceneNode frame{};
    BYTE pixels[64 * 64 * 4]{};
    FMipmapBase mip{};
    FTextureInfo info{};

    explicit Fixture(int toneMap = 0) {
        slots[kViewportGetWindowSlot] = reinterpret_cast<void*>(
            +[](UViewport* vp) -> void* { return vp->hasWindow ? &vp->window : nullptr; });
        device.Viewport = &viewport;
        device.Device = &s;
        s.backend.ApplyConfig(Config{});
        s.backend.SetToneMap(toneMap, 1);
        frame.X = viewport.width;
        frame.Y = viewport.height;
        frame.FX = 640;
        frame.FY = 480;
        frame.Proj.Z = frame.FX2 = 320;
        frame.FY2 = 240;
        frame.RProj.Z = 1.0f / frame.Proj.Z;
        mip.DataPtr = pixels;
        info.CacheID = 0x1000;
        info.Format = TEXF_BGRA8;
        info.UScale = info.VScale = 1;
        info.USize = info.UClamp = mip.USize = 64;
        info.VSize = info.VClamp = mip.VSize = 64;
        info.NumMips = 1;
        info.Mips[0] = &mip;
        lock();
        CHECK(s.frameActive && s.backend.Ready());
        DeviceSetSceneNode(&device, &frame);
        activeMaterial = &s.backend.State().material;
        draws = 0;
        tileTargets.clear();
    }

    ~Fixture() {
        activeMaterial = nullptr;
        CleanupDevice(&s);
    }

    void lock() {
        DeviceLock(&device, {0.5f, 0.5f, 0.5f, 0}, {}, {}, 0, nullptr, nullptr);
    }

    void tile(float z, DWORD flags = 0, float alpha = 1, float ul = 64, float vl = 64) {
        DeviceDrawTile(&device, &frame, info, 0, 0, 64, 64, 0, 0, ul, vl, nullptr, z,
                       {1, 1, 1, alpha}, {}, flags);
    }

    FTextureInfo picture(QWORD cacheId) const {
        FTextureInfo out = info;
        out.CacheID = cacheId;
        return out;
    }

    // Draws one triangle of a wall and returns the material it was drawn with.
    const MaterialDesc& wall(FSurfaceInfo& surface) {
        struct {
            FSavedPoly head{};
            FTransform* rest[2]{};
        } poly;
        static_assert(offsetof(decltype(poly), rest) ==
                      offsetof(FSavedPoly, Pts) + sizeof(FTransform*));
        FTransform pts[3]{};
        pts[0].Point = {-50, -50, 100};
        pts[1].Point = {50, -50, 100};
        pts[2].Point = {0, 50, 100};
        poly.head.NumPts = 3;
        poly.head.Pts[0] = &pts[0];
        poly.rest[0] = &pts[1];
        poly.rest[1] = &pts[2];
        FSurfaceFacet facet{};
        facet.MapCoords.XAxis = {1, 0, 0};
        facet.MapCoords.YAxis = {0, 1, 0};
        facet.MapCoords.ZAxis = {0, 0, -1};
        facet.Polys = &poly.head;
        DeviceDrawComplexSurface(&device, &frame, surface, facet);
        FlushBatch(s);
        return s.backend.State().material;
    }
};

struct SidecarFixture : Fixture {
    UTexture texture{};
    const fs::path root = MakeTestDir("ut99-draw-");

    explicit SidecarFixture(std::initializer_list<const char*> maps) {
        for (const char* map : maps) {
            const auto path = root / map;
            // Uncompressed 1x1 red TGA.
            const BYTE tga[] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 0, 0, 0, 255};
            std::ofstream file(path, std::ios::binary);
            file.write(reinterpret_cast<const char*>(tga), sizeof(tga));
            file.close();
            CHECK(file.good());
        }
        s.sidecars.Configure(root, {});
        s.sidecars.SetDiffuseEnabled(true);
        s.sidecars.SetPbrEnabled(true);
        s.backend.SetSidecarDiffuse(true);
        s.backend.SetSidecarPbr(true);
        info.Texture = &texture;
    }

    ~SidecarFixture() { fs::remove_all(root); }

    const MaterialDesc& gouraud(DWORD flags) {
        FTransTexture pts[3]{};
        FTransTexture* tri[] = {&pts[0], &pts[1], &pts[2]};
        DeviceDrawGouraudPolygon(&device, &frame, info, tri, 3, flags, nullptr);
        CHECK(s.batch.kind == DeviceState::BatchKind::Gouraud);
        return s.batch.mat;
    }
};

void TestEndFlash() {
    Fixture f;
    const FPlane neutral{0.5f, 0.5f, 0.5f, 0};
    const auto flash = [&](FPlane scale, FPlane fog, int passes, float expectedRed) {
        f.s.flashScale = scale;
        f.s.flashFog = fog;
        draws = 0;
        DeviceEndFlash(&f.device);
        CHECK(draws == passes && !f.s.flashPending);
        if (passes) {
            CHECK(lastMaterial.blendMode == BlendMode::Premultiplied);
            const auto& c = lastMaterial.constantColor;
            CHECK(lastMaterial.useConstantColor && std::is_eq(c.r <=> fog.X) &&
                  std::is_eq(c.g <=> fog.Y) && std::is_eq(c.b <=> fog.Z));
            CHECK(std::fabs(c.r + 0.5f * (1 - c.a) - expectedRed) < 1e-6f);
        }
        DeviceUnlock(&f.device, 0);
        CHECK(draws == passes);
        f.lock();
    };
    flash(neutral, {0.2f, 0, 0, 0}, 1, 0.7f);
    flash({0.35f, 0.2f, 0.1f, 0}, {0.1f, 0.1f, 0.3f, 0}, 1, 0.45f);
    flash({0.75f, 0.5f, 0.5f, 0}, {}, 1, 0.5f);
    flash(neutral, {}, 0, 0.5f);
    flash(neutral, {0, 0, 0, 1}, 1, 0.5f);
    flash({0.5f, 0.5f, 0.5f, 1}, {}, 1, 0.5f);
    flash(neutral, {0.0001f, 0, 0, 0}, 1, 0.5001f);
}

// Like stock: a blocky stretch, and twice the brightness limited to 0.05 .. 2.99.
void TestWindowAndBrightness() {
    Fixture f;
    DeviceUnlock(&f.device, 0);
    alignas(FLOAT) BYTE client[kUClientBrightnessOffset + sizeof(FLOAT)]{};
    const void* address = client;
    std::memcpy(reinterpret_cast<BYTE*>(&f.viewport) + kUObjectOuterOffset, &address, sizeof(address));
    const struct {
        int w, h;
        FLOAT set, used;
    } cases[] = {{3840, 2160, 0.7f, 0.7f}, {320, 200, 0.5f, 0.5f}, {640, 480, 0.0f, 0.025f}, {0, 0, 2.0f, 1.495f}};
    for (const auto& c : cases) {
        std::memcpy(client + kUClientBrightnessOffset, &c.set, sizeof(c.set));
        windowWidth = c.w;
        windowHeight = c.h;
        f.lock();
        lastBlit = {};
        DeviceUnlock(&f.device, 0);
        CHECK(lastBlit.width == (c.w ? c.w : 640) && lastBlit.height == (c.h ? c.h : 480));
        CHECK(lastBlit.filter == GL_NEAREST);
        CHECK(std::fabs(grade[0] - c.used) < 1e-6f && std::fabs(grade[1] - 0.5f) < 1e-6f &&
              std::fabs(grade[2] - 1.1f) < 1e-6f);
    }
    windowWidth = windowHeight = 0;
}

void TestDeviceSettings() {
    Fixture f;
    DeviceUnlock(&f.device, 0);
    f.slots[kViewportResizeSlot] = reinterpret_cast<void*>(
        +[](UViewport*, DWORD, INT, INT, INT) -> UBOOL { return 1; });
    auto& d = f.device;
    for (int i = 0; i < 2; ++i) {
        CHECK(DeviceInit(&d, &f.viewport, 640, 480, 4, 0));
        CHECK(!d.VolumetricLighting && !d.ShinySurfaces && !d.Coronas);
        CHECK(!d.HighDetailActors && !d.DetailTextures);
        CHECK(d.SupportsFogMaps && d.SupportsTC);
    }
    UUrGLRenderDevice defaults{};
    defaults.StaticConstructor();
    CHECK(defaults.VolumetricLighting && defaults.ShinySurfaces && defaults.Coronas);
    CHECK(defaults.HighDetailActors && defaults.DetailTextures);
}

void TestReentrantExit() {
    struct Callbacks {
        UUrGLRenderDevice* device;
        int resizeCalls = 0;
        int resizeToExit = 0;
        int resizeToFail = 0;
        int windowCalls = 0;
        int windowToExit = 0;

        void Exit() const {
            const int destroysBefore = contextDestroys;
            DeviceExit(device);
            CHECK(device->Device == nullptr);
            CHECK(contextDestroys == destroysBefore); // the interrupted call still has references
            CHECK(!DeviceSetRes(device, 1024, 768, 4, 0)); // still inside the interrupted call
        }
    };

    struct EngineObjects {
        void* slots[kViewportGetWindowSlot + 1]{};
        UViewport viewport{slots};
        UUrGLRenderDevice device{};
        Callbacks hooks{&device};
    };
    const auto engine = std::make_unique<EngineObjects>();
    auto& slots = engine->slots;
    auto& device = engine->device;
    auto& hooks = engine->hooks;
    static Callbacks* current = nullptr;
    slots[kViewportGetWindowSlot] = reinterpret_cast<void*>(+[](UViewport* viewport) -> void* {
        if (++current->windowCalls == current->windowToExit) current->Exit();
        return &viewport->window;
    });
    slots[kViewportResizeSlot] = reinterpret_cast<void*>(
        +[](UViewport* viewport, DWORD, INT x, INT y, INT) -> UBOOL {
            const int call = ++current->resizeCalls;
            if (call == current->resizeToExit) current->Exit();
            if (call == current->resizeToFail) return 0;
            viewport->width = x;
            viewport->height = y;
            return 1;
        });
    device.Viewport = &engine->viewport;
    current = &engine->hooks;
    onUnload = +[] {
        CHECK(current->device->Device == nullptr);
        DeviceExit(current->device);
        CHECK(!DeviceSetRes(current->device, 800, 600, 4, 0));
        CHECK(!DeviceInit(current->device, current->device->Viewport, 800, 600, 4, 0));
    };

    const auto start = [&] {
        hooks = {&device};
        // Keep direct SetRes viable both at startup and after a regular Exit.
        const unsigned prior = intervalChanges;
        CHECK(DeviceSetRes(&device, 640, 480, 4, 0));
        CHECK(RequestedCoreContext());
        CHECK(intervalChanges > prior && requestedInterval == 0);
        CHECK(device.Device && device.Device->backend.Ready());
        hooks = {&device};
    };
    const auto exitOnce = [&](auto callback) {
        const int unloads = libraryUnloads;
        const int destroys = contextDestroys;
        const int attempts = contextAttempts;
        callback();
        CHECK(libraryUnloads == unloads + 1 && contextDestroys == destroys + 1);
        CHECK(device.Device == nullptr);
        INT size = 1;
        DeviceLock(&device, {}, {}, {}, 0, nullptr, &size);
        CHECK(size == 0 && device.Device == nullptr && contextAttempts == attempts);
    };
    start();
    exitOnce([&] { DeviceExit(&device); });
    for (bool resizeSucceeds : {false, true}) {
        start();
        hooks.resizeToExit = 1;
        hooks.resizeToFail = resizeSucceeds ? 0 : 1;
        exitOnce([&] { CHECK(!DeviceSetRes(&device, 1024, 768, 4, 0)); });
        CHECK(hooks.resizeCalls == 1 && hooks.windowCalls == 1);
    }

    start();
    hooks.windowToExit = 2; // after a successful resize
    exitOnce([&] { CHECK(!DeviceSetRes(&device, 1024, 768, 4, 0)); });
    CHECK(hooks.resizeCalls == 1 && hooks.windowCalls == 2);

    start();
    hooks.resizeToFail = 1;
    hooks.resizeToExit = 2;
    exitOnce([&] { CHECK(!DeviceSetRes(&device, 1024, 768, 4, 0)); });
    CHECK(hooks.resizeCalls == 2 && hooks.windowCalls == 1);

    start();
    hooks.windowToExit = 1; // while Lock asks for the viewport window
    exitOnce([&] { DeviceLock(&device, {}, {}, {}, 0, nullptr, nullptr); });

    start();
    hooks.windowToExit = 1;
    FColor pixel{};
    exitOnce([&] { DeviceReadPixels(&device, &pixel); });

    onUnload = nullptr;
    current = nullptr;
}

void TestFrameDump() {
    const auto dir = fs::canonical(MakeTestDir("urgl-frame-"));
    const auto shots = dir / "shot folder";
    fs::create_directory(shots);
    const auto file = shots / "frame.ppm";
    FILE* first = urgl::OpenFrameDump(file.c_str());
    CHECK(first);
    CHECK(std::fputs("ok", first) >= 0);
    CHECK(std::fclose(first) == 0);
    CHECK((fs::status(file).permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
          fs::perms::none);
    CHECK(!urgl::OpenFrameDump(file.c_str()));
    CHECK(fs::file_size(file) == 2);
    fs::create_directory_symlink(shots, dir / "link");
    CHECK(!urgl::OpenFrameDump((dir / "link/other.ppm").c_str()));
    CHECK(!urgl::OpenFrameDump((shots / "../other.ppm").c_str()));
    CHECK(!fs::exists(shots / "other.ppm") && !fs::exists(dir / "other.ppm"));
    const auto saved = fs::current_path();
    fs::current_path(dir);
    FILE* relative = urgl::OpenFrameDump("./shot folder/second.ppm");
    fs::current_path(saved);
    CHECK(relative && std::fclose(relative) == 0 && fs::exists(shots / "second.ppm"));
    fs::remove_all(dir);
}

// The player's own settings in ~/.utpg/System, also through a link to the home folder. They have
// the last word, wherever the driver and the game are.
void TestHomeSettings() {
    const auto dir = fs::canonical(MakeTestDir("urgl-ut99-home-"));
    const auto system = dir / "real/.utpg/System", game = dir / "game/System";
    fs::create_directories(system);
    fs::create_directories(game);
    std::ofstream(system / "UnrealTournament.ini")
        << "[UrGLDrv.UrGLRenderDevice]\nMSAA=2\nBloom=True\n";
    std::ofstream(system / "UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=8\n";
    std::ofstream(game / "UnrealTournament.ini")
        << "[UrGLDrv.UrGLRenderDevice]\nMSAA=4\nBloom=False\nGTAO=True\n";
    fs::create_directory_symlink(dir / "real", dir / "link");
    const auto linked = dir / "link/.utpg/System";
    for (const char* home : {"real", "link"}) {
        setenv("HOME", (dir / home).c_str(), 1);
        const urgl::Config config = LoadUt99Config({}, {});
        CHECK(config.msaa == 8 && config.bloom && !config.gtao);
        for (const fs::path& driver : {fs::path(), game, system, linked}) {
            for (const fs::path& cwd : {game, system, linked}) {
                const urgl::Config both = LoadUt99Config(driver, cwd);
                CHECK(both.msaa == 8 && both.bloom);
                CHECK(both.gtao == (driver == game || cwd == game));
            }
        }
    }
    setenv("HOME", (dir / "missing").c_str(), 1);
    CHECK(LoadUt99Config({}, {}).msaa == 0);
    CHECK(LoadUt99Config(system, game).msaa == 4); // else the folder the game runs in
    CHECK(LoadUt99Config(game, system).msaa == 8);
    CHECK(LoadUt99Config(game, game).msaa == 4);
    unsetenv("HOME");
    fs::remove_all(dir);
}

// Stock UT99 ships LODBias=0. Only UT2004 pulls distant textures half a mip level sharper.
void TestLodBias() {
    lowestLodBias = 1;
    Fixture f;
    CHECK(lowestLodBias == 0);
}

void TestTextureVariants() {
    Fixture f;
    FColor palette[256]{};
    f.info.Palette = palette;
    for (auto format : {TEXF_BGRA8, TEXF_P8}) {
        f.info.Format = format;
        f.info.CacheID += 16;
        uploads = 0;
        for (int i = 0; i < 50; ++i) {
            f.tile(100);
            f.tile(100, PF_Masked);
            CHECK(f.s.batch.mat.alphaTest);
            f.tile(100, PF_Highlighted);
            CHECK(f.s.batch.mat.blendMode == BlendMode::Premultiplied);
            f.tile(100, PF_AlphaBlend);
        }
        const int variants = format == TEXF_P8 ? 3 : 1;
        CHECK(uploads == variants);
        f.tile(100, PF_Masked, 1, 128, 128);
        CHECK(!f.s.batch.clampUV && uploads == variants + 1);
    }
}

void TestHighlightedDiffuse() {
    SidecarFixture f({"Test_D.tga"});
    f.pixels[7] = 255;
    const auto& mat = f.gouraud(PF_Highlighted);
    CHECK(mat.stages[0].texCacheId != f.info.CacheID && mat.stages[1].texCacheId == f.info.CacheID);
    CHECK(mat.blendMode == BlendMode::Premultiplied);
    CHECK(mat.mode == MaterialMode::Shader && mat.diffuseExprRef == kExprNodeBase);
    CHECK(!(mat.legacySlotMask & (1u << 1)));
    const auto& node = mat.combineNodes[0];
    CHECK(mat.numCombineNodes == 1 && node.op == CombineOp::AlphaBlendWithMask);
    CHECK(node.arg1 == kExprConstBase && node.arg2 == kExprStageBase);
    CHECK(node.mask == kExprStageBase + 1 && node.alphaOp == AlphaOp::UseMask);
    const auto& black = mat.extraConstColors[0];
    CHECK(black.r == 0 && black.g == 0 && black.b == 0);
    for (DWORD flags : {PF_Masked, PF_AlphaBlend}) {
        const auto& plain = f.gouraud(flags);
        CHECK(plain.numCombineNodes == 0 && plain.stages[1].texCacheId == f.info.CacheID);
    }
    f.s.backend.SetSidecarDiffuse(false);
    CHECK(f.gouraud(PF_Highlighted).stages[0].texCacheId == f.info.CacheID);
}

void TestCharacterSidecar() {
    SidecarFixture f({});
    const auto ini = f.root / "UrGLDrv_Materials.ini";
    std::ofstream(ini)
        << "[Test]\nEyeAmbientLift=0.35\n"
        "EyeProfile=1\nHairProfile=True\nHairShift=-0.4\nSheen=1.5\nSheenColor=0.2,0.5,1.8\n"
        "SheenRoughness=0.3\nClearcoat=0.8\nClearcoatRoughness=0.06\n";
    f.s.sidecars.Configure(f.root, {ini});
    const auto key = EnsureTexture(f.s, f.info, 0, false, false);
    MaterialDesc desc{};
    desc.stages[0].isValid = true;
    desc.stages[0].texCacheId = key;
    ApplySidecar(f.s, f.info, key, 0, desc, false);
    CHECK(desc.hasPbrOrm && desc.hasPbrRm);
    CHECK(desc.eyeProfile && desc.eyeAmbientLift == 0.35f);
    CHECK(desc.hairProfile && desc.hairShift == -0.4f);
    CHECK(desc.sheen == 1.5f && desc.sheenRoughness == 0.3f);
    CHECK(desc.sheenColor.x == 0.2f && desc.sheenColor.y == 0.5f && desc.sheenColor.z == 1.8f);
    CHECK(desc.clearcoat == 0.8f && desc.clearcoatRoughness == 0.06f);
    CHECK(desc.ue1BakedPbr);
}

void TestMenuPreviewUnlitPromotion() {
    SidecarFixture f({"Test_N.tga", "Test_ORM.tga"});
    f.s.backend.SetSidecarPbr(true);
    f.s.backend.SetMenuPreviewPbr(true);

    const auto draw = [&](DWORD flags, bool subVp, FSceneNode* parent = nullptr, int recursion = 0,
                          FPlane nearClip = {}, FPlane light = {1.0f, 1.0f, 1.0f, 1.0f},
                          bool flush = true) -> MaterialDesc {
        // Keep a borrowed parent local to this draw, including the deferred-batch case.
        FSceneNode frame = f.frame;
        frame.XB = subVp ? 120 : 0;
        frame.YB = subVp ? 40 : 0;
        frame.X = subVp ? 320 : f.s.width;
        frame.Y = subVp ? 360 : f.s.height;
        frame.Parent = parent;
        frame.Recursion = recursion;
        frame.NearClip = nearClip;
        FTransTexture pts[3]{};
        for (auto& pt : pts) pt.Light = light;
        FTransTexture* tri[] = {&pts[0], &pts[1], &pts[2]};
        DeviceDrawGouraudPolygon(&f.device, &frame, f.info, tri, 3, flags, nullptr);
        const MaterialDesc mat = f.s.batch.mat;
        if (flush) FlushBatch(f.s);
        return mat;
    };

    // Before UI phase (in-world PF_Unlit): never promoted, even in a sub-viewport.
    {
        const MaterialDesc m = draw(PF_Unlit, true);
        CHECK(m.unlit && !m.ue1BakedPbr);
    }

    // Enter UI phase (as UT99 does via EndFlash before UWindow Player Setup / Weapon Setup).
    DeviceEndFlash(&f.device);
    CHECK(f.s.backend.InUiPhase());

    // Opaque and masked PF_Unlit PBR meshes inside a top-level sub-viewport clear mat.unlit
    // while keeping ue1BakedPbr=false so vertex tints/black fades stay intact.
    {
        const MaterialDesc opaque = draw(PF_Unlit, true, nullptr, 0, {}, {0.5f, 0.25f, 0.0f, 1.0f},
                                         false);
        CHECK(!opaque.unlit && !opaque.ue1BakedPbr && opaque.hasNormalMap && opaque.hasPbrOrm);
        // Consecutive batch append preserves promoted material and 1X tinted vertex color.
        const MaterialDesc batched = draw(PF_Unlit, true, nullptr, 0, {}, {0.0f, 0.0f, 0.0f, 1.0f},
                                          false);
        CHECK(!batched.unlit && !batched.ue1BakedPbr && f.s.batch.verts.size() == 6);
        CHECK(f.s.batch.verts[0].diffuse != 0xffffffffu &&
              (f.s.batch.verts[3].diffuse & 0x00ffffffu) == 0u);
        FlushBatch(f.s);

        const MaterialDesc masked = draw(PF_Unlit | PF_Masked, true);
        CHECK(!masked.unlit && !masked.ue1BakedPbr && masked.alphaTest);
    }

    // Recursive/parent/clipped inset views, full viewport, translucent/modulated/highlighted/alpha
    // blends, and disabled toggles stay unlit.
    {
        FSceneNode parentNode{};
        CHECK(draw(PF_Unlit, true, &parentNode).unlit);
        CHECK(draw(PF_Unlit, true, nullptr, 1).unlit);
        CHECK(draw(PF_Unlit, true, nullptr, 0, {0.0f, 0.0f, 1.0f, 10.0f}).unlit);
        CHECK(draw(PF_Unlit, false).unlit);
        CHECK(draw(PF_Unlit | PF_Translucent, true).unlit);
        CHECK(draw(PF_Unlit | PF_Modulated, true).unlit);
        CHECK(draw(PF_Unlit | PF_Highlighted, true).unlit);
        CHECK(draw(PF_Unlit | PF_AlphaBlend, true).unlit);

        f.s.backend.SetMenuPreviewPbr(false);
        CHECK(draw(PF_Unlit, true).unlit);
        f.s.backend.SetMenuPreviewPbr(true);
        f.s.backend.SetSidecarPbr(false);
        CHECK(draw(PF_Unlit, true).unlit);
        f.s.backend.SetSidecarPbr(true);
    }

    // INI-only character profile (no _N/_ORM files on disk) still promotes in UT99 Player Setup.
    {
        SidecarFixture iniOnly({});
        const auto ini = iniOnly.root / "UrGLDrv_Materials.ini";
        std::ofstream(ini) << "[Test]\nEyeProfile=1\n";
        iniOnly.s.sidecars.Configure(iniOnly.root, {ini});
        iniOnly.s.backend.SetSidecarPbr(true);
        iniOnly.s.backend.SetMenuPreviewPbr(true);
        DeviceEndFlash(&iniOnly.device);
        iniOnly.frame.XB = 120;
        iniOnly.frame.YB = 40;
        iniOnly.frame.X = 320;
        iniOnly.frame.Y = 360;
        FTransTexture pts[3]{};
        for (auto& pt : pts) pt.Light = {1.0f, 1.0f, 1.0f, 1.0f};
        FTransTexture* tri[] = {&pts[0], &pts[1], &pts[2]};
        DeviceDrawGouraudPolygon(&iniOnly.device, &iniOnly.frame, iniOnly.info, tri, 3, PF_Unlit,
                                 nullptr);
        CHECK(!iniOnly.s.batch.mat.unlit && !iniOnly.s.batch.mat.ue1BakedPbr &&
              iniOnly.s.batch.mat.eyeProfile);
        FlushBatch(iniOnly.s);
    }
}

void TestMacroEmissive() {
    SidecarFixture f({"Test_E.tga", "Test_D.tga"});
    const auto key = EnsureTexture(f.s, f.info, 0, false, false);
    MaterialDesc mat{};
    mat.stages[0].isValid = mat.stages[2].isValid = true;
    mat.stages[0].texCacheId = key;
    mat.stages[2].texCacheId = 42;
    mat.hasMacro = true;
    ApplySidecar(f.s, f.info, key, 0, mat, false);
    CHECK(mat.mode == MaterialMode::Shader && mat.stages[4].isValid);
    CHECK(mat.hasMacro && mat.stages[2].texCacheId == 42);
    CHECK(!(mat.legacySlotMask & (1u << 2)) && mat.selfIllumMaskExpr == kExprStageBase + 4);
    const auto& highlighted = f.gouraud(PF_Highlighted);
    CHECK(highlighted.numCombineNodes == 2 && highlighted.selfIllumExprRef == kExprNodeBase + 1);
    CHECK(highlighted.combineNodes[1].mask == kExprStageBase + 1);
}

void TestPrecacheSidecars() {
    SidecarFixture f({"Test_D.tga", "Test_N.tga", "Test_ORM.tga", "Test_E.tga"});
    DeviceUnlock(&f.device, 0);
    uploads = 0;
    DevicePrecacheTexture(&f.device, f.info, PF_Masked);
    const auto* side = f.s.sidecars.Find(f.info.CacheID);
    CHECK(side && side->diffuseId && side->normalId && side->ormId && side->emissiveId);
    const auto expected = *side;
    const int precached = uploads;
    CHECK(precached == 5);
    DevicePrecacheTexture(&f.device, f.info, PF_Masked);
    f.lock();
    const auto& mat = f.gouraud(PF_Masked);
    CHECK(mat.stages[0].texCacheId == expected.diffuseId);
    CHECK(mat.stages[1].texCacheId == f.info.CacheID);
    CHECK(mat.stages[4].texCacheId == expected.emissiveId && mat.alphaTest);
    CHECK(mat.normalMapCacheId == expected.normalId && mat.pbrOrmCacheId == expected.ormId);
    CHECK(uploads == precached);
}

void TestLostContext() {
    SidecarFixture f({"Test_D.tga"});
    const auto id = f.gouraud(0).stages[0].texCacheId;
    CHECK(f.s.backend.ResourceCached(id));
    failBind = failCreate = true;
    contextAttempts = 0;
    gGlDeletes = 0;
    f.lock();
    CHECK(!f.s.frameActive && !f.s.context && !f.s.backend.Ready());
    CHECK(gGlDeletes == 0); // without a current context, no GL call is safe
    CHECK(f.s.batch.verts.empty() && f.s.texMeta.empty() && f.s.plainTextureClass.empty());
    CHECK(!f.s.sidecars.Find(f.info.CacheID) && !f.s.backend.ResourceCached(id));
    CHECK(f.s.width == 0 && f.s.height == 0);
    failBind = failCreate = false;
    f.viewport.width = 800;
    f.lock();
    CHECK(contextAttempts == 2 && f.s.frameActive && f.s.backend.Width() == 800);
    uploads = 0;
    f.gouraud(0);
    CHECK(uploads == 2);

    failBind = failCreate = true;
    contextAttempts = 0;
    for (int i = 0; i < 20; ++i) f.lock();
    CHECK(!f.s.frameActive && contextAttempts == 2);
    failBind = failCreate = false;
    // An explicit mode change should bypass and clear the retry timer.
    f.slots[kViewportResizeSlot] = reinterpret_cast<void*>(
        +[](UViewport*, DWORD, INT, INT, INT) -> UBOOL { return 1; });
    CHECK(DeviceSetRes(&f.device, 800, 480, 4, 0));
    f.lock();
    CHECK(f.s.frameActive && contextAttempts == 3);

    // A picture the game has painted on keeps its own look in the new context too.
    DeviceUpdateTextureRect(&f.device, f.info, 0, 0, 4, 4);
    CHECK(f.gouraud(0).stages[0].texCacheId == f.info.CacheID);
    DestroyContext(f.s);
    f.lock();
    CHECK(f.s.frameActive && f.gouraud(0).stages[0].texCacheId == f.info.CacheID);
    DeviceFlush(&f.device, 0);
    CHECK(f.gouraud(0).stages[0].texCacheId != f.info.CacheID);

    // Running out of memory in the new context leaves none, so that the next frame starts afresh.
    gGlDeletes = 0;
    DestroyContext(f.s);
    CHECK(gGlDeletes > 0);
    gFailNextInit = true;
    f.lock();
    CHECK(!gFailNextInit && !f.s.context && !f.s.frameActive);
    f.lock();
    CHECK(f.s.frameActive && f.s.backend.Ready());
}

// A _D picture has no clear color, so a masked see-through picture that has one keeps its own.
void TestBlackKeyDiffuse() {
    SidecarFixture f({"Test_D.tga"});
    FColor palette[256]{};
    palette[0] = {200, 100, 50, 255};
    f.info.Format = TEXF_P8;
    f.info.Palette = palette;
    const auto replaced = [&](DWORD flags) {
        const auto id = f.gouraud(flags).stages[0].texCacheId;
        return id == f.s.sidecars.Find(f.info.CacheID)->diffuseId;
    };
    CHECK(replaced(PF_None) && replaced(PF_Masked) && replaced(PF_Translucent));
    CHECK(!replaced(PF_Translucent | PF_Masked));
    palette[0] = {0, 0, 0, 255};
    f.info.CacheID += 16;
    CHECK(replaced(PF_Translucent | PF_Masked));
}

void TestRectFallback() {
    Fixture f;
    const auto base = EnsureTexture(f.s, f.info, 0, false, false);
    f.info.bRealtimeChanged = 1;
    DeviceUpdateTextureRect(&f.device, f.info, 0, 0, 4, 4);
    CHECK(!f.info.bRealtimeChanged && !f.s.texMeta.at(base).stale);
    // If Load could not provide pixels, retry all variants on their next use.
    {
        const auto clamped = EnsureTexture(f.s, f.info, 0, false, false, true);
        f.mip.DataPtr = nullptr;
        DeviceUpdateTextureRect(&f.device, f.info, 0, 0, 4, 4);
        f.pixels[0] = 87;
        f.mip.DataPtr = f.pixels;
        // A successful update elsewhere must not cancel the outstanding refresh.
        DeviceUpdateTextureRect(&f.device, f.info, 1, 1, 1, 1);
        uploads = 0;
        CHECK(EnsureTexture(f.s, f.info, 0, false, false) == base);
        CHECK(EnsureTexture(f.s, f.info, 0, false, false, true) == clamped);
        std::printf("Deferred UT99 update: uploads=%d\n", uploads);
        CHECK(uploads == 2);
    }
    // Without a context the change waits, and every copy is uploaded again.
    f.s.realtimeChangedKeys.clear();
    failBind = true;
    DeviceUpdateTextureRect(&f.device, f.info, 0, 0, 4, 4);
    failBind = false;
    CHECK(f.s.texMeta.at(base).stale && f.s.realtimeChangedKeys.count(base));
    uploads = 0;
    CHECK(EnsureTexture(f.s, f.info, 0, false, false) == base && uploads == 1);
    FMipmapBase mip1 = f.mip;
    mip1.USize = mip1.VSize = 32;
    f.info.Mips[1] = &mip1;
    for (auto format : {TEXF_BGRA8, TEXF_BC5}) {
        f.info.Format = format;
        f.info.NumMips = format == TEXF_BGRA8 ? 2 : 1;
        f.info.CacheID += 16;
        const auto wrap = EnsureTexture(f.s, f.info, 0, false, false);
        const auto clamp = EnsureTexture(f.s, f.info, 0, false, false, true);
        CHECK(wrap && clamp && wrap != clamp);
        DeviceUpdateTextureRect(&f.device, f.info, 63, 63, 4, 4);
        CHECK(!f.s.texMeta.at(wrap).stale && !f.s.texMeta.at(clamp).stale);
        uploads = 0;
        DeviceUpdateTextureRect(&f.device, f.info, 0, 0, 4, 4);
        CHECK(f.s.texMeta.at(wrap).stale && f.s.texMeta.at(clamp).stale);
        CHECK(f.s.realtimeChangedKeys.count(wrap) && f.s.realtimeChangedKeys.count(clamp));
        CHECK(uploads == 0);
        f.tile(100);
        CHECK(uploads == f.info.NumMips && !f.s.texMeta.at(clamp).stale);
        f.tile(100);
        CHECK(uploads == f.info.NumMips && f.s.texMeta.at(wrap).stale);
    }
}

void TestDeferredTextureUpload() {
    for (bool previouslyCached : {false, true}) {
        Fixture f;
        f.info.Format = TEXF_RGBA8_; // decoding fills mipScratch
        const auto key = static_cast<std::uint64_t>(f.info.CacheID);
        const auto ensure = [&] { return EnsureTexture(f.s, f.info, 0, false, false); };
        if (previouslyCached) {
            CHECK(ensure() == key);
            // The resize needs new storage even though there is already a texture.
            f.mip.USize = f.info.USize / 2;
        }
        uploads = 0;
        failTextureUpload = true;
        CHECK(ensure() == 0 && uploads == 1);
        failTextureUpload = false;
        CHECK(!f.s.backend.LookupTexture(key));
        CHECK(f.s.texMeta.contains(key) == previouslyCached);

        // The original size can come back before the upload is ready to retry.
        f.mip.USize = f.info.USize;
        f.s.mipScratch.clear();
        CHECK(ensure() == 0 && uploads == 1 && f.s.mipScratch.empty());

        // A change arriving during the delay must survive until a successful upload.
        f.info.bRealtimeChanged = 1;
        if (previouslyCached) {
            f.info.NumMips = 2;
            DeviceUpdateTextureRect(&f.device, f.info, 0, 0, 1, 1);
            f.info.NumMips = 1;
            CHECK(f.s.texMeta.at(key).stale);
        }
        f.pixels[2] = 87;
        CHECK(ensure() == 0 && uploads == 1 && f.s.mipScratch.empty());
        CHECK(f.info.bRealtimeChanged);
        if (previouslyCached) CHECK(f.s.texMeta.at(key).stale);

        for (int frame = 0; frame < 60; ++frame) {
            DeviceUnlock(&f.device, 0);
            f.lock();
        }
        CHECK(ensure() == key && uploads == 2);
        CHECK(f.s.mipScratch.at(0).at(0) == 87);
        CHECK(!f.info.bRealtimeChanged && !f.s.texMeta.at(key).stale);
    }
}

void TestTileBatch() {
    Fixture f;
    f.tile(1);
    f.tile(1);
    CHECK(f.s.batch.verts.size() == 12 && draws == 0);
    FlushBatch(f.s);
    CHECK(draws == 1 && f.s.batch.verts.empty());
    DeviceUnlock(&f.device, 0);
    CHECK(!f.s.frameActive);
}

void TestTileScale() {
    Fixture f;
    f.info.UScale = 2;
    f.info.VScale = 0.5f;
    f.tile(1, 0, 1, 128, 32);
    const auto& b = f.s.batch;
    CHECK(b.verts.size() == 6);
    CHECK(b.verts[2].uv0[0] == 1 && b.verts[2].uv0[1] == 1);
    CHECK(b.clampUV);

    // A flipped tile still fits, but the next one wraps past the scaled V edge.
    const FTileRect tiles[] = {{0, 0, 64, 64, 128, 32, -128, -32},
                               {0, 0, 64, 64, 0, 0, 64, 48}};
    DeviceDrawTileList(&f.device, &f.frame, f.info, tiles, 2, nullptr, 1, {1, 1, 1, 1}, {}, 0);
    CHECK(draws == 1 && !b.clampUV && b.verts.size() == 6);
    CHECK(b.verts[2].uv0[0] == 0.5f && b.verts[2].uv0[1] == 1.5f);
}

// The engine's URenderDevice::Draw3DLine: Draw2DLine gets 1/z in Z. Retail v436 also trims the line
// to the screen, may swap its ends, and leaves Z as it was.
enum class LineView { Perspective, Trimmed, Flat } lineView{};
void EngineDraw3DLine(UUrGLRenderDevice* self, FSceneNode* frame, FPlane color, DWORD flags,
                      FVector p1, FVector p2) {
    const bool flat = lineView == LineView::Flat;
    if (!flat && p1.Z < 1) p1 = {p1.X + (p2.X - p1.X) * (1 - p1.Z) / (p2.Z - p1.Z), p1.Y, 1};
    for (FVector* p : {&p1, &p2}) {
        const float scale = 1 / (flat ? frame->Zoom : p->Z);
        const float size = flat ? scale : scale * frame->Proj.Z;
        *p = {p->X * size + frame->FX2, p->Y * size + frame->FY2, flat ? p->Z * scale : scale};
    }
    if (lineView == LineView::Trimmed) {
        if (p1.X > p2.X) std::swap(p1, p2);
        if (p1.X < 0) p1 = {0, p1.Y - p1.X * (p2.Y - p1.Y) / (p2.X - p1.X), p1.Z};
    }
    DeviceDraw2DLine(self, frame, color, flags, p1, p2);
}

void TestLineDepth() {
    Fixture f;
    gBaseDraw3DLine = &EngineDraw3DLine;
    f.frame.Coords.XAxis.X = f.frame.Coords.YAxis.Y = f.frame.Coords.ZAxis.Z = 1;
    f.frame.Zoom = 8;
    const auto line = [&](DWORD flags, FVector p1, FVector p2) {
        lastDrawWroteDepth = false;
        DeviceDraw3DLine(&f.device, &f.frame, {1, 1, 1, 1}, flags, p1, p2);
    };
    const auto at = [&](int end, float x, float y, float z) {
        const float(&pos)[3] = f.s.vertScratch[end].pos;
        const auto near = [](float a, float b) { return std::fabs(a - b) < 0.001f * b + 0.01f; };
        return near(pos[0], x) && near(pos[1], y) && near(NdcZToDepth(pos[2]), z);
    };

    // A 3D line lies at its own depth and hides what is behind it, like in stock.
    lineView = LineView::Perspective;
    line(LINE_DepthCued, {100, 0, 100}, {0, 4000, 4000});
    CHECK(at(0, 640, 240, 100) && at(1, 320, 560, 4000));
    CHECK(lastMaterial.zTest && lastDrawWroteDepth);
    // From behind the camera it starts at depth 1.
    line(LINE_DepthCued, {0, 0, -99}, {0, 0, 101});
    CHECK(at(0, 320, 240, 1) && at(1, 320, 240, 101));
    // Stock ignores LINE_Transparent. Without LINE_DepthCued a line is always on top.
    line(LINE_Transparent, {100, 0, 100}, {0, 4000, 4000});
    CHECK(lastMaterial.blendMode == BlendMode::Overwrite);
    CHECK(!lastMaterial.zTest && !lastDrawWroteDepth);
    // Right end first and the near left end off screen: depth 40 where the line meets the edge.
    lineView = LineView::Trimmed;
    line(LINE_DepthCued, {0, 0, 80}, {-60, 0, 20});
    CHECK(at(0, 0, 240, 40) && at(1, 320, 240, 80));
    // The editor's flat views have no perspective: all lines share one depth.
    lineView = LineView::Flat;
    for (float z : {-500.0f, std::sqrt(8.0f), 4.0f, 500.0f}) {
        line(LINE_DepthCued, {80, 0, z}, {0, 80, z * 2});
        CHECK(at(0, 330, 240, 1) && at(1, 320, 250, 1));
    }
    // Lines drawn straight in 2D bring their real depth.
    DeviceDraw2DLine(&f.device, &f.frame, {1, 1, 1, 1}, LINE_DepthCued, {0, 0, 0.75f}, {9, 0, 20});
    CHECK(at(0, 0.5f, 0.5f, 0.75f) && at(1, 9.5f, 0.5f, 20));

    // Clicking in the editor picks the nearer line, not the one drawn last.
    lineView = LineView::Perspective;
    BYTE picked = 0;
    INT size = 0;
    f.s.hit.Begin(&picked, &size, 1, 310, 230, 20, 20);
    for (BYTE id : {BYTE(1), BYTE(2)}) {
        DevicePushHit(&f.device, &id, 1);
        const float z = id == 1 ? 50 : 800;
        line(LINE_DepthCued, {-z, 0, z}, {z, 0, z});
        DevicePopHit(&f.device, 1, 0);
    }
    f.s.hit.Reset();
    CHECK(picked == 1);

    // It meets a line where the line is drawn: 3D ones exactly, 2D ones in the middle of a pixel.
    const auto hits = [&](int x, bool flat) {
        size = 1;
        f.s.hit.Begin(&picked, &size, 1, x, 230, 1, 1);
        DevicePushHit(&f.device, &picked, 1);
        if (flat) {
            DeviceDraw2DLine(&f.device, &f.frame, {}, LINE_None, {320.75f, 0, 1}, {320.75f, 480, 1});
        } else {
            line(LINE_DepthCued, {0.75f, -320, 320}, {0.75f, 320, 320});
        }
        DevicePopHit(&f.device, 1, 0);
        f.s.hit.Reset();
        return size == 1;
    };
    CHECK(hits(320, false) && !hits(321, false));
    CHECK(!hits(320, true) && hits(321, true));

    // An error in the engine must not leave its line behind for the next 2D line.
    gBaseDraw3DLine = [](UUrGLRenderDevice*, FSceneNode*, FPlane, DWORD, FVector, FVector) { throw 1; };
    try {
        line(LINE_DepthCued, {0, 0, 80}, {0, 0, 90});
    } catch (int) {
    }
    CHECK(!f.s.line3D);
}

void TestTileDepth() {
    Fixture f;
    const auto check = [&](float z, DWORD flags, bool write) {
        f.tile(z, flags);
        const auto& mat = f.s.batch.mat;
        CHECK(mat.zTest == (z > 1.01f));
        CHECK(mat.alphaTest ==
              (flags == PF_Masked || flags == (PF_Modulated | PF_Masked)));
        const int before = draws;
        FlushBatch(f.s);
        CHECK(draws == before + 1 && lastDrawWroteDepth == write);
        CHECK(mat.softParticle == (z > 1.01f && !write));
    };
    check(100, PF_None, true);
    for (DWORD flags : {PF_Translucent, PF_Modulated, PF_Highlighted, PF_AlphaBlend}) {
        check(100, flags, false);
        check(100, flags | PF_Masked, false);
    }
    check(1, PF_Modulated | PF_Masked, false);
    check(100, PF_Masked, true);
    check(100, PF_Occlude, true);
    check(1, PF_None, false);
    check(1, PF_Masked, false);
    check(1, PF_Occlude, false);
}

// Translucent beats every other blend flag, and the light map counts whenever there is one.
void TestSurfaceLight() {
    Fixture f;
    FTextureInfo light = f.picture(0x2000);
    FSurfaceInfo surface{};
    surface.Texture = &f.info;
    surface.LightMap = &light;
    const struct {
        DWORD flags;
        BlendMode blend;
    } cases[] = {
        {PF_None, BlendMode::Overwrite},
        {PF_Unlit, BlendMode::Overwrite},
        {PF_Translucent, BlendMode::Translucent},
        {PF_Modulated, BlendMode::Modulate},
        {PF_Translucent | PF_Modulated, BlendMode::Translucent},
        {PF_Translucent | PF_Modulated | PF_Highlighted | PF_AlphaBlend, BlendMode::Translucent},
    };
    for (const auto& c : cases) {
        f.s.backend.SetLighting(false, false, false, 0, false);
        surface.PolyFlags = c.flags;
        const auto& mat = f.wall(surface);
        CHECK(mat.blendMode == c.blend && !mat.unlit && !mat.alphaTest);
        const auto& state = f.s.backend.State();
        CHECK(state.useStaticLighting && state.lightmapCacheId == light.CacheID);
        CHECK(state.modulateLighting2X && mat.modulateLighting2X);
    }
    surface.LightMap = nullptr;
    surface.PolyFlags = PF_Unlit;
    CHECK(f.wall(surface).unlit);
    CHECK(!f.s.backend.State().useStaticLighting && f.s.backend.State().lightmapCacheId == 0);
}

// The engine cuts walls at the screen edge and along BSP planes. The smooth light filter must know
// the whole part of the page a wall owns, or its light changes next to the cut.
void TestLightmapBounds() {
    Fixture f;
    FTextureInfo light = f.picture(0x2000);
    FSurfaceInfo surface{};
    surface.Texture = &f.info;
    surface.LightMap = &light;
    f.s.backend.SetBicubicLightmaps(true);
    const auto check = [&](INT uClamp, INT vClamp, float u, float v) {
        light.UClamp = uClamp;
        light.VClamp = vClamp;
        f.wall(surface);
        const auto& bounds = f.s.backend.State().lightmapBounds;
        CHECK(bounds[0] == 0 && bounds[1] == 0 &&
              std::is_eq(bounds[2] * 64 <=> u) && std::is_eq(bounds[3] * 64 <=> v));
    };
    check(13, 40, 13, 40);
    check(1, 64, 1, 64);
    check(0, 65, 64, 64); // unusable sizes: the whole page
}

void TestTranslucentColor() {
    Fixture f;
    const DWORD both = PF_Translucent | PF_Modulated;
    FTransTexture pts[3]{};
    for (auto& pt : pts) pt.Light = {1.0f, 0.5f, 0.25f, 1.0f};
    FTransTexture* tri[] = {&pts[0], &pts[1], &pts[2]};
    const auto polygon = [&](DWORD flags) {
        DeviceDrawGouraudPolygon(&f.device, &f.frame, f.info, tri, 3, flags, nullptr);
        CHECK(!f.s.batch.verts.empty());
        return f.s.batch.verts.back().diffuse;
    };
    CHECK(polygon(both) == polygon(PF_Translucent) && polygon(both) != 0xffffffffu);
    CHECK(polygon(PF_Modulated) == 0xffffffffu);

    const auto tile = [&](DWORD flags) {
        DeviceDrawTile(&f.device, &f.frame, f.info, 0, 0, 64, 64, 0, 0, 64, 64, nullptr, 1,
                       {1.0f, 0.5f, 0.25f, 1.0f}, {}, flags);
        CHECK(!f.s.batch.verts.empty());
        return f.s.batch.verts.back().diffuse;
    };
    CHECK(tile(both) == tile(PF_Translucent) && tile(both) != 0xffffffffu);
    CHECK(tile(PF_Modulated) == 0xffffffffu);
}

// The editor draws a marked wall as usual and lays a plain color over it. Some maps were saved with a
// wall still marked, so the game must ignore the marks.
void TestEditorMarks() {
    Fixture f;
    FTextureInfo light = f.picture(0x2000), detail = f.picture(0x3000);
    FSurfaceInfo surface{};
    surface.Texture = &f.info;
    surface.LightMap = &light;
    surface.DetailTexture = &detail;
    f.device.DetailTextures = 1;
    surface.FlatColor.R = 50;
    surface.FlatColor.G = 200;
    surface.FlatColor.B = 100;
    const auto passes = [&](DWORD flags) {
        surface.PolyFlags = flags;
        draws = 0;
        f.wall(surface);
        return draws;
    };
    const struct {
        DWORD flags;
        int r, g, b, a;
    } marks[] = {
        {PF_Selected, 0, 0, 31, 31},
        {PF_FlatShaded, 50, 200, 100, 216},
        {PF_Selected | PF_FlatShaded, 75, 255, 150, 255},
    };
    for (GIsEditor = 0; GIsEditor <= 1; ++GIsEditor) {
        for (DWORD base : {PF_None, PF_Translucent, PF_Masked}) {
            for (const auto& m : marks) {
                CHECK(passes(base | m.flags) == (GIsEditor ? 2 : 1));
                const auto& state = f.s.backend.State();
                CHECK(state.material.stages[0].texCacheId == f.info.CacheID);
                CHECK(state.material.hasDetail && !state.material.useConstantColor);
                CHECK(state.lightmapCacheId == light.CacheID);
                CHECK(lastMaterial.useConstantColor == (GIsEditor != 0));
                if (!GIsEditor) continue;
                CHECK(lastMaterial.blendMode == BlendMode::Premultiplied);
                CHECK(lastMaterial.zTest && !lastMaterial.zWrite);
                const auto& c = lastMaterial.constantColor;
                CHECK(std::lround(c.r * 255) == m.r && std::lround(c.g * 255) == m.g);
                CHECK(std::lround(c.b * 255) == m.b && std::lround(c.a * 255) == m.a);
            }
        }
    }
    GIsEditor = 0;
}

// Detail and macro pictures go on every surface the engine hands them over for.
void TestSurfaceExtras() {
    Fixture f;
    FTextureInfo detail = f.picture(0x2000), macro = f.picture(0x3000);
    FSurfaceInfo surface{};
    surface.Texture = &f.info;
    surface.DetailTexture = &detail;
    surface.MacroTexture = &macro;
    for (DWORD flags : {PF_None, PF_Masked, PF_Translucent, PF_Modulated, PF_Highlighted,
                        PF_AlphaBlend}) {
        surface.PolyFlags = flags;
        f.device.DetailTextures = 1;
        const auto& mat = f.wall(surface);
        CHECK(mat.hasDetail && mat.detailCacheId == detail.CacheID && mat.detailUsesTexCoord);
        CHECK(mat.hasMacro && mat.stages[2].texCacheId == macro.CacheID);
        f.device.DetailTextures = 0;
        CHECK(!f.wall(surface).hasDetail);
    }
}

void TestMaskedBlends() {
    Fixture f;
    FColor palette[256]{};
    f.info.Format = TEXF_P8;
    f.info.Palette = palette;
    palette[0] = {200, 100, 50, 255};
    FSurfaceInfo surface{};
    surface.Texture = &f.info;
    const auto draw = [&](DWORD flags) -> const MaterialDesc& {
        surface.PolyFlags = flags;
        return f.wall(surface);
    };
    const auto plain = draw(PF_None).stages[0].texCacheId;
    const auto cutOut = draw(PF_Masked).stages[0].texCacheId;
    CHECK(plain != cutOut);

    // Modulated keeps the cut-out, but leaves the depth alone.
    const auto& modulated = draw(PF_Modulated | PF_Masked);
    CHECK(modulated.blendMode == BlendMode::Modulate && modulated.alphaTest);
    CHECK(modulated.alphaRef == 127 && !modulated.zWrite);
    CHECK(modulated.stages[0].texCacheId == cutOut);

    // See-through pictures only get their first color turned black.
    const auto& glass = draw(PF_Translucent | PF_Masked);
    CHECK(glass.blendMode == BlendMode::Translucent && !glass.alphaTest && !glass.zWrite);
    const auto black = glass.stages[0].texCacheId;
    CHECK(black != plain && black != cutOut);
    CHECK(draw(PF_Translucent).stages[0].texCacheId == plain);

    // The other blends drop the mask.
    for (DWORD flags : {PF_Highlighted, PF_AlphaBlend}) {
        const auto key = draw(flags).stages[0].texCacheId;
        const auto& mat = draw(flags | PF_Masked);
        CHECK(mat.stages[0].texCacheId == key && !mat.alphaTest);
    }

    palette[0] = {0, 0, 0, 255};
    f.info.CacheID += 16;
    f.info.PaletteCacheID = 1;
    CHECK(draw(PF_Translucent | PF_Masked).stages[0].texCacheId ==
          draw(PF_Translucent).stages[0].texCacheId);
}

void TestPolygonFog() {
    Fixture f;
    FTransTexture pts[3]{};
    for (auto& pt : pts) pt.Fog = {0.5f, 0.5f, 0.5f, 0.5f};
    FTransTexture* tri[] = {&pts[0], &pts[1], &pts[2]};
    const auto fogged = [&](DWORD flags) {
        DeviceDrawGouraudPolygon(&f.device, &f.frame, f.info, tri, 3, flags | PF_RenderFog,
                                 nullptr);
        CHECK(f.s.batch.mat.useVertexFog == (f.s.batch.verts.back().specular != 0));
        return f.s.batch.mat.useVertexFog;
    };
    CHECK(fogged(PF_None) && fogged(PF_Masked) && fogged(PF_Modulated));
    CHECK(fogged(PF_Highlighted) && fogged(PF_AlphaBlend));
    CHECK(!fogged(PF_Translucent) && !fogged(PF_Translucent | PF_Modulated));
}

// v469 draws see-through tiles that follow EndFlash with an opacity taken from their brightness.
void TestAlphaHud() {
    Fixture f;
    const auto tile = [&](DWORD flags, float z = 1) -> const MaterialDesc& {
        f.tile(z, flags);
        return f.s.batch.mat;
    };
    const auto isPlain = [](const MaterialDesc& mat) {
        return mat.blendMode == BlendMode::Translucent && !mat.alphaHud;
    };
    const auto isHud = [](const MaterialDesc& mat) {
        return mat.blendMode == BlendMode::Premultiplied && mat.alphaHud;
    };
    CHECK(isPlain(tile(PF_Translucent)));
    DeviceEndFlash(&f.device); // nothing to flash, but the picture behind the HUD is done
    CHECK(isHud(tile(PF_Translucent)) && isHud(tile(PF_Translucent, 100)));
    CHECK(isHud(tile(PF_Translucent | PF_Modulated)) && isHud(tile(PF_Translucent | PF_Masked)));
    for (DWORD flags : {PF_None, PF_Masked, PF_Modulated, PF_Highlighted, PF_AlphaBlend}) {
        CHECK(!tile(flags).alphaHud);
    }
    DeviceUnlock(&f.device, 0);
    f.lock();
    CHECK(isPlain(tile(PF_Translucent)));
    f.s.flashScale = {0.25f, 0.25f, 0.25f, 0};
    DeviceEndFlash(&f.device);
    CHECK(isHud(tile(PF_Translucent)));
    DeviceUnlock(&f.device, 0);

    f.s.shaderAlphaHud = false; // ShaderAlphaHUD=False
    f.lock();
    DeviceEndFlash(&f.device);
    CHECK(isPlain(tile(PF_Translucent)));
}

void TestTileAlpha() {
    Fixture f;
    const auto alphaByte = [&](DWORD flags, float alpha) {
        f.tile(1, flags, alpha);
        CHECK(!f.s.batch.verts.empty());
        return f.s.batch.verts.back().diffuse >> 24;
    };
    CHECK(alphaByte(PF_AlphaBlend, 1) == 255);
    CHECK(alphaByte(PF_AlphaBlend, 0.5f) == 128);
    CHECK(alphaByte(PF_AlphaBlend, 0.01f) == 3);
    CHECK(alphaByte(PF_AlphaBlend, 0) == 0);
    CHECK(alphaByte(PF_AlphaBlend, -1) == 0);
    CHECK(alphaByte(PF_Highlighted, 0) == 255);
    CHECK(alphaByte(PF_None, 0) == 255);
}

void TestHudTransition() {
    setenv("URGL_TRACE_FRAME", "1", 1);
    for (bool trace : {false, true}) {
        setenv("URGL_TRACE_DRAWS", trace ? "1" : "0", 1);
        Fixture f(3);
        f.tile(100);
        CHECK(f.s.backend.HasPerspectiveDraw() == trace);
        CHECK(!f.s.backend.InUiPhase());
        f.tile(1);
        CHECK(f.s.backend.InUiPhase());
        DeviceUnlock(&f.device, 0);
        CHECK(tileTargets.size() == 2 && tileTargets[0] != tileTargets[1]);
    }
    unsetenv("URGL_TRACE_DRAWS");
    unsetenv("URGL_TRACE_FRAME");
}

void TestSkippedLock() {
    Fixture f;
    DeviceUnlock(&f.device, 0);
    f.viewport.width = 0;
    f.lock();
    CHECK(f.s.backend.Ready() && !f.s.frameActive);
    draws = clears = 0;
    f.frame.X = 320;
    DeviceSetSceneNode(&f.device, &f.frame);
    f.tile(100);
    DeviceDraw2DLine(&f.device, &f.frame, {}, LINE_None, {}, {10, 10, 1});
    DeviceDraw2DPoint(&f.device, &f.frame, {}, LINE_None, 0, 0, 10, 10, 1);
    FTransTexture pts[3]{};
    FTransTexture* tri[] = {&pts[0], &pts[1], &pts[2]};
    DeviceDrawGouraudPolygon(&f.device, &f.frame, f.info, tri, 3, 0, nullptr);
    FSavedPoly poly{};
    FSurfaceFacet facet{};
    facet.Polys = &poly;
    FSurfaceInfo surface{};
    surface.Texture = &f.info;
    DeviceDrawComplexSurface(&f.device, &f.frame, surface, facet);
    DeviceClearZ(&f.device, &f.frame);
    DeviceEndFlash(&f.device);
    DeviceUnlock(&f.device, 0);
    CHECK(draws == 0 && clears == 0);
    CHECK(f.s.batch.verts.empty() && f.s.texMeta.empty());
    CHECK(f.s.backend.State().viewport.w == 640);

    DevicePrecacheTexture(&f.device, f.info, 0);
    CHECK(!f.s.texMeta.empty());
    f.viewport.width = f.frame.X = 640;
    f.lock();
    f.tile(100);
    CHECK(f.s.batch.verts.size() == 6);
    f.device.Viewport = nullptr;
    f.lock();
    CHECK(!f.s.frameActive && !f.s.flashPending && f.s.batch.verts.empty());
    f.device.Viewport = &f.viewport;
    f.lock();
    f.tile(100);
    CHECK(f.s.batch.verts.size() == 6);
    f.viewport.hasWindow = false;
    f.lock();
    CHECK(!f.s.window);
    CHECK(!f.s.frameActive && !f.s.flashPending && f.s.batch.verts.empty());
    f.tile(1);
    CHECK(f.s.batch.verts.empty() && draws == 0);

    // Hit testing has no GL window and must still return the selected hit.
    f.viewport.hitTesting = 1;
    BYTE hit = 0, id = 7;
    INT size = 1;
    DeviceLock(&f.device, {}, {}, {}, 0, &hit, &size);
    DevicePushHit(&f.device, &id, 1);
    f.tile(1);
    DevicePopHit(&f.device, 1, 0);
    DeviceUnlock(&f.device, 0);
    CHECK(size == 1 && hit == id && draws == 0);

    f.viewport.hasWindow = true;
    f.viewport.hitTesting = 0;
    f.lock();
    DeviceSetSceneNode(&f.device, &f.frame);
    f.tile(100);
    DeviceUnlock(&f.device, 0);
    CHECK(draws == 1 && f.s.batch.verts.empty());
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
    TestEndFlash();
    TestWindowAndBrightness();
    TestDeviceSettings();
    TestReentrantExit();
    TestFrameDump();
    TestHomeSettings();
    TestLodBias();
    TestTextureVariants();
    TestHighlightedDiffuse();
    TestCharacterSidecar();
    TestMenuPreviewUnlitPromotion();
    TestMacroEmissive();
    TestPrecacheSidecars();
    TestLostContext();
    TestBlackKeyDiffuse();
    TestRectFallback();
    TestDeferredTextureUpload();
    TestTileBatch();
    TestTileScale();
    TestLineDepth();
    TestTileDepth();
    TestSurfaceLight();
    TestLightmapBounds();
    TestTranslucentColor();
    TestEditorMarks();
    TestSurfaceExtras();
    TestMaskedBlends();
    TestPolygonFog();
    TestAlphaHud();
    TestTileAlpha();
    TestHudTransition();
    TestSkippedLock();
}
