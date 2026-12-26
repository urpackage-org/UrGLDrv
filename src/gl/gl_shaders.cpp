#include "gl_shaders.h"

#include <cstdio>
#include <initializer_list>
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

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec4 aSpecular;
layout(location = 4) in vec2 aTexCoord0;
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
    ivec4 uTexProjected[2];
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
};

out float gl_ClipDistance[1];

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vRelWorldPos; // camera-relative, so screen derivatives stay precise far from the origin
layout(location = 2) out vec3 vWorldNormal;
layout(location = 3) out vec4 vColor;
layout(location = 4) out vec4 vSpecular;
layout(location = 5) out vec2 vLightUV;
layout(location = 6) out vec2 vBaseUV;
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
    return (lenSq > 1e-8) ? (v * inversesqrt(lenSq)) : fallback;
}

vec2 getUV(int idx) {
    if (idx == 0) return aTexCoord0;
    if (idx == 1) return aTexCoord1;
    if (idx == 2) return aTexCoord2;
    if (idx == 3) return aTexCoord3;
    if (idx == 4) return aTexCoord4;
    if (idx == 5) return aTexCoord5;
    if (idx == 6) return aTexCoord6;
    if (idx == 7) return aTexCoord7;
    return aTexCoord0;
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
        int isCube = getPackedInt(uTexIsCube[0], uTexIsCube[1], i);
        vec4 coord;
        if (src >= 0 && src <= 7) {
            // UE2 2D TexModifiers put translations in row 2 (M[2][0..1]), so place homogeneous 1 in z.
            coord = vec4(getUV(src), 1.0, 0.0);
        } else if (src == 8) {
            // TCS_WorldCoords
            coord = vec4(worldPos.xyz, 1.0);
        } else if (src == 9) {
            // TCS_CameraCoords
            coord = vec4(camPos.xyz, 1.0);
        } else if (src == 10) {
            // TCS_WorldEnvMapCoords
            coord = (isCube != 0)
                ? vec4(worldRefl, 1.0)
                : vec4(worldRefl.x * 0.5 + 0.5, worldRefl.y * 0.5 + 0.5, 1.0, 0.0);
        } else if (src == 11) {
            // TCS_CameraEnvMapCoords
            coord = (isCube != 0)
                ? vec4(camRefl, 1.0)
                : vec4(camRefl.x * 0.5 + 0.5, camRefl.y * 0.5 + 0.5, 1.0, 0.0);
        } else if (src == 12) {
            // TCS_ProjectorCoords (transformed by projector matrix in uTexMatrix[i])
            coord = vec4(worldPos.xyz, 1.0);
        } else {
            // TCS_NoChange (13) / default
            coord = vec4(aTexCoord0, 1.0, 0.0);
        }
        vStageUV[i] = uTexMatrix[i] * coord;
    }

    vWorldPos = worldPos.xyz;
    vRelWorldPos = worldPos.xyz - uCamWorldPos.xyz;
    vWorldNormal = worldNormal;
    vColor = aColor;
    vSpecular = aSpecular;
    vLightUV = (uObjectFlags.x != 0) ? aTexCoord1 : aTexCoord0;
    vBaseUV = aTexCoord0;
    vFogDepth = abs(camPos.z);
}
)GLSL";

const char* kFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vRelWorldPos;
layout(location = 2) in vec3 vWorldNormal;
layout(location = 3) in vec4 vColor;
layout(location = 4) in vec4 vSpecular;
layout(location = 5) in vec2 vLightUV;
layout(location = 6) in vec2 vBaseUV;
layout(location = 7) in float vFogDepth;
layout(location = 8) in vec4 vStageUV[6];

uniform sampler2D uTex2D[6];
uniform samplerCube uTexCube[6];
uniform sampler2D uLightmap;
uniform sampler2D uDetailTex;
uniform sampler2D uNormalMapTex;
uniform sampler2D uPbrOrmTex; // R = AO, G = roughness, B = metallic

