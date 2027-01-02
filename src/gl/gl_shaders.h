// GLSL 450 Core uber-shader compilation and cached uniform locations.
#pragma once

#include <cstddef>

#include "gl_loader.h"
#include "gl_types.h"

namespace urgl {

struct alignas(16) ViewFogUBO {
    Mat4 view{};
    Mat4 proj{};
    float camWorldPos[4]{};
    float fogParams[4]{}; // x = fogStart, y = fogEnd
    float fogColor[4]{};
    std::int32_t viewFlags[4]{}; // x = flipY, y = fogEnabled, z = clipPlaneEnabled, w = hdrScene (0=LDR, 1=HDR, 2=NeutralHDR)
    float clipPlane[4]{};        // camera-space clip plane: dot(camPos.xyz, xyz) - w >= 0
    float upDir[4]{0.0f, 0.0f, 1.0f, 0.35f}; // xyz = world up in lighting space, w = SSR max roughness
};
static_assert(offsetof(ViewFogUBO, upDir) == 208);
static_assert(sizeof(ViewFogUBO) == 224);

struct alignas(16) ObjectLightUBO {
    Mat4 model{};
    float ambientColor[4]{};
    float globalColor[4]{};
    std::int32_t lightFlags[4]{};  // x = useStatic, y = useDynamic, z = mod2X, w = hasLightmap
    // x = lightmapUVSlot, y = bicubicLightmaps, z = Float3 UV0, w = globalColor replaces colorModTint
    std::int32_t objectFlags[4]{};
    float lightPos[kMaxLights][4]{};   // xyz = position, w = constant part of the fade
    float lightDir[kMaxLights][4]{};   // xyz = direction, w = spotlight cosine cutoff
    float lightColor[kMaxLights][4]{}; // rgb = color, w = slope of the fade
    std::int32_t lightEnabled[2][4]{};
    std::int32_t lightDirectional[2][4]{}; // 1 = directional, 2 = quadratic fade
    float lightmapBounds[4]{0.0f, 0.0f, 1.0f, 1.0f}; // xy = minUV, zw = maxUV (atlas chart clamp)
};
static_assert(offsetof(ObjectLightUBO, objectFlags) == 112);
static_assert(offsetof(ObjectLightUBO, lightmapBounds) == 576);
static_assert(sizeof(ObjectLightUBO) == 592);

struct alignas(16) MaterialUBO {
    Mat4 texMatrix[kMaxTexStages]{};
    float texConstColor[kMaxTexStages][4]{};
    float constantColor[4]{};
    float colorModTint[4]{};
    float matParams[4]{}; // x = alphaRef, y = detailScale, z = alphaCutout, w = flipNormalY
    std::int32_t texCoordSource[2][4]{};
    std::int32_t texValid[2][4]{};
    std::int32_t texIsCube[2][4]{};
    // Pack projection flags and counts to keep subsequent std140 offsets stable.
    std::int32_t texProjected[4]{}; // x = stage mask, y = 4 bits per coordinate count
    std::int32_t exprRefs2[4]{-1, -1, -1, -1}; // specMaskExpr, selfIllumMaskExpr, alphaExpr
    std::int32_t texHasConst[2][4]{};
    std::int32_t matFlags0[4]{}; // x = mode, y = blendMode, z = alphaTest, w = useVertexColor
    std::int32_t matFlags1[4]{}; // x = useConstantColor, y = combineOp, z = alphaOp, w = invertMask
    std::int32_t matFlags2[4]{}; // x = mod2X, y = mod4X, w = modulateSpecular2X
    // x = hasDetail, y = hasNormalMap, z = PBR (8=on, 1/2/4=ORM, 16=height), w = bareSkinMatte
    std::int32_t matFlags3[4]{};
    float pbrParams[4]{}; // x = roughness, y = metallic, z = normalStrength, w = specularScale
    // x = op, y = alphaOp, z = flags (1 invertMask, 2 mod2x, 4 mod4x)
    std::int32_t combineOps[kMaxCombineNodes][4]{};
    std::int32_t combineArgs[kMaxCombineNodes][4]{}; // x = arg1, y = arg2, z = mask
    float extraConstColors[kMaxExtraConstColors][4]{};
    std::int32_t exprRefs[4]{};    // x = diffuse, y = specular, z = selfIllum, w = combiner
    // x = numCombineNodes, y = legacySlotMask, w = flags, z = color flags: 1/2 = an expression
    // already used the vertex color/alpha, 4 = ColorModifier, 8 = particle frames blend, 16 = global tint
    std::int32_t combineInfo[4]{};
    float fxParams[4]{};           // x = POM scale, y = detailScaleV (UT99 POM), z = skin wrap, w = IBL strength
    float fxParams2[4]{0.0f, 1.0f, 0.0f, 0.0f}; // x = softParticleDepth (0 = off), y = emissiveScale, zw = reserved
    float rimParams[4]{0.0f, 0.0f, 0.0f, 3.0f}; // xyz = rimColor * rimStrength, w = rimPower
    float charParams0[4]{0.0f, 0.12f, 0.0f, 0.15f}; // x = clearcoat (0..1), y = clearcoatRoughness (0.045..1), z = eyeAmbientLift (0..1), w = hairShift (-1..1)
    float charParams1[4]{0.0f, 0.0f, 0.0f, 0.5f};   // xyz = sheenColor * sheenStrength, w = sheenRoughness (0.05..1)
    std::int32_t charFlags[4]{0, 0, 0, 0};          // x = profileFlags (1 = EyeProfile, 2 = HairProfile), yzw = 0
};
static_assert(offsetof(MaterialUBO, exprRefs2) == 640);
static_assert(offsetof(MaterialUBO, matFlags3) == 736);
static_assert(offsetof(MaterialUBO, combineInfo) == 1104);
static_assert(offsetof(MaterialUBO, fxParams) == 1120);
static_assert(offsetof(MaterialUBO, fxParams2) == 1136);
static_assert(offsetof(MaterialUBO, rimParams) == 1152);
static_assert(offsetof(MaterialUBO, charParams0) == 1168);
static_assert(sizeof(MaterialUBO) == 76 * 16);

struct UberUniforms {
    GLint tex2D[kMaxTexStages]{};
    GLint texCube[kMaxTexStages]{};
    GLint lightmap = -1;
    GLint detail = -1;
    GLint normalMap = -1;
    GLint pbrOrm = -1;
};

class ShaderProgram {
public:
    using LogFn = void (*)(const char*);

