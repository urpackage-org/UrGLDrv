// UT99 v469f ABI invariants (static_asserts) and headless fake-GL tests for UE1 extensions.
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "../include/ue1_abi_469_linux.h"
#include "../src/abi/win32_3369/win32_mode_select.h"
#include "../src/abi/win32_3369/win32_platform.h"
#include "../src/gl/gl_backend.h"
#include "fake_gl.h"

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
        const std::size_t bpp =
            (format == GL_RED) ? 1u : (format == GL_RG) ? 2u : 4u;
        const auto bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * bpp;
        gFake.lastSubBytes.assign(static_cast<const std::uint8_t*>(pixels),
                                  static_cast<const std::uint8_t*>(pixels) + bytes);
    }
}

void FakeTexImage2DMultisample(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean) {}
GLenum FakeGetError() { return 0; }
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
    if (std::strcmp(name, "glGetError") == 0) return reinterpret_cast<void*>(&FakeGetError);
    static const GLApi others = FakeGL();
    return FindGLProc(others, name);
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
    static_assert(kTextureRealtimeChangeCountOffset == 0x128);
    static_assert(kViewportHitTestingOffset == 0x114 && kViewportHitXOffset == 0x118 &&
                  kViewportHitYOffset == 0x11c && kViewportHitXLOffset == 0x120 &&
                  kViewportHitYLOffset == 0x124);
    static_assert(PF_Selected == 0x02000000u);
    static_assert(LINE_None == 0 && LINE_Transparent == 1 && LINE_DepthCued == 2);
    static_assert(TEXF_BC4 == 0x08 && TEXF_BC5 == 0x0a && TEXF_BC7 == 0x0c &&
                  TEXF_R8 == 0x1b && TEXF_RG8 == 0x21 && TEXF_RGBA8_ == 0x2c);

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

    static_assert(OneBlendMode(kBlendMask | PF_Masked | PF_Unlit) ==
                  (PF_Translucent | PF_Masked | PF_Unlit));
    static_assert(OneBlendMode(PF_Modulated | PF_AlphaBlend) == (PF_Modulated | PF_AlphaBlend));
    static_assert(SurfaceFlags(PF_Selected | PF_FlatShaded | PF_Masked, false) == PF_Masked);
    static_assert(SurfaceFlags(PF_Selected | PF_FlatShaded, true) == (PF_Selected | PF_FlatShaded));
    static_assert(SurfaceFlags(PF_Translucent | PF_Modulated, true) == PF_Translucent);

    FTextureInfo texture{};
    texture.CacheID = 123;
    texture.Format = TEXF_P8;
    CHECK(WritesDepth(PF_None) && WritesDepth(PF_Masked) && !WritesDepth(PF_Invisible));
    MaterialDesc masked{};
    ConfigureBlendFromPolyFlags(PF_Masked, masked);
    CHECK(masked.blendMode == BlendMode::Overwrite && masked.alphaTest && masked.alphaRef == 127);
    CHECK(MakeTextureKey(texture, PF_Masked, false) != texture.CacheID);

    struct BlendCase {
        DWORD flags;
        BlendMode mode;
        bool cutOut; // with PF_Masked
        bool paletteAlpha;
    };
    constexpr BlendCase cases[] = {
        {PF_Translucent, BlendMode::Translucent, false, false},
        {PF_Modulated, BlendMode::Modulate, true, false},
        {PF_Highlighted, BlendMode::Premultiplied, false, true},
        {PF_AlphaBlend, BlendMode::AlphaBlend, false, true},
        {PF_Translucent | PF_Highlighted, BlendMode::Translucent, false, false},
        {PF_Modulated | PF_AlphaBlend, BlendMode::Modulate, false, false},
        {PF_AlphaBlend | PF_Highlighted, BlendMode::Premultiplied, false, true},
    };
    for (const auto& c : cases) {
        const DWORD flags = c.flags | PF_Masked;
        MaterialDesc mat{};
        ConfigureBlendFromPolyFlags(flags, mat);
        CHECK(mat.blendMode == c.mode && mat.alphaTest == c.cutOut);
        CHECK(!c.cutOut || mat.alphaRef == 127);
        CHECK(!WritesDepth(flags) && WritesDepth(flags | PF_Occlude));
        CHECK(UsesMask(flags) == c.cutOut && UsesPaletteAlpha(flags) == c.paletteAlpha);
        for (bool clamp : {false, true}) {
            const auto key = [&](DWORD f) { return MakeTextureKey(texture, f, clamp); };
            CHECK(key(flags) == key(c.cutOut ? DWORD(PF_Masked) : c.flags));
            CHECK((key(c.flags) != key(PF_None)) == c.paletteAlpha);
        }
    }
    FColor palette[256]{};
    CHECK(!HasPaletteAlpha(palette));
    palette[0] = {10, 20, 30, 0};
    palette[1] = {40, 50, 60, 0};
    const BYTE indices[] = {0, 1};
    BYTE pixels[8]{};
    P8Palette(palette, false, true).Expand(indices, pixels, 2);
    CHECK(pixels[3] == 0 && pixels[4] == 60 && pixels[7] == 255);

    // Masked see-through pictures: palette entry 0 turns black, unless it is black already.
    const DWORD glass = PF_Translucent | PF_Masked;
    texture.Palette = palette;
    CHECK(UsesBlackKey(texture, glass) && !UsesBlackKey(texture, PF_Translucent));
    CHECK(!UsesBlackKey(texture, PF_Masked) && !UsesBlackKey(texture, PF_Modulated | PF_Masked));
    for (DWORD flags : {PF_None, PF_Masked, PF_Highlighted}) {
        CHECK(MakeTextureKey(texture, glass, false) != MakeTextureKey(texture, flags, false));
    }
    std::memset(pixels, 0xff, sizeof(pixels));
    P8Palette(palette, false, false, true).Expand2D(indices, pixels, 2, 1);
    CHECK(pixels[0] == 0 && pixels[1] == 0 && pixels[2] == 0 && pixels[4] == 60);
    const FColor first = palette[0];
    palette[0] = {0, 0, 0, 255};
    CHECK(MakeTextureKey(texture, glass, false) == MakeTextureKey(texture, PF_None, false));
    palette[0] = first;
    texture.Format = TEXF_BGRA8;
    CHECK(!UsesBlackKey(texture, glass));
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

    // UpdateTextureRect for native L8 (GL_RED, 1 bpp) and RG8 (GL_RG, 2 bpp).
    std::uint8_t l8Init[4 * 4]{};
    TextureUploadDesc l8Desc{};
    l8Desc.cacheId = 0x1002;
    l8Desc.revision = 1;
    l8Desc.width = 4;
    l8Desc.height = 4;
    l8Desc.numMips = 1;
    l8Desc.format = TexFormat::L8;
    l8Desc.mips[0][0] = {l8Init, sizeof(l8Init), 4, 4};
    CHECK(backend.UploadTexture2D(l8Desc) != 0);
    const std::uint8_t l8Patch[2 * 2] = {11, 22, 33, 44};
    CHECK(backend.UpdateTextureRect(0x1002, 1, 2, 2, 2, l8Patch));
    CHECK(gFake.lastSubFmt == GL_RED && gFake.lastSubBytes.size() == sizeof(l8Patch));
    CHECK(std::memcmp(gFake.lastSubBytes.data(), l8Patch, sizeof(l8Patch)) == 0);
    CHECK(!backend.UpdateTextureRect(0x1002, 3, 2, 2, 2, l8Patch));

    std::uint8_t rg8Init[4 * 4 * 2]{};
    TextureUploadDesc rg8Desc{};
    rg8Desc.cacheId = 0x1003;
    rg8Desc.revision = 1;
    rg8Desc.width = 4;
    rg8Desc.height = 4;
    rg8Desc.numMips = 1;
    rg8Desc.format = TexFormat::RG8;
    rg8Desc.mips[0][0] = {rg8Init, sizeof(rg8Init), 4, 4};
    CHECK(backend.UploadTexture2D(rg8Desc) != 0);
    const std::uint8_t rg8Patch[2 * 2 * 2] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(backend.UpdateTextureRect(0x1003, 2, 0, 2, 2, rg8Patch));
    CHECK(gFake.lastSubFmt == GL_RG && gFake.lastSubBytes.size() == sizeof(rg8Patch));
    CHECK(std::memcmp(gFake.lastSubBytes.data(), rg8Patch, sizeof(rg8Patch)) == 0);
    CHECK(!backend.UpdateTextureRect(0x1003, 3, 0, 2, 2, rg8Patch));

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
    mat.stages[5].coordSource = 4;
    mat.detailOctaves = 2;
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
    CHECK(gFake.samplerMinFilter[nearestSampler] == GL_NEAREST_MIPMAP_LINEAR);
    CHECK(gFake.samplerMagFilter[nearestSampler] == GL_NEAREST);
    // PF_NoSmooth only affects stage 0 diffuse; macro/fog layers stay smooth.
    CHECK(gFake.boundSampler[2] != 0 && gFake.samplerMinFilter[gFake.boundSampler[2]] == GL_LINEAR_MIPMAP_LINEAR);
    CHECK(gFake.boundSampler[3] != 0 && gFake.samplerMinFilter[gFake.boundSampler[3]] == GL_LINEAR_MIPMAP_LINEAR);
    CHECK(gFake.lastMaterial.combineInfo[3] == (1 | 2 | 4 | 8 | 16 | 32));
    CHECK(gFake.lastMaterial.texCoordSource[1][1] == 4);
    CHECK(gFake.lastMaterial.matFlags3[0] == 2);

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

