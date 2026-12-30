// Platform-independent draw/material/light types for the UrGLDrv OpenGL 4.3 backend.
#pragma once

#include <cstddef>
#include <cstdint>

#include "gl_loader.h"

namespace urgl {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Vec4 {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
};

struct Color4f {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;

    static constexpr Color4f FromBGRA(std::uint32_t bgra) {
        return {
            static_cast<float>((bgra >> 16) & 0xffu) / 255.0f,
            static_cast<float>((bgra >> 8) & 0xffu) / 255.0f,
            static_cast<float>(bgra & 0xffu) / 255.0f,
            static_cast<float>((bgra >> 24) & 0xffu) / 255.0f,
        };
    }

    constexpr std::uint32_t ToBGRA() const {
        const auto ch = [](float v) -> std::uint32_t {
            if (!(v > 0.0f)) return 0u;
            if (v >= 1.0f) return 255u;
            return static_cast<std::uint32_t>(v * 255.0f + 0.5f);
        };
        return ch(b) | (ch(g) << 8) | (ch(r) << 16) | (ch(a) << 24);
    }
};

// Stored row-major to match UE2 FMatrix::Planes[4] (row-vector v * M convention).
// Uploading with GL_FALSE transposes into GLSL column-major form so M_gl * v == (v * M_ue).
struct Mat4 {
    float m[16]{};

    static constexpr Mat4 Identity() {
        Mat4 out{};
        out.m[0] = 1.0f;
        out.m[5] = 1.0f;
        out.m[10] = 1.0f;
        out.m[15] = 1.0f;
        return out;
    }

    static constexpr Mat4 Multiply(const Mat4& a, const Mat4& b) {
        Mat4 out{};
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k) sum += a.m[r * 4 + k] * b.m[k * 4 + c];
                out.m[r * 4 + c] = sum;
            }
        }
        return out;
    }
};

enum class CullMode : std::int32_t {
    CW = 0,
    CCW = 1,
    None = 2,
};

enum class TransformType : std::int32_t {
    LocalToWorld = 0,
    WorldToCamera = 1,
    CameraToScreen = 2,
};

enum class PrimitiveType : std::int32_t {
    TriangleList = 0,
    TriangleStrip = 1,
    TriangleFan = 2,
    PointList = 3,
    LineList = 4,
};

// Verified against OpenGLDrv.so CommitStreams .rodata table [16, 12, 8, 4, 4].
// Color is BGRA (static UE2 streams & UT99); ColorRGBA is RGBA (UT2004 dynamic streams
// where Engine swaps R/B because GIsOpenGL = 1).
enum class VertexAttribType : std::uint8_t {
    Float4 = 0,
    Float3 = 1,
    Float2 = 2,
    Float1 = 3,
    Color = 4,
    ColorRGBA = 5,
};

enum class VertexAttribFunc : std::uint8_t {
    Position = 0,
    Normal = 1,
    Diffuse = 2,
    Specular = 3,
    TexCoord0 = 4,
    TexCoord1 = 5,
    TexCoord2 = 6,
    TexCoord3 = 7,
    TexCoord4 = 8,
    TexCoord5 = 9,
    TexCoord6 = 10,
    TexCoord7 = 11,
};

constexpr std::size_t kMaxVertexStreams = 16;
constexpr std::size_t kMaxVertexAttribs = 12;

struct VertexAttribDesc {
    std::uint8_t func = 0;
    std::uint8_t type = 0;
    std::uint16_t offset = 0;
};

struct StreamBinding {
    std::uint64_t cacheId = 0;
    GLuint vbo = 0;
    std::int32_t stride = 0;
    std::int32_t baseOffset = 0;
    std::uint32_t attribCount = 0;
    VertexAttribDesc attribs[kMaxVertexAttribs]{};
};

struct StreamLayout {
    std::uint32_t streamCount = 0;
    StreamBinding streams[kMaxVertexStreams]{};
};

enum class TexFormat : std::int32_t {
    P8 = 0,
    RGBA7 = 1,
    RGB16 = 2,
    DXT1 = 3,
    RGB8 = 4,
    RGBA8 = 5,
    NODATA = 6,
    DXT3 = 7,
    DXT5 = 8,
    L8 = 9,
    G16 = 10,
    RRRGGGBBB = 11,
    BC4 = 12,
    BC5 = 13,
    BC7 = 14,
    RG8 = 15,
};

enum class TexClamp : std::int32_t {
    Wrap = 0,
    Clamp = 1,
};

// Samplers 0..3 encode U/V clamp independently of the shared texture image.
constexpr std::uint8_t kUseTextureSampler = 0xff;
constexpr std::uint8_t TextureSamplerIndex(TexClamp u, TexClamp v) {
    return static_cast<std::uint8_t>((u == TexClamp::Clamp ? 2u : 0u) |
                                     (v == TexClamp::Clamp ? 1u : 0u));
}

