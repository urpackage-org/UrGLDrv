#include "material_translate.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <exception>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if !defined(_WIN32) // on Windows (Win32/Win64) these names come from the ABI header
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
// Core.so: static TArray<FNameEntry*> FName::Names
extern FArray FNameNames __asm__("_ZN5FName5NamesE");
}
#endif

namespace urgl_linux {

namespace {

constexpr int kMaxUnwrapDepth = 16;
constexpr int kMaxStageDepth = 4;
constexpr int kMaxExprDepth = 8;

// Passed by value so shared subtrees remain legal on sibling branches.
struct MaterialPath {
    std::array<UMaterial*, kMaxExprDepth> visited{};
    int depth = 0;

    bool Enter(UMaterial* base) {
        if (!base || depth >= kMaxExprDepth) return false;
        for (int i = 0; i < depth; ++i) {
            if (visited[i] == base) return false;
        }
        visited[depth++] = base;
        return true;
    }
};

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
    const auto size = [outSize](std::size_t x, std::size_t y, std::size_t bytes) {
        if (x > SIZE_MAX / y / bytes) return false;
        *outSize = x * y * bytes;
        return true;
    };
    switch (fmt) {
    case TEXF_DXT1:
        return size((uw + 3) / 4, (uh + 3) / 4, 8);
    case TEXF_DXT3:
    case TEXF_DXT5:
        return size((uw + 3) / 4, (uh + 3) / 4, 16);
    case TEXF_RGBA8:
        return size(uw, uh, 4);
    case TEXF_L8:
        return size(uw, uh, 1);
    default:
        return false;
    }
}

bool IsDxt(ETextureFormat fmt) {
    return fmt == TEXF_DXT1 || fmt == TEXF_DXT3 || fmt == TEXF_DXT5;
}

// A damaged package can hold fewer bytes than the mip's size needs. FStaticTexture::IsValidMip
// only checks for a nonempty array and GetRawTextureData loads it, so ask after that call. The
// count is used only if the engine's array really is where the returned pointer came from.
bool DxtMipTruncated(FTexture* tex, INT mip, const void* raw, std::size_t required) {
    const UTexture* owner = tex->GetUTexture();
    if (!owner) return false; // a standalone FTexture exposes only the raw pointer
    const auto mips = ReadOffset<FArray>(owner, kUTextureMipsOffset);
    if (!mips.Data || mip >= mips.ArrayNum) return false;
    const auto bytes = ReadOffset<FArray>(mips.Data, mip * kMipmapStride + kMipmapDataOffset);
    return bytes.Data == raw && bytes.ArrayNum >= 0 &&
           static_cast<std::size_t>(bytes.ArrayNum) < required;
}

// The engine decodes a DXT mip without looking at its length, so ask before GetTextureData.
bool DxtMipDamaged(FTexture* tex, INT mip, int w, int h) {
    const ETextureFormat fmt = tex->GetFormat();
    std::size_t size = 0;
    if (!IsDxt(fmt) || !RawMipSize(fmt, w, h, &size)) return false;
    const void* raw = tex->GetRawTextureData(mip);
    if (!raw) return false;
    const bool damaged = DxtMipTruncated(tex, mip, raw, size);
    tex->UnloadRawTextureData(mip);
    return damaged;
}

bool DecodeDxtMip(ETextureFormat fmt, int w, int h, const void* raw, std::size_t size,
                  std::vector<BYTE>& pixels) {
    if (w > urgl::kMaxSidecarDimension || h > urgl::kMaxSidecarDimension) return false;
    // Wrap the engine's blocks in a single-level DDS for the shared BGRA decoder.
    std::vector<BYTE> dds(128 + size);
    std::memcpy(dds.data(), "DDS ", 4);
    dds[4] = 124;
    WriteOffset<DWORD>(dds.data(), 12, h);
    WriteOffset<DWORD>(dds.data(), 16, w);
    dds[76] = 32;
    dds[80] = 4; // DDPF_FOURCC
    const char* code = fmt == TEXF_DXT1 ? "DXT1" : fmt == TEXF_DXT3 ? "DXT3" : "DXT5";
    std::memcpy(dds.data() + 84, code, 4);
    std::memcpy(dds.data() + 128, raw, size);
    urgl::Image image;
    if (!urgl::DecodeDDS(dds.data(), dds.size(), image)) return false;
    pixels = std::move(image.bgra);
    return true;
}

// Every successful raw read pins an engine mip until upload completes.
// Recording a pin must never allocate, even if decoding the next face fails.
class RawMips {
    struct Item { FTexture* tex; INT mip; };
    std::array<Item, urgl::kMaxCubemapFaces * urgl::kMaxTexMips> items_;
    std::size_t first_ = 0, count_ = 0;

public:
    RawMips() = default;
    RawMips(const RawMips&) = delete;
    RawMips& operator=(const RawMips&) = delete;

    void* Read(FTexture* tex, INT mip) {
        if (count_ == items_.size()) return nullptr;
        void* data = tex->GetRawTextureData(mip);
        if (data) items_[count_++] = {tex, mip};
        return data;
    }

    void Release() {
        while (first_ < count_) {
            const auto& item = items_[first_++];
            item.tex->UnloadRawTextureData(item.mip);
        }
        first_ = count_ = 0;
    }

    ~RawMips() {
        // During unwinding keep the original exception and try each remaining
        // unload once, even if an engine callback itself throws.
        while (first_ < count_) {
            try { Release(); } catch (...) {}
        }
    }
};

int CollectFaceMips(FTexture* tex, std::size_t faceIdx, bool useRaw, bool decodeDxt,
                    ETextureFormat expectedRawFmt,
                    urgl::TextureUploadDesc& desc, std::deque<std::vector<std::uint8_t>>& tempBufs,
                    RawMips& toUnload, int* outBaseW, int* outBaseH,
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
    for (INT m = firstMip; m < numMips && m < 31 && outMip < static_cast<int>(urgl::kMaxTexMips); ++m) {
        if (!TextureMipValid(tex, m)) {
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
            void* raw = toUnload.Read(tex, m);
            if (!raw) {
                if (outMip == 0 && outRawFailedOnFirst) *outRawFailedOnFirst = true;
                break;
            }
            if (IsDxt(fmt) && DxtMipTruncated(tex, m, raw, sz)) break;
            if (decodeDxt) {
                auto& buf = tempBufs.emplace_back();
                if (!DecodeDxtMip(fmt, mw, mh, raw, sz, buf)) break;
                desc.mips[faceIdx][outMip] = {buf.data(), buf.size(), mw, mh};
            } else {
                desc.mips[faceIdx][outMip] = {raw, sz, mw, mh};
            }
        } else {
            // The engine may decode whole DXT blocks even for partial edge blocks.
            if (mw > INT_MAX / 4 || mh > INT_MAX - 3) break;
            const int allocW = (mw + 3) & ~3;
            const int allocH = (mh + 3) & ~3;
            std::size_t sz = 0;
            if (!RawMipSize(TEXF_RGBA8, allocW, allocH, &sz)) break;
            std::vector<std::uint8_t>& buf = tempBufs.emplace_back(sz);
            tex->GetTextureData(m, buf.data(), mw * 4, TEXF_RGBA8, 0);
            desc.mips[faceIdx][outMip] = {buf.data(),
                                          static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * 4u,
                                          mw, mh};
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

bool IsTexture(const UMaterial* mat) {
    // Some UTexture subclasses advertise only MT_BitmapMaterial.
    return IsMat(mat, MT_Texture, &UTextureClass) ||
           ClassIsA(reinterpret_cast<const UObject*>(mat), &UTextureClass);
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
    bool overlayFromFinalBlend = false;

    bool hasColorMod = false;
    urgl::Color4f colorModTint{1.0f, 1.0f, 1.0f, 1.0f};
    bool colorModTwoSided = false;
    bool colorModAlphaBlend = false;

    UMaterial* opacityOverride = nullptr;
    UMaterial* opacityModifier = nullptr; // the modifier that supplied opacityOverride
    bool opacityOverrideTexMod = false;

    bool hasTexMod = false;
    std::int32_t coordSource = 0;
    std::uint8_t texCoordCount = 2;
    bool projected = false;
    urgl::Mat4 texMatrix = urgl::Mat4::Identity();
};

bool ReadObjectPackage(const void* obj, std::string& outPkg);

bool AsciiEqualsIgnoreCase(const std::string& a, const char* b) {
    if (!b) return false;
    std::size_t i = 0;
    for (; i < a.size() && b[i] != '\0'; ++i) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[i]);
        const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
        const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
        if (la != lb) return false;
    }
    return i == a.size() && b[i] == '\0';
}

// UE2 ETexCoordCount: TCN_2DCoords=0, TCN_3DCoords=1, TCN_4DCoords=2.
std::uint8_t MapTexCoordCount(BYTE count) {
    if (count == 1) return 3;
    if (count == 2) return 4;
    return 2;
}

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
            // Engine ApplyOverlayMaterial wraps OverlayShader in a Transient UFinalBlend
            // with FallbackMaterial pointing to the mesh's original BaseMat.
            if (!mod.overlayFromFinalBlend &&
                ReadOffset<UMaterial*>(cur, kUMaterialFallbackMaterialOffset) != nullptr) {
                std::string fbPkg;
                if (ReadObjectPackage(cur, fbPkg) && AsciiEqualsIgnoreCase(fbPkg, "Transient")) {
                    mod.overlayFromFinalBlend = true;
                }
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
                mod.opacityModifier = cur;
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
                mod.texCoordCount = MapTexCoordCount(count);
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
    stage.texCoordCount = mod.texCoordCount;
    stage.texMatrix = mod.texMatrix;
}

bool IsBitmap(const UMaterial* mat) {
    return IsMat(mat, MT_BitmapMaterial | MT_Texture, &UBitmapMaterialClass) ||
           ClassIsA(reinterpret_cast<const UObject*>(mat), &UTextureClass) ||
           ClassIsA(reinterpret_cast<const UObject*>(mat), &UCubemapClass);
}

// What a UCombiner reads once the rules of OpenGLDrv HandleCombinedMaterial (0x32e60) are applied.
// Inputs it does not read are null.
struct CombinerInputs {
    std::uint8_t op = 0;
    std::uint8_t alphaOp = 0;
    bool invertMask = false;
    bool modulate2X = false;
    bool modulate4X = false;
    std::uint8_t marks = 0; // CombineMark bits that invert the first picture's alpha
    UMaterial* m1 = nullptr;
    UMaterial* m2 = nullptr;
    UMaterial* mask = nullptr;
    UMaterial* first = nullptr; // drawn first: without a Shader around, only this one gets the light
    bool m2First = false;
    bool maskIsFirst = false;
};

CombinerInputs ReadCombiner(const UMaterial* base, float timeSeconds) {
    CombinerInputs in{};
    in.op = std::min<std::uint8_t>(ReadOffset<BYTE>(base, kUCombinerCombineOperationOffset), 7);
    in.alphaOp = std::min<std::uint8_t>(ReadOffset<BYTE>(base, kUCombinerAlphaOperationOffset), 4);
    const DWORD flags = ReadOffset<DWORD>(base, kUCombinerFlagsOffset);
    in.invertMask = (flags & 0x01u) != 0;
    in.modulate2X = (flags & 0x02u) != 0;
    in.modulate4X = (flags & 0x04u) != 0;
    UMaterial* const m1 = ReadOffset<UMaterial*>(base, kUCombinerMaterial1Offset);
    UMaterial* const m2 = ReadOffset<UMaterial*>(base, kUCombinerMaterial2Offset);
    UMaterial* mask = ReadOffset<UMaterial*>(base, kUCombinerMaskOffset);
    const auto unwrap = [timeSeconds](UMaterial* mat) {
        ModifierAccum ignored{};
        return mat ? UnwrapModifiers(mat, timeSeconds, ignored) : nullptr;
    };
    if (m1 && !m2 && in.op != 7) { // nothing to mix with
        in.op = 0;
        if (in.alphaOp != 0) in.alphaOp = 3;
    }

    // The second picture has to be a bitmap, so anything else goes first.
    in.m2First = m2 && (!m1 || (IsBitmap(unwrap(m1)) &&
                                (!IsBitmap(unwrap(m2)) || (in.invertMask && mask == m2))));
    in.first = in.m2First ? m2 : m1;
    if (const UMaterial* maskBase = unwrap(mask)) {
        if (IsMat(maskBase, MT_ConstantMaterial, &UConstantMaterialClass) ||
            IsMat(maskBase, MT_VertexColor, &UVertexColorClass)) {
            in.invertMask = false;
        }
    } else {
        mask = in.first; // an empty mask means the alpha of the first picture
        in.invertMask = false;
    }
    if (mask && mask == in.first) {
        if (in.invertMask) {
            in.marks = in.m2First ? urgl::kCombineInvertAlpha2 : urgl::kCombineInvertAlpha1;
        }
        if (in.alphaOp == 0 && in.op != 5 && in.op != 7) in.alphaOp = in.m2First ? 4 : 3;
    }

    if ((in.op != 1 && in.op != 7) || (in.alphaOp >= 1 && in.alphaOp <= 3)) in.m1 = m1;
    if ((in.op >= 1 && in.op <= 6) || in.alphaOp == 1 || in.alphaOp == 2 || in.alphaOp == 4) {
        in.m2 = m2;
    }
    if (in.op == 5 || in.op == 7 || in.alphaOp == 0) in.mask = mask;
    if (in.op == 7) in.first = in.mask; // the only picture whose color shows
    in.invertMask = in.invertMask && in.mask;
    in.maskIsFirst = in.mask && in.mask == in.first;
    return in;
}

// Stock marks the picture a bare Combiner draws first; CO_Add_With_Mask_Modulation in that chain
// makes it light the finished mix instead and keep its alpha (0x33e31).
bool LightsWholeMix(UMaterial* mat, float timeSeconds, MaterialPath path = {}) {
    if (!mat || path.depth >= kMaxExprDepth) return false;
    ModifierAccum ignored{};
    UMaterial* base = UnwrapModifiers(mat, timeSeconds, ignored);
    if (!path.Enter(base) || !IsMat(base, MT_Combiner, &UCombinerClass)) return false;
    const CombinerInputs in = ReadCombiner(base, timeSeconds);
    return in.op == 6 || LightsWholeMix(in.first, timeSeconds, path);
}

// A Combiner that takes more than one texture stage. A Shader around it lights only its color.
bool IsMixOfTwo(UMaterial* mat, float timeSeconds, MaterialPath path = {}) {
    if (!mat || path.depth >= kMaxExprDepth) return false;
    ModifierAccum ignored{};
    UMaterial* base = UnwrapModifiers(mat, timeSeconds, ignored);
    if (!path.Enter(base) || !IsMat(base, MT_Combiner, &UCombinerClass)) return false;
    return ReadOffset<UMaterial*>(base, kUCombinerMaterial2Offset) != nullptr ||
           IsMixOfTwo(ReadOffset<UMaterial*>(base, kUCombinerMaterial1Offset), timeSeconds, path);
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
                  MaterialPath path = {}, ResolvedBitmap* outBitmap = nullptr) {
    if (outHasConstColor) *outHasConstColor = false;
    if (outVertexColor) *outVertexColor = false;
    if (!mat || path.depth >= kMaxStageDepth) return;

    ModifierAccum stageMod{};
    if (outerMod && outerMod->hasTexMod) {
        stageMod.hasTexMod = true;
        stageMod.coordSource = outerMod->coordSource;
        stageMod.projected = outerMod->projected;
        stageMod.texCoordCount = outerMod->texCoordCount;
        stageMod.texMatrix = outerMod->texMatrix;
    }

    UMaterial* base = UnwrapModifiers(mat, timeSeconds, stageMod);
    ApplyModifierTexState(stageMod, stage);
    if (!path.Enter(base)) return;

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
                     outHasConstColor, outVertexColor, path, outBitmap);
        return;
    }
    if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        const CombinerInputs in = ReadCombiner(base, timeSeconds);
        UMaterial* inner = nullptr;
        if (in.op == 1) inner = in.m2 ? in.m2 : (in.m1 ? in.m1 : in.mask);
        else if (in.op == 7) inner = in.mask ? in.mask : (in.m1 ? in.m1 : in.m2);
        else inner = in.m1 ? in.m1 : (in.m2 ? in.m2 : in.mask);
        ResolveStage(backend, inner, viewport, timeSeconds, &stageMod, stage, outConstColor,
                     outHasConstColor, outVertexColor, path, outBitmap);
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
        if (!TextureMipValid(tex, m)) continue;
        pick = m;
        if ((width >> m) <= 16 && (height >> m) <= 16) break;
    }
    if (pick < 0) return false;

    const std::size_t w = static_cast<std::size_t>(std::max(1, width >> pick));
    const std::size_t h = static_cast<std::size_t>(std::max(1, height >> pick));
    if (w > 4096 || h > 4096) return false;
    if (DxtMipDamaged(tex, pick, static_cast<int>(w), static_cast<int>(h))) return false;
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

