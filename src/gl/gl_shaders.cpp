#include "gl_shaders.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace urgl {

namespace {

// Texture unit layout (fits within GL 4.3+ Core guaranteed 16 units per stage):
//   0..5  : uTex2D[0..5]
//   6     : uDetailTex
//   7     : uLightmap
//   8..13 : uTexCube[0..5]
//   14    : uNormalMapTex
//   15    : uPbrOrmTex
// Uniform block bindings:
//   0     : ViewFogBlock
//   1     : ObjectLightBlock
//   2     : MaterialBlock
const char* kVertexShaderSrc = R"GLSL(
#version 430 core

invariant gl_Position;

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec4 aSpecular;
layout(location = 4) in vec3 aTexCoord0;
layout(location = 5) in vec2 aTexCoord1;
layout(location = 6) in vec2 aTexCoord2;
layout(location = 7) in vec2 aTexCoord3;
layout(location = 8) in vec2 aTexCoord4;
layout(location = 9) in vec2 aTexCoord5;
layout(location = 10) in vec2 aTexCoord6;
layout(location = 11) in vec2 aTexCoord7;

layout(std140, binding = 0) uniform ViewFogBlock {
    mat4 uView;
    mat4 uProj;
    vec4 uCamWorldPos;
    vec4 uFogParams;
    vec4 uFogColor;
    ivec4 uViewFlags;
    vec4 uClipPlane;
    vec4 uUpDir;
};

layout(std140, binding = 1) uniform ObjectLightBlock {
    mat4 uModel;
    vec4 uAmbientColor;
    vec4 uGlobalColor;
    ivec4 uLightFlags;
    ivec4 uObjectFlags;
    vec4 uLightPos[8];
    vec4 uLightDir[8];
    vec4 uLightColor[8];
    ivec4 uLightEnabled[2];
    ivec4 uLightDirectional[2];
    vec4 uLightmapBounds;
};

layout(std140, binding = 2) uniform MaterialBlock {
    mat4 uTexMatrix[6];
    vec4 uTexConstColor[6];
    vec4 uConstantColor;
    vec4 uColorModTint;
    vec4 uMatParams;
    ivec4 uTexCoordSource[2];
    ivec4 uTexValid[2];
    ivec4 uTexIsCube[2];
    ivec4 uTexProjected;
    ivec4 uExprRefs2;
    ivec4 uTexHasConst[2];
    ivec4 uMatFlags0;
    ivec4 uMatFlags1;
    ivec4 uMatFlags2;
    ivec4 uMatFlags3;
    vec4 uPbrParams;
    ivec4 uCombineOps[8];
    ivec4 uCombineArgs[8];
    vec4 uExtraConstColors[4];
    ivec4 uExprRefs;
    ivec4 uCombineInfo;
    vec4 uFxParams;
    vec4 uFxParams2;
    vec4 uRimParams;
    vec4 uCharParams0;
    vec4 uCharParams1;
    ivec4 uCharFlags;
};

out float gl_ClipDistance[1];

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vRelWorldPos; // camera-relative, so screen derivatives stay precise far from the origin
layout(location = 2) out vec3 vWorldNormal;
layout(location = 3) out vec4 vColor;
layout(location = 4) out vec4 vSpecular;
layout(location = 5) out vec4 vLightBaseUV; // xy = light picture, zw = first texture coordinate
layout(location = 6) out vec3 vCornerLight;
layout(location = 7) out float vFogDepth;
layout(location = 8) out vec4 vStageUV[6];

int getPackedInt(ivec4 v0, ivec4 v1, int idx) {
    if (idx == 0) return v0.x;
    if (idx == 1) return v0.y;
    if (idx == 2) return v0.z;
    if (idx == 3) return v0.w;
    if (idx == 4) return v1.x;
    if (idx == 5) return v1.y;
    if (idx == 6) return v1.z;
    return v1.w;
}

vec3 safeNormalize(vec3 v, vec3 fallback) {
    float lenSq = dot(v, v);
    return (!isnan(lenSq) && !isinf(lenSq) && lenSq > 1e-8) ? (v * inversesqrt(lenSq)) : fallback;
}

vec2 getUV(int idx) {
    if (idx == 0) return aTexCoord0.xy;
    if (idx == 1) return aTexCoord1;
    if (idx == 2) return aTexCoord2;
    if (idx == 3) return aTexCoord3;
    if (idx == 4) return aTexCoord4;
    if (idx == 5) return aTexCoord5;
    if (idx == 6) return aTexCoord6;
    if (idx == 7) return aTexCoord7;
    return aTexCoord0.xy;
}

// Generated coordinates g for one stage. Cubemaps, projected pictures and terrain layers (which may
// be mapped from the side) use the whole vector. Any other flat picture takes the raw x and y
// (OpenGLDrv SetMaterialBlending); UE2 keeps 2D shifts in matrix row 2, which stock counts once,
// and 3D coordinates add z on top.
vec4 generatedCoord(int idx, bool isCube, vec3 g) {
    if (isCube || uMatFlags0.x == 4 || (uTexProjected.x & (1 << idx)) != 0) return vec4(g, 1.0);
    bool has3 = ((uTexProjected.y >> (4 * idx)) & 15) != 0;
    return vec4(g.xy, has3 ? g.z + 1.0 : 1.0, 0.0);
}

// Fade of a lamp at a distance: 1 / (constant + slope * distance), with the distance squared for a
// quadratic one (type 2). Like GL's own lights it never ends. A spotlight fades inside its cone too.
float lampFade(int i, int lightType, float dist, vec3 ldir) {
    float d = (lightType == 2) ? dist * dist : dist;
    float fade = 1.0 / max(uLightPos[i].w + uLightColor[i].w * d, 1e-12);
    if (uLightDir[i].w > 0.0) {
        float spotDot = dot(-ldir, safeNormalize(uLightDir[i].xyz, vec3(0.0, 0.0, 1.0)));
        fade *= (spotDot >= uLightDir[i].w) ? spotDot * spotDot : 0.0;
    }
    return fade;
}

// All lamps at one corner. The stock renderers leave this to fixed-function GL, which lights the
// corners and blends between them. Surfaces with a PBR pack do it per pixel (computePbrLighting).
vec3 lampLight(vec3 pos, vec3 n) {
    vec3 light = vec3(0.0);
    for (int i = 0; i < 8; ++i) {
        if (getPackedInt(uLightEnabled[0], uLightEnabled[1], i) == 0) continue;
        int lightType = getPackedInt(uLightDirectional[0], uLightDirectional[1], i);
        vec3 toLight = (lightType == 1) ? -uLightDir[i].xyz : uLightPos[i].xyz - pos;
        vec3 ldir = safeNormalize(toLight, vec3(0.0, 0.0, 1.0));
        float amount = max(dot(n, ldir), 0.0);
        if (lightType != 1) amount *= lampFade(i, lightType, length(toLight), ldir);
        light += uLightColor[i].rgb * amount;
    }
    return light;
}

void main() {
    vec4 worldPos = uModel * vec4(aPos, 1.0);
    vec4 camPos = uView * worldPos;
    gl_Position = uProj * camPos;
    if (uViewFlags.x != 0) gl_Position.y = -gl_Position.y;
    gl_ClipDistance[0] = (uViewFlags.z != 0)
        ? (dot(camPos.xyz, uClipPlane.xyz) - uClipPlane.w)
        : 1.0;

    // Cofactor matrix (inverse-transpose times det), so non-uniform scale keeps normals right.
    mat3 m = mat3(uModel);
    mat3 nm = mat3(cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1]));
    float det = dot(m[0], nm[0]);
    if (abs(det) > 1e-20) nm /= det;
    vec3 worldNormal = safeNormalize(nm * aNormal, vec3(0.0, 0.0, 1.0));
    vec3 camNormal = safeNormalize(mat3(uView) * worldNormal, vec3(0.0, 0.0, 1.0));
    vec3 camViewDir = safeNormalize(camPos.xyz, vec3(0.0, 0.0, 1.0));
    vec3 camRefl = reflect(camViewDir, camNormal);
    vec3 worldViewDir = safeNormalize(worldPos.xyz - uCamWorldPos.xyz, vec3(0.0, 0.0, 1.0));
    vec3 worldRefl = reflect(worldViewDir, worldNormal);

    for (int i = 0; i < 6; ++i) {
        int src = getPackedInt(uTexCoordSource[0], uTexCoordSource[1], i);
        bool isCube = getPackedInt(uTexIsCube[0], uTexIsCube[1], i) != 0;
        vec4 coord;
        if (src == 0 && uObjectFlags.z != 0 && uMatFlags0.x == 5) {
            // 3D TexCoord0 stream on MaterialMode::Projector (static projector U,V,Q): preserve .z divisor.
            coord = vec4(aTexCoord0, 1.0);
        } else if (src >= 0 && src <= 7) {
            // UE2 2D TexModifiers put translations in row 2 (M[2][0..1]), so place homogeneous 1 in z.
            coord = vec4(getUV(src), 1.0, 0.0);
        } else if (src == 8) {
            coord = generatedCoord(i, isCube, worldPos.xyz); // TCS_WorldCoords
        } else if (src == 9) {
            coord = generatedCoord(i, isCube, camPos.xyz); // TCS_CameraCoords
        } else if (src == 10) {
            coord = generatedCoord(i, isCube, worldRefl); // TCS_WorldEnvMapCoords
        } else if (src == 11) {
            coord = generatedCoord(i, isCube, camRefl); // TCS_CameraEnvMapCoords
        } else if (src == 12) {
            // TCS_ProjectorCoords (transformed by projector matrix in uTexMatrix[i])
            coord = vec4(worldPos.xyz, 1.0);
        } else {
            // TCS_NoChange (13) / default
            coord = vec4(aTexCoord0.xy, 1.0, 0.0);
        }
        if (uObjectFlags.z != 0 && (src == 0 || src == 13))
            coord = vec4(aTexCoord0.xyz, 1.0);
        vStageUV[i] = uTexMatrix[i] * coord;
    }

    vWorldPos = worldPos.xyz;
    vRelWorldPos = worldPos.xyz - uCamWorldPos.xyz;
    vWorldNormal = worldNormal;
    vColor = aColor;
    vSpecular = aSpecular;
    vLightBaseUV = vec4((uObjectFlags.x != 0) ? aTexCoord1 : aTexCoord0.xy, aTexCoord0.xy);
    vCornerLight = vec3(0.0);
    if (uLightFlags.y != 0) {
        vCornerLight = lampLight(worldPos.xyz, worldNormal);
        if (uLightFlags.w == 0) {
            vCornerLight += uAmbientColor.rgb;
            // UE2 static meshes store baked static lighting in vertex color (GL_EMISSION).
            if (uLightFlags.x != 0 && uMatFlags0.w != 0) vCornerLight += aColor.rgb;
        }
        vCornerLight = clamp(vCornerLight, vec3(0.0), vec3(1.0));
    }
    // Signed: a triangle that passes behind the camera interpolates wrongly when each vertex
    // takes the absolute value. The fragment shader takes it per pixel instead.
    vFogDepth = camPos.z;
}
)GLSL";

const char* kFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vRelWorldPos;
layout(location = 2) in vec3 vWorldNormal;
layout(location = 3) in vec4 vColor;
layout(location = 4) in vec4 vSpecular;
layout(location = 5) in vec4 vLightBaseUV;
layout(location = 6) in vec3 vCornerLight;
layout(location = 7) in float vFogDepth;
layout(location = 8) in vec4 vStageUV[6];

uniform sampler2D uTex2D[6];
uniform samplerCube uTexCube[6];
uniform sampler2D uLightmap;
uniform sampler2D uDetailTex;
#ifdef URGL_PBR
uniform sampler2D uNormalMapTex;
uniform sampler2D uPbrOrmTex; // R = AO, G = roughness, B = metallic, A = height
#elif defined(URGL_SOFT)
layout(binding = 14) uniform sampler2D uSceneDepth;
#endif

layout(std140, binding = 0) uniform ViewFogBlock {
    mat4 uView;
    mat4 uProj;
    vec4 uCamWorldPos;
    vec4 uFogParams;
    vec4 uFogColor;
    ivec4 uViewFlags;
    vec4 uClipPlane;
    vec4 uUpDir;
};

layout(std140, binding = 1) uniform ObjectLightBlock {
    mat4 uModel;
    vec4 uAmbientColor;
    vec4 uGlobalColor;
    ivec4 uLightFlags;
    ivec4 uObjectFlags;
    vec4 uLightPos[8];
    vec4 uLightDir[8];
    vec4 uLightColor[8];
    ivec4 uLightEnabled[2];
    ivec4 uLightDirectional[2];
    vec4 uLightmapBounds;
};

layout(std140, binding = 2) uniform MaterialBlock {
    mat4 uTexMatrix[6];
    vec4 uTexConstColor[6];
    vec4 uConstantColor;
    vec4 uColorModTint;
    vec4 uMatParams;
    ivec4 uTexCoordSource[2];
    ivec4 uTexValid[2];
    ivec4 uTexIsCube[2];
    ivec4 uTexProjected;
    ivec4 uExprRefs2;
    ivec4 uTexHasConst[2];
    ivec4 uMatFlags0;
    ivec4 uMatFlags1;
    ivec4 uMatFlags2;
    ivec4 uMatFlags3; // x = hasDetail, y = hasNormalMap, z = PBR bits, w = skinMode (0=off, 1=bareSkinMatte, 2=skinMaskInOrmAlpha)
    vec4 uPbrParams;  // roughness, metallic, normalStrength, specularScale
    ivec4 uCombineOps[8];  // op, alphaOp, flags
    ivec4 uCombineArgs[8]; // arg1, arg2, mask
    vec4 uExtraConstColors[4];
    ivec4 uExprRefs;    // diffuse, specular, selfIllum, combiner
    ivec4 uCombineInfo; // numCombineNodes, legacySlotMask, vcFlags, flags
    vec4 uFxParams;     // x = POM scale, y = detailScaleV (UT99 POM), z = skin wrap, w = IBL strength
    vec4 uFxParams2;    // x = softParticleDepth (0 = off), y = emissiveScale, zw = reserved
    vec4 uRimParams;    // xyz = rimColor * rimStrength, w = rimPower
    vec4 uCharParams0;  // clearcoat, clearcoatRoughness, eyeAmbientLift, hairShift
    vec4 uCharParams1;  // xyz = sheenColor * sheen, w = sheenRoughness
    ivec4 uCharFlags;   // x = 1 eye profile, 2 hair profile
};

#define uLegacySlotMask uCombineInfo.y
#ifdef URGL_MIX
#define uNumCombineNodes uCombineInfo.x
#define uDiffuseExprRef uExprRefs.x
#define uSpecularExprRef uExprRefs.y
#define uSelfIllumExprRef uExprRefs.z
#define uCombinerExprRef uExprRefs.w
#define uSpecMaskExprRef uExprRefs2.x
#define uGlowMaskExprRef uExprRefs2.y
#define uAlphaExprRef uExprRefs2.z
#else
// Materials that mix pictures have a program of their own (UrGLBackend::NeedsMixing). It takes so
// many registers that every other surface would be drawn slower with it.
#define uDiffuseExprRef (-1)
#define uSpecularExprRef (-1)
#define uSelfIllumExprRef (-1)
#define uCombinerExprRef (-1)
#define uSpecMaskExprRef (-1)
#define uGlowMaskExprRef (-1)
#define uAlphaExprRef (-1)
#endif

layout(location = 0) out vec4 fragColor;
#ifdef URGL_SSR
layout(location = 1) out vec4 gbuf;
#endif

int getPackedInt(ivec4 v0, ivec4 v1, int idx) {
    if (idx == 0) return v0.x;
    if (idx == 1) return v0.y;
    if (idx == 2) return v0.z;
    if (idx == 3) return v0.w;
    if (idx == 4) return v1.x;
    if (idx == 5) return v1.y;
    if (idx == 6) return v1.z;
    return v1.w;
}

#define STAGE_VALID(idx) getPackedInt(uTexValid[0], uTexValid[1], (idx))
#define STAGE_HAS_CONST(idx) getPackedInt(uTexHasConst[0], uTexHasConst[1], (idx))
#define STAGE_IS_CUBE(idx) getPackedInt(uTexIsCube[0], uTexIsCube[1], (idx))
#define STAGE_PROJECTED(idx) ((uTexProjected.x >> (idx)) & 1)

float projectiveRawQ(int idx, vec4 coord) {
    int count = (uTexProjected.y >> (4 * idx)) & 15;
    // UE2 puts the projective divisor q in column 2 (coord.z); only explicit 4D uses coord.w.
    return (count == 4) ? coord.w : coord.z;
}

