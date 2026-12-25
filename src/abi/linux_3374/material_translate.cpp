#include "material_translate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <exception>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
extern UClass UModifierClass __asm__("_ZN9UModifier18PrivateStaticClassE");
extern UClass UTexModifierClass __asm__("_ZN12UTexModifier18PrivateStaticClassE");
extern UClass UFinalBlendClass __asm__("_ZN11UFinalBlend18PrivateStaticClassE");
extern UClass UColorModifierClass __asm__("_ZN14UColorModifier18PrivateStaticClassE");
extern UClass UOpacityModifierClass __asm__("_ZN16UOpacityModifier18PrivateStaticClassE");
extern UClass UShaderClass __asm__("_ZN7UShader18PrivateStaticClassE");
extern UClass UCombinerClass __asm__("_ZN9UCombiner18PrivateStaticClassE");
extern UClass UBitmapMaterialClass __asm__("_ZN15UBitmapMaterial18PrivateStaticClassE");
extern UClass UTextureClass __asm__("_ZN8UTexture18PrivateStaticClassE");
extern UClass UCubemapClass __asm__("_ZN8UCubemap18PrivateStaticClassE");
extern UClass UConstantMaterialClass __asm__("_ZN17UConstantMaterial18PrivateStaticClassE");
extern UClass UVertexColorClass __asm__("_ZN12UVertexColor18PrivateStaticClassE");
extern UClass UTerrainMaterialClass __asm__("_ZN16UTerrainMaterial18PrivateStaticClassE");
extern UClass UParticleMaterialClass __asm__("_ZN17UParticleMaterial18PrivateStaticClassE");
extern UClass UProjectorMaterialClass __asm__("_ZN18UProjectorMaterial18PrivateStaticClassE");
// Core.so: const TCHAR* UObject::GetFullName(TCHAR* Str) const
const TCHAR* UObjectGetFullName(const void* obj, TCHAR* buf)
    __asm__("_ZNK7UObject11GetFullNameEPw");
}

namespace urgl_linux {

namespace {

constexpr int kMaxUnwrapDepth = 16;
constexpr int kMaxStageDepth = 4;

// EOutputBlending values verified against OpenGLDrv.so SetShaderMaterial jump table.
enum EOutputBlending : std::uint8_t {
    OB_Normal = 0,
    OB_Masked = 1,
    OB_Modulate = 2,
    OB_Translucent = 3,
    OB_Invisible = 4,
    OB_Brighten = 5,
    OB_Darken = 6,
};

urgl::Color4f FColorToColor4f(FColor c) {
    return {c.R / 255.0f, c.G / 255.0f, c.B / 255.0f, c.A / 255.0f};
}

urgl::Color4f MultiplyColor(const urgl::Color4f& a, const urgl::Color4f& b) {
    return {a.r * b.r, a.g * b.g, a.b * b.b, a.a * b.a};
}

urgl::TexClamp MapClamp(ETexClampMode mode) {
    return mode == TC_Clamp ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap;
}

bool TryMapRawFormat(ETextureFormat fmt, urgl::TexFormat* outFmt) {
    switch (fmt) {
    case TEXF_DXT1: *outFmt = urgl::TexFormat::DXT1; return true;
    case TEXF_DXT3: *outFmt = urgl::TexFormat::DXT3; return true;
    case TEXF_DXT5: *outFmt = urgl::TexFormat::DXT5; return true;
    case TEXF_RGBA8: *outFmt = urgl::TexFormat::RGBA8; return true;
    case TEXF_L8: *outFmt = urgl::TexFormat::L8; return true;
    default: return false;
    }
}

bool RawMipSize(ETextureFormat fmt, int w, int h, std::size_t* outSize) {
    if (w <= 0 || h <= 0) return false;
    const std::size_t uw = static_cast<std::size_t>(w);
    const std::size_t uh = static_cast<std::size_t>(h);
    switch (fmt) {
    case TEXF_DXT1: {
        const std::size_t bw = std::max<std::size_t>(1, (uw + 3) / 4);
        const std::size_t bh = std::max<std::size_t>(1, (uh + 3) / 4);
        *outSize = bw * bh * 8;
        return true;
    }
    case TEXF_DXT3:
    case TEXF_DXT5: {
        const std::size_t bw = std::max<std::size_t>(1, (uw + 3) / 4);
        const std::size_t bh = std::max<std::size_t>(1, (uh + 3) / 4);
        *outSize = bw * bh * 16;
        return true;
    }
    case TEXF_RGBA8:
        *outSize = uw * uh * 4;
        return true;
    case TEXF_L8:
        *outSize = uw * uh;
        return true;
    default:
        return false;
    }
}

struct RawUnloadItem {
    FTexture* tex = nullptr;
    INT mip = 0;
};

void UnloadRawMips(std::vector<RawUnloadItem>& items) {
    for (const RawUnloadItem& item : items) {
        if (item.tex) item.tex->UnloadRawTextureData(item.mip);
    }
    items.clear();
}

int CollectFaceMips(FTexture* tex, std::size_t faceIdx, bool useRaw, ETextureFormat expectedRawFmt,
                    urgl::TextureUploadDesc& desc, std::deque<std::vector<std::uint8_t>>& tempBufs,
                    std::vector<RawUnloadItem>& toUnload, int* outBaseW, int* outBaseH,
                    bool* outRawFailedOnFirst) {
    if (outRawFailedOnFirst) *outRawFailedOnFirst = false;
    if (!tex) return 0;

    const INT width = tex->GetWidth();
    const INT height = tex->GetHeight();
    const INT numMips = tex->GetNumMips();
    const INT firstMip = std::max(0, tex->GetFirstMip());
    const ETextureFormat fmt = tex->GetFormat();
    if (width <= 0 || height <= 0 || numMips <= 0 || firstMip >= numMips || fmt == TEXF_NODATA) {
        return 0;
    }
    if (useRaw && fmt != expectedRawFmt) {
        if (outRawFailedOnFirst) *outRawFailedOnFirst = true;
        return 0;
    }

    int outMip = 0;
    for (INT m = firstMip; m < numMips && outMip < static_cast<int>(urgl::kMaxTexMips); ++m) {
        if (!tex->IsValidMip(m)) {
            if (outMip == 0) continue;
            break;
        }
        const int mw = std::max(1, width >> m);
        const int mh = std::max(1, height >> m);

        if (outMip == 0) {
            if (outBaseW) *outBaseW = mw;
            if (outBaseH) *outBaseH = mh;
        } else {
            const int expectedW = std::max(1, (*outBaseW) >> outMip);
            const int expectedH = std::max(1, (*outBaseH) >> outMip);
            if (mw != expectedW || mh != expectedH) break;
        }

        if (useRaw) {
            std::size_t sz = 0;
            if (!RawMipSize(fmt, mw, mh, &sz)) {
                if (outMip == 0 && outRawFailedOnFirst) *outRawFailedOnFirst = true;
                break;
            }
            void* raw = tex->GetRawTextureData(m);
            if (!raw) {
                if (outMip == 0 && outRawFailedOnFirst) *outRawFailedOnFirst = true;
                break;
            }
            toUnload.push_back({tex, m});
            desc.mips[faceIdx][outMip] = {raw, sz, mw, mh};
        } else {
            const std::size_t sz =
                static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * 4u;
            std::vector<std::uint8_t>& buf = tempBufs.emplace_back(sz);
            tex->GetTextureData(m, buf.data(), mw * 4, TEXF_RGBA8, 0);
            desc.mips[faceIdx][outMip] = {buf.data(), buf.size(), mw, mh};
        }
        ++outMip;
    }
    return outMip;
}

bool ClassIsA(const UObject* obj, const UClass* target) {
    if (!obj || !target) return false;
    const UClass* cls = ObjectClassOf(obj);
    for (int depth = 0; cls && depth < 64; ++depth) {
        if (cls == target) return true;
        cls = SuperClassOf(cls);
    }
    return false;
}

bool IsMat(const UMaterial* mat, DWORD typeMask, const UClass* cls) {
    if (!mat) return false;
    const DWORD mt = MaterialTypeOf(mat);
    if (mt != 0) return (mt & typeMask) != 0;
    return ClassIsA(reinterpret_cast<const UObject*>(mat), cls);
}

bool VisitedContains(const std::array<UMaterial*, kMaxUnwrapDepth>& visited, int count,
                     UMaterial* mat) {
    for (int i = 0; i < count; ++i) {
        if (visited[i] == mat) return true;
    }
    return false;
}

struct ModifierAccum {
    bool hasFinalBlend = false;
    std::uint8_t fbBlending = 0;
    bool fbZWrite = true;
    bool fbZTest = true;
    bool fbAlphaTest = false;
    std::uint8_t fbAlphaRef = 0;
    bool fbTwoSided = false;

