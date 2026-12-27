// UT99 v469f ABI invariants (static_asserts) and headless fake-GL tests for UE1 extensions.
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "../include/ue1_abi_469_linux.h"
#include "../src/gl/gl_backend.h"

// Exercise the adapter's actual draw rules without linking SDL or registering a UClass.
#define URGL_UT99_DRAW_TEST
#include "../src/abi/ut99_469_linux/UrGLRenderDevice.cpp"
#undef URGL_UT99_DRAW_TEST

namespace retail {
#define URGL_UT99_FLAGS_ONLY
#define URGL_UT99_436
#include "../include/ue1_abi_469_win.h"
#undef URGL_UT99_436
#undef URGL_UT99_FLAGS_ONLY
} // namespace retail

static int failures = 0;
#define CHECK(x)                                                          \
    do {                                                                  \
        if (!(x)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);      \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

namespace {

using namespace urgl;

struct FakeGLState {
    GLuint nextId = 1;
    GLenum activeTexUnit = GL_TEXTURE0;
    GLuint boundSampler[16]{};
    std::unordered_map<GLuint, GLint> samplerMinFilter;
    std::unordered_map<GLuint, GLint> samplerMagFilter;
    GLenum blendSrcRGB = 0;
    GLenum blendDstRGB = 0;
    GLenum blendSrcA = 0;
    GLenum blendDstA = 0;
    int texSubImageCalls = 0;
    GLint lastSubX = -1, lastSubY = -1;
    GLsizei lastSubW = -1, lastSubH = -1;
    GLenum lastSubFmt = 0;
    GLuint lastSubTex = 0;
    std::vector<std::uint8_t> lastSubBytes;
    MaterialUBO lastMaterial{};
    int materialUboUploads = 0;
    ViewFogUBO lastViewFog{};
    int viewFogUboUploads = 0;
    bool clipDist0Enabled = false;
    GLuint uboMaterialHandle = 0;
    GLuint boundUniformBuffer = 0;
};

FakeGLState gFake;

void Noop() {}
const GLubyte* FakeGetString(GLenum) { return reinterpret_cast<const GLubyte*>("fake"); }
const GLubyte* FakeGetStringi(GLenum, GLuint) { return nullptr; }
void FakeGetIntegerv(GLenum name, GLint* out) {
    *out = (name == GL_MAJOR_VERSION) ? 4 : (name == GL_MAX_SAMPLES) ? 8 : (name == GL_NUM_EXTENSIONS) ? 0 : 6;
}
void FakeGetFloatv(GLenum, GLfloat* out) { *out = 0.0f; }
GLuint FakeCreateId() { return gFake.nextId++; }
void FakeGenIds(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) out[i] = gFake.nextId++;
}
void FakeGetShaderiv(GLuint, GLenum name, GLint* out) {
    *out = (name == GL_COMPILE_STATUS || name == GL_LINK_STATUS) ? GL_TRUE : 0;
}
void FakeActiveTexture(GLenum unit) { gFake.activeTexUnit = unit; }
void FakeBindSampler(GLuint unit, GLuint sampler) {
    if (unit < 16) gFake.boundSampler[unit] = sampler;
}
void FakeSamplerParameteri(GLuint sampler, GLenum pname, GLint param) {
    if (pname == GL_TEXTURE_MIN_FILTER) gFake.samplerMinFilter[sampler] = param;
    if (pname == GL_TEXTURE_MAG_FILTER) gFake.samplerMagFilter[sampler] = param;
}
void FakeBlendFuncSeparate(GLenum srgb, GLenum drgb, GLenum sa, GLenum da) {
    gFake.blendSrcRGB = srgb;
    gFake.blendDstRGB = drgb;
    gFake.blendSrcA = sa;
    gFake.blendDstA = da;
}
void FakeBindBuffer(GLenum target, GLuint buffer) {
    if (target == GL_UNIFORM_BUFFER) gFake.boundUniformBuffer = buffer;
}
void FakeBindBufferBase(GLenum target, GLuint index, GLuint buffer) {
    if (target == GL_UNIFORM_BUFFER && index == 2) gFake.uboMaterialHandle = buffer;
}
void FakeEnable(GLenum cap) {
    if (cap == GL_CLIP_DISTANCE0) gFake.clipDist0Enabled = true;
}
void FakeDisable(GLenum cap) {
    if (cap == GL_CLIP_DISTANCE0) gFake.clipDist0Enabled = false;
}
void FakeBufferSubData(GLenum target, GLintptr, GLsizeiptr size, const void* data) {
    if (target == GL_UNIFORM_BUFFER && size == static_cast<GLsizeiptr>(sizeof(MaterialUBO)) &&
        data) {
        std::memcpy(&gFake.lastMaterial, data, sizeof(MaterialUBO));
        ++gFake.materialUboUploads;
    } else if (target == GL_UNIFORM_BUFFER && size == static_cast<GLsizeiptr>(sizeof(ViewFogUBO)) &&
               data) {
        std::memcpy(&gFake.lastViewFog, data, sizeof(ViewFogUBO));
        ++gFake.viewFogUboUploads;
    }
}
void FakeTexSubImage2D(GLenum, GLint, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                       GLenum, const void* pixels) {
    ++gFake.texSubImageCalls;
    gFake.lastSubX = x;
    gFake.lastSubY = y;
    gFake.lastSubW = w;
    gFake.lastSubH = h;
    gFake.lastSubFmt = format;
    if (pixels && w > 0 && h > 0) {
        const auto bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
        gFake.lastSubBytes.assign(static_cast<const std::uint8_t*>(pixels),
                                  static_cast<const std::uint8_t*>(pixels) + bytes);
    }
}

void FakeTexImage2DMultisample(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean) {}
void* FakeGetProc(const char* name) {
    if (std::strcmp(name, "glTexImage2DMultisample") == 0)
        return reinterpret_cast<void*>(&FakeTexImage2DMultisample);
    if (std::strcmp(name, "glGetString") == 0) return reinterpret_cast<void*>(&FakeGetString);
    if (std::strcmp(name, "glGetStringi") == 0) return reinterpret_cast<void*>(&FakeGetStringi);
    if (std::strcmp(name, "glGetIntegerv") == 0) return reinterpret_cast<void*>(&FakeGetIntegerv);
    if (std::strcmp(name, "glGetFloatv") == 0) return reinterpret_cast<void*>(&FakeGetFloatv);
    if (std::strcmp(name, "glCreateShader") == 0 || std::strcmp(name, "glCreateProgram") == 0)
        return reinterpret_cast<void*>(&FakeCreateId);
    if (std::strcmp(name, "glGenVertexArrays") == 0 || std::strcmp(name, "glGenBuffers") == 0 ||
        std::strcmp(name, "glGenTextures") == 0 || std::strcmp(name, "glGenSamplers") == 0 ||
        std::strcmp(name, "glGenFramebuffers") == 0 ||
        std::strcmp(name, "glGenRenderbuffers") == 0)
        return reinterpret_cast<void*>(&FakeGenIds);
    if (std::strcmp(name, "glGetShaderiv") == 0 || std::strcmp(name, "glGetProgramiv") == 0)
        return reinterpret_cast<void*>(&FakeGetShaderiv);
    if (std::strcmp(name, "glActiveTexture") == 0)
        return reinterpret_cast<void*>(&FakeActiveTexture);
    if (std::strcmp(name, "glBindSampler") == 0) return reinterpret_cast<void*>(&FakeBindSampler);
    if (std::strcmp(name, "glSamplerParameteri") == 0)
        return reinterpret_cast<void*>(&FakeSamplerParameteri);
    if (std::strcmp(name, "glBlendFuncSeparate") == 0)
        return reinterpret_cast<void*>(&FakeBlendFuncSeparate);
    if (std::strcmp(name, "glEnable") == 0) return reinterpret_cast<void*>(&FakeEnable);
    if (std::strcmp(name, "glDisable") == 0) return reinterpret_cast<void*>(&FakeDisable);
    if (std::strcmp(name, "glBindBuffer") == 0) return reinterpret_cast<void*>(&FakeBindBuffer);
    if (std::strcmp(name, "glBindBufferBase") == 0)
        return reinterpret_cast<void*>(&FakeBindBufferBase);
    if (std::strcmp(name, "glBufferSubData") == 0)
        return reinterpret_cast<void*>(&FakeBufferSubData);
    if (std::strcmp(name, "glTexSubImage2D") == 0)
        return reinterpret_cast<void*>(&FakeTexSubImage2D);
    return reinterpret_cast<void*>(&Noop);
}

void TestAbiInvariants() {
    static_assert(!std::is_trivially_copyable_v<FVector>);
    static_assert(!std::is_trivially_copyable_v<FPlane>);
    static_assert(sizeof(FColor) == 4 && offsetof(FColor, R) == 0 && offsetof(FColor, G) == 1 &&
                  offsetof(FColor, B) == 2 && offsetof(FColor, A) == 3);
    static_assert(sizeof(UObject) == 0x48);
    static_assert(sizeof(USubsystem) == 0x50);
    static_assert(sizeof(URenderDevice) == 0xe8);
    static_assert(sizeof(URenderDeviceOldUnreal469) == 0x570);
    static_assert(sizeof(FSceneNode) == 0x1f0);
    static_assert(sizeof(FSurfaceInfo) == 0x40);
    static_assert(sizeof(FSurfaceFacet) == 0x90);
    static_assert(sizeof(FTransform) == 0x30);
    static_assert(sizeof(FTransTexture) == 0x70);
    static_assert(sizeof(FTextureInfo) == 0xd0);
    static_assert(sizeof(FMipmapBase) == 24);
    static_assert(sizeof(FTileRect) == 32);
    static_assert(SLOT_D1 == 5 && SLOT_D0 == 6 && SLOT_Destroy == 12 &&
                  SLOT_ShutdownAfterError == 18);

    FColor c{10, 20, 30, 40};
    unsigned char raw[4]{};
    std::memcpy(raw, &c, 4);
    CHECK(raw[0] == 10 && raw[1] == 20 && raw[2] == 30 && raw[3] == 40);
}

void TestPolyFlags() {
    static_assert(PF_Highlighted == 0x10000000u);
    static_assert(retail::PF_Highlighted == 0 && retail::PF_AlphaBlend == 0);
    static_assert((retail::PF_NoOcclude & 0x10020000u) == 0);
    static_assert(SLOT_Draw3DLine == 36 && SLOT_Draw2DClippedLine == 37);

    FTextureInfo texture{};
    texture.CacheID = 123;
    texture.Format = TEXF_P8;
    FSurfaceInfo surface{};
    CHECK(!UseMacro(surface) && !UseDetail(surface, true));
    surface.MacroTexture = surface.DetailTexture = &texture;
    CHECK(UseMacro(surface) && UseDetail(surface, true) && !UseDetail(surface, false));
    CHECK(WritesDepth(PF_None) && WritesDepth(PF_Masked) && !WritesDepth(PF_Invisible));
    MaterialDesc masked{};
    ConfigureBlendFromPolyFlags(PF_Masked, masked);
    CHECK(masked.blendMode == BlendMode::Overwrite && masked.alphaTest && masked.alphaRef == 127);
    CHECK(MakeTextureKey(texture, PF_Masked, false) != texture.CacheID);

    struct BlendCase {
        DWORD flags;
        BlendMode mode;
        bool macro;
        bool paletteAlpha;
    };
    constexpr BlendCase cases[] = {
        {PF_Translucent, BlendMode::Translucent, true, false},
        {PF_Modulated, BlendMode::Modulate, false, false},
        {PF_Highlighted, BlendMode::Premultiplied, true, true},
        {PF_AlphaBlend, BlendMode::AlphaBlend, true, true},
        {PF_Translucent | PF_Highlighted, BlendMode::Translucent, true, false},
        {PF_Modulated | PF_AlphaBlend, BlendMode::Modulate, false, false},
        {PF_AlphaBlend | PF_Highlighted, BlendMode::Premultiplied, true, true},
    };
    for (const auto& c : cases) {
        const DWORD flags = c.flags | PF_Masked;
        MaterialDesc mat{};
        ConfigureBlendFromPolyFlags(flags, mat);
        CHECK(mat.blendMode == c.mode && !mat.alphaTest);
        CHECK(!WritesDepth(flags) && WritesDepth(flags | PF_Occlude));
        CHECK(!UsesMask(flags) && UsesPaletteAlpha(flags) == c.paletteAlpha);
        for (bool clamp : {false, true}) {
            CHECK(MakeTextureKey(texture, flags, clamp) == MakeTextureKey(texture, c.flags, clamp));
            CHECK((MakeTextureKey(texture, flags, clamp) != MakeTextureKey(texture, 0, clamp)) ==
                  c.paletteAlpha);
        }
        surface.PolyFlags = flags;
        CHECK(UseMacro(surface) == c.macro && !UseDetail(surface, true));
    }
    FColor palette[256]{};
    CHECK(!HasPaletteAlpha(palette));
    palette[0] = {10, 20, 30, 0};
    palette[1] = {40, 50, 60, 0};
    const BYTE indices[] = {0, 1};
    BYTE pixels[8]{};
    P8Palette(palette, false, true).Expand(indices, pixels, 2);
    CHECK(pixels[3] == 0 && pixels[4] == 60 && pixels[7] == 255);
    const DWORD modulated = PF_Modulated | PF_Masked;
    P8Palette(palette, UsesMask(modulated), UsesPaletteAlpha(modulated)).Expand(indices, pixels, 2);
    CHECK(pixels[0] == 30 && pixels[2] == 10 && pixels[3] == 255);
    palette[255].A = 255;
    CHECK(HasPaletteAlpha(palette));
    for (auto& color : palette) color.A = 255;
    CHECK(!HasPaletteAlpha(palette));
    palette[0].A = 80;
    CHECK(HasPaletteAlpha(palette));
    P8Palette(palette, false, true).Expand(indices, pixels, 2);
    CHECK(pixels[0] == 30 && pixels[3] == 80 && pixels[7] == 255);
}

void TestBackendUe1Extensions() {
    gFake = FakeGLState{};
    UrGLBackend backend;
    CHECK(backend.Init(&FakeGetProc));
    backend.BeginFrame(640, 480);

    // Upload a 4x4 RGBA8(BGRA) texture.
    std::uint8_t texPixels[4 * 4 * 4]{};
    TextureUploadDesc tdesc{};
    tdesc.cacheId = 0x1001;
    tdesc.revision = 1;
    tdesc.width = 4;
    tdesc.height = 4;
    tdesc.numMips = 1;
    tdesc.format = TexFormat::RGBA8;
    tdesc.mips[0][0] = {texPixels, sizeof(texPixels), 4, 4};
    const GLuint texHandle = backend.UploadTexture2D(tdesc);
    CHECK(texHandle != 0);

    // UpdateTextureRect: valid subrect succeeds and sends GL_BGRA pixels; out-of-bounds fails.
    const std::uint8_t patch[2 * 2 * 4]{
        1, 2, 3, 255, 4, 5, 6, 255,
        7, 8, 9, 255, 10, 11, 12, 255,
    };
    CHECK(backend.UpdateTextureRect(0x1001, 1, 1, 2, 2, patch));
    CHECK(gFake.texSubImageCalls == 1);
    CHECK(gFake.lastSubX == 1 && gFake.lastSubY == 1);
    CHECK(gFake.lastSubW == 2 && gFake.lastSubH == 2);
    CHECK(gFake.lastSubFmt == GL_BGRA);
    CHECK(gFake.lastSubBytes.size() == sizeof(patch));
    CHECK(std::memcmp(gFake.lastSubBytes.data(), patch, sizeof(patch)) == 0);
    CHECK(!backend.UpdateTextureRect(0x1001, 3, 1, 2, 2, patch));
    CHECK(!backend.UpdateTextureRect(0x1001, -1, 0, 2, 2, patch));
    CHECK(!backend.UpdateTextureRect(0x9999, 0, 0, 2, 2, patch));
    CHECK(!backend.UpdateTextureRect(0x1001, 0, 0, 2, 2, nullptr));
    CHECK(gFake.texSubImageCalls == 1);

    // Prepare a tiny vertex buffer for draw calls.
    struct V {
        float pos[3];
    } verts[3]{{{0, 0, 1}}, {{1, 0, 1}}, {{0, 1, 1}}};
    const GLuint vbo = backend.UploadDynamicVertexBuffer(verts, sizeof(verts));
    CHECK(vbo != 0);
    StreamLayout layout{};
    layout.streamCount = 1;
    layout.streams[0].vbo = vbo;
    layout.streams[0].stride = sizeof(V);
    layout.streams[0].attribCount = 1;
    layout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                    static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    backend.BindVertexStreams(layout);

    // BlendMode::Premultiplied + noSmooth + all UE1 flags in combineInfo[3].
    MaterialDesc mat{};
    mat.mode = MaterialMode::Simple;
    mat.blendMode = BlendMode::Premultiplied;
    mat.noSmooth = true;
    mat.hasMacro = true;
    mat.hasFogMap = true;
    mat.useVertexFog = true;
    mat.detailUsesTexCoord = true;
    mat.ue1BakedPbr = true;
    mat.hasDetail = true;
    mat.detailCacheId = 0x1001;
    mat.stages[0].texCacheId = 0x1001;
    mat.stages[0].isValid = true;
    mat.stages[2].texCacheId = 0x1001;
    mat.stages[2].isValid = true;
    mat.stages[3].texCacheId = 0x1001;
    mat.stages[3].isValid = true;
    mat.stages[4].coordSource = 4;
    backend.SetClipPlane(true, 0.0f, 0.0f, 1.0f, 12.5f);
    backend.SetMaterial(mat);

    // Two menu draws must not register a perspective scene or inherit a portal plane.
    FSceneNode frame{};
    frame.X = 640;
    frame.Y = 480;
    Mat4 perspective{};
    perspective.m[11] = 1.0f;
    backend.SetTransform(TransformType::CameraToScreen, perspective);
    for (int draw = 0; draw < 2; ++draw) {
        ScopedDrawState saved(backend);
        SetPixelProjection(backend, frame);
        const Mat4& proj = backend.State().proj;
        CHECK(proj.m[11] == 0.0f && proj.m[15] == 1.0f);
        CHECK(proj.m[12] == -1.0f && proj.m[13] == 1.0f);
        CHECK(proj.m[0] * frame.X == 2.0f && proj.m[5] * frame.Y == -2.0f);
        backend.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(!backend.HasPerspectiveDraw() && !gFake.clipDist0Enabled);
    }
    CHECK(backend.State().proj.m[11] == 1.0f && backend.State().clipPlaneEnabled);
    backend.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);

    CHECK(backend.HasPerspectiveDraw());
    CHECK(gFake.blendSrcRGB == GL_ONE);
    CHECK(gFake.blendDstRGB == GL_ONE_MINUS_SRC_ALPHA);
    CHECK(gFake.blendSrcA == GL_ONE);
    CHECK(gFake.blendDstA == GL_ONE_MINUS_SRC_ALPHA);
    CHECK(gFake.clipDist0Enabled);
    CHECK(gFake.lastViewFog.viewFlags[2] == 1);
    CHECK(gFake.lastViewFog.clipPlane[2] == 1.0f && gFake.lastViewFog.clipPlane[3] == 12.5f);

    const GLuint nearestSampler = gFake.boundSampler[0];
    CHECK(nearestSampler != 0);
    CHECK(gFake.samplerMinFilter[nearestSampler] == GL_NEAREST);
    CHECK(gFake.samplerMagFilter[nearestSampler] == GL_NEAREST);
    // PF_NoSmooth only affects stage 0 diffuse; macro/fog layers stay smooth.
    CHECK(gFake.boundSampler[2] != 0 && gFake.samplerMinFilter[gFake.boundSampler[2]] == GL_LINEAR_MIPMAP_LINEAR);
    CHECK(gFake.boundSampler[3] != 0 && gFake.samplerMinFilter[gFake.boundSampler[3]] == GL_LINEAR_MIPMAP_LINEAR);
    CHECK(gFake.lastMaterial.combineInfo[3] == (1 | 2 | 4 | 8 | 16 | 32));
    CHECK(gFake.lastMaterial.texCoordSource[1][0] == 4);

    // PushState/PopState preserves clipPlane across temporary disables (e.g. DeviceEndFlash).
    backend.PushState();
    backend.SetClipPlane(false, 0.0f, 0.0f, 0.0f, 0.0f);
    backend.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(!gFake.clipDist0Enabled);
    CHECK(gFake.lastViewFog.viewFlags[2] == 0);
    backend.PopState();
    backend.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.clipDist0Enabled);
    CHECK(gFake.lastViewFog.viewFlags[2] == 1);
    backend.SetClipPlane(false, 0.0f, 0.0f, 0.0f, 0.0f);

    // Switching noSmooth off binds a trilinear sampler and clears combineInfo[3].
    mat.noSmooth = false;
    mat.hasMacro = false;
    mat.hasFogMap = false;
    mat.useVertexFog = false;
    mat.detailUsesTexCoord = false;
    mat.ue1BakedPbr = false;
    backend.SetMaterial(mat);
    backend.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);

    const GLuint smoothSampler = gFake.boundSampler[0];
    CHECK(smoothSampler != 0 && smoothSampler != nearestSampler);
    CHECK(gFake.samplerMinFilter[smoothSampler] == GL_LINEAR_MIPMAP_LINEAR);
    CHECK(gFake.samplerMagFilter[smoothSampler] == GL_LINEAR);
    CHECK((gFake.lastMaterial.combineInfo[3] & ~32) == 0);

    backend.Shutdown();
}

} // namespace

int main() {
    TestAbiInvariants();
    TestPolyFlags();
    TestBackendUe1Extensions();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