urgl::Mat4 DetailScaleMatrix(float scale) {
    urgl::Mat4 m = urgl::Mat4::Identity();
    m.m[0] = m.m[5] = scale;
    return m;
}

struct DetailInputs {
    UMaterial* shader = nullptr;      // UShader whose Detail comes first
    UMaterial* surface = nullptr;     // the material stock draws first, without its modifiers
    UMaterial* primaryTex = nullptr;  // the texture that supplies the surface UVs
    const ModifierAccum* rootMod = nullptr;
    bool enabled = true;              // may a detail be drawn? A normal map is not one.
};

// UShader::Detail wins over the surface's UTexture::Detail. With SidecarPBR on, DetailScale == 1.0
// marks a normal map, provided the pixels look like one. Baseline mode keeps it a stock detail map.
// Stock (HandleDetail) looks for a texture's own detail only when the surface is that texture, not
// inside a combiner; a normal map is accepted there too. `coords` receives the coordinates stock
// gives the detail: root modifiers, then DetailScale, then the detail's own modifiers.
void ResolveDetail(urgl::UrGLBackend& backend, const DetailInputs& in, UViewport* viewport,
                   float timeSeconds, urgl::MaterialDesc& desc, urgl::TexStageDesc& coords) {
    UMaterial* detailMat = nullptr;
    FLOAT scale = 0.0f;
    bool drawn = in.enabled;
    if (in.shader) {
        detailMat = ReadOffset<UMaterial*>(in.shader, kUShaderDetailOffset);
        scale = ReadOffset<FLOAT>(in.shader, kUShaderDetailScaleOffset);
    }
    const auto readOwn = [&](UMaterial* tex) {
        if (!IsTexture(tex)) return;
        detailMat = ReadOffset<UMaterial*>(tex, kUTextureDetailOffset);
        scale = ReadOffset<FLOAT>(tex, kUTextureDetailScaleOffset);
    };
    if (!detailMat && in.enabled) readOwn(in.surface);
    if (!detailMat) {
        readOwn(in.primaryTex);
        drawn = false;
    }
    if (!detailMat || !std::isfinite(scale)) return;
    const bool unitScale = std::fabs(scale - 1.0f) < 0.001f;
    if (!unitScale && scale <= 0.0f) return;

    const bool maybeNormal = unitScale && backend.SidecarPbrEnabled();
    if (!drawn && !maybeNormal) return;

    ModifierAccum outer{};
    if (in.rootMod && in.rootMod->hasTexMod) outer = *in.rootMod;
    outer.hasTexMod = true;
    outer.texMatrix = urgl::Mat4::Multiply(outer.texMatrix, DetailScaleMatrix(scale));
    urgl::TexStageDesc stage{};
    ResolvedBitmap bitmap{};
    ResolveStage(backend, detailMat, viewport, timeSeconds, &outer, stage, nullptr, nullptr,
                 nullptr, {}, &bitmap);
    if (!stage.isValid || stage.isCubemap) return;
    if (maybeNormal && IsLikelyNormalMap(bitmap.baseTex)) {
        desc.hasNormalMap = true;
        desc.normalMapCacheId = stage.texCacheId;
    } else if (drawn) {
        desc.hasDetail = true;
        desc.detailCacheId = stage.texCacheId;
        desc.detailScale = scale;
        coords.coordSource = stage.coordSource;
        coords.projected = stage.projected;
        coords.texCoordCount = stage.texCoordCount;
        coords.texMatrix = stage.texMatrix;
    }
}

// Repeating the detail over stage 0 needs no stage of its own. Call this after everything else
// has taken its stages; with none left the detail stays on stage 0.
void PlaceDetailCoords(const urgl::TexStageDesc& coords, urgl::MaterialDesc& desc) {
    if (!desc.hasDetail) return;
    const urgl::TexStageDesc& base = desc.stages[0];
    const urgl::Mat4 overBase =
        urgl::Mat4::Multiply(base.texMatrix, DetailScaleMatrix(desc.detailScale));
    if (coords.coordSource == base.coordSource && coords.projected == base.projected &&
        coords.texCoordCount == base.texCoordCount &&
        std::equal(std::begin(overBase.m), std::end(overBase.m), std::begin(coords.texMatrix.m))) {
        return;
    }
    for (std::size_t i = urgl::kMaxTexStages; --i > 0;) {
        urgl::TexStageDesc& stage = desc.stages[i];
        if (stage.isValid || stage.hasConstColor) continue;
        stage = coords;
        desc.detailCoordStage = static_cast<std::int32_t>(i);
        return;
    }
}

void ApplyShaderOutputBlending(std::uint8_t outputBlending, bool hasOpacity,
                               urgl::MaterialDesc& desc) {
    // Verified against OpenGLDrv.so SetShaderMaterial jump table (0x1ed30, 0x2dc00..0x2dd40).
    switch (outputBlending) {
    case OB_Normal:
        if (hasOpacity) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
            desc.alphaTest = true;
            desc.alphaRef = 0;
        } else {
            desc.blendMode = urgl::BlendMode::Overwrite;
            desc.zWrite = true;
            desc.alphaTest = false;
            desc.alphaRef = 0;
        }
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
        // OpenGLDrv.so OB_Translucent uses GL_ONE, GL_ONE (additive).
        desc.blendMode = urgl::BlendMode::Additive;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    case OB_Invisible:
        desc.blendMode = urgl::BlendMode::Invisible;
        desc.zWrite = false;
        desc.alphaTest = false;
        break;
    case OB_Brighten:
        // OpenGLDrv.so OB_Brighten uses GL_ONE, GL_ONE_MINUS_SRC_COLOR (screen).
        desc.blendMode = urgl::BlendMode::Translucent;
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

urgl::TexFormat MapSidecarFormat(urgl::SidecarPixelFormat fmt) {
    switch (fmt) {
    case urgl::SidecarPixelFormat::DXT1: return urgl::TexFormat::DXT1;
    case urgl::SidecarPixelFormat::DXT3: return urgl::TexFormat::DXT3;
    case urgl::SidecarPixelFormat::DXT5: return urgl::TexFormat::DXT5;
    case urgl::SidecarPixelFormat::BC4: return urgl::TexFormat::BC4;
    case urgl::SidecarPixelFormat::BC5: return urgl::TexFormat::BC5;
    case urgl::SidecarPixelFormat::BC7: return urgl::TexFormat::BC7;
    case urgl::SidecarPixelFormat::BGRA8:
    default:
        return urgl::TexFormat::RGBA8;
    }
}

urgl::TextureUploadDesc DescribeSidecar(std::uint64_t cacheId,
                                       const urgl::SidecarTextureData& tex,
                                       urgl::TexClamp uClamp, urgl::TexClamp vClamp) {
    if (tex.mips.empty()) return {};
    urgl::TextureUploadDesc desc{};
    desc.cacheId = cacheId;
    desc.uClamp = uClamp; // the backend picks the sampler from these
    desc.vClamp = vClamp;
    desc.revision = 1;
    desc.width = tex.mips[0].width;
    desc.height = tex.mips[0].height;
    desc.format = MapSidecarFormat(tex.format);
    desc.numMips = static_cast<std::int32_t>(std::min(tex.mips.size(), urgl::kMaxTexMips));
    for (std::int32_t m = 0; m < desc.numMips; ++m) {
        const urgl::SidecarMip& mip = tex.mips[static_cast<std::size_t>(m)];
        desc.mips[0][m] = {mip.bytes.data(), mip.bytes.size(), mip.width, mip.height};
    }
    return desc;
}

// Reads an object's FName as ASCII. Names become file paths, so anything unusual fails.
bool ReadObjectName(const void* obj, std::string& out) {
    constexpr std::size_t kMaxNameChars = 256;
    out.clear();
    if (!obj) return false;
    const INT index = ReadOffset<INT>(obj, kUObjectNameOffset);
    if (!FNameNames.Data || index < 0 || index >= FNameNames.ArrayNum) return false;
    const void* entry = static_cast<void* const*>(FNameNames.Data)[index];
    if (!entry) return false;
    for (std::size_t i = 0; i < kMaxNameChars; ++i) {
        const TCHAR ch = ReadOffset<TCHAR>(entry, kFNameEntryNameOffset + i * sizeof(TCHAR));
        if (ch == 0) return !out.empty();
        if (ch <= 32 || ch >= 127 || ch == L'/' || ch == L'\\' || ch == L'.') break;
        out.push_back(static_cast<char>(ch));
    }
    out.clear();
    return false;
}

// The package is the top-most Outer. Empty on failure.
bool ReadObjectPackage(const void* obj, std::string& outPkg) {
    constexpr int kMaxOuterHops = 16;
    outPkg.clear();
    if (!obj) return false;

    std::array<const void*, kMaxOuterHops + 1> seen{};
    seen[0] = obj;
    const void* top = obj;
    for (int hop = 1; hop <= kMaxOuterHops; ++hop) {
        const void* outer = ReadOffset<const void*>(top, kUObjectOuterOffset);
        if (!outer) break;
        if (std::find(seen.begin(), seen.begin() + hop, outer) != seen.begin() + hop) return false;
        seen[static_cast<std::size_t>(hop)] = outer;
        top = outer;
    }
    if (top == obj || ReadOffset<const void*>(top, kUObjectOuterOffset) != nullptr) return false;

    return ReadObjectName(top, outPkg);
}

bool ReadObjectPackageAndName(const void* obj, std::string& outPkg, std::string& outName) {
    outPkg.clear();
    outName.clear();
    if (ReadObjectPackage(obj, outPkg) && ReadObjectName(obj, outName)) return true;
    outPkg.clear();
    outName.clear();
    return false;
}

// Matches Engine.so ApplyOverlayMaterial (0x571a20..0x571deb): walking BaseMat through
// UFinalBlend->Material / UShader->Diffuse / UCombiner->Material1 produces OverlayShader->Diffuse
// and stores BaseMat in FallbackMaterial.
bool OverlayDiffuseMatchesFallback(UMaterial* diffuseMat, UMaterial* fallback) {
    if (!diffuseMat || !fallback) return false;
    std::array<UMaterial*, kMaxUnwrapDepth> visited{};
    int visitedCount = 0;
    UMaterial* cur = fallback;
    while (cur && visitedCount < kMaxUnwrapDepth) {
        if (cur == diffuseMat) return true;
        if (VisitedContains(visited, visitedCount, cur)) break;
        visited[visitedCount++] = cur;
        if (IsMat(cur, MT_FinalBlend, &UFinalBlendClass)) {
            cur = ReadOffset<UMaterial*>(cur, kUModifierMaterialOffset);
        } else if (IsMat(cur, MT_Shader, &UShaderClass)) {
            cur = ReadOffset<UMaterial*>(cur, kUShaderDiffuseOffset);
        } else if (IsMat(cur, MT_Combiner, &UCombinerClass)) {
            cur = ReadOffset<UMaterial*>(cur, kUCombinerMaterial1Offset);
        } else {
            break;
        }
    }
    return false;
}

// Detects overlay UShaders populated at runtime by Engine ApplyOverlayMaterial
// (PlayerShieldSh, LightningHit, LinkHit, WeaponUDamageShader, PlayerTrans*, mod overlays)
// without matching normal authored shaders that declare a FallbackMaterial.
bool IsOverlayShader(UMaterial* shader, UMaterial* diffuseMat, UMaterial* opacityMat,
                     UMaterial* specMat, UMaterial* selfIllumMat, bool specMaskIsConst,
                     bool overlayFromFinalBlend) {
    if (overlayFromFinalBlend) return true;
    if (!shader || !diffuseMat) return false;
    UMaterial* fallback = ReadOffset<UMaterial*>(shader, kUMaterialFallbackMaterialOffset);
    if (!fallback || fallback == shader) return false;
    if (!OverlayDiffuseMatchesFallback(diffuseMat, fallback)) return false;
    if (!specMat) {
        if (!opacityMat && !selfIllumMat) return false;
        std::string shPkg;
        if (ReadObjectPackage(shader, shPkg) && AsciiEqualsIgnoreCase(shPkg, "Transient")) {
            return true;
        }
        return IsMat(fallback, MT_FinalBlend, &UFinalBlendClass);
    }
    if (IsMat(fallback, MT_Shader, &UShaderClass)) {
        return ReadOffset<UMaterial*>(fallback, kUShaderSpecularOffset) != specMat;
    }
    if (IsMat(fallback, MT_FinalBlend, &UFinalBlendClass)) return true;
    std::string shPkg;
    std::string fbPkg;
    if (ReadObjectPackage(shader, shPkg) && ReadObjectPackage(fallback, fbPkg) &&
        shPkg != fbPkg) {
        return true;
    }
    return specMaskIsConst;
}

std::unordered_set<std::uint64_t> gWarnedAspectIds;

bool AspectMismatch(int origW, int origH, int newW, int newH) {
    if (origW <= 0 || origH <= 0 || newW <= 0 || newH <= 0) return false;
    const double a0 = static_cast<double>(origW) / static_cast<double>(origH);
    const double a1 = static_cast<double>(newW) / static_cast<double>(newH);
    return std::fabs(a0 - a1) / std::max(a0, 1e-6) > 0.01;
}

// The object name is read at most once per diffuse texture cache id.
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
        // A context change or eviction can drop individual uploads.
        if (!lost(known->diffuseId) && !lost(known->normalId) && !lost(known->ormId) &&
            !lost(known->emissiveId)) {
            return *known;
        }
        sidecars.Forget(cacheId, true);
    }

    try {
        std::string pkg;
        std::string tex;
        ReadObjectPackageAndName(diffuseTex, pkg, tex); // failure leaves a cached miss
        sidecars.SetS3tcUploadEnabled(backend.SupportsS3tc());
        return sidecars.Resolve(
            cacheId, pkg, tex,
            [&backend, uClamp, vClamp](std::uint64_t id, const urgl::SidecarTextureData& data) {
                return backend.UploadTexture2D(DescribeSidecar(id, data, uClamp, vClamp)) != 0;
            }, uClamp == urgl::TexClamp::Clamp, vClamp == urgl::TexClamp::Clamp);
    } catch (const std::exception&) {
        // Building the name failed: an empty name resolves to a cached miss.
        return sidecars.Resolve(cacheId, std::string(), std::string(), {});
    }
}