float projectiveDivisor(int idx, vec4 coord) {
    if (STAGE_PROJECTED(idx) == 0) return 1.0;
    float q = projectiveRawQ(idx, coord);
    return (abs(q) > 1e-6 && !isinf(q)) ? q : 1.0;
}

vec4 sampleStageLiteral(sampler2D s2d, samplerCube scube, int valid, int hasConst, vec4 constCol,
                        int isCube, int idx, vec4 coord, float uvScale) {
    if (valid == 0) return (hasConst != 0) ? constCol : vec4(1.0);
    if (isCube != 0) {
        // Read for every pixel, or its neighbours have no defined mip. That needs a real direction.
        float lenSq = dot(coord.xyz, coord.xyz);
        bool hasDir = lenSq > 1e-8 && !isinf(lenSq);
        vec4 c = texture(scube, hasDir ? coord.xyz : vec3(0.0, 0.0, 1.0));
        return hasDir ? c : vec4(0.0, 0.0, 0.0, 1.0);
    }
    vec2 uv = coord.xy / projectiveDivisor(idx, coord);
    return texture(s2d, uv * uvScale);
}

vec3 safeNormalize(vec3 v, vec3 fallback) {
    float lenSq = dot(v, v);
    return (!isnan(lenSq) && !isinf(lenSq) && lenSq > 1e-8) ? (v * inversesqrt(lenSq)) : fallback;
}

#ifdef URGL_PBR
// Set by main() when POM or a normal map modifies sampling.
bool gPerturbReflect = false;
vec3 gNormal = vec3(0.0, 0.0, 1.0);
vec2 gPomDelta = vec2(0.0);

// Redoes env-map coordinates with the perturbed normal, and shifts stage-0-aligned 2D UVs for POM.
vec4 stageCoord(int idx, vec4 interpolated) {
    if (gPerturbReflect) {
        int src = getPackedInt(uTexCoordSource[0], uTexCoordSource[1], idx);
        if (src == 10 || src == 11) {
            vec3 dir;
            if (src == 10) {
                vec3 viewDir = safeNormalize(vWorldPos - uCamWorldPos.xyz, vec3(0.0, 0.0, 1.0));
                dir = reflect(viewDir, gNormal);
            } else {
                vec3 camPos = (uView * vec4(vWorldPos, 1.0)).xyz;
                vec3 camNormal = safeNormalize(mat3(uView) * gNormal, vec3(0.0, 0.0, 1.0));
                dir = reflect(safeNormalize(camPos, vec3(0.0, 0.0, 1.0)), camNormal);
            }
            // Same rule as generatedCoord() in the vertex shader.
            vec4 coord = vec4(dir, 1.0);
            if (STAGE_IS_CUBE(idx) == 0 && STAGE_PROJECTED(idx) == 0) {
                bool has3 = ((uTexProjected.y >> (4 * idx)) & 15) != 0;
                coord = vec4(dir.xy, has3 ? dir.z + 1.0 : 1.0, 0.0);
            }
            return uTexMatrix[idx] * coord;
        }
    }
    if (any(notEqual(gPomDelta, vec2(0.0))) && STAGE_IS_CUBE(idx) == 0) {
        bool matchesStage0 = (idx == 0) ||
            (getPackedInt(uTexCoordSource[0], uTexCoordSource[1], idx) ==
             getPackedInt(uTexCoordSource[0], uTexCoordSource[1], 0) &&
             uTexMatrix[idx] == uTexMatrix[0]);
        if (matchesStage0) {
            if (STAGE_PROJECTED(idx) != 0) {
                float q = projectiveDivisor(idx, interpolated);
                return vec4(interpolated.xy + gPomDelta * q, interpolated.zw);
            }
            return vec4(interpolated.xy + gPomDelta, interpolated.zw);
        }
    }
    return interpolated;
}
#else
vec4 stageCoord(int idx, vec4 interpolated) {
    return interpolated;
}
#endif

#define SAMPLE_STAGE(idx, scale) \
    sampleStageLiteral(uTex2D[idx], uTexCube[idx], STAGE_VALID(idx), STAGE_HAS_CONST(idx), \
                       uTexConstColor[idx], STAGE_IS_CUBE(idx), (idx), \
                       stageCoord((idx), vStageUV[idx]), (scale))