    bool hasColorMod = false;
    urgl::Color4f colorModTint{1.0f, 1.0f, 1.0f, 1.0f};
    bool colorModTwoSided = false;
    bool colorModAlphaBlend = false;

    UMaterial* opacityOverride = nullptr;
    bool opacityOverrideTexMod = false;

    bool hasTexMod = false;
    std::int32_t coordSource = 0;
    std::uint8_t coordCount = 0;
    bool projected = false;
    urgl::Mat4 texMatrix = urgl::Mat4::Identity();
};

UMaterial* UnwrapModifiers(UMaterial* root, float timeSeconds, ModifierAccum& mod) {
    std::array<UMaterial*, kMaxUnwrapDepth> visited{};
    int visitedCount = 0;
    UMaterial* cur = root;

    while (cur && visitedCount < kMaxUnwrapDepth) {
        if (VisitedContains(visited, visitedCount, cur)) break;
        visited[visitedCount++] = cur;

        UMaterial* fallback = MaterialCheckFallback(cur);
        if (fallback && fallback != cur) {
            cur = fallback;
            continue;
        }
        MaterialPreSet(cur, timeSeconds);

        if (IsMat(cur, MT_FinalBlend, &UFinalBlendClass)) {
            if (!mod.hasFinalBlend) {
                const DWORD flags = ReadOffset<DWORD>(cur, kUFinalBlendFlagsOffset);
                mod.fbBlending = ReadOffset<BYTE>(cur, kUFinalBlendFrameBufferBlendingOffset);
                mod.fbZWrite = (flags & 0x01u) != 0;
                mod.fbZTest = (flags & 0x02u) != 0;
                mod.fbAlphaTest = (flags & 0x04u) != 0;
                mod.fbTwoSided = (flags & 0x08u) != 0;
                mod.fbAlphaRef = ReadOffset<BYTE>(cur, kUFinalBlendAlphaRefOffset);
                mod.hasFinalBlend = true;
            }
            cur = ReadOffset<UMaterial*>(cur, kUModifierMaterialOffset);
            continue;
        }
        if (IsMat(cur, MT_ColorModifier, &UColorModifierClass)) {
            const FColor c = ReadOffset<FColor>(cur, kUColorModifierColorOffset);
            const DWORD flags = ReadOffset<DWORD>(cur, kUColorModifierFlagsOffset);
            mod.colorModTint = MultiplyColor(mod.colorModTint, FColorToColor4f(c));
            mod.colorModTwoSided = mod.colorModTwoSided || ((flags & 0x01u) != 0);
            mod.colorModAlphaBlend = mod.colorModAlphaBlend || ((flags & 0x02u) != 0);
            mod.hasColorMod = true;
            cur = ReadOffset<UMaterial*>(cur, kUModifierMaterialOffset);
            continue;
        }
        if (IsMat(cur, MT_OpacityModifier, &UOpacityModifierClass)) {
            if (!mod.opacityOverride) {
                const DWORD flags = ReadOffset<DWORD>(cur, kUOpacityModifierFlagsOffset);
                mod.opacityOverride = ReadOffset<UMaterial*>(cur, kUOpacityModifierOpacityOffset);
                mod.opacityOverrideTexMod = (flags & 0x01u) != 0;
            }
            cur = ReadOffset<UMaterial*>(cur, kUModifierMaterialOffset);
            continue;
        }
        if (IsMat(cur, MT_TexModifier, &UTexModifierClass)) {
            if (FMatrix* matPtr = TexModifierGetMatrix(cur, timeSeconds)) {
                urgl::Mat4 step{};
                std::memcpy(step.m, matPtr, sizeof(step.m));
                // Matches OpenGLDrv.so CheckMaterial: outer modifier left-multiplies inner.
                mod.texMatrix = urgl::Mat4::Multiply(mod.texMatrix, step);
            }
            // Read coord metadata after GetMatrix in case UTexEnvMap/subclasses update them.
            // Verified against OpenGLDrv.so 0x34b53: 13 (TCS_NoChange) preserves prior state.
            const BYTE src = ReadOffset<BYTE>(cur, kUTexModifierTexCoordSourceOffset);
            const BYTE count = ReadOffset<BYTE>(cur, kUTexModifierTexCoordCountOffset);
            const DWORD flags = ReadOffset<DWORD>(cur, kUTexModifierFlagsOffset);
            if (src != kTexCoordSourceNoChange) {
                mod.coordSource = static_cast<std::int32_t>(src);
                mod.coordCount = count;
                mod.projected = (flags & 0x01u) != 0;
            }
            mod.hasTexMod = true;
            cur = ReadOffset<UMaterial*>(cur, kUModifierMaterialOffset);
            continue;
        }
        if (IsMat(cur, MT_Modifier, &UModifierClass)) {
            cur = ReadOffset<UMaterial*>(cur, kUModifierMaterialOffset);
            continue;
        }
        break;
    }
    return cur;
}

void ApplyModifierTexState(const ModifierAccum& mod, urgl::TexStageDesc& stage) {
    if (!mod.hasTexMod) return;
    stage.coordSource = mod.coordSource;
    stage.projected = mod.projected;
    stage.texMatrix = mod.texMatrix;
}

// The bitmap a stage ended up on. For animations `head` owns the Detail properties, while
// `frame` is the texture that supplies the pixels, cache id and name.
struct ResolvedBitmap {
    UMaterial* head = nullptr;
    UMaterial* frame = nullptr;
    FBaseTexture* baseTex = nullptr;
};

void ResolveStage(urgl::UrGLBackend& backend, UMaterial* mat, UViewport* viewport,
                  float timeSeconds, const ModifierAccum* outerMod, urgl::TexStageDesc& stage,
                  urgl::Color4f* outConstColor, bool* outHasConstColor, bool* outVertexColor,
                  urgl::Color4f* outStageTint, int depth = 0,
                  ResolvedBitmap* outBitmap = nullptr) {
    if (outHasConstColor) *outHasConstColor = false;
    if (outVertexColor) *outVertexColor = false;
    if (!mat || depth >= kMaxStageDepth) return;

    ModifierAccum stageMod{};
    if (outerMod && outerMod->hasTexMod) {
        stageMod.hasTexMod = true;
        stageMod.coordSource = outerMod->coordSource;
        stageMod.projected = outerMod->projected;
        stageMod.texMatrix = outerMod->texMatrix;
    }

    UMaterial* base = UnwrapModifiers(mat, timeSeconds, stageMod);
    ApplyModifierTexState(stageMod, stage);
    if (outStageTint && stageMod.hasColorMod) {
        *outStageTint = MultiplyColor(*outStageTint, stageMod.colorModTint);
    }
    if (!base) return;

    if (IsMat(base, MT_BitmapMaterial | MT_Texture, &UBitmapMaterialClass) ||
        ClassIsA(reinterpret_cast<const UObject*>(base), &UTextureClass) ||
        ClassIsA(reinterpret_cast<const UObject*>(base), &UCubemapClass)) {
        UMaterial* frame = BitmapGet(base, static_cast<double>(timeSeconds), viewport);
        UMaterial* texMat = (frame && (IsMat(frame, MT_BitmapMaterial | MT_Texture,
                                             &UBitmapMaterialClass) ||
                                       ClassIsA(reinterpret_cast<const UObject*>(frame),
                                                &UTextureClass) ||
                                       ClassIsA(reinterpret_cast<const UObject*>(frame),
                                                &UCubemapClass)))
                                ? frame
                                : base;
        if (outBitmap) *outBitmap = {base, texMat, nullptr};
        if (FBaseTexture* baseTex = BitmapGetRenderInterface(texMat)) {
            if (outBitmap) outBitmap->baseTex = baseTex;
            const CachedTexRef ref = CacheBaseTexture(backend, baseTex);
            if (ref.valid) {
                stage.texCacheId = ref.cacheId;
                stage.isCubemap = ref.isCubemap;
                stage.isValid = true;
            }
        }
        return;
    }
    if (IsMat(base, MT_ConstantMaterial, &UConstantMaterialClass)) {
        const urgl::Color4f col = FColorToColor4f(ConstantMaterialGetColor(base, timeSeconds));
        stage.hasConstColor = true;
        stage.constColor = col;
        if (outConstColor && outHasConstColor) {
            *outConstColor = col;
            *outHasConstColor = true;
        }
        return;
    }
    if (IsMat(base, MT_VertexColor, &UVertexColorClass)) {
        if (outVertexColor) *outVertexColor = true;
        return;
    }
    if (IsMat(base, MT_Shader, &UShaderClass)) {
        UMaterial* innerDiff = ReadOffset<UMaterial*>(base, kUShaderDiffuseOffset);
        ResolveStage(backend, innerDiff, viewport, timeSeconds, &stageMod, stage, outConstColor,
                     outHasConstColor, outVertexColor, outStageTint, depth + 1, outBitmap);
        return;
    }
    if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        UMaterial* innerM1 = ReadOffset<UMaterial*>(base, kUCombinerMaterial1Offset);
        ResolveStage(backend, innerM1, viewport, timeSeconds, &stageMod, stage, outConstColor,
                     outHasConstColor, outVertexColor, outStageTint, depth + 1, outBitmap);
    }
}

struct NormalMapGuess {
    INT revision = 0;
    bool isNormal = false;
};
std::unordered_map<std::uint64_t, NormalMapGuess> gNormalMapGuesses; // render thread only

// Averages a small mip: tangent-space normals are mostly blue with R and G near the middle.
bool SampleLooksLikeNormalMap(FTexture* tex) {
    const INT width = tex->GetWidth();
    const INT height = tex->GetHeight();
    const INT numMips = tex->GetNumMips();
    if (width <= 0 || height <= 0 || tex->GetFormat() == TEXF_NODATA) return false;

    // First valid mip of at most 16x16, otherwise the smallest valid one.
    INT pick = -1;
    for (INT m = std::max(0, tex->GetFirstMip()); m < numMips && m < 31; ++m) {
        if (!tex->IsValidMip(m)) continue;
        pick = m;
        if ((width >> m) <= 16 && (height >> m) <= 16) break;
    }
    if (pick < 0) return false;

    const std::size_t w = static_cast<std::size_t>(std::max(1, width >> pick));
    const std::size_t h = static_cast<std::size_t>(std::max(1, height >> pick));
    // Padded to whole 4x4 blocks in case the engine decodes tiny DXT mips block-wise.
    std::vector<std::uint8_t> bgra(((w + 3) & ~std::size_t{3}) * ((h + 3) & ~std::size_t{3}) * 4u);
    tex->GetTextureData(pick, bgra.data(), static_cast<INT>(w * 4), TEXF_RGBA8, 0);

    std::uint64_t sumB = 0;
    std::uint64_t sumG = 0;
    std::uint64_t sumR = 0;
    for (std::size_t i = 0; i < w * h; ++i) {
        sumB += bgra[i * 4 + 0];
        sumG += bgra[i * 4 + 1];
        sumR += bgra[i * 4 + 2];
    }
    const double scale = 1.0 / (255.0 * static_cast<double>(w * h));
    const double b = static_cast<double>(sumB) * scale;
    const double g = static_cast<double>(sumG) * scale;
    const double r = static_cast<double>(sumR) * scale;
    return b > 0.65 && r >= 0.35 && r <= 0.65 && g >= 0.35 && g <= 0.65;
}

// Sampled at most once per (cacheId, revision).
bool IsLikelyNormalMap(FBaseTexture* baseTex) {
    if (!baseTex || baseTex->GetRenderTargetInterface() != nullptr) return false;
    const std::uint64_t cacheId = static_cast<std::uint64_t>(baseTex->GetCacheId());
    const INT revision = baseTex->GetRevision();
    try {
        const auto it = gNormalMapGuesses.find(cacheId);
        if (it != gNormalMapGuesses.end() && it->second.revision == revision) {
            return it->second.isNormal;
        }
        FTexture* tex = baseTex->GetTextureInterface();
        const bool isNormal = tex && SampleLooksLikeNormalMap(tex);
        gNormalMapGuesses[cacheId] = {revision, isNormal};
        return isNormal;
    } catch (const std::exception&) {
        return false;
    }
}

// UShader::Detail wins over the diffuse UTexture::Detail. DetailScale == 1.0 marks a normal map,
// provided the pixels look like one.
void ResolveDetail(urgl::UrGLBackend& backend, UMaterial* shader, UMaterial* diffuseTex,
                   UViewport* viewport, float timeSeconds, urgl::MaterialDesc& desc) {
    UMaterial* detailMat = nullptr;
    FLOAT scale = 0.0f;
    if (shader) {
        detailMat = ReadOffset<UMaterial*>(shader, kUShaderDetailOffset);
        scale = ReadOffset<FLOAT>(shader, kUShaderDetailScaleOffset);
    }
    if (!detailMat && (MaterialTypeOf(diffuseTex) & MT_Texture)) {
        detailMat = ReadOffset<UMaterial*>(diffuseTex, kUTextureDetailOffset);
        scale = ReadOffset<FLOAT>(diffuseTex, kUTextureDetailScaleOffset);
    }
    if (!detailMat || !std::isfinite(scale)) return;
    const bool unitScale = std::fabs(scale - 1.0f) < 0.001f;
    if (!unitScale && scale <= 0.0f) return;

    urgl::TexStageDesc stage{};
    ResolvedBitmap bitmap{};
    ResolveStage(backend, detailMat, viewport, timeSeconds, nullptr, stage, nullptr, nullptr,
                 nullptr, nullptr, 0, &bitmap);
    if (!stage.isValid || stage.isCubemap) return;
    if (unitScale && IsLikelyNormalMap(bitmap.baseTex)) {
        desc.hasNormalMap = true;
        desc.normalMapCacheId = stage.texCacheId;
    } else {
        desc.hasDetail = true;
        desc.detailCacheId = stage.texCacheId;
        desc.detailScale = scale;
    }
}

void ApplyShaderOutputBlending(std::uint8_t outputBlending, bool hasOpacity,
                               urgl::MaterialDesc& desc) {
    switch (outputBlending) {
    case OB_Normal:
        if (hasOpacity) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        } else {
            desc.blendMode = urgl::BlendMode::Overwrite;
            desc.zWrite = true;
        }
        desc.alphaTest = false;
        desc.alphaRef = 0;
        break;
    case OB_Masked:
        desc.blendMode = urgl::BlendMode::Overwrite;
        desc.zWrite = true;
        desc.alphaTest = true;
        desc.alphaRef = 127;
        break;
    case OB_Modulate:
        desc.blendMode = urgl::BlendMode::Modulate;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    case OB_Translucent:
        desc.blendMode = urgl::BlendMode::Translucent;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    case OB_Invisible:
        desc.blendMode = urgl::BlendMode::Invisible;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    case OB_Brighten:
        desc.blendMode = urgl::BlendMode::Brighten;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    case OB_Darken:
        desc.blendMode = urgl::BlendMode::Darken;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    default:
        desc.blendMode = urgl::BlendMode::Overwrite;
        desc.zWrite = true;
        desc.alphaTest = false;
        break;
    }
}