bool SameTexStage(const urgl::TexStageDesc& a, const urgl::TexStageDesc& b) {
    return a.isValid == b.isValid && a.isCubemap == b.isCubemap &&
           a.texCacheId == b.texCacheId && a.samplerOverride == b.samplerOverride &&
           a.coordSource == b.coordSource &&
           a.projected == b.projected && a.texCoordCount == b.texCoordCount &&
           std::memcmp(a.texMatrix.m, b.texMatrix.m, sizeof(a.texMatrix.m)) == 0;
}

bool CombineOpReadsArg1Rgb(urgl::CombineOp op) {
    return op != urgl::CombineOp::UseMat2 && op != urgl::CombineOp::UseMask;
}

bool CombineOpReadsArg2Rgb(urgl::CombineOp op) {
    const int v = static_cast<int>(op);
    return v >= 1 && v <= 6;
}

bool CombineOpReadsMaskRgb(urgl::CombineOp op) { return op == urgl::CombineOp::UseMask; }

bool AlphaOpReadsArg1(urgl::AlphaOp aop) {
    return aop == urgl::AlphaOp::Multiply || aop == urgl::AlphaOp::Add ||
           aop == urgl::AlphaOp::UseAlphaMat1;
}

bool AlphaOpReadsArg2(urgl::AlphaOp aop) {
    return aop == urgl::AlphaOp::Multiply || aop == urgl::AlphaOp::Add ||
           aop == urgl::AlphaOp::UseAlphaMat2;
}

bool CombineReadsMaskAlpha(urgl::CombineOp op, urgl::AlphaOp aop) {
    return op == urgl::CombineOp::AlphaBlendWithMask || aop == urgl::AlphaOp::UseMask;
}

// AddWithMaskMod scales the first picture by the second one's alpha.
bool CombineReadsArg2Alpha(urgl::CombineOp op, urgl::AlphaOp aop) {
    return op == urgl::CombineOp::AddWithMaskMod || AlphaOpReadsArg2(aop);
}

// Inserts a node combining rgbStage.rgb with alphaStage.a at index 0, shifting later nodes.
int PrependRgbAlphaMergeNode(urgl::MaterialDesc& desc, int rgbStage, int alphaStage) {
    const int n = std::clamp<int>(desc.numCombineNodes, 0,
                                  static_cast<int>(urgl::kMaxCombineNodes));
    if (n >= static_cast<int>(urgl::kMaxCombineNodes)) return urgl::kExprUnused;
    const auto bump = [](std::int32_t& ref) {
        if (ref >= urgl::kExprNodeBase) ++ref;
    };
    for (int i = n; i > 0; --i) {
        desc.combineNodes[i] = desc.combineNodes[i - 1];
        bump(desc.combineNodes[i].arg1);
        bump(desc.combineNodes[i].arg2);
        bump(desc.combineNodes[i].mask);
    }
    bump(desc.diffuseExprRef);
    bump(desc.specularExprRef);
    bump(desc.selfIllumExprRef);
    bump(desc.combinerExprRef);
    bump(desc.specMaskExpr);
    bump(desc.selfIllumMaskExpr);
    bump(desc.alphaExpr);

    urgl::CombineNode merge{};
    merge.op = urgl::CombineOp::UseMat1;
    merge.alphaOp = urgl::AlphaOp::UseAlphaMat2;
    merge.arg1 = urgl::kExprStageBase + rgbStage;
    merge.arg2 = urgl::kExprStageBase + alphaStage;
    desc.combineNodes[0] = merge;
    desc.numCombineNodes = n + 1;
    return urgl::kExprNodeBase;
}

struct SidecarState {
    const urgl::SidecarLookupResult* side = nullptr;
    ResolvedBitmap bitmap{};
    urgl::TexStageDesc origStage0{};
    std::uint8_t samplerOverride = urgl::kUseTextureSampler;
    bool wantDiff = false;
};

bool BlendModeReadsAlpha(urgl::BlendMode mode) {
    return mode == urgl::BlendMode::AlphaBlend ||
           mode == urgl::BlendMode::AlphaModulate ||
           mode == urgl::BlendMode::Brighten ||
           mode == urgl::BlendMode::Premultiplied;
}

bool EffectiveNeedsAlpha(const urgl::MaterialDesc& desc, const ModifierAccum& rootMod,
                         bool iniAlphaCutout) {
    const bool effAlphaTest = rootMod.hasFinalBlend ? rootMod.fbAlphaTest : desc.alphaTest;
    const urgl::BlendMode effBlend =
        (rootMod.hasFinalBlend && rootMod.fbBlending <= 7)
            ? static_cast<urgl::BlendMode>(rootMod.fbBlending)
            : desc.blendMode;
    const float effCutout =
        (rootMod.hasFinalBlend && !iniAlphaCutout) ? 0.0f : desc.alphaCutout;
    return effAlphaTest || effCutout > 0.0f || BlendModeReadsAlpha(effBlend);
}

// High-res diffuse replacement (_D): skip render targets, cubemaps, and procedural/animated
// subclasses (UFireTexture, UWaterTexture, UWaveTexture, UWetTexture, UIceTexture,
// UFractalTexture, UScriptedTexture, UProceduralTexture, etc.) by requiring exact UTexture.
bool IsPlainStaticTexture(const ResolvedBitmap& bitmap) {
    return bitmap.baseTex &&
           bitmap.baseTex->GetRenderTargetInterface() == nullptr &&
           bitmap.baseTex->GetCubemapInterface() == nullptr &&
           ObjectClassOf(bitmap.frame) == &UTextureClass &&
           (!bitmap.head || ObjectClassOf(bitmap.head) == &UTextureClass);
}

// Adds sidecar PBR maps, INI overrides, emissive, and alpha cutout to a material whose
// primary/diffuse texture is stage 0 (without replacing diffuse _D yet).
// Returns true when the cutout was set by UrGLDrv_Materials.ini.
bool ApplySidecarPbr(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars,
                     const ResolvedBitmap& bitmap, bool defaultCutout, bool keepBlend,
                     urgl::MaterialDesc& desc, SidecarState& outState,
                     bool allowEmissive = true, bool allowEmissiveOverride = true) {
    outState = SidecarState{};
    outState.bitmap = bitmap;
    outState.origStage0 = desc.stages[0];
    outState.wantDiff = backend.SidecarDiffuseEnabled();
    float cutout = defaultCutout ? 0.5f : 0.0f;
    bool iniCutout = false;
    const bool wantPbr = backend.SidecarPbrEnabled();
    if (bitmap.frame && bitmap.baseTex && outState.origStage0.isValid &&
        !outState.origStage0.isCubemap && (wantPbr || outState.wantDiff) && sidecars.Active()) {
        // Aliased sidecars share pixels, but each material owns its addressing.
        const auto uClamp = MapClamp(bitmap.baseTex->GetUClamp());
        const auto vClamp = MapClamp(bitmap.baseTex->GetVClamp());
        outState.samplerOverride = urgl::TextureSamplerIndex(uClamp, vClamp);
        const urgl::SidecarLookupResult& side = LookupSidecar(
            backend, sidecars, bitmap.frame, outState.origStage0.texCacheId, uClamp, vClamp);
        outState.side = &side;

        if (wantPbr) {
            const urgl::MaterialOverrides& ini = side.ini;
            if (side.normalId) {
                desc.hasNormalMap = true;
                desc.normalMapCacheId = side.normalId;
                desc.normalSamplerOverride = outState.samplerOverride;
            }
            if (side.ormId || ini.RequestsPbr()) {
                desc.hasPbrOrm = true;
                desc.pbrOrmCacheId = side.ormId;
                desc.ormSamplerOverride = outState.samplerOverride;
                desc.ormChannels = side.ormChannels;
                desc.ormHasSkinMask = side.ormId != 0 && side.ormHasSkinMask;
            }
            if ((side.ormChannels & (urgl::kOrmHasRoughness | urgl::kOrmHasMetallic)) != 0 ||
                ini.HasPbrRmOverride()) {
                desc.hasPbrRm = true;
            }
            desc.roughness = ini.roughness.value_or(desc.roughness);
            desc.metallic = ini.metallic.value_or(desc.metallic);
            desc.normalStrength = ini.normalStrength.value_or(desc.normalStrength);
            desc.specularScale = ini.specularScale.value_or(desc.specularScale);
            desc.pomScale = ini.pomScale.value_or(desc.pomScale);
            desc.bareSkinMatte = ini.bareSkinMatte.value_or(desc.bareSkinMatte);
            desc.skinMaskInOrmAlpha = ini.skinMaskInOrmAlpha.value_or(desc.skinMaskInOrmAlpha);
            if (desc.skinMaskInOrmAlpha && desc.hasPbrOrm) {
                desc.ormChannels =
                    static_cast<std::uint8_t>(desc.ormChannels & ~urgl::kOrmHasHeight);
            }
            desc.flipNormalY = ini.flipNormalY.value_or(desc.flipNormalY);
            if (desc.mode == urgl::MaterialMode::Shader) {
                desc.pbrReplaceCombiner =
                    ini.pbrReplaceCombiner.value_or(desc.pbrReplaceCombiner);
            }
            if (desc.mode == urgl::MaterialMode::Shader ||
                desc.mode == urgl::MaterialMode::Simple) {
                desc.emissiveOverride = ini.emissiveOverride.value_or(desc.emissiveOverride);
            }
            desc.emissiveScale = ini.emissiveScale.value_or(desc.emissiveScale);
            if (ini.rimColor) {
                desc.rimColor = {(*ini.rimColor)[0], (*ini.rimColor)[1], (*ini.rimColor)[2]};
            }
            desc.rimStrength = ini.rimStrength.value_or(desc.rimStrength);
            desc.rimPower = ini.rimPower.value_or(desc.rimPower);
            desc.eyeProfile = ini.eyeProfile.value_or(desc.eyeProfile);
            desc.eyeAmbientLift = ini.eyeAmbientLift.value_or(desc.eyeAmbientLift);
            desc.hairProfile = ini.hairProfile.value_or(desc.hairProfile);
            desc.hairShift = ini.hairShift.value_or(desc.hairShift);
            desc.sheen = ini.sheen.value_or(desc.sheen);
            if (ini.sheenColor) {
                desc.sheenColor = {(*ini.sheenColor)[0], (*ini.sheenColor)[1], (*ini.sheenColor)[2]};
            }
            desc.sheenRoughness = ini.sheenRoughness.value_or(desc.sheenRoughness);
            desc.clearcoat = ini.clearcoat.value_or(desc.clearcoat);
            desc.clearcoatRoughness = ini.clearcoatRoughness.value_or(desc.clearcoatRoughness);
            cutout = ini.alphaCutout.value_or(cutout);
            iniCutout = ini.alphaCutout.has_value();

            // Emissive takes the self-illumination slots when free, or when
            // EmissiveOverride=true on a Shader (or unused Simple) with a sidecar _E map.
            // Simple opacity expressions also use Shader mode and can borrow these slots.
            constexpr std::uint32_t selfIllumSlots = (1u << 4u) | (1u << 5u);
            const bool canOverrideEmissive =
                (desc.mode == urgl::MaterialMode::Shader &&
                 (desc.legacySlotMask & selfIllumSlots) == selfIllumSlots) ||
                (desc.mode == urgl::MaterialMode::Simple &&
                 !desc.stages[4].isValid && !desc.stages[4].hasConstColor &&
                 !desc.stages[5].isValid && !desc.stages[5].hasConstColor);
            const bool overrideEmissive = allowEmissiveOverride && desc.emissiveOverride &&
                                          side.emissiveId != 0 && canOverrideEmissive;
            if (side.emissiveId && !desc.useConstantColor &&
                (overrideEmissive ||
                 (allowEmissive && desc.mode != urgl::MaterialMode::Combiner &&
                  !desc.stages[4].isValid && !desc.stages[4].hasConstColor &&
                  !desc.stages[5].isValid && !desc.stages[5].hasConstColor))) {
                desc.stages[4] = outState.origStage0;
                desc.stages[4].texCacheId = side.emissiveId;
                desc.stages[4].samplerOverride = outState.samplerOverride;
                desc.selfIllumExprRef = urgl::kExprUnused;
                desc.legacySlotMask |= (1u << 4);
                if (desc.mode != urgl::MaterialMode::Terrain) {
                    desc.stages[5] = desc.stages[4];
                    desc.legacySlotMask |= (1u << 5);
                }
                if (desc.mode == urgl::MaterialMode::Simple) desc.mode = urgl::MaterialMode::Shader;
            }
        }
    }
    if (desc.mode != urgl::MaterialMode::Terrain && cutout > 0.0f) {
        desc.alphaCutout = cutout;
        // A cutout is opaque: write depth instead of blending, so strands need no sorting.
        if (!keepBlend && desc.blendMode == urgl::BlendMode::AlphaBlend) {
            desc.blendMode = urgl::BlendMode::Overwrite;
            desc.alphaTest = false;
            desc.zWrite = true;
        }
    }
    return iniCutout;
}