// Light and vertex alpha of the picture a bare Combiner draws first, and the brightest value a
// combine step may put out (fixed-function stages saturate).
vec4 gFirstLight = vec4(1.0);
vec4 gCombineMax = vec4(1.0);

)GLSL" R"GLSL(
// UT2004 UCombiner math (OpenGLDrv HandleCombinedMaterial), shared by Combiner mode and the node
// list. flags: 1 invert mask, 2 Modulate2X, 4 Modulate4X, then the CombineMark bits from 8 up.
vec4 combineMaterials(int op, int aop, int flags, vec4 m1, vec4 m2, vec4 msk) {
    if ((flags & 1) != 0) msk.a = 1.0 - msk.a;
    if ((flags & 64) != 0) m1.a = 1.0 - m1.a;
    if ((flags & 128) != 0) m2.a = 1.0 - m2.a;
    if ((flags & 8) != 0) m1 = clamp(m1 * gFirstLight, vec4(0.0), gCombineMax);
    if ((flags & 16) != 0) m2 = clamp(m2 * gFirstLight, vec4(0.0), gCombineMax);
    if ((flags & 32) != 0) msk = clamp(msk * gFirstLight, vec4(0.0), gCombineMax);

    vec3 rgb;
    if (op == 0) rgb = m1.rgb;
    else if (op == 1) rgb = m2.rgb;
    else if (op == 2) rgb = m1.rgb * m2.rgb;
    else if (op == 3) rgb = m1.rgb + m2.rgb;
    else if (op == 4) rgb = m2.rgb - m1.rgb;
    else if (op == 5) rgb = mix(m1.rgb, m2.rgb, msk.a);
    else if (op == 6) rgb = m1.rgb * m2.a + m2.rgb; // stock never reads the mask here
    else rgb = msk.rgb;

    if (op == 2) {
        if ((flags & 4) != 0) rgb *= 4.0;
        else if ((flags & 2) != 0) rgb *= 2.0;
    }

    float a;
    if (aop == 0) a = msk.a;
    else if (aop == 1) a = m1.a * m2.a;
    else if (aop == 2) a = m1.a + m2.a;
    else if (aop == 3) a = m1.a;
    else a = m2.a;

    return vec4(rgb, a);
}

#ifdef URGL_MIX
vec4 gReg[8];
vec4 gStage[6];
#define STAGE(idx) gStage[idx]

vec4 EvalOperand(int ref) {
    if (ref >= 16 && ref < 24) return gReg[ref - 16];
    if (ref == 0) return gStage[0];
    if (ref == 1) return gStage[1];
    if (ref == 2) return gStage[2];
    if (ref == 3) return gStage[3];
    if (ref == 4) return gStage[4];
    if (ref == 5) return gStage[5];
    if (ref >= 8 && ref < 12) return uExtraConstColors[ref - 8];
    if (ref == 12) return vColor;
    return vec4(1.0);
}

// Reads each picture once, whatever uses it. Call after any normal perturbation, so environment
// maps see it. Constant sampler indices on purpose.
void sampleStages() {
    gStage[0] = SAMPLE_STAGE(0, 1.0);
    gStage[1] = SAMPLE_STAGE(1, 1.0);
    gStage[2] = SAMPLE_STAGE(2, 1.0);
    gStage[3] = SAMPLE_STAGE(3, 1.0);
    gStage[4] = SAMPLE_STAGE(4, 1.0);
    gStage[5] = SAMPLE_STAGE(5, 1.0);
}

void runCombineNodes() {
    int count = min(uNumCombineNodes, 8);
    for (int i = 0; i < count; ++i) {
        ivec4 op = uCombineOps[i];
        ivec4 args = uCombineArgs[i];
        vec4 result = combineMaterials(op.x, op.y, op.z, EvalOperand(args.x),
                                       EvalOperand(args.y), EvalOperand(args.z));
        gReg[i] = clamp(result, vec4(0.0), gCombineMax);
    }
}
#else
#define STAGE(idx) SAMPLE_STAGE(idx, 1.0)
vec4 EvalOperand(int ref) { return vec4(1.0); }
void sampleStages() {}
void runCombineNodes() {}
#endif

// True when a fixed Shader slot is in use (and not just borrowed by a combiner leaf).
bool hasSlot(int idx) {
    return (uLegacySlotMask & (1 << idx)) != 0
        && (STAGE_VALID(idx) != 0 || STAGE_HAS_CONST(idx) != 0);
}

vec4 shaderDiffuse() {
    if (uDiffuseExprRef >= 0) return EvalOperand(uDiffuseExprRef);
    if ((uLegacySlotMask & 1) == 0) return vec4(1.0);
    return STAGE(0);
}

// Constant indices: old drivers mishandle a varying array indexed by a uniform.
vec4 stageUV(int idx) {
    if (idx == 1) return vStageUV[1];
    if (idx == 2) return vStageUV[2];
    if (idx == 3) return vStageUV[3];
    if (idx == 4) return vStageUV[4];
    if (idx == 5) return vStageUV[5];
    return vStageUV[0];
}

// Stock Modulate2X detail texture. UT2004 draws it at every distance (OpenGLDrv HandleDetail has
// no depth term). It repeats uMatParams.y times over stage 0, or uses the coordinates kept in
// stage (uCombineInfo.w >> 9) - 1, where the scale is already part of the matrix. UE1
// (detailUsesTexCoord) fades it out by 380 units of view depth and supports up to 3 cascading
// octaves (scale *= 4.223, maxDist /= 4.223).
vec3 applyDetail(vec3 rgb) {
    if (uMatFlags3.x == 0) return rgb;
    float viewDepth = abs(vFogDepth);
    vec2 detailUv;
    if ((uCombineInfo.w & 8) != 0) {
        detailUv = vStageUV[5].xy;
#ifdef URGL_PBR
        detailUv += gPomDelta * vec2(uMatParams.y, uFxParams.y);
#endif
        // Far surfaces skip the fetch. A branch has no implicit mip selection, so the gradients are
        // taken before it. Each octave ends nearer than the one before.
        vec2 dx = dFdx(detailUv);
        vec2 dy = dFdy(detailUv);
        int octaves = min(uMatFlags3.x, 3);
        float gain = octaves > 1 ? 2.0039 : 2.0;
        float scale = 1.0;
        float maxDist = 380.0;
        for (int i = 0; i < octaves && viewDepth < maxDist; ++i) {
            vec3 detail = textureGrad(uDetailTex, detailUv * scale, dx * scale, dy * scale).rgb;
            rgb *= mix(vec3(1.0), detail * gain, 1.0 - viewDepth / maxDist);
            scale *= 4.223;
            maxDist /= 4.223;
        }
        return rgb;
    } else {
        int own = (uCombineInfo.w >> 9) & 7;
        int idx = max(own - 1, 0);
        vec4 coord = stageUV(idx);
        detailUv = coord.xy / projectiveDivisor(idx, coord);
        if (own == 0) detailUv *= uMatParams.y;
#ifdef URGL_PBR
        if (own == 0) {
            detailUv += gPomDelta * uMatParams.y;
        } else if (getPackedInt(uTexCoordSource[0], uTexCoordSource[1], idx) == uTexCoordSource[0].x) {
            // Undo stage 0's matrix to get the parallax shift in the shared UV set.
            mat2 base = mat2(uTexMatrix[0]);
            if (abs(determinant(base)) > 1e-8)
                detailUv += mat2(uTexMatrix[idx]) * (inverse(base) * gPomDelta);
        }
#endif
    }
    // The +0.5 cancels UT2004's -0.5 sampler LOD bias: stock's DetailTexMipBias default is 0.
    return rgb * texture(uDetailTex, detailUv, 0.5).rgb * 2.0;
}

// Stock UT2004 builds a surface in texture stages, and each one stops at full brightness (top). An
// HDR scene and the menu preview keep strong light and roll it off later.
vec3 capStage(vec3 rgb, vec3 top) {
    bool keep = uViewFlags.w == 1 || (uViewFlags.w == 0 && (uCombineInfo.w & 256) != 0);
    return keep ? rgb : clamp(rgb, vec3(0.0), top);
}

)GLSL" R"GLSL(
// 4-tap cubic B-spline lightmap filtering (smooth C1, zero ringing/overshoot).
vec3 sampleLightmap(vec2 uv) {
    if (uObjectFlags.y == 0) {
        return texture(uLightmap, uv).rgb;
    }
    vec2 texSize = vec2(textureSize(uLightmap, 0));
    if (any(lessThanEqual(texSize, vec2(1.0)))) {
        return texture(uLightmap, uv).rgb;
    }
    vec2 invSize = 1.0 / texSize;
    // First and last dot of this surface's part of the page.
    vec2 lo = clamp(round(uLightmapBounds.xy * texSize), vec2(0.0), texSize - 1.0);
    vec2 hi = clamp(round(uLightmapBounds.zw * texSize) - 1.0, lo, texSize - 1.0);
    vec2 tc = clamp(uv * texSize - 0.5, lo, hi);
    vec2 base = clamp(floor(tc), lo, max(hi - 1.0, lo));
    vec2 f = tc - base;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 omf = 1.0 - f;

    vec2 w0 = (omf * omf * omf) * (1.0 / 6.0);
    vec2 w1 = (3.0 * f3 - 6.0 * f2 + 4.0) * (1.0 / 6.0);
    vec2 w2 = (-3.0 * f3 + 3.0 * f2 + 3.0 * f + 1.0) * (1.0 / 6.0);
    vec2 w3 = f3 * (1.0 / 6.0);

    // Beyond the edge dots the light goes on in a straight line, so the edge keeps its own dot's
    // light and neighbours in one plane, which share that dot, meet without a step.
    vec2 pastLo = w0 * vec2(lessThan(base - 0.5, lo));
    vec2 pastHi = w3 * vec2(greaterThan(base + 1.5, hi));
    w0 -= pastLo;
    w1 += 2.0 * pastLo - pastHi;
    w2 += 2.0 * pastHi - pastLo;
    w3 -= pastHi;

    vec2 s0 = w0 + w1;
    vec2 s1 = w2 + w3;
    vec2 first = (lo + 0.5) * invSize;
    vec2 last = (hi + 0.5) * invSize;
    vec2 t0 = clamp((base - 0.5 + w1 / max(s0, vec2(1e-5))) * invSize, first, last);
    vec2 t1 = clamp((base + 1.5 + w3 / max(s1, vec2(1e-5))) * invSize, first, last);

    vec3 c00 = texture(uLightmap, vec2(t0.x, t0.y)).rgb;
    vec3 c10 = texture(uLightmap, vec2(t1.x, t0.y)).rgb;
    vec3 c01 = texture(uLightmap, vec2(t0.x, t1.y)).rgb;
    vec3 c11 = texture(uLightmap, vec2(t1.x, t1.y)).rgb;
    return mix(mix(c00, c10, s1.x), mix(c01, c11, s1.x), s1.y);
}

vec3 computeLighting() {
    int mode = uMatFlags0.x;
    int useVertexColor = uMatFlags0.w;
    int useStaticLighting = uLightFlags.x;
    int useDynamicLighting = uLightFlags.y;
    int modulateLighting2X = uLightFlags.z;
    int hasLightmap = uLightFlags.w;

    bool useLights = (useStaticLighting != 0 || useDynamicLighting != 0 || hasLightmap != 0 || mode == 3);
    if (!useLights) {
        return (useVertexColor != 0 && (uCombineInfo.z & 1) == 0) ? vColor.rgb : vec3(1.0);
    }

    vec3 lighting = vec3(0.0);
    if (hasLightmap != 0) {
        lighting = sampleLightmap(vLightBaseUV.xy);
        if (useStaticLighting != 0 && useVertexColor != 0) {
            lighting *= vColor.rgb;
        }
        lighting += vCornerLight;
    } else if (useDynamicLighting != 0) {
        lighting = vCornerLight;
    } else {
        // Stock switches GL lighting off here, and ambient light with it. What is left is the
        // vertex color, or plain white for a mesh without any.
        lighting = (useVertexColor == 0) ? vec3(1.0)
                                         : ((useStaticLighting != 0) ? vColor.rgb : vec3(0.0));
    }

    lighting = clamp(lighting, vec3(0.0), vec3(1.0));
    if (modulateLighting2X != 0) {
        lighting *= 2.0;
    }
    return lighting;
}

)GLSL" R"GLSL(
#ifdef URGL_PBR
// --- Modern PBR path: compiled only into the PBR scene program ------------------------

vec2 diffuseUV() {
    vec4 coord = vStageUV[0];
    return coord.xy / projectiveDivisor(0, coord);
}

vec3 decodeNormalSample(vec3 s) {
    vec3 m = s * 2.0 - 1.0;
    if (uMatFlags3.y == 2) {
        m.z = sqrt(max(1.0 - dot(m.xy, m.xy), 0.0));
    }
    return m;
}

// Tangent frame from screen-space derivatives of unshifted UV; false when degenerate.
bool cotangentFrame(vec3 n, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2,
                    out vec3 tScaled, out vec3 bScaled,
                    out vec3 tUnit, out vec3 bUnit) {
    tScaled = vec3(0.0);
    bScaled = vec3(0.0);
    tUnit = vec3(0.0);
    bUnit = vec3(0.0);
    if (any(isnan(dp1)) || any(isinf(dp1)) || any(isnan(dp2)) || any(isinf(dp2)) ||
        any(isnan(duv1)) || any(isinf(duv1)) || any(isnan(duv2)) || any(isinf(duv2))) {
        return false;
    }
    float duv1Sq = dot(duv1, duv1);
    float duv2Sq = dot(duv2, duv2);
    float uvDet = duv1.x * duv2.y - duv1.y * duv2.x;
    if (isnan(uvDet) || isinf(uvDet) || !(abs(uvDet) > 1e-12) ||
        !(uvDet * uvDet > 1e-10 * duv1Sq * duv2Sq)) {
        return false;
    }
    vec3 dp2perp = cross(dp2, n);
    vec3 dp1perp = cross(n, dp1);
    float handed = (dot(cross(dp1, dp2), n) < 0.0) ? -1.0 : 1.0;
    vec3 t = (dp2perp * duv1.x + dp1perp * duv2.x) * handed;
    vec3 b = (dp2perp * duv1.y + dp1perp * duv2.y) * handed;
    float tLenSq = dot(t, t);
    float bLenSq = dot(b, b);
    float scale = max(tLenSq, bLenSq);
    float minLenSq = min(tLenSq, bLenSq);
    if (isnan(scale) || isinf(scale) || !(scale > 1e-20) || !(minLenSq > 1e-20)) {
        return false;
    }
    vec3 tbCross = cross(t, b);
    float tbCrossSq = dot(tbCross, tbCross);
    if (isnan(tbCrossSq) || isinf(tbCrossSq) || !(tbCrossSq > 1e-10 * tLenSq * bLenSq)) {
        return false;
    }
    float invMax = inversesqrt(scale);
    tScaled = t * invMax;
    bScaled = b * invMax;
    tUnit = t * inversesqrt(tLenSq);
    bUnit = b * inversesqrt(bLenSq);
    return true;
}

// Steep parallax occlusion raymarch with 8-16 adaptive steps + linear refinement.
vec2 pomOffset(vec2 uv, vec2 gx, vec2 gy, vec3 n, vec3 T, vec3 B) {
    float dist = length(vRelWorldPos);
    float fade = 1.0 - smoothstep(320.0, 400.0, dist);
    if (fade <= 0.0) return vec2(0.0);
    vec3 V = -vRelWorldPos / max(dist, 1e-4);
    vec3 v = vec3(dot(V, T), dot(V, B), dot(V, n));
    if (v.z <= 0.05) return vec2(0.0);
    int steps = int(mix(16.0, 8.0, clamp(v.z, 0.0, 1.0)) + 0.5);
    vec2 span = -v.xy / max(v.z, 0.25) * (uFxParams.x * fade);
    float dStep = 1.0 / float(steps);
    float rayD = 0.0;
    float surfD = 1.0 - textureGrad(uPbrOrmTex, uv, gx, gy).a;
    float prevGap = surfD;
    for (int i = 0; i < steps && rayD < surfD; ++i) {
        prevGap = surfD - rayD;
        rayD += dStep;
        surfD = 1.0 - textureGrad(uPbrOrmTex, uv + span * rayD, gx, gy).a;
    }
    float gap = surfD - rayD;
    float t = (prevGap - gap > 1e-5) ? prevGap / (prevGap - gap) : 0.0;
    return span * max(rayD - dStep * (1.0 - t), 0.0);
}

// Kaplanyan-Hill roughness variance clamping from precomputed first-order derivatives.
float specAA(float r, float varN) {
    float k = min(0.30 * max(varN, 0.0), 0.125);
    return pow(clamp(r * r * r * r + k, 0.0, 1.0), 0.25);
}

// Karis analytic BRDF LUT fit for ambient hemisphere IBL.
vec3 envBrdf(vec3 f0, float r, float nv, vec3 albedo, float metallic) {
    vec4 rr = r * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a = min(rr.x * rr.x, exp2(-9.28 * nv)) * rr.x + rr.y;
    vec2 ab = vec2(-1.04, 1.04) * a + rr.zw;
    vec3 abYColor = mix(vec3(1.0), clamp(albedo, vec3(0.0), vec3(1.0)), clamp(metallic, 0.0, 1.0));
    return max(f0 * ab.x + abYColor * ab.y, vec3(0.0));
}

// As in the vertex shader, but this light is not cut at full brightness, so it needs a lower top.
float lampFade(int i, int lightType, float dist, vec3 ldir) {
    float d = (lightType == 2) ? dist * dist : dist;
    float fade = 1.0 / max(uLightPos[i].w + uLightColor[i].w * d, 1e-4);
    if (uLightDir[i].w > 0.0) {
        float spotDot = dot(-ldir, safeNormalize(uLightDir[i].xyz, vec3(0.0, 0.0, 1.0)));
        fade *= (spotDot >= uLightDir[i].w) ? spotDot * spotDot : 0.0;
    }
    return fade;
}

// Character layers, set by main() before computePbrLighting().
float gCoat = 0.0;       // clear coat strength
float gCoatRough = 0.12;
float gOilRough = 0.42;  // second, oily highlight of bare skin
float gLayerWeight = 1.0; // matte skin excludes eye, hair, cloth and coat layers
bool gHair = false;
vec3 gHairT = vec3(0.0, 0.0, 1.0); // direction of the strands

// Warm light scattered under the skin, seen where the light wraps past the terminator.
const vec3 kSkinScatter = vec3(1.0, 0.52, 0.36);

// GGX distribution (times pi) and height-correlated Smith visibility.
float ggxDV(float nh, float nv, float nl, float rough) {
    float a2 = rough * rough * rough * rough;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    float dTimesPi = a2 / max(d * d, 1e-12);
    float vis = 0.5 / max(nl * sqrt(max(nv * nv * (1.0 - a2) + a2, 0.0))
                          + nv * sqrt(max(nl * nl * (1.0 - a2) + a2, 0.0)), 1e-5);
    return dTimesPi * vis;
}

// Charlie distribution (times pi, matching ggxDV) of cloth fibers.
float charlieD(float nh, float rough) {
    float invR = 1.0 / clamp(rough, 0.05, 1.0);
    float sin2 = max(1.0 - nh * nh, 0.0);
    return (2.0 + invR) * pow(max(sin2, 1e-6), 0.5 * invR) * 0.5;
}

// Everything one light reflects off the surface, shared by the three light paths. radiance already
// holds the cosine. coatKeep is what the clear coat leaves for the layers under it.
vec3 lightSpecular(vec3 n, vec3 v, vec3 l, vec3 radiance, vec3 albedo, vec3 f0, float rough,
                   float skin, out float coatKeep) {
    vec3 h = safeNormalize(l + v, n);
    float nl = max(dot(n, l), 0.0);
    float nv = max(dot(n, v), 1e-4);
    float nh = clamp(dot(n, h), 0.0, 1.0);
    float vh = max(dot(v, h), 0.0);
    float grazing = pow(clamp(1.0 - vh, 0.0, 1.0), 5.0);
    vec3 spec = (f0 + (vec3(1.0) - f0) * grazing) * ggxDV(nh, nv, nl, rough);
    if (gHair) {
        // Kajiya-Kay: a white highlight and a wider one in the hair color, shifted along n.
        float shift = uCharParams0.w;
        vec3 t1 = safeNormalize(gHairT + n * shift, gHairT);
        vec3 t2 = safeNormalize(gHairT + n * (shift - 0.25), gHairT);
        float th1 = dot(t1, h);
        float th2 = dot(t2, h);
        float sin1 = sqrt(max(1.0 - th1 * th1, 0.0));
        float sin2 = sqrt(max(1.0 - th2 * th2, 0.0));
        vec3 hairSpec = vec3(pow(max(sin1, 1e-5), 48.0) * 0.28)
                      + albedo * (pow(max(sin2, 1e-5), 16.0) * 0.35);
        spec = mix(spec, hairSpec, gLayerWeight);
    }
    if (skin > 0.0) {
        float oilF = 0.028 + 0.972 * grazing;
        spec += vec3(min(oilF * ggxDV(nh, nv, nl, gOilRough), 1.0) * 0.55 * skin);
    }
    if (dot(uCharParams1.xyz, vec3(1.0)) > 0.0) {
        spec += gLayerWeight * uCharParams1.xyz * charlieD(nh, uCharParams1.w)
              * clamp(0.25 / max(nl + nv - nl * nv, 0.15), 0.0, 2.0);
    }
    coatKeep = 1.0;
    if (gCoat > 0.0) {
        float coatF = 0.04 + 0.96 * grazing;
        coatKeep = 1.0 - gCoat * coatF;
        spec = spec * coatKeep + vec3(gCoat * coatF * ggxDV(nh, nv, nl, gCoatRough));
    }
    return spec * max(radiance, vec3(0.0));
}

)GLSL" R"GLSL(
// Same light model as computeLighting(), plus GGX specular, skin wrap, and energy conservation.
vec3 computePbrLighting(vec3 n, vec3 nGeo, vec3 albedo, float roughness, float metallic,
                        float skinMask, out vec3 specular) {
    specular = vec3(0.0);
    int mode = uMatFlags0.x;
    int useVertexColor = uMatFlags0.w;
    int useStaticLighting = uLightFlags.x;
    int useDynamicLighting = uLightFlags.y;
    int modulateLighting2X = uLightFlags.z;
    int hasLightmap = uLightFlags.w;
    float wrap = (skinMask > 0.0) ? uFxParams.z : 0.0;
    float oilSkin = (wrap > 0.0) ? skinMask : 0.0;

    bool useLights = (useStaticLighting != 0 || useDynamicLighting != 0 || hasLightmap != 0 || mode == 3);
    vec3 lighting = vec3(0.0);
    if (hasLightmap != 0) {
        lighting = sampleLightmap(vLightBaseUV.xy);
        if (useStaticLighting != 0 && useVertexColor != 0) {
            lighting *= vColor.rgb;
        }
    } else if (useDynamicLighting != 0) {
        lighting = uAmbientColor.rgb;
        if (useStaticLighting != 0 && useVertexColor != 0) {
            // UE2 static meshes store baked static lighting in vertex color (GL_EMISSION).
            lighting += vColor.rgb;
        }
    } else {
        // Stock switches GL lighting off here, and ambient light with it. What is left is the
        // vertex color, or plain white for a mesh without any.
        lighting = (useVertexColor == 0) ? vec3(1.0)
                                         : ((useStaticLighting != 0) ? vColor.rgb : vec3(0.0));
    }

    // Menu previews come first: UT99 meshes also carry the baked PBR bit (16).
    if ((uCombineInfo.w & 256) != 0 && (!useLights || (uCombineInfo.w & 16) != 0)) {
        // Camera-relative 3-point studio rig for 3D UI/menu preview PBR meshes
        // (e.g. UT2004 SpinnyDude/SpinnyWeap and UT99 Player Setup). On UT99 (bit 16), vColor holds
        // old CPU Gouraud light rather than a fade tint, so the studio rig replaces it cleanly.
        vec3 baseTint = ((uCombineInfo.w & 16) == 0 && useVertexColor != 0 && (uCombineInfo.z & 1) == 0)
            ? vColor.rgb : vec3(1.0);
        vec3 v = safeNormalize(uCamWorldPos.xyz - vWorldPos, n);
        float rough = clamp(roughness, 0.045, 1.0);
        vec3 f0 = mix(vec3(0.04), albedo, metallic);

        mat3 invViewRot = transpose(mat3(uView));
        float rightSign = (uProj[0][0] < 0.0) ? -1.0 : 1.0;
        float upSign = (uProj[1][1] < 0.0) ? -1.0 : 1.0;
        vec3 camRight = safeNormalize(invViewRot * vec3(rightSign, 0.0, 0.0), vec3(1.0, 0.0, 0.0));
        vec3 camUp = safeNormalize(invViewRot * vec3(0.0, upSign, 0.0), vec3(0.0, 0.0, 1.0));

        // Key: warm-neutral upper-right-front; Fill: cool-neutral lower-left-front;
        // Back-rim: cool-neutral upper-left-behind to separate silhouette from dark menu backdrop.
        vec3 lightDirs[3];
        vec3 lightCols[3];
        lightDirs[0] = safeNormalize(v * 0.72 + camRight * 0.48 + camUp * 0.50, v);
        lightCols[0] = vec3(0.90, 0.86, 0.80);
        lightDirs[1] = safeNormalize(v * 0.76 - camRight * 0.56 - camUp * 0.30, v);
        lightCols[1] = vec3(0.33, 0.36, 0.42);
        lightDirs[2] = safeNormalize(-v * 0.68 - camRight * 0.36 + camUp * 0.63, camUp);
        lightCols[2] = vec3(0.72, 0.80, 0.94);

        float hemiT = smoothstep(-0.6, 0.6, dot(n, camUp));
        vec3 hemiAmb = mix(vec3(0.24, 0.25, 0.28), vec3(0.34, 0.35, 0.39), hemiT);
        vec3 studioDiff = hemiAmb * (1.0 - metallic);
        vec3 studioSpec = vec3(0.0);
        for (int i = 0; i < 3; ++i) {
            vec3 ldir = lightDirs[i];
            float ndl = dot(n, ldir);
            float nl = max(ndl, 0.0);
            float wlRaw = (wrap > 0.0) ? clamp((ndl + wrap) / (1.0 + wrap), 0.0, 1.0) : nl;
            float wl = mix(nl, wlRaw, skinMask);
            if (wl <= 0.0) continue;
            vec3 h = safeNormalize(ldir + v, n);
            float vh = max(dot(v, h), 0.0);
            vec3 f = f0 + (vec3(1.0) - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0);
            vec3 diffNlWrap = vec3(nl) + (wlRaw - nl) * kSkinScatter;
            vec3 diffNl = mix(vec3(nl), diffNlWrap, skinMask);
            float fLuma = clamp(dot(f, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
            float coatKeep = 1.0;
            if (nl > 0.0) {
                studioSpec += lightSpecular(n, v, ldir, lightCols[i] * nl, albedo, f0, rough,
                                            oilSkin, coatKeep);
            }
            studioDiff += lightCols[i] * diffNl * (1.0 - fLuma) * (1.0 - metallic) * coatKeep;
        }
        specular = studioSpec * baseTint;
        return studioDiff * baseTint;
    }

    // UE1 CPU-lit surfaces/meshes with TexturesPBR/ sidecars: derive normal relief and
    // Cook-Torrance GGX specular from baked lightmap/Gouraud irradiance.
    int blendMode = uMatFlags0.y;
    bool blendSupportsBakedPbr = (blendMode != 1 && blendMode != 5 && blendMode != 7);
    if (blendSupportsBakedPbr && useDynamicLighting == 0 && (uCombineInfo.w & 16) != 0) {
        vec3 baseLight = useLights
            ? min(lighting, vec3(1.0))
            : ((useVertexColor != 0 && (uCombineInfo.z & 1) == 0) ? vColor.rgb : vec3(1.0));
        if (useLights && modulateLighting2X != 0) baseLight *= 2.0;
        vec3 v = safeNormalize(uCamWorldPos.xyz - vWorldPos, n);
        // UE1 camera space has +Y down and +Z forward; overhead key sits slightly above and right.
        vec3 keyOffsetWorld = transpose(mat3(uView)) * vec3(0.2, -0.35, 0.0);
        vec3 ldir = safeNormalize(v + keyOffsetWorld, n);
        float nl = max(dot(n, ldir), 0.0);
        float relief = 1.0;
        if (uMatFlags3.y != 0) {
            float nlGeo = max(dot(nGeo, ldir), 0.2);
            float reliefStd = clamp(0.6 + 0.4 * (nl / nlGeo), 0.5, 1.35);
            if (wrap > 0.0) {
                float reliefWrap = clamp(0.6 + 0.4 * ((nl + wrap) / (nlGeo + wrap)), 0.5, 1.35);
                relief = mix(reliefStd, reliefWrap, skinMask);
            } else {
                relief = reliefStd;
            }
        }
        float rough = clamp(roughness, 0.045, 1.0);
        vec3 f0 = mix(vec3(0.04), albedo, metallic);
        float diffuseScale = mix(1.0, 0.55, metallic);
        float coatKeep = 1.0;
        specular = lightSpecular(n, v, ldir, baseLight * (0.45 * nl), albedo, f0, rough, oilSkin,
                                 coatKeep);
        vec3 outBaked = baseLight * relief * diffuseScale * coatKeep;
        if (wrap > 0.0) {
            vec3 warm = mix(vec3(1.0), kSkinScatter, 0.2) * 1.06;
            outBaked *= mix(vec3(1.0), warm, (1.0 - nl) * skinMask);
        }
        return outBaked;
    }

    if (!useLights) {
        return (useVertexColor != 0 && (uCombineInfo.z & 1) == 0) ? vColor.rgb : vec3(1.0);
    }

    if (useDynamicLighting != 0) {
        vec3 v = safeNormalize(uCamWorldPos.xyz - vWorldPos, n);
        float rough = clamp(roughness, 0.045, 1.0);
        vec3 f0 = mix(vec3(0.04), albedo, metallic);
        for (int i = 0; i < 8; ++i) {
            if (getPackedInt(uLightEnabled[0], uLightEnabled[1], i) == 0) continue;
            int lightType = getPackedInt(uLightDirectional[0], uLightDirectional[1], i);
            vec3 ldir;
            float atten = 1.0;
            if (lightType == 1) {
                ldir = safeNormalize(-uLightDir[i].xyz, vec3(0.0, 0.0, 1.0));
            } else {
                vec3 toLight = uLightPos[i].xyz - vWorldPos;
                float dist = length(toLight);
                if (isnan(dist) || isinf(dist)) continue;
                ldir = (dist > 1e-5) ? (toLight / dist) : vec3(0.0, 0.0, 1.0);
                atten = lampFade(i, lightType, dist, ldir);
            }
            float ndl = dot(n, ldir);
            float nl = max(ndl, 0.0);
            float wlRaw = (wrap > 0.0) ? clamp((ndl + wrap) / (1.0 + wrap), 0.0, 1.0) : nl;
            float wl = mix(nl, wlRaw, skinMask);
            if (wl <= 0.0) continue;
            vec3 h = safeNormalize(ldir + v, n);
            float vh = max(dot(v, h), 0.0);
            vec3 f = f0 + (vec3(1.0) - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0);
            vec3 diffNlWrap = vec3(nl) + (wlRaw - nl) * kSkinScatter;
            vec3 diffNl = mix(vec3(nl), diffNlWrap, skinMask);
            float fLuma = clamp(dot(f, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
            float coatKeep = 1.0;
            if (nl > 0.0) {
                specular += lightSpecular(n, v, ldir, uLightColor[i].rgb * (nl * atten), albedo,
                                          f0, rough, oilSkin, coatKeep);
            }
            lighting += uLightColor[i].rgb * atten * diffNl * (1.0 - fLuma) * (1.0 - metallic)
                      * coatKeep;
        }
    }

    lighting = clamp(lighting, vec3(0.0), vec3(1.0));
    if (modulateLighting2X != 0) {
        lighting *= 2.0;
        specular *= 2.0;
    }
    return lighting;
}
#endif

#if defined(URGL_SSR) && defined(URGL_PBR)
vec2 octEncode(vec3 n) {
    float denom = abs(n.x) + abs(n.y) + abs(n.z);
    if (denom > 1e-8) n /= denom;
    else n = vec3(0.0, 0.0, 1.0);
    vec2 s = vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return ((n.z >= 0.0) ? n.xy : (1.0 - abs(n.yx)) * s) * 0.5 + 0.5;
}
#endif

// Applies UE1 FogMap or per-vertex fog using the same blend-mode rules as distance fog.
vec3 applyLayeredFog(vec3 rgb, float alpha, int blendMode, vec4 fog, float hi) {
    float fogA = clamp(fog.a, 0.0, 1.0);
    if (blendMode == 4 || blendMode == 5 || blendMode == 6 || blendMode == 9) {
        return rgb * (1.0 - fogA);
    }
    if (blendMode == 1) {
        return mix(rgb, vec3(0.5), fogA);
    }
    if (blendMode == 8) {
        return clamp(rgb * (1.0 - fogA) + fog.rgb * alpha, 0.0, hi);
    }
    return clamp(rgb * (1.0 - fogA) + fog.rgb, 0.0, hi);
}

#ifdef URGL_SOFT
float softFade() {
    float softDepth = uFxParams2.x;
    if (softDepth <= 0.0) return 1.0;
    ivec2 depthSize = textureSize(uSceneDepth, 0);
    if (depthSize.x <= 0 || depthSize.y <= 0) return 1.0;
    ivec2 coord = clamp(ivec2(gl_FragCoord.xy), ivec2(0), depthSize - ivec2(1));
    float d = texelFetch(uSceneDepth, coord, 0).r;
    if (d >= 0.999999) return 1.0;
    float ndc = d * 2.0 - 1.0;
    float denom = ndc * uProj[2][3] - uProj[2][2];
    if (abs(denom) <= 1e-7) return 1.0;
    float z = (uProj[3][2] - ndc * uProj[3][3]) / denom;
    return smoothstep(0.0, 1.0, clamp((abs(z) - abs(vFogDepth)) / softDepth, 0.0, 1.0));
}
#endif

)GLSL" R"GLSL(
void main() {
    int mode = uMatFlags0.x;
    int blendMode = uMatFlags0.y;
    int alphaTest = uMatFlags0.z;
    int useVertexColor = uMatFlags0.w;
    int useConstantColor = uMatFlags1.x;
    int combineOp = uMatFlags1.y;
    int alphaOp = uMatFlags1.z;
    int combineFlags = uMatFlags1.w; // invert mask and CombineMark bits
    int modulate2X = uMatFlags2.x;
    int modulate4X = uMatFlags2.y;
    int modulateSpecular2X = uMatFlags2.w;
    float alphaRef = uMatParams.x;
    int fogEnabled = uViewFlags.y;
    float fogStart = uFogParams.x;
    float fogEnd = uFogParams.y;

    // Stock multiplies only the first picture of a bare Combiner by the light.
    bool lightsFirst = (uCombineInfo.z & 256) != 0;
    vec3 lighting;
    float reflDamp = 1.0;
#ifdef URGL_SSR
    vec4 ssrGbuf = vec4(0.0);
#endif
#ifdef URGL_PBR
    vec3 pbrSpec = vec3(0.0);
    vec3 pbrSpecExtra = vec3(0.0);
    bool pbr = (uMatFlags3.y != 0 || uMatFlags3.z != 0) && (mode <= 2 || mode == 4);
    if (!pbr) {
        sampleStages();
        if (!lightsFirst) runCombineNodes();
        lighting = (mode >= 5) ? vec3(1.0) : computeLighting();
    } else {
        vec3 nVert = safeNormalize(vWorldNormal, vec3(0.0, 0.0, 1.0));
        // Compute all screen-space derivatives unconditionally in uniform control flow.
        vec3 dp1 = dFdx(vRelWorldPos);
        vec3 dp2 = dFdy(vRelWorldPos);
        vec2 uv0 = diffuseUV();
        vec2 uvDx = dFdx(uv0);
        vec2 uvDy = dFdy(uv0);
        vec3 dnDx = dFdx(nVert);
        vec3 dnDy = dFdy(nVert);
        float normalVar = dot(dnDx, dnDx) + dot(dnDy, dnDy);
        vec3 n = nVert;
        // Face the viewer (two-sided surfaces). Uses the geometric normal, not gl_FrontFacing,
        // which flips with mirroring and offscreen targets. A degenerate ng never flips.
        vec3 ng = cross(dp1, dp2);
        if (dot(ng, vRelWorldPos) > 0.0) ng = -ng;
        if (dot(n, ng) < 0.0) n = -n;
        vec3 nGeo = n;

        bool wantPom = (uFxParams.x > 0.0) && ((uMatFlags3.z & 16) != 0) &&
                       (alphaTest == 0) && (uMatParams.z <= 0.0);
        vec3 tScaled = vec3(0.0);
        vec3 bScaled = vec3(0.0);
        vec3 tUnit = vec3(0.0);
        vec3 bUnit = vec3(0.0);
        bool hairProfile = (uCharFlags.x & 2) != 0;
        bool hasFrame = (uMatFlags3.y != 0 || wantPom || hairProfile) &&
                        cotangentFrame(n, dp1, dp2, uvDx, uvDy, tScaled, bScaled, tUnit, bUnit);
        if (wantPom && hasFrame) {
            gPomDelta = pomOffset(uv0, uvDx, uvDy, n, tUnit, bUnit);
        }
        vec2 pbrUv = uv0 + gPomDelta;
        if (uMatFlags3.y != 0 && hasFrame) {
            vec3 m = decodeNormalSample(textureGrad(uNormalMapTex, pbrUv, uvDx, uvDy).xyz);
            if (uMatParams.w > 0.5) m.y = -m.y;
            m.xy *= uPbrParams.z;
            if ((uCombineInfo.w & 32) != 0) {
                vec3 m0 = safeNormalize(m, vec3(0.0, 0.0, 1.0));
                vec3 mDx = decodeNormalSample(
                    textureGrad(uNormalMapTex, pbrUv + uvDx, uvDx, uvDy).xyz);
                vec3 mDy = decodeNormalSample(
                    textureGrad(uNormalMapTex, pbrUv + uvDy, uvDx, uvDy).xyz);
                if (uMatParams.w > 0.5) {
                    mDx.y = -mDx.y;
                    mDy.y = -mDy.y;
                }
                mDx.xy *= uPbrParams.z;
                mDy.xy *= uPbrParams.z;
                vec3 dmDx = safeNormalize(mDx, vec3(0.0, 0.0, 1.0)) - m0;
                vec3 dmDy = safeNormalize(mDy, vec3(0.0, 0.0, 1.0)) - m0;
                normalVar += dot(dmDx, dmDx) + dot(dmDy, dmDy);
            }
            n = safeNormalize(tScaled * m.x + bScaled * m.y + n * m.z, n);
            gNormal = n;
            gPerturbReflect = true;
        }
        sampleStages();
        runCombineNodes();
        float ao = 1.0;
        float roughness = uPbrParams.x;
        float metallic = uPbrParams.y;
        float specScale = uPbrParams.w;
        bool hasOrm = (uMatFlags3.z & 7) != 0;
        vec4 orm = vec4(1.0, roughness, metallic, 0.0);
        if (hasOrm) {
            orm = textureGrad(uPbrOrmTex, pbrUv, uvDx, uvDy);
            if ((uMatFlags3.z & 1) != 0) ao = orm.r;
            if ((uMatFlags3.z & 2) != 0) roughness = orm.g;
            if ((uMatFlags3.z & 4) != 0) metallic = orm.b;
        }
        float skinMask = (uMatFlags3.w == 1) ? 1.0
                       : ((uMatFlags3.w == 2 && hasOrm) ? clamp(orm.a, 0.0, 1.0) : 0.0);
        if (skinMask > 0.0) {
            // Bare skin (or per-pixel skin mask in ORM alpha) stays matte whatever the maps say.
            roughness = mix(roughness, max(roughness, 0.85), skinMask);
            metallic *= (1.0 - skinMask);
            specScale *= mix(1.0, 0.25, skinMask);
            if ((uCombineInfo.w & 128) == 0) {
                reflDamp = mix(1.0, 0.25, skinMask);
            }
        }
        if ((uCombineInfo.w & 32) != 0) {
            roughness = specAA(roughness, normalVar);
        }
#ifdef URGL_SSR
        if (blendMode == 0 && (uCombineInfo.w & 64) != 0 && skinMask < 0.5 &&
            roughness <= uUpDir.w) {
            vec3 viewN = safeNormalize(mat3(uView) * n, vec3(0.0, 0.0, -1.0));
            vec3 viewP = (uView * vec4(vWorldPos, 1.0)).xyz;
            if (dot(viewN, viewP) > 0.0) viewN = -viewN;
            float maskA = (metallic >= 0.5) ? 1.0 : (1.0 / 3.0);
            ssrGbuf = vec4(octEncode(viewN), clamp(roughness, 0.0, 1.0), maskA);
        }
#endif
)GLSL" R"GLSL(
        // Character layers. Blends that drop highlights further down get no clear coat.
        bool layered = blendMode != 1 && blendMode != 4 && blendMode != 5 && blendMode != 7 &&
                       blendMode != 9;
        bool eye = (uCharFlags.x & 1) != 0;
        float coat = eye ? max(uCharParams0.x, 0.85) : uCharParams0.x; // wet cornea
        float coatRough = clamp(eye ? min(uCharParams0.y, 0.06) : uCharParams0.y, 0.045, 1.0);
        gLayerWeight = 1.0 - skinMask;
        gCoat = layered ? coat * gLayerWeight : 0.0;
        gCoatRough = coatRough;
        if ((uCombineInfo.w & 32) != 0) {
            gCoatRough = specAA(coatRough, normalVar);
            gOilRough = specAA(0.42, normalVar);
        }
        gHair = hairProfile && gLayerWeight > 0.0;
        if (gHair) {
            // Strands run along the texture's V axis, or else toward world up across the surface.
            vec3 across = uUpDir.xyz - n * dot(uUpDir.xyz, n);
            if (dot(across, across) < 1e-6) across = cross(n, vec3(1.0, 0.0, 0.0));
            gHairT = hasFrame ? safeNormalize(bUnit, uUpDir.xyz)
                              : safeNormalize(across, vec3(0.0, 1.0, 0.0));
        }
        vec3 albedo;
        if (useConstantColor != 0 && mode != 2) albedo = uConstantColor.rgb;
        else if (mode == 1) albedo = shaderDiffuse().rgb;
        else if (mode == 2 && uCombinerExprRef >= 0) albedo = EvalOperand(uCombinerExprRef).rgb;
        else albedo = STAGE(0).rgb;
        if ((mode == 0 || mode == 1) && (uCombineInfo.w & 1) != 0) {
            albedo = clamp(albedo * STAGE(2).rgb, 0.0, 1.0);
        }
        lighting = computePbrLighting(n, nGeo, albedo, roughness, metallic, skinMask, pbrSpec) * ao;
        bool hasCube = any(notEqual(uTexValid[0] * uTexIsCube[0], ivec4(0))) ||
                       any(notEqual(uTexValid[1] * uTexIsCube[1], ivec4(0)));
        bool isOverlay = (uCombineInfo.w & 128) != 0;
        bool menuPreview = (uCombineInfo.w & 256) != 0;
        bool isLit = (uLightFlags.x != 0 || uLightFlags.y != 0 || uLightFlags.w != 0 || (uCombineInfo.w & 16) != 0);
        bool studioOrLit = isLit || menuPreview;
        // On menu previews, do not crush conductor reflections with a low dielectric SpecularScale
        // (e.g. SpecularScale=0.35), because diffuse vanishes as metallic -> 1.0.
        float effSpecScale = menuPreview ? mix(specScale, max(specScale, 1.0), metallic) : specScale;
        vec3 menuBaseTint = (menuPreview && (uCombineInfo.w & 16) == 0)
            ? ((useVertexColor != 0 && (uCombineInfo.z & 1) == 0) ? vColor.rgb : vec3(1.0))
            : vec3(1.0);
        // Preserve true black vertex-color fadeouts on UE1 baked draws while still allowing dim
        // recessed eyes (e.g. vColor >= 0.02) to receive ambient lift.
        float bakedFade = (!menuPreview && (uCombineInfo.w & 16) != 0 && useVertexColor != 0 &&
                           (uCombineInfo.z & 1) == 0)
            ? clamp(max(max(vColor.r, vColor.g), vColor.b) * 32.0, 0.0, 1.0)
            : 1.0;
        pbrSpec *= effSpecScale * ao;
        // EyeAmbientLift: recessed eye sockets keep a minimum of light on opaque/alpha surfaces.
        if (studioOrLit && !isOverlay && (blendMode == 0 || blendMode == 2) && uCharParams0.z > 0.0) {
            lighting = max(lighting, vec3(gLayerWeight * uCharParams0.z * max(ao, 0.65) * bakedFade) * menuBaseTint);
        }
        if (studioOrLit && !isOverlay && uFxParams.w > 0.0 && !hasCube && (blendMode == 0 || blendMode == 2)) {
            vec3 V = safeNormalize(-vRelWorldPos, n);
            vec3 F = envBrdf(mix(vec3(0.04), albedo, metallic), roughness, max(dot(n, V), 1e-4),
                             albedo, metallic);
            float band = mix(0.05, 0.5, roughness);
            vec3 R = reflect(-V, n);
            vec3 env = mix(vec3(menuPreview ? 0.50 : 0.45), vec3(menuPreview ? 1.05 : 1.0),
                           smoothstep(-band, band, dot(R, uUpDir.xyz)));
            vec3 keyDir = safeNormalize(uUpDir.xyz * 0.85 + V * 0.35, uUpDir.xyz);
            float lobe = pow(max(dot(R, keyDir), 0.0), mix(18.0, 2.0, roughness))
                       * (1.0 - roughness) * 0.45;
            env += vec3(1.0) * lobe;
            float baseLuma = dot(lighting, vec3(0.2126, 0.7152, 0.0722));
            float level = menuPreview
                ? mix(max(baseLuma, 0.25), max(baseLuma, 0.98), metallic)
                : max(baseLuma, 0.12 * bakedFade);
            pbrSpecExtra += env * F * level * uFxParams.w * effSpecScale * ao * menuBaseTint;
            float fLuma = clamp(dot(F, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
            lighting *= max(1.0 - fLuma * uFxParams.w * min(effSpecScale, 1.0), 0.0);
        } else if (menuPreview && !isOverlay && !hasCube && (blendMode == 0 || blendMode == 2) &&
                   metallic > 0.0) {
            // Studio softbox cyclorama bounce keeps brushed/satin metals luminous when AmbientIBL is off,
            // gated identically to AmbientIBL so cubemap/overlay materials never double-reflect.
            vec3 V = safeNormalize(-vRelWorldPos, n);
            float nv = max(dot(n, V), 1e-4);
            float rough = clamp(roughness, 0.045, 1.0);
            vec3 f0 = mix(vec3(0.04), albedo, metallic);
            mat3 invViewRot = transpose(mat3(uView));
            float rightSign = (uProj[0][0] < 0.0) ? -1.0 : 1.0;
            float upSign = (uProj[1][1] < 0.0) ? -1.0 : 1.0;
            vec3 camRight = safeNormalize(invViewRot * vec3(rightSign, 0.0, 0.0), vec3(1.0, 0.0, 0.0));
            vec3 camUp = safeNormalize(invViewRot * vec3(0.0, upSign, 0.0), vec3(0.0, 0.0, 1.0));
            vec3 keyDir = safeNormalize(V * 0.72 + camRight * 0.48 + camUp * 0.50, V);
            vec3 r = reflect(-V, n);
            float skyT = smoothstep(-0.45, 0.55, dot(r, camUp));
            vec3 softbox = mix(vec3(0.45, 0.46, 0.50), vec3(1.05, 1.08, 1.12), skyT);
            float keyLobe = pow(max(dot(r, keyDir), 0.0), mix(14.0, 2.5, rough))
                          * (1.0 - 0.5 * rough) * 0.35;
            softbox += vec3(1.0, 0.97, 0.93) * keyLobe;
            vec3 fEnv = envBrdf(f0, rough, nv, albedo, metallic);
            pbrSpecExtra += softbox * fEnv * metallic * menuBaseTint * effSpecScale * ao;
        }
        if (gCoat > 0.0 && !isOverlay && !hasCube && (blendMode == 0 || blendMode == 2) &&
            ((studioOrLit && uFxParams.w > 0.0) || menuPreview)) {
            // The clear coat mirrors the surroundings over whatever lies under it.
            vec3 V = safeNormalize(-vRelWorldPos, n);
            float nv = max(dot(n, V), 1e-4);
            float band = mix(0.05, 0.5, gCoatRough);
            float sky = smoothstep(-band, band, dot(reflect(-V, n), uUpDir.xyz));
            float level = max(dot(lighting, vec3(0.2126, 0.7152, 0.0722)),
                              menuPreview ? 0.25 : (0.12 * bakedFade));
            pbrSpecExtra += mix(vec3(0.45), vec3(1.05), sky) * level * gCoat
                          * envBrdf(vec3(0.04), gCoatRough, nv, vec3(1.0), 0.0)
                          * effSpecScale * ao * menuBaseTint;
        }
        if (studioOrLit && (uFxParams.w > 0.0 || menuPreview) && !isOverlay && !hasCube &&
            (blendMode == 0 || blendMode == 2) && dot(uCharParams1.xyz, vec3(1.0)) > 0.0) {
            // Gentle cloth sheen at grazing angles from the ambient light.
            vec3 V = safeNormalize(-vRelWorldPos, n);
            float nv = max(dot(n, V), 1e-4);
            float luma = dot(lighting, vec3(0.2126, 0.7152, 0.0722));
            float sheenFloor = 0.05 * bakedFade * ao * dot(menuBaseTint, vec3(0.2126, 0.7152, 0.0722));
            pbrSpecExtra += uCharParams1.xyz * pow(clamp(1.0 - nv, 0.0, 1.0), 3.0) * 0.25
                          * gLayerWeight * max(luma, sheenFloor);
        }
        if (studioOrLit && !isOverlay && (blendMode == 0 || blendMode == 2) && dot(uRimParams.xyz, vec3(1.0)) > 0.0) {
            vec3 V = safeNormalize(-vRelWorldPos, n);
            float nv = max(dot(n, V), 1e-4);
            // lighting already includes ao; keep ao applied once (including the dark-room floor).
            // During menu preview, scale the dark-room floor by menuBaseTint so black vertex-color
            // fadeouts never leave a grazing rim silhouette.
            float luma = dot(lighting, vec3(0.2126, 0.7152, 0.0722));
            float rimFloor = menuPreview
                ? (0.05 * ao * dot(menuBaseTint, vec3(0.2126, 0.7152, 0.0722)))
                : (0.05 * ao * bakedFade);
            vec3 rimTerm = uRimParams.xyz * pow(clamp(1.0 - nv, 0.0, 1.0), uRimParams.w)
                         * max(luma, rimFloor);
            pbrSpecExtra += rimTerm;
        }
    }
#else
    sampleStages();
    if (!lightsFirst) runCombineNodes();
    lighting = (mode >= 5) ? vec3(1.0) : computeLighting();
#endif
)GLSL" R"GLSL(
    float vertAlpha = (useVertexColor != 0 && (uCombineInfo.z & 2) == 0) ? vColor.a : 1.0;
    if (lightsFirst) {
        gFirstLight = vec4(lighting, vertAlpha);
        if (uViewFlags.w == 1 && (blendMode == 0 || blendMode == 2)) gCombineMax.rgb = vec3(16.0);
        runCombineNodes();
        lighting = vec3(1.0);
        vertAlpha = 1.0;
    }
    vec4 outColor = vec4(1.0);
    float cutAlpha = 1.0; // texture/opacity alpha only, so fading or tinting never cuts hair away
    bool hole = false;    // discarded at the end: fetches after a discard have no defined mip
    // Stock keeps one constant color per material: the ColorModifier's, or the global color when
    // that was set after it. Materials without a ColorModifier ignore the global color.
    vec4 colorMod = (uObjectFlags.w != 0) ? uGlobalColor : uColorModTint;
    // What this draw leaves to the other passes of a Shader: 1 surface, 2 specular, 4 glow.
    int leaveOut = (uCombineInfo.z >> 9) & 7;
    if ((uCombineInfo.z & 4) != 0 && uLightFlags.z != 0 && mode < 5 && (leaveOut & 1) == 0) {
        colorMod.rgb *= 2.0;
    }
    bool ue1Detail = (uCombineInfo.w & 8) != 0;
    // Full brightness, PBR specular aside. Only a glow with an EmissiveScale goes above white.
    const vec3 white = vec3(1.0);
    vec3 top = white;

    if (mode == 0) {
        vec4 base = (useConstantColor != 0) ? uConstantColor : STAGE(0);
        if ((uCombineInfo.w & 1) != 0) {
            base.rgb *= STAGE(2).rgb;
        }
        float alpha = (STAGE_VALID(1) != 0 || STAGE_HAS_CONST(1) != 0) ? STAGE(1).a : base.a;
        cutAlpha = alpha;
        vec3 diffLit = base.rgb * lighting;
        // Stock tints before the detail. The tint comes later here, so the light stops where the
        // tinted color does. UE1 multiplies everything first.
        vec3 k = max(colorMod.rgb, vec3(1.0));
        if (!ue1Detail) diffLit = capStage(diffLit * k, white) / k;
        diffLit = applyDetail(diffLit);
        outColor = vec4(diffLit, alpha * vertAlpha);
        if ((uCombineInfo.w & 4096) != 0) {
            // UE1 ShaderAlphaHUD: more contrast, and bright parts cover what is behind them.
            hole = base.a < 0.01;
            outColor.rgb = pow(base.rgb, vec3(1.3)) * 1.3 * vColor.rgb;
            outColor.a = min(max(max(base.r, base.g), base.b) * 1.25, 1.0) *
                         max(max(vColor.r, vColor.g), vColor.b);
        }
    } else if (mode == 1) {
        vec4 diff = (useConstantColor != 0) ? uConstantColor : shaderDiffuse();
        // UE1 uses Shader mode for emissive sidecars. Stage 2 is still the macro texture.
        if ((uCombineInfo.w & 1) != 0) {
            diff.rgb *= STAGE(2).rgb;
        }
        float opac = hasSlot(1) ? STAGE(1).a : diff.a;
        if (uAlphaExprRef >= 0) opac = clamp(EvalOperand(uAlphaExprRef).a, 0.0, 1.0);
        vec3 spec = vec3(0.0);
        if (uSpecularExprRef >= 0) spec = EvalOperand(uSpecularExprRef).rgb;
        else if (hasSlot(2)) spec = STAGE(2).rgb;
        float specMask = hasSlot(3) ? STAGE(3).a : 1.0;
        if (uSpecMaskExprRef >= 0) specMask = EvalOperand(uSpecMaskExprRef).a;
        bool lit4 = uSelfIllumExprRef >= 0 || hasSlot(4);
        vec3 selfIllum = vec3(0.0);
        if (uSelfIllumExprRef >= 0) selfIllum = EvalOperand(uSelfIllumExprRef).rgb;
        else if (hasSlot(4)) selfIllum = STAGE(4).rgb;
        float selfIllumMask = lit4 ? (hasSlot(5) ? STAGE(5).a : 1.0) : 0.0;
        if (lit4 && uGlowMaskExprRef >= 0) selfIllumMask = EvalOperand(uGlowMaskExprRef).a;
        float emMask = (uFxParams2.y > 0.0) ? clamp(selfIllumMask, 0.0, 1.0) : 0.0;
        if (emMask > 0.0) {
            selfIllum *= uFxParams2.y;
        }
        vec3 glowTop = vec3(max(uFxParams2.y, 1.0));
        // Stock lays these over each other: lit surface, glow, detail, specular. A glow that needs
        // a pass of its own is the only one to get the detail. UE1's detail belongs to the surface.
        vec3 detail = applyDetail(white); // a factor, wherever it goes
        vec3 lit = diff.rgb * lighting;
        if (ue1Detail) lit *= detail;
        lit = capStage(lit, white);
        bool detailOnGlow = (uCombineInfo.z & 4096) != 0;
        bool detailOnTop = !ue1Detail && !detailOnGlow;
        if (detailOnGlow) selfIllum = capStage(selfIllum * detail, glowTop);
        if ((leaveOut & 4) == 0) {
            lit = mix(lit, selfIllum, emMask);
            // The room a boosted glow has above white follows the detail on top of it.
            vec3 glow = detailOnTop ? clamp(selfIllum * detail, vec3(0.0), glowTop) : selfIllum;
            top = max(mix(white, glow, emMask), white);
        }
        if (detailOnTop) lit = capStage(lit * detail, top);
        if ((leaveOut & 2) == 0) {
            if (modulateSpecular2X != 0 && (uSpecularExprRef >= 0 || hasSlot(2))) {
                // Stock ModulateSpecular2X multiplies all of that by the specular input at 2X
                // (OpenGLDrv SetShaderMaterial: GL_MODULATE, RGB scale 2), without its mask.
                if (uViewFlags.w != 1) lit = clamp(lit, vec3(0.0), top);
                lit *= mix(vec3(1.0), spec * 2.0, reflDamp);
            } else {
                // Never lit: stock does not read PerformLightingOnSpecularPass.
                lit += spec * specMask * reflDamp;
            }
        }
        lit = capStage(lit, top);
        cutAlpha = opac;
        if ((leaveOut & 1) == 0) {
            outColor = vec4(lit, opac * vertAlpha);
        } else {
            colorMod = vec4(1.0);
            if ((leaveOut & 4) == 0) {
                top = glowTop;
                outColor = vec4(selfIllum, emMask * opac);
            } else if (modulateSpecular2X != 0) {
                outColor = vec4(mix(vec3(0.5), spec, reflDamp), 1.0); // the blend doubles it
            } else {
                outColor = vec4(spec * specMask * reflDamp, 1.0);
            }
        }
    } else if (mode == 2) {
        vec4 c;
        if (uCombinerExprRef >= 0) {
            c = EvalOperand(uCombinerExprRef);
        } else {
            int flags = combineFlags | (modulate2X != 0 ? 2 : 0) | (modulate4X != 0 ? 4 : 0);
            c = clamp(combineMaterials(combineOp, alphaOp, flags, STAGE(0), STAGE(1), STAGE(2)),
                      vec4(0.0), gCombineMax);
        }

        cutAlpha = c.a;
        outColor = vec4(capStage(c.rgb * lighting, white), c.a * vertAlpha);
    } else if (mode == 3) {
        outColor = vec4(lighting, 1.0);
    } else if (mode == 4) {
        // Terrain: stage[0] diffuse with vStageUV[0], stage[1] alpha weight with aTexCoord0.
        vec4 diff = STAGE(0);
        float alpha = (STAGE_VALID(1) != 0 && STAGE_IS_CUBE(1) == 0) ? texture(uTex2D[1], vLightBaseUV.zw).a : diff.a;
        vec3 terrainRgb = capStage(diff.rgb * lighting, white);
        if (STAGE_VALID(4) != 0 && uFxParams2.y > 0.0) {
            vec3 glow = STAGE(4).rgb * uFxParams2.y;
            terrainRgb += glow;
            top += glow;
        }
        cutAlpha = alpha;
        outColor = vec4(terrainRgb, alpha);
    } else if (mode == 5) {
        // UProjectorMaterial: unlit projected picture (stage 0, or an expression), mixed with the
        // surface's own picture if asked for. Fades by Gradient alpha (stage 1), the surface's
        // mask (stage 2), vertex alpha (static batches) and how much the surface faces it.
        vec4 proj = (uCombinerExprRef >= 0) ? EvalOperand(uCombinerExprRef) : STAGE(0);
        if ((uCombineInfo.z & (64 | 128)) != 0) {
            vec3 surface = EvalOperand(uDiffuseExprRef).rgb;
            proj.rgb = ((uCombineInfo.z & 64) != 0)
                ? clamp(2.0 * surface * proj.rgb, 0.0, 1.0)
                : mix(surface, proj.rgb, proj.a);
        }
        float fade = (useVertexColor != 0) ? vColor.a : 1.0;
        if (STAGE_VALID(0) == 0 && STAGE_HAS_CONST(0) == 0) {
            fade = 0.0;
        }
        if (STAGE_VALID(1) != 0) {
            fade *= STAGE(1).a;
        }
        if (STAGE_VALID(2) != 0) {
            fade *= STAGE(2).a;
        }
        if ((uCombineInfo.z & 32) != 0) {
            // The projector looks along column 2 of its matrix, which 2D texture movers in the
            // picture leave alone.
            vec3 axis = vec3(uTexMatrix[0][0][2], uTexMatrix[0][1][2], uTexMatrix[0][2][2]);
            float axisLenSq = dot(axis, axis);
            if (axisLenSq >= 1e-8) axis *= inversesqrt(axisLenSq);
            fade *= clamp(-dot(safeNormalize(vWorldNormal, vec3(0.0, 0.0, 1.0)), axis), 0.0, 1.0);
        }
        if (STAGE_PROJECTED(0) != 0) {
            float q = projectiveRawQ(0, vStageUV[0]);
            if (!(q > 1e-6 && !isinf(q))) fade = 0.0;
        }
        fade = clamp(fade, 0.0, 1.0);
        if (blendMode == 1) {
            outColor = vec4(mix(vec3(0.5), proj.rgb * colorMod.rgb, fade), 1.0);
        } else if (blendMode == 2) {
            outColor = vec4(proj.rgb, proj.a * fade);
        } else {
            outColor = vec4(proj.rgb * fade, 1.0);
        }
        cutAlpha = outColor.a;
    } else if (mode == 6) {
        // UParticleMaterial as OpenGLDrv SetParticleMaterial combines it: never lit, tinted by the
        // vertex color or, for mesh particles (UseTFactor), by the global color.
        float vertMix = (useVertexColor != 0) ? vColor.a : 1.0;
        vec4 tint = (useVertexColor != 0) ? vColor : vec4(1.0);
        if ((uCombineInfo.z & 16) != 0) tint = uGlobalColor;
        outColor = STAGE(0);
        if ((uCombineInfo.z & 8) != 0) {
            // Vertex alpha blends this frame of the sheet into the next one; it is not the opacity.
            outColor = mix(outColor, STAGE(1), vertMix);
            outColor.rgb *= tint.rgb;
        } else if (blendMode == 1) {
            outColor = mix(tint, outColor, vertMix); // fades to the color, which is neutral gray
        } else {
            outColor *= tint;
        }
        colorMod = vec4(1.0);
    } else {
        outColor = vec4(lighting, 1.0);
    }

)GLSL" R"GLSL(
#ifdef URGL_PBR
    if ((leaveOut & 1) != 0 || blendMode == 1 || blendMode == 4 || blendMode == 5 ||
        blendMode == 7 || blendMode == 9) {
        pbrSpec = vec3(0.0);
        pbrSpecExtra = vec3(0.0);
    } else if (blendMode == 8 || blendMode == 3) {
        float premulA = clamp(outColor.a, 0.0, 1.0);
        // ue1BakedPbr (uCombineInfo.w & 16) without dynamic lights or a lightmap takes baseLight from
        // vColor.rgb, which is already premultiplied by vertex alpha on UT99 PF_Highlighted draws;
        // still fade pbrSpec by texture/opacity alpha (cutAlpha) so transparent texels never glow.
        bool bakedFromVertexColor = ((uCombineInfo.w & 16) != 0) &&
            uLightFlags.y == 0 && uLightFlags.w == 0 && mode != 3 &&
            useVertexColor != 0 && (uCombineInfo.z & 1) == 0;
        pbrSpec *= bakedFromVertexColor ? clamp(cutAlpha, 0.0, 1.0) : premulA;
        pbrSpecExtra *= premulA;
    }
#endif
    if (mode == 5 && blendMode == 1) {
        outColor.a *= colorMod.a;
    } else {
        outColor *= colorMod;
    }
    // The Neutral tone map starts from the colors stock shows, and those stop at white.
    if (uViewFlags.w == 2) outColor.rgb = min(outColor.rgb, top);
#ifdef URGL_PBR
    outColor.rgb += (pbrSpec + pbrSpecExtra) * colorMod.rgb;
#endif

    float alphaCutout = uMatParams.z;
    // Derivatives are taken for every pixel, outside any branch that could diverge.
    float cutFw = fwidth(cutAlpha);
    float outFw = fwidth(outColor.a);
    if ((uCombineInfo.w & 8192) != 0) {
        // Smooth cutout edges over about one pixel. Flat alpha keeps the strict stock cutoff.
        float cov = 1.0;
        if (alphaTest != 0) {
            if (isnan(outColor.a) || alphaRef >= 1.0 || outColor.a <= 0.0) {
                cov = 0.0;
            } else if (outFw <= 1e-4) {
                cov = float(outColor.a > alphaRef);
            } else if (alphaRef <= 0.0) {
                cov = clamp(outColor.a / outFw, 0.0, 1.0);
            } else {
                float cut = alphaRef + 0.5 / 255.0;
                cov = clamp((outColor.a - cut) / outFw + 0.5, 0.0, 1.0);
            }
        }
        if (alphaCutout > 0.0) {
            if (isnan(cutAlpha) || alphaCutout >= 1.0 || cutAlpha <= 0.0) {
                cov = 0.0;
            } else if (cutFw <= 1e-4) {
                cov = min(cov, float(cutAlpha > alphaCutout));
            } else {
                cov = min(cov, clamp((cutAlpha - alphaCutout) / cutFw + 0.5, 0.0, 1.0));
            }
        }
        outColor.a = cov;
        hole = (cov <= 0.001);
    } else {
        // stock: glAlphaFunc(GL_GREATER)
        if (alphaTest != 0 && (isnan(outColor.a) || outColor.a <= alphaRef)) {
            hole = true;
        }
        if (alphaCutout > 0.0 && (isnan(cutAlpha) || cutAlpha <= alphaCutout)) {
            hole = true;
        }
    }

#ifdef URGL_PBR
    if ((uCombineInfo.w & 256) != 0 && uViewFlags.w == 0) {
        float luma = dot(max(outColor.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
        if (luma > 0.85) {
            outColor.rgb /= (1.0 + (luma - 0.85));
        }
    }
#endif
    float hi = (uViewFlags.w != 0 && (blendMode == 0 || blendMode == 2)) ? 16.0 : 1.0;
    outColor = vec4(clamp(outColor.rgb, 0.0, hi), clamp(outColor.a, 0.0, 1.0));

    // UE1 per-surface FogMap (stage 3) and per-vertex Gouraud/Tile fog (vSpecular).
    if ((uCombineInfo.w & 2) != 0) {
        vec4 fm = STAGE(3);
        outColor.rgb = applyLayeredFog(outColor.rgb, outColor.a, blendMode, fm, hi);
    }
    if ((uCombineInfo.w & 4) != 0) {
        outColor.rgb = applyLayeredFog(outColor.rgb, outColor.a, blendMode, vSpecular, hi);
    }

    if (fogEnabled != 0) {
        float denom = max(fogEnd - fogStart, 1e-4);
        float fogFactor = clamp((abs(vFogDepth) - fogStart) / denom, 0.0, 1.0);
        vec3 fogRgb = uFogColor.rgb;
        if (blendMode == 4 || blendMode == 5 || blendMode == 6 || blendMode == 9) {
            fogRgb = vec3(0.0);
        } else if (blendMode == 1) {
            fogRgb = vec3(0.5);
        } else if (blendMode == 8 || blendMode == 3) {
            fogRgb *= outColor.a; // keep transparent premultiplied texels clear
        }
        outColor.rgb = mix(outColor.rgb, fogRgb, fogFactor);
    }

#ifdef URGL_SOFT
    float k = softFade();
    if (blendMode == 3 || blendMode == 4 || blendMode == 8 || blendMode == 9) {
        outColor *= k;
    } else {
        outColor.a *= k;
    }
#endif

    if (hole) discard;
    fragColor = outColor;
#ifdef URGL_SSR
    gbuf = ssrGbuf;
#endif
}
)GLSL";

const char* kPostVertexShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) out vec2 vUV;

void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    vUV = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

// Stock UT2004 Brightness/Contrast/Gamma, with optional additive bloom and ACES/AgX tone mapping.
// The UT99 469 builds set URGL_UT99_469 and get the brightness curve of that game instead.
const char* kCompositeFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uScene;
layout(binding = 1) uniform sampler2D uBloom;
// uParams[0]: brightness, contrast, gamma, bloomIntensity
// uParams[1]: toneMapMode (0=off, 1=ACES, 2=AgX, 3=Neutral), exposure, reserved, reserved
// uParams[2]: bloom clip rect in framebuffer pixels (minX, minY, maxX, maxY)
layout(location = 0) uniform vec4 uParams[3];

// NaN/Inf from an HDR target would smear through bloom and tone math.
vec3 sanitizeNonNeg(vec3 c, float hi) {
    c = mix(c, vec3(0.0), isnan(c));
    c = mix(c, vec3(0.0), isinf(c));
    return clamp(c, vec3(0.0), vec3(hi));
}

// Minimal AgX tone mapping (Benjamin Wrensch / IOLITE, MIT License; based on Troy Sobotka's AgX).
// Takes linear scene-referred RGB and returns display-encoded RGB in [0, 1].
vec3 agxDefaultContrastApprox(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

vec3 agxToneMap(vec3 val) {
    const mat3 agxMat = mat3(
        0.842479062253094, 0.0423282422610123, 0.0423756549057051,
        0.0784335999999992, 0.878468636469772, 0.0784336,
        0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const mat3 agxMatInv = mat3(
        1.19687900512017, -0.0528968517574562, -0.0529716355144438,
        -0.0980208811401368, 1.15190312990417, -0.0980434501171241,
        -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    const float minEv = -12.47393;
    const float maxEv = 4.026069;

    vec3 lin = agxMat * max(val, vec3(0.0));
    vec3 ev = clamp(log2(max(lin, vec3(1e-10))), minEv, maxEv);
    vec3 u = (ev - minEv) / (maxEv - minEv);
    vec3 agx = clamp(agxDefaultContrastApprox(u), 0.0, 1.0);
    // Smooth zero-anchored shadow toe prevents agxDefaultContrastApprox's negative
    // constant offset and minEv floor from crushing dark sRGB shadows to pure black,
    // while keeping AgX's exact midtone/highlight curve unchanged for lin >= 0.018.
    vec3 toe = 0.78 * pow(max(lin, vec3(1e-10)), vec3(1.0 / 2.2));
    toe = mix(vec3(0.0), toe, greaterThan(lin, vec3(0.0)));
    vec3 mapped = mix(toe, agx, smoothstep(vec3(0.0008), vec3(0.018), lin));
    return clamp(agxMatInv * mapped, 0.0, 1.0);
}

// Stock-matched Neutral HDR rolloff: 1:1 passthrough up to knee (linear 0.72 ~= sRGB 0.86),
// smooth C1 highlight compression above knee with gentle desaturation.
vec3 neutralToneMap(vec3 x) {
    const float knee = 0.72;
    float peak = max(x.r, max(x.g, x.b));
    if (peak > knee) {
        float d = 1.0 - knee;
        float newPeak = 1.0 - (d * d) / (peak + d - knee);
        x *= (newPeak / peak);
        float g = 1.0 / (1.0 + 0.15 * (peak - newPeak));
        x = mix(vec3(newPeak), x, g);
    }
    return pow(clamp(x, 0.0, 1.0), vec3(1.0 / 2.2));
}

void main() {
    float uBrightness = uParams[0].x;
    float uContrast = uParams[0].y;
    float uGamma = uParams[0].z;
    float uBloomIntensity = clamp(uParams[0].w, 0.0, 4.0);
    int toneMode = int(uParams[1].x + 0.5);
    float exposure = max(uParams[1].y, 0.0);
    float bloomScale = uBloomIntensity;
    if (gl_FragCoord.x < uParams[2].x || gl_FragCoord.x > uParams[2].z ||
        gl_FragCoord.y < uParams[2].y || gl_FragCoord.y > uParams[2].w) {
        bloomScale = 0.0;
    }

    vec3 rgb = sanitizeNonNeg(texture(uScene, vUV).rgb, 16.0);
    if (toneMode == 0) {
        if (bloomScale > 0.0) {
            rgb += sanitizeNonNeg(texture(uBloom, vUV).rgb, 16.0) * bloomScale;
        }
        rgb = clamp(rgb, 0.0, 1.0);
    } else {
        vec3 lin = pow(max(rgb, vec3(0.0)), vec3(2.2));
        if (bloomScale > 0.0) {
            lin += sanitizeNonNeg(texture(uBloom, vUV).rgb, 64.0) * bloomScale;
        }
        vec3 x = clamp(lin * exposure, vec3(0.0), vec3(64.0));
        if (toneMode == 1) {
            x = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14);
            rgb = pow(clamp(x, 0.0, 1.0), vec3(1.0 / 2.2));
        } else if (toneMode == 2) {
            rgb = agxToneMap(x);
        } else if (toneMode == 3) {
            rgb = neutralToneMap(x);
        }
        rgb = clamp(rgb, 0.0, 1.0);
    }

)GLSL"
#if defined(URGL_UT99_469)
R"GLSL(
    // Above 1, w lifts dark and medium colours and leaves full ones alone, so nothing burns out.
    // Below 1 it scales every colour down. uContrast has no meaning in this game.
    float w = clamp(2.0 * uBrightness, 0.0, 3.0);
    float m = max(rgb.r, max(rgb.g, rgb.b));
    if (w > 1.0) {
        rgb = min(rgb * (1.0 + (1.0 - m) * (w - 1.0)), 1.0);
    } else {
        rgb *= w;
    }
    rgb = clamp(rgb, 0.0, 1.0);
)GLSL"
#else
R"GLSL(    float C = mix(0.25, 1.75, uContrast);
    rgb = clamp((rgb - 0.5) * C + uBrightness, 0.0, 1.0);
)GLSL"
#endif
R"GLSL(    rgb = pow(rgb, vec3(1.0 / max(uGamma, 0.05)));
    fragColor = vec4(rgb, 1.0);
}
)GLSL";

const char* kBrightFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uScene;
layout(location = 0) uniform vec4 uParams; // x = threshold, y = linearize (0 or 1)

vec3 sanitizeNonNeg(vec3 c, float hi) {
    c = mix(c, vec3(0.0), isnan(c));
    c = mix(c, vec3(0.0), isinf(c));
    return clamp(c, vec3(0.0), vec3(hi));
}

void main() {
    vec3 rgb = sanitizeNonNeg(texture(uScene, vUV).rgb, 16.0);
    float threshold = max(uParams.x, 0.0);
    if (uParams.y > 0.5) {
        rgb = min(pow(max(rgb, vec3(0.0)), vec3(2.2)), vec3(64.0));
        threshold = pow(threshold, 2.2);
    }
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    float keep = max(peak - threshold, 0.0) / max(peak, 1e-4);
    fragColor = vec4(rgb * keep, 1.0);
}
)GLSL";

// Separable 9-tap Gaussian folded into 5 bilinear fetches.
const char* kBlurFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uSource;
layout(location = 0) uniform vec4 uParams; // xy = texel step along the blur axis

void main() {
    vec2 inner = uParams.xy * 1.3846153846;
    vec2 outer = uParams.xy * 3.2307692308;
    vec3 sum = texture(uSource, vUV).rgb * 0.2270270270;
    sum += (texture(uSource, vUV + inner).rgb + texture(uSource, vUV - inner).rgb) * 0.3162162162;
    sum += (texture(uSource, vUV + outer).rgb + texture(uSource, vUV - outer).rgb) * 0.0702702703;
    fragColor = vec4(sum, 1.0);
}
)GLSL";

// Where a later GTAO pass of the same frame has work to do: one pixel per block of 8x8, not 0 if the
// depth of any pixel in it changed since the pass before. The blocks are small on purpose. One big
// loop over a whole tile read memory in such a scattered way that it cost more than it saved.
const char* kGtaoBlockFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uDepth;
layout(binding = 1) uniform sampler2D uAppliedDepth; // scene depth at the previous pass

void main() {
    vec2 texel = 1.0 / vec2(max(textureSize(uDepth, 0), ivec2(1)));
    ivec2 block = ivec2(gl_FragCoord.xy) * 8;
    vec4 change = vec4(0.0);
    for (int y = 1; y < 8; y += 2) {
        for (int x = 1; x < 8; x += 2) {
            vec2 uv = vec2(block + ivec2(x, y)) * texel; // where four pixels meet
            vec4 now = textureGather(uDepth, uv);
            vec4 before = textureGather(uAppliedDepth, uv);
            change = max(change, abs(now - before));
        }
    }
    fragColor = vec4(any(greaterThan(change, vec4(0.0))) ? 1.0 : 0.0);
}
)GLSL";

// The same for tiles of 4x4 blocks, 32x32 pixels.
const char* kGtaoMarkFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uBlocks;

void main() {
    vec2 texel = 1.0 / vec2(max(textureSize(uBlocks, 0), ivec2(1)));
    ivec2 tile = ivec2(gl_FragCoord.xy) * 4;
    vec4 low = max(textureGather(uBlocks, vec2(tile + ivec2(1, 1)) * texel),
                   textureGather(uBlocks, vec2(tile + ivec2(3, 1)) * texel));
    vec4 high = max(textureGather(uBlocks, vec2(tile + ivec2(1, 3)) * texel),
                    textureGather(uBlocks, vec2(tile + ivec2(3, 3)) * texel));
    fragColor = vec4(any(greaterThan(max(low, high), vec4(0.0))) ? 1.0 : 0.0);
}
)GLSL";

// Half-res depth-based Ground-Truth Ambient Occlusion (GTAO): 2 slices x 4 steps per side,
// 4x4 spatial rotation, nearest-depth neighbour normal reconstruction. Outputs RG = (ao, linZ).
const char* kGtaoFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uDepth;
layout(binding = 1) uniform sampler2D uMark;
layout(location = 0) uniform mat4 uP;
layout(location = 4) uniform vec4 uParams; // x = radius, y = fullW, z = fullH
layout(location = 5) uniform vec4 uMarkUv; // xy = scale from vUV to uMark, 0 = whole screen

const float kPi = 3.14159265359;
const float kHalfPi = 1.57079632679;

float fastAcos(float x) {
    float ax = abs(x);
    float r = (-0.156583 * ax + 1.570796) * sqrt(max(1.0 - ax, 0.0));
    return (x >= 0.0) ? r : (3.14159265 - r);
}

vec3 safeNormalize(vec3 v, vec3 fallback) {
    float lenSq = dot(v, v);
    return (!isnan(lenSq) && !isinf(lenSq) && lenSq > 1e-8) ? (v * inversesqrt(lenSq)) : fallback;
}

vec3 viewPosFromDepth(vec2 uv, float d, vec2 invPxy) {
    float ndcZ = d * 2.0 - 1.0;
    float denom = ndcZ * uP[2][3] - uP[2][2];
    float z = (abs(denom) > 1e-7) ? ((uP[3][2] - ndcZ * uP[3][3]) / denom) : 1e6;
    float w = uP[2][3] * z + uP[3][3];
    vec2 ndcXY = uv * 2.0 - 1.0;
    vec2 xy = (ndcXY * w - vec2(uP[2][0], uP[2][1]) * z - vec2(uP[3][0], uP[3][1])) * invPxy;
    return vec3(xy, z);
}

// Cosine between the view direction and a depth sample as seen from pos, -1 if it does not count.
float horizonCos(vec2 uv, float d, vec3 pos, vec3 V, float R, vec2 invPxy) {
    vec3 diff = viewPosFromDepth(uv, d, invPxy) - pos;
    float lenSq = dot(diff, diff);
    bool onScreen = uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0;
    if (!(onScreen && d < 0.999999 && lenSq > 1e-6 && lenSq < R * R)) return -1.0;
    float dist = sqrt(lenSq);
    return mix(dot(diff, V) / dist - 0.015, -1.0, smoothstep(R * 0.7, R, dist));
}

void main() {
    // Smooth filtering makes a marked tile reach 16 pixels further. The blur and the upsampling
    // after it need less than 12.
    if (uMarkUv.x > 0.0 && textureLod(uMark, vUV * uMarkUv.xy, 0.0).r == 0.0) {
        fragColor = vec4(1.0, 60000.0, 0.0, 1.0);
        return;
    }

    vec2 fullSize = max(uParams.yz, vec2(1.0));
    vec2 texel = 1.0 / fullSize;
    // Snap to an exact full-res texel center so neighbour taps never alias onto the same texel.
    vec2 baseUv = (floor(vUV * fullSize) + 0.5) * texel;

    float d = textureLod(uDepth, baseUv, 0.0).r;
    if (d >= 0.999999) {
        fragColor = vec4(1.0, 60000.0, 0.0, 1.0);
        return;
    }

    float invPx = (abs(uP[0][0]) > 1e-7) ? (1.0 / uP[0][0]) : 1.0;
    float invPy = (abs(uP[1][1]) > 1e-7) ? (1.0 / uP[1][1]) : 1.0;
    vec2 invPxy = vec2(invPx, invPy);

    vec3 pos = viewPosFromDepth(baseUv, d, invPxy);
    float rawZ = abs(pos.z);
    float linZ = (rawZ > 0.0 && rawZ < 60000.0) ? rawZ : 60000.0;
    if (!(linZ > 1e-3 && linZ < 4100.0)) {
        fragColor = vec4(1.0, linZ, 0.0, 1.0);
        return;
    }

    vec2 minUv = texel * 0.5;
    vec2 maxUv = 1.0 - minUv;
    vec2 uvL = clamp(baseUv - vec2(texel.x, 0.0), minUv, maxUv);
    vec2 uvR = clamp(baseUv + vec2(texel.x, 0.0), minUv, maxUv);
    vec2 uvD = clamp(baseUv - vec2(0.0, texel.y), minUv, maxUv);
    vec2 uvU = clamp(baseUv + vec2(0.0, texel.y), minUv, maxUv);

    bool validL = (baseUv.x - texel.x >= 0.0);
    bool validR = (baseUv.x + texel.x <= 1.0);
    bool validD = (baseUv.y - texel.y >= 0.0);
    bool validU = (baseUv.y + texel.y <= 1.0);

    float dL = validL ? textureLod(uDepth, uvL, 0.0).r : 1.0;
    float dR = validR ? textureLod(uDepth, uvR, 0.0).r : 1.0;
    float dD = validD ? textureLod(uDepth, uvD, 0.0).r : 1.0;
    float dU = validU ? textureLod(uDepth, uvU, 0.0).r : 1.0;
    if ((dL >= 0.999999 && dR >= 0.999999) || (dD >= 0.999999 && dU >= 0.999999)) {
        fragColor = vec4(1.0, linZ, 0.0, 1.0);
        return;
    }

    vec3 posL = viewPosFromDepth(uvL, dL, invPxy);
    vec3 posR = viewPosFromDepth(uvR, dR, invPxy);
    vec3 posD = viewPosFromDepth(uvD, dD, invPxy);
    vec3 posU = viewPosFromDepth(uvU, dU, invPxy);

    vec3 dx = (dR < 0.999999 && (dL >= 0.999999 || abs(posR.z - pos.z) < abs(pos.z - posL.z)))
        ? (posR - pos) : (pos - posL);
    vec3 dy = (dU < 0.999999 && (dD >= 0.999999 || abs(posU.z - pos.z) < abs(pos.z - posD.z)))
        ? (posU - pos) : (pos - posD);

    vec3 n = cross(dx, dy);
    float nLenSq = dot(n, n);
    if (!(nLenSq > 1e-12) || isinf(nLenSq)) {
        fragColor = vec4(1.0, linZ, 0.0, 1.0);
        return;
    }
    n *= inversesqrt(nLenSq);
    if (dot(n, pos) > 0.0) n = -n;

    float R = max(uParams.x, 1.0);
    float screenR = min(R * abs(uP[0][0]) * 0.5 * fullSize.x / max(linZ, 1e-3), 64.0);
    if (screenR < 1.5) {
        fragColor = vec4(1.0, linZ, 0.0, 1.0);
        return;
    }

    vec3 V = safeNormalize(-pos, vec3(0.0, 0.0, 1.0));
    float signX = (uP[0][0] >= 0.0) ? 1.0 : -1.0;
    float signY = (uP[1][1] >= 0.0) ? 1.0 : -1.0;

    ivec2 pix = ivec2(gl_FragCoord.xy);
    float angleNoise = (1.0 / 16.0) * float((((pix.x + pix.y) & 3) << 2) + (pix.x & 3));
    float stepNoise = 0.25 * float((pix.y - pix.x) & 3);

    // Read all depths first. Mixed with the maths below, every read would wait for the one before.
    vec4 stepPx = max(screenR * ((vec4(0.0, 1.0, 2.0, 3.0) + stepNoise + 0.25) * 0.25), vec4(1.5));
    vec2 omegas[2];
    vec4 tapsBack[2];
    vec4 tapsAhead[2];
    for (int slice = 0; slice < 2; ++slice) {
        float phi = (float(slice) + angleNoise) * kHalfPi;
        omegas[slice] = vec2(cos(phi), sin(phi));
        for (int j = 0; j < 4; ++j) {
            vec2 off = omegas[slice] * stepPx[j] * texel;
            tapsBack[slice][j] = textureLod(uDepth, baseUv - off, 0.0).r;
            tapsAhead[slice][j] = textureLod(uDepth, baseUv + off, 0.0).r;
        }
    }

    float aoSum = 0.0;
    float flatSum = 0.0;
    for (int slice = 0; slice < 2; ++slice) {
        vec2 omega = omegas[slice];
        vec3 sliceDir = vec3(omega.x * signX, omega.y * signY, 0.0);
        vec3 orthoDir = sliceDir - dot(sliceDir, V) * V;
        float orthoLenSq = dot(orthoDir, orthoDir);
        if (!(orthoLenSq > 1e-8) || isinf(orthoLenSq)) {
            aoSum += 1.0;
            flatSum += 1.0;
            continue;
        }
        orthoDir *= inversesqrt(orthoLenSq);
        vec3 axis = cross(orthoDir, V);
        vec3 projN = n - axis * dot(n, axis);
        float projNLen = length(projN);
        if (projNLen <= 1e-5) {
            aoSum += 1.0;
            flatSum += 1.0;
            continue;
        }
        float cosGamma = clamp(dot(projN, V) / projNLen, -1.0, 1.0);
        float gamma = (dot(projN, orthoDir) >= 0.0 ? 1.0 : -1.0) * fastAcos(cosGamma);
        float sinGamma = sin(gamma);

        float maxCos1 = -1.0; // -omega side
        float maxCos2 = -1.0; // +omega side
        for (int j = 0; j < 4; ++j) {
            vec2 off = omega * stepPx[j] * texel;
            maxCos1 = max(maxCos1, horizonCos(baseUv - off, tapsBack[slice][j], pos, V, R, invPxy));
            maxCos2 = max(maxCos2, horizonCos(baseUv + off, tapsAhead[slice][j], pos, V, R, invPxy));
        }

        float h1 = clamp(-fastAcos(clamp(maxCos1, -1.0, 1.0)), gamma - kHalfPi, gamma + kHalfPi);
        float h2 = clamp( fastAcos(clamp(maxCos2, -1.0, 1.0)), gamma - kHalfPi, gamma + kHalfPi);
        float i1 = 0.25 * (cosGamma + 2.0 * h1 * sinGamma - cos(2.0 * h1 - gamma));
        float i2 = 0.25 * (cosGamma + 2.0 * h2 * sinGamma - cos(2.0 * h2 - gamma));
        float flatSlice = max(cosGamma + gamma * sinGamma, 1e-4);
        aoSum += projNLen * (i1 + i2);
        flatSum += projNLen * flatSlice;
    }

    float ao = clamp(aoSum / max(flatSum, 1e-4), 0.0, 1.0);
    float distFade = (1.0 - smoothstep(2000.0, 4000.0, linZ)) * smoothstep(16.0, 40.0, linZ);
    ao = mix(1.0, ao, distFade);
    fragColor = vec4(ao, linZ, 0.0, 1.0);
}
)GLSL";