constexpr std::size_t kMaxCubemapFaces = 6;
constexpr std::size_t kMaxTexMips = 16;

struct MipData {
    const void* data = nullptr;
    std::size_t size = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
};

struct TextureUploadDesc {
    std::uint64_t cacheId = 0;
    std::int32_t revision = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t numMips = 0;
    TexFormat format = TexFormat::RGBA8;
    bool isCubemap = false;
    TexClamp uClamp = TexClamp::Wrap;
    TexClamp vClamp = TexClamp::Wrap;
    MipData mips[kMaxCubemapFaces][kMaxTexMips]{};
    bool rectsUpdated = false; // Commit a new revision after UpdateTextureRect calls.
};

constexpr std::size_t kMaxLights = 8;

struct LightDesc {
    bool enabled = false;
    bool directional = false;
    bool quadratic = false; // the fade grows with the square of the distance
    Vec3 position{};
    Vec3 direction{0.0f, 0.0f, -1.0f};
    Vec3 color{};
    // Fade at distance d, as in fixed-function GL: 1 / (fadeConstant + fadeSlope * d), with d * d
    // for a quadratic light.
    float fadeConstant = 1.0f;
    float fadeSlope = 0.0f;
    float spotCosCutoff = 0.0f;
};

// Bounding sphere of the mesh being lit, as the engine passes it. A radius of -1 means none.
struct LitSphere {
    Vec3 center{};
    float radius = -1.0f;
};

constexpr std::size_t kMaxTexStages = 6;

// Fragment texture units; all fit in the 16 that GL 4.3 guarantees.
// 2D stages use 0..5 and cubemap stages use kCubeTexUnitBase..13.
constexpr std::uint32_t kDetailTexUnit = 6;
constexpr std::uint32_t kLightmapTexUnit = 7;
constexpr std::uint32_t kCubeTexUnitBase = 8;
constexpr std::uint32_t kNormalMapTexUnit = 14;
constexpr std::uint32_t kSoftDepthTexUnit = kNormalMapTexUnit; // borrowed by URGL_SOFT (stock-based)
constexpr std::uint32_t kPbrOrmTexUnit = 15;
constexpr std::uint32_t kTexUnitCount = 16;

struct TexStageDesc {
    std::uint64_t texCacheId = 0;
    bool isCubemap = false;
    bool isValid = false;
    bool hasConstColor = false;
    std::uint8_t samplerOverride = kUseTextureSampler;
    Color4f constColor{1.0f, 1.0f, 1.0f, 1.0f};
    std::int32_t coordSource = 0; // 0..7 UV0..7, 8..15 generated cam/world coords
    bool projected = false;
    std::uint8_t texCoordCount = 2;
    Mat4 texMatrix = Mat4::Identity();
};

enum class MaterialMode : std::uint8_t {
    Simple = 0,
    Shader = 1,
    Combiner = 2,
    LightingOnly = 3,
    Terrain = 4,
    Projector = 5,
    Particle = 6,
};

enum class BlendMode : std::uint8_t {
    Overwrite = 0,
    Modulate = 1,
    AlphaBlend = 2,
    AlphaModulate = 3,
    Translucent = 4,
    Darken = 5,
    Brighten = 6,
    Invisible = 7,
    Premultiplied = 8,
    Additive = 9,
};

enum class CombineOp : std::uint8_t {
    UseMat1 = 0,
    UseMat2 = 1,
    Multiply = 2,
    Add = 3,
    Subtract = 4,
    AlphaBlendWithMask = 5,
    AddWithMaskMod = 6,
    UseMask = 7,
};

enum class AlphaOp : std::uint8_t {
    UseMask = 0,
    Multiply = 1,
    Add = 2,
    UseAlphaMat1 = 3,
    UseAlphaMat2 = 4,
};

// Combiner expression trees, flattened into a short node list evaluated per fragment.
constexpr std::size_t kMaxCombineNodes = 8;
constexpr std::size_t kMaxExtraConstColors = 4;

// Operand references used by CombineNode args and the *ExprRef fields.
constexpr std::int32_t kExprUnused = -1;     // reads as (1,1,1,1)
constexpr std::int32_t kExprStageBase = 0;   // 0..5: sampled stages[]
constexpr std::int32_t kExprConstBase = 8;   // 8..11: extraConstColors[]
constexpr std::int32_t kExprVertexColor = 12;
constexpr std::int32_t kExprNodeBase = 16;   // 16..23: output of an earlier node

// How MaterialMode::Projector mixes the picture of the surface into the projected one.
enum ProjectorBaseBlend : std::uint8_t {
    kProjectorBaseNone = 0,
    kProjectorBaseModulate2X = 1, // 2 * surface * projected
    kProjectorBaseAlphaBlend = 2, // surface to projected, by the projected alpha
};