layout(std140, binding = 0) uniform ViewFogBlock {
    mat4 uView;
    mat4 uProj;
    vec4 uCamWorldPos;
    vec4 uFogParams;
    vec4 uFogColor;
    ivec4 uViewFlags;
    vec4 uClipPlane;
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
    ivec4 uTexProjected[2];
    ivec4 uTexHasConst[2];
    ivec4 uMatFlags0;
    ivec4 uMatFlags1;
    ivec4 uMatFlags2;
    ivec4 uMatFlags3; // x = hasDetail, y = hasNormalMap, z = PBR bits, w = bareSkinMatte
    vec4 uPbrParams;  // roughness, metallic, normalStrength, specularScale
    ivec4 uCombineOps[8];  // op, alphaOp, flags
    ivec4 uCombineArgs[8]; // arg1, arg2, mask
    vec4 uExtraConstColors[4];
    ivec4 uExprRefs;    // diffuse, specular, selfIllum, combiner
    ivec4 uCombineInfo; // numCombineNodes, legacySlotMask
};

#define uNumCombineNodes uCombineInfo.x
#define uLegacySlotMask uCombineInfo.y
#define uDiffuseExprRef uExprRefs.x
#define uSpecularExprRef uExprRefs.y
#define uSelfIllumExprRef uExprRefs.z
#define uCombinerExprRef uExprRefs.w

layout(location = 0) out vec4 fragColor;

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
#define STAGE_PROJECTED(idx) getPackedInt(uTexProjected[0], uTexProjected[1], (idx))

vec4 sampleStageLiteral(sampler2D s2d, samplerCube scube, int valid, int hasConst, vec4 constCol,
                        int isCube, int projected, vec4 coord, float uvScale) {
    if (valid == 0) return (hasConst != 0) ? constCol : vec4(1.0);
    if (isCube != 0) {
        vec3 dir = coord.xyz;
        return (dot(dir, dir) > 1e-8) ? texture(scube, dir) : vec4(0.0, 0.0, 0.0, 1.0);
    }
    vec2 uv = coord.xy;
    if (projected != 0) {
        if (abs(coord.w) > 1e-6) uv = coord.xy / coord.w;
        else if (abs(coord.z) > 1e-6) uv = coord.xy / coord.z;
    }
    return texture(s2d, uv * uvScale);
}

vec3 safeNormalize(vec3 v, vec3 fallback) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-8) ? (v * inversesqrt(lenSq)) : fallback;
}

// Set by main() when a normal map perturbs the surface.
bool gPerturbReflect = false;
vec3 gNormal = vec3(0.0, 0.0, 1.0);

// Redoes the vertex shader's environment-map coordinates with the perturbed normal.
vec4 stageCoord(int idx, vec4 interpolated) {
    if (!gPerturbReflect) return interpolated;
    int src = getPackedInt(uTexCoordSource[0], uTexCoordSource[1], idx);
    if (src != 10 && src != 11) return interpolated;
    vec3 dir;
    if (src == 10) {
        vec3 viewDir = safeNormalize(vWorldPos - uCamWorldPos.xyz, vec3(0.0, 0.0, 1.0));
        dir = reflect(viewDir, gNormal);
    } else {
        vec3 camPos = (uView * vec4(vWorldPos, 1.0)).xyz;
        vec3 camNormal = safeNormalize(mat3(uView) * gNormal, vec3(0.0, 0.0, 1.0));
        dir = reflect(safeNormalize(camPos, vec3(0.0, 0.0, 1.0)), camNormal);
    }
    vec4 coord = (STAGE_IS_CUBE(idx) != 0) ? vec4(dir, 1.0)
                                           : vec4(dir.xy * 0.5 + 0.5, 1.0, 0.0);
    return uTexMatrix[idx] * coord;
}

#define SAMPLE_STAGE(idx, scale) \
    sampleStageLiteral(uTex2D[idx], uTexCube[idx], STAGE_VALID(idx), STAGE_HAS_CONST(idx), \
                       uTexConstColor[idx], STAGE_IS_CUBE(idx), STAGE_PROJECTED(idx), \
                       stageCoord((idx), vStageUV[idx]), (scale))