// Separable depth-aware 7-tap bilateral blur for half-res GTAO (RG = ao, linZ).
const char* kGtaoBlurFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uSource;
layout(binding = 1) uniform sampler2D uMark;
layout(location = 0) uniform vec4 uParams; // xy = texel step along blur axis
layout(location = 1) uniform vec4 uMarkUv; // xy = scale from vUV to uMark, 0 = whole screen

void main() {
    if (uMarkUv.x > 0.0 && textureLod(uMark, vUV * uMarkUv.xy, 0.0).r == 0.0) {
        fragColor = vec4(1.0, 60000.0, 0.0, 1.0);
        return;
    }

    ivec2 top = max(textureSize(uSource, 0) - ivec2(1), ivec2(0));
    ivec2 p = clamp(ivec2(gl_FragCoord.xy), ivec2(0), top);
    vec2 center = texelFetch(uSource, p, 0).rg;
    float cAo = center.r;
    float cZ = center.g;
    if (cZ >= 59000.0) {
        fragColor = vec4(1.0, 60000.0, 0.0, 1.0);
        return;
    }

    ivec2 dir = ivec2(uParams.x > 0.0 ? 1 : 0, uParams.y > 0.0 ? 1 : 0);
    const float kWeights[4] = float[4](0.26, 0.19, 0.12, 0.06);
    float aoSum = cAo * kWeights[0];
    float wSum = kWeights[0];
    float invTol = 1.0 / max(cZ * 0.03, 2.0);

    for (int i = 1; i <= 3; ++i) {
        vec2 sPos = texelFetch(uSource, clamp(p + dir * i, ivec2(0), top), 0).rg;
        if (sPos.g < 59000.0) {
            float dzP = abs(sPos.g - cZ) * invTol;
            float wP = kWeights[i] * exp(-dzP * dzP);
            aoSum += sPos.r * wP;
            wSum += wP;
        }

        vec2 sNeg = texelFetch(uSource, clamp(p - dir * i, ivec2(0), top), 0).rg;
        if (sNeg.g < 59000.0) {
            float dzN = abs(sNeg.g - cZ) * invTol;
            float wN = kWeights[i] * exp(-dzN * dzN);
            aoSum += sNeg.r * wN;
            wSum += wN;
        }
    }

    fragColor = vec4(clamp(aoSum / max(wSum, 1e-5), 0.0, 1.0), cZ, 0.0, 1.0);
}
)GLSL";