bool UploadSidecar(urgl::UrGLBackend& backend, std::uint64_t cacheId,
                   const std::vector<urgl::Image>& mips, urgl::TexClamp uClamp,
                   urgl::TexClamp vClamp) {
    if (mips.empty()) return false;
    urgl::TextureUploadDesc desc{};
    desc.cacheId = cacheId;
    desc.uClamp = uClamp; // the backend picks the sampler from these
    desc.vClamp = vClamp;
    desc.revision = 1;
    desc.width = mips[0].width;
    desc.height = mips[0].height;
    desc.format = urgl::TexFormat::RGBA8;
    desc.numMips = static_cast<std::int32_t>(std::min(mips.size(), urgl::kMaxTexMips));
    for (std::int32_t m = 0; m < desc.numMips; ++m) {
        const urgl::Image& img = mips[static_cast<std::size_t>(m)];
        desc.mips[0][m] = {img.bgra.data(), img.bgra.size(), img.width, img.height};
    }
    return backend.UploadTexture2D(desc) != 0;
}

// UObject::GetFullName runs at most once per diffuse texture cache id.
// `diffuseTex` must be the texture `cacheId` came from. Sidecars take its clamp modes.
const urgl::SidecarLookupResult& LookupSidecar(urgl::UrGLBackend& backend,
                                               urgl::SidecarStore& sidecars,
                                               const UMaterial* diffuseTex,
                                               std::uint64_t cacheId, urgl::TexClamp uClamp,
                                               urgl::TexClamp vClamp) {
    if (const urgl::SidecarLookupResult* known = sidecars.Find(cacheId)) {
        const auto lost = [&backend](std::uint64_t id) {
            return id != 0 && !backend.ResourceCached(id);
        };
        // A re-created GL context drops our textures: start over.
        if (!lost(known->normalId) && !lost(known->ormId) && !lost(known->emissiveId)) {
            return *known;
        }
        sidecars.Clear();
    }

    try {
        TCHAR wide[4096];
        wide[0] = 0;
        const TCHAR* full = UObjectGetFullName(diffuseTex, wide);
        std::string name;
        for (std::size_t i = 0; full && full[i] && i < 4095; ++i) {
            name.push_back(full[i] > 0 && full[i] < 128 ? static_cast<char>(full[i]) : '?');
        }
        std::string pkg;
        std::string tex;
        urgl::ParseUTextureFullName(name.c_str(), pkg, tex); // failure leaves a cached miss
        return sidecars.Resolve(
            cacheId, pkg, tex,
            [&backend, uClamp, vClamp](std::uint64_t id, const std::vector<urgl::Image>& mips) {
                return UploadSidecar(backend, id, mips, uClamp, vClamp);
            });
    } catch (const std::exception&) {
        // Building the name failed: an empty name resolves to a cached miss.
        return sidecars.Resolve(cacheId, std::string(), std::string(), {});
    }
}