// UT2004 UCombiner math, shared by Combiner mode and the node list.
vec4 combineMaterials(int op, int aop, int flags, vec4 m1, vec4 m2, vec4 msk) {
    float maskVal = ((flags & 1) != 0) ? (1.0 - msk.a) : msk.a;

    vec3 rgb;
    if (op == 0) rgb = m1.rgb;
    else if (op == 1) rgb = m2.rgb;
    else if (op == 2) rgb = m1.rgb * m2.rgb;
    else if (op == 3) rgb = m1.rgb + m2.rgb;
    else if (op == 4) rgb = m1.rgb - m2.rgb;
    else if (op == 5) rgb = mix(m1.rgb, m2.rgb, maskVal);
    else if (op == 6) rgb = m1.rgb + m2.rgb * maskVal;
    else rgb = msk.rgb;

    if ((flags & 4) != 0) rgb *= 4.0;
    else if ((flags & 2) != 0) rgb *= 2.0;

    float a;
    if (aop == 0) a = maskVal;
    else if (aop == 1) a = m1.a * m2.a;
    else if (aop == 2) a = m1.a + m2.a;
    else if (aop == 3) a = m1.a;
    else a = m2.a;

    return vec4(rgb, a);
}

vec4 gReg[8];

// Constant sampler indices on purpose: one branch per stage.
vec4 EvalOperand(int ref) {
    if (ref >= 16 && ref < 24) return gReg[ref - 16];
    if (ref == 0) return SAMPLE_STAGE(0, 1.0);
    if (ref == 1) return SAMPLE_STAGE(1, 1.0);
    if (ref == 2) return SAMPLE_STAGE(2, 1.0);
    if (ref == 3) return SAMPLE_STAGE(3, 1.0);
    if (ref == 4) return SAMPLE_STAGE(4, 1.0);
    if (ref == 5) return SAMPLE_STAGE(5, 1.0);
    if (ref >= 8 && ref < 12) return uExtraConstColors[ref - 8];
    if (ref == 12) return vColor;
    return vec4(1.0);
}

// Call after any normal perturbation, so environment maps see it.
void runCombineNodes() {
    int count = min(uNumCombineNodes, 8);
    for (int i = 0; i < count; ++i) {
        ivec4 op = uCombineOps[i];
        ivec4 args = uCombineArgs[i];
        vec4 result = combineMaterials(op.x, op.y, op.z, EvalOperand(args.x),
                                       EvalOperand(args.y), EvalOperand(args.z));
        gReg[i] = clamp(result, 0.0, 1.0); // fixed-function stages saturate
    }
}

// True when a fixed Shader slot is in use (and not just borrowed by a combiner leaf).
bool hasSlot(int idx) {
    return (uLegacySlotMask & (1 << idx)) != 0
        && (STAGE_VALID(idx) != 0 || STAGE_HAS_CONST(idx) != 0);
}

vec4 shaderDiffuse() {
    if (uDiffuseExprRef >= 0) return EvalOperand(uDiffuseExprRef);
    if ((uLegacySlotMask & 1) == 0) return vec4(1.0);
    return SAMPLE_STAGE(0, 1.0);
}

// Stock Modulate2X detail texture, fading out by 380 units of view depth.
vec3 applyDetail(vec3 rgb) {
    if (uMatFlags3.x == 0) return rgb;
    vec2 detailUv;
    if ((uCombineInfo.w & 8) != 0) {
        detailUv = vStageUV[4].xy;
    } else {
        vec4 coord = vStageUV[0];
        vec2 uv = coord.xy;
        if (STAGE_PROJECTED(0) != 0) {
            if (abs(coord.w) > 1e-6) uv = coord.xy / coord.w;
            else if (abs(coord.z) > 1e-6) uv = coord.xy / coord.z;
        }
        detailUv = uv * uMatParams.y;
    }
    vec3 detail = texture(uDetailTex, detailUv).rgb;
    float fade = clamp(1.0 - vFogDepth / 380.0, 0.0, 1.0);
    return rgb * mix(vec3(1.0), detail * 2.0, fade);
}