// Full-res depth-aware 2x2 bilateral upsample + multiplicative GTAO apply into scene FBO.
const char* kGtaoApplyFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uAo;
layout(binding = 1) uniform sampler2D uDepth;
layout(binding = 2) uniform sampler2D uAppliedDepth; // scene depth at the previous pass
layout(binding = 3) uniform sampler2D uBlocks;       // 0 where no depth in a block of 8x8 changed
layout(location = 0) uniform mat4 uP;
// x = strength, y = 1: only where the depth changed, z = 1: uBlocks says roughly where that is
layout(location = 4) uniform vec4 uParams;

void main() {
    ivec2 fullSize = max(textureSize(uDepth, 0), ivec2(1));
    ivec2 fullPix = clamp(ivec2(gl_FragCoord.xy), ivec2(0), fullSize - ivec2(1));
    if (uParams.z > 0.5 && texelFetch(uBlocks, fullPix / 8, 0).r == 0.0) discard;
    float d = texelFetch(uDepth, fullPix, 0).r;
    bool applied = uParams.y > 0.5 && texelFetch(uAppliedDepth, fullPix, 0).r == d;
    if (d >= 0.999999 || applied) {
        fragColor = vec4(1.0);
        return;
    }

    float ndcZ = d * 2.0 - 1.0;
    float denom = ndcZ * uP[2][3] - uP[2][2];
    float rawZ = (abs(denom) > 1e-7) ? abs((uP[3][2] - ndcZ * uP[3][3]) / denom) : 60000.0;
    float fullDepth = (rawZ > 0.0 && rawZ < 60000.0) ? rawZ : 60000.0;
    if (fullDepth >= 59000.0) {
        fragColor = vec4(1.0);
        return;
    }

    vec2 halfSize = vec2(max(textureSize(uAo, 0), ivec2(1)));
    vec2 halfCoord = vUV * halfSize - 0.5;
    vec2 base = floor(halfCoord);
    vec2 frac = halfCoord - base;
    vec2 corner = (base + 1.0) / halfSize; // where the four texels meet
    vec4 aos = clamp(textureGather(uAo, corner, 0), 0.0, 1.0);
    vec4 depths = textureGather(uAo, corner, 1);
    // Order of a gather: upper left, upper right, lower right, lower left.
    vec4 w = vec4(1.0 - frac.x, frac.x, frac.x, 1.0 - frac.x) *
             vec4(frac.y, frac.y, 1.0 - frac.y, 1.0 - frac.y);
    w /= 1.0 + abs(depths - fullDepth) / max(fullDepth * 0.05, 1.0);
    w = mix(w, vec4(0.0), greaterThanEqual(depths, vec4(59000.0)));
    float aoSum = dot(aos, w);
    float wSum = dot(w, vec4(1.0));

    float ao = (wSum >= 1e-4) ? clamp(aoSum / wSum, 0.0, 1.0) : 1.0;
    float vis = clamp(1.0 - (1.0 - ao) * max(uParams.x, 0.0), 0.0, 1.0);
    fragColor = vec4(vec3(vis), 1.0);
}
)GLSL";