// How a combine step reads its inputs, on top of the mask flags. "Lit" inputs show the picture
// stock draws first; they get the light when MaterialDesc::combinerLightsFirst is on. "Invert"
// turns an input's alpha around before anything reads it.
enum CombineMark : std::uint8_t {
    kCombineLitArg1 = 1,
    kCombineLitArg2 = 2,
    kCombineLitMask = 4,
    kCombineInvertAlpha1 = 8,
    kCombineInvertAlpha2 = 16,
};

struct CombineNode {
    CombineOp op = CombineOp::UseMat1;
    AlphaOp alphaOp = AlphaOp::UseAlphaMat1;
    bool invertMask = false;
    bool modulate2X = false;
    bool modulate4X = false;
    std::uint8_t marks = 0; // CombineMark bits
    std::int32_t arg1 = kExprUnused;
    std::int32_t arg2 = kExprUnused;
    std::int32_t mask = kExprUnused;
};

struct MaterialDesc {
    MaterialMode mode = MaterialMode::Simple;
    BlendMode blendMode = BlendMode::Overwrite;
    bool zWrite = true;
    bool zTest = true;
    bool alphaTest = false;
    std::uint8_t alphaRef = 0;
    bool twoSided = false;
    bool wireframe = false;
    bool noSmooth = false; // GL_NEAREST sampling on stages 0..5 (UE1 PF_NoSmooth)
    bool hasMacro = false; // UE1 MacroTexture in stages[2] (multiplied 1x over diffuse)
    bool hasFogMap = false; // UE1 FogMap in stages[3]
    bool useVertexFog = false; // UE1 per-vertex fog in aSpecular
    bool alphaHud = false; // UE1 see-through tile with an opacity taken from its brightness
    bool detailUsesTexCoord = false; // sample uDetailTex from vStageUV[5].xy instead of diffuseUV*detailScale
    bool ue1BakedPbr = false; // UE1 CPU-lit surface/mesh with sidecar normal/ORM PBR
    bool unlit = false; // explicitly unlit surface (suppresses Ambient IBL)
    bool softParticle = false; // eligible for depth-faded soft particle shader (URGL_SOFT)
    // MaterialMode::Particle. Blended frames: stages 0 and 1 hold two frames of a sprite sheet and
    // the vertex alpha is the mix between them. Tint from global: the global color takes the place
    // of the vertex color (mesh particles).
    bool particleBlendFrames = false;
    bool particleTintFromGlobal = false;
    // MaterialMode::Projector. Stage 0 is the projected picture (combinerExprRef when that is a
    // combiner), stage 1 the gradient and stage 2 the mask of the surface it lands on; both fade by
    // their alpha. diffuseExprRef is the surface's own picture, mixed in by projectorBaseBlend
    // (ProjectorBaseBlend). Facing fade: also fade on faces turned away from the projector.
    std::uint8_t projectorBaseBlend = 0;
    bool projectorFacingFade = false;
    bool modulateLighting2X = true;
    bool useVertexColor = true;
    // UT2004: vertex colors are baked light. Without static lighting they do not count at all, and
    // under dynamic lights their alpha does not (GL lighting puts out alpha 1).
    bool vertexColorIsLight = false;
    bool ignoreVertexAlpha = false; // the opacity comes from the pictures alone
    bool exprUsesVertexColorRgb = false;
    bool exprUsesVertexColorAlpha = false;
    bool useConstantColor = false;
    bool hasColorMod = false;
    Color4f constantColor{1.0f, 1.0f, 1.0f, 1.0f};
    Color4f colorModTint{1.0f, 1.0f, 1.0f, 1.0f};
    CombineOp combineOp = CombineOp::UseMat1;
    AlphaOp alphaOp = AlphaOp::UseAlphaMat1;
    bool invertMask = false;
    bool modulate2X = false;
    bool modulate4X = false;
    std::uint8_t combineMarks = 0; // CombineMark bits
    // UT2004: a Combiner without a Shader around it lights only the picture it draws first. Walls
    // with a lightmap still light the mix.
    bool combinerLightsFirst = false;
    bool modulateSpecular2X = false;
    // UT2004 Shader with an Opacity: the masked self-illumination and the specular go over the
    // finished surface in draws of their own (that order), so OutputBlending does not touch them.
    // The glow covers mask * opacity of what is there; the specular does not fade at all. Both are
    // unlit, untinted, test depth without writing it, have no alpha test, and are two-sided only
    // if the Shader itself is.
    bool selfIllumPass = false;
    bool specularPass = false;
    bool overlayPassTwoSided = false;
    // Stock Modulate2X detail texture, tiled detailScale times over stage 0 UVs at every distance.
    // detailCoordStage >= 0 names the stage that holds the detail's own texture coordinates
    // instead (detailScale included); that stage carries no picture.
    // When detailUsesTexCoord is true (UT99), it fades out by 380 units of view depth and
    // detailScale/detailScaleV hold the detail/diffuse UV ratio for POM.
    // detailOnGlow: only the self-illumination of a Shader has the detail, not the surface.
    float detailScale = 8.0f;
    float detailScaleV = 0.0f;
    bool hasDetail = false;
    bool detailOnGlow = false;
    std::int32_t detailCoordStage = -1;
    int detailOctaves = 1; // 1..3 (UE1 multi-octave detail cascade; 1 keeps stock UT2004 behavior)
    std::uint64_t detailCacheId = 0;
    // Tangent-space normal map: a sidecar _N, or the detail slot when DetailScale == 1.0.
    bool hasNormalMap = false;
    std::uint8_t normalSamplerOverride = kUseTextureSampler;
    std::uint64_t normalMapCacheId = 0;
    // PBR shading requested. The ORM texture is optional (INI-only overrides have none);
    // ormChannels says which of its channels replace the scalars below (1 AO, 2 R, 4 M, 8 Height).
    bool hasPbrOrm = false;
    std::uint8_t ormSamplerOverride = kUseTextureSampler;
    std::uint64_t pbrOrmCacheId = 0;
    std::uint8_t ormChannels = 7;
    bool hasPbrRm = false; // true when _R/_M maps or INI roughness/metallic/specularScale are set
    float roughness = 0.55f;
    float metallic = 0.0f;
    float normalStrength = 1.0f;
    float specularScale = 1.0f;
    float pomScale = -1.0f; // < 0: use backend config POMScale
    bool bareSkinMatte = false;
    bool skinMaskInOrmAlpha = false;
    bool ormHasSkinMask = false; // true only when packed _ORM has real alpha channel (no _ORMH/_H/split)
    bool pbrReplaceCombiner = false;
    bool preserveSpecularOverlay = false; // ApplyOverlayMaterial UShader: keep Specular unattenuated by skin reflDamp
    bool emissiveOverride = false;
    float emissiveScale = 1.0f;
    Vec3 rimColor{};
    float rimStrength = 0.0f;
    float rimPower = 3.0f;
    bool eyeProfile = false;
    float eyeAmbientLift = -1.0f; // < 0: use eyeProfile ? 0.22f : 0.0f, otherwise 0..1
    bool hairProfile = false;
    float hairShift = 0.15f; // -1..1
    float sheen = 0.0f; // 0..2
    Vec3 sheenColor{1.0f, 1.0f, 1.0f}; // 0..2 per channel
    float sheenRoughness = 0.5f; // 0.05..1
    float clearcoat = 0.0f; // 0..1
    float clearcoatRoughness = 0.12f; // 0.045..1
    float alphaCutout = 0.0f; // > 0: discard fragments with lower alpha
    bool flipNormalY = false; // for OpenGL-style (+Y up) normal maps
    // [0] Diffuse/Mat1, [1] Opacity/Mat2, [2] Specular/Mask, [3] SpecMask,
    // [4] SelfIllum, [5] SelfIllumMask
    TexStageDesc stages[kMaxTexStages]{};

