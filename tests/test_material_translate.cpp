// Standalone unit tests for urgl_linux::TranslateMaterial against stub UE2 objects and fake GL.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "../src/abi/linux_3374/material_translate.h"
#include "test_temp_dir.h"

extern "C" {
alignas(16) BYTE gStubUModifierClass[kUClassStorage] __asm__("_ZN9UModifier18PrivateStaticClassE"){};
alignas(16) BYTE gStubUTexModifierClass[kUClassStorage] __asm__("_ZN12UTexModifier18PrivateStaticClassE"){};
alignas(16) BYTE gStubUFinalBlendClass[kUClassStorage] __asm__("_ZN11UFinalBlend18PrivateStaticClassE"){};
alignas(16) BYTE gStubUColorModifierClass[kUClassStorage] __asm__("_ZN14UColorModifier18PrivateStaticClassE"){};
alignas(16) BYTE gStubUOpacityModifierClass[kUClassStorage] __asm__("_ZN16UOpacityModifier18PrivateStaticClassE"){};
alignas(16) BYTE gStubUShaderClass[kUClassStorage] __asm__("_ZN7UShader18PrivateStaticClassE"){};
alignas(16) BYTE gStubUCombinerClass[kUClassStorage] __asm__("_ZN9UCombiner18PrivateStaticClassE"){};
alignas(16) BYTE gStubUBitmapMaterialClass[kUClassStorage] __asm__("_ZN15UBitmapMaterial18PrivateStaticClassE"){};
alignas(16) BYTE gStubUTextureClass[kUClassStorage] __asm__("_ZN8UTexture18PrivateStaticClassE"){};
alignas(16) BYTE gStubUCubemapClass[kUClassStorage] __asm__("_ZN8UCubemap18PrivateStaticClassE"){};
alignas(16) BYTE gStubUConstantMaterialClass[kUClassStorage] __asm__("_ZN17UConstantMaterial18PrivateStaticClassE"){};
alignas(16) BYTE gStubUVertexColorClass[kUClassStorage] __asm__("_ZN12UVertexColor18PrivateStaticClassE"){};
alignas(16) BYTE gStubUTerrainMaterialClass[kUClassStorage] __asm__("_ZN16UTerrainMaterial18PrivateStaticClassE"){};
alignas(16) BYTE gStubUParticleMaterialClass[kUClassStorage] __asm__("_ZN17UParticleMaterial18PrivateStaticClassE"){};
alignas(16) BYTE gStubUProjectorMaterialClass[kUClassStorage] __asm__("_ZN18UProjectorMaterial18PrivateStaticClassE"){};
FArray gStubFNameNames __asm__("_ZN5FName5NamesE"){};
}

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
using namespace urgl_linux;

constexpr std::size_t kStubMatSize = 0x180;
constexpr std::size_t kStubExtraPtrOffset = 0x140;
constexpr std::size_t kStubExtraColorOffset = 0x148;

template <typename T>
void WriteOffset(void* base, std::size_t offset, const T& value) {
    std::memcpy(static_cast<BYTE*>(base) + offset, &value, sizeof(T));
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// Minimal fake GL for UrGLBackend::Init and UploadTexture2D.
GLuint gNextGlId = 1;

void Noop() {}
const GLubyte* FakeGetString(GLenum) { return reinterpret_cast<const GLubyte*>("fake"); }
const GLubyte* FakeGetStringi(GLenum, GLuint) { return nullptr; }
void FakeGetIntegerv(GLenum name, GLint* out) {
    *out = (name == GL_MAJOR_VERSION) ? 4 : (name == GL_MAX_SAMPLES) ? 8 : (name == GL_NUM_EXTENSIONS) ? 0 : 6;
}
void FakeGetFloatv(GLenum, GLfloat* out) { *out = 0.0f; }
GLenum FakeCheckFramebufferStatus(GLenum) { return GL_FRAMEBUFFER_COMPLETE; }
void FakeGenIds(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) out[i] = gNextGlId++;
}
GLuint FakeCreateShader(GLenum) { return gNextGlId++; }
GLuint FakeCreateProgram() { return gNextGlId++; }
void FakeGetShaderiv(GLuint, GLenum pname, GLint* out) {
    *out = (pname == GL_COMPILE_STATUS) ? 1 : 0;
}
void FakeGetProgramiv(GLuint, GLenum pname, GLint* out) {
    *out = (pname == GL_LINK_STATUS) ? 1 : 0;
}
GLint FakeGetUniformLocation(GLuint, const GLchar*) { return 1; }

void* FakeProc(const char* name) {
    const auto is = [name](const char* n) { return std::strcmp(name, n) == 0; };
    if (is("glGetString")) return reinterpret_cast<void*>(&FakeGetString);
    if (is("glGetStringi")) return reinterpret_cast<void*>(&FakeGetStringi);
    if (is("glGetIntegerv")) return reinterpret_cast<void*>(&FakeGetIntegerv);
    if (is("glGetFloatv")) return reinterpret_cast<void*>(&FakeGetFloatv);
    if (is("glCheckFramebufferStatus")) return reinterpret_cast<void*>(&FakeCheckFramebufferStatus);
    if (is("glGenBuffers") || is("glGenVertexArrays") || is("glGenFramebuffers") ||
        is("glGenRenderbuffers") || is("glGenTextures") || is("glGenSamplers")) {
        return reinterpret_cast<void*>(&FakeGenIds);
    }
    if (is("glCreateShader")) return reinterpret_cast<void*>(&FakeCreateShader);
    if (is("glCreateProgram")) return reinterpret_cast<void*>(&FakeCreateProgram);
    if (is("glGetShaderiv")) return reinterpret_cast<void*>(&FakeGetShaderiv);
    if (is("glGetProgramiv")) return reinterpret_cast<void*>(&FakeGetProgramiv);
    if (is("glGetUniformLocation")) return reinterpret_cast<void*>(&FakeGetUniformLocation);
    return reinterpret_cast<void*>(&Noop);
}

void Quiet(const char*) {}