// Single-sample MSAA depth resolve (sample 0, matching SSR G-buffer resolve).
const char* kDepthResolveFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2DMS uMsaaDepth;

void main() {
    ivec2 top = max(textureSize(uMsaaDepth) - ivec2(1), ivec2(0));
    ivec2 p = clamp(ivec2(gl_FragCoord.xy), ivec2(0), top);
    gl_FragDepth = texelFetch(uMsaaDepth, p, 0).r;
}
)GLSL";

// Single-sample MSAA G-buffer resolve (sample 0, matching depth resolve; no averaging).
const char* kSsrResolveFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2DMS uMsaaGbuf;

void main() {
    ivec2 top = max(textureSize(uMsaaGbuf) - ivec2(1), ivec2(0));
    ivec2 p = clamp(ivec2(gl_FragCoord.xy), ivec2(0), top);
    fragColor = texelFetch(uMsaaGbuf, p, 0);
}
)GLSL";

// Half-res Screen-Space Reflections trace: 28 quadratic steps + 4 binary refinement steps.
const char* kSsrTraceFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outHit;
layout(binding = 0) uniform sampler2D uColor;
layout(binding = 1) uniform sampler2D uDepth;
layout(binding = 2) uniform sampler2D uGbuf;
layout(location = 0) uniform mat4 uP;
layout(location = 4) uniform vec4 uParams; // x = maxDist, y = maxRoughness, z = strength