// Applies _D diffuse replacement and alpha preservation AFTER expression compilation finishes,
// accounting for any outer UFinalBlend alpha/blend overrides.
void ApplySidecarDiffuse(const urgl::UrGLBackend& backend, const SidecarState& state,
                         urgl::MaterialDesc& desc, const ModifierAccum& rootMod,
                         bool iniAlphaCutout, bool hasExprOpacity = false) {
    if (!state.wantDiff || !state.side || !state.side->diffuseId || !state.bitmap.frame ||
        !state.origStage0.isValid || state.origStage0.isCubemap ||
        !IsPlainStaticTexture(state.bitmap)) {
        return;
    }
    const urgl::SidecarLookupResult& side = *state.side;
    const urgl::TexStageDesc& origStage0 = state.origStage0;
    if (AspectMismatch(state.bitmap.baseTex->GetWidth(), state.bitmap.baseTex->GetHeight(),
                       side.diffuseWidth, side.diffuseHeight) &&
        gWarnedAspectIds.insert(origStage0.texCacheId).second) {
        backend.Log("UrGLDrv: _D sidecar aspect (%dx%d) differs from original (%dx%d)",
                    side.diffuseWidth, side.diffuseHeight,
                    static_cast<int>(state.bitmap.baseTex->GetWidth()),
                    static_cast<int>(state.bitmap.baseTex->GetHeight()));
    }
    const bool needsAlpha = EffectiveNeedsAlpha(desc, rootMod, iniAlphaCutout);
    const bool alphaOfDiffuseExpr =
        desc.alphaExpr < 0 && (desc.legacySlotMask & (1u << 1)) == 0;
    const auto isProtectedMaskSlot = [&](std::size_t s) -> bool {
        if (desc.mode == urgl::MaterialMode::Terrain && s == 1) return true;
        if (side.diffuseHasAlpha) return false;
        if (desc.mode == urgl::MaterialMode::Simple && s == 1) return true;
        if (desc.mode == urgl::MaterialMode::Shader &&
            (s == 1 || s == 3 || s == 5) && ((desc.legacySlotMask & (1u << s)) != 0)) {
            return true;
        }
        if (desc.mode == urgl::MaterialMode::Combiner && desc.numCombineNodes == 0) {
            if (s == 2 && CombineReadsMaskAlpha(desc.combineOp, desc.alphaOp)) return true;
            if (s == 1 && (desc.combineOp == urgl::CombineOp::AddWithMaskMod ||
                           (needsAlpha && AlphaOpReadsArg2(desc.alphaOp)))) {
                return true;
            }
            if (needsAlpha && s == 0 && AlphaOpReadsArg1(desc.alphaOp)) return true;
        }
        return false;
    };

    std::array<bool, urgl::kMaxTexStages> willReplace{};
    for (std::size_t s = 0; s < urgl::kMaxTexStages; ++s) {
        if (desc.stages[s].isValid && !desc.stages[s].isCubemap &&
            desc.stages[s].texCacheId == origStage0.texCacheId && !isProtectedMaskSlot(s)) {
            willReplace[s] = true;
        }
    }

    // Preserve original alpha for any combiner expression operand when _D lacks alpha.
    if (!side.diffuseHasAlpha &&
        (desc.numCombineNodes > 0 || desc.diffuseExprRef >= 0 || desc.combinerExprRef >= 0 ||
         desc.specMaskExpr >= 0 || desc.selfIllumMaskExpr >= 0 || desc.alphaExpr >= 0)) {
        for (std::size_t s = 0; s < urgl::kMaxTexStages; ++s) {
            if (!willReplace[s]) continue;
            const std::int32_t stageRef = urgl::kExprStageBase + static_cast<std::int32_t>(s);
            bool readsAlphaOnly = false;
            bool readsBoth = false;
            const int nodeCount = std::clamp<int>(desc.numCombineNodes, 0,
                                                  static_cast<int>(urgl::kMaxCombineNodes));
            for (int i = 0; i < nodeCount; ++i) {
                const urgl::CombineNode& n = desc.combineNodes[i];
                if (n.arg1 == stageRef && AlphaOpReadsArg1(n.alphaOp)) {
                    if (CombineOpReadsArg1Rgb(n.op)) readsBoth = true;
                    else readsAlphaOnly = true;
                }
                if (n.arg2 == stageRef && CombineReadsArg2Alpha(n.op, n.alphaOp)) {
                    if (CombineOpReadsArg2Rgb(n.op)) readsBoth = true;
                    else readsAlphaOnly = true;
                }
                if (n.mask == stageRef && CombineReadsMaskAlpha(n.op, n.alphaOp)) {
                    if (CombineOpReadsMaskRgb(n.op)) readsBoth = true;
                    else readsAlphaOnly = true;
                }
            }
            if (needsAlpha && ((desc.diffuseExprRef == stageRef && alphaOfDiffuseExpr) ||
                               desc.combinerExprRef == stageRef)) {
                readsBoth = true;
            }
            // Mask expressions that reduce to a bare stage read its alpha.
            if (desc.specMaskExpr == stageRef || desc.selfIllumMaskExpr == stageRef ||
                desc.alphaExpr == stageRef) {
                readsAlphaOnly = true;
            }
            if (!readsAlphaOnly && !readsBoth) continue;

            // Reuse an unreplaced stage holding the exact same original texture, or claim a free slot.
            int alphaStage = -1;
            for (std::size_t k = 0; k < urgl::kMaxTexStages; ++k) {
                if (k != s && !willReplace[k] && SameTexStage(desc.stages[k], desc.stages[s])) {
                    alphaStage = static_cast<int>(k);
                    break;
                }
            }
            bool allocatedNew = false;
            if (alphaStage < 0) {
                for (std::size_t k = 1; k < urgl::kMaxTexStages; ++k) {
                    if (!desc.stages[k].isValid && !desc.stages[k].hasConstColor) {
                        alphaStage = static_cast<int>(k);
                        allocatedNew = true;
                        break;
                    }
                }
            }
            if (alphaStage < 0 ||
                (readsBoth && nodeCount >= static_cast<int>(urgl::kMaxCombineNodes))) {
                willReplace[s] = false;
                continue;
            }
            if (allocatedNew) {
                desc.stages[static_cast<std::size_t>(alphaStage)] = desc.stages[s];
            }
            const std::int32_t alphaRef = urgl::kExprStageBase + alphaStage;
            int startNode = 0;
            std::int32_t mergeRef = urgl::kExprUnused;
            if (readsBoth) {
                mergeRef = PrependRgbAlphaMergeNode(desc, static_cast<int>(s), alphaStage);
                startNode = 1;
            }
            const int newCount = std::clamp<int>(desc.numCombineNodes, 0,
                                                 static_cast<int>(urgl::kMaxCombineNodes));
            for (int i = startNode; i < newCount; ++i) {
                urgl::CombineNode& n = desc.combineNodes[i];
                if (n.arg1 == stageRef && AlphaOpReadsArg1(n.alphaOp)) {
                    n.arg1 = CombineOpReadsArg1Rgb(n.op) ? mergeRef : alphaRef;
                }
                if (n.arg2 == stageRef && CombineReadsArg2Alpha(n.op, n.alphaOp)) {
                    n.arg2 = CombineOpReadsArg2Rgb(n.op) ? mergeRef : alphaRef;
                }
                if (n.mask == stageRef && CombineReadsMaskAlpha(n.op, n.alphaOp)) {
                    n.mask = CombineOpReadsMaskRgb(n.op) ? mergeRef : alphaRef;
                }
            }
            if (desc.specMaskExpr == stageRef) desc.specMaskExpr = alphaRef;
            if (desc.selfIllumMaskExpr == stageRef) desc.selfIllumMaskExpr = alphaRef;
            if (desc.alphaExpr == stageRef) desc.alphaExpr = alphaRef;
            if (readsBoth && needsAlpha) {
                if (desc.diffuseExprRef == stageRef && alphaOfDiffuseExpr) {
                    desc.diffuseExprRef = mergeRef;
                }
                if (desc.combinerExprRef == stageRef) {
                    desc.combinerExprRef = mergeRef;
                }
            }
        }
    }

    if (willReplace[0] && needsAlpha && !side.diffuseHasAlpha &&
        (desc.mode == urgl::MaterialMode::Simple || desc.mode == urgl::MaterialMode::Shader) &&
        desc.diffuseExprRef < 0 && desc.alphaExpr < 0 && !hasExprOpacity) {
        const bool isShader = desc.mode == urgl::MaterialMode::Shader;
        if (!desc.stages[1].isValid && !desc.stages[1].hasConstColor) {
            desc.stages[1] = origStage0;
            if (isShader) desc.legacySlotMask |= (1u << 1);
        } else if (isShader && (desc.legacySlotMask & (1u << 1)) == 0) {
            // Slot 1 holds an expression leaf, not a fixed opacity map.
            if (!willReplace[1] && SameTexStage(desc.stages[1], origStage0)) {
                desc.legacySlotMask |= (1u << 1);
            } else {
                willReplace[0] = false;
            }
        }
    }

    bool replacedAny = false;
    for (std::size_t s = 0; s < urgl::kMaxTexStages; ++s) {
        if (willReplace[s]) {
            desc.stages[s].texCacheId = side.diffuseId;
            desc.stages[s].samplerOverride = state.samplerOverride;
            replacedAny = true;
        }
    }
    if (replacedAny) desc.noSmooth = false;
}

urgl::BlendMode MapParticleBlending(INT blending) {
    // Verified against OpenGLDrv.so SetParticleMaterial jump table (0x1ed4c).
    switch (std::clamp<INT>(blending, 0, 6)) {
    case 0: return urgl::BlendMode::Overwrite;     // PTDS_Regular
    case 1: return urgl::BlendMode::AlphaBlend;    // PTDS_AlphaBlend
    case 2: return urgl::BlendMode::Modulate;      // PTDS_Modulated
    case 3: return urgl::BlendMode::Additive;      // PTDS_Translucent (GL_ONE, GL_ONE)
    case 4: return urgl::BlendMode::AlphaModulate; // PTDS_AlphaModulate (GL_ONE, 1-SRC_ALPHA)
    case 5: return urgl::BlendMode::Darken;        // PTDS_Darken
    case 6: return urgl::BlendMode::Translucent;   // PTDS_Brighten (GL_ONE, 1-SRC_COLOR)
    default: return urgl::BlendMode::Overwrite;
    }
}

// --- Nested UCombiner trees ------------------------------------------------------------


struct ExprCompiler {
    urgl::UrGLBackend& backend;
    UViewport* viewport;
    float timeSeconds;
    urgl::MaterialDesc& desc;
    const UMaterial* root; // only used to report what was left out
    int numConsts = 0;
    bool lostPicture = false; // there was no stage left for one of them
    bool overflow = false;    // a picture, a node or a constant was left out

    void Restart() {
        numConsts = 0;
        lostPicture = overflow = false;
    }
};

constexpr std::size_t kMaxExprOverflowWarnings = 8;
std::unordered_set<const UMaterial*> gWarnedOverflowMaterials; // render thread only

// Call when the material is done. Once per material, and only for the first few materials.
void WarnExprOverflow(const ExprCompiler& c) {
    if (!c.overflow || gWarnedOverflowMaterials.size() >= kMaxExprOverflowWarnings ||
        !gWarnedOverflowMaterials.insert(c.root).second) {
        return;
    }
    std::string package, name;
    const bool named = ReadObjectPackageAndName(c.root, package, name);
    c.backend.Log("UrGLDrv: combiner tree exceeds %zu stages, %zu nodes or %zu constants; "
                  "material%s simplified",
                  urgl::kMaxTexStages, urgl::kMaxCombineNodes, urgl::kMaxExtraConstColors,
                  named ? (" " + package + "." + name).c_str() : "");
}

// A mask is often another picture once more, such as the glow itself. It can read the stage of that
// one and give its own back.
void ShareMaskStages(urgl::MaterialDesc& desc) {
    const auto share = [&desc](std::size_t slot, std::int32_t& maskRef) {
        urgl::TexStageDesc& mask = desc.stages[slot];
        for (std::size_t i = 0; mask.isValid && i < urgl::kMaxTexStages; ++i) {
            if (i == slot || !SameTexStage(desc.stages[i], mask)) continue;
            maskRef = urgl::kExprStageBase + static_cast<std::int32_t>(i);
            mask = urgl::TexStageDesc{};
        }
    };
    // In this order: slot 3 may read slot 5, but only if that one keeps its picture.
    share(3, desc.specMaskExpr);
    share(5, desc.selfIllumMaskExpr);
}

ModifierAccum InheritTexMod(const ModifierAccum* outer) {
    ModifierAccum mod{};
    if (outer && outer->hasTexMod) {
        mod.hasTexMod = true;
        mod.coordSource = outer->coordSource;
        mod.projected = outer->projected;
        mod.texCoordCount = outer->texCoordCount;
        mod.texMatrix = outer->texMatrix;
    }
    return mod;
}

// Fixed slots cannot represent per-input tint, opacity overrides or vertex color.
bool NeedsExpression(UMaterial* mat, float timeSeconds, bool includeConstants = false,
                     MaterialPath path = {}) {
    if (!mat || path.depth >= kMaxExprDepth) return false;
    ModifierAccum mod{};
    UMaterial* base = UnwrapModifiers(mat, timeSeconds, mod);
    if (!path.Enter(base)) return false;
    if (mod.hasColorMod || mod.opacityOverride || IsMat(base, MT_VertexColor, &UVertexColorClass) ||
        IsMat(base, MT_Combiner, &UCombinerClass) ||
        (includeConstants && IsMat(base, MT_ConstantMaterial, &UConstantMaterialClass))) return true;
    if (IsMat(base, MT_Shader, &UShaderClass)) {
        return NeedsExpression(ReadOffset<UMaterial*>(base, kUShaderDiffuseOffset), timeSeconds,
                               includeConstants, path);
    }
    return false;
}

// Fixed combiner slots would drop a UOpacityModifier wrapped around one of their inputs.
bool HasOpacityModifier(UMaterial* mat, float timeSeconds) {
    if (!mat) return false;
    ModifierAccum mod{};
    UnwrapModifiers(mat, timeSeconds, mod);
    return mod.opacityOverride != nullptr;
}

bool CombinerHasTintOrVertexColor(UMaterial* mat, float timeSeconds, MaterialPath path = {}) {
    if (!mat || path.depth >= kMaxExprDepth) return false;
    ModifierAccum mod{};
    UMaterial* base = UnwrapModifiers(mat, timeSeconds, mod);
    if (!path.Enter(base)) return false;
    if (mod.hasColorMod || IsMat(base, MT_VertexColor, &UVertexColorClass) ||
        IsMat(base, MT_ConstantMaterial, &UConstantMaterialClass)) {
        return true;
    }
    if (IsMat(base, MT_Shader, &UShaderClass)) {
        return CombinerHasTintOrVertexColor(ReadOffset<UMaterial*>(base, kUShaderDiffuseOffset),
                                            timeSeconds, path);
    }
    if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        UMaterial* m1 = ReadOffset<UMaterial*>(base, kUCombinerMaterial1Offset);
        UMaterial* m2 = ReadOffset<UMaterial*>(base, kUCombinerMaterial2Offset);
        UMaterial* mask = ReadOffset<UMaterial*>(base, kUCombinerMaskOffset);
        return CombinerHasTintOrVertexColor(m1, timeSeconds, path) ||
               CombinerHasTintOrVertexColor(m2, timeSeconds, path) ||
               CombinerHasTintOrVertexColor(mask, timeSeconds, path);
    }
    return false;
}

struct PrimaryLeaf {
    urgl::TexStageDesc stage{};
    ResolvedBitmap bitmap{};
    int score = -1;
};