struct FakeTexture : FTexture {
    QWORD cacheId = 0;
    INT revision = 1;
    INT width = 4;
    INT height = 4;
    std::uint8_t bgra[4]{128, 128, 128, 255};

    QWORD GetCacheId() override { return cacheId; }
    INT GetRevision() override { return revision; }
    FBaseTexture* GetBaseTextureInterface() override { return this; }
    FCubemap* GetCubemapInterface() override { return nullptr; }
    FTexture* GetTextureInterface() override { return this; }
    FCompositeTexture* GetCompositeTextureInterface() override { return nullptr; }
    FRenderTarget* GetRenderTargetInterface() override { return nullptr; }
    INT GetWidth() override { return width; }
    INT GetHeight() override { return height; }
    INT GetFirstMip() override { return 0; }
    INT GetNumMips() override { return 1; }
    ETextureFormat GetFormat() override { return TEXF_RGBA8; }
    ETexClampMode GetUClamp() override { return TC_Wrap; }
    ETexClampMode GetVClamp() override { return TC_Wrap; }
    void* GetRawTextureData(INT) override { return nullptr; }
    void GetTextureData(INT, void* dest, INT destStride, ETextureFormat, UBOOL) override {
        auto* out = static_cast<std::uint8_t*>(dest);
        for (INT y = 0; y < height; ++y) {
            for (INT x = 0; x < width; ++x) {
                std::memcpy(out + y * destStride + x * 4, bgra, 4);
            }
        }
    }
    void UnloadRawTextureData(INT) override {}
    UTexture* GetUTexture() override { return nullptr; }
    UBOOL IsValidMip(INT mip) override { return mip == 0 ? 1 : 0; }
};

void StubPreSet(UMaterial*, FLOAT) {}
UMaterial* StubCheckFallback(UMaterial*) { return nullptr; }
FBaseTexture* StubGetRenderInterface(UMaterial* mat) {
    return ReadOffset<FBaseTexture*>(mat, kStubExtraPtrOffset);
}
UMaterial* StubBitmapGet(UMaterial* mat, double, UViewport*) { return mat; }
FColor StubConstantGetColor(UMaterial* mat, FLOAT) {
    return ReadOffset<FColor>(mat, kStubExtraColorOffset);
}

void* gBaseVtbl[48]{};
void* gBitmapVtbl[48]{};
void* gConstVtbl[48]{};

void InitVtables() {
    auto initCommon = [](void** vtbl) {
        std::memset(vtbl, 0, sizeof(void*) * 48);
        vtbl[kUMaterialPreSetMaterialSlot] = reinterpret_cast<void*>(&StubPreSet);
        vtbl[kUMaterialCheckFallbackSlot] = reinterpret_cast<void*>(&StubCheckFallback);
    };
    initCommon(gBaseVtbl);
    initCommon(gBitmapVtbl);
    gBitmapVtbl[kUBitmapGetRenderInterfaceSlot] = reinterpret_cast<void*>(&StubGetRenderInterface);
    gBitmapVtbl[kUBitmapGetSlot] = reinterpret_cast<void*>(&StubBitmapGet);
    initCommon(gConstVtbl);
    gConstVtbl[kUConstantMaterialGetColorSlot] = reinterpret_cast<void*>(&StubConstantGetColor);
}

struct StubMat {
    alignas(16) BYTE mem[kStubMatSize]{};

    StubMat(void** vtbl, DWORD matType, void* cls = nullptr) {
        WriteOffset<void*>(mem, 0, vtbl);
        WriteOffset<DWORD>(mem, kUMaterialTypeOffset, matType);
        WriteOffset<void*>(mem, kUObjectClassOffset, cls);
    }

    UMaterial* Ptr() { return reinterpret_cast<UMaterial*>(mem); }
};

StubMat MakeTexture(FakeTexture& tex, DWORD matType = MT_Texture, void* cls = gStubUTextureClass) {
    StubMat m(gBitmapVtbl, matType, cls);
    WriteOffset<FBaseTexture*>(m.mem, kStubExtraPtrOffset, &tex);
    return m;
}

StubMat MakeConstant(FColor c) {
    StubMat m(gConstVtbl, MT_ConstantMaterial, gStubUConstantMaterialClass);
    WriteOffset<FColor>(m.mem, kStubExtraColorOffset, c);
    return m;
}

StubMat MakeVertexColor() {
    return StubMat(gBaseVtbl, MT_VertexColor, gStubUVertexColorClass);
}

StubMat MakeFinalBlend(UMaterial* inner, BYTE blending, DWORD flags = 0x03u, BYTE alphaRef = 0) {
    StubMat m(gBaseVtbl, MT_FinalBlend, gStubUFinalBlendClass);
    WriteOffset<UMaterial*>(m.mem, kUModifierMaterialOffset, inner);
    WriteOffset<BYTE>(m.mem, kUFinalBlendFrameBufferBlendingOffset, blending);
    WriteOffset<DWORD>(m.mem, kUFinalBlendFlagsOffset, flags);
    WriteOffset<BYTE>(m.mem, kUFinalBlendAlphaRefOffset, alphaRef);
    return m;
}

StubMat MakeColorMod(UMaterial* inner, FColor c, DWORD flags = 0) {
    StubMat m(gBaseVtbl, MT_ColorModifier, gStubUColorModifierClass);
    WriteOffset<UMaterial*>(m.mem, kUModifierMaterialOffset, inner);
    WriteOffset<FColor>(m.mem, kUColorModifierColorOffset, c);
    WriteOffset<DWORD>(m.mem, kUColorModifierFlagsOffset, flags);
    return m;
}

StubMat MakeOpacityMod(UMaterial* inner, UMaterial* opacity, DWORD flags = 0) {
    StubMat m(gBaseVtbl, MT_OpacityModifier, gStubUOpacityModifierClass);
    WriteOffset<UMaterial*>(m.mem, kUModifierMaterialOffset, inner);
    WriteOffset<UMaterial*>(m.mem, kUOpacityModifierOpacityOffset, opacity);
    WriteOffset<DWORD>(m.mem, kUOpacityModifierFlagsOffset, flags);
    return m;
}