vec3 safeNormalize(vec3 v, vec3 fallback) {
    float lenSq = dot(v, v);
    return (!isnan(lenSq) && !isinf(lenSq) && lenSq > 1e-8) ? (v * inversesqrt(lenSq)) : fallback;
}

vec3 viewPos(vec2 uv) {
    float d = textureLod(uDepth, uv, 0.0).r;
    float ndcZ = d * 2.0 - 1.0;
    float denom = ndcZ * uP[2][3] - uP[2][2];
    float z = (abs(denom) > 1e-7) ? ((uP[3][2] - ndcZ * uP[3][3]) / denom) : 1e6;
    float w = uP[2][3] * z + uP[3][3];
    float px = (abs(uP[0][0]) > 1e-7) ? uP[0][0] : 1.0;
    float py = (abs(uP[1][1]) > 1e-7) ? uP[1][1] : 1.0;
    vec2 xy = ((uv * 2.0 - 1.0) * w - vec2(uP[2][0], uP[2][1]) * z - vec2(uP[3][0], uP[3][1]))
              / vec2(px, py);
    return vec3(xy, z);
}

vec3 octDecode(vec2 e) {
    e = e * 2.0 - 1.0;
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    float t = max(-n.z, 0.0);
    n.xy += vec2(n.x >= 0.0 ? -t : t, n.y >= 0.0 ? -t : t);
    return safeNormalize(n, vec3(0.0, 0.0, 1.0));
}