void TestBatch2Helpers() {
    // 1. ScaleLmChannel bit-7 mask (UnTexFmt.h: highest bit is ignored).
    CHECK(ScaleLmChannel(0x00, false) == 0 && ScaleLmChannel(0x00, true) == 0);
    CHECK(ScaleLmChannel(0x7F, false) == 254 && ScaleLmChannel(0x7F, true) == 255);
    CHECK(ScaleLmChannel(0x80, false) == 0 && ScaleLmChannel(0x80, true) == 0);
    CHECK(ScaleLmChannel(0x81, false) == 2 && ScaleLmChannel(0x81, true) == 2);
    CHECK(ScaleLmChannel(0xFF, false) == 254 && ScaleLmChannel(0xFF, true) == 255);

    // 2. P8 masked index-0 2D color dilation (preserves alpha == 0, averages opaque 8-neighbors).
    FColor pal[256]{};
    pal[0] = {0, 0, 0, 0};
    pal[1] = {100, 200, 50, 255};  // R=100, G=200, B=50
    pal[2] = {200, 100, 150, 255}; // R=200, G=100, B=150
    // 3x3:
    // 1 0 2
    // 0 0 0
    // 0 0 0
    const BYTE img[9] = {1, 0, 2, 0, 0, 0, 0, 0, 0};
    BYTE bgra[9 * 4]{};
    P8Palette(pal, true, false).Expand2D(img, bgra, 3, 3);
    // (0,0) opaque pal[1] -> BGRA(50, 200, 100, 255)
    CHECK(bgra[0] == 50 && bgra[1] == 200 && bgra[2] == 100 && bgra[3] == 255);
    // (1,0) transparent with opaque neighbors (0,0)=pal[1] and (2,0)=pal[2] -> avg BGRA(100, 150, 150, 0)
    CHECK(bgra[4] == 100 && bgra[5] == 150 && bgra[6] == 150 && bgra[7] == 0);
    // (1,1) transparent with opaque diagonal neighbors (0,0) and (2,0) -> avg BGRA(100, 150, 150, 0)
    CHECK(bgra[16] == 100 && bgra[17] == 150 && bgra[18] == 150 && bgra[19] == 0);
    // (0,1) transparent with single opaque neighbor (0,0)=pal[1] -> BGRA(50, 200, 100, 0)
    CHECK(bgra[12] == 50 && bgra[13] == 200 && bgra[14] == 100 && bgra[15] == 0);
    // (2,2) transparent with zero opaque neighbors -> stays BGRA(0, 0, 0, 0)
    CHECK(bgra[32] == 0 && bgra[33] == 0 && bgra[34] == 0 && bgra[35] == 0);

    // 3. DepthToNdcZ <-> NdcZToDepth round-trip and monotonicity across [0.5 .. 131072].
    CHECK(std::fabs(DepthToNdcZ(0.5f) - (-1.0f)) < 1e-5f);
    CHECK(std::fabs(DepthToNdcZ(131072.0f) - 1.0f) < 1e-5f);
    CHECK(DepthToNdcZ(10.0f) < DepthToNdcZ(100.0f));
    CHECK(DepthToNdcZ(-5.0f) == -1.0f);
    float prevRoundTrip = 0.0f;
    for (float z : {0.5f, 1.0f, 10.0f, 100.0f, 1000.0f, 50000.0f, 131072.0f}) {
        const float roundTrip = NdcZToDepth(DepthToNdcZ(z));
        // Perspective float32 NDC precision scales as O(z^2 * 2^-24).
        CHECK(std::fabs(roundTrip - z) <= std::max(1e-3f, z * z * 1e-7f));
        CHECK(roundTrip > prevRoundTrip);
        prevRoundTrip = roundTrip;
    }
    CHECK(NdcZToDepth(-2.0f) == 0.5f && NdcZToDepth(2.0f) == 131072.0f);

    // 4. HitTester H1: oversized hit rejection preserves prior valid hit, bestZ, and canary.
    {
        FSceneNode node{};
        node.XB = 0;
        node.YB = 0;
        node.X = 200;
        node.Y = 200;
        node.FX2 = 100.0f;
        node.FY2 = 100.0f;
        node.Proj.Z = 100.0f;

        HitTester ht;
        BYTE buf[12]{};
        std::memset(buf, 0xAA, sizeof(buf));
        INT hitSize = 8; // Only 8 bytes capacity; buf[8..11] are canary guard bytes.
        ht.Begin(buf, &hitSize, 8, 100, 100, 4, 4);
        CHECK(ht.active && hitSize == 0);

        const BYTE recA[4] = {1, 2, 3, 4};
        const BYTE recB[4] = {5, 6, 7, 8};
        const BYTE recC[6] = {9, 10, 11, 12, 13, 14};
        ht.Push(recA, 4);
        ht.Push(recB, 4);
        ht.TestRect(node, 98.0f, 98.0f, 110.0f, 110.0f, 500.0f, true);
        ht.Pop(4, 0); // Commits [recA, recB] (8 bytes) at Z=500.
        CHECK(hitSize == 8 && buf[0] == 1 && buf[4] == 5 && buf[7] == 8);
        ht.Pop(4, 0);
        CHECK(hitSize == 8 && buf[4] == 5);

        // Farther hit (Z=800 > bestZ=500) must NOT overwrite the closer hit.
        ht.Push(recC, 6);
        ht.TestRect(node, 99.0f, 99.0f, 105.0f, 105.0f, 800.0f, true);
        ht.Pop(6, 0);
        CHECK(hitSize == 8 && buf[0] == 1 && buf[4] == 5);

        // Closer 3D triangle (Z=100 < 500) with oversized 10-byte stack (> 8-byte capacity)
        // must be rejected completely: prior [recA, recB] (8 bytes) and bestZ=500 preserved!
        ht.Push(recA, 4);
        ht.Push(recC, 6);
        ht.TestTriangle3D(node, {-50.0f, -50.0f, 100.0f}, {50.0f, -50.0f, 100.0f},
                          {0.0f, 50.0f, 100.0f});
        ht.Pop(6, 1); // Even bForce=1 must NOT truncate an oversized stack!
        CHECK(hitSize == 8 && buf[0] == 1 && buf[4] == 5 && buf[7] == 8);
        CHECK(ht.bestZ == 500.0f);
        CHECK(buf[8] == 0xAA && buf[9] == 0xAA && buf[10] == 0xAA && buf[11] == 0xAA);

        // Subsequent valid hit at Z=400 (< preserved bestZ=500) succeeds cleanly.
        ht.TestRect(node, 99.0f, 99.0f, 105.0f, 105.0f, 400.0f, true);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 1 && buf[3] == 4);
        CHECK(ht.stack.empty());
        ht.Reset();
        CHECK(!ht.active && ht.hitData == nullptr && ht.hitSize == nullptr);
    }

    // 5. HitTester H2: 3D vertical orientation with nonzero frame.XB/YB (no Y mirror!).
    {
        FSceneNode node{};
        node.XB = 40;
        node.YB = 30;
        node.X = 200;
        node.Y = 200;
        node.FX2 = 100.0f;
        node.FY2 = 100.0f;
        node.Proj.Z = 100.0f;
        // Center of viewport is (140, 130). In UE1 camera space +Y is down:
        // Upper-half triangle has Y in [-60, -20] -> sy in [70, 110].
        // Mirrored lower-half position is sy in [150, 190].
        const FVector up0{-20.0f, -60.0f, 100.0f};
        const FVector up1{20.0f, -60.0f, 100.0f};
        const FVector up2{0.0f, -20.0f, 100.0f};
        const BYTE recUp[4] = {0x11, 0x22, 0x33, 0x44};

        HitTester ht;
        BYTE buf[8]{};
        INT hitSize = 0;
        // Click inside upper-half triangle at (138, 82) -> MUST hit.
        ht.Begin(buf, &hitSize, 8, 138, 82, 4, 4);
        ht.Push(recUp, 4);
        ht.TestTriangle3D(node, up0, up1, up2);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0x11);

        // Click at vertically mirrored lower-half position (138, 174) -> MUST miss.
        ht.Begin(buf, &hitSize, 8, 138, 174, 4, 4);
        ht.Push(recUp, 4);
        ht.TestTriangle3D(node, up0, up1, up2);
        ht.Pop(4, 0);
        CHECK(hitSize == 0);

        // Degenerate collinear 3D triangle -> MUST miss (Claude #4).
        ht.Begin(buf, &hitSize, 8, 138, 82, 4, 4);
        ht.Push(recUp, 4);
        ht.TestTriangle3D(node, {-20.0f, -48.0f, 100.0f}, {0.0f, -48.0f, 100.0f},
                          {20.0f, -48.0f, 100.0f});
        ht.Pop(4, 0);
        CHECK(hitSize == 0);
    }

    // 6. HitTester M1: corner-overlap triangle uses exact clipped overlap depth, not center extrapolation.
    {
        FSceneNode node{};
        node.XB = 0;
        node.YB = 0;
        node.X = 400;
        node.Y = 400;
        node.FX2 = 200.0f;
        node.FY2 = 200.0f;
        node.Proj.Z = 200.0f;

        const BYTE recBg[4] = {0xAA, 0, 0, 1};
        const BYTE recFg[4] = {0xBB, 0, 0, 2};
        HitTester ht;
        BYTE buf[8]{};
        INT hitSize = 0;
        // Hit box [200, 206] x [200, 206], center (203, 203).
        ht.Begin(buf, &hitSize, 8, 200, 200, 6, 6);

        // Background covering entire hit box at Z = 70.
        ht.Push(recBg, 4);
        ht.TestRect(node, 190.0f, 190.0f, 220.0f, 220.0f, 70.0f, true);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0xAA);

        // Corner triangle projected to (200,200)@Z=60, (204,200)@Z=80, (200,204)@Z=80.
        // Center (203,203) is OUTSIDE the triangle where linear extrapolation gives Z=96 (>70),
        // but inside the overlap corner (200,200) its depth is 60 (<70) so it MUST win!
        ht.Push(recFg, 4);
        ht.TestTriangle3D(node, {0.0f, 0.0f, 60.0f}, {1.6f, 0.0f, 80.0f}, {0.0f, 1.6f, 80.0f});
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0xBB);
        CHECK(std::fabs(ht.bestZ - 60.0f) < 1e-2f);
    }

    // 7. HitTester M2: far plane, NearClip plane, and viewport scissor rejection.
    {
        FSceneNode node{};
        node.XB = 50;
        node.YB = 50;
        node.X = 100;
        node.Y = 100;
        node.FX2 = 50.0f;
        node.FY2 = 50.0f;
        node.Proj.Z = 100.0f;
        const BYTE rec[4] = {0x55, 0x66, 0x77, 0x88};

        HitTester ht;
        BYTE buf[8]{};
        INT hitSize = 0;

        // Far plane (> 131072) rejected.
        ht.Begin(buf, &hitSize, 8, 98, 98, 4, 4);
        ht.Push(rec, 4);
        ht.TestTriangle3D(node, {-100000.0f, -100000.0f, 200000.0f},
                          {100000.0f, -100000.0f, 200000.0f}, {0.0f, 100000.0f, 200000.0f});
        ht.Pop(4, 0);
        CHECK(hitSize == 0);

        // NearClip plane: dot(p, (0,0,1)) - 150 >= 0 rejects Z=100, accepts Z=200.
        node.NearClip = {0.0f, 0.0f, 1.0f, 150.0f};
        ht.Begin(buf, &hitSize, 8, 98, 98, 4, 4);
        ht.Push(rec, 4);
        ht.TestTriangle3D(node, {-50.0f, -50.0f, 100.0f}, {50.0f, -50.0f, 100.0f},
                          {0.0f, 50.0f, 100.0f});
        ht.Pop(4, 0);
        CHECK(hitSize == 0);

        ht.Begin(buf, &hitSize, 8, 98, 98, 4, 4);
        ht.Push(rec, 4);
        ht.TestTriangle3D(node, {-100.0f, -100.0f, 200.0f}, {100.0f, -100.0f, 200.0f},
                          {0.0f, 100.0f, 200.0f});
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0x55);

        // Viewport scissor: hit box [10, 20] is outside viewport [50, 150] -> all primitives miss!
        node.NearClip = {0.0f, 0.0f, 0.0f, 0.0f};
        ht.Begin(buf, &hitSize, 8, 10, 10, 10, 10);
        ht.Push(rec, 4);
        ht.TestRect(node, 0.0f, 0.0f, 200.0f, 200.0f, 10.0f, true);
        ht.TestSegment(node, 0.0f, 15.0f, 200.0f, 15.0f, 10.0f, 10.0f, true);
        ht.TestTriangle3D(node, {-500.0f, -500.0f, 100.0f}, {500.0f, -500.0f, 100.0f},
                          {0.0f, 500.0f, 100.0f});
        ht.Pop(4, 0);
        CHECK(hitSize == 0);
    }

    // 8. HitTester M3: depth-cued 2D line perspective NDC depth interpolation.
    {
        FSceneNode node{};
        node.XB = 0;
        node.YB = 0;
        node.X = 200;
        node.Y = 200;
        const BYTE recBg[4] = {0x01, 0, 0, 0};
        const BYTE recLine[4] = {0x02, 0, 0, 0};

        HitTester ht;
        BYTE buf[8]{};
        INT hitSize = 0;
        // Hit pixel [50, 51] x [10, 11].
        ht.Begin(buf, &hitSize, 8, 50, 10, 1, 1);
        // Existing hit at Z=10.
        ht.Push(recBg, 4);
        ht.TestRect(node, 40.0f, 0.0f, 60.0f, 20.0f, 10.0f, true);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0x01);

        // Depth-cued line from (0,10.5, Z=1.0) to (100,10.5, Z=1000.0):
        // At midpoint t~0.5, linear Z would be ~500 (>10, would lose!),
        // but NDC-interpolated depth is ~2.0 (<10, MUST win!).
        ht.Push(recLine, 4);
        ht.TestSegment(node, 0.0f, 10.5f, 100.0f, 10.5f, 1.0f, 1000.0f, true);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0x02);
        CHECK(ht.bestZ > 1.5f && ht.bestZ < 2.5f);

        // A vertical line at x=10.5 hits [10,11] and misses adjacent [9,10] and [11,12].
        ht.Begin(buf, &hitSize, 8, 10, 10, 1, 1);
        ht.Push(recLine, 4);
        ht.TestSegment(node, 10.5f, 0.0f, 10.5f, 20.0f, 10.0f, 10.0f, false);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0x02);

        ht.Begin(buf, &hitSize, 8, 9, 10, 1, 1);
        ht.Push(recLine, 4);
        ht.TestSegment(node, 10.5f, 0.0f, 10.5f, 20.0f, 10.0f, 10.0f, false);
        ht.Pop(4, 0);
        CHECK(hitSize == 0);

        ht.Begin(buf, &hitSize, 8, 11, 10, 1, 1);
        ht.Push(recLine, 4);
        ht.TestSegment(node, 10.5f, 0.0f, 10.5f, 20.0f, 10.0f, 10.0f, false);
        ht.Pop(4, 0);
        CHECK(hitSize == 0);
    }

    // 9. HitTester M4: ClearZ commits pending hit, resets depth, and preserves stack.
    {
        FSceneNode node{};
        node.XB = 0;
        node.YB = 0;
        node.X = 200;
        node.Y = 200;
        const BYTE recA[4] = {0xA1, 0xA2, 0xA3, 0xA4};
        const BYTE recB[4] = {0xB1, 0xB2, 0xB3, 0xB4};

        HitTester ht;
        BYTE buf[8]{};
        INT hitSize = 0;
        ht.Begin(buf, &hitSize, 8, 10, 10, 4, 4);
        ht.Push(recA, 4);
        ht.TestRect(node, 8.0f, 8.0f, 20.0f, 20.0f, 100.0f, true);
        // ClearZ before Pop commits recA and clears depth so farther Z=500 overlay can win!
        ht.ClearZ();
        CHECK(hitSize == 4 && buf[0] == 0xA1);
        CHECK(std::isinf(ht.bestZ) && std::isinf(ht.pendingZ) && !ht.hitDetected);
        CHECK(ht.stack.size() == 4u);

        ht.Push(recB, 4);
        ht.TestRect(node, 8.0f, 8.0f, 20.0f, 20.0f, 500.0f, true);
        ht.Pop(4, 0);
        CHECK(hitSize == 8 && buf[0] == 0xA1 && buf[4] == 0xB1);
        ht.Pop(4, 0);
        CHECK(hitSize == 8 && buf[4] == 0xB1);
    }

    // 10. HitTester L1 & L2: rejected >1MiB push balanced by pop + positive-area rect overlap.
    {
        FSceneNode node{};
        node.XB = 0;
        node.YB = 0;
        node.X = 200;
        node.Y = 200;
        const BYTE recParent[4] = {0xC1, 0xC2, 0xC3, 0xC4};
        const BYTE recChild[4] = {0xD1, 0xD2, 0xD3, 0xD4};

        HitTester ht;
        BYTE buf[8]{};
        INT hitSize = 0;
        ht.Begin(buf, &hitSize, 8, 10, 10, 4, 4);
        ht.Push(recParent, 4);
        // Exceed 1 MiB stack cap -> rejectedDepth becomes 1; parent stack stays intact.
        ht.Push(recChild, 2 * 1024 * 1024);
        CHECK(ht.rejectedDepth == 1u && ht.stack.size() == 4u);
        ht.Push(recChild, 4); // Nested push while rejected -> rejectedDepth == 2.
        CHECK(ht.rejectedDepth == 2u && ht.stack.size() == 4u);
        ht.TestRect(node, 0.0f, 0.0f, 50.0f, 50.0f, 5.0f, false);
        ht.Pop(4, 1); // Pop nested -> rejectedDepth == 1, no commit, parent untouched!
        CHECK(ht.rejectedDepth == 1u && hitSize == 0 && ht.stack.size() == 4u);
        ht.Pop(2 * 1024 * 1024, 1); // Pop oversized -> rejectedDepth == 0, parent untouched!
        CHECK(ht.rejectedDepth == 0u && hitSize == 0 && ht.stack.size() == 4u);

        // L2: zero-width, zero-height, and edge-touching-only rects must NOT hit [10,14]x[10,14].
        ht.TestRect(node, 12.0f, 10.0f, 12.0f, 14.0f, 10.0f, true); // zero width
        ht.TestRect(node, 10.0f, 12.0f, 14.0f, 12.0f, 10.0f, true); // zero height
        ht.TestRect(node, 6.0f, 10.0f, 10.0f, 14.0f, 10.0f, true);  // right edge == minX
        ht.TestRect(node, 14.0f, 10.0f, 18.0f, 14.0f, 10.0f, true); // left edge == maxX
        ht.TestRect(node, 10.0f, 6.0f, 14.0f, 10.0f, 10.0f, true);  // bottom edge == minY
        ht.TestRect(node, 10.0f, 14.0f, 14.0f, 18.0f, 10.0f, true); // top edge == maxY
        CHECK(!ht.hitDetected);

        // Positive-area overlap hits and commits parent record cleanly!
        ht.TestRect(node, 13.5f, 13.5f, 18.0f, 18.0f, 10.0f, true);
        ht.Pop(4, 0);
        CHECK(hitSize == 4 && buf[0] == 0xC1 && buf[3] == 0xC4);
        CHECK(ht.stack.empty());
    }
}