// Picks the texture that owns stage 0 (UVs, detail, sidecars): UV-mapped before generated
// coords, colour inputs before masks, then the shallowest, then the first.
void FindPrimaryTexture(ExprCompiler& c, UMaterial* mat, const ModifierAccum* outer, bool inMask,
                        PrimaryLeaf& best, MaterialPath path = {}) {
    if (!mat || path.depth >= kMaxExprDepth) return;
    ModifierAccum mod = InheritTexMod(outer);
    UMaterial* base = UnwrapModifiers(mat, c.timeSeconds, mod);
    if (!path.Enter(base)) return;

    if (IsBitmap(base)) {
        PrimaryLeaf leaf{};
        ResolveStage(c.backend, base, c.viewport, c.timeSeconds, &mod, leaf.stage, nullptr, nullptr,
                     nullptr, {}, &leaf.bitmap);
        if (!leaf.stage.isValid || leaf.stage.isCubemap) return;
        const bool uvMapped = leaf.stage.coordSource >= 0 && leaf.stage.coordSource <= 7;
        leaf.score = (uvMapped ? 2000 : 0) + (inMask ? 0 : 1000) + (kMaxExprDepth + 1 - path.depth);
        if (leaf.score > best.score) best = leaf;
    } else if (IsMat(base, MT_Shader, &UShaderClass)) {
        FindPrimaryTexture(c, ReadOffset<UMaterial*>(base, kUShaderDiffuseOffset), &mod, inMask,
                           best, path);
    } else if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        const CombinerInputs in = ReadCombiner(base, c.timeSeconds);
        FindPrimaryTexture(c, in.m1, &mod, inMask, best, path);
        FindPrimaryTexture(c, in.m2, &mod, inMask, best, path);
        FindPrimaryTexture(c, in.mask, &mod, true, best, path);
    }
}

int AddExprStage(ExprCompiler& c, const urgl::TexStageDesc& leaf) {
    for (std::size_t i = 0; i < urgl::kMaxTexStages; ++i) {
        const urgl::TexStageDesc& s = c.desc.stages[i];
        if (s.isValid && s.texCacheId == leaf.texCacheId && s.isCubemap == leaf.isCubemap &&
            s.coordSource == leaf.coordSource && s.projected == leaf.projected &&
            s.texCoordCount == leaf.texCoordCount &&
            std::memcmp(s.texMatrix.m, leaf.texMatrix.m, sizeof(s.texMatrix.m)) == 0) {
            return urgl::kExprStageBase + static_cast<int>(i);
        }
    }
    // Stage 0 goes last: its UVs drive detail, normal and ORM maps. A projector fades by the alpha
    // of stages 1 and 2 (gradient and mask), so no other picture may go there.
    const bool isProjector = c.desc.mode == urgl::MaterialMode::Projector;
    for (std::size_t n = isProjector ? 3 : 1; n <= urgl::kMaxTexStages; ++n) {
        const std::size_t i = n % urgl::kMaxTexStages;
        urgl::TexStageDesc& s = c.desc.stages[i];
        if (s.isValid || s.hasConstColor) continue;
        s = leaf;
        return urgl::kExprStageBase + static_cast<int>(i);
    }
    c.lostPicture = c.overflow = true;
    return urgl::kExprUnused;
}

int AddExprConst(ExprCompiler& c, const urgl::Color4f& col) {
    for (int i = 0; i < c.numConsts; ++i) {
        const urgl::Color4f& k = c.desc.extraConstColors[i];
        if (k.r == col.r && k.g == col.g && k.b == col.b && k.a == col.a) {
            return urgl::kExprConstBase + i;
        }
    }
    if (c.numConsts >= static_cast<int>(urgl::kMaxExtraConstColors)) {
        c.overflow = true;
        return urgl::kExprUnused;
    }
    c.desc.extraConstColors[c.numConsts] = col;
    return urgl::kExprConstBase + c.numConsts++;
}

int AddExprNode(ExprCompiler& c, const urgl::CombineNode& node) {
    for (int i = 0; i < c.desc.numCombineNodes; ++i) {
        const urgl::CombineNode& n = c.desc.combineNodes[i];
        if (n.op == node.op && n.alphaOp == node.alphaOp && n.invertMask == node.invertMask &&
            n.modulate2X == node.modulate2X && n.modulate4X == node.modulate4X &&
            n.marks == node.marks &&
            n.arg1 == node.arg1 && n.arg2 == node.arg2 && n.mask == node.mask) {
            return urgl::kExprNodeBase + i;
        }
    }
    if (c.desc.numCombineNodes >= static_cast<int>(urgl::kMaxCombineNodes)) {
        c.overflow = true;
        return urgl::kExprUnused;
    }
    c.desc.combineNodes[c.desc.numCombineNodes] = node;
    return urgl::kExprNodeBase + c.desc.numCombineNodes++;
}

int WithOpacity(ExprCompiler& expr, int color, UMaterial* opacity, const ModifierAccum* outer,
                const MaterialPath& path = {}, bool lit = false);

// The mark for an operand that gets the light. Results of earlier steps have it already.
std::uint8_t LitMark(int ref, urgl::CombineMark mark) {
    return ref >= 0 && ref < urgl::kExprNodeBase ? mark : 0;
}

// The one input whose alpha a mix passes on as it is. Null when it makes a new one.
UMaterial* PassedAlpha(const CombinerInputs& in) {
    if (in.alphaOp == 0) return in.invertMask ? nullptr : in.mask;
    if (in.alphaOp == 3) return (in.marks & urgl::kCombineInvertAlpha1) ? nullptr : in.m1;
    if (in.alphaOp == 4) return (in.marks & urgl::kCombineInvertAlpha2) ? nullptr : in.m2;
    return nullptr;
}

// Input tints and opacity modifiers belong to this subtree. Only the outer material uses
// colorModTint. `lit` marks the picture that stock draws first and multiplies by the light.
// With `alphaOnly` nobody reads the color, so an input that adds no more than that takes no room.
int CompileMaterialExpr(ExprCompiler& c, UMaterial* mat, const ModifierAccum* outer,
                        MaterialPath path = {}, bool lit = false, bool alphaOnly = false) {
    if (!mat || path.depth >= kMaxExprDepth) return urgl::kExprUnused;
    ModifierAccum mod = InheritTexMod(outer);
    UMaterial* base = UnwrapModifiers(mat, c.timeSeconds, mod);
    // Such a modifier is a step on top of the whole mix, the same step that the color has.
    alphaOnly = alphaOnly && !mod.hasColorMod && !mod.opacityOverride;
    const MaterialPath parentPath = path;
    if (!path.Enter(base)) return urgl::kExprUnused;

    int ref = urgl::kExprUnused;
    if (IsBitmap(base)) {
        urgl::TexStageDesc leaf{};
        ResolveStage(c.backend, base, c.viewport, c.timeSeconds, &mod, leaf, nullptr, nullptr,
                     nullptr);
        if (leaf.isValid) ref = AddExprStage(c, leaf);
    } else if (IsMat(base, MT_ConstantMaterial, &UConstantMaterialClass)) {
        const urgl::Color4f col = FColorToColor4f(ConstantMaterialGetColor(base, c.timeSeconds));
        ref = AddExprConst(c, MultiplyColor(col, mod.colorModTint));
        mod.hasColorMod = false; // the tint is already folded into the constant
    } else if (IsMat(base, MT_VertexColor, &UVertexColorClass)) {
        ref = urgl::kExprVertexColor;
    } else if (IsMat(base, MT_Shader, &UShaderClass)) {
        ref = CompileMaterialExpr(c, ReadOffset<UMaterial*>(base, kUShaderDiffuseOffset), &mod,
                                  path, lit);
    } else if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        const CombinerInputs in = ReadCombiner(base, c.timeSeconds);
        if (alphaOnly) {
            ref = CompileMaterialExpr(c, PassedAlpha(in), &mod, path, false, true);
            if (ref >= 0) return ref;
        }
        urgl::CombineNode node{};
        node.op = static_cast<urgl::CombineOp>(in.op);
        node.alphaOp = static_cast<urgl::AlphaOp>(in.alphaOp);
        node.invertMask = in.invertMask;
        node.modulate2X = in.modulate2X;
        node.modulate4X = in.modulate4X;
        node.marks = in.marks;
        node.arg1 = CompileMaterialExpr(c, in.m1, &mod, path, lit && !in.m2First);
        node.arg2 = CompileMaterialExpr(c, in.m2, &mod, path, lit && in.m2First);
        node.mask = CompileMaterialExpr(c, in.mask, &mod, path, lit && in.maskIsFirst);
        if (lit) {
            node.marks |= in.m2First ? LitMark(node.arg2, urgl::kCombineLitArg2)
                                     : LitMark(node.arg1, urgl::kCombineLitArg1);
            if (in.maskIsFirst) node.marks |= LitMark(node.mask, urgl::kCombineLitMask);
        }

        const bool lost1 = in.m1 && node.arg1 < 0;
        const bool lost2 = in.m2 && node.arg2 < 0;
        if (in.op == 7 && node.mask >= 0 && (lost1 || lost2)) {
            ref = node.mask;
        } else if (lost1) {
            ref = node.arg2;
        } else if (lost2) {
            ref = node.arg1;
        } else {
            ref = AddExprNode(c, node);
            if (ref < 0 && in.op == 7) ref = node.mask;
            if (ref < 0) ref = node.arg1 >= 0 ? node.arg1 : node.arg2;
        }
    }

    if (mod.hasColorMod && ref >= 0) {
        urgl::CombineNode node{};
        node.op = urgl::CombineOp::Multiply;
        node.alphaOp = urgl::AlphaOp::Multiply;
        node.arg1 = ref;
        if (lit) node.marks = LitMark(ref, urgl::kCombineLitArg1);
        node.arg2 = AddExprConst(c, mod.colorModTint);
        if (node.arg2 >= 0) {
            const int tintedRef = AddExprNode(c, node);
            if (tintedRef >= 0) ref = tintedRef;
        }
    }
    if (mod.opacityOverride && ref >= 0) {
        // Entering the modifier itself stops opacity chains that loop back on themselves.
        MaterialPath opacityPath = parentPath;
        if (opacityPath.Enter(mod.opacityModifier)) {
            const ModifierAccum* opacityOuter = mod.opacityOverrideTexMod ? nullptr : &mod;
            const int combined =
                WithOpacity(c, ref, mod.opacityOverride, opacityOuter, opacityPath, lit);
            if (combined >= 0) ref = combined;
        }
    }
    return ref;
}

// What SetProjectorMaterial takes from the material of the surface a projector lands on.
struct ProjectorSurface {
    UMaterial* diffuse = nullptr;
    UMaterial* mask = nullptr; // a bitmap whose alpha cuts holes into the surface
    bool twoSided = false;
};

ProjectorSurface ReadProjectorSurface(UMaterial* mat, float timeSeconds) {
    ProjectorSurface surface{};
    if (!mat) return surface;
    surface.diffuse = mat;
    if (IsMat(mat, MT_Shader, &UShaderClass)) {
        surface.diffuse = ReadOffset<UMaterial*>(mat, kUShaderDiffuseOffset);
        surface.mask = ReadOffset<UMaterial*>(mat, kUShaderOpacityOffset);
        surface.twoSided = (ReadOffset<DWORD>(mat, kUShaderFlagsOffset) & 0x01u) != 0;
    } else if (ClassIsA(reinterpret_cast<const UObject*>(mat), &UTextureClass) &&
               (ReadOffset<DWORD>(mat, kUTextureFlagsOffset) & 0x03u) != 0) {
        surface.mask = mat; // bMasked or bAlphaTexture
    }
    if (surface.mask) {
        ModifierAccum ignored{};
        surface.mask = UnwrapModifiers(surface.mask, timeSeconds, ignored);
        if (!IsBitmap(surface.mask)) surface.mask = nullptr;
    }
    return surface;
}

// Keep the color expression intact and replace just its alpha.
int WithOpacity(ExprCompiler& expr, int color, UMaterial* opacity, const ModifierAccum* outer,
                const MaterialPath& path, bool lit) {
    urgl::CombineNode node{};
    node.arg1 = color;
    if (lit) node.marks = LitMark(color, urgl::kCombineLitArg1);
    node.arg2 = CompileMaterialExpr(expr, opacity, outer, path);
    node.alphaOp = urgl::AlphaOp::UseAlphaMat2;
    return node.arg2 < 0 ? urgl::kExprUnused : AddExprNode(expr, node);
}

bool ExprUsesVertexColor(const urgl::MaterialDesc& desc, int root) {
    if (root < 0) return false;
    std::array<int, urgl::kMaxCombineNodes> stack{};
    std::array<bool, urgl::kMaxCombineNodes> seen{};
    int sp = 0;
    const int nodeCount = std::clamp<int>(desc.numCombineNodes, 0,
                                          static_cast<int>(urgl::kMaxCombineNodes));
    const auto push = [&](int ref) -> bool {
        if (ref == urgl::kExprVertexColor) return true;
        if (ref >= urgl::kExprNodeBase && ref < urgl::kExprNodeBase + nodeCount) {
            const int idx = ref - urgl::kExprNodeBase;
            if (!seen[static_cast<std::size_t>(idx)]) {
                seen[static_cast<std::size_t>(idx)] = true;
                if (sp < static_cast<int>(stack.size())) stack[sp++] = idx;
            }
        }
        return false;
    };
    if (push(root)) return true;
    while (sp > 0) {
        const urgl::CombineNode& n = desc.combineNodes[stack[--sp]];
        if (push(n.arg1) || push(n.arg2) || push(n.mask)) return true;
    }
    return false;
}

struct CompositeChild {
    QWORD cacheId;
    INT x, y, width, height, revision;
};

struct CompositeState {
    INT width, height, revision;
    std::vector<CompositeChild> children;
};

std::unordered_map<std::uint64_t, CompositeState> gComposites;

CachedTexRef CacheComposite(urgl::UrGLBackend& backend, FCompositeTexture* composite,
                            urgl::TextureUploadDesc& desc) {
    const INT count = composite->GetNumChildren();
    std::size_t size = 0;
    if (!RawMipSize(TEXF_RGBA8, desc.width, desc.height, &size) || size > INT_MAX ||
        count <= 0 || static_cast<std::size_t>(count) > size / 4) return {};

    // OpenGLDrv.so FOpenGLTexture::Cache builds the atlas once, then compares
    // child revisions by index whenever the parent revision changes.
    const auto it = gComposites.find(desc.cacheId);
    const auto* prev = it == gComposites.end() ? nullptr : &it->second;
    bool partial = prev && prev->width == desc.width && prev->height == desc.height &&
                   prev->children.size() == static_cast<std::size_t>(count) &&
                   backend.IsTextureCached(desc.cacheId, prev->revision);
    CompositeState next{desc.width, desc.height, desc.revision, {}};
    std::vector<FTexture*> textures;
    for (INT i = 0; i < count; ++i) {
        CompositeChild c{};
        FTexture* child = composite->GetChild(i, &c.x, &c.y);
        if (!child) return {};
        c.width = child->GetWidth();
        c.height = child->GetHeight();
        if (c.x < 0 || c.y < 0 || c.width <= 0 || c.height <= 0 ||
            c.width > desc.width - c.x || c.height > desc.height - c.y) return {};
        c.cacheId = child->GetCacheId();
        c.revision = child->GetRevision();
        if (partial) {
            const auto& old = prev->children[i];
            partial = c.x == old.x && c.y == old.y && c.width == old.width && c.height == old.height;
        }
        next.children.push_back(c);
        textures.push_back(child);
    }

    std::vector<BYTE> pixels;
    if (!partial) pixels.resize(size);
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto& c = next.children[i];
        if (partial) {
            const auto& old = prev->children[i];
            if (c.cacheId && old.cacheId == c.cacheId && old.revision == c.revision) continue;
            pixels.resize(static_cast<std::size_t>(c.width) * c.height * 4);
            textures[i]->GetTextureData(0, pixels.data(), c.width * 4, TEXF_RGBA8, 0);
            if (!backend.UpdateTextureRect(desc.cacheId, c.x, c.y, c.width, c.height,
                                           pixels.data())) return {};
        } else {
            BYTE* dest = pixels.data() + (c.y * desc.width + c.x) * 4;
            textures[i]->GetTextureData(0, dest, desc.width * 4, TEXF_RGBA8, 0);
        }
    }
    desc.numMips = 1;
    desc.rectsUpdated = partial;
    if (!partial) desc.mips[0][0] = {pixels.data(), size, desc.width, desc.height};
    if (!backend.UploadTexture2D(desc)) {
        return {desc.cacheId, false, backend.IsTextureCached(desc.cacheId, desc.revision)};
    }
    gComposites[desc.cacheId] = std::move(next);
    return {desc.cacheId, false, true};
}

} // namespace