// >0 when the ray point q is behind the stored depth surface at its projected screen UV.
float behind(vec3 q, out vec2 uv) {
    vec4 c = uP * vec4(q, 1.0);
    uv = vec2(-1.0);
    if (c.w <= 1e-4) return -1.0;
    uv = (c.xy / c.w) * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return -1.0;
    if (textureLod(uDepth, uv, 0.0).r >= 0.999999) return -1.0;
    return abs(q.z) - abs(viewPos(uv).z);
}

void main() {
    outHit = vec4(0.0);
    vec4 g = textureLod(uGbuf, vUV, 0.0);
    if (g.a < 0.2 || textureLod(uDepth, vUV, 0.0).r >= 0.999999) return;

    vec3 p = viewPos(vUV);
    vec3 n = octDecode(g.rg);
    vec3 I = safeNormalize(p, vec3(0.0, 0.0, -1.0));
    vec3 R = reflect(I, n);
    vec3 o = p + n * max(1.0, abs(p.z) * 0.002);

    float prev = 0.0;
    float prevDiff = -1.0;
    for (int i = 1; i <= 28; ++i) {
        float f = float(i) / 28.0;
        float t = uParams.x * f * f;
        vec2 uv;
        float diff = behind(o + R * t, uv);
        float thickness = max(12.0, max(t * 0.15, (t - prev) * 1.5));
        if (prevDiff <= 0.0 && diff > 0.0 && diff < thickness) {
            float lo = prev;
            float hi = t;
            for (int j = 0; j < 4; ++j) {
                float mid = 0.5 * (lo + hi);
                vec2 m;
                if (behind(o + R * mid, m) > 0.0) hi = mid;
                else lo = mid;
            }
            float finalDiff = behind(o + R * hi, uv);
            if (any(lessThan(uv, vec2(0.0))) || finalDiff <= 0.0 || finalDiff >= thickness) return;
            vec2 edge = smoothstep(vec2(0.0), vec2(0.1), min(uv, 1.0 - uv));
            float isMetal = (g.a > 0.8) ? 1.0 : 0.0;
            float f0 = mix(0.04, 0.7, isMetal);
            float w = f0 + (1.0 - f0) * pow(1.0 - clamp(dot(-I, n), 0.0, 1.0), 5.0);
            w *= edge.x * edge.y * (1.0 - f)
               * (1.0 - smoothstep(0.5 * uParams.y, uParams.y, g.b))
               * (1.0 - smoothstep(0.2, 0.6, dot(R, -I)))
               * clamp(uParams.z, 0.0, 1.0);
            w = clamp(w, 0.0, 1.0);
            vec3 col = textureLod(uColor, uv, 0.0).rgb;
            col = mix(col, vec3(0.0), isnan(col));
            col = mix(col, vec3(0.0), isinf(col));
            col = clamp(col, 0.0, 16.0);
            vec3 surfCol = textureLod(uColor, vUV, 0.0).rgb;
            surfCol = mix(surfCol, vec3(0.0), isnan(surfCol));
            surfCol = mix(surfCol, vec3(0.0), isinf(surfCol));
            surfCol = clamp(surfCol, 0.0, 16.0);
            float surfMax = max(max(surfCol.r, max(surfCol.g, surfCol.b)), 0.05);
            vec3 metalTint = mix(vec3(1.0), clamp(surfCol / surfMax, vec3(0.0), vec3(1.0)), isMetal);
            outHit = vec4(col * metalTint * w, w);
            return;
        }
        prev = t;
        prevDiff = diff;
    }
}
)GLSL";

// Full-res SSR apply into scene FBO (ONE, ONE_MINUS_SRC_ALPHA / ZERO, ONE).
const char* kSsrApplyFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uHit;
layout(binding = 1) uniform sampler2D uGbuf;
layout(binding = 2) uniform sampler2D uDepth;

void main() {
    vec4 g = textureLod(uGbuf, vUV, 0.0);
    if (g.a < 0.2 || textureLod(uDepth, vUV, 0.0).r >= 0.999999) discard;
    vec4 hit = textureLod(uHit, vUV, 0.0);
    hit = mix(hit, vec4(0.0), isnan(hit));
    hit = mix(hit, vec4(0.0), isinf(hit));
    fragColor = vec4(clamp(hit.rgb, 0.0, 16.0), clamp(hit.a, 0.0, 1.0));
}
)GLSL";

// Luma-based edge antialiasing (FXAA 3.11-style quality filter); runs before HUD.
const char* kFxaaFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uSource;
layout(location = 0) uniform vec4 uParams; // xy = 1/size

float L(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 S(vec2 uv) { return textureLod(uSource, uv, 0.0).rgb; }

void main() {
    vec2 px = uParams.xy;
    vec3 m = S(vUV);
    float nw = L(S(vUV + vec2(-px.x, -px.y)));
    float ne = L(S(vUV + vec2( px.x, -px.y)));
    float sw = L(S(vUV + vec2(-px.x,  px.y)));
    float se = L(S(vUV + px));
    float lm = L(m);
    float lo = min(lm, min(min(nw, ne), min(sw, se)));
    float hi = max(lm, max(max(nw, ne), max(sw, se)));
    if (hi - lo < max(0.0312, hi * 0.125)) {
        fragColor = vec4(m, 1.0);
        return;
    }
    vec2 d = vec2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    float reduce = max((nw + ne + sw + se) * 0.03125, 1.0 / 128.0);
    d = clamp(d / (min(abs(d.x), abs(d.y)) + reduce), -8.0, 8.0) * px;
    vec3 a = 0.5 * (S(vUV - d / 6.0) + S(vUV + d / 6.0));
    vec3 b = 0.5 * a + 0.25 * (S(vUV - d * 0.5) + S(vUV + d * 0.5));
    float lb = L(b);
    fragColor = vec4((lb < lo || lb > hi) ? a : b, 1.0);
}
)GLSL";

// Contrast-Adaptive Sharpening (after AMD FidelityFX CAS, MIT License); runs before HUD.
const char* kCasFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uSource;
layout(location = 0) uniform vec4 uParams; // x = sharpen 0..1

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 top = max(textureSize(uSource, 0) - ivec2(1), ivec2(0));
    vec3 e = texelFetch(uSource, clamp(p, ivec2(0), top), 0).rgb;
    vec3 b = texelFetch(uSource, clamp(p + ivec2(0, -1), ivec2(0), top), 0).rgb;
    vec3 d = texelFetch(uSource, clamp(p + ivec2(-1, 0), ivec2(0), top), 0).rgb;
    vec3 f = texelFetch(uSource, clamp(p + ivec2(1, 0), ivec2(0), top), 0).rgb;
    vec3 h = texelFetch(uSource, clamp(p + ivec2(0, 1), ivec2(0), top), 0).rgb;
    vec3 mn = min(e, min(min(b, d), min(f, h)));
    vec3 mx = max(e, max(max(b, d), max(f, h)));
    vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
    vec3 w = -amp / mix(8.0, 5.0, clamp(uParams.x, 0.0, 1.0));
    fragColor = vec4(clamp((e + (b + d + f + h) * w) / (1.0 + 4.0 * w), 0.0, 1.0), 1.0);
}
)GLSL";

void LogMsg(ShaderProgram::LogFn log, const char* msg) {
    if (log) log(msg);
    else std::fprintf(stderr, "%s\n", msg);
}

} // namespace

#if defined(URGL_UT99_469)
// Stock's GammaOffset as the game's Default.ini sets it.
const float kUt99GammaOffset = 0.1f;
#endif

GLuint ShaderProgram::CompileStage(const GLApi& gl, GLenum stage, const char* source, LogFn log) {
    const GLuint shader = gl.CreateShader(stage);
    if (!shader) {
        LogMsg(log, "UrGLDrv: glCreateShader failed");
        return 0;
    }
    gl.ShaderSource(shader, 1, &source, nullptr);
    gl.CompileShader(shader);

    GLint ok = 0;
    gl.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        gl.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
        std::vector<char> buf(len > 1 ? static_cast<std::size_t>(len) : 1024, '\0');
        GLsizei written = 0;
        gl.GetShaderInfoLog(shader, static_cast<GLsizei>(buf.size() - 1), &written, buf.data());
        char msg[1024];
        std::snprintf(msg, sizeof(msg), "UrGLDrv: shader compile failed: %.960s", buf.data());
        LogMsg(log, msg);
        gl.DeleteShader(shader);
        return 0;
    }
    return shader;
}

void ShaderProgram::CacheUniforms(const GLApi& gl) {
    const auto loc = [this, &gl](const char* name) { return gl.GetUniformLocation(program_, name); };
    char name[64];

    for (std::size_t i = 0; i < kMaxTexStages; ++i) {
        std::snprintf(name, sizeof(name), "uTex2D[%zu]", i);
        uniforms_.tex2D[i] = loc(name);
        std::snprintf(name, sizeof(name), "uTexCube[%zu]", i);
        uniforms_.texCube[i] = loc(name);
    }
    uniforms_.lightmap = loc("uLightmap");
    uniforms_.detail = loc("uDetailTex");
    uniforms_.normalMap = loc("uNormalMapTex");
    uniforms_.pbrOrm = loc("uPbrOrmTex");
}

GLuint ShaderProgram::BuildProgram(const GLApi& gl, const char* vsSource, const char* fsSource,
                                   LogFn log) {
    const GLuint vs = CompileStage(gl, GL_VERTEX_SHADER, vsSource, log);
    if (!vs) return 0;
    const GLuint fs = CompileStage(gl, GL_FRAGMENT_SHADER, fsSource, log);
    if (!fs) {
        gl.DeleteShader(vs);
        return 0;
    }

    const GLuint prog = gl.CreateProgram();
    if (!prog) {
        gl.DeleteShader(vs);
        gl.DeleteShader(fs);
        LogMsg(log, "UrGLDrv: glCreateProgram failed");
        return 0;
    }
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);

    GLint ok = 0;
    gl.GetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        gl.GetProgramiv(prog, GL_INFO_LOG_LENGTH, &len);
        std::vector<char> buf(len > 1 ? static_cast<std::size_t>(len) : 1024, '\0');
        GLsizei written = 0;
        gl.GetProgramInfoLog(prog, static_cast<GLsizei>(buf.size() - 1), &written, buf.data());
        char msg[1024];
        std::snprintf(msg, sizeof(msg), "UrGLDrv: shader link failed: %.960s", buf.data());
        LogMsg(log, msg);
        gl.DeleteProgram(prog);
        return 0;
    }
    return prog;
}

void PostPrograms::Ensure(const GLApi& gl, ShaderProgram::LogFn log, Feature feature) {
    const unsigned bit = 1u << static_cast<unsigned>(feature);
    if (attempted & bit) return; // A failed link must not stall every subsequent frame.
    attempted |= bit;
    const auto build = [&](const char* fs) {
        return ShaderProgram::BuildProgram(gl, kPostVertexShaderSrc, fs, log);
    };
    switch (feature) {
    case Feature::Composite: composite = build(kCompositeFragmentShaderSrc); break;
    case Feature::Bloom:
        bright = build(kBrightFragmentShaderSrc);
        if (bright) blur = build(kBlurFragmentShaderSrc);
        break;
    case Feature::Gtao:
        gtao = build(kGtaoFragmentShaderSrc);
        if (gtao) gtaoBlur = build(kGtaoBlurFragmentShaderSrc);
        if (gtaoBlur) gtaoApply = build(kGtaoApplyFragmentShaderSrc);
        if (gtaoApply) gtaoBlock = build(kGtaoBlockFragmentShaderSrc);
        if (gtaoBlock) gtaoMark = build(kGtaoMarkFragmentShaderSrc);
        break;
    case Feature::Ssr:
        ssrTrace = build(kSsrTraceFragmentShaderSrc);
        if (ssrTrace) ssrApply = build(kSsrApplyFragmentShaderSrc);
        break;
    case Feature::SsrResolve: ssrResolve = build(kSsrResolveFragmentShaderSrc); break;
    case Feature::DepthResolve: depthResolve = build(kDepthResolveFragmentShaderSrc); break;
    case Feature::Fxaa: fxaa = build(kFxaaFragmentShaderSrc); break;
    case Feature::Cas: cas = build(kCasFragmentShaderSrc); break;
    }
}

void PostPrograms::Destroy(const GLApi& gl) {
    attempted = 0;
    for (GLuint* prog :
         {&composite, &bright, &blur, &gtao, &gtaoBlur, &gtaoApply, &gtaoBlock, &gtaoMark,
          &depthResolve, &ssrResolve, &ssrTrace, &ssrApply, &fxaa, &cas}) {
        if (*prog) gl.DeleteProgram(*prog);
        *prog = 0;
    }
}

bool ShaderProgram::Init(const GLApi& gl, LogFn log, bool pbr, bool soft, bool ssr, bool mixing) {
    Destroy(gl);

    std::string fsPatched;
    const char* fsSource = kFragmentShaderSrc;
    if (pbr || soft || ssr || mixing) {
        const char* nl = std::strchr(kFragmentShaderSrc, '\n');
        // Skip any leading newline before #version, then find the end of the #version line.
        const char* ver = std::strstr(kFragmentShaderSrc, "#version");
        if (ver) nl = std::strchr(ver, '\n');
        if (nl) {
            const std::size_t prefixLen = static_cast<std::size_t>((nl - kFragmentShaderSrc) + 1);
            fsPatched.reserve(std::strlen(kFragmentShaderSrc) + 96);
            fsPatched.append(kFragmentShaderSrc, prefixLen);
            if (pbr) fsPatched.append("#define URGL_PBR 1\n");
            else if (soft) fsPatched.append("#define URGL_SOFT 1\n");
            if (ssr && !soft) fsPatched.append("#define URGL_SSR 1\n");
            if (mixing) fsPatched.append("#define URGL_MIX 1\n");
            fsPatched.append(kFragmentShaderSrc + prefixLen);
            fsSource = fsPatched.c_str();
        }
    }

    program_ = BuildProgram(gl, kVertexShaderSrc, fsSource, log);
    if (!program_) return false;
    CacheUniforms(gl);

    // Bind fixed sampler units once.
    gl.UseProgram(program_);
    for (std::size_t i = 0; i < kMaxTexStages; ++i) {
        if (uniforms_.tex2D[i] >= 0) gl.Uniform1i(uniforms_.tex2D[i], static_cast<GLint>(i));
        if (uniforms_.texCube[i] >= 0)
            gl.Uniform1i(uniforms_.texCube[i], static_cast<GLint>(kCubeTexUnitBase + i));
    }
    if (uniforms_.lightmap >= 0)
        gl.Uniform1i(uniforms_.lightmap, static_cast<GLint>(kLightmapTexUnit));
    if (uniforms_.detail >= 0)
        gl.Uniform1i(uniforms_.detail, static_cast<GLint>(kDetailTexUnit));
    if (uniforms_.normalMap >= 0)
        gl.Uniform1i(uniforms_.normalMap, static_cast<GLint>(kNormalMapTexUnit));
    if (uniforms_.pbrOrm >= 0)
        gl.Uniform1i(uniforms_.pbrOrm, static_cast<GLint>(kPbrOrmTexUnit));
    gl.UseProgram(0);
    return true;
}

void ShaderProgram::Destroy(const GLApi& gl) {
    if (program_) {
        gl.DeleteProgram(program_);
        program_ = 0;
    }
    uniforms_ = UberUniforms{};
}

void ShaderProgram::Reset() {
    program_ = 0;
    uniforms_ = UberUniforms{};
}

} // namespace urgl