StubMat MakeCombiner(BYTE op, BYTE ao, UMaterial* m1, UMaterial* m2, UMaterial* mask = nullptr,
                     DWORD flags = 0) {
    StubMat m(gBaseVtbl, MT_Combiner, gStubUCombinerClass);
    WriteOffset<BYTE>(m.mem, kUCombinerCombineOperationOffset, op);
    WriteOffset<BYTE>(m.mem, kUCombinerAlphaOperationOffset, ao);
    WriteOffset<UMaterial*>(m.mem, kUCombinerMaterial1Offset, m1);
    WriteOffset<UMaterial*>(m.mem, kUCombinerMaterial2Offset, m2);
    WriteOffset<UMaterial*>(m.mem, kUCombinerMaskOffset, mask);
    WriteOffset<DWORD>(m.mem, kUCombinerFlagsOffset, flags);
    return m;
}

StubMat MakeShader(UMaterial* diffuse, UMaterial* opacity = nullptr, UMaterial* spec = nullptr,
                   UMaterial* specMask = nullptr, UMaterial* selfIllum = nullptr,
                   DWORD flags = 0) {
    StubMat m(gBaseVtbl, MT_Shader, gStubUShaderClass);
    WriteOffset<UMaterial*>(m.mem, kUShaderDiffuseOffset, diffuse);
    WriteOffset<UMaterial*>(m.mem, kUShaderOpacityOffset, opacity);
    WriteOffset<UMaterial*>(m.mem, kUShaderSpecularOffset, spec);
    WriteOffset<UMaterial*>(m.mem, kUShaderSpecularityMaskOffset, specMask);
    WriteOffset<UMaterial*>(m.mem, kUShaderSelfIlluminationOffset, selfIllum);
    WriteOffset<DWORD>(m.mem, kUShaderFlagsOffset, flags);
    return m;
}

void TestVertexColorDetection(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex1{};
    tex1.cacheId = 0x1001;
    FakeTexture tex2{};
    tex2.cacheId = 0x1002;
    FakeTexture tex3{};
    tex3.cacheId = 0x1003;
    FakeTexture tex4{};
    tex4.cacheId = 0x1004;
    StubMat t1 = MakeTexture(tex1);
    StubMat t2 = MakeTexture(tex2);
    StubMat t3 = MakeTexture(tex3);
    StubMat t4 = MakeTexture(tex4);
    StubMat vcol = MakeVertexColor();

    // Linear nested UVertexColor inside UShader diffuse combiner.
    StubMat comb = MakeCombiner(2, 3, t1.Ptr(), vcol.Ptr());
    StubMat sh = MakeShader(comb.Ptr());
    MaterialDesc desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.diffuseExprRef >= kExprNodeBase);
    CHECK(desc.exprUsesVertexColorRgb);
    CHECK(desc.exprUsesVertexColorAlpha);

    // Direct UVertexColor as UShader diffuse.
    StubMat shDirect = MakeShader(vcol.Ptr());
    desc = TranslateMaterial(backend, sidecars, shDirect.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.diffuseExprRef == kExprVertexColor);
    CHECK(desc.exprUsesVertexColorRgb);
    CHECK(desc.exprUsesVertexColorAlpha);

    // Diamond DAG with nested UVertexColor (shared leaf referenced on 3 paths).
    StubMat leafVc = MakeCombiner(2, 3, t1.Ptr(), vcol.Ptr());
    StubMat mid1 = MakeCombiner(3, 3, leafVc.Ptr(), t2.Ptr());
    StubMat mid2 = MakeCombiner(4, 3, leafVc.Ptr(), t3.Ptr());
    StubMat topVc = MakeCombiner(5, 3, mid1.Ptr(), mid2.Ptr(), leafVc.Ptr());
    desc = TranslateMaterial(backend, sidecars, topVc.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Combiner);
    CHECK(desc.combinerExprRef >= kExprNodeBase);
    CHECK(desc.exprUsesVertexColorRgb);
    CHECK(desc.exprUsesVertexColorAlpha);

    // Same diamond DAG without UVertexColor (must not falsely report vertex color or overflow).
    StubMat leafNoVc = MakeCombiner(2, 3, t1.Ptr(), t4.Ptr());
    StubMat midNo1 = MakeCombiner(3, 3, leafNoVc.Ptr(), t2.Ptr());
    StubMat midNo2 = MakeCombiner(4, 3, leafNoVc.Ptr(), t3.Ptr());
    StubMat topNoVc = MakeCombiner(5, 3, midNo1.Ptr(), midNo2.Ptr(), leafNoVc.Ptr());
    desc = TranslateMaterial(backend, sidecars, topNoVc.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Combiner);
    CHECK(desc.combinerExprRef >= kExprNodeBase);
    CHECK(!desc.exprUsesVertexColorRgb);
    CHECK(!desc.exprUsesVertexColorAlpha);

    // SelfIllumination does not multiply by lighting; must not clear diffuse vertex color.
    StubMat shSelf = MakeShader(t1.Ptr(), nullptr, nullptr, nullptr, vcol.Ptr());
    desc = TranslateMaterial(backend, sidecars, shSelf.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.selfIllumExprRef == kExprVertexColor);
    CHECK(!desc.exprUsesVertexColorRgb);
    CHECK(!desc.exprUsesVertexColorAlpha);

    // Specular only multiplies by lighting when performLightingOnSpecular (bit 3) is set.
    StubMat shSpecUnlit = MakeShader(t1.Ptr(), nullptr, vcol.Ptr(), nullptr, nullptr, 0);
    desc = TranslateMaterial(backend, sidecars, shSpecUnlit.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.specularExprRef == kExprVertexColor);
    CHECK(!desc.exprUsesVertexColorRgb);
    CHECK(!desc.exprUsesVertexColorAlpha);

    StubMat shSpecLit = MakeShader(t1.Ptr(), nullptr, vcol.Ptr(), nullptr, nullptr, 0x08u);
    desc = TranslateMaterial(backend, sidecars, shSpecLit.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.specularExprRef == kExprVertexColor);
    CHECK(desc.exprUsesVertexColorRgb);
    CHECK(!desc.exprUsesVertexColorAlpha);
}