void TestFullscreenRefreshRoundTrip() {
    using namespace urgl_win32;
    const DisplayModeInfo modes[] = {
        {640, 480, 32, 60},    {640, 480, 32, 75},    {2560, 1440, 32, 60},
        {2560, 1440, 32, 120}, {2560, 1440, 32, 144}, {2560, 1440, 32, 165},
    };
    const auto low = SelectClosestDisplayMode(modes, std::size(modes), 640, 480, 32,
                                              PreferredRefreshHz(165, 165));
    CHECK(low.refreshHz == 75);
    const auto native = SelectClosestDisplayMode(modes, std::size(modes), 2560, 1440, 32,
                                                 PreferredRefreshHz(165, low.refreshHz));
    CHECK(native.refreshHz == 165);
    CHECK(PreferredRefreshHz(165, 75, 120) == 120);
    CHECK(PreferredRefreshHz(165, 75, 0) == 0);
    CHECK(PreferredRefreshHz(0, 75) == 75);
    CHECK(PreferredRefreshHz(1, 75) == 75);
}

void TestViewportRollback() {
    urgl_win32::ViewportRollback previous{1280, 720, true, true, 1};
    int width = 1920, height = 1080, saved = 0;
    bool fullscreen = false;
    int calls = 0;
    const auto resize = [&](bool full, int x, int y, int save) {
        ++calls;
        width = x;
        height = y;
        fullscreen = full;
        saved = save;
        return true;
    };
    // A failed ResizeViewport needs no second resize. A later context failure does.
    bool device = true; // what the driver remembers for the next failure
    CHECK(previous.Restore(true, resize, device));
    CHECK(calls == 0 && device);
    previous.resized = true;
    CHECK(previous.Restore(true, resize, device));
    CHECK(width == 1280 && height == 720 && fullscreen && saved == 1);
    CHECK(calls == 1 && device);

    CHECK(!previous.Restore(false, [](bool, int, int, int) { return false; }, device));
    CHECK(device);
    CHECK(previous.Restore(false, resize, device));
    CHECK(!fullscreen && saved == 0 && !device);
    previous.hasMode = false;
    CHECK(previous.Restore(true, resize, device));
    CHECK(!fullscreen && saved == 0);
    previous.hasMode = true;
    previous.fullscreen = false;
    previous.saveSize = 0;
    CHECK(previous.Restore(true, resize, device));
    CHECK(!fullscreen && saved == 0 && calls == 4);
    previous.width = 0;
    CHECK(previous.Restore(true, resize, device));
    CHECK(calls == 4);
}