vec3 computeLighting() {
    int mode = uMatFlags0.x;
    int useVertexColor = uMatFlags0.w;
    int useStaticLighting = uLightFlags.x;
    int useDynamicLighting = uLightFlags.y;
    int modulateLighting2X = uLightFlags.z;
    int hasLightmap = uLightFlags.w;

    bool useLights = (useStaticLighting != 0 || useDynamicLighting != 0 || mode == 3);
    if (!useLights) {
        return (useVertexColor != 0 && (uCombineInfo.z & 1) == 0) ? vColor.rgb : vec3(1.0);
    }

    vec3 lighting = uAmbientColor.rgb;
    if (useStaticLighting != 0) {
        if (hasLightmap != 0) {
            lighting = texture(uLightmap, vLightUV).rgb;
        } else if (useVertexColor != 0) {
            // UE2 static meshes store baked static lighting in vertex color (GL_EMISSION).
            lighting += vColor.rgb;
        }
    }

    if (useDynamicLighting != 0) {
        vec3 n = (dot(vWorldNormal, vWorldNormal) > 1e-8)
            ? normalize(vWorldNormal)
            : vec3(0.0, 0.0, 1.0);
        for (int i = 0; i < 8; ++i) {
            if (getPackedInt(uLightEnabled[0], uLightEnabled[1], i) == 0) continue;
            int lightType = getPackedInt(uLightDirectional[0], uLightDirectional[1], i);
            if (lightType == 1) {
                vec3 d = uLightDir[i].xyz;
                vec3 ldir = (dot(d, d) > 1e-8) ? normalize(-d) : vec3(0.0, 0.0, 1.0);
                float ndl = max(dot(n, ldir), 0.0);
                lighting += uLightColor[i].rgb * ndl;
            } else {
                vec3 toLight = uLightPos[i].xyz - vWorldPos;
                float dist = length(toLight);
                float radius = uLightPos[i].w;
                if (radius > 0.0 && (lightType == 2 || dist < radius)) {
                    vec3 ldir = (dist > 1e-5) ? (toLight / dist) : vec3(0.0, 0.0, 1.0);
                    float ndl = max(dot(n, ldir), 0.0);
                    float t = dist / radius;
                    float atten = (lightType == 2)
                        ? (1.0 / (1.0 + 8.0 * t * t))
                        : (2.0 * (1.0 - 3.0 * t * t + 2.0 * t * t * t));
                    lighting += uLightColor[i].rgb * (ndl * atten);
                }
            }
        }
    }

    lighting = clamp(lighting, vec3(0.0), vec3(1.0));
    if (modulateLighting2X != 0) {
        lighting *= 2.0;
    }
    return lighting;
}

)GLSL" R"GLSL(
// --- Modern path: only reached with a normal map or PBR data --------------------------

vec2 diffuseUV() {
    vec4 coord = vStageUV[0];
    if (STAGE_PROJECTED(0) != 0) {
        if (abs(coord.w) > 1e-6) return coord.xy / coord.w;
        if (abs(coord.z) > 1e-6) return coord.xy / coord.z;
    }
    return coord.xy;
}

// Tangent frame from screen-space derivatives; returns n when it is degenerate.
vec3 perturbNormal(vec3 n) {
    vec2 uv = diffuseUV();
    vec3 dp1 = dFdx(vRelWorldPos);
    vec3 dp2 = dFdy(vRelWorldPos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, n);
    vec3 dp1perp = cross(n, dp1);
    // Both axes come out scaled by this determinant; its sign flips with screen orientation.
    float handed = (dot(cross(dp1, dp2), n) < 0.0) ? -1.0 : 1.0;
    vec3 t = (dp2perp * duv1.x + dp1perp * duv2.x) * handed;
    vec3 b = (dp2perp * duv1.y + dp1perp * duv2.y) * handed;
    vec3 m = texture(uNormalMapTex, uv).xyz * 2.0 - 1.0;
    float scale = max(dot(t, t), dot(b, b));
    if (!(scale > 1e-20)) return n;
    float invMax = inversesqrt(scale);
    if (uMatParams.w > 0.5) m.y = -m.y;
    m.xy *= uPbrParams.z;
    return safeNormalize((t * invMax) * m.x + (b * invMax) * m.y + n * m.z, n);
}

// Same light model as computeLighting(), plus GGX specular and energy-conserving diffuse.
vec3 computePbrLighting(vec3 n, vec3 nGeo, vec3 albedo, float roughness, float metallic,
                        out vec3 specular) {
    specular = vec3(0.0);
    int mode = uMatFlags0.x;
    int useVertexColor = uMatFlags0.w;
    int useStaticLighting = uLightFlags.x;
    int useDynamicLighting = uLightFlags.y;
    int modulateLighting2X = uLightFlags.z;
    int hasLightmap = uLightFlags.w;

    bool useLights = (useStaticLighting != 0 || useDynamicLighting != 0 || mode == 3);
    vec3 lighting = uAmbientColor.rgb;
    if (useStaticLighting != 0) {
        if (hasLightmap != 0) {
            lighting = texture(uLightmap, vLightUV).rgb;
        } else if (useVertexColor != 0) {
            // UE2 static meshes store baked static lighting in vertex color (GL_EMISSION).
            lighting += vColor.rgb;
        }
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
        // uView maps world->camera, so transpose(mat3(uView)) maps the offset back to world space.
        vec3 keyOffsetWorld = transpose(mat3(uView)) * vec3(0.2, -0.35, 0.0);
        vec3 ldir = safeNormalize(v + keyOffsetWorld, n);
        float nv = max(dot(n, v), 1e-4);
        float nl = max(dot(n, ldir), 0.0);
        float relief = 1.0;
        if (uMatFlags3.y != 0) {
            float nlGeo = max(dot(nGeo, ldir), 0.2);
            relief = clamp(0.6 + 0.4 * (nl / nlGeo), 0.5, 1.35);
        }
        float rough = clamp(roughness, 0.045, 1.0);
        float a2 = rough * rough * rough * rough;
        vec3 f0 = mix(vec3(0.04), albedo, metallic);
        vec3 h = safeNormalize(ldir + v, n);
        float nh = clamp(dot(n, h), 0.0, 1.0);
        float vh = max(dot(v, h), 0.0);
        vec3 f = f0 + (vec3(1.0) - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0);
        float d = nh * nh * (a2 - 1.0) + 1.0;
        float dTimesPi = a2 / max(d * d, 1e-12);
        float vis = 0.5 / max(nl * sqrt(nv * nv * (1.0 - a2) + a2)
                              + nv * sqrt(nl * nl * (1.0 - a2) + a2), 1e-5);
        float diffuseScale = mix(1.0, 0.55, metallic);
        specular = baseLight * (0.45 * nl) * f * (dTimesPi * vis);
        return baseLight * relief * diffuseScale;
    }

    if (!useLights) {
        return (useVertexColor != 0 && (uCombineInfo.z & 1) == 0) ? vColor.rgb : vec3(1.0);
    }

    if (useDynamicLighting != 0) {
        vec3 v = safeNormalize(uCamWorldPos.xyz - vWorldPos, n);
        float nv = max(dot(n, v), 1e-4);
        float rough = clamp(roughness, 0.045, 1.0);
        float a2 = rough * rough * rough * rough;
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
                float radius = uLightPos[i].w;
                if (!(radius > 0.0 && (lightType == 2 || dist < radius))) continue;
                ldir = (dist > 1e-5) ? (toLight / dist) : vec3(0.0, 0.0, 1.0);
                float t = dist / radius;
                atten = (lightType == 2)
                    ? (1.0 / (1.0 + 8.0 * t * t))
                    : (2.0 * (1.0 - 3.0 * t * t + 2.0 * t * t * t));
            }
            float nl = max(dot(n, ldir), 0.0);
            if (nl <= 0.0) continue;
            vec3 h = safeNormalize(ldir + v, n);
            float nh = clamp(dot(n, h), 0.0, 1.0);
            float vh = max(dot(v, h), 0.0);
            vec3 f = f0 + (vec3(1.0) - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0);
            float d = nh * nh * (a2 - 1.0) + 1.0;
            float dTimesPi = a2 / max(d * d, 1e-12);
            float vis = 0.5 / max(nl * sqrt(nv * nv * (1.0 - a2) + a2)
                                  + nv * sqrt(nl * nl * (1.0 - a2) + a2), 1e-5);
            vec3 radiance = uLightColor[i].rgb * (nl * atten);
            lighting += radiance * (vec3(1.0) - f) * (1.0 - metallic);
            specular += max(radiance, vec3(0.0)) * f * (dTimesPi * vis);
        }
    }

    lighting = clamp(lighting, vec3(0.0), vec3(1.0));
    if (modulateLighting2X != 0) {
        lighting *= 2.0;
        specular *= 2.0;
    }
    return lighting;
}