void TestConstantDiffuseWithOpacityExpr(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex{};
    tex.cacheId = 0x2001;
    StubMat t1 = MakeTexture(tex);
    StubMat diffConst = MakeConstant(FColor{50, 100, 200, 255}); // B=50, G=100, R=200, A=255
    StubMat opacityExpr = MakeColorMod(t1.Ptr(), FColor{255, 255, 255, 128});
    StubMat sh = MakeShader(diffConst.Ptr(), opacityExpr.Ptr());

    const MaterialDesc desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Shader);
    CHECK(!desc.useConstantColor);
    CHECK(desc.diffuseExprRef >= kExprNodeBase);
    CHECK((desc.legacySlotMask & (1u << 1)) == 0);

    const CombineNode& node = desc.combineNodes[desc.diffuseExprRef - kExprNodeBase];
    CHECK(node.alphaOp == AlphaOp::UseAlphaMat2);
    CHECK(node.arg1 >= kExprConstBase &&
          node.arg1 < kExprConstBase + static_cast<int>(kMaxExtraConstColors));
    const Color4f& col = desc.extraConstColors[node.arg1 - kExprConstBase];
    CHECK(Near(col.r, 200.0f / 255.0f) && Near(col.g, 100.0f / 255.0f) &&
          Near(col.b, 50.0f / 255.0f) && Near(col.a, 1.0f));
}

void TestResolveStageAndOpacityStage(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex1{};
    tex1.cacheId = 0x3001;
    FakeTexture tex2{};
    tex2.cacheId = 0x3002;
    FakeTexture tex3{};
    tex3.cacheId = 0x3003;
    StubMat t1 = MakeTexture(tex1);
    StubMat t2 = MakeTexture(tex2);
    StubMat t3 = MakeTexture(tex3);

    // CO_Use_ColorFromMaterial2 (op=1) selects m2 even when m1 is also populated.
    StubMat combM2 = MakeCombiner(1, 3, t1.Ptr(), t2.Ptr());
    StubMat shM2 = MakeShader(t1.Ptr(), nullptr, nullptr, combM2.Ptr());
    MaterialDesc desc = TranslateMaterial(backend, sidecars, shM2.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[3].isValid && desc.stages[3].texCacheId == tex2.cacheId);

    // CO_Use_ColorFromMask (op=7) selects mask.
    StubMat combMask = MakeCombiner(7, 3, t1.Ptr(), t2.Ptr(), t3.Ptr());
    StubMat shMask = MakeShader(t1.Ptr(), nullptr, nullptr, combMask.Ptr());
    desc = TranslateMaterial(backend, sidecars, shMask.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[3].isValid && desc.stages[3].texCacheId == tex3.cacheId);

    // CO_Use_ColorFromMaterial1 (op=0) selects m1.
    StubMat combM1 = MakeCombiner(0, 3, t1.Ptr(), t2.Ptr());
    StubMat shM1 = MakeShader(t2.Ptr(), nullptr, nullptr, combM1.Ptr());
    desc = TranslateMaterial(backend, sidecars, shM1.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[3].isValid && desc.stages[3].texCacheId == tex1.cacheId);

    // Opacity expression with constant leaf must not pre-occupy stage 1; Specular expression reuses it.
    StubMat cRed = MakeConstant(FColor{0, 0, 255, 128});
    StubMat opComb = MakeCombiner(0, 3, cRed.Ptr(), nullptr);
    StubMat specComb = MakeCombiner(2, 3, t2.Ptr(), t3.Ptr());
    StubMat shNoWaste = MakeShader(t1.Ptr(), opComb.Ptr(), specComb.Ptr());
    desc = TranslateMaterial(backend, sidecars, shNoWaste.Ptr(), nullptr, 0.0f, false);
    CHECK(!desc.stages[1].hasConstColor);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == tex2.cacheId);
}

void TestDetailOnTextureSubclass(UrGLBackend& backend, SidecarStore& sidecars) {
    alignas(16) BYTE customTexClass[kUClassStorage]{};
    WriteOffset<void*>(customTexClass, kUClassSuperClassOffset, gStubUTextureClass);

    FakeTexture baseTex{};
    baseTex.cacheId = 0x4001;
    FakeTexture normalTex{};
    normalTex.cacheId = 0x4002;
    normalTex.bgra[0] = 255; // B
    normalTex.bgra[1] = 128; // G
    normalTex.bgra[2] = 128; // R
    normalTex.bgra[3] = 255; // A

    StubMat normMat = MakeTexture(normalTex);
    // MT_BitmapMaterial without MT_Texture, deriving from UTextureClass.
    StubMat subTex = MakeTexture(baseTex, MT_BitmapMaterial, customTexClass);
    WriteOffset<UMaterial*>(subTex.mem, kUTextureDetailOffset, normMat.Ptr());
    WriteOffset<FLOAT>(subTex.mem, kUTextureDetailScaleOffset, 1.0f);

    const MaterialDesc desc =
        TranslateMaterial(backend, sidecars, subTex.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.hasNormalMap);
    CHECK(desc.normalMapCacheId == normalTex.cacheId);
}