void TestOpenGLFlags() {
    int isOpenGL = 0, isPixomatic = 1; // as another driver left them
    {
        urgl_win32::OpenGLFlags flags(&isOpenGL, &isPixomatic);
        CHECK(isOpenGL == 1 && isPixomatic == 0);
    }
    CHECK(isOpenGL == 0 && isPixomatic == 1); // SetRes failed
    {
        urgl_win32::OpenGLFlags flags(&isOpenGL, &isPixomatic);
        flags.Keep();
    }
    CHECK(isOpenGL == 1 && isPixomatic == 0);
    int* const missing = nullptr; // GIsPixomatic is optional
    {
        urgl_win32::OpenGLFlags flags(&isOpenGL, missing);
        CHECK(isOpenGL == 1);
    }
    CHECK(isOpenGL == 1);
}

void TestDisplayModeFallback() {
    bool allowPosition = true, allowRefresh = true;
    std::string tries;
    const auto change = [&](bool position, bool refresh) {
        tries += position ? (refresh ? "PR " : "P ") : (refresh ? "R " : "- ");
        return (position && !allowPosition) || (refresh && !allowRefresh) ? -2L : 0L;
    };
    const auto run = [&](bool hasRefresh, bool exact) {
        tries.clear();
        return urgl_win32::ChangeDisplayMode(hasRefresh, exact, change);
    };
    CHECK(run(true, false) == 0 && tries == "PR ");
    CHECK(run(false, false) == 0 && tries == "P ");
    // A display that refuses a position still gets the chosen refresh rate.
    allowPosition = false;
    CHECK(run(true, false) == 0 && tries == "PR R ");
    CHECK(run(false, false) == 0 && tries == "P - ");
    allowRefresh = false;
    CHECK(run(true, false) == 0 && tries == "PR R P - ");
    allowPosition = true;
    CHECK(run(true, false) == 0 && tries == "PR R P ");
    // Going back to an earlier mode takes its exact rate or fails.
    CHECK(run(true, true) == -2 && tries == "PR R ");
}

