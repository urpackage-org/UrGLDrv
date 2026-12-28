// Run the Linux UT99 callbacks and GL backend without the engine, SDL or a GPU.
// GCC treats the included device class as a header shared by multiple TUs.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsubobject-linkage"
#endif
#include "../src/abi/ut99_469_linux/UrGLRenderDevice.cpp"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

// Engine imports, including the base class inspected during static registration.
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
const TCHAR* UObject::GetFullName(TCHAR*) const { return L"Test"; }
void FTextureInfo::Load() {}
void FTextureInfo::Unload() {}
FOutputDevice* GLog = nullptr;
void FOutputDevice::Logf(const TCHAR*, ...) {}

namespace {
using namespace urgl;

int draws = 0;
int clears = 0;
bool depthMask = false;
bool lastDrawWroteDepth = false;
GLuint drawTarget = 0;
std::vector<GLuint> tileTargets;
GLuint nextId = 1;

GLApi FakeGL() {
    GLApi gl{};
    // Give each unused entry point a no-op with its actual calling signature.
#define STUB(ret, name, args) gl.name = [] args -> ret { using R = ret; return R(); };
    URGL_FUNCTIONS(STUB)
#undef STUB
    gl.GetIntegerv = [](GLenum name, GLint* out) {
        *out = name == GL_MAJOR_VERSION ? 4 : name == GL_MINOR_VERSION ? 3 : 0;
    };
    gl.CreateProgram = [] { return nextId++; };
    gl.CreateShader = [](GLenum) { return nextId++; };
    gl.GetShaderiv = gl.GetProgramiv = [](GLuint, GLenum, GLint* out) { *out = 1; };
    gl.GenBuffers = gl.GenVertexArrays = gl.GenTextures = gl.GenSamplers =
        gl.GenFramebuffers = gl.GenRenderbuffers = [](GLsizei n, GLuint* ids) {
            for (int i = 0; i < n; ++i) ids[i] = nextId++;
        };
    gl.CheckFramebufferStatus = [](GLenum) { return GL_FRAMEBUFFER_COMPLETE; };
    gl.DepthMask = [](GLboolean enabled) { depthMask = enabled; };
    gl.Clear = [](GLbitfield) { ++clears; };
    gl.BindFramebuffer = [](GLenum target, GLuint id) {
        if (target != GL_READ_FRAMEBUFFER) drawTarget = id;
    };
    gl.DrawArrays = [](GLenum mode, GLint, GLsizei count) {
        ++draws;
        lastDrawWroteDepth = depthMask;
        if (mode == GL_TRIANGLES && count == 6) tileTargets.push_back(drawTarget);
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
void SDL_GL_UnloadLibrary() {}
void SDL_GL_ResetAttributes() {}
bool SDL_GL_SetAttribute(int, int) { return true; }
SDL_GLContextState* SDL_GL_CreateContext(SDL_Window*) {
    static SDL_GLContextState context;
    return &context;
}
bool SDL_GL_DestroyContext(SDL_GLContextState*) { return true; }
bool SDL_GL_MakeCurrent(SDL_Window*, SDL_GLContextState*) { return true; }
bool SDL_GL_SetSwapInterval(int) { return true; }
bool SDL_GL_SwapWindow(SDL_Window*) { return true; }
const char* SDL_GetError() { return "Unexpected SDL error"; }
void (*SDL_GL_GetProcAddress(const char* proc))() {
    static const auto gl = FakeGL();
#define LOOKUP(ret, name, args) \
    if (!std::strcmp(proc, "gl" #name)) return reinterpret_cast<void (*)()>(gl.name);
    URGL_FUNCTIONS(LOOKUP)
#undef LOOKUP
    return nullptr;
}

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
        draws = 0;
        tileTargets.clear();
    }

    ~Fixture() { CleanupDevice(&s); }

    void lock() {
        DeviceLock(&device, {0.5f, 0.5f, 0.5f, 0}, {}, {}, 0, nullptr, nullptr);
    }

    void tile(float z, DWORD flags = 0, float alpha = 1, float ul = 64, float vl = 64) {
        DeviceDrawTile(&device, &frame, info, 0, 0, 64, 64, 0, 0, ul, vl, nullptr, z,
                       {1, 1, 1, alpha}, {}, flags);
    }
};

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

void TestTileDepth() {
    Fixture f;
    const auto check = [&](float z, DWORD flags, bool write) {
        f.tile(z, flags);
        const auto& mat = f.s.batch.mat;
        CHECK(mat.zTest == (z > 1.01f));
        CHECK(mat.alphaTest == (flags == PF_Masked));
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
    check(100, PF_Masked, true);
    check(100, PF_Occlude, true);
    check(1, PF_None, false);
    check(1, PF_Masked, false);
    check(1, PF_Occlude, false);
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
    unsetenv("HOME");
    unsetenv("URGL_DUMP_PATH");
    unsetenv("URGL_SIDECAR_DIR");
    unsetenv("URGL_TRACE_DRAWS");
    TestTileBatch();
    TestTileScale();
    TestTileDepth();
    TestTileAlpha();
    TestHudTransition();
    TestSkippedLock();
}