void TestSimpleOpacityExprOverride(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex1{};
    tex1.cacheId = 0x5001;
    FakeTexture tex2{};
    tex2.cacheId = 0x5002;
    StubMat t1 = MakeTexture(tex1);
    StubMat t2 = MakeTexture(tex2);
    StubMat opExpr = MakeColorMod(t2.Ptr(), FColor{255, 255, 255, 128});

    // UTexture base + expression opacity override routes through ExprCompiler.
    StubMat wrappedTex = MakeOpacityMod(t1.Ptr(), opExpr.Ptr());
    MaterialDesc desc =
        TranslateMaterial(backend, sidecars, wrappedTex.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Shader);
    CHECK(desc.diffuseExprRef >= kExprNodeBase);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(!desc.zWrite);
    CHECK((desc.legacySlotMask & (1u << 1)) == 0);
    CHECK(desc.combineNodes[desc.diffuseExprRef - kExprNodeBase].arg1 == kExprStageBase);
    CHECK(Near(desc.extraConstColors[0].a, 128.0f / 255.0f));

    // UConstantMaterial base + UCombiner opacity override preserves constant color.
    StubMat cMat = MakeConstant(FColor{30, 200, 10, 255});
    StubMat opComb = MakeCombiner(0, 3, t2.Ptr(), nullptr);
    StubMat wrappedConst = MakeOpacityMod(cMat.Ptr(), opComb.Ptr());
    desc = TranslateMaterial(backend, sidecars, wrappedConst.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Shader);
    CHECK(!desc.useConstantColor);
    CHECK(desc.diffuseExprRef >= kExprNodeBase);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(!desc.zWrite);
    const CombineNode& cNode = desc.combineNodes[desc.diffuseExprRef - kExprNodeBase];
    CHECK(cNode.arg1 >= kExprConstBase &&
          cNode.arg1 < kExprConstBase + static_cast<int>(kMaxExtraConstColors));
    const Color4f& col = desc.extraConstColors[cNode.arg1 - kExprConstBase];
    CHECK(Near(col.r, 10.0f / 255.0f) && Near(col.g, 200.0f / 255.0f) &&
          Near(col.b, 30.0f / 255.0f));

    // UVertexColor base + expression opacity override uses kExprVertexColor and flags both channels.
    StubMat vMat = MakeVertexColor();
    StubMat wrappedVert = MakeOpacityMod(vMat.Ptr(), opExpr.Ptr());
    desc = TranslateMaterial(backend, sidecars, wrappedVert.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Shader);
    CHECK(desc.diffuseExprRef >= kExprNodeBase);
    CHECK(desc.combineNodes[desc.diffuseExprRef - kExprNodeBase].arg1 == kExprVertexColor);
    CHECK(desc.exprUsesVertexColorRgb);
    CHECK(desc.exprUsesVertexColorAlpha);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(!desc.zWrite);

    // Plain bitmap opacity override stays on the Simple fast path.
    StubMat wrappedPlain = MakeOpacityMod(t1.Ptr(), t2.Ptr());
    desc = TranslateMaterial(backend, sidecars, wrappedPlain.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Simple);
    CHECK(desc.diffuseExprRef == kExprUnused);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == tex2.cacheId);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(!desc.zWrite);
}