void TestLockContextRecovery() {
    using Recovery = urgl_win32::ContextRecovery;
    Recovery recovery;
    Recovery::Clock::time_point now{};
    bool hasMode = false, context = false, caps = false;
    int attempts = 0;
    bool canCreate = false;
    const auto lock = [&] {
        return recovery.TryLock(hasMode, context, now, [&] {
            ++attempts;
            // Binding and rebinding failed. Only a replacement context can work.
            context = canCreate;
            return context;
        }, [&](bool ready) { caps = ready; });
    };
    CHECK(!lock() && attempts == 0);
    hasMode = context = caps = true;
    CHECK(!lock() && !context && !caps);
    canCreate = true;
    CHECK(lock() && context && caps && attempts == 2);

    canCreate = false;
    CHECK(!lock() && !caps);
    CHECK(!lock() && attempts == 4);
    now += std::chrono::milliseconds(999);
    CHECK(!lock() && attempts == 4);
    now += std::chrono::milliseconds(1);
    CHECK(!lock() && attempts == 5);
    CHECK(!lock() && attempts == 5);
    canCreate = true;
    now += std::chrono::seconds(1);
    CHECK(lock() && caps && attempts == 6);

    // A failed SetRes can also leave an established mode without a context.
    context = caps = false;
    CHECK(lock() && caps && attempts == 7);
    hasMode = context = caps = false;
    CHECK(!lock() && attempts == 7);
}