// Adds sidecar maps, INI overrides and alpha cutout to a material whose diffuse is stage 0.
// Returns true when the cutout was set by UrGLDrv_Materials.ini.
bool ApplySidecar(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars,
                  const ResolvedBitmap& bitmap, bool defaultCutout, bool keepBlend,
                  urgl::MaterialDesc& desc) {
    float cutout = defaultCutout ? 0.5f : 0.0f;
    bool iniCutout = false;
    const urgl::TexStageDesc& diffuse = desc.stages[0];
    if (bitmap.frame && bitmap.baseTex && diffuse.isValid && !diffuse.isCubemap &&
        sidecars.Active()) {
        const urgl::SidecarLookupResult& side = LookupSidecar(
            backend, sidecars, bitmap.frame, diffuse.texCacheId,
            MapClamp(bitmap.baseTex->GetUClamp()), MapClamp(bitmap.baseTex->GetVClamp()));
        const urgl::MaterialOverrides& ini = side.ini;
        if (side.normalId) {
            desc.hasNormalMap = true;
            desc.normalMapCacheId = side.normalId;
        }
        if (side.ormId || ini.RequestsPbr()) {
            desc.hasPbrOrm = true;
            desc.pbrOrmCacheId = side.ormId;
            desc.ormChannels = side.ormChannels;
        }
        desc.roughness = ini.roughness.value_or(desc.roughness);
        desc.metallic = ini.metallic.value_or(desc.metallic);
        desc.normalStrength = ini.normalStrength.value_or(desc.normalStrength);
        desc.specularScale = ini.specularScale.value_or(desc.specularScale);
        desc.bareSkinMatte = ini.bareSkinMatte.value_or(desc.bareSkinMatte);
        desc.flipNormalY = ini.flipNormalY.value_or(desc.flipNormalY);
        cutout = ini.alphaCutout.value_or(cutout);
        iniCutout = ini.alphaCutout.has_value();

        // Emissive takes the self-illumination slots only when the material leaves them free.
        if (side.emissiveId && !desc.useConstantColor && !desc.stages[4].isValid &&
            !desc.stages[4].hasConstColor) {
            desc.stages[4] = desc.stages[0];
            desc.stages[4].texCacheId = side.emissiveId;
            desc.stages[5] = desc.stages[4];
            // Plain textures have no self-illumination; the shader path is otherwise identical.
            desc.mode = urgl::MaterialMode::Shader;
        }
    }
    if (cutout > 0.0f) {
        desc.alphaCutout = cutout;
        // A cutout is opaque: write depth instead of blending, so strands need no sorting.
        if (!keepBlend && desc.blendMode == urgl::BlendMode::AlphaBlend) {
            desc.blendMode = urgl::BlendMode::Overwrite;
            desc.zWrite = true;
        }
    }
    return iniCutout;
}