void TestTextureFlagsAndBlendModes(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex{};
    tex.cacheId = 0x5001;

    // UTexture bMasked | bAlphaTexture (0x3): bMasked wins and ZWrite stays true.
    StubMat maskedAlpha = MakeTexture(tex);
    WriteOffset<DWORD>(maskedAlpha.mem, kUTextureFlagsOffset, 0x03u);
    MaterialDesc desc = TranslateMaterial(backend, sidecars, maskedAlpha.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::Overwrite);
    CHECK(desc.zWrite);
    CHECK(desc.alphaTest && desc.alphaRef == 127);

    // UTexture bAlphaTexture alone (0x2): AlphaBlend, AlphaTest=true, AlphaRef=0, ZWrite=true.
    StubMat alphaTex = MakeTexture(tex);
    WriteOffset<DWORD>(alphaTex.mem, kUTextureFlagsOffset, 0x02u);
    desc = TranslateMaterial(backend, sidecars, alphaTex.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(desc.zWrite);
    CHECK(desc.alphaTest && desc.alphaRef == 0);

    // UTexture bTwoSided (0x4): honored alone, suppressed when wrapped in UColorModifier.
    StubMat twoSidedTex = MakeTexture(tex);
    WriteOffset<DWORD>(twoSidedTex.mem, kUTextureFlagsOffset, 0x04u);
    desc = TranslateMaterial(backend, sidecars, twoSidedTex.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.twoSided);

    StubMat cmNoTwoSided = MakeColorMod(twoSidedTex.Ptr(), FColor{255, 255, 255, 255}, 0u);
    desc = TranslateMaterial(backend, sidecars, cmNoTwoSided.Ptr(), nullptr, 0.0f, false);
    CHECK(!desc.twoSided);

    StubMat cmTwoSided = MakeColorMod(twoSidedTex.Ptr(), FColor{255, 255, 255, 255}, 0x01u);
    desc = TranslateMaterial(backend, sidecars, cmTwoSided.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.twoSided);

    // UTexture bMasked + UColorModifier(AlphaBlend) keeps ZWrite=true.
    StubMat cmAlphaMasked = MakeColorMod(maskedAlpha.Ptr(), FColor{255, 255, 255, 128}, 0x02u);
    desc = TranslateMaterial(backend, sidecars, cmAlphaMasked.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(desc.zWrite);
    CHECK(desc.alphaTest && desc.alphaRef == 127);

    // UShader output blending parity against OpenGLDrv.so.
    StubMat tBase = MakeTexture(tex);
    StubMat shNormOpac = MakeShader(tBase.Ptr(), tBase.Ptr());
    WriteOffset<BYTE>(shNormOpac.mem, kUShaderOutputBlendingOffset, 0); // OB_Normal
    desc = TranslateMaterial(backend, sidecars, shNormOpac.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(!desc.zWrite);
    CHECK(desc.alphaTest && desc.alphaRef == 0);

    StubMat shTranslucent = MakeShader(tBase.Ptr());
    WriteOffset<BYTE>(shTranslucent.mem, kUShaderOutputBlendingOffset, 3); // OB_Translucent
    desc = TranslateMaterial(backend, sidecars, shTranslucent.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::Additive);

    StubMat shBrighten = MakeShader(tBase.Ptr());
    WriteOffset<BYTE>(shBrighten.mem, kUShaderOutputBlendingOffset, 5); // OB_Brighten
    desc = TranslateMaterial(backend, sidecars, shBrighten.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::Translucent);

    // UParticleMaterial draw styles parity against OpenGLDrv.so.
    const auto makeParticle = [&](INT blending) {
        StubMat pm(gBaseVtbl, MT_ParticleMaterial, gStubUParticleMaterialClass);
        WriteOffset<INT>(pm.mem, kUParticleMaterialBlendingOffset, blending);
        WriteOffset<UMaterial*>(pm.mem, kUParticleMaterialBitmapMaterialOffset, tBase.Ptr());
        WriteOffset<UBOOL>(pm.mem, kUParticleMaterialZTestOffset, 1);
        WriteOffset<UBOOL>(pm.mem, kUParticleMaterialZWriteOffset, 0);
        return TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    };
    CHECK(makeParticle(3).blendMode == BlendMode::Additive);      // PTDS_Translucent
    CHECK(makeParticle(4).blendMode == BlendMode::AlphaModulate); // PTDS_AlphaModulate
    CHECK(makeParticle(6).blendMode == BlendMode::Translucent);   // PTDS_Brighten
}

struct FakeNameEntry {
    alignas(8) BYTE pad[kFNameEntryNameOffset]{};
    TCHAR text[64]{};
};

void WriteTga24(const std::filesystem::path& path, int w, int h, std::uint8_t b, std::uint8_t g,
                std::uint8_t r) {
    std::filesystem::create_directories(path.parent_path());
    std::vector<std::uint8_t> buf(18 + static_cast<std::size_t>(w * h * 3), 0);
    buf[2] = 2; // uncompressed true-color
    buf[12] = static_cast<std::uint8_t>(w & 0xff);
    buf[13] = static_cast<std::uint8_t>((w >> 8) & 0xff);
    buf[14] = static_cast<std::uint8_t>(h & 0xff);
    buf[15] = static_cast<std::uint8_t>((h >> 8) & 0xff);
    buf[16] = 24;
    for (int i = 0; i < w * h; ++i) {
        buf[18 + static_cast<std::size_t>(i * 3) + 0] = b;
        buf[18 + static_cast<std::size_t>(i * 3) + 1] = g;
        buf[18 + static_cast<std::size_t>(i * 3) + 2] = r;
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

void TestSidecarDiffuseAlphaAndMasks(UrGLBackend& backend) {
    const auto dir = MakeTestDir("urgl-mat-diff-");
    CHECK(!dir.empty());
    WriteTga24(dir / "Pkg" / "Wall_D.tga", 4, 4, 20, 40, 60);

    // Populate fake FName::Names table: 0="Pkg", 1="Wall".
    FakeNameEntry namePkg{};
    namePkg.text[0] = L'P';
    namePkg.text[1] = L'k';
    namePkg.text[2] = L'g';
    FakeNameEntry nameWall{};
    nameWall.text[0] = L'W';
    nameWall.text[1] = L'a';
    nameWall.text[2] = L'l';
    nameWall.text[3] = L'l';
    void* namePtrs[2] = {&namePkg, &nameWall};
    const FArray savedNames = gStubFNameNames;
    gStubFNameNames = {namePtrs, 2, 2};

    // Fake UPackage outer object with Name index 0 ("Pkg") and Outer = nullptr.
    alignas(16) BYTE pkgObj[kStubMatSize]{};
    WriteOffset<INT>(pkgObj, kUObjectNameOffset, 0);

    FakeTexture wallTex{};
    wallTex.cacheId = 0x5001;
    FakeTexture maskTex{};
    maskTex.cacheId = 0x5002;
    StubMat wall = MakeTexture(wallTex);
    WriteOffset<void*>(wall.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(wall.mem, kUObjectNameOffset, 1);
    StubMat mask = MakeTexture(maskTex);

    SidecarStore sidecars;
    sidecars.Configure(dir, {});
    backend.SetSidecarDiffuse(true);
    backend.SetSidecarPbr(true);

    // 1. UShader where Diffuse, Opacity, SpecularityMask, and SelfIlluminationMask all point to Wall.
    //    Since Wall_D.tga is 24-bit (no alpha), ONLY stage 0 gets _D; stages 1, 3, 5 MUST keep Wall.
    StubMat sh = MakeShader(wall.Ptr(), wall.Ptr(), wall.Ptr(), wall.Ptr(), wall.Ptr());
    WriteOffset<UMaterial*>(sh.mem, kUShaderSelfIlluminationMaskOffset, wall.Ptr());
    MaterialDesc desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId != wallTex.cacheId && desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].texCacheId == wallTex.cacheId); // Opacity preserved!
    CHECK(desc.stages[2].texCacheId == desc.stages[0].texCacheId); // Specular RGB uses _D
    CHECK(desc.stages[3].texCacheId == wallTex.cacheId); // SpecularityMask preserved!
    CHECK(desc.stages[4].texCacheId == desc.stages[0].texCacheId); // SelfIllum RGB uses _D
    CHECK(desc.stages[5].texCacheId == wallTex.cacheId); // SelfIllumMask preserved!

    // 2. UTexture with OpacityModifier whose opacity combiner multiplies Wall.a * MaskTex.a.
    //    _D lacks alpha, so stage 0 gets _D while the combiner preserves Wall's original alpha!
    StubMat opComb = MakeCombiner(0, 1, wall.Ptr(), mask.Ptr()); // op=UseMat1, alphaOp=Multiply
    StubMat opMod = MakeOpacityMod(wall.Ptr(), opComb.Ptr());
    desc = TranslateMaterial(backend, sidecars, opMod.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    bool foundOrigAlphaStage = false;
    for (std::size_t s = 1; s < kMaxTexStages; ++s) {
        if (desc.stages[s].isValid && desc.stages[s].texCacheId == wallTex.cacheId) {
            foundOrigAlphaStage = true;
            break;
        }
    }
    CHECK(foundOrigAlphaStage);
    CHECK(desc.numCombineNodes >= 3); // prepended merge node + opComb + WithOpacity
    CHECK(desc.combineNodes[0].op == CombineOp::UseMat1 &&
          desc.combineNodes[0].alphaOp == AlphaOp::UseAlphaMat2 &&
          desc.combineNodes[0].arg1 == kExprStageBase + 0);

    // 3. Procedural subclass of UTexture (e.g. UFireTexture / UWaterTexture) MUST NOT get _D replaced.
    alignas(16) BYTE fireTexClass[kUClassStorage]{};
    WriteOffset<void*>(fireTexClass, kUClassSuperClassOffset, gStubUTextureClass);
    FakeTexture procTex{};
    procTex.cacheId = 0x5003;
    StubMat procMat = MakeTexture(procTex, MT_Texture, fireTexClass);
    WriteOffset<void*>(procMat.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(procMat.mem, kUObjectNameOffset, 1);
    desc = TranslateMaterial(backend, sidecars, procMat.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId == procTex.cacheId);

    // 4. Add a normal map alongside _D for layered UShader / UFinalBlend / root UCombiner checks.
    WriteTga24(dir / "Pkg" / "Wall_N.tga", 4, 4, 255, 128, 128);
    sidecars.Clear();

    // 4a. UShader with UCombiner diffuse (op=UseMat1, alphaOp=UseAlphaMat2): _D replaces stage 0
    //     WITHOUT reloading original Wall into an extra stage.
    StubMat diffCombNoAlpha = MakeCombiner(0, 4, wall.Ptr(), mask.Ptr());
    StubMat shCombNoAlpha = MakeShader(diffCombNoAlpha.Ptr());
    desc = TranslateMaterial(backend, sidecars, shCombNoAlpha.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == maskTex.cacheId);
    for (std::size_t s = 0; s < kMaxTexStages; ++s) {
        CHECK(!(desc.stages[s].isValid && desc.stages[s].texCacheId == wallTex.cacheId));
    }

    // 4a2. OB_Masked UShader with UCombiner diffuse reading Wall alpha (op=Multiply,
    //      alphaOp=UseAlphaMat1) + alpha-less _D: _D replaces stage 0 AND Wall's original alpha
    //      is preserved in a free stage via a prepended RGB/alpha merge node.
    StubMat diffCombWallAlpha = MakeCombiner(2 /* Multiply */, 3 /* UseAlphaMat1 */, wall.Ptr(), mask.Ptr());
    StubMat shCombMasked = MakeShader(diffCombWallAlpha.Ptr());
    WriteOffset<BYTE>(shCombMasked.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    desc = TranslateMaterial(backend, sidecars, shCombMasked.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.alphaTest && desc.alphaRef == 127);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == maskTex.cacheId);
    CHECK((desc.legacySlotMask & (1u << 1)) == 0);
    bool foundCombMaskedAlpha = false;
    for (std::size_t s = 2; s < kMaxTexStages; ++s) {
        if (desc.stages[s].isValid && desc.stages[s].texCacheId == wallTex.cacheId) {
            foundCombMaskedAlpha = true;
            break;
        }
    }
    CHECK(foundCombMaskedAlpha);
    CHECK(desc.numCombineNodes >= 2);
    CHECK(desc.combineNodes[0].op == CombineOp::UseMat1 &&
          desc.combineNodes[0].alphaOp == AlphaOp::UseAlphaMat2 &&
          desc.combineNodes[0].arg1 == kExprStageBase + 0);

    // 4a3. OB_Masked UShader with UCombiner diffuse using Wall as both color and alpha mask
    //      (op=AlphaBlendWithMask, alphaOp=UseMask) + alpha-less _D: stage 0 uses _D while the
    //      combiner's mask operand points to a preserved original Wall stage.
    StubMat diffCombSelfMask = MakeCombiner(5 /* AlphaBlendWithMask */, 2 /* UseMask */,
                                            wall.Ptr(), mask.Ptr(), wall.Ptr());
    StubMat shCombSelfMask = MakeShader(diffCombSelfMask.Ptr());
    WriteOffset<BYTE>(shCombSelfMask.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    desc = TranslateMaterial(backend, sidecars, shCombSelfMask.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.numCombineNodes >= 1);
    const int maskStageIdx = desc.combineNodes[desc.numCombineNodes - 1].mask - kExprStageBase;
    CHECK(maskStageIdx >= 1 && maskStageIdx < static_cast<int>(kMaxTexStages));
    CHECK(desc.stages[static_cast<std::size_t>(maskStageIdx)].texCacheId == wallTex.cacheId);

    // 4b. UShader with UColorModifier diffuse + OB_Masked and opaque _D: stage 0 gets _D,
    //     legacySlotMask bit 1 stays clear (no fake opacity slot), and original alpha is preserved
    //     in a free stage via the prepended merge node.
    StubMat diffColorMod = MakeColorMod(wall.Ptr(), FColor{200, 200, 200, 255});
    StubMat shColorModMasked = MakeShader(diffColorMod.Ptr());
    WriteOffset<BYTE>(shColorModMasked.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    desc = TranslateMaterial(backend, sidecars, shColorModMasked.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK((desc.legacySlotMask & (1u << 1)) == 0);
    bool foundWallAlpha = false;
    for (std::size_t s = 1; s < kMaxTexStages; ++s) {
        if (desc.stages[s].isValid && desc.stages[s].texCacheId == wallTex.cacheId) {
            foundWallAlpha = true;
            break;
        }
    }
    CHECK(foundWallAlpha);
    CHECK(desc.numCombineNodes >= 2);
    CHECK(desc.combineNodes[0].op == CombineOp::UseMat1 &&
          desc.combineNodes[0].alphaOp == AlphaOp::UseAlphaMat2 &&
          desc.combineNodes[0].arg1 == kExprStageBase + 0);

    // 4c. UShader with fixed diffuse + OB_Masked + specExpr (Mask) and opaque _D: slot 1 is
    //     reserved for original Wall alpha so specExpr cannot steal it.
    StubMat specColorMod = MakeColorMod(mask.Ptr(), FColor{180, 180, 180, 255});
    StubMat shSpecExprMasked = MakeShader(wall.Ptr(), nullptr, specColorMod.Ptr());
    WriteOffset<BYTE>(shSpecExprMasked.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    desc = TranslateMaterial(backend, sidecars, shSpecExprMasked.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == wallTex.cacheId);
    CHECK((desc.legacySlotMask & (1u << 1)) != 0);
    bool foundMaskStage = false;
    for (std::size_t s = 2; s < kMaxTexStages; ++s) {
        if (desc.stages[s].isValid && desc.stages[s].texCacheId == maskTex.cacheId) {
            foundMaskStage = true;
            break;
        }
    }
    CHECK(foundMaskStage);

    // 4d. UFinalBlend(FB_AlphaBlend + AlphaTest=1) over plain UTexture with opaque _D preserves
    //     original alpha in stage 1.
    StubMat fb = MakeFinalBlend(wall.Ptr(), 2 /* FB_AlphaBlend */, 0x07u /* ZWrite|ZTest|AlphaTest */, 127);
    desc = TranslateMaterial(backend, sidecars, fb.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(desc.alphaTest);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == wallTex.cacheId);

    // 4e. Root UCombiner fixed-stage (opaque) gets both PBR (_N) and _D.
    StubMat rootComb = MakeCombiner(2 /* Multiply */, 3 /* UseAlphaMat1 */, wall.Ptr(), mask.Ptr());
    desc = TranslateMaterial(backend, sidecars, rootComb.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Combiner);
    CHECK(desc.hasNormalMap && desc.normalMapCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == maskTex.cacheId);

    // 4f. Root UCombiner wrapped in UFinalBlend(FB_AlphaBlend) with opaque _D keeps original Wall
    //     at stage 0 so alpha is not lost.
    StubMat fbRootComb = MakeFinalBlend(rootComb.Ptr(), 2 /* FB_AlphaBlend */, 0x03u);
    desc = TranslateMaterial(backend, sidecars, fbRootComb.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Combiner);
    CHECK(desc.hasNormalMap && desc.normalMapCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[0].isValid && desc.stages[0].texCacheId == wallTex.cacheId);

    // 4g. Root UCombiner expression path gets both PBR (_N) and _D with original alpha preserved.
    StubMat rootCombExpr = MakeCombiner(2 /* Multiply */, 3 /* UseAlphaMat1 */,
                                        diffColorMod.Ptr(), mask.Ptr());
    desc = TranslateMaterial(backend, sidecars, rootCombExpr.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Combiner);
    CHECK(desc.combinerExprRef >= 0);
    CHECK(desc.hasNormalMap && desc.normalMapCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    bool foundCombExprAlpha = false;
    for (std::size_t s = 1; s < kMaxTexStages; ++s) {
        if (desc.stages[s].isValid && desc.stages[s].texCacheId == wallTex.cacheId) {
            foundCombExprAlpha = true;
            break;
        }
    }
    CHECK(foundCombExprAlpha);
    CHECK(desc.combineNodes[0].op == CombineOp::UseMat1 &&
          desc.combineNodes[0].alphaOp == AlphaOp::UseAlphaMat2 &&
          desc.combineNodes[0].arg1 == kExprStageBase + 0);

    // 4h. Plain OB_Masked UShader without an Opacity map + opaque 24-bit _D preserves original
    //     alpha in stage 1 (legacySlotMask defaults to 0xFF and must not mask empty stage 1).
    StubMat plainMaskedShader = MakeShader(wall.Ptr());
    WriteOffset<BYTE>(plainMaskedShader.mem, kUShaderOutputBlendingOffset, 1 /* OB_Masked */);
    desc = TranslateMaterial(backend, sidecars, plainMaskedShader.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Shader);
    CHECK(desc.alphaTest);
    CHECK(desc.stages[0].isValid && desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == wallTex.cacheId);
    CHECK((desc.legacySlotMask & (1u << 1)) != 0);

    // 4i. UFinalBlend(FB_Brighten) reads source alpha (GL_SRC_ALPHA, GL_ONE): opaque _D must
    //     preserve original alpha in stage 1.
    StubMat fbBrighten = MakeFinalBlend(wall.Ptr(), 6 /* FB_Brighten */, 0x02u /* ZTest */, 0);
    desc = TranslateMaterial(backend, sidecars, fbBrighten.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::Brighten);
    CHECK(desc.stages[0].isValid && desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == wallTex.cacheId);

    gStubFNameNames = savedNames;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void TestParticleMaterialSoftFlag(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex{};
    tex.cacheId = 0x6001;
    StubMat bmp = MakeTexture(tex);

    MaterialDesc normalDesc = TranslateMaterial(backend, sidecars, bmp.Ptr(), nullptr, 0.0f, false);
    CHECK(!normalDesc.softParticle);

    StubMat pm(gBaseVtbl, MT_ParticleMaterial, gStubUParticleMaterialClass);
    WriteOffset<UMaterial*>(pm.mem, kUParticleMaterialBitmapMaterialOffset, bmp.Ptr());
    WriteOffset<INT>(pm.mem, kUParticleMaterialBlendingOffset, 3); // PTDS_Translucent -> Additive
    WriteOffset<UBOOL>(pm.mem, kUParticleMaterialZTestOffset, 1);
    WriteOffset<UBOOL>(pm.mem, kUParticleMaterialZWriteOffset, 0);
    MaterialDesc pDesc = TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    CHECK(pDesc.softParticle);
    CHECK(pDesc.zTest && !pDesc.zWrite && pDesc.blendMode == BlendMode::Additive);
}

} // namespace

int main() {
    InitVtables();
    ClearTextureAnalysis();

    UrGLBackend backend(&Quiet);
    CHECK(backend.Init(&FakeProc));
    SidecarStore sidecars;
    sidecars.Configure(std::filesystem::temp_directory_path() / "urgl-test-empty-sidecars", {});

    TestVertexColorDetection(backend, sidecars);
    TestConstantDiffuseWithOpacityExpr(backend, sidecars);
    TestResolveStageAndOpacityStage(backend, sidecars);
    TestDetailOnTextureSubclass(backend, sidecars);
    TestSimpleOpacityExprOverride(backend, sidecars);
    TestTextureFlagsAndBlendModes(backend, sidecars);
    TestSidecarDiffuseAlphaAndMasks(backend);
    TestParticleMaterialSoftFlag(backend, sidecars);

    backend.Shutdown();
    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