void PumpSidecars(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars, bool stream) {
    if (!stream || (!backend.SidecarPbrEnabled() && !backend.SidecarDiffuseEnabled())) return;
    sidecars.EnableStreaming(backend.SupportsS3tc());
    if (!sidecars.Streaming()) return;

    // One handoff per frame. No engine pointers, locks or GL handles go to the decoder.
    const bool healthy = sidecars.PumpUploads(
        [&backend](std::uint64_t id, const urgl::SidecarTextureData* map, bool u, bool v) {
            using Status = urgl::SidecarStore::TransferStatus;
            using Result = urgl::UrGLBackend::StreamResult;
            if (!map) {
                backend.CancelStream();
                return Status::Failed;
            }
            const auto desc = DescribeSidecar(id, *map,
                u ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap,
                v ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap);
            constexpr std::size_t kBytesPerFrame = 1024 * 1024;
            switch (backend.StreamTexture2D(desc, kBytesPerFrame)) {
            case Result::Ready: return Status::Ready;
            case Result::Pending: return Status::Pending;
            default: return Status::Failed;
            }
        });
    if (!healthy) backend.CancelStream();
}

void ForgetTextureAnalysis(std::uint64_t cacheId) {
    gComposites.erase(cacheId);
    gNormalMapGuesses.erase(cacheId);
}

void ClearTextureAnalysis() {
    gComposites.clear();
    gNormalMapGuesses.clear();
    gWarnedAspectIds.clear();
    gWarnedOverflowMaterials.clear();
}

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
    const bool decodeDxt = IsDxt(baseFmt) && !backend.SupportsS3tc();
    if (decodeDxt) rawUploadFmt = urgl::TexFormat::RGBA8;

    urgl::TextureUploadDesc desc{};
    desc.cacheId = cacheId;
    desc.revision = revision;
    desc.uClamp = MapClamp(baseTex->GetUClamp());
    desc.vClamp = MapClamp(baseTex->GetVClamp());

    if (FCompositeTexture* composite = baseTex->GetCompositeTextureInterface()) {
        desc.width = baseW;
        desc.height = baseH;
        return CacheComposite(backend, composite, desc);
    }

    std::deque<std::vector<std::uint8_t>> tempBufs;
    RawMips toUnload;

    if (FCubemap* cube = baseTex->GetCubemapInterface()) {
        std::array<FTexture*, urgl::kMaxCubemapFaces> faces{};
        for (std::size_t f = 0; f < urgl::kMaxCubemapFaces; ++f) {
            faces[f] = cube->GetFace(static_cast<INT>(f));
            if (!faces[f]) return {};
        }

        // A cube has one storage format. If any face lacks raw pixels, gather
        // all six again in the fallback format. Keep the engine mip data alive
        // through the upload, including faces already visited on the first pass.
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
                    CollectFaceMips(faces[f], f, useRaw, decodeDxt, baseFmt, desc, tempBufs,
                                    toUnload, &faceW, &faceH, &rawFail);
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
            toUnload.Release();
            std::memset(desc.mips, 0, sizeof(desc.mips));
            tempBufs.clear();
            populateCube(false, &minMips, &rawFail);
        }
        if (minMips <= 0) {
            toUnload.Release();
            return {};
        }
        backend.UploadCubemap(desc);
        toUnload.Release();
        return {cacheId, true, backend.IsTextureCached(cacheId, revision)};
    }

    FTexture* tex = baseTex->GetTextureInterface();
    if (!tex) return {};

    int outW = 0;
    int outH = 0;
    bool rawFail = false;
    int mips = CollectFaceMips(tex, 0, canTryRaw, decodeDxt, baseFmt, desc, tempBufs, toUnload,
                               &outW, &outH, &rawFail);
    bool usedRaw = canTryRaw;
    if (canTryRaw && rawFail) {
        toUnload.Release();
        std::memset(desc.mips, 0, sizeof(desc.mips));
        tempBufs.clear();
        usedRaw = false;
        mips = CollectFaceMips(tex, 0, false, false, baseFmt, desc, tempBufs, toUnload, &outW, &outH,
                               &rawFail);
    }
    if (mips <= 0) {
        toUnload.Release();
        return {};
    }

    desc.width = outW;
    desc.height = outH;
    desc.numMips = mips;
    desc.isCubemap = false;
    desc.format = usedRaw ? rawUploadFmt : urgl::TexFormat::RGBA8;
    backend.UploadTexture2D(desc);
    toUnload.Release();
    // One that the driver refused counts as cached until its retry, here as in the draws after this
    // one. It keeps its place in the material, where the backend sees that it is missing.
    return {cacheId, false, backend.IsTextureCached(cacheId, revision)};
}