    // Compiles and links a vertex + fragment pair. Returns 0 on failure.
    static GLuint BuildProgram(const GLApi& gl, const char* vsSource, const char* fsSource,
                               LogFn log);

    // mixing: also reads combineNodes and the *Expr fields of a material (NeedsMixing).
    bool Init(const GLApi& gl, LogFn log, bool pbr, bool soft, bool ssr, bool mixing);
    void Destroy(const GLApi& gl);
    void Reset();

    GLuint Handle() const { return program_; }
    const UberUniforms& Uniforms() const { return uniforms_; }

private:
    static GLuint CompileStage(const GLApi& gl, GLenum stage, const char* source, LogFn log);
    void CacheUniforms(const GLApi& gl);

    GLuint program_ = 0;
    UberUniforms uniforms_{};
};

#if defined(URGL_UT99_469)
// Exists only in shared code built for UT99 469, so a build that forgets the define does not link.
extern const float kUt99GammaOffset;
#endif

// Fullscreen-triangle post-process programs. Samplers use fixed bindings and parameters live
// at explicit locations:
//   composite: uParams[0] = (brightness, contrast, gamma, bloomIntensity). With URGL_UT99_469 the
//              curve is another one: contrast unused, gamma = 1 + GammaOffset. Neutral stays
//              (0.5, 0.5, 1).
//              uParams[1] = (toneMapMode, exposure, 0, 0)
//   bright:    uParams = (threshold, linearize, 0, 0)
//   blur:      uParams = (texelStep.x, texelStep.y, 0, 0)
//   gtao:      uP (loc 0) = proj, uParams (loc 4) = (radius, fullW, fullH, 0),
//              uMarkUv (loc 5) = (scale.x, scale.y, 0, 0)
//   gtaoBlur:  uParams (loc 0) = (texelStep.x, texelStep.y, 0, 0), uMarkUv (loc 1)
//   gtaoApply: uP (loc 0) = proj, uParams (loc 4) = (strength, lateOnly, haveBlocks, 0)
//   gtaoBlock: no uniforms (reads uDepth, uAppliedDepth)
//   gtaoMark:  no uniforms (reads uBlocks)
//   depthResolve: no uniforms (reads uMsaaDepth sample 0)
//   ssrResolve: no uniforms (reads uMsaaGbuf sample 0)
//   ssrTrace:  uP (loc 0) = proj, uParams (loc 4) = (maxDist, maxRoughness, strength, 0)
//   ssrApply:  no uniforms (reads uHit, uGbuf, uDepth)
//   fxaa:      uParams (loc 0) = (1/width, 1/height, 0, 0)
//   cas:       uParams (loc 0) = (sharpen, 0, 0, 0)
struct PostPrograms {
    GLuint composite = 0;
    GLuint bright = 0;
    GLuint blur = 0;
    GLuint gtao = 0;
    GLuint gtaoBlur = 0;
    GLuint gtaoApply = 0;
    GLuint gtaoBlock = 0;
    GLuint gtaoMark = 0;
    GLuint depthResolve = 0;
    GLuint ssrResolve = 0;
    GLuint ssrTrace = 0;
    GLuint ssrApply = 0;
    GLuint fxaa = 0;
    GLuint cas = 0;

    enum class Feature { Composite, Bloom, Gtao, Ssr, SsrResolve, DepthResolve, Fxaa, Cas };
    unsigned attempted = 0;
    void Ensure(const GLApi& gl, ShaderProgram::LogFn log, Feature feature);
    void Destroy(const GLApi& gl);
};

} // namespace urgl