urgl::BlendMode MapParticleBlending(INT blending) {
    // Verified against OpenGLDrv.so SetParticleMaterial jump table (0x1ed4c).
    switch (std::clamp<INT>(blending, 0, 6)) {
    case 0: return urgl::BlendMode::Overwrite;     // PTDS_Regular
    case 1: return urgl::BlendMode::AlphaBlend;    // PTDS_AlphaBlend
    case 2: return urgl::BlendMode::Modulate;      // PTDS_Modulated
    case 3: return urgl::BlendMode::Translucent;   // PTDS_Translucent
    case 4: return urgl::BlendMode::AlphaModulate; // PTDS_AlphaModulate
    case 5: return urgl::BlendMode::Darken;        // PTDS_Darken
    case 6: return urgl::BlendMode::Brighten;      // PTDS_Brighten
    default: return urgl::BlendMode::Overwrite;
    }
}

} // namespace

void ForgetTextureAnalysis(std::uint64_t cacheId) { gNormalMapGuesses.erase(cacheId); }

void ClearTextureAnalysis() { gNormalMapGuesses.clear(); }

CachedTexRef CacheBaseTexture(urgl::UrGLBackend& backend, FBaseTexture* baseTex) {
    if (!baseTex) return {};
    const std::uint64_t cacheId = static_cast<std::uint64_t>(baseTex->GetCacheId());
    if (!cacheId) return {};

    if (baseTex->GetRenderTargetInterface() != nullptr) {
        const INT w = baseTex->GetWidth();
        const INT h = baseTex->GetHeight();
        if (w <= 0 || h <= 0) return {};
        return {cacheId, false, backend.EnsureRenderTarget(cacheId, w, h)};
    }

    const std::int32_t revision = baseTex->GetRevision();
    bool cachedIsCube = false;
    if (backend.IsTextureCached(cacheId, revision, &cachedIsCube)) {
        return {cacheId, cachedIsCube, true};
    }

    const INT baseW = baseTex->GetWidth();
    const INT baseH = baseTex->GetHeight();
    const ETextureFormat baseFmt = baseTex->GetFormat();
    const INT numMips = baseTex->GetNumMips();
    const INT firstMip = std::max(0, baseTex->GetFirstMip());
    if (baseW <= 0 || baseH <= 0 || baseFmt == TEXF_NODATA || numMips <= 0 ||
        firstMip >= numMips) {
        return {};
    }

    urgl::TexFormat rawUploadFmt = urgl::TexFormat::RGBA8;
    const bool canTryRaw = TryMapRawFormat(baseFmt, &rawUploadFmt);

    urgl::TextureUploadDesc desc{};
    desc.cacheId = cacheId;
    desc.revision = revision;
    desc.uClamp = MapClamp(baseTex->GetUClamp());
    desc.vClamp = MapClamp(baseTex->GetVClamp());

    std::deque<std::vector<std::uint8_t>> tempBufs;
    std::vector<RawUnloadItem> toUnload;

    if (FCubemap* cube = baseTex->GetCubemapInterface()) {
        std::array<FTexture*, urgl::kMaxCubemapFaces> faces{};
        for (std::size_t f = 0; f < urgl::kMaxCubemapFaces; ++f) {
            faces[f] = cube->GetFace(static_cast<INT>(f));
            if (!faces[f]) return {};
        }

        const auto populateCube = [&](bool useRaw, int* outMinMips, bool* outRawFail) {
            *outRawFail = false;
            int minMips = static_cast<int>(urgl::kMaxTexMips);
            int refW = 0;
            int refH = 0;
            for (std::size_t f = 0; f < urgl::kMaxCubemapFaces; ++f) {
                int faceW = 0;
                int faceH = 0;
                bool rawFail = false;
                const int mips =
                    CollectFaceMips(faces[f], f, useRaw, baseFmt, desc, tempBufs, toUnload, &faceW,
                                    &faceH, &rawFail);
                if (rawFail) {
                    *outRawFail = true;
                    *outMinMips = 0;
                    return;
                }
                if (mips == 0) {
                    *outMinMips = 0;
                    return;
                }
                if (f == 0) {
                    refW = faceW;
                    refH = faceH;
                } else if (faceW != refW || faceH != refH) {
                    *outMinMips = 0;
                    return;
                }
                minMips = std::min(minMips, mips);
            }
            desc.width = refW;
            desc.height = refH;
            desc.numMips = minMips;
            desc.isCubemap = true;
            desc.format = useRaw ? rawUploadFmt : urgl::TexFormat::RGBA8;
            *outMinMips = minMips;
        };

        int minMips = 0;
        bool rawFail = false;
        populateCube(canTryRaw, &minMips, &rawFail);
        if (canTryRaw && rawFail) {
            UnloadRawMips(toUnload);
            std::memset(desc.mips, 0, sizeof(desc.mips));
            tempBufs.clear();
            populateCube(false, &minMips, &rawFail);
        }
        if (minMips <= 0) {
            UnloadRawMips(toUnload);
            return {};
        }
        const urgl::GLuint handle = backend.UploadCubemap(desc);
        UnloadRawMips(toUnload);
        return {cacheId, true, handle != 0};
    }

    FTexture* tex = baseTex->GetTextureInterface();
    if (!tex) return {};

    int outW = 0;
    int outH = 0;
    bool rawFail = false;
    int mips = CollectFaceMips(tex, 0, canTryRaw, baseFmt, desc, tempBufs, toUnload, &outW, &outH,
                               &rawFail);
    bool usedRaw = canTryRaw;
    if (canTryRaw && rawFail) {
        UnloadRawMips(toUnload);
        std::memset(desc.mips, 0, sizeof(desc.mips));
        tempBufs.clear();
        usedRaw = false;
        mips = CollectFaceMips(tex, 0, false, baseFmt, desc, tempBufs, toUnload, &outW, &outH,
                               &rawFail);
    }
    if (mips <= 0) {
        UnloadRawMips(toUnload);
        return {};
    }

    desc.width = outW;
    desc.height = outH;
    desc.numMips = mips;
    desc.isCubemap = false;
    desc.format = usedRaw ? rawUploadFmt : urgl::TexFormat::RGBA8;
    const urgl::GLuint handle = backend.UploadTexture2D(desc);
    UnloadRawMips(toUnload);
    return {cacheId, false, handle != 0};
}