void TestDesktopSizeSelection() {
    using namespace urgl_win32;
    const DisplayModeInfo active{1280, 720}, saved{1920, 1080}, metrics{800, 600};
    // After a failed switch, another owner may still control the active display.
    const auto fallback = SelectDesktopMode(active, saved, metrics, {});
    CHECK(fallback.width == 1280 && fallback.height == 720);
    // A request for desktop resolution should ignore our own temporary mode.
    const auto desktop = SelectDesktopMode(active, saved, metrics, active);
    CHECK(desktop.width == 1920 && desktop.height == 1080);
    const auto changed = SelectDesktopMode({2560, 1440}, saved, metrics, active);
    CHECK(changed.width == 2560 && changed.height == 1440);
    CHECK(SelectDesktopMode(active, {}, metrics, active).width == 1280);
    CHECK(SelectDesktopMode({1280, 0}, saved, metrics, {}).width == 1920);
    CHECK(SelectDesktopMode({}, {}, metrics, {}).width == 800);
}

void TestMissingExportDiagnostic() {
    char output[256]{};
    std::FILE* errors = fmemopen(output, sizeof(output), "w");
    CHECK(errors != nullptr);
    if (!errors) return;
    urgl_win32::ReportMissingExport("MissingSymbol", [](const char*) {}, errors);
    std::fclose(errors);
    CHECK(std::strstr(output, "UrGLDrv: missing engine export: MissingSymbol") != nullptr);
}