urgl::MaterialDesc TranslateMaterial(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars,
                                     UMaterial* material, UViewport* viewport, float timeSeconds,
                                     bool lightingOnly, bool detailTextures) {
    urgl::MaterialDesc desc{};
    desc.vertexColorIsLight = true;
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
    urgl::TexStageDesc detailCoords{};
    UMaterial* base = UnwrapModifiers(material, timeSeconds, rootMod);
    desc.hasColorMod = rootMod.hasColorMod;
    desc.colorModTint = rootMod.colorModTint;
    desc.twoSided = rootMod.colorModTwoSided;
    const auto applySimpleOpacity = [&](bool isVertexColorBase) {
        if (!rootMod.opacityOverride) return;
        const ModifierAccum* opacityOuter =
            rootMod.opacityOverrideTexMod ? nullptr : &rootMod;
        if (NeedsExpression(rootMod.opacityOverride, timeSeconds)) {
            const urgl::MaterialDesc saved = desc;
            std::uint32_t used = 0;
            for (std::size_t i = 0; i < urgl::kMaxTexStages; ++i) {
                if (desc.stages[i].isValid || desc.stages[i].hasConstColor) used |= 1u << i;
            }
            ExprCompiler expr{backend, viewport, timeSeconds, desc, material};
            int color = urgl::kExprUnused;
            if (desc.useConstantColor) {
                color = AddExprConst(expr, desc.constantColor);
            } else if (used & 1u) {
                color = urgl::kExprStageBase;
            } else if (isVertexColorBase) {
                color = urgl::kExprVertexColor;
            }
            const int ref = WithOpacity(expr, color, rootMod.opacityOverride, opacityOuter);
            WarnExprOverflow(expr);
            if (ref >= 0) {
                desc.mode = urgl::MaterialMode::Shader;
                desc.diffuseExprRef = ref;
                desc.useConstantColor = false;
                desc.legacySlotMask = used & ~(1u << 1);
                desc.blendMode = urgl::BlendMode::AlphaBlend;
                desc.zWrite = false;
                if (ExprUsesVertexColor(desc, desc.diffuseExprRef)) {
                    desc.exprUsesVertexColorRgb = true;
                    desc.exprUsesVertexColorAlpha = true;
                }
                return;
            }
            desc = saved;
            // Fall back to resolving opacity directly into stage 1 if expression compilation fails.
        }
        ResolveStage(backend, rootMod.opacityOverride, viewport, timeSeconds, opacityOuter,
                     desc.stages[1], nullptr, nullptr, nullptr);
        if (desc.stages[1].isValid || desc.stages[1].hasConstColor) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
    };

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
        const bool diffExpr = NeedsExpression(diffuseMat, timeSeconds);
        const bool opacityExpr = NeedsExpression(opacityMat, timeSeconds);
        const bool specExpr = NeedsExpression(specMat, timeSeconds);
        const bool selfExpr = NeedsExpression(selfIllumMat, timeSeconds);
        const bool specMaskNeedsExpr = NeedsExpression(specMaskMat, timeSeconds);
        const bool selfMaskNeedsExpr = NeedsExpression(selfIllumMaskMat, timeSeconds);
        ExprCompiler expr{backend, viewport, timeSeconds, desc, material};
        if (diffExpr) {
            PrimaryLeaf primary{};
            FindPrimaryTexture(expr, diffuseMat, &rootMod, false, primary);
            if (primary.score >= 0) {
                desc.stages[0] = primary.stage;
                diffuse = primary.bitmap;
            }
        } else {
            ResolveStage(backend, diffuseMat, viewport, timeSeconds, &rootMod, desc.stages[0],
                         &constDiff, &hasConstDiff, nullptr, {}, &diffuse);
        }
        if (hasConstDiff) {
            desc.useConstantColor = true;
            desc.constantColor = constDiff;
        }
        const ModifierAccum* opacityOuter =
            (rootMod.opacityOverride && rootMod.opacityOverrideTexMod) ? nullptr : &rootMod;
        if (!opacityExpr) {
            ResolveStage(backend, opacityMat, viewport, timeSeconds, opacityOuter, desc.stages[1],
                         nullptr, nullptr, nullptr);
        }
        if (!specExpr) {
            ResolveStage(backend, specMat, viewport, timeSeconds, &rootMod, desc.stages[2],
                         nullptr, nullptr, nullptr);
        }
        if (!specMaskNeedsExpr) {
            ResolveStage(backend, specMaskMat, viewport, timeSeconds, &rootMod, desc.stages[3],
                         nullptr, nullptr, nullptr);
        }
        if (!selfExpr) {
            ResolveStage(backend, selfIllumMat, viewport, timeSeconds, &rootMod, desc.stages[4],
                         nullptr, nullptr, nullptr);
        }
        if (!selfMaskNeedsExpr) {
            ResolveStage(backend, selfIllumMaskMat, viewport, timeSeconds, &rootMod,
                         desc.stages[5], nullptr, nullptr, nullptr);
        }
        ModifierAccum diffMod{};
        UMaterial* diffBase =
            diffuseMat ? UnwrapModifiers(diffuseMat, timeSeconds, diffMod) : nullptr;
        const auto unwrapped = [&](UMaterial* mat) {
            ModifierAccum mod{};
            return mat ? UnwrapModifiers(mat, timeSeconds, mod) : nullptr;
        };
        // Self-illumination without a mask takes the place of the diffuse, its detail and alpha
        // included. Stock never puts a detail on a Shader with an Opacity.
        const bool glowOnly = selfIllumMat && !selfIllumMaskMat;
        // Stock mixes a masked glow into the surface's own pass only when it and its mask are
        // pictures (0x2cbc6).
        const bool glowInPass = IsBitmap(unwrapped(selfIllumMat)) &&
                                IsBitmap(unwrapped(selfIllumMaskMat));
        const auto resolveDetail = [&](UMaterial* surface) {
            ResolveDetail(backend, {base, surface, diffuse.head, &rootMod,
                                    detailTextures && !opacityMat},
                          viewport, timeSeconds, desc, detailCoords);
        };
        resolveDetail(glowOnly ? unwrapped(selfIllumMat) : diffBase);
        // A pass of its own takes the detail along.
        desc.detailOnGlow = desc.hasDetail && selfIllumMat && selfIllumMaskMat && !glowInPass;

        const DWORD flags = ReadOffset<DWORD>(base, kUShaderFlagsOffset);
        desc.twoSided = desc.twoSided || ((flags & 0x01u) != 0) || ((flags & 0x20u) != 0);
        desc.wireframe = (flags & 0x02u) != 0;
        desc.modulateLighting2X = (flags & 0x04u) != 0;
        desc.modulateSpecular2X = (flags & 0x10u) != 0;

        const BYTE outBlend = ReadOffset<BYTE>(base, kUShaderOutputBlendingOffset);
        const bool pictureOpacity = opacityExpr || desc.stages[1].isValid;
        const bool hasOpacity = pictureOpacity || desc.stages[1].hasConstColor;
        ApplyShaderOutputBlending(outBlend, hasOpacity, desc);
        if (rootMod.colorModAlphaBlend && desc.blendMode == urgl::BlendMode::Overwrite) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
        // Without an Opacity the blending sees the alpha that stock loaded last into the surface's
        // own pass: the mask of the shine (0x2d32e), else that of the glow (0x2cc49), else the
        // alpha of a glow in the diffuse's place. The diffuse as shine mask is not loaded again.
        const bool shineInPass =
            IsBitmap(unwrapped(specMat)) && (!selfIllumMat || glowOnly || glowInPass);
        const bool alphaOfShineMask = !opacityMat && shineInPass &&
                                      IsBitmap(unwrapped(specMaskMat)) &&
                                      (glowInPass || specMaskMat != diffuseMat);
        const bool alphaOfGlowMask = !opacityMat && glowInPass;
        const bool alphaOfGlow = !opacityMat && glowOnly && selfIllumMat != diffuseMat;
        const bool otherAlpha = (alphaOfShineMask || alphaOfGlowMask || alphaOfGlow) &&
                                EffectiveNeedsAlpha(desc, rootMod, false);
        // Stock also leaves the stored alpha out once an opacity map or a second stage sets it.
        UMaterial* ownOpacity = ReadOffset<UMaterial*>(base, kUShaderOpacityOffset);
        desc.ignoreVertexAlpha = glowOnly || alphaOfShineMask || alphaOfGlowMask ||
                                 (ownOpacity && ownOpacity != diffuseMat) ||
                                 IsMixOfTwo(diffuseMat, timeSeconds);
        // Checked before ApplySidecarPbr, so hasNormalMap means the shader's own detail normal map.
        const bool hairCutout =
            ReadOffset<UMaterial*>(base, kUShaderDetailOffset) != nullptr && desc.hasNormalMap &&
            pictureOpacity && !rootMod.opacityOverride &&
            (outBlend == OB_Normal || outBlend == OB_Masked);
        const bool isOverlayShader =
            IsOverlayShader(base, diffuseMat,
                            ReadOffset<UMaterial*>(base, kUShaderOpacityOffset), specMat,
                            selfIllumMat, desc.stages[3].hasConstColor,
                            rootMod.overlayFromFinalBlend);
        desc.preserveSpecularOverlay = isOverlayShader;
        SidecarState sideState{};
        iniAlphaCutout =
            ApplySidecarPbr(backend, sidecars, diffuse, hairCutout, rootMod.colorModAlphaBlend,
                            desc, sideState, !selfExpr && !selfMaskNeedsExpr && !isOverlayShader,
                            !isOverlayShader);
        // A sidecar _E brings its own mask, so the surface below shows again, with its detail.
        const bool sidecarEmissive = sideState.side && sideState.side->emissiveId != 0 &&
                                     desc.stages[4].texCacheId == sideState.side->emissiveId;
        if (sidecarEmissive) desc.detailOnGlow = false;
        if (sidecarEmissive && glowOnly) {
            desc.hasDetail = desc.hasNormalMap = false;
            resolveDetail(diffBase);
            if (sideState.side->normalId) {
                desc.hasNormalMap = true;
                desc.normalMapCacheId = sideState.side->normalId;
            }
        }
        const bool hasSidecarDiff = sideState.wantDiff && sideState.side &&
                                    sideState.side->diffuseId != 0 &&
                                    IsPlainStaticTexture(sideState.bitmap);
        const bool diffIsCombiner = IsMat(diffBase, MT_Combiner, &UCombinerClass);
        const bool hasActiveSelfIllum =
            selfExpr || desc.stages[4].isValid || desc.stages[4].hasConstColor;
        const bool canFoldDiffTint =
            !hasActiveSelfIllum && !isOverlayShader && !(hasOpacity && diffMod.colorModTint.a < 1.0f);
        const bool replaceCombiner =
            desc.mode == urgl::MaterialMode::Shader && desc.pbrReplaceCombiner &&
            (desc.hasNormalMap || desc.hasPbrOrm || desc.hasPbrRm || hasSidecarDiff);
        const bool replaceDiff =
            replaceCombiner && diffExpr && diffIsCombiner &&
            // Without a separate opacity input, coverage comes from the whole diffuse tree.
            (hasOpacity || !EffectiveNeedsAlpha(desc, rootMod, iniAlphaCutout)) &&
            (!diffMod.hasColorMod || canFoldDiffTint) &&
            !CombinerHasTintOrVertexColor(diffBase, timeSeconds);
        const bool replaceSpec = replaceCombiner && !isOverlayShader;
        if (replaceDiff && diffMod.hasColorMod) {
            desc.colorModTint = MultiplyColor(desc.colorModTint, diffMod.colorModTint);
            desc.twoSided = desc.twoSided || diffMod.colorModTwoSided;
        }
        if (replaceCombiner) {
            if (replaceDiff) desc.diffuseExprRef = urgl::kExprUnused;
            if (replaceSpec) {
                desc.specularExprRef = urgl::kExprUnused;
                desc.stages[2] = urgl::TexStageDesc{};
                desc.stages[3] = urgl::TexStageDesc{};
            }
            for (urgl::CombineNode& n : desc.combineNodes) n = urgl::CombineNode{};
            desc.numCombineNodes = 0;
            std::uint32_t used = 0;
            for (std::size_t i = 0; i < urgl::kMaxTexStages; ++i) {
                if (desc.stages[i].isValid || desc.stages[i].hasConstColor) used |= 1u << i;
            }
            desc.legacySlotMask = used;
        }
        const bool effDiffExpr = diffExpr && !replaceDiff;
        const bool effSpecExpr = specExpr && !replaceSpec;
        const bool effSelfExpr =
            selfExpr && !(!isOverlayShader && desc.emissiveOverride && sideState.side &&
                          sideState.side->emissiveId);
        const bool effSpecMaskExpr = specMaskNeedsExpr && !replaceSpec;
        // A mask without self-illumination would darken.
        const bool effSelfMaskExpr =
            selfMaskNeedsExpr && !sidecarEmissive &&
            (effSelfExpr || desc.stages[4].isValid || desc.stages[4].hasConstColor);
        const bool anyMaskExpr = effSpecMaskExpr || effSelfMaskExpr;

        // Reserve slot 1 before expression compilation when fixed diffuse needs original alpha.
        if (!effDiffExpr && !opacityExpr && !otherAlpha &&
            (effSpecExpr || effSelfExpr || anyMaskExpr) &&
            !desc.stages[1].isValid && !desc.stages[1].hasConstColor &&
            sideState.wantDiff && sideState.side && sideState.side->diffuseId &&
            !sideState.side->diffuseHasAlpha && IsPlainStaticTexture(sideState.bitmap) &&
            EffectiveNeedsAlpha(desc, rootMod, iniAlphaCutout)) {
            desc.stages[1] = sideState.origStage0;
        }

        // Last, so expression leaves only take stages the fixed slots left free.
        const auto compileInputs = [&] {
            std::uint32_t used = 0;
            for (std::size_t i = 0; i < urgl::kMaxTexStages; ++i) {
                if (desc.stages[i].isValid || desc.stages[i].hasConstColor) used |= 1u << i;
            }
            desc.legacySlotMask = used;
            // The alpha goes first, because it shapes the surface. What gives it is a part of the
            // material anyway, unless a pack has taken its place. A plain color has slot 4.
            for (UMaterial* mat : {alphaOfShineMask ? specMaskMat : nullptr,
                                   alphaOfGlowMask ? selfIllumMaskMat : nullptr,
                                   alphaOfGlow ? selfIllumMat : nullptr}) {
                if (!otherAlpha || desc.alphaExpr >= 0) break;
                desc.alphaExpr = mat == selfIllumMat && desc.stages[4].hasConstColor
                                     ? urgl::kExprStageBase + 4
                                     : CompileMaterialExpr(expr, mat, &rootMod, {}, false, true);
            }
            if (effDiffExpr) {
                desc.diffuseExprRef = CompileMaterialExpr(expr, diffuseMat, &rootMod);
            }
            if (opacityExpr) {
                // Fixed opacity takes precedence over diffuse alpha in the fragment shader.
                int color = desc.diffuseExprRef;
                if (color < 0 && hasConstDiff) {
                    color = AddExprConst(expr, constDiff);
                }
                if (color < 0 && (used & 1u)) color = urgl::kExprStageBase;
                const int ref = WithOpacity(expr, color, opacityMat, opacityOuter);
                if (ref >= 0) {
                    desc.diffuseExprRef = ref;
                    desc.useConstantColor = false;
                    desc.legacySlotMask &= ~(1u << 1);
                } else if (!desc.stages[1].isValid && !desc.stages[1].hasConstColor) {
                    ResolveStage(backend, opacityMat, viewport, timeSeconds, opacityOuter,
                                 desc.stages[1], nullptr, nullptr, nullptr);
                    if (desc.stages[1].isValid || desc.stages[1].hasConstColor) {
                        desc.legacySlotMask |= (1u << 1);
                    }
                }
            }
            if (effSpecExpr) {
                desc.specularExprRef = CompileMaterialExpr(expr, specMat, &rootMod);
            }
            if (effSelfExpr) {
                desc.selfIllumExprRef = CompileMaterialExpr(expr, selfIllumMat, &rootMod);
            }
            // Masks go last so they never starve the colour inputs of stages or nodes.
            const auto compileMask = [&](UMaterial* maskMat, std::size_t slot) -> int {
                const int ref = CompileMaterialExpr(expr, maskMat, &rootMod);
                urgl::TexStageDesc& stage = desc.stages[slot];
                if (ref < 0 && !stage.isValid && !stage.hasConstColor) {
                    ResolveStage(backend, maskMat, viewport, timeSeconds, &rootMod, stage, nullptr,
                                 nullptr, nullptr);
                    if (stage.isValid || stage.hasConstColor) desc.legacySlotMask |= (1u << slot);
                }
                return ref;
            };
            if (effSpecMaskExpr) desc.specMaskExpr = compileMask(specMaskMat, 3);
            if (effSelfMaskExpr && (desc.selfIllumExprRef >= 0 || (used & (1u << 4)) != 0)) {
                desc.selfIllumMaskExpr = compileMask(selfIllumMaskMat, 5);
            }
            if (ExprUsesVertexColor(desc, desc.diffuseExprRef)) {
                desc.exprUsesVertexColorRgb = true;
                if (!(desc.legacySlotMask & (1u << 1))) desc.exprUsesVertexColorAlpha = true;
            } // Specular and SelfIllumination are never lit, so their vertex color is no light.
        };
        if (effDiffExpr || opacityExpr || otherAlpha || effSpecExpr || effSelfExpr ||
            anyMaskExpr) {
            const urgl::MaterialDesc before = desc;
            compileInputs();
            if (expr.lostPicture) {
                desc = before;
                ShareMaskStages(desc);
                expr.Restart();
                compileInputs();
            }
            if (expr.lostPicture && sidecarEmissive && !selfIllumMat) {
                // The material's own pictures go before our glow map.
                desc = before;
                desc.stages[4] = desc.stages[5] = urgl::TexStageDesc{};
                ShareMaskStages(desc);
                expr.Restart();
                compileInputs();
            }
            WarnExprOverflow(expr);
        }
        ApplySidecarDiffuse(backend, sideState, desc, rootMod, iniAlphaCutout, opacityExpr);

        // See MaterialDesc::specularPass. A sidecar _E is ours, not stock's: it stays in the surface.
        const auto hasInput = [&desc](std::int32_t exprRef, std::size_t slot) {
            return exprRef >= 0 ||
                   ((desc.legacySlotMask & (1u << slot)) != 0 &&
                    (desc.stages[slot].isValid || desc.stages[slot].hasConstColor));
        };
        desc.specularPass = hasOpacity && hasInput(desc.specularExprRef, 2);
        desc.selfIllumPass = hasOpacity && selfIllumMaskMat && !sidecarEmissive &&
                             hasInput(desc.selfIllumExprRef, 4);
        desc.overlayPassTwoSided = (flags & 0x01u) != 0;
    } else if (IsMat(base, MT_Combiner, &UCombinerClass)) {
        const CombinerInputs in = ReadCombiner(base, timeSeconds);
        const bool wholeMixLit = LightsWholeMix(base, timeSeconds);

        bool m1Const = false;
        bool m1Vert = false;
        urgl::Color4f m1Color{};
        ResolvedBitmap diffuse{};
        const bool simple = in.op == 0 && in.alphaOp == 3 && in.marks == 0;
        // Stage 0 owns the UVs and sidecar maps, so a mix without Material1 needs the general path.
        if (rootMod.opacityOverride || !in.m1 || NeedsExpression(in.m1, timeSeconds, !simple) ||
            NeedsExpression(in.m2, timeSeconds, !simple) ||
            NeedsExpression(in.mask, timeSeconds, !simple) ||
            HasOpacityModifier(in.m1, timeSeconds) || HasOpacityModifier(in.m2, timeSeconds) ||
            HasOpacityModifier(in.mask, timeSeconds)) {
            const urgl::MaterialDesc saved = desc;
            ExprCompiler expr{backend, viewport, timeSeconds, desc, material};
            PrimaryLeaf primary{};
            FindPrimaryTexture(expr, base, &rootMod, false, primary);
            if (primary.score >= 0) {
                desc.stages[0] = primary.stage;
                diffuse = primary.bitmap;
            }
            desc.combinerExprRef = CompileMaterialExpr(expr, base, &rootMod, {}, !wholeMixLit);
            if (rootMod.opacityOverride && desc.combinerExprRef >= 0) {
                // Stage 1 may already hold Material2. Replace only the result's alpha.
                const auto* outer = rootMod.opacityOverrideTexMod ? nullptr : &rootMod;
                const int ref = WithOpacity(expr, desc.combinerExprRef, rootMod.opacityOverride, outer);
                if (ref >= 0) {
                    desc.combinerExprRef = ref;
                    desc.blendMode = urgl::BlendMode::AlphaBlend;
                    desc.zWrite = false;
                }
            }
            WarnExprOverflow(expr);
            if (desc.combinerExprRef < 0) {
                desc = saved;
                diffuse = ResolvedBitmap{};
            }
        }
        if (desc.combinerExprRef < 0) {
            ResolveStage(backend, in.m1, viewport, timeSeconds, &rootMod, desc.stages[0], &m1Color,
                         &m1Const, &m1Vert, {}, &diffuse);
            ResolveStage(backend, in.m2, viewport, timeSeconds, &rootMod, desc.stages[1], nullptr,
                         nullptr, nullptr);
            ResolveStage(backend, in.mask, viewport, timeSeconds, &rootMod, desc.stages[2], nullptr,
                         nullptr, nullptr);
        }

        if (desc.combinerExprRef >= 0) {
            desc.mode = urgl::MaterialMode::Combiner;
            if (ExprUsesVertexColor(desc, desc.combinerExprRef)) {
                desc.exprUsesVertexColorRgb = true;
                desc.exprUsesVertexColorAlpha = true;
            }
        } else if (m1Const && simple) {
            desc.mode = urgl::MaterialMode::Simple;
            desc.useConstantColor = true;
            desc.constantColor = m1Color;
            desc.stages[1] = urgl::TexStageDesc{};
        } else if (m1Vert && simple) {
            desc.mode = urgl::MaterialMode::Simple;
            desc.useVertexColor = true;
            desc.vertexColorIsLight = false;
            desc.stages[1] = urgl::TexStageDesc{};
        } else {
            desc.mode = urgl::MaterialMode::Combiner;
            desc.combineOp = static_cast<urgl::CombineOp>(in.op);
            desc.alphaOp = static_cast<urgl::AlphaOp>(in.alphaOp);
            desc.invertMask = in.invertMask;
            desc.modulate2X = in.modulate2X;
            desc.modulate4X = in.modulate4X;
            desc.combineMarks = in.marks;
            if (!wholeMixLit) {
                if (in.m1 && !in.m2First) desc.combineMarks |= urgl::kCombineLitArg1;
                if (in.m2 && in.m2First) desc.combineMarks |= urgl::kCombineLitArg2;
                if (in.maskIsFirst) desc.combineMarks |= urgl::kCombineLitMask;
            }
        }
        if (desc.mode == urgl::MaterialMode::Combiner) {
            // An expression that shrank to a single picture has no step to light it.
            desc.combinerLightsFirst = !wholeMixLit && (desc.combinerExprRef < 0 ||
                                                        desc.combinerExprRef >= urgl::kExprNodeBase);
            desc.ignoreVertexAlpha = wholeMixLit;
        }
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
        if (desc.mode == urgl::MaterialMode::Combiner) {
            SidecarState sideState{};
            iniAlphaCutout = ApplySidecarPbr(backend, sidecars, diffuse, false,
                                             rootMod.colorModAlphaBlend, desc, sideState, false);
            ApplySidecarDiffuse(backend, sideState, desc, rootMod, iniAlphaCutout, false);
        }
    } else if (IsMat(base, MT_BitmapMaterial | MT_Texture, &UBitmapMaterialClass) ||
               ClassIsA(reinterpret_cast<const UObject*>(base), &UTextureClass) ||
               ClassIsA(reinterpret_cast<const UObject*>(base), &UCubemapClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        ResolvedBitmap diffuse{};
        ResolveStage(backend, base, viewport, timeSeconds, &rootMod, desc.stages[0], nullptr,
                     nullptr, nullptr, {}, &diffuse);
        // Stock reads a texture's detail and flags only when no FinalBlend is around it (0x2e121).
        const bool ownRules = !rootMod.hasFinalBlend;
        ResolveDetail(backend, {nullptr, base, diffuse.head, &rootMod, detailTextures && ownRules},
                      viewport, timeSeconds, desc, detailCoords);
        bool texMasked = false;
        if (IsTexture(base)) {
            // bit 0 = bMasked, bit 1 = bAlphaTexture, bit 2 = bTwoSided.
            // Verified against OpenGLDrv.so SetSimpleMaterial (0x2e383..0x2ec65):
            // bMasked takes precedence over bAlphaTexture, and both keep ZWrite=true.
            const DWORD texFlags = ReadOffset<DWORD>(base, kUTextureFlagsOffset);
            if (texFlags & 0x01u) {
                texMasked = true;
                desc.alphaTest = true;
                desc.alphaRef = 127;
            } else if (texFlags & 0x02u) {
                desc.blendMode = urgl::BlendMode::AlphaBlend;
                desc.alphaTest = true;
                desc.alphaRef = 0;
            }
            if ((texFlags & 0x04u) && !rootMod.hasColorMod) {
                desc.twoSided = true;
            }
        }
        applySimpleOpacity(false);
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            if (!texMasked) desc.zWrite = false;
        }
        SidecarState sideState{};
        iniAlphaCutout = ApplySidecarPbr(backend, sidecars, diffuse, false,
                                         rootMod.colorModAlphaBlend, desc, sideState);
        ApplySidecarDiffuse(backend, sideState, desc, rootMod, iniAlphaCutout, false);
    } else if (IsMat(base, MT_ConstantMaterial, &UConstantMaterialClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        desc.useConstantColor = true;
        desc.constantColor = FColorToColor4f(ConstantMaterialGetColor(base, timeSeconds));
        applySimpleOpacity(false);
        if (rootMod.colorModAlphaBlend) {
            desc.blendMode = urgl::BlendMode::AlphaBlend;
            desc.zWrite = false;
        }
    } else if (IsMat(base, MT_VertexColor, &UVertexColorClass)) {
        desc.mode = urgl::MaterialMode::Simple;
        desc.useVertexColor = true;
        desc.vertexColorIsLight = false; // here it is the picture
        applySimpleOpacity(true);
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
            ResolvedBitmap layerBitmap{};
            ResolveStage(backend, layerTex, viewport, timeSeconds, &layerMod, desc.stages[0],
                         nullptr, nullptr, nullptr, {}, &layerBitmap);
            if (alphaWeight) {
                ResolveStage(backend, alphaWeight, viewport, timeSeconds, nullptr, desc.stages[1],
                             nullptr, nullptr, nullptr);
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
            // Sidecar PBR (_N/_R/_S/_M/_A/_E) per terrain layer; keep alpha weight blending intact.
            SidecarState sideState{};
            iniAlphaCutout = ApplySidecarPbr(backend, sidecars, layerBitmap, false, true, desc,
                                             sideState);
            ApplySidecarDiffuse(backend, sideState, desc, rootMod, iniAlphaCutout, false);
        } else {
            desc.mode = urgl::MaterialMode::Simple;
            desc.useVertexColor = true;
        }
    } else if (IsMat(base, MT_ParticleMaterial, &UParticleMaterialClass)) {
        desc.mode = urgl::MaterialMode::Particle;
        desc.useVertexColor = true;
        desc.unlit = true;
        desc.softParticle = true;
        UMaterial* bitmapMat = ReadOffset<UMaterial*>(base, kUParticleMaterialBitmapMaterialOffset);
        if (bitmapMat) {
            ResolveStage(backend, bitmapMat, viewport, timeSeconds, &rootMod, desc.stages[0],
                         nullptr, nullptr, nullptr);
        }
        if (ReadOffset<UBOOL>(base, kUParticleMaterialBlendFramesOffset) != 0) {
            // USpriteEmitter puts the next frame of the sprite sheet in the second UV set.
            desc.particleBlendFrames = true;
            desc.stages[1] = desc.stages[0];
            desc.stages[1].coordSource = 1;
        }
        desc.particleTintFromGlobal =
            ReadOffset<UBOOL>(base, kUParticleMaterialUseTFactorOffset) != 0;
        desc.blendMode =
            MapParticleBlending(ReadOffset<INT>(base, kUParticleMaterialBlendingOffset));
        desc.twoSided =
            desc.twoSided || (ReadOffset<UBOOL>(base, kUParticleMaterialRenderTwoSidedOffset) != 0);
        desc.alphaTest = (ReadOffset<UBOOL>(base, kUParticleMaterialAlphaTestOffset) != 0);
        desc.alphaRef = ReadOffset<BYTE>(base, kUParticleMaterialAlphaRefOffset);
        desc.zTest = (ReadOffset<UBOOL>(base, kUParticleMaterialZTestOffset) != 0);
        desc.zWrite = (ReadOffset<UBOOL>(base, kUParticleMaterialZWriteOffset) != 0);
    } else if (IsMat(base, MT_ProjectorMaterial, &UProjectorMaterialClass)) {
        // Verified against OpenGLDrv.so SetProjectorMaterial (offsets and flags in the ABI header).
        // Vertex shader multiplies worldPos by uTexMatrix[i] for TCS_ProjectorCoords (12),
        // matching row-vector v_local * LocalToWorld * Matrix.
        UMaterial* projectedMat =
            ReadOffset<UMaterial*>(base, kUProjectorMaterialProjectedOffset);
        UMaterial* gradientMat = ReadOffset<UMaterial*>(base, kUProjectorMaterialGradientOffset);
        const BYTE fbBlend =
            ReadOffset<BYTE>(base, kUProjectorMaterialFrameBufferBlendingOffset);
        const FMatrix projMat = ReadOffset<FMatrix>(base, kUProjectorMaterialMatrixOffset);
        const FMatrix gradMat =
            ReadOffset<FMatrix>(base, kUProjectorMaterialGradientMatrixOffset);
        const DWORD projFlags = ReadOffset<DWORD>(base, kUProjectorMaterialFlagsOffset);
        const bool isProjected = (projFlags & kProjectorFlagProjected) != 0;
        const bool hasGradient = (projFlags & kProjectorFlagGradient) != 0;
        const bool onBackfaces = (projFlags & kProjectorFlagOnBackfaces) != 0;
        const bool isStaticProjector = (projFlags & kProjectorFlagStatic) != 0;
        const ProjectorSurface surface = ReadProjectorSurface(
            ReadOffset<UMaterial*>(base, kUProjectorMaterialBaseMaterialOffset), timeSeconds);

        desc.mode = urgl::MaterialMode::Projector;
        desc.unlit = true;
        desc.useVertexColor = false;
        desc.zWrite = false;
        desc.zTest = true;
        desc.twoSided = desc.twoSided || surface.twoSided ||
                        (projFlags & kProjectorFlagTwoSided) != 0;
        // The engine bakes the facing into the vertex fade of a static projector's batch.
        desc.projectorFacingFade = !isStaticProjector && !onBackfaces;
        if (fbBlend == 2) desc.blendMode = urgl::BlendMode::AlphaBlend;
        else if (fbBlend == 3) desc.blendMode = urgl::BlendMode::Additive;
        else desc.blendMode = urgl::BlendMode::Modulate;

        ModifierAccum projMod{};
        bool wholePicture = true; // stage 0 alone shows all of the projected material
        if (projectedMat) {
            // A static projector's vertices already carry projected coordinates in UV0.
            projMod.hasTexMod = true;
            if (isStaticProjector) {
                // OpenGLDrv.so SetProjectorMaterial (0x30e2a) unconditionally enables projective
                // UV division for bStaticProjector: static projector streams always pack (u*q,v*q,q)
                // in TexCoord0 even when bProjected (bit 0) is cleared.
                projMod.coordSource = 0;
                projMod.projected = true;
                projMod.texCoordCount = 3;
                projMod.texMatrix = urgl::Mat4::Identity();
            } else {
                projMod.coordSource = kTexCoordSourceProjectorCoords;
                projMod.projected = isProjected;
                projMod.texCoordCount = isProjected ? 3 : 2;
                std::memcpy(projMod.texMatrix.m, &projMat, sizeof(projMod.texMatrix.m));
            }
            ModifierAccum ignored{};
            wholePicture =
                !IsMat(UnwrapModifiers(projectedMat, timeSeconds, ignored), MT_Combiner,
                       &UCombinerClass);
            ResolveStage(backend, projectedMat, viewport, timeSeconds, &projMod, desc.stages[0],
                         nullptr, nullptr, nullptr);
            // Inner TexModifiers must not replace the projector's coordinate setup.
            desc.stages[0].coordSource = projMod.coordSource;
            desc.stages[0].projected = projMod.projected;
            desc.stages[0].texCoordCount = projMod.texCoordCount;
        }
        if (!isStaticProjector && hasGradient && gradientMat) {
            ModifierAccum gradMod{};
            gradMod.hasTexMod = true;
            gradMod.coordSource = kTexCoordSourceProjectorCoords;
            gradMod.projected = false;
            std::memcpy(gradMod.texMatrix.m, &gradMat, sizeof(gradMod.texMatrix.m));
            ResolveStage(backend, gradientMat, viewport, timeSeconds, &gradMod, desc.stages[1],
                         nullptr, nullptr, nullptr);
            desc.stages[1].coordSource = kTexCoordSourceProjectorCoords;
            desc.stages[1].projected = false;
            desc.stages[1].texCoordCount = 2;
        }
        // The surface's own UVs: a static batch carries them in UV1, a moving projector redraws
        // the surface itself.
        const std::int32_t surfaceUv = isStaticProjector ? 1 : 0;
        if (surface.mask && (isStaticProjector || (projFlags & kProjectorFlagOnAlpha) != 0)) {
            ResolveStage(backend, surface.mask, viewport, timeSeconds, nullptr, desc.stages[2],
                         nullptr, nullptr, nullptr);
            // Stock drops the texture modifiers of the mask.
            desc.stages[2].coordSource = surfaceUv;
            desc.stages[2].projected = false;
            desc.stages[2].texCoordCount = 2;
            desc.stages[2].texMatrix = urgl::Mat4::Identity();
        }
        ExprCompiler expr{backend, viewport, timeSeconds, desc, base};
        const BYTE baseBlend = ReadOffset<BYTE>(base, kUProjectorMaterialMaterialBlendingOffset);
        if (surface.diffuse &&
            (baseBlend == urgl::kProjectorBaseModulate2X ||
             baseBlend == urgl::kProjectorBaseAlphaBlend)) {
            ModifierAccum surfaceMod{};
            surfaceMod.hasTexMod = true;
            surfaceMod.coordSource = surfaceUv;
            desc.diffuseExprRef = CompileMaterialExpr(expr, surface.diffuse, &surfaceMod);
            if (desc.diffuseExprRef >= 0) desc.projectorBaseBlend = baseBlend;
        }
        if (!wholePicture) {
            // Water caustics multiply two moving pictures.
            desc.combinerExprRef = CompileMaterialExpr(expr, projectedMat, &projMod);
        }
        WarnExprOverflow(expr);
        // Stock always applies the vertex fade to a plain picture. Its longer combiner chains skip
        // it with bProjectOnBackfaces, unless there is a gradient in the fade.
        const bool plainPicture =
            wholePicture && desc.projectorBaseBlend == urgl::kProjectorBaseNone;
        desc.useVertexColor =
            isStaticProjector && (plainPicture || hasGradient || !onBackfaces);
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
        // Replaces the TwoSided flag of a texture or shader (ApplyFinalBlend, 0x36c10).
        desc.twoSided = rootMod.fbTwoSided || rootMod.colorModTwoSided;
        // FinalBlend states its own alpha rules; only an explicit INI cutout survives it.
        if (!iniAlphaCutout) desc.alphaCutout = 0.0f;
    }

    PlaceDetailCoords(detailCoords, desc);
    if (backend.TracingDraws()) {
        std::string package, name;
        if (ReadObjectPackageAndName(material, package, name)) {
            backend.TraceNote(("material " + package + "." + name).c_str());
        }
    }
    return desc;
}