urgl::MaterialDesc TranslateMaterial(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars,
                                     UMaterial* material, UViewport* viewport, float timeSeconds,
                                     bool lightingOnly) {
    urgl::MaterialDesc desc{};
    if (lightingOnly) {
        desc.mode = urgl::MaterialMode::LightingOnly;
        return desc;
    }
    if (!material) {
        desc.mode = urgl::MaterialMode::Simple;
        return desc;
    }

    ModifierAccum rootMod{};
    bool iniAlphaCutout = false;
    UMaterial* base = UnwrapModifiers(material, timeSeconds, rootMod);
    desc.colorModTint = rootMod.colorModTint;
    desc.twoSided = rootMod.colorModTwoSided;

    if (!base) {
        desc.mode = urgl::MaterialMode::Simple;
    } else if (IsMat(base, MT_Shader, &UShaderClass)) {
        desc.mode = urgl::MaterialMode::Shader;
        UMaterial* diffuseMat = ReadOffset<UMaterial*>(base, kUShaderDiffuseOffset);
        UMaterial* opacityMat = rootMod.opacityOverride
                                    ? rootMod.opacityOverride
                                    : ReadOffset<UMaterial*>(base, kUShaderOpacityOffset);
        UMaterial* specMat = ReadOffset<UMaterial*>(base, kUShaderSpecularOffset);
        UMaterial* specMaskMat = ReadOffset<UMaterial*>(base, kUShaderSpecularityMaskOffset);
        UMaterial* selfIllumMat = ReadOffset<UMaterial*>(base, kUShaderSelfIlluminationOffset);
        UMaterial* selfIllumMaskMat =
            ReadOffset<UMaterial*>(base, kUShaderSelfIlluminationMaskOffset);

        bool hasConstDiff = false;
        urgl::Color4f constDiff{};
        ResolvedBitmap diffuse{};
        ResolveStage(backend, diffuseMat, viewport, timeSeconds, &rootMod, desc.stages[0],
                     &constDiff, &hasConstDiff, nullptr, &desc.colorModTint, 0, &diffuse);
        if (hasConstDiff) {
            desc.useConstantColor = true;
            desc.constantColor = constDiff;
        }
        const ModifierAccum* opacityOuter =
            (rootMod.opacityOverride && rootMod.opacityOverrideTexMod) ? nullptr : &rootMod;
        ResolveStage(backend, opacityMat, viewport, timeSeconds, opacityOuter, desc.stages[1],
                     nullptr, nullptr, nullptr, nullptr);
        ResolveStage(backend, specMat, viewport, timeSeconds, &rootMod, desc.stages[2], nullptr,
                     nullptr, nullptr, nullptr);
        ResolveStage(backend, specMaskMat, viewport, timeSeconds, &rootMod, desc.stages[3], nullptr,
                     nullptr, nullptr, nullptr);
        ResolveStage(backend, selfIllumMat, viewport, timeSeconds, &rootMod, desc.stages[4],
                     nullptr, nullptr, nullptr, nullptr);
        ResolveStage(backend, selfIllumMaskMat, viewport, timeSeconds, &rootMod, desc.stages[5],
                     nullptr, nullptr, nullptr, nullptr);
        ResolveDetail(backend, base, diffuse.head, viewport, timeSeconds, desc);

        const DWORD flags = ReadOffset<DWORD>(base, kUShaderFlagsOffset);
        desc.twoSided = desc.twoSided || ((flags & 0x01u) != 0) || ((flags & 0x20u) != 0);
        desc.wireframe = (flags & 0x02u) != 0;
        desc.modulateLighting2X = (flags & 0x04u) != 0;
        desc.performLightingOnSpecular = (flags & 0x08u) != 0;
        desc.modulateSpecular2X = (flags & 0x10u) != 0;

        const BYTE outBlend = ReadOffset<BYTE>(base, kUShaderOutputBlendingOffset);
        ApplyShaderOutputBlending(outBlend, desc.stages[1].isValid || desc.stages[1].hasConstColor,
                                  desc);
        if (rootMod.colorModAlphaBlend && desc.blendMode == urgl::BlendMode::Overwrite) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
        // Checked before ApplySidecar, so hasNormalMap means the shader's own detail normal map.
        const bool hairCutout =
            ReadOffset<UMaterial*>(base, kUShaderDetailOffset) != nullptr && desc.hasNormalMap &&
            desc.stages[1].isValid && !rootMod.opacityOverride &&
            (outBlend == OB_Normal || outBlend == OB_Masked);
        iniAlphaCutout = ApplySidecar(backend, sidecars, diffuse, hairCutout,
                                      rootMod.colorModAlphaBlend, desc);
    } else if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        UMaterial* m1 = ReadOffset<UMaterial*>(base, kUCombinerMaterial1Offset);
        UMaterial* m2 = ReadOffset<UMaterial*>(base, kUCombinerMaterial2Offset);
        UMaterial* mask = ReadOffset<UMaterial*>(base, kUCombinerMaskOffset);
        const BYTE co = ReadOffset<BYTE>(base, kUCombinerCombineOperationOffset);
        const BYTE ao = ReadOffset<BYTE>(base, kUCombinerAlphaOperationOffset);
        const DWORD flags = ReadOffset<DWORD>(base, kUCombinerFlagsOffset);

        bool m1Const = false;
        bool m1Vert = false;
        urgl::Color4f m1Color{};
        ResolveStage(backend, m1, viewport, timeSeconds, &rootMod, desc.stages[0], &m1Color,
                     &m1Const, &m1Vert, &desc.colorModTint);
        ResolveStage(backend, m2, viewport, timeSeconds, &rootMod, desc.stages[1], nullptr, nullptr,
                     nullptr, nullptr);
        ResolveStage(backend, mask, viewport, timeSeconds, &rootMod, desc.stages[2], nullptr,
                     nullptr, nullptr, nullptr);

        if (m1Const && (!m2 || co == 0)) {
            desc.mode = urgl::MaterialMode::Simple;
            desc.useConstantColor = true;
            desc.constantColor = m1Color;
            desc.stages[1] = urgl::TexStageDesc{};
        } else if (m1Vert && (!m2 || co == 0)) {
            desc.mode = urgl::MaterialMode::Simple;
            desc.useVertexColor = true;
            desc.stages[1] = urgl::TexStageDesc{};
        } else {
            desc.mode = urgl::MaterialMode::Combiner;
            desc.combineOp = static_cast<urgl::CombineOp>(std::min<std::uint8_t>(co, 7));
            desc.alphaOp = static_cast<urgl::AlphaOp>(std::min<std::uint8_t>(ao, 4));
            desc.invertMask = (flags & 0x01u) != 0;
            desc.modulate2X = (flags & 0x02u) != 0;
            desc.modulate4X = (flags & 0x04u) != 0;
        }
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
    } else if (IsMat(base, MT_BitmapMaterial | MT_Texture, &UBitmapMaterialClass) ||
               ClassIsA(reinterpret_cast<const UObject*>(base), &UTextureClass) ||
               ClassIsA(reinterpret_cast<const UObject*>(base), &UCubemapClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        ResolvedBitmap diffuse{};
        ResolveStage(backend, base, viewport, timeSeconds, &rootMod, desc.stages[0], nullptr,
                     nullptr, nullptr, nullptr, 0, &diffuse);
        ResolveDetail(backend, nullptr, diffuse.head, viewport, timeSeconds, desc);
        if (IsMat(base, MT_Texture, &UTextureClass)) {
            // Verified against Engine.so UTexture::IsTransparent/RequiresSorting and OpenGLDrv.so 0x2e383:
            // offset +0xc8 bit 0 = bMasked, bit 1 = bAlphaTexture, bit 2 = bTwoSided.
            const DWORD texFlags = ReadOffset<DWORD>(base, 0xc8);
            if (texFlags & 0x01u) {
                desc.alphaTest = true;
                desc.alphaRef = 127;
            }
            if (texFlags & 0x02u) {
                desc.blendMode = urgl::BlendMode::AlphaBlend;
                desc.zWrite = false;
            }
            if (texFlags & 0x04u) {
                desc.twoSided = true;
            }
        }
        if (rootMod.opacityOverride) {
            const ModifierAccum* opacityOuter =
                rootMod.opacityOverrideTexMod ? nullptr : &rootMod;
            ResolveStage(backend, rootMod.opacityOverride, viewport, timeSeconds, opacityOuter,
                         desc.stages[1], nullptr, nullptr, nullptr, nullptr);
            if (desc.stages[1].isValid || desc.stages[1].hasConstColor) {
                desc.blendMode = urgl::BlendMode::AlphaBlend;
                desc.zWrite = false;
            }
        }
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
        iniAlphaCutout = ApplySidecar(backend, sidecars, diffuse, false,
                                      rootMod.colorModAlphaBlend, desc);
    } else if (IsMat(base, MT_ConstantMaterial, &UConstantMaterialClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        desc.useConstantColor = true;
        desc.constantColor = FColorToColor4f(ConstantMaterialGetColor(base, timeSeconds));
        if (rootMod.opacityOverride) {
            const ModifierAccum* opacityOuter =
                rootMod.opacityOverrideTexMod ? nullptr : &rootMod;
            ResolveStage(backend, rootMod.opacityOverride, viewport, timeSeconds, opacityOuter,
                         desc.stages[1], nullptr, nullptr, nullptr, nullptr);
            if (desc.stages[1].isValid || desc.stages[1].hasConstColor) {
                desc.blendMode = urgl::BlendMode::AlphaBlend;
                desc.zWrite = false;
            }
        }
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
    } else if (IsMat(base, MT_VertexColor, &UVertexColorClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        desc.useVertexColor = true;
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
    } else if (IsMat(base, MT_TerrainMaterial, &UTerrainMaterialClass)) {
        const FArray layers = ReadOffset<FArray>(base, kUTerrainMaterialLayersOffset);
        if (layers.ArrayNum > 0 && layers.Data != nullptr) {
            const BYTE* layer0 = static_cast<const BYTE*>(layers.Data);
            UMaterial* layerTex = ReadOffset<UMaterial*>(layer0, kTerrainLayerTextureOffset);
            UMaterial* alphaWeight =
                ReadOffset<UMaterial*>(layer0, kTerrainLayerAlphaWeightOffset);
            const FMatrix layerMat =
                ReadOffset<FMatrix>(layer0, kTerrainLayerTextureMatrixOffset);
            const DWORD terrFlags = ReadOffset<DWORD>(base, kUTerrainMaterialFlagsOffset);
            const bool firstPass = (terrFlags & 0x01u) != 0;

            desc.mode = urgl::MaterialMode::Terrain;
            ModifierAccum layerMod{};
            layerMod.hasTexMod = true;
            layerMod.coordSource = kTexCoordSourceWorldCoords;
            std::memcpy(layerMod.texMatrix.m, &layerMat, sizeof(layerMod.texMatrix.m));
            ResolveStage(backend, layerTex, viewport, timeSeconds, &layerMod, desc.stages[0],
                         nullptr, nullptr, nullptr, nullptr);
            if (alphaWeight) {
                ResolveStage(backend, alphaWeight, viewport, timeSeconds, nullptr, desc.stages[1],
                             nullptr, nullptr, nullptr, nullptr);
                desc.stages[1].coordSource = 0;
                desc.stages[1].projected = false;
                desc.stages[1].texMatrix = urgl::Mat4::Identity();
            }
            if (firstPass) {
                desc.blendMode = urgl::BlendMode::Overwrite;
                desc.zWrite = true;
                desc.zTest = true;
                desc.alphaTest = false;
            } else {
                desc.blendMode = urgl::BlendMode::AlphaBlend;
                desc.zWrite = false;
                desc.zTest = true;
                desc.alphaTest = true;
                desc.alphaRef = 0;
            }
            desc.twoSided = false;
            desc.useVertexColor = true;
        } else {
            desc.mode = urgl::MaterialMode::Simple;
            desc.useVertexColor = true;
        }
    } else if (IsMat(base, MT_ParticleMaterial, &UParticleMaterialClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        desc.useVertexColor = true;
        UMaterial* bitmapMat = ReadOffset<UMaterial*>(base, kUParticleMaterialBitmapMaterialOffset);
        if (bitmapMat) {
            ResolveStage(backend, bitmapMat, viewport, timeSeconds, &rootMod, desc.stages[0],
                         nullptr, nullptr, nullptr, nullptr);
        }
        desc.blendMode =
            MapParticleBlending(ReadOffset<INT>(base, kUParticleMaterialBlendingOffset));
        desc.twoSided =
            desc.twoSided || (ReadOffset<UBOOL>(base, kUParticleMaterialRenderTwoSidedOffset) != 0);
        desc.alphaTest = (ReadOffset<UBOOL>(base, kUParticleMaterialAlphaTestOffset) != 0);
        desc.alphaRef = ReadOffset<BYTE>(base, kUParticleMaterialAlphaRefOffset);
        desc.zTest = (ReadOffset<UBOOL>(base, kUParticleMaterialZTestOffset) != 0);
        desc.zWrite = (ReadOffset<UBOOL>(base, kUParticleMaterialZWriteOffset) != 0);
    } else if (IsMat(base, MT_ProjectorMaterial, &UProjectorMaterialClass)) {
        // Verified against OpenGLDrv.so SetProjectorMaterial:
        // Projected is +0x78 (Gradient is +0x70), FrameBufferBlending is +0x89,
        // Matrix is +0x8c (64B unaligned), flags are +0x10c (bit 0 bProjected, bit 6 bTwoSided).
        // Vertex shader multiplies worldPos by uTexMatrix[0] for TCS_ProjectorCoords (12),
        // matching row-vector v_local * LocalToWorld * Matrix.
        UMaterial* projectedMat =
            ReadOffset<UMaterial*>(base, kUProjectorMaterialProjectedOffset);
        const BYTE fbBlend =
            ReadOffset<BYTE>(base, kUProjectorMaterialFrameBufferBlendingOffset);
        const FMatrix projMat = ReadOffset<FMatrix>(base, kUProjectorMaterialMatrixOffset);
        const DWORD projFlags = ReadOffset<DWORD>(base, kUProjectorMaterialFlagsOffset);
        const bool isProjected = (projFlags & 0x01u) != 0;

        desc.mode = urgl::MaterialMode::Simple;
        desc.useVertexColor = true;
        desc.zWrite = false;
        desc.zTest = true;
        desc.twoSided = desc.twoSided || ((projFlags & 0x40u) != 0);
        if (fbBlend == 2) desc.blendMode = urgl::BlendMode::AlphaBlend;
        else if (fbBlend == 3) desc.blendMode = urgl::BlendMode::Translucent;
        else desc.blendMode = urgl::BlendMode::Modulate;

        if (projectedMat) {
            ModifierAccum projMod{};
            projMod.hasTexMod = true;
            projMod.coordSource = kTexCoordSourceProjectorCoords;
            projMod.projected = isProjected;
            std::memcpy(projMod.texMatrix.m, &projMat, sizeof(projMod.texMatrix.m));
            ResolveStage(backend, projectedMat, viewport, timeSeconds, &projMod, desc.stages[0],
                         nullptr, nullptr, nullptr, nullptr);
            desc.stages[0].coordSource = kTexCoordSourceProjectorCoords;
            desc.stages[0].projected = isProjected;
        }
        if (!desc.stages[0].isValid && !desc.stages[0].hasConstColor) {
            desc.blendMode = urgl::BlendMode::Invisible;
        }
    } else {
        // Safe fallback for unknown material subclasses.
        desc.mode = urgl::MaterialMode::Simple;
        desc.useVertexColor = true;
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
    }

    if (rootMod.hasFinalBlend) {
        if (rootMod.fbBlending <= 7) {
            desc.blendMode = static_cast<urgl::BlendMode>(rootMod.fbBlending);
        }
        desc.zWrite = rootMod.fbZWrite;
        desc.zTest = rootMod.fbZTest;
        desc.alphaTest = rootMod.fbAlphaTest;
        desc.alphaRef = rootMod.fbAlphaRef;
        desc.twoSided = desc.twoSided || rootMod.fbTwoSided;
        // FinalBlend states its own alpha rules; only an explicit INI cutout survives it.
        if (!iniAlphaCutout) desc.alphaCutout = 0.0f;
    }

    return desc;
}

} // namespace urgl_linux