void TestWrongGameMessage() {
    static std::string said;
    urgl_win32::ReportWrongGame("UT99 v469f (64-bit)", [](const char* line) { said = line; });
    CHECK(said.find("made for UT99 v469f (64-bit) and does not fit") != std::string::npos);
    CHECK(said.back() == '.'); // not cut off
}

void TestDeviceDeletion() {
    struct Device {
        bool live = true;
        int releases = 0;
    };
    const auto cleanup = [](Device* device) {
        if (device->live) ++device->releases;
        device->live = false;
    };
    const auto destroy = [](Device* device, unsigned flags) -> void* {
        CHECK(!device->live && device->releases == 1);
        CHECK(flags == 1);
        return device;
    };
    Device failedInit, afterExit;
    CHECK(urgl_win32::DeleteRenderDevice(&failedInit, 1, cleanup, destroy) == &failedInit);
    cleanup(&afterExit);
    CHECK(urgl_win32::DeleteRenderDevice(&afterExit, 1, cleanup, destroy) == &afterExit);
}

void TestWin32ModeSelectionAndBlitParity() {
    // Legion Go 16:10 enumerated modes: default UT99 1024x768 is absent and must snap cleanly
    // instead of failing fullscreen startup.
    const urgl_win32::DisplayModeInfo modes[] = {
        {640, 480, 16, 60},
        {640, 480, 32, 60},
        {960, 540, 32, 60},
        {960, 600, 32, 60},
        {960, 600, 32, 144},
        {1280, 720, 32, 60},
        {1280, 800, 32, 60},
        {1920, 1080, 32, 60},
        {1920, 1200, 32, 60},
        {1920, 1200, 32, 144},
    };
    const auto snapped = urgl_win32::SelectClosestDisplayMode(
        modes, sizeof(modes) / sizeof(modes[0]), 1024, 768, 32, 60);
    CHECK(snapped.found && !snapped.exactSize && snapped.width == 960 && snapped.height == 600 &&
          snapped.refreshHz == 60);

    const auto exact = urgl_win32::SelectClosestDisplayMode(
        modes, sizeof(modes) / sizeof(modes[0]), 1920, 1200, 32, 144);
    CHECK(exact.found && exact.exactSize && exact.width == 1920 && exact.height == 1200 &&
          exact.refreshHz == 144);

    // 16bpp request upgrades to 32bpp so modern Windows does not reject legacy v436 defaults.
    const auto upgraded = urgl_win32::SelectClosestDisplayMode(
        modes, sizeof(modes) / sizeof(modes[0]), 640, 480, 16, 60);
    CHECK(upgraded.found && upgraded.bpp == 32 && upgraded.width == 640 && upgraded.height == 480);

    // Empty or invalid inputs never produce a mode.
    CHECK(!urgl_win32::SelectClosestDisplayMode(nullptr, 0, 1024, 768, 32, 60).found);
    CHECK(!urgl_win32::SelectClosestDisplayMode(modes, sizeof(modes) / sizeof(modes[0]), 0, 768, 32,
                                                60)
               .found);

    // Stock OpenGLDrv sets stencil=0; UT99 (requireStencil=false) must accept it while UT2004
    // (requireStencil=true) still enforces 8-bit stencil.
    urgl_win32::PixelFormatSummary stockGl{};
    stockGl.drawToWindow = true;
    stockGl.supportOpenGL = true;
    stockGl.doubleBuffer = true;
    stockGl.rgba = true;
    stockGl.colorBits = 32;
    stockGl.depthBits = 24;
    stockGl.stencilBits = 0;
    CHECK(urgl_win32::IsUsablePixelFormatSummary(stockGl, false));
    CHECK(!urgl_win32::IsUsablePixelFormatSummary(stockGl, true));
    stockGl.stencilBits = 8;
    CHECK(urgl_win32::IsUsablePixelFormatSummary(stockGl, true));
    stockGl.doubleBuffer = false;
    CHECK(!urgl_win32::IsUsablePixelFormatSummary(stockGl, false));

    // Fullscreen BLIT flags must never set BLIT_HardwarePaint (triggers re-entrant WM_PAINT).
    const DWORD fullFlags = urgl_win32::MakeUt99BlitFlags(
        true, BLIT_Fullscreen, BLIT_OpenGL, BLIT_HardwarePaint);
    const DWORD winFlags = urgl_win32::MakeUt99BlitFlags(
        false, BLIT_Fullscreen, BLIT_OpenGL, BLIT_HardwarePaint);
    CHECK(fullFlags == (BLIT_Fullscreen | BLIT_OpenGL));
    CHECK((fullFlags & BLIT_HardwarePaint) == 0);
    CHECK(winFlags == (BLIT_HardwarePaint | BLIT_OpenGL));
    CHECK((winFlags & BLIT_Fullscreen) == 0);
}

} // namespace

int main() {
    TestAbiInvariants();
    TestPolyFlags();
    TestBackendUe1Extensions();
    TestBatch2Helpers();
    TestFullscreenRefreshRoundTrip();
    TestViewportRollback();
    TestOpenGLFlags();
    TestDisplayModeFallback();
    TestLockContextRecovery();
    TestDesktopSizeSelection();
    TestMissingExportDiagnostic();
    TestWrongGameMessage();
    TestDeviceDeletion();
    TestWin32ModeSelectionAndBlitParity();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