    // Nested combiners. A ref >= 0 replaces the fixed stage for that input. Expression
    // leaves then share free stages[], so legacySlotMask says which stages still keep
    // their fixed Shader meaning above.
    CombineNode combineNodes[kMaxCombineNodes]{};
    Color4f extraConstColors[kMaxExtraConstColors]{};
    std::int32_t numCombineNodes = 0;
    std::int32_t diffuseExprRef = kExprUnused;
    std::int32_t specularExprRef = kExprUnused;
    std::int32_t selfIllumExprRef = kExprUnused;
    std::int32_t combinerExprRef = kExprUnused;
    std::int32_t specMaskExpr = -1;
    std::int32_t selfIllumMaskExpr = -1;
    std::int32_t alphaExpr = -1; // Shader: its alpha stands in for that of the surface
    std::uint32_t legacySlotMask = (1u << kMaxTexStages) - 1u;
};

struct FogDesc {
    bool enabled = false;
    float start = 0.0f;
    float end = 1.0f;
    Color4f color{0.0f, 0.0f, 0.0f, 1.0f};
};

struct StencilDesc {
    std::int32_t compareFunc = 8; // CF_Always
    std::uint32_t ref = 0;
    std::uint32_t mask = 0xffffffffu;
    std::int32_t failOp = 1;  // SO_Keep
    std::int32_t zFailOp = 1; // SO_Keep
    std::int32_t passOp = 1;  // SO_Keep
    std::uint32_t writeMask = 0xffffffffu;
};

} // namespace urgl