// Applies UE1 FogMap or per-vertex fog using the same blend-mode rules as distance fog.
vec3 applyLayeredFog(vec3 rgb, float alpha, int blendMode, vec4 fog) {
    float fogA = clamp(fog.a, 0.0, 1.0);
    if (blendMode == 4 || blendMode == 5 || blendMode == 6 || blendMode == 9) {
        return rgb * (1.0 - fogA);
    }
    if (blendMode == 1) {
        return mix(rgb, vec3(0.5), fogA);
    }
    if (blendMode == 8 || blendMode == 3) {
        return clamp(rgb * (1.0 - fogA) + fog.rgb * alpha, 0.0, 1.0);
    }
    return clamp(rgb * (1.0 - fogA) + fog.rgb, 0.0, 1.0);
}

)GLSL" R"GLSL(
void main() {
    int mode = uMatFlags0.x;
    int blendMode = uMatFlags0.y;
    int alphaTest = uMatFlags0.z;
    int useVertexColor = uMatFlags0.w;
    int useConstantColor = uMatFlags1.x;
    int combineOp = uMatFlags1.y;
    int alphaOp = uMatFlags1.z;
    int invertMask = uMatFlags1.w;
    int modulate2X = uMatFlags2.x;
    int modulate4X = uMatFlags2.y;
    int performLightingOnSpecular = uMatFlags2.z;
    int modulateSpecular2X = uMatFlags2.w;
    float alphaRef = uMatParams.x;
    int fogEnabled = uViewFlags.y;
    float fogStart = uFogParams.x;
    float fogEnd = uFogParams.y;

    // Stock materials take the first branch and do no PBR work.
    bool pbr = (uMatFlags3.y != 0 || uMatFlags3.z != 0) && (mode <= 2 || mode == 4);
    vec3 lighting;
    vec3 pbrSpec = vec3(0.0);
    float reflDamp = 1.0;
    if (!pbr) {
        runCombineNodes();
        lighting = computeLighting();
    } else {
        vec3 n = safeNormalize(vWorldNormal, vec3(0.0, 0.0, 1.0));
        // Face the viewer (two-sided surfaces). Uses the geometric normal, not gl_FrontFacing,
        // which flips with mirroring and offscreen targets. A degenerate ng never flips.
        vec3 ng = cross(dFdx(vRelWorldPos), dFdy(vRelWorldPos));
        if (dot(ng, vRelWorldPos) > 0.0) ng = -ng;
        if (dot(n, ng) < 0.0) n = -n;
        vec3 nGeo = n;
        if (uMatFlags3.y != 0) {
            n = perturbNormal(n);
            gNormal = n;
            gPerturbReflect = true;
        }
        runCombineNodes();
        float ao = 1.0;
        float roughness = uPbrParams.x;
        float metallic = uPbrParams.y;
        float specScale = uPbrParams.w;
        if ((uMatFlags3.z & 7) != 0) {
            vec3 orm = texture(uPbrOrmTex, diffuseUV()).rgb;
            if ((uMatFlags3.z & 1) != 0) ao = orm.r;
            if ((uMatFlags3.z & 2) != 0) roughness = orm.g;
            if ((uMatFlags3.z & 4) != 0) metallic = orm.b;
        }
        if (uMatFlags3.w != 0) {
            // Bare skin stays matte whatever the maps say.
            roughness = max(roughness, 0.85);
            metallic = 0.0;
            specScale *= 0.25;
            reflDamp = 0.25;
        }
        vec3 albedo;
        if (useConstantColor != 0 && mode != 2) albedo = uConstantColor.rgb;
        else if (mode == 1) albedo = shaderDiffuse().rgb;
        else if (mode == 2 && uCombinerExprRef >= 0) albedo = EvalOperand(uCombinerExprRef).rgb;
        else albedo = SAMPLE_STAGE(0, 1.0).rgb;
        if (mode == 0 && (uCombineInfo.w & 1) != 0) {
            albedo = clamp(albedo * SAMPLE_STAGE(2, 1.0).rgb * 2.0, 0.0, 1.0);
        }
        lighting = computePbrLighting(n, nGeo, albedo, roughness, metallic, pbrSpec) * ao;
        pbrSpec *= specScale * ao;
    }
    float vertAlpha = (useVertexColor != 0 && (uCombineInfo.z & 2) == 0) ? vColor.a : 1.0;
    vec4 outColor = vec4(1.0);
    float cutAlpha = 1.0; // texture/opacity alpha only, so fading or tinting never cuts hair away

    if (mode == 0) {
        vec4 base = (useConstantColor != 0) ? uConstantColor : SAMPLE_STAGE(0, 1.0);
        if ((uCombineInfo.w & 1) != 0) {
            base.rgb *= SAMPLE_STAGE(2, 1.0).rgb * 2.0;
        }
        float alpha = (STAGE_VALID(1) != 0 || STAGE_HAS_CONST(1) != 0) ? SAMPLE_STAGE(1, 1.0).a : base.a;
        cutAlpha = alpha;
        outColor = vec4(applyDetail(base.rgb) * lighting, alpha * vertAlpha);
    } else if (mode == 1) {
        vec4 diff = (useConstantColor != 0) ? uConstantColor : shaderDiffuse();
        float opac = hasSlot(1) ? SAMPLE_STAGE(1, 1.0).a : diff.a;
        vec3 spec = vec3(0.0);
        if (uSpecularExprRef >= 0) spec = EvalOperand(uSpecularExprRef).rgb;
        else if (hasSlot(2)) spec = SAMPLE_STAGE(2, 1.0).rgb;
        float specMask = hasSlot(3) ? SAMPLE_STAGE(3, 1.0).a : 1.0;
        bool lit4 = uSelfIllumExprRef >= 0 || hasSlot(4);
        vec3 selfIllum = vec3(0.0);
        if (uSelfIllumExprRef >= 0) selfIllum = EvalOperand(uSelfIllumExprRef).rgb;
        else if (hasSlot(4)) selfIllum = SAMPLE_STAGE(4, 1.0).rgb;
        float selfIllumMask = lit4 ? (hasSlot(5) ? SAMPLE_STAGE(5, 1.0).a : 1.0) : 0.0;
        vec3 base = applyDetail(diff.rgb);
        vec3 specTerm = spec * specMask
            * ((modulateSpecular2X != 0) ? 2.0 : 1.0)
            * ((performLightingOnSpecular != 0) ? lighting : vec3(1.0))
            * reflDamp;
        vec3 lit = base * lighting + specTerm;
        cutAlpha = opac;
        outColor = vec4(mix(lit, selfIllum, clamp(selfIllumMask, 0.0, 1.0)), opac * vertAlpha);
    } else if (mode == 2) {
        vec4 c;
        if (uCombinerExprRef >= 0) {
            c = EvalOperand(uCombinerExprRef);
        } else {
            int flags = (invertMask != 0 ? 1 : 0) | (modulate2X != 0 ? 2 : 0)
                      | (modulate4X != 0 ? 4 : 0);
            c = clamp(combineMaterials(combineOp, alphaOp, flags, SAMPLE_STAGE(0, 1.0),
                                       SAMPLE_STAGE(1, 1.0), SAMPLE_STAGE(2, 1.0)),
                      0.0, 1.0);
        }

        cutAlpha = c.a;
        outColor = vec4(c.rgb * lighting, c.a * vertAlpha);
    } else if (mode == 3) {
        outColor = vec4(lighting, 1.0);
    } else if (mode == 4) {
        // Terrain: stage[0] diffuse with vStageUV[0], stage[1] alpha weight with aTexCoord0.
        vec4 diff = SAMPLE_STAGE(0, 1.0);
        float alpha = (STAGE_VALID(1) != 0) ? texture(uTex2D[1], vBaseUV).a : diff.a;
        vec3 terrainRgb = diff.rgb * lighting;
        if (STAGE_VALID(4) != 0) {
            terrainRgb += SAMPLE_STAGE(4, 1.0).rgb;
        }
        cutAlpha = alpha;
        outColor = vec4(terrainRgb, alpha);
    } else {
        outColor = vec4(lighting, 1.0);
    }

    if (blendMode == 1 || blendMode == 5 || blendMode == 7) {
        pbrSpec = vec3(0.0);
    } else if (blendMode == 8) {
        pbrSpec *= clamp(outColor.a, 0.0, 1.0);
    }
    outColor.rgb += pbrSpec; // zero on the stock path
    outColor *= uColorModTint * uGlobalColor;

    if (alphaTest != 0 && outColor.a <= alphaRef) { // stock: glAlphaFunc(GL_GREATER)
        discard;
    }
    float alphaCutout = uMatParams.z;
    if (alphaCutout > 0.0 && cutAlpha < alphaCutout) {
        discard;
    }

    outColor = clamp(outColor, 0.0, 1.0);

    // UE1 per-surface FogMap (stage 3) and per-vertex Gouraud/Tile fog (vSpecular).
    if ((uCombineInfo.w & 2) != 0) {
        vec4 fm = SAMPLE_STAGE(3, 1.0);
        outColor.rgb = applyLayeredFog(outColor.rgb, outColor.a, blendMode, fm);
    }
    if ((uCombineInfo.w & 4) != 0) {
        outColor.rgb = applyLayeredFog(outColor.rgb, outColor.a, blendMode, vSpecular);
    }

    if (fogEnabled != 0) {
        float denom = max(fogEnd - fogStart, 1e-4);
        float fogFactor = clamp((vFogDepth - fogStart) / denom, 0.0, 1.0);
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

    fragColor = outColor;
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

// Stock UT2004 Brightness/Contrast/Gamma, with optional additive bloom applied first.
const char* kCompositeFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uScene;
layout(binding = 1) uniform sampler2D uBloom;
layout(location = 0) uniform vec4 uParams; // brightness, contrast, gamma, bloomIntensity

// NaN/Inf from an HDR target would smear through bloom and tone math.
vec3 sanitizeHdr(vec3 c) {
    c = mix(c, vec3(0.0), isnan(c));
    c = mix(c, vec3(0.0), isinf(c));
    return clamp(c, 0.0, 16.0);
}

void main() {
    float uBrightness = uParams.x;
    float uContrast = uParams.y;
    float uGamma = uParams.z;

    vec3 rgb = sanitizeHdr(texture(uScene, vUV).rgb);
    if (uParams.w > 0.0) rgb += sanitizeHdr(texture(uBloom, vUV).rgb) * uParams.w;
    rgb = clamp(rgb, 0.0, 1.0);

    float C = mix(0.25, 1.75, uContrast);
    rgb = clamp((rgb - 0.5) * C + uBrightness, 0.0, 1.0);
    rgb = pow(rgb, vec3(1.0 / max(uGamma, 0.05)));
    fragColor = vec4(rgb, 1.0);
}
)GLSL";

const char* kBrightFragmentShaderSrc = R"GLSL(
#version 430 core

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D uScene;
layout(location = 0) uniform vec4 uParams; // x = threshold

vec3 sanitizeHdr(vec3 c) {
    c = mix(c, vec3(0.0), isnan(c));
    c = mix(c, vec3(0.0), isinf(c));
    return clamp(c, 0.0, 16.0);
}

void main() {
    vec3 rgb = sanitizeHdr(texture(uScene, vUV).rgb);
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    float keep = max(peak - uParams.x, 0.0) / max(peak, 1e-4);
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

void LogMsg(ShaderProgram::LogFn log, const char* msg) {
    if (log) log(msg);
    else std::fprintf(stderr, "%s\n", msg);
}

} // namespace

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

bool PostPrograms::Init(const GLApi& gl, ShaderProgram::LogFn log) {
    Destroy(gl);
    composite = ShaderProgram::BuildProgram(gl, kPostVertexShaderSrc, kCompositeFragmentShaderSrc,
                                            log);
    bright = ShaderProgram::BuildProgram(gl, kPostVertexShaderSrc, kBrightFragmentShaderSrc, log);
    blur = ShaderProgram::BuildProgram(gl, kPostVertexShaderSrc, kBlurFragmentShaderSrc, log);
    if (composite && bright && blur) return true;
    Destroy(gl);
    return false;
}

void PostPrograms::Destroy(const GLApi& gl) {
    for (GLuint* prog : {&composite, &bright, &blur}) {
        if (*prog) gl.DeleteProgram(*prog);
        *prog = 0;
    }
}

bool ShaderProgram::Init(const GLApi& gl, LogFn log) {
    Destroy(gl);

    program_ = BuildProgram(gl, kVertexShaderSrc, kFragmentShaderSrc, log);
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