// The numbers of the stock SetLight (OpenGLDrv.so v3374 0x43140, the same in both Windows drivers).
// Stock does not use the engine's light curve itself: it takes the curve at the near and the far
// side of the lit mesh and lets OpenGL fade the light between them as 1 / (constant + slope * d).
urgl::LightDesc TranslateLight(const FDynamicLight* light, float scale,
                               const urgl::LitSphere& litSphere) {
    urgl::LightDesc desc{};
    if (!light) return desc;
    const BYTE effect = LightEffectOf(light);
    const float radius = light->Radius;
    float brightness = light->Alpha * scale;
    desc.position = {light->Position.X, light->Position.Y, light->Position.Z};
    if (effect == LE_Sunlight) {
        brightness *= 2.25f;
        desc.directional = true;
        // The shader negates this to get the way to the light.
        desc.direction = {light->Direction.X, light->Direction.Y, light->Direction.Z};
    } else if (!(radius > 0.0f) || !std::isfinite(radius)) {
        return desc;
    } else if (effect == LE_QuadraticNonIncidence || litSphere.radius == -1.0f) {
        desc.quadratic = true;
        desc.fadeConstant = effect == LE_QuadraticNonIncidence ? 0.0f : 1.0f;
        desc.fadeSlope = 8.0f / (radius * radius);
    } else {
        brightness *= 1.25f;
        if (effect == LE_StaticSpot || effect == LE_Spotlight) {
            const float cone = ReadOffset<BYTE>(light->Actor, kActorLightConeOffset) / 256.0f;
            desc.spotCosCutoff = std::cos(cone * (3.14159265358979323846f / 2.0f));
            desc.direction = {light->Direction.X, light->Direction.Y, light->Direction.Z};
        }
        const auto curve = [radius](float distance) {
            const float t = distance / radius;
            return 2.0f * (1.0f - 3.0f * t * t + 2.0f * t * t * t);
        };
        const float x = litSphere.center.x - desc.position.x;
        const float y = litSphere.center.y - desc.position.y;
        const float z = litSphere.center.z - desc.position.z;
        const float distance = std::max(0.1f, std::sqrt(x * x + y * y + z * z));
        if (!std::isfinite(litSphere.radius + x + y + z)) return desc;
        const float nearSide =
            std::clamp(distance - litSphere.radius, 0.1f * radius, 0.95f * radius);
        const float farSide =
            std::clamp(distance + litSphere.radius, 0.05f * radius, 0.9f * radius);
        const float nearFade = 1.0f / curve(nearSide);
        const float farFade = 1.0f / curve(farSide);
        if (std::fabs(nearFade - farFade) < 1e-8f) {
            desc.fadeConstant = nearFade;
        } else {
            const float slope = (farFade - nearFade) / (farSide - nearSide);
            desc.fadeConstant = std::max(0.01f, nearFade - slope * nearSide);
            desc.fadeSlope = std::max(0.0f, (nearFade - desc.fadeConstant) / nearSide);
        }
    }
    if (effect == LE_Negative) brightness = -brightness;
    desc.color = {light->ColorR * brightness, light->ColorG * brightness,
                  light->ColorB * brightness};
    desc.enabled = true;
    return desc;
}

} // namespace urgl_linux
