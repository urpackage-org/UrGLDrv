// Standalone unit tests for urgl_linux::TranslateMaterial against stub UE2 objects and fake GL.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../src/abi/linux_3374/material_translate.h"
#include "fake_gl.h"
#include "test_temp_dir.h"
#include "ut2004_engine_stubs.h"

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

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

struct Upload {
    GLenum target;
    GLint level;
    int x, y, width, height;
    std::vector<BYTE> pixels;
    GLenum compressedFormat = 0;
};
std::vector<Upload> gUploads;
std::array<GLuint, kTexUnitCount> boundSamplers{};
bool gS3tc = false;
bool gRefuse = false; // the driver has no memory left

void FakeTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                       GLenum format, GLenum type, const void* data) {
    if (!data || format != GL_BGRA || type != GL_UNSIGNED_BYTE) return;
    const auto* pixels = static_cast<const BYTE*>(data);
    gUploads.push_back({target, level, x, y, width, height, {pixels, pixels + width * height * 4}});
}

void* FakeProc(const char* name) {
    static const GLApi fake = [] {
        GLApi gl = FakeGL();
        gl.GetIntegerv = [](GLenum pname, GLint* out) {
            *out = pname == GL_MAJOR_VERSION ? 4 : pname == GL_MAX_SAMPLES ? 8 :
                   pname == GL_NUM_EXTENSIONS ? static_cast<GLint>(gS3tc) : 6;
        };
        gl.GetStringi = [](GLenum, GLuint) {
            return reinterpret_cast<const GLubyte*>("GL_EXT_texture_compression_s3tc");
        };
        gl.GetError = []() -> GLenum { return gRefuse ? 0x0505 : 0; }; // GL_OUT_OF_MEMORY
        gl.TexSubImage2D = &FakeTexSubImage2D;
        gl.BindSampler = [](GLuint unit, GLuint sampler) {
            if (unit < boundSamplers.size()) boundSamplers[unit] = sampler;
        };
        gl.TexImage2D = [](GLenum target, GLint level, GLint, GLsizei width, GLsizei height, GLint,
                           GLenum format, GLenum type, const void* data) {
            FakeTexSubImage2D(target, level, 0, 0, width, height, format, type, data);
        };
        gl.CompressedTexImage2D = [](GLenum target, GLint level, GLenum format, GLsizei width,
                                     GLsizei height, GLint, GLsizei size, const void* data) {
            const auto* blocks = static_cast<const BYTE*>(data);
            gUploads.push_back({target, level, 0, 0, width, height, {blocks, blocks + size}, format});
        };
        return gl;
    }();
    return FindGLProc(fake, name);
}

std::string gLogged;
void Keep(const char* line) { gLogged.append(line).push_back('\n'); }

template <class Interface>
struct FakeBaseTexture : Interface {
    QWORD cacheId = 0;
    INT revision = 1;
    INT width = 4;
    INT height = 4;

    QWORD GetCacheId() override { return cacheId; }
    INT GetRevision() override { return revision; }
    FBaseTexture* GetBaseTextureInterface() override { return this; }
    FCubemap* GetCubemapInterface() override { return nullptr; }
    FTexture* GetTextureInterface() override { return nullptr; }
    FCompositeTexture* GetCompositeTextureInterface() override { return nullptr; }
    FRenderTarget* GetRenderTargetInterface() override { return nullptr; }
    INT GetWidth() override { return width; }
    INT GetHeight() override { return height; }
    INT GetFirstMip() override { return 0; }
    INT GetNumMips() override { return 1; }
    ETextureFormat GetFormat() override { return TEXF_RGBA8; }
    ETexClampMode uClamp = TC_Wrap;
    ETexClampMode GetUClamp() override { return uClamp; }
    ETexClampMode GetVClamp() override { return TC_Wrap; }
};

struct FakeTexture : FakeBaseTexture<FTexture> {
    std::uint8_t bgra[4]{128, 128, 128, 255};
    int reads = 0;
    FTexture* GetTextureInterface() override { return this; }
    void* GetRawTextureData(INT) override { return nullptr; }
    void GetTextureData(INT mip, void* dest, INT destStride, ETextureFormat, UBOOL) override {
        ++reads;
        auto* out = static_cast<std::uint8_t*>(dest);
        for (INT y = 0; y < std::max(1, height >> mip); ++y) {
            for (INT x = 0; x < std::max(1, width >> mip); ++x) {
                std::memcpy(out + y * destStride + x * 4, bgra, 4);
            }
        }
    }
    void UnloadRawTextureData(INT) override {}
    UTexture* GetUTexture() override { return nullptr; }
    UBOOL IsValidMip(INT mip) override { return mip == 0 ? 1 : 0; }
};

struct FakeComposite : FakeBaseTexture<FCompositeTexture> {
    FakeTexture children[2];
    int secondX = 3;
    FCompositeTexture* GetCompositeTextureInterface() override { return this; }
    INT GetNumChildren() override { return 2; }
    FTexture* GetChild(INT index, INT* x, INT* y) override {
        if (index < 0 || index >= 2) return nullptr;
        *x = index ? secondX : 1;
        *y = index ? 2 : 0;
        return &children[index];
    }
};

void TestCompositeLightmap(UrGLBackend& backend) {
    FakeComposite atlas;
    atlas.cacheId = 0x7001;
    atlas.width = 5;
    for (auto& child : atlas.children) child.width = child.height = 2;
    auto& first = atlas.children[0];
    auto& second = atlas.children[1];
    first.cacheId = 0x7002;
    second.cacheId = 0x7003;
    first.bgra[0] = 11;
    second.bgra[0] = 22;
    gUploads.clear();
    const auto ref = CacheBaseTexture(backend, &atlas);
    CHECK(ref.valid && ref.cacheId == atlas.cacheId && !ref.isCubemap);
    CHECK(gUploads.size() == 1);
    if (gUploads.size() != 1) return;
    const auto& image = gUploads.front();
    CHECK(image.width == 5 && image.height == 4);
    CHECK(image.pixels.size() == 80);
    if (image.pixels.size() != 80) return;
    CHECK(image.pixels[0] == 0 && image.pixels[4] == 11 && image.pixels[7 * 4] == 11);
    CHECK(image.pixels[13 * 4] == 22 && image.pixels[19 * 4] == 22);
    gUploads.clear();
    ++second.revision;
    second.bgra[0] = 33;
    CHECK(CacheBaseTexture(backend, &atlas).valid && gUploads.empty());
    ++atlas.revision;
    CHECK(CacheBaseTexture(backend, &atlas).valid);
    CHECK(backend.IsTextureCached(atlas.cacheId, atlas.revision));
    CHECK(first.reads == 1 && second.reads == 2);
    CHECK(gUploads.size() == 1);
    if (gUploads.size() == 1) {
        const auto& rect = gUploads.front();
        CHECK(rect.x == 3 && rect.y == 2 && rect.width == 2 && rect.height == 2);
        CHECK(rect.pixels.size() == 16 && rect.pixels[0] == 33);
    }
    ++atlas.revision;
    ++second.revision;
    atlas.secondX = 4;
    CHECK(!CacheBaseTexture(backend, &atlas).valid);
    CHECK(!backend.IsTextureCached(atlas.cacheId, atlas.revision));
    atlas.secondX = 3;
    CHECK(CacheBaseTexture(backend, &atlas).valid);
    CHECK(second.reads == 3);
    gUploads.clear();
    ++atlas.revision;
    CHECK(CacheBaseTexture(backend, &atlas).valid && gUploads.empty());
    CHECK(backend.IsTextureCached(atlas.cacheId, atlas.revision));
    ForgetTextureAnalysis(atlas.cacheId);
    ++atlas.revision;
    CHECK(CacheBaseTexture(backend, &atlas).valid && gUploads.size() == 1);
    CHECK(first.reads == 2 && second.reads == 4);

    // A different child may have the same revision and occupy the same rectangle.
    gUploads.clear();
    ++atlas.revision;
    second.cacheId = 0x7004;
    second.bgra[0] = 77;
    CHECK(CacheBaseTexture(backend, &atlas).valid);
    std::printf("Replaced lightmap child: uploads=%zu\n", gUploads.size());
    CHECK(gUploads.size() == 1 && gUploads[0].x == 3 && gUploads[0].y == 2 &&
          gUploads[0].pixels.size() == 16 && gUploads[0].pixels[0] == 77);
    gUploads.clear();
    CHECK(CacheBaseTexture(backend, &atlas).valid && gUploads.empty());
}

struct FakeDxt : FakeTexture {
    ETextureFormat format = TEXF_DXT1;
    struct ReadFailed {};
    bool interrupt = false;
    bool failUnload = false;
    INT levels = 1;
    int unloads = 0;
    BYTE blocks[2][64]{};
    BYTE owner[0x110]{};
    BYTE mips[2][0x40]{};
    INT sizes[2]{8, 8};
    enum { Known, NoMips, OtherBytes } layout = Known;
    ETextureFormat GetFormat() override { return format; }
    INT GetNumMips() override { return levels; }
    UBOOL IsValidMip(INT mip) override { return mip >= 0 && mip < levels; }
    UTexture* GetUTexture() override { return reinterpret_cast<UTexture*>(owner); }
    void* GetRawTextureData(INT mip) override {
        if (interrupt) throw ReadFailed{};
        // Linux FStaticTexture exposes the loaded byte count in UTexture::Mips.
        void* bytes = layout == OtherBytes ? owner : blocks[mip];
        WriteOffset<FArray>(owner, 0x100, {layout == NoMips ? nullptr : mips, levels, levels});
        WriteOffset<FArray>(mips[mip], 0x30, {bytes, sizes[mip], sizes[mip]});
        return blocks[mip];
    }
    void UnloadRawTextureData(INT) override {
        ++unloads;
        if (failUnload) throw 1;
    }
};

struct FakeDxtCube : FakeBaseTexture<FCubemap> {
    FakeDxt faces[6];
    ETextureFormat GetFormat() override { return TEXF_DXT1; }
    FCubemap* GetCubemapInterface() override { return this; }
    FTexture* GetFace(INT index) override { return &faces[index]; }
};

void TestDxtFallback(UrGLBackend& backend) {
    CHECK(!backend.SupportsS3tc());
    for (ETextureFormat fmt : {TEXF_DXT1, TEXF_DXT3, TEXF_DXT5}) {
        FakeDxt tex;
        tex.cacheId = 0x7100 + fmt;
        tex.format = fmt;
        tex.width = 5;
        tex.height = 3;
        tex.levels = 2;
        const int blockSize = fmt == TEXF_DXT1 ? 8 : 16;
        tex.sizes[0] = blockSize * 2;
        tex.sizes[1] = blockSize;
        BYTE* red = tex.blocks[0] + blockSize - 8;
        red[1] = 0xf8;
        red[blockSize] = 0x1f; // blue partial block at x=4
        if (fmt == TEXF_DXT3) tex.blocks[0][0] = 0x7a;
        if (fmt == TEXF_DXT5) tex.blocks[0][0] = 123;
        if (fmt == TEXF_DXT1) tex.blocks[1][4] = 3; // transparent first texel
        gUploads.clear();
        const auto ref = CacheBaseTexture(backend, &tex);
        CHECK(ref.valid && !ref.isCubemap && gUploads.size() == 2);
        CHECK(tex.unloads == 2 && tex.reads == 0);
        if (gUploads.size() != 2) continue;
        const auto& top = gUploads[0];
        CHECK(top.width == 5 && top.height == 3 && top.pixels.size() == 60);
        if (top.pixels.size() != 60) continue;
        CHECK(top.pixels[0] == 0 && top.pixels[2] == 255 && top.pixels[56] == 255);
        CHECK(top.pixels[3] == (fmt == TEXF_DXT1 ? 255 : fmt == TEXF_DXT3 ? 170 : 123));
        const auto& tail = gUploads[1];
        CHECK(tail.level == 1 && tail.width == 2 && tail.height == 1);
        CHECK(tail.pixels.size() == 8 && tail.pixels[3] == 0);

        ++tex.revision;
        --tex.sizes[1];
        gUploads.clear();
        CHECK(CacheBaseTexture(backend, &tex).valid && gUploads.size() == 1);
        ++tex.revision;
        --tex.sizes[0];
        gUploads.clear();
        CHECK(!CacheBaseTexture(backend, &tex).valid && gUploads.empty());
        CHECK(tex.unloads == 5 && tex.reads == 0);

        // Only the engine's own count may reject a texture. Other sources still upload.
        for (auto layout : {FakeDxt::NoMips, FakeDxt::OtherBytes}) {
            tex.layout = layout;
            ++tex.revision;
            gUploads.clear();
            CHECK(CacheBaseTexture(backend, &tex).valid && gUploads.size() == 2);
        }
    }

    FakeDxtCube cube;
    cube.cacheId = 0x7200;
    // A failure on the last face must return all earlier raw mips to the engine.
    cube.faces[5].interrupt = true;
    cube.faces[1].failUnload = true;
    gUploads.clear();
    bool interrupted = false;
    try {
        CacheBaseTexture(backend, &cube);
    } catch (const FakeDxt::ReadFailed&) {
        interrupted = true;
    }
    CHECK(interrupted && gUploads.empty());
    for (int i = 0; i < 6; ++i) {
        CHECK(cube.faces[i].unloads == (i < 5 ? 1 : 0));
        cube.faces[i].unloads = 0;
    }
    cube.faces[5].interrupt = false;
    cube.faces[1].failUnload = false;
    for (int i = 0; i < 6; ++i) cube.faces[i].blocks[0][0] = static_cast<BYTE>(i);
    gUploads.clear();
    const auto ref = CacheBaseTexture(backend, &cube);
    CHECK(ref.valid && ref.isCubemap && gUploads.size() == 6);
    for (std::size_t i = 0; i < gUploads.size() && i < 6; ++i) {
        CHECK(gUploads[i].target == GL_TEXTURE_CUBE_MAP_POSITIVE_X + i);
        CHECK(gUploads[i].pixels.size() == 64 && gUploads[i].pixels[0] == (i * 8 + i / 4));
        CHECK(cube.faces[i].unloads == 1);
    }

    gS3tc = true;
    UrGLBackend compressed(&Keep);
    CHECK(compressed.Init(&FakeProc) && compressed.SupportsS3tc());
    gUploads.clear();
    CHECK(CacheBaseTexture(compressed, &cube).valid && gUploads.size() == 6);
    for (std::size_t i = 0; i < gUploads.size() && i < 6; ++i) {
        const auto& face = gUploads[i];
        CHECK(face.target == GL_TEXTURE_CUBE_MAP_POSITIVE_X + i && face.level == 0);
        CHECK(face.compressedFormat == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);
        CHECK(face.width == 4 && face.height == 4);
        CHECK(face.pixels.size() == 8 && face.pixels[0] == i);
        CHECK(cube.faces[i].unloads == 2);
    }
    for (const auto& [format, glFormat] :
         {std::pair{TEXF_DXT1, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT},
          std::pair{TEXF_DXT3, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT},
          std::pair{TEXF_DXT5, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT}}) {
        FakeDxt tex;
        tex.cacheId = 0x7210 + format;
        tex.format = format;
        tex.levels = 2;
        const int blockSize = format == TEXF_DXT1 ? 8 : 16;
        for (int mip = 0; mip < 2; ++mip) {
            tex.sizes[mip] = blockSize;
            tex.blocks[mip][blockSize - 1] = static_cast<BYTE>(mip + 1);
        }
        gUploads.clear();
        CHECK(CacheBaseTexture(compressed, &tex).valid && gUploads.size() == 2);
        for (std::size_t i = 0; i < gUploads.size() && i < 2; ++i) {
            const auto& mip = gUploads[i];
            CHECK(mip.target == GL_TEXTURE_2D && mip.level == static_cast<GLint>(i));
            CHECK(mip.compressedFormat == glFormat && mip.width == 4 >> i);
            CHECK(mip.pixels.size() == static_cast<std::size_t>(blockSize));
            CHECK(!mip.pixels.empty() && mip.pixels.back() == i + 1);
        }
    }
    compressed.Shutdown();
    gS3tc = false;
}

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
void* gTexModVtbl[48]{};

FMatrix* StubTexModifierGetMatrix(UMaterial* mat, FLOAT) {
    return ReadOffset<FMatrix*>(mat, kStubExtraPtrOffset);
}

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
    initCommon(gTexModVtbl);
    gTexModVtbl[kUTexModifierGetMatrixSlot] =
        reinterpret_cast<void*>(&StubTexModifierGetMatrix);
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

// The picture that a kExpr reference reads. 0 = none, or a mix.
std::uint64_t PictureAt(const MaterialDesc& d, std::int32_t ref) {
    const int stage = ref - kExprStageBase;
    if (stage < 0 || stage >= static_cast<int>(kMaxTexStages)) return 0;
    return d.stages[stage].isValid ? d.stages[stage].texCacheId : 0;
}

// The one whose alpha stands in for the surface's own.
std::uint64_t AlphaPicture(const MaterialDesc& d) { return PictureAt(d, d.alphaExpr); }

// True when a plain color without any alpha does.
bool AlphaIsClearColor(const MaterialDesc& d) {
    const int color = d.alphaExpr - kExprConstBase;
    return color >= 0 && color < static_cast<int>(kMaxExtraConstColors) &&
           d.extraConstColors[color].a == 0.0f;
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

    StubMat vertexOpacity = MakeShader(t1.Ptr(), vcol.Ptr());
    const auto op = TranslateMaterial(backend, sidecars, vertexOpacity.Ptr(), nullptr, 0.0f, false);
    CHECK(op.useVertexColor && op.exprUsesVertexColorAlpha);
    CHECK(op.diffuseExprRef == kExprNodeBase && op.combineNodes[0].op == CombineOp::UseMat1 &&
          op.combineNodes[0].arg1 == kExprStageBase &&
          op.combineNodes[0].alphaOp == AlphaOp::UseAlphaMat2 &&
          op.combineNodes[0].arg2 == kExprVertexColor);
    // Stock SetShaderMaterial (0x2bcc5, 0x2c4eb) keeps the previous RGB at the opacity
    // stage. With lighting disabled that is just the bitmap, without another vertex tint.
    CHECK(op.exprUsesVertexColorRgb);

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

    // Nor does Specular, PerformLightingOnSpecularPass (bit 3) or not: stock never reads that flag.
    for (const DWORD flags : {0x00u, 0x08u}) {
        StubMat shSpec = MakeShader(t1.Ptr(), nullptr, vcol.Ptr(), nullptr, nullptr, flags);
        desc = TranslateMaterial(backend, sidecars, shSpec.Ptr(), nullptr, 0.0f, false);
        CHECK(desc.specularExprRef == kExprVertexColor);
        CHECK(!desc.exprUsesVertexColorRgb);
        CHECK(!desc.exprUsesVertexColorAlpha);
    }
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

    // The detail slot has no expression path, so ResolveStage picks one combiner operand.
    const auto detailOf = [&](UMaterial* diffuse, UMaterial* detail) {
        StubMat sh = MakeShader(diffuse);
        WriteOffset<UMaterial*>(sh.mem, kUShaderDetailOffset, detail);
        WriteOffset<FLOAT>(sh.mem, kUShaderDetailScaleOffset, 8.0f);
        return TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    };

    // CO_Use_ColorFromMaterial2 (op=1) selects m2 even when m1 is also populated.
    StubMat combM2 = MakeCombiner(1, 3, t1.Ptr(), t2.Ptr());
    MaterialDesc desc = detailOf(t1.Ptr(), combM2.Ptr());
    CHECK(desc.hasDetail && desc.detailCacheId == tex2.cacheId);

    // CO_Use_ColorFromMask (op=7) selects mask.
    StubMat combMask = MakeCombiner(7, 3, t1.Ptr(), t2.Ptr(), t3.Ptr());
    desc = detailOf(t1.Ptr(), combMask.Ptr());
    CHECK(desc.hasDetail && desc.detailCacheId == tex3.cacheId);

    // CO_Use_ColorFromMaterial1 (op=0) selects m1.
    StubMat combM1 = MakeCombiner(0, 3, t1.Ptr(), t2.Ptr());
    desc = detailOf(t2.Ptr(), combM1.Ptr());
    CHECK(desc.hasDetail && desc.detailCacheId == tex1.cacheId);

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

    const auto withFlags = [&](DWORD flags) {
        WriteOffset<DWORD>(subTex.mem, kUTextureFlagsOffset, flags);
        return TranslateMaterial(backend, sidecars, subTex.Ptr(), nullptr, 0.0f, false);
    };
    const auto masked = withFlags(0x01);
    CHECK(masked.alphaTest && masked.alphaRef == 127 && masked.zWrite);
    const auto alpha = withFlags(0x02);
    CHECK(alpha.blendMode == BlendMode::AlphaBlend && alpha.alphaTest && alpha.alphaRef == 0 &&
          alpha.zWrite);
    const auto both = withFlags(0x03);
    CHECK(both.blendMode == BlendMode::Overwrite && both.alphaTest && both.alphaRef == 127);
    const auto twoSided = withFlags(0x05);
    CHECK(twoSided.twoSided && twoSided.alphaTest && twoSided.alphaRef == 127);
    StubMat wrapped = MakeColorMod(subTex.Ptr(), FColor{255, 255, 255, 255});
    CHECK(!TranslateMaterial(backend, sidecars, wrapped.Ptr(), nullptr, 0.0f, false).twoSided);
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

void WriteFile(const std::filesystem::path& path, const void* data, std::size_t size) {
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    CHECK(out.good());
}

void WriteText(const std::filesystem::path& path, const std::string& text) {
    WriteFile(path, text.data(), text.size());
}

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
    WriteFile(path, buf.data(), buf.size());
}

void TestSidecarDiffuseAlphaAndMasks(UrGLBackend& backend) {
    const auto dir = MakeTestDir("urgl-mat-diff-");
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

    // 4a2b. The prepended merge node shifts node indices: specMaskExpr must follow its node.
    StubMat maskTint = MakeColorMod(mask.Ptr(), FColor{180, 180, 180, 255});
    StubMat shMergeWithMask =
        MakeShader(diffCombWallAlpha.Ptr(), nullptr, nullptr, maskTint.Ptr());
    WriteOffset<BYTE>(shMergeWithMask.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    desc = TranslateMaterial(backend, sidecars, shMergeWithMask.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.specMaskExpr >= kExprNodeBase);
    if (desc.specMaskExpr >= kExprNodeBase) {
        const CombineNode& n = desc.combineNodes[desc.specMaskExpr - kExprNodeBase];
        CHECK(n.op == CombineOp::Multiply && n.arg2 >= kExprConstBase &&
              n.arg2 < kExprConstBase + static_cast<int>(kMaxExtraConstColors));
    }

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

    // 4c2. Here the alpha is that of a mask, so _D needs no stage for the alpha of Wall. When Wall
    //      itself is that mask, its original stays.
    StubMat shShineMask = MakeShader(wall.Ptr(), nullptr, mask.Ptr(), mask.Ptr());
    WriteOffset<BYTE>(shShineMask.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    desc = TranslateMaterial(backend, sidecars, shShineMask.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(AlphaPicture(desc) == maskTex.cacheId && !desc.stages[1].isValid);
    const auto hasWall = [&](const MaterialDesc& d) {
        return std::any_of(std::begin(d.stages), std::end(d.stages), [&](const auto& stage) {
            return stage.isValid && stage.texCacheId == wallTex.cacheId;
        });
    };
    CHECK(!hasWall(desc));
    //      A mix as mask: with Wall in it, a first step joins the colors of _D with that alpha.
    for (StubMat* inner : {&mask, &wall}) {
        StubMat tinted = MakeColorMod(inner->Ptr(), FColor{255, 255, 255, 128});
        WriteOffset<UMaterial*>(shShineMask.mem, kUShaderSpecularityMaskOffset, tinted.Ptr());
        desc = TranslateMaterial(backend, sidecars, shShineMask.Ptr(), nullptr, 0.0f, false);
        CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
        const bool isWall = inner == &wall;
        CHECK(hasWall(desc) == isWall && desc.alphaExpr == desc.specMaskExpr);
        CHECK(desc.numCombineNodes == (isWall ? 2 : 1));
        CHECK(desc.alphaExpr == kExprNodeBase + (isWall ? 1 : 0));
        const CombineNode& tint = desc.combineNodes[isWall ? 1 : 0];
        CHECK(tint.op == CombineOp::Multiply && tint.alphaOp == AlphaOp::Multiply);
        CHECK(tint.arg2 == kExprConstBase && Near(desc.extraConstColors[0].a, 128.0f / 255.0f));
        if (!isWall) {
            CHECK(PictureAt(desc, tint.arg1) == maskTex.cacheId);
            continue;
        }
        const CombineNode& merge = desc.combineNodes[0];
        CHECK(tint.arg1 == kExprNodeBase && merge.op == CombineOp::UseMat1);
        CHECK(merge.alphaOp == AlphaOp::UseAlphaMat2 && merge.arg1 == kExprStageBase);
        CHECK(PictureAt(desc, merge.arg2) == wallTex.cacheId);
    }
    //      A mix without its second picture is just Wall. That needs no such step.
    StubMat noPicture = MakeTexture(maskTex);
    WriteOffset<FBaseTexture*>(noPicture.mem, kStubExtraPtrOffset, nullptr);
    StubMat onlyWall = MakeCombiner(2 /* Multiply */, 2, wall.Ptr(), noPicture.Ptr());
    StubMat shOnlyWall = MakeShader(onlyWall.Ptr(), nullptr, mask.Ptr(), mask.Ptr());
    WriteOffset<BYTE>(shOnlyWall.mem, kUShaderOutputBlendingOffset, 1);
    desc = TranslateMaterial(backend, sidecars, shOnlyWall.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(desc.diffuseExprRef == kExprStageBase && desc.numCombineNodes == 0);
    CHECK(AlphaPicture(desc) == maskTex.cacheId && !hasWall(desc));
    WriteOffset<UMaterial*>(shShineMask.mem, kUShaderSpecularityMaskOffset, wall.Ptr());
    WriteOffset<UMaterial*>(shShineMask.mem, kUShaderSelfIlluminationOffset, mask.Ptr());
    WriteOffset<UMaterial*>(shShineMask.mem, kUShaderSelfIlluminationMaskOffset, mask.Ptr());
    desc = TranslateMaterial(backend, sidecars, shShineMask.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(AlphaPicture(desc) == wallTex.cacheId);
    // Wall as an unmasked glow: _D takes the colors of both, the shape stays that of Wall.
    StubMat sameWall = MakeColorMod(wall.Ptr(), FColor{128, 255, 255, 255});
    StubMat shGlowWall = MakeShader(wall.Ptr(), nullptr, nullptr, nullptr, wall.Ptr());
    WriteOffset<BYTE>(shGlowWall.mem, kUShaderOutputBlendingOffset, 1);
    WriteOffset<UMaterial*>(shGlowWall.mem, kUShaderDiffuseOffset, sameWall.Ptr());
    desc = TranslateMaterial(backend, sidecars, shGlowWall.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[4].texCacheId >= kSidecarCacheIdBase);
    CHECK(AlphaPicture(desc) == wallTex.cacheId);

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

    // Particles are unlit, and sprites take their color from the vertices.
    CHECK(pDesc.mode == MaterialMode::Particle && pDesc.unlit && pDesc.useVertexColor);
    CHECK(!pDesc.particleBlendFrames && !pDesc.particleTintFromGlobal && !pDesc.stages[1].isValid);

    // BlendBetweenSubdivisions: the next frame is the same texture on the second UV set.
    WriteOffset<UBOOL>(pm.mem, kUParticleMaterialBlendFramesOffset, 1);
    pDesc = TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    CHECK(pDesc.particleBlendFrames && !pDesc.particleTintFromGlobal);
    CHECK(pDesc.stages[1].isValid && pDesc.stages[1].texCacheId == pDesc.stages[0].texCacheId);
    CHECK(pDesc.stages[0].coordSource == 0 && pDesc.stages[1].coordSource == 1);

    // UseTFactor: UMeshEmitter passes the color of every particle through SetGlobalColor.
    WriteOffset<UBOOL>(pm.mem, kUParticleMaterialBlendFramesOffset, 0);
    WriteOffset<UBOOL>(pm.mem, kUParticleMaterialUseTFactorOffset, 1);
    pDesc = TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    CHECK(!pDesc.particleBlendFrames && pDesc.particleTintFromGlobal);
}

void WriteTga32(const std::filesystem::path& path, int w, int h, std::uint8_t r, std::uint8_t g,
                std::uint8_t b, std::uint8_t a) {
    std::filesystem::create_directories(path.parent_path());
    std::vector<std::uint8_t> bytes(18 + static_cast<std::size_t>(w * h * 4), 0);
    bytes[2] = 2;
    bytes[12] = static_cast<std::uint8_t>(w & 0xff);
    bytes[14] = static_cast<std::uint8_t>(h & 0xff);
    bytes[16] = 32;
    bytes[17] = 0x28;
    for (int i = 0; i < w * h; ++i) {
        bytes[18 + i * 4 + 0] = b;
        bytes[18 + i * 4 + 1] = g;
        bytes[18 + i * 4 + 2] = r;
        bytes[18 + i * 4 + 3] = a;
    }
    WriteFile(path, bytes.data(), bytes.size());
}

void TestV032MaterialFeatures(UrGLBackend& backend) {
    const auto dir = MakeTestDir("urgl-mat-v032-");
    WriteTga24(dir / "Pkg" / "Body_D_D.tga", 4, 4, 180, 120, 80);
    WriteTga24(dir / "Pkg" / "Body_D_N.tga", 4, 4, 128, 128, 255);
    WriteTga32(dir / "Pkg" / "Body_D_ORM.tga", 4, 4, 255, 100, 200, 160);
    WriteTga32(dir / "Pkg" / "Body_D_E.tga", 4, 4, 20, 180, 240, 255);
    WriteTga24(dir / "Pkg" / "Body_D_0_D.tga", 4, 4, 20, 160, 200);
    WriteTga24(dir / "Pkg" / "EmOnly_E.tga", 4, 4, 255, 80, 0);

    const std::filesystem::path iniPath = dir / "UrGLDrv_Materials.ini";
    const std::string iniText =
        "[Pkg.Body_D]\n"
        "PbrReplaceCombiner=true\n"
        "EmissiveOverride=true\n"
        "EmissiveScale=3.5\n"
        "SkinMaskInOrmAlpha=true\n"
        "RimColor=0.2, 0.5, 1.0\n"
        "RimStrength=1.25\n"
        "RimPower=4.0\n"
        "EyeProfile=1\nHairProfile=True\nHairShift=-0.4\nSheen=1.5\nSheenColor=0.2,0.5,1.8\n"
        "SheenRoughness=0.3\nClearcoat=0.8\nClearcoatRoughness=0.06\n"
        "EyeAmbientLift=0.0\n"
        "[Pkg.Body_D_0]\n"
        "EyeProfile=1\n"
        "NormalFrom=Body_D\n"
        "OrmFrom=Body_D\n"
        "SkinMaskInOrmAlpha=true\n"
        "[Pkg.NoPbr]\n"
        "PbrReplaceCombiner=true\n"
        "[Pkg.EmOnly]\n"
        "EmissiveOverride=false\n"
        "EmissiveScale=2.0\n";
    WriteText(iniPath, iniText);

    auto makeName = [](const char* s) {
        FakeNameEntry e{};
        for (std::size_t i = 0; i < 63 && s[i] != '\0'; ++i) e.text[i] = static_cast<TCHAR>(s[i]);
        return e;
    };
    FakeNameEntry nPkg = makeName("Pkg");
    FakeNameEntry nBody = makeName("Body_D");
    FakeNameEntry nVar = makeName("Body_D_0");
    FakeNameEntry nNoPbr = makeName("NoPbr");
    FakeNameEntry nEmOnly = makeName("EmOnly");
    void* namePtrs[5] = {&nPkg, &nBody, &nVar, &nNoPbr, &nEmOnly};
    const FArray savedNames = gStubFNameNames;
    gStubFNameNames = {namePtrs, 5, 5};

    alignas(16) BYTE pkgObj[kStubMatSize]{};
    WriteOffset<INT>(pkgObj, kUObjectNameOffset, 0);

    FakeTexture bodyTex{}, varTex{}, noPbrTex{}, emOnlyTex{}, hmTex{}, specTex{}, specMaskTex{},
        opTex{}, siTex{};
    bodyTex.cacheId = 0x7001;
    varTex.cacheId = 0x7002;
    varTex.uClamp = TC_Clamp;
    noPbrTex.cacheId = 0x7003;
    emOnlyTex.cacheId = 0x7004;
    hmTex.cacheId = 0x7005;
    specTex.cacheId = 0x7006;
    specMaskTex.cacheId = 0x7007;
    opTex.cacheId = 0x7008;
    siTex.cacheId = 0x7009;

    StubMat body = MakeTexture(bodyTex);
    WriteOffset<void*>(body.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(body.mem, kUObjectNameOffset, 1);
    StubMat var = MakeTexture(varTex);
    WriteOffset<void*>(var.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(var.mem, kUObjectNameOffset, 2);
    StubMat noPbr = MakeTexture(noPbrTex);
    WriteOffset<void*>(noPbr.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(noPbr.mem, kUObjectNameOffset, 3);
    StubMat emOnly = MakeTexture(emOnlyTex);
    WriteOffset<void*>(emOnly.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(emOnly.mem, kUObjectNameOffset, 4);
    StubMat hm = MakeTexture(hmTex);
    StubMat spec = MakeTexture(specTex);
    StubMat specMask = MakeTexture(specMaskTex);
    StubMat op = MakeTexture(opTex);
    StubMat si = MakeTexture(siTex);

    SidecarStore sidecars;
    sidecars.Configure(dir, {iniPath});
    backend.SetSidecarDiffuse(true);
    backend.SetSidecarPbr(true);

    // 1. PbrReplaceCombiner=true + EmissiveOverride=true + SkinMaskInOrmAlpha=true + Rim* on UShader.
    StubMat fakeSpecComb = MakeCombiner(2 /* Multiply */, 3, spec.Ptr(), hm.Ptr());
    StubMat diffComb = MakeCombiner(3 /* Add */, 3, fakeSpecComb.Ptr(), body.Ptr());
    StubMat siExpr = MakeColorMod(si.Ptr(), FColor{255, 100, 50, 255});
    // Shader flags: 0x01 TwoSided | 0x04 ModulateStaticLighting2X.
    StubMat sh = MakeShader(diffComb.Ptr(), op.Ptr(), spec.Ptr(), specMask.Ptr(), siExpr.Ptr(),
                            0x05u);
    StubMat cm = MakeColorMod(sh.Ptr(), FColor{192, 255, 128, 255}); // BGRA -> R=128, G=255, B=192
    MaterialDesc desc = TranslateMaterial(backend, sidecars, cm.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Shader);
    CHECK(desc.pbrReplaceCombiner);
    CHECK(desc.diffuseExprRef == kExprUnused);
    CHECK(desc.specularExprRef == kExprUnused);
    CHECK(desc.selfIllumExprRef == kExprUnused);
    CHECK(desc.numCombineNodes == 0);
    CHECK(desc.stages[0].isValid && desc.stages[0].texCacheId >= kSidecarCacheIdBase); // sidecar _D
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == opTex.cacheId);        // Opacity kept
    CHECK(!desc.stages[2].isValid && !desc.stages[2].hasConstColor);                    // Spec cleared
    CHECK(!desc.stages[3].isValid && !desc.stages[3].hasConstColor);                    // SpecMask cleared
    CHECK((desc.legacySlotMask & ((1u << 2) | (1u << 3))) == 0);
    CHECK(desc.stages[4].isValid && desc.stages[4].texCacheId >= kSidecarCacheIdBase);  // _E override
    CHECK(desc.stages[5].isValid && desc.stages[5].texCacheId == desc.stages[4].texCacheId);
    CHECK(desc.stages[4].texCacheId != desc.stages[0].texCacheId);
    CHECK(desc.twoSided && desc.modulateLighting2X);
    CHECK(desc.colorModTint.r < 0.55f && desc.colorModTint.g > 0.95f);
    CHECK(desc.emissiveOverride && desc.emissiveScale == 3.5f);
    CHECK(desc.skinMaskInOrmAlpha && (desc.ormChannels & kOrmHasHeight) == 0);
    CHECK(desc.rimColor.x == 0.2f && desc.rimColor.y == 0.5f && desc.rimColor.z == 1.0f);
    CHECK(desc.rimStrength == 1.25f && desc.rimPower == 4.0f);

    CHECK(desc.eyeProfile && desc.eyeAmbientLift == 0.0f);
    CHECK(desc.hairProfile && desc.hairShift == -0.4f);
    CHECK(desc.sheen == 1.5f && desc.sheenRoughness == 0.3f);
    CHECK(desc.sheenColor.x == 0.2f && desc.sheenColor.y == 0.5f && desc.sheenColor.z == 1.8f);
    CHECK(desc.clearcoat == 0.8f && desc.clearcoatRoughness == 0.06f);

    // 2. PbrReplaceCombiner=true WITHOUT sidecar PBR/diffuse keeps the combiner intact.
    StubMat noPbrComb = MakeCombiner(3 /* Add */, 3, spec.Ptr(), noPbr.Ptr());
    StubMat noPbrSh = MakeShader(noPbrComb.Ptr());
    MaterialDesc noPbrDesc = TranslateMaterial(backend, sidecars, noPbrSh.Ptr(), nullptr, 0.0f, false);
    CHECK(noPbrDesc.mode == MaterialMode::Shader);
    CHECK(noPbrDesc.diffuseExprRef != kExprUnused && noPbrDesc.numCombineNodes > 0);

    // 3. PbrReplaceCombiner=true on standalone UCombiner (e.g. UTComp Mode 3) NEVER bypasses.
    StubMat utcomp = MakeCombiner(2 /* Multiply */, 3, body.Ptr(), spec.Ptr());
    MaterialDesc utcDesc = TranslateMaterial(backend, sidecars, utcomp.Ptr(), nullptr, 0.0f, false);
    CHECK(utcDesc.mode == MaterialMode::Combiner);
    CHECK(!utcDesc.pbrReplaceCombiner);
    CHECK(utcDesc.stages[1].isValid && utcDesc.stages[1].texCacheId == specTex.cacheId);

    // 4. EmissiveOverride=false keeps stock SelfIllumination intact while applying EmissiveScale.
    StubMat emSh = MakeShader(emOnly.Ptr(), nullptr, nullptr, nullptr, si.Ptr());
    MaterialDesc emDesc = TranslateMaterial(backend, sidecars, emSh.Ptr(), nullptr, 0.0f, false);
    CHECK(!emDesc.emissiveOverride && emDesc.emissiveScale == 2.0f);
    CHECK(emDesc.stages[4].isValid && emDesc.stages[4].texCacheId == siTex.cacheId);

    // 5. Team variant with only _D + NormalFrom/OrmFrom gets PBR and shares Body_D's cache ids.
    StubMat varSh = MakeShader(var.Ptr());
    MaterialDesc varDesc = TranslateMaterial(backend, sidecars, varSh.Ptr(), nullptr, 0.0f, false);
    CHECK(varDesc.hasNormalMap && varDesc.normalMapCacheId == desc.normalMapCacheId);
    CHECK(varDesc.hasPbrOrm && varDesc.pbrOrmCacheId == desc.pbrOrmCacheId);
    CHECK(varDesc.hasPbrRm);
    CHECK(varDesc.eyeProfile && varDesc.eyeAmbientLift < 0.0f);
    CHECK(desc.ormHasSkinMask && varDesc.ormHasSkinMask);
    CHECK(varDesc.skinMaskInOrmAlpha && (varDesc.ormChannels & kOrmHasHeight) == 0);

    // The team skin shares the body's images but clamps at the U seam.
    {
        backend.BeginFrame(64, 64);
        StreamLayout layout{};
        layout.streamCount = 1;
        auto& stream = layout.streams[0];
        const float triangle[9] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
        stream.vbo = backend.UploadDynamicVertexBuffer(triangle, sizeof(triangle), &stream.baseOffset);
        stream.stride = 3 * sizeof(float);
        stream.attribCount = 1;
        stream.attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                             static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
        backend.BindVertexStreams(layout);
        backend.BindIndexBuffer(0, 0, 2, 0);
        const auto draw = [&](const MaterialDesc& material) {
            backend.SetMaterial(material);
            backend.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
            const GLuint diffuse = boundSamplers[0];
            std::printf("Shared samplers: diffuse=%u normal=%u ORM=%u\n", diffuse,
                        boundSamplers[kNormalMapTexUnit], boundSamplers[kPbrOrmTexUnit]);
            CHECK(diffuse != 0 && boundSamplers[kNormalMapTexUnit] == diffuse &&
                  boundSamplers[kPbrOrmTexUnit] == diffuse);
            return diffuse;
        };
        const GLuint wrap = draw(desc);
        const GLuint clamp = draw(varDesc);
        CHECK(wrap != clamp);
        const auto originalId = bodyTex.cacheId;
        bodyTex.cacheId = 0x70ff;
        bodyTex.uClamp = TC_Clamp;
        const MaterialDesc alias = TranslateMaterial(backend, sidecars, cm.Ptr(), nullptr, 0.0f, false);
        bodyTex.cacheId = originalId;
        bodyTex.uClamp = TC_Wrap;
        CHECK(alias.stages[0].texCacheId == desc.stages[0].texCacheId);
        CHECK(alias.stages[4].texCacheId == desc.stages[4].texCacheId);
        CHECK(draw(alias) == clamp);
        CHECK(boundSamplers[4] == clamp && boundSamplers[5] == clamp && boundSamplers[1] == wrap);
        CHECK(draw(desc) == wrap);
        CHECK(boundSamplers[4] == wrap && boundSamplers[5] == wrap);
        backend.EndFrame();
    }

    // 6. H1: 24-bit _ORM with SkinMaskInOrmAlpha=true sets ormHasSkinMask=false.
    WriteTga24(dir / "Pkg" / "OpaqueOrm_ORM.tga", 4, 4, 255, 100, 200);
    FakeNameEntry nOpaqueOrm = makeName("OpaqueOrm");
    FakeNameEntry nCombEm = makeName("CombEm");
    void* namePtrs2[7] = {&nPkg, &nBody, &nVar, &nNoPbr, &nEmOnly, &nOpaqueOrm, &nCombEm};
    gStubFNameNames = {namePtrs2, 7, 7};
    const std::string iniText2 = iniText +
                                 "[Pkg.OpaqueOrm]\n"
                                 "SkinMaskInOrmAlpha=true\n"
                                 "[Pkg.CombEm]\n"
                                 "EmissiveOverride=true\n";
    WriteText(iniPath, iniText2);
    WriteTga24(dir / "Pkg" / "CombEm_E.tga", 4, 4, 255, 100, 0);
    sidecars.Clear();
    FakeTexture opaqueOrmTex{}, combEmTex{}, leaf4Tex{}, leaf5Tex{}, leaf6Tex{}, leaf7Tex{};
    opaqueOrmTex.cacheId = 0x7010;
    combEmTex.cacheId = 0x7011;
    leaf4Tex.cacheId = 0x7012;
    leaf5Tex.cacheId = 0x7013;
    leaf6Tex.cacheId = 0x7014;
    leaf7Tex.cacheId = 0x7015;
    leaf7Tex.bgra[3] = 0;
    StubMat opaqueOrm = MakeTexture(opaqueOrmTex);
    WriteOffset<void*>(opaqueOrm.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(opaqueOrm.mem, kUObjectNameOffset, 5);
    StubMat combEm = MakeTexture(combEmTex);
    WriteOffset<void*>(combEm.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(combEm.mem, kUObjectNameOffset, 6);
    StubMat leaf4 = MakeTexture(leaf4Tex);
    StubMat leaf5 = MakeTexture(leaf5Tex);
    StubMat leaf6 = MakeTexture(leaf6Tex);
    StubMat leaf7 = MakeTexture(leaf7Tex);
    StubMat opaqueOrmSh = MakeShader(opaqueOrm.Ptr());
    MaterialDesc opaqueOrmDesc =
        TranslateMaterial(backend, sidecars, opaqueOrmSh.Ptr(), nullptr, 0.0f, false);
    CHECK(opaqueOrmDesc.hasPbrOrm && opaqueOrmDesc.skinMaskInOrmAlpha &&
          !opaqueOrmDesc.ormHasSkinMask);

    // 7. M1: PbrReplaceCombiner preserves ColorModifier tint on UShader.Diffuse.
    //    (a) ColorModifier wrapping plain UTexture: never bypassed; tint lives in diffuseExprRef.
    StubMat diffCmTex = MakeColorMod(body.Ptr(), FColor{64, 128, 255, 255}); // BGRA -> R=255,G=128,B=64
    StubMat m1TexSh = MakeShader(diffCmTex.Ptr(), nullptr, spec.Ptr(), specMask.Ptr(), nullptr);
    MaterialDesc m1TexDesc = TranslateMaterial(backend, sidecars, m1TexSh.Ptr(), nullptr, 0.0f, false);
    CHECK(m1TexDesc.mode == MaterialMode::Shader && m1TexDesc.pbrReplaceCombiner);
    CHECK(m1TexDesc.diffuseExprRef != kExprUnused && m1TexDesc.numCombineNodes > 0);
    CHECK(m1TexDesc.extraConstColors[0].r > 0.95f && m1TexDesc.extraConstColors[0].b < 0.3f);
    CHECK(!m1TexDesc.stages[2].isValid && !m1TexDesc.stages[3].isValid); // Spec still replaced

    //    (b) ColorModifier wrapping UCombiner (no SelfIllum): bypassed with tint folded into colorModTint.
    StubMat diffCmComb = MakeColorMod(diffComb.Ptr(), FColor{64, 128, 255, 255});
    StubMat m1CombSh = MakeShader(diffCmComb.Ptr(), nullptr, spec.Ptr(), specMask.Ptr(), nullptr);
    // Use OpaqueOrm (no _E sidecar) so hasActiveSelfIllum is false.
    StubMat fakeSpecCombNoEm = MakeCombiner(2, 3, spec.Ptr(), hm.Ptr());
    StubMat diffCombNoEm = MakeCombiner(3, 3, fakeSpecCombNoEm.Ptr(), opaqueOrm.Ptr());
    StubMat diffCmCombNoEm = MakeColorMod(diffCombNoEm.Ptr(), FColor{64, 128, 255, 255});
    StubMat m1NoEmSh = MakeShader(diffCmCombNoEm.Ptr(), nullptr, spec.Ptr(), specMask.Ptr(), nullptr);
    MaterialDesc m1NoEmDesc =
        TranslateMaterial(backend, sidecars, m1NoEmSh.Ptr(), nullptr, 0.0f, false);
    // OpaqueOrm doesn't set PbrReplaceCombiner, so give Body_D an explicit test via m1CombSh?
    // Wait: Body_D has Body_D_E + EmissiveOverride=true, so m1CombSh tests case (c) (SelfIllum active)!
    CHECK(m1CombSh.Ptr() != nullptr);
    MaterialDesc m1WithEmDesc =
        TranslateMaterial(backend, sidecars, m1CombSh.Ptr(), nullptr, 0.0f, false);
    CHECK(m1WithEmDesc.diffuseExprRef != kExprUnused && m1WithEmDesc.numCombineNodes > 0);
    CHECK(m1NoEmDesc.mode == MaterialMode::Shader);

    // Only leaf7 is transparent. Follow the compiled alpha path through the operations below.
    const auto diffuseAlpha = [&](const MaterialDesc& d) {
        int alpha[kMaxCombineNodes]{};
        int count = 0;
        const auto read = [&](int ref) {
            if (ref >= kExprNodeBase && ref - kExprNodeBase < count)
                return alpha[ref - kExprNodeBase];
            if (ref < kExprStageBase || ref >= kExprStageBase + static_cast<int>(kMaxTexStages))
                return -1;
            const auto& stage = d.stages[ref - kExprStageBase];
            if (!stage.isValid) return -1;
            return stage.texCacheId == leaf7Tex.cacheId ? leaf7Tex.bgra[3] : 255;
        };
        for (; count < d.numCombineNodes && count < static_cast<int>(kMaxCombineNodes); ++count) {
            const auto& node = d.combineNodes[count];
            const int a = read(node.arg1);
            const int b = read(node.arg2);
            if (node.alphaOp == AlphaOp::UseAlphaMat1) alpha[count] = a;
            else if (node.alphaOp == AlphaOp::UseAlphaMat2) alpha[count] = b;
            else if (node.alphaOp == AlphaOp::Multiply && a >= 0 && b >= 0)
                alpha[count] = a * b / 255;
            else return -1;
        }
        return read(d.diffuseExprRef);
    };

    // The diffuse tree supplies coverage when a masked shader has no separate opacity.
    StubMat input = MakeOpacityMod(opaqueOrm.Ptr(), leaf7.Ptr());
    StubMat inner = MakeCombiner(0, 3, input.Ptr(), hm.Ptr());
    StubMat outer = MakeOpacityMod(diffCombNoEm.Ptr(), leaf7.Ptr());
    StubMat second = MakeCombiner(0, 4, opaqueOrm.Ptr(), leaf7.Ptr());
    const auto checkMasked = [&](bool replace) {
        for (auto* diffuse : {inner.Ptr(), outer.Ptr(), second.Ptr()}) {
            StubMat shader = MakeShader(diffuse);
            WriteOffset<BYTE>(shader.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
            const auto d = TranslateMaterial(backend, sidecars, shader.Ptr(), nullptr, 0.0f, false);
            CHECK(d.alphaTest && d.hasPbrOrm && d.pbrReplaceCombiner == replace);
            CHECK((d.legacySlotMask & (1u << 1u)) == 0);
            CHECK(diffuseAlpha(d) == 0);
        }
    };
    checkMasked(false);

    // Add PbrReplaceCombiner=true to OpaqueOrm and re-test case (b).
    // The new line goes under [Pkg.OpaqueOrm], in a section of its own at the end.
    WriteText(iniPath, iniText2 + "[Pkg.OpaqueOrm]\nPbrReplaceCombiner=true\n");
    sidecars.Clear();
    checkMasked(true);
    MaterialDesc m1FoldDesc =
        TranslateMaterial(backend, sidecars, m1NoEmSh.Ptr(), nullptr, 0.0f, false);
    CHECK(m1FoldDesc.diffuseExprRef == kExprUnused && m1FoldDesc.numCombineNodes == 0);
    CHECK(m1FoldDesc.colorModTint.r > 0.95f && m1FoldDesc.colorModTint.g > 0.45f &&
          m1FoldDesc.colorModTint.g < 0.55f && m1FoldDesc.colorModTint.b < 0.3f);

    // A combiner input can hide a tint or vertex color inside another shader's diffuse.
    StubMat red = MakeColorMod(opaqueOrm.Ptr(), FColor{0, 0, 255, 255});
    StubMat tintedShader = MakeShader(red.Ptr());
    StubMat tintedInput = MakeCombiner(0, 3, tintedShader.Ptr(), nullptr);
    StubMat tinted = MakeShader(tintedInput.Ptr());
    const auto tint = TranslateMaterial(backend, sidecars, tinted.Ptr(), nullptr, 0.0f, false);
    CHECK(tint.pbrReplaceCombiner && tint.hasPbrOrm);
    CHECK(tint.diffuseExprRef == kExprNodeBase + 1 && tint.combineNodes[1].arg1 == kExprNodeBase);
    CHECK(tint.combineNodes[0].op == CombineOp::Multiply &&
          tint.combineNodes[0].arg2 == kExprConstBase);
    CHECK(Near(tint.extraConstColors[0].r, 1.0f) && Near(tint.extraConstColors[0].g, 0.0f) &&
          Near(tint.extraConstColors[0].b, 0.0f));

    StubMat vertex = MakeVertexColor();
    StubMat vertexShader = MakeShader(vertex.Ptr());
    StubMat vertexInput = MakeCombiner(2, 3, opaqueOrm.Ptr(), vertexShader.Ptr());
    StubMat colored = MakeShader(vertexInput.Ptr());
    const auto vc = TranslateMaterial(backend, sidecars, colored.Ptr(), nullptr, 0.0f, false);
    CHECK(vc.pbrReplaceCombiner && vc.hasPbrOrm);
    CHECK(vc.diffuseExprRef == kExprNodeBase && vc.combineNodes[0].arg2 == kExprVertexColor);
    CHECK(vc.exprUsesVertexColorRgb);

    // 8. M2: EmissiveOverride=true on MaterialMode::Combiner never clobbers stages 4/5.
    StubMat cInner1 = MakeCombiner(2, 3, leaf4.Ptr(), leaf5.Ptr());
    StubMat cInner2 = MakeCombiner(3, 3, leaf6.Ptr(), hm.Ptr());
    StubMat cInner3 = MakeCombiner(2, 3, leaf7.Ptr(), cInner2.Ptr());
    StubMat cOuter = MakeCombiner(2, 3, cInner1.Ptr(), cInner3.Ptr());
    StubMat cRoot = MakeCombiner(3, 3, combEm.Ptr(), cOuter.Ptr());
    MaterialDesc cDesc = TranslateMaterial(backend, sidecars, cRoot.Ptr(), nullptr, 0.0f, false);
    CHECK(cDesc.mode == MaterialMode::Combiner);
    CHECK(!cDesc.emissiveOverride);
    CHECK(cDesc.stages[4].isValid && cDesc.stages[4].texCacheId < kSidecarCacheIdBase);
    CHECK(cDesc.stages[5].isValid && cDesc.stages[5].texCacheId < kSidecarCacheIdBase);

    // An opacity expression promotes a plain texture to Shader and borrows stage 4.
    StubMat ab = MakeCombiner(2, 1, leaf4.Ptr(), leaf5.Ptr());
    StubMat cd = MakeCombiner(2, 1, leaf6.Ptr(), leaf7.Ptr());
    StubMat opacity = MakeCombiner(2, 1, ab.Ptr(), cd.Ptr());
    StubMat wrapped = MakeOpacityMod(combEm.Ptr(), opacity.Ptr());
    MaterialDesc masked = TranslateMaterial(backend, sidecars, wrapped.Ptr(), nullptr, 0.0f, false);
    CHECK(masked.mode == MaterialMode::Shader && masked.emissiveOverride);
    CHECK(diffuseAlpha(masked) == 0);
    CHECK(masked.stages[4].texCacheId == leaf7Tex.cacheId);
    CHECK((masked.legacySlotMask & ((1u << 4u) | (1u << 5u))) == 0);
    CHECK(!masked.stages[5].isValid);

    StubMat shortOpacity = MakeOpacityMod(combEm.Ptr(), ab.Ptr());
    StubMat shortShader = MakeShader(combEm.Ptr(), ab.Ptr());
    for (StubMat* m : {&shortOpacity, &shortShader}) {
        const auto glow = TranslateMaterial(backend, sidecars, m->Ptr(), nullptr, 0.0f, false);
        CHECK(diffuseAlpha(glow) == 255);
        CHECK(glow.stages[4].isValid && glow.stages[4].texCacheId >= kSidecarCacheIdBase);
        CHECK(glow.stages[5].isValid && glow.stages[5].texCacheId == glow.stages[4].texCacheId);
    }

    // A Shader's own Opacity of four pictures fits next to our glow map, which is its own mask.
    const auto holds = [](const MaterialDesc& d, const FakeTexture& tex) {
        return std::any_of(std::begin(d.stages), std::end(d.stages), [&](const TexStageDesc& s) {
            return s.isValid && s.texCacheId == tex.cacheId;
        });
    };
    StubMat fullShader = MakeShader(combEm.Ptr(), opacity.Ptr());
    masked = TranslateMaterial(backend, sidecars, fullShader.Ptr(), nullptr, 0.0f, false);
    CHECK(masked.mode == MaterialMode::Shader && diffuseAlpha(masked) == 0);
    CHECK(masked.stages[4].isValid && masked.stages[4].texCacheId >= kSidecarCacheIdBase);
    CHECK((masked.legacySlotMask & ((1u << 4u) | (1u << 5u))) == (1u << 4u));
    CHECK(masked.selfIllumMaskExpr == kExprStageBase + 4);
    for (const FakeTexture* t : {&leaf4Tex, &leaf5Tex, &leaf6Tex, &leaf7Tex}) CHECK(holds(masked, *t));

    // With five there is one too many. The stock pictures go before our glow map.
    StubMat opacity5 = MakeCombiner(2, 1, opacity.Ptr(), hm.Ptr());
    StubMat fullShader5 = MakeShader(combEm.Ptr(), opacity5.Ptr());
    masked = TranslateMaterial(backend, sidecars, fullShader5.Ptr(), nullptr, 0.0f, false);
    CHECK(masked.mode == MaterialMode::Shader && diffuseAlpha(masked) == 0);
    CHECK((masked.legacySlotMask & ((1u << 4u) | (1u << 5u))) == 0);
    for (const FakeTexture* t : {&leaf4Tex, &leaf5Tex, &leaf6Tex, &leaf7Tex}) CHECK(holds(masked, *t));
    for (const TexStageDesc& stage : masked.stages) {
        CHECK(!stage.isValid || stage.texCacheId < kSidecarCacheIdBase ||
              &stage == &masked.stages[0]);
    }

    gStubFNameNames = savedNames;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void TestProjectorAndOverlayMaterials(UrGLBackend& backend) {
    const auto dir = MakeTestDir("urgl-mat-v033-");
    WriteTga24(dir / "CharPkg" / "Body_D_D.tga", 4, 4, 180, 120, 80);
    WriteTga24(dir / "CharPkg" / "Body_D_N.tga", 4, 4, 128, 128, 255);
    WriteTga32(dir / "CharPkg" / "Body_D_ORM.tga", 4, 4, 255, 100, 200, 255);
    WriteTga32(dir / "CharPkg" / "Body_D_E.tga", 4, 4, 0, 220, 255, 255);
    const std::filesystem::path iniPath = dir / "UrGLDrv_Materials.ini";
    const std::string iniText =
        "[CharPkg.Body_D]\n"
        "PbrReplaceCombiner=true\n"
        "EmissiveOverride=true\n"
        "EmissiveScale=2.5\n"
        "SkinMaskInOrmAlpha=true\n";
    WriteText(iniPath, iniText);

    auto makeName = [](const char* s) {
        FakeNameEntry e{};
        for (std::size_t i = 0; i < 63 && s[i] != '\0'; ++i) e.text[i] = static_cast<TCHAR>(s[i]);
        return e;
    };
    FakeNameEntry nCharPkg = makeName("CharPkg");
    FakeNameEntry nBody = makeName("Body_D");
    FakeNameEntry nTransient = makeName("Transient");
    FakeNameEntry nXGame = makeName("XGameShaders");
    FakeNameEntry nShield = makeName("PlayerShieldSh");
    FakeNameEntry nMatPkg = makeName("CharMats");
    FakeNameEntry nFb = makeName("FinalBlend0");
    void* namePtrs[7] = {&nCharPkg, &nBody, &nTransient, &nXGame, &nShield, &nMatPkg, &nFb};
    const FArray savedNames = gStubFNameNames;
    gStubFNameNames = {namePtrs, 7, 7};

    alignas(16) BYTE charPkgObj[kStubMatSize]{};
    WriteOffset<INT>(charPkgObj, kUObjectNameOffset, 0);
    alignas(16) BYTE transientPkgObj[kStubMatSize]{};
    WriteOffset<INT>(transientPkgObj, kUObjectNameOffset, 2);
    alignas(16) BYTE xgamePkgObj[kStubMatSize]{};
    WriteOffset<INT>(xgamePkgObj, kUObjectNameOffset, 3);
    alignas(16) BYTE matPkgObj[kStubMatSize]{};
    WriteOffset<INT>(matPkgObj, kUObjectNameOffset, 5);

    FakeTexture bodyTex{}, fakeSpecTex{}, shieldTex{}, gradTex{}, projTex{}, ovSiTex{};
    bodyTex.cacheId = 0x8001;
    fakeSpecTex.cacheId = 0x8002;
    shieldTex.cacheId = 0x8003;
    gradTex.cacheId = 0x8004;
    projTex.cacheId = 0x8005;
    ovSiTex.cacheId = 0x8006;

    StubMat body = MakeTexture(bodyTex);
    WriteOffset<void*>(body.mem, kUObjectOuterOffset, charPkgObj);
    WriteOffset<INT>(body.mem, kUObjectNameOffset, 1);
    StubMat fakeSpec = MakeTexture(fakeSpecTex);
    StubMat shield = MakeTexture(shieldTex);
    StubMat grad = MakeTexture(gradTex);
    StubMat proj = MakeTexture(projTex);
    StubMat ovSi = MakeTexture(ovSiTex);
    StubMat overlayConst = MakeConstant(FColor{255, 255, 255, 255});

    SidecarStore sidecars;
    sidecars.Configure(dir, {iniPath});
    backend.SetSidecarDiffuse(true);
    backend.SetSidecarPbr(true);

    // 1. UProjectorMaterial: dynamic projected shadow with Gradient + PB_Modulate.
    StubMat dynProj(gBaseVtbl, MT_ProjectorMaterial, gStubUProjectorMaterialClass);
    WriteOffset<UMaterial*>(dynProj.mem, kUProjectorMaterialGradientOffset, grad.Ptr());
    WriteOffset<UMaterial*>(dynProj.mem, kUProjectorMaterialProjectedOffset, proj.Ptr());
    WriteOffset<BYTE>(dynProj.mem, kUProjectorMaterialFrameBufferBlendingOffset, 1); // PB_Modulate
    FMatrix pm{};
    pm.Planes[0].X = 0.5f;
    pm.Planes[1].Y = 0.5f;
    pm.Planes[2].Z = 1.0f;
    pm.Planes[3].Z = 64.0f;
    pm.Planes[3].W = 1.0f;
    WriteOffset<FMatrix>(dynProj.mem, kUProjectorMaterialMatrixOffset, pm);
    FMatrix gm{};
    gm.Planes[2].X = 0.005f;
    gm.Planes[3].W = 1.0f;
    WriteOffset<FMatrix>(dynProj.mem, kUProjectorMaterialGradientMatrixOffset, gm);
    WriteOffset<DWORD>(dynProj.mem, kUProjectorMaterialFlagsOffset, 0x05u); // bProjected | bGradient
    MaterialDesc dProj = TranslateMaterial(backend, sidecars, dynProj.Ptr(), nullptr, 0.0f, false);
    CHECK(dProj.mode == MaterialMode::Projector);
    CHECK(dProj.unlit && !dProj.useVertexColor && dProj.blendMode == BlendMode::Modulate);
    CHECK(!dProj.zWrite && dProj.zTest);
    CHECK(dProj.stages[0].isValid && dProj.stages[0].texCacheId == projTex.cacheId);
    CHECK(dProj.stages[0].coordSource == kTexCoordSourceProjectorCoords && dProj.stages[0].projected);
    CHECK(Near(dProj.stages[0].texMatrix.m[14], 64.0f));
    CHECK(dProj.stages[1].isValid && dProj.stages[1].texCacheId == gradTex.cacheId);
    CHECK(dProj.stages[1].coordSource == kTexCoordSourceProjectorCoords && !dProj.stages[1].projected);
    CHECK(Near(dProj.stages[1].texMatrix.m[8], 0.005f));

    // 2. UProjectorMaterial: PB_Add maps to Additive (GL_ONE, GL_ONE), not Translucent.
    WriteOffset<BYTE>(dynProj.mem, kUProjectorMaterialFrameBufferBlendingOffset, 3); // PB_Add
    MaterialDesc dAdd = TranslateMaterial(backend, sidecars, dynProj.Ptr(), nullptr, 0.0f, false);
    CHECK(dAdd.mode == MaterialMode::Projector && dAdd.blendMode == BlendMode::Additive);

    // 3. UProjectorMaterial: bStaticProjector uses stream 0 UVs, identity matrix, vertex fade,
    // and ALWAYS enables projective UV division (matching OpenGLDrv.so 0x30e2a) even when
    // bProjected (bit 0) is cleared, as UT2004 BSP ShadowProjector draws pass flags=0x20.
    WriteOffset<BYTE>(dynProj.mem, kUProjectorMaterialFrameBufferBlendingOffset, 1);
    WriteOffset<DWORD>(dynProj.mem, kUProjectorMaterialFlagsOffset, 0x20u); // bStaticProjector only (bProjected=0)
    MaterialDesc dStatBsp = TranslateMaterial(backend, sidecars, dynProj.Ptr(), nullptr, 0.0f, false);
    CHECK(dStatBsp.mode == MaterialMode::Projector && dStatBsp.useVertexColor);
    CHECK(dStatBsp.stages[0].coordSource == 0 && dStatBsp.stages[0].projected);
    CHECK(Near(dStatBsp.stages[0].texMatrix.m[0], 1.0f) && Near(dStatBsp.stages[0].texMatrix.m[14], 0.0f));
    CHECK(!dStatBsp.stages[1].isValid);
    WriteOffset<DWORD>(dynProj.mem, kUProjectorMaterialFlagsOffset, 0x25u); // bProjected | bGradient | bStaticProjector
    MaterialDesc dStat = TranslateMaterial(backend, sidecars, dynProj.Ptr(), nullptr, 0.0f, false);
    CHECK(dStat.mode == MaterialMode::Projector && dStat.useVertexColor);
    CHECK(dStat.stages[0].coordSource == 0 && dStat.stages[0].projected);
    CHECK(Near(dStat.stages[0].texMatrix.m[0], 1.0f) && Near(dStat.stages[0].texMatrix.m[14], 0.0f));
    CHECK(!dStat.stages[1].isValid);
    // bProjectOnBackfaces does not switch off the vertex fade of a plain static projector.
    WriteOffset<DWORD>(dynProj.mem, kUProjectorMaterialFlagsOffset, 0x30u);
    MaterialDesc dStatBackfaces =
        TranslateMaterial(backend, sidecars, dynProj.Ptr(), nullptr, 0.0f, false);
    CHECK(dStatBackfaces.useVertexColor && dStatBackfaces.stages[0].projected);

    // 4. Normal character shader in a different mats package (UT3Mats_* -> UT3Tex_*) without
    //    overlay wrapper still replaces fake specular via PbrReplaceCombiner=true.
    StubMat diffComb = MakeCombiner(3, 3, body.Ptr(), fakeSpec.Ptr());
    StubMat charSh = MakeShader(diffComb.Ptr(), nullptr, fakeSpec.Ptr(), body.Ptr(), nullptr);
    WriteOffset<void*>(charSh.mem, kUObjectOuterOffset, matPkgObj);
    WriteOffset<INT>(charSh.mem, kUObjectNameOffset, 1);
    StubMat charFb = MakeFinalBlend(charSh.Ptr(), 0 /* FB_Overwrite */, 0x03u, 0);
    WriteOffset<void*>(charFb.mem, kUObjectOuterOffset, matPkgObj);
    WriteOffset<INT>(charFb.mem, kUObjectNameOffset, 6);
    MaterialDesc charDesc = TranslateMaterial(backend, sidecars, charFb.Ptr(), nullptr, 0.0f, false);
    CHECK(charDesc.mode == MaterialMode::Shader && !charDesc.preserveSpecularOverlay);
    CHECK(charDesc.diffuseExprRef == kExprUnused);
    CHECK(!charDesc.stages[2].isValid && !charDesc.stages[3].isValid);
    CHECK(charDesc.stages[4].isValid && charDesc.stages[4].texCacheId >= kSidecarCacheIdBase);

    // 5. ApplyOverlayMaterial Case A: Transient UFinalBlend wrapping PlayerShieldSh over charFb.
    //    Must preserve Specular + SpecularityMask, keep clean PBR diffuse, bypass skin reflDamp,
    //    and avoid EmissiveOverride masking holes over the shield.
    StubMat shieldSh = MakeShader(diffComb.Ptr(), nullptr, shield.Ptr(), overlayConst.Ptr(), nullptr);
    WriteOffset<void*>(shieldSh.mem, kUObjectOuterOffset, xgamePkgObj);
    WriteOffset<INT>(shieldSh.mem, kUObjectNameOffset, 4);
    StubMat transientFb = MakeFinalBlend(shieldSh.Ptr(), 0 /* FB_Overwrite */, 0x03u, 0);
    WriteOffset<void*>(transientFb.mem, kUObjectOuterOffset, transientPkgObj);
    WriteOffset<INT>(transientFb.mem, kUObjectNameOffset, 6);
    WriteOffset<UMaterial*>(transientFb.mem, kUMaterialFallbackMaterialOffset, charFb.Ptr());
    MaterialDesc ovFbDesc =
        TranslateMaterial(backend, sidecars, transientFb.Ptr(), nullptr, 0.0f, false);
    CHECK(ovFbDesc.mode == MaterialMode::Shader && ovFbDesc.preserveSpecularOverlay);
    CHECK(ovFbDesc.diffuseExprRef == kExprUnused);
    CHECK(ovFbDesc.stages[0].isValid && ovFbDesc.stages[0].texCacheId >= kSidecarCacheIdBase);
    CHECK(ovFbDesc.stages[2].isValid && ovFbDesc.stages[2].texCacheId == shieldTex.cacheId);
    CHECK(ovFbDesc.stages[3].hasConstColor);
    CHECK((ovFbDesc.legacySlotMask & ((1u << 2) | (1u << 3))) == ((1u << 2) | (1u << 3)));
    CHECK(!ovFbDesc.stages[4].isValid && !ovFbDesc.stages[5].isValid);

    // 6. ApplyOverlayMaterial Case B: direct OverlayShader with FallbackMaterial = charSh (opaque base).
    //    Also verify an overlay shader's own SelfIllumination is preserved against EmissiveOverride.
    StubMat directOv = MakeShader(body.Ptr(), nullptr, shield.Ptr(), overlayConst.Ptr(), ovSi.Ptr());
    WriteOffset<void*>(directOv.mem, kUObjectOuterOffset, xgamePkgObj);
    WriteOffset<INT>(directOv.mem, kUObjectNameOffset, 4);
    WriteOffset<UMaterial*>(directOv.mem, kUMaterialFallbackMaterialOffset, charSh.Ptr());
    MaterialDesc ovDirectDesc =
        TranslateMaterial(backend, sidecars, directOv.Ptr(), nullptr, 0.0f, false);
    CHECK(ovDirectDesc.preserveSpecularOverlay);
    CHECK(ovDirectDesc.stages[2].isValid && ovDirectDesc.stages[2].texCacheId == shieldTex.cacheId);
    CHECK(ovDirectDesc.stages[3].hasConstColor);
    CHECK(ovDirectDesc.stages[4].isValid && ovDirectDesc.stages[4].texCacheId == ovSiTex.cacheId);

    // 7. ApplyOverlayMaterial Case C: direct OverlayShader over plain UTexture (cross-package fallback).
    StubMat texOv = MakeShader(body.Ptr(), nullptr, shield.Ptr(), nullptr, nullptr);
    WriteOffset<void*>(texOv.mem, kUObjectOuterOffset, xgamePkgObj);
    WriteOffset<INT>(texOv.mem, kUObjectNameOffset, 4);
    WriteOffset<UMaterial*>(texOv.mem, kUMaterialFallbackMaterialOffset, body.Ptr());
    MaterialDesc ovTexDesc = TranslateMaterial(backend, sidecars, texOv.Ptr(), nullptr, 0.0f, false);
    CHECK(ovTexDesc.preserveSpecularOverlay);
    CHECK(ovTexDesc.stages[2].isValid && ovTexDesc.stages[2].texCacheId == shieldTex.cacheId);

    // 8. Authored non-overlay UShaders that declare FallbackMaterial must NOT be misclassified
    //    as overlays (both unrelated lower-detail fallback and same-package texture fallback).
    StubMat authoredUnrelatedFb =
        MakeShader(diffComb.Ptr(), nullptr, fakeSpec.Ptr(), body.Ptr(), nullptr);
    WriteOffset<void*>(authoredUnrelatedFb.mem, kUObjectOuterOffset, matPkgObj);
    WriteOffset<INT>(authoredUnrelatedFb.mem, kUObjectNameOffset, 1);
    WriteOffset<UMaterial*>(authoredUnrelatedFb.mem, kUMaterialFallbackMaterialOffset,
                            fakeSpec.Ptr());
    MaterialDesc authUnrelDesc =
        TranslateMaterial(backend, sidecars, authoredUnrelatedFb.Ptr(), nullptr, 0.0f, false);
    CHECK(!authUnrelDesc.preserveSpecularOverlay);
    CHECK(!authUnrelDesc.stages[2].isValid && !authUnrelDesc.stages[3].isValid);

    StubMat authoredSamePkgFb = MakeShader(body.Ptr(), nullptr, fakeSpec.Ptr(), body.Ptr(), nullptr);
    WriteOffset<void*>(authoredSamePkgFb.mem, kUObjectOuterOffset, charPkgObj);
    WriteOffset<INT>(authoredSamePkgFb.mem, kUObjectNameOffset, 1);
    WriteOffset<UMaterial*>(authoredSamePkgFb.mem, kUMaterialFallbackMaterialOffset, body.Ptr());
    MaterialDesc authSameDesc =
        TranslateMaterial(backend, sidecars, authoredSamePkgFb.Ptr(), nullptr, 0.0f, false);
    CHECK(!authSameDesc.preserveSpecularOverlay);
    CHECK(!authSameDesc.stages[2].isValid && !authSameDesc.stages[3].isValid);

    // 9. Overlay shader with PbrReplaceCombiner=true and a combiner SpecularityMask keeps its mask expr.
    StubMat maskComb = MakeCombiner(2, 0, shield.Ptr(), body.Ptr());
    StubMat maskOv = MakeShader(diffComb.Ptr(), nullptr, shield.Ptr(), maskComb.Ptr(), nullptr);
    WriteOffset<void*>(maskOv.mem, kUObjectOuterOffset, xgamePkgObj);
    WriteOffset<INT>(maskOv.mem, kUObjectNameOffset, 4);
    WriteOffset<UMaterial*>(maskOv.mem, kUMaterialFallbackMaterialOffset, charSh.Ptr());
    MaterialDesc maskOvDesc =
        TranslateMaterial(backend, sidecars, maskOv.Ptr(), nullptr, 0.0f, false);
    CHECK(maskOvDesc.preserveSpecularOverlay);
    CHECK(maskOvDesc.specMaskExpr >= urgl::kExprNodeBase);

    // 10. Opacity/SelfIllumination-only overlays (specMat == nullptr): detected only when
    //     Transient or wrapping a UFinalBlend fallback, never for normal authored shaders.
    StubMat siOvTransient = MakeShader(body.Ptr(), nullptr, nullptr, nullptr, ovSi.Ptr());
    WriteOffset<void*>(siOvTransient.mem, kUObjectOuterOffset, transientPkgObj);
    WriteOffset<INT>(siOvTransient.mem, kUObjectNameOffset, 4);
    WriteOffset<UMaterial*>(siOvTransient.mem, kUMaterialFallbackMaterialOffset, charSh.Ptr());
    MaterialDesc siOvTransDesc =
        TranslateMaterial(backend, sidecars, siOvTransient.Ptr(), nullptr, 0.0f, false);
    CHECK(siOvTransDesc.preserveSpecularOverlay);

    StubMat opOvFb = MakeShader(body.Ptr(), ovSi.Ptr(), nullptr, nullptr, nullptr);
    WriteOffset<void*>(opOvFb.mem, kUObjectOuterOffset, xgamePkgObj);
    WriteOffset<INT>(opOvFb.mem, kUObjectNameOffset, 4);
    WriteOffset<UMaterial*>(opOvFb.mem, kUMaterialFallbackMaterialOffset, charFb.Ptr());
    MaterialDesc opOvFbDesc =
        TranslateMaterial(backend, sidecars, opOvFb.Ptr(), nullptr, 0.0f, false);
    CHECK(opOvFbDesc.preserveSpecularOverlay);

    StubMat authoredSiNoSpec = MakeShader(body.Ptr(), nullptr, nullptr, nullptr, ovSi.Ptr());
    WriteOffset<void*>(authoredSiNoSpec.mem, kUObjectOuterOffset, matPkgObj);
    WriteOffset<INT>(authoredSiNoSpec.mem, kUObjectNameOffset, 1);
    WriteOffset<UMaterial*>(authoredSiNoSpec.mem, kUMaterialFallbackMaterialOffset, charSh.Ptr());
    MaterialDesc authSiNoSpecDesc =
        TranslateMaterial(backend, sidecars, authoredSiNoSpec.Ptr(), nullptr, 0.0f, false);
    CHECK(!authSiNoSpecDesc.preserveSpecularOverlay);

    StubMat authoredBareFb = MakeShader(body.Ptr(), nullptr, nullptr, nullptr, nullptr);
    WriteOffset<void*>(authoredBareFb.mem, kUObjectOuterOffset, matPkgObj);
    WriteOffset<INT>(authoredBareFb.mem, kUObjectNameOffset, 1);
    WriteOffset<UMaterial*>(authoredBareFb.mem, kUMaterialFallbackMaterialOffset, charFb.Ptr());
    MaterialDesc authBareFbDesc =
        TranslateMaterial(backend, sidecars, authoredBareFb.Ptr(), nullptr, 0.0f, false);
    CHECK(!authBareFbDesc.preserveSpecularOverlay);

    StubMat authoredSiTexFb = MakeShader(body.Ptr(), nullptr, nullptr, nullptr, ovSi.Ptr());
    WriteOffset<void*>(authoredSiTexFb.mem, kUObjectOuterOffset, matPkgObj);
    WriteOffset<INT>(authoredSiTexFb.mem, kUObjectNameOffset, 1);
    WriteOffset<UMaterial*>(authoredSiTexFb.mem, kUMaterialFallbackMaterialOffset, body.Ptr());
    MaterialDesc authSiTexFbDesc =
        TranslateMaterial(backend, sidecars, authoredSiTexFb.Ptr(), nullptr, 0.0f, false);
    CHECK(!authSiTexFbDesc.preserveSpecularOverlay);

    gStubFNameNames = savedNames;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void TestDetailNormalMapNeedsSidecarPbr(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture diffTex{};
    diffTex.cacheId = 0x8001;
    FakeTexture normalTex{};
    normalTex.cacheId = 0x8002;
    normalTex.bgra[0] = 255; // B
    StubMat diff = MakeTexture(diffTex);
    StubMat normal = MakeTexture(normalTex);
    StubMat sh = MakeShader(diff.Ptr(), diff.Ptr());
    WriteOffset<UMaterial*>(sh.mem, kUShaderDetailOffset, normal.Ptr());
    WriteOffset<FLOAT>(sh.mem, kUShaderDetailScaleOffset, 1.0f);

    backend.SetSidecarPbr(false);
    MaterialDesc desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(!desc.hasNormalMap && !desc.hasDetail); // stock: no detail with an Opacity
    CHECK(desc.alphaCutout == 0.0f);
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    WriteOffset<UMaterial*>(sh.mem, kUShaderOpacityOffset, nullptr);
    desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(!desc.hasNormalMap);
    CHECK(desc.hasDetail && desc.detailCacheId == normalTex.cacheId);
    CHECK(Near(desc.detailScale, 1.0f));
    WriteOffset<UMaterial*>(sh.mem, kUShaderOpacityOffset, diff.Ptr());

    backend.SetSidecarPbr(true);
    desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.hasNormalMap && desc.normalMapCacheId == normalTex.cacheId);
    CHECK(!desc.hasDetail);
    CHECK(Near(desc.alphaCutout, 0.5f));

    // Hair has an Opacity of its own. The alpha of a mask or a glow makes no hair.
    StubMat armor = MakeShader(diff.Ptr(), nullptr, normal.Ptr(), normal.Ptr());
    StubMat lamp = MakeShader(diff.Ptr(), nullptr, nullptr, nullptr, normal.Ptr());
    for (StubMat* solid : {&armor, &lamp}) {
        WriteOffset<UMaterial*>(solid->mem, kUShaderDetailOffset, normal.Ptr());
        WriteOffset<FLOAT>(solid->mem, kUShaderDetailScaleOffset, 1.0f);
        WriteOffset<BYTE>(solid->mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
        desc = TranslateMaterial(backend, sidecars, solid->Ptr(), nullptr, 0.0f, false);
        CHECK(desc.hasNormalMap && AlphaPicture(desc) == normalTex.cacheId);
        CHECK(desc.alphaTest && desc.alphaCutout == 0.0f);
    }

    // The engine decodes a DXT mip without looking at its length, so never ask for a short one.
    FakeDxt dxt;
    dxt.cacheId = 0x8003;
    dxt.width = 20;
    dxt.levels = 2;
    dxt.sizes[0] = 40;
    dxt.sizes[1] = 24;
    StubMat packed = MakeTexture(dxt);
    WriteOffset<UMaterial*>(sh.mem, kUShaderOpacityOffset, nullptr);
    WriteOffset<UMaterial*>(sh.mem, kUShaderDetailOffset, packed.Ptr());
    TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(dxt.reads == 1); // the 10x2 mip is the first one small enough
    dxt.sizes[1] = 16;
    ++dxt.revision;
    desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(dxt.reads == 1 && desc.hasDetail && !desc.hasNormalMap);
}

// Stock places the detail texture by the modifiers around the whole material, then DetailScale,
// then the detail's own modifiers. The modifiers of the diffuse texture do not count.
void TestDetailCoordinates(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture diffTex{}, detailTex{}, otherTex[5]{};
    diffTex.cacheId = 0x8011;
    detailTex.cacheId = 0x8012;
    StubMat diff = MakeTexture(diffTex), detail = MakeTexture(detailTex);

    FMatrix twice{}, slide{};
    twice.Planes[0].X = twice.Planes[1].Y = 2.0f;
    slide.Planes[0].X = slide.Planes[1].Y = 1.0f;
    twice.Planes[2].Z = twice.Planes[3].W = slide.Planes[2].Z = slide.Planes[3].W = 1.0f;
    slide.Planes[2].X = 0.25f;
    const auto mover = [](UMaterial* inner, FMatrix& matrix, BYTE source) {
        StubMat m(gTexModVtbl, MT_TexModifier, gStubUTexModifierClass);
        WriteOffset<UMaterial*>(m.mem, kUModifierMaterialOffset, inner);
        WriteOffset<BYTE>(m.mem, kUTexModifierTexCoordSourceOffset, source);
        WriteOffset<FMatrix*>(m.mem, kStubExtraPtrOffset, &matrix);
        return m;
    };
    const auto shader = [&](UMaterial* diffuse, UMaterial* detailMat) {
        StubMat sh = MakeShader(diffuse);
        WriteOffset<UMaterial*>(sh.mem, kUShaderDetailOffset, detailMat);
        WriteOffset<FLOAT>(sh.mem, kUShaderDetailScaleOffset, 4.0f);
        return sh;
    };
    const auto translate = [&](StubMat& m) {
        const MaterialDesc d =
            TranslateMaterial(backend, sidecars, m.Ptr(), nullptr, 0.0f, false);
        CHECK(d.hasDetail && d.detailCacheId == detailTex.cacheId && Near(d.detailScale, 4.0f));
        return d;
    };
    const auto ownStage = [](const MaterialDesc& d) {
        const bool ok = d.detailCoordStage > 0 &&
                        d.detailCoordStage < static_cast<std::int32_t>(kMaxTexStages);
        CHECK(ok);
        const TexStageDesc stage = ok ? d.stages[d.detailCoordStage] : TexStageDesc{};
        CHECK(!stage.isValid && !stage.hasConstColor);
        return stage;
    };

    // Nothing moves on its own: the detail simply repeats over stage 0.
    StubMat plain = shader(diff.Ptr(), detail.Ptr());
    CHECK(translate(plain).detailCoordStage == -1);
    StubMat wrapped = mover(plain.Ptr(), twice, kTexCoordSourceNoChange);
    MaterialDesc d = translate(wrapped);
    CHECK(d.detailCoordStage == -1 && Near(d.stages[0].texMatrix.m[0], 2.0f));
    WriteOffset<UMaterial*>(diff.mem, kUTextureDetailOffset, detail.Ptr());
    WriteOffset<FLOAT>(diff.mem, kUTextureDetailScaleOffset, 4.0f);
    StubMat wrappedTexture = mover(diff.Ptr(), twice, 1);
    d = translate(wrappedTexture);
    CHECK(d.detailCoordStage == -1 && d.stages[0].coordSource == 1);

    // A scaled diffuse keeps the detail at DetailScale, also for the texture's own detail.
    StubMat scaledDiff = mover(diff.Ptr(), twice, kTexCoordSourceNoChange);
    for (UMaterial* detailMat : {detail.Ptr(), static_cast<UMaterial*>(nullptr)}) {
        StubMat scaled = shader(scaledDiff.Ptr(), detailMat);
        d = translate(scaled);
        const TexStageDesc own = ownStage(d);
        CHECK(Near(d.stages[0].texMatrix.m[0], 2.0f));
        CHECK(Near(own.texMatrix.m[0], 4.0f) && Near(own.texMatrix.m[5], 4.0f));
        CHECK(Near(own.texMatrix.m[10], 1.0f) && own.coordSource == 0);
    }

    // The detail's own mover works on the repeated coordinates and may pick another UV set.
    StubMat movingDetail = mover(detail.Ptr(), slide, 1);
    StubMat moving = shader(diff.Ptr(), movingDetail.Ptr());
    TexStageDesc own = ownStage(translate(moving));
    CHECK(Near(own.texMatrix.m[0], 4.0f) && Near(own.texMatrix.m[8], 0.25f));
    CHECK(own.coordSource == 1);

    // Without a free stage it falls back to the old way.
    StubMat others[5] = {MakeTexture(otherTex[0]), MakeTexture(otherTex[1]),
                         MakeTexture(otherTex[2]), MakeTexture(otherTex[3]),
                         MakeTexture(otherTex[4])};
    for (int i = 0; i < 5; ++i) otherTex[i].cacheId = 0x8013 + static_cast<unsigned>(i);
    StubMat shine = MakeCombiner(2, 3, others[0].Ptr(), others[1].Ptr()); // two pictures
    StubMat full = shader(scaledDiff.Ptr(), detail.Ptr());
    WriteOffset<UMaterial*>(full.mem, kUShaderSpecularOffset, shine.Ptr());
    WriteOffset<UMaterial*>(full.mem, kUShaderSpecularityMaskOffset, others[2].Ptr());
    WriteOffset<UMaterial*>(full.mem, kUShaderSelfIlluminationOffset, others[3].Ptr());
    CHECK(ownStage(translate(full)).isValid == false);
    WriteOffset<UMaterial*>(full.mem, kUShaderSelfIlluminationMaskOffset, others[4].Ptr());
    CHECK(translate(full).detailCoordStage == -1);
}

// URenderDevice.DetailTextures=False drops the detail texture, but not a normal map kept there.
void TestDetailTexturesOff(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture diffTex{}, detailTex{}, normalTex{};
    diffTex.cacheId = 0x8021;
    detailTex.cacheId = 0x8022;
    normalTex.cacheId = 0x8023;
    normalTex.bgra[0] = 255; // B
    StubMat diff = MakeTexture(diffTex), detail = MakeTexture(detailTex);
    StubMat normal = MakeTexture(normalTex);
    StubMat sh = MakeShader(diff.Ptr());
    const auto translate = [&](UMaterial* detailMat, float scale, bool on) {
        WriteOffset<UMaterial*>(sh.mem, kUShaderDetailOffset, detailMat);
        WriteOffset<FLOAT>(sh.mem, kUShaderDetailScaleOffset, scale);
        return TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false, on);
    };
    CHECK(translate(detail.Ptr(), 8.0f, true).hasDetail);
    CHECK(!translate(detail.Ptr(), 8.0f, false).hasDetail);
    CHECK(!translate(detail.Ptr(), 1.0f, false).hasDetail);
    const MaterialDesc d = translate(normal.Ptr(), 1.0f, false);
    CHECK(!d.hasDetail && d.hasNormalMap && d.normalMapCacheId == normalTex.cacheId);
}

// A combiner does not hand on the detail of its pictures, but a normal map there still counts.
void TestDetailOfCombinedDiffuse(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture leafTex{}, otherTex{}, detailTex{}, normalTex{};
    leafTex.cacheId = 0x8031;
    otherTex.cacheId = 0x8032;
    detailTex.cacheId = 0x8033;
    normalTex.cacheId = 0x8034;
    normalTex.bgra[0] = 255; // B
    StubMat leaf = MakeTexture(leafTex), other = MakeTexture(otherTex);
    StubMat detail = MakeTexture(detailTex), normal = MakeTexture(normalTex);
    StubMat comb = MakeCombiner(2 /* Multiply */, 3 /* UseAlphaMat1 */, leaf.Ptr(), other.Ptr());
    const auto translate = [&](UMaterial* diffuse, UMaterial* leafDetail, float scale,
                               UMaterial* shaderDetail) {
        WriteOffset<UMaterial*>(leaf.mem, kUTextureDetailOffset, leafDetail);
        WriteOffset<FLOAT>(leaf.mem, kUTextureDetailScaleOffset, scale);
        StubMat sh = MakeShader(diffuse);
        WriteOffset<UMaterial*>(sh.mem, kUShaderDetailOffset, shaderDetail);
        WriteOffset<FLOAT>(sh.mem, kUShaderDetailScaleOffset, 8.0f);
        return TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    };
    CHECK(translate(leaf.Ptr(), detail.Ptr(), 8.0f, nullptr).hasDetail);
    CHECK(!translate(comb.Ptr(), detail.Ptr(), 8.0f, nullptr).hasDetail);
    CHECK(translate(comb.Ptr(), detail.Ptr(), 8.0f, detail.Ptr()).hasDetail);
    const MaterialDesc d = translate(comb.Ptr(), normal.Ptr(), 1.0f, nullptr);
    CHECK(!d.hasDetail && d.hasNormalMap && d.normalMapCacheId == normalTex.cacheId);
}

// Stock SetShaderMaterial draws no detail on a Shader with an Opacity. Self-illumination without a
// mask stands in for the diffuse, detail included. When it or its mask is no plain picture, it gets
// a pass of its own (0x2cbcb), which takes the detail along: the surface has none.
void TestDetailOfShaderInputs(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture baseTex{}, glowTex{}, maskTex{}, detailTex{}, glowDetailTex{}, normalTex{};
    baseTex.cacheId = 0x80E1;
    glowTex.cacheId = 0x80E2;
    maskTex.cacheId = 0x80E3;
    detailTex.cacheId = 0x80E4;
    glowDetailTex.cacheId = 0x80E5;
    normalTex.cacheId = 0x80E6;
    normalTex.bgra[0] = 255; // B
    StubMat diff = MakeTexture(baseTex), glow = MakeTexture(glowTex), mask = MakeTexture(maskTex);
    StubMat detail = MakeTexture(detailTex), glowDetail = MakeTexture(glowDetailTex);
    StubMat normal = MakeTexture(normalTex);
    const auto setDetail = [](StubMat& tex, UMaterial* picture, float scale) {
        WriteOffset<UMaterial*>(tex.mem, kUTextureDetailOffset, picture);
        WriteOffset<FLOAT>(tex.mem, kUTextureDetailScaleOffset, scale);
    };
    setDetail(diff, detail.Ptr(), 8.0f);
    const auto translate = [&](StubMat& m) {
        return TranslateMaterial(backend, sidecars, m.Ptr(), nullptr, 0.0f, false);
    };
    const auto detailOf = [&](StubMat& m) {
        const MaterialDesc d = translate(m);
        CHECK(!d.detailOnGlow || d.hasDetail);
        return d.hasDetail ? d.detailCacheId : 0;
    };

    // An Opacity, the Shader's own or an OpacityModifier's.
    StubMat solid = MakeShader(diff.Ptr());
    StubMat grate = MakeShader(diff.Ptr(), diff.Ptr());
    StubMat glass = MakeShader(diff.Ptr(), mask.Ptr());
    StubMat faded = MakeOpacityMod(solid.Ptr(), mask.Ptr());
    StubMat own = MakeShader(diff.Ptr(), mask.Ptr());
    WriteOffset<UMaterial*>(own.mem, kUShaderDetailOffset, glowDetail.Ptr());
    WriteOffset<FLOAT>(own.mem, kUShaderDetailScaleOffset, 4.0f);
    CHECK(detailOf(solid) == detailTex.cacheId);
    CHECK(detailOf(grate) == 0 && detailOf(glass) == 0 && detailOf(faded) == 0);
    CHECK(detailOf(own) == 0);
    setDetail(diff, normal.Ptr(), 1.0f); // a normal map kept in that slot is ours: it stays
    MaterialDesc d = translate(glass);
    CHECK(!d.hasDetail && d.hasNormalMap && d.normalMapCacheId == normalTex.cacheId);
    setDetail(diff, detail.Ptr(), 8.0f);

    // Self-illumination without a mask.
    StubMat lamp = MakeShader(diff.Ptr(), nullptr, nullptr, nullptr, glow.Ptr());
    CHECK(detailOf(lamp) == 0);
    setDetail(glow, glowDetail.Ptr(), 5.0f);
    d = translate(lamp);
    CHECK(d.hasDetail && d.detailCacheId == glowDetailTex.cacheId && Near(d.detailScale, 5.0f));
    CHECK(!d.detailOnGlow);
    StubMat tinted = MakeColorMod(glow.Ptr(), FColor{255, 255, 255, 255});
    WriteOffset<UMaterial*>(lamp.mem, kUShaderSelfIlluminationOffset, tinted.Ptr());
    CHECK(detailOf(lamp) == glowDetailTex.cacheId);
    StubMat onlyGlow = MakeShader(nullptr, nullptr, nullptr, nullptr, glow.Ptr());
    CHECK(detailOf(onlyGlow) == glowDetailTex.cacheId);
    StubMat mix = MakeCombiner(2, 3, glow.Ptr(), mask.Ptr());
    WriteOffset<UMaterial*>(lamp.mem, kUShaderSelfIlluminationOffset, mix.Ptr());
    CHECK(detailOf(lamp) == 0); // a mix does not hand on the detail of its pictures
    WriteOffset<UMaterial*>(lamp.mem, kUShaderDetailOffset, detail.Ptr());
    WriteOffset<FLOAT>(lamp.mem, kUShaderDetailScaleOffset, 4.0f);
    CHECK(detailOf(lamp) == detailTex.cacheId && !translate(lamp).detailOnGlow);

    // With a mask the diffuse keeps its detail, and a glow drawn alone takes it over.
    StubMat screen = MakeShader(diff.Ptr(), nullptr, nullptr, nullptr, glow.Ptr());
    const auto onGlow = [&](UMaterial* picture, UMaterial* glowMask) {
        WriteOffset<UMaterial*>(screen.mem, kUShaderSelfIlluminationOffset, picture);
        WriteOffset<UMaterial*>(screen.mem, kUShaderSelfIlluminationMaskOffset, glowMask);
        CHECK(detailOf(screen) == detailTex.cacheId);
        return translate(screen).detailOnGlow;
    };
    StubMat grey = MakeConstant(FColor{99, 99, 99, 128});
    CHECK(!onGlow(glow.Ptr(), mask.Ptr()) && !onGlow(tinted.Ptr(), mask.Ptr()));
    CHECK(onGlow(mix.Ptr(), mask.Ptr()) && onGlow(glow.Ptr(), mix.Ptr()));
    CHECK(onGlow(grey.Ptr(), mask.Ptr()));
    CHECK(!onGlow(nullptr, mix.Ptr()));
    WriteOffset<UMaterial*>(screen.mem, kUShaderSelfIlluminationOffset, mix.Ptr());
    WriteOffset<UMaterial*>(screen.mem, kUShaderOpacityOffset, mask.Ptr());
    CHECK(detailOf(screen) == 0);

    // No detail is drawn here, so the glow's does not hide a normal map kept with the diffuse.
    setDetail(diff, normal.Ptr(), 1.0f);
    StubMat sign = MakeShader(diff.Ptr(), mask.Ptr(), nullptr, nullptr, glow.Ptr());
    d = translate(sign);
    CHECK(!d.hasDetail && d.hasNormalMap && d.normalMapCacheId == normalTex.cacheId);
}

// A sidecar _E that replaces the material's glow is a picture with its own mask: the surface shows
// again below it, with its own detail.
void TestDetailUnderSidecarGlow(UrGLBackend& backend) {
    const auto dir = MakeTestDir("urgl-mat-glow-");
    WriteTga32(dir / "Pkg" / "Lamp_E.tga", 4, 4, 20, 180, 240, 255);
    WriteTga24(dir / "Pkg" / "Lamp_N.tga", 4, 4, 128, 128, 255);
    WriteTga32(dir / "Pkg" / "Bulb_E.tga", 4, 4, 20, 180, 240, 255);
    const std::filesystem::path iniPath = dir / "UrGLDrv_Materials.ini";
    WriteText(iniPath, "[Pkg.Lamp]\nEmissiveOverride=true\n[Pkg.Bulb]\nEmissiveOverride=true\n");
    FakeNameEntry entries[3]{};
    const char* const texts[3] = {"Pkg", "Lamp", "Bulb"};
    void* names[3] = {&entries[0], &entries[1], &entries[2]};
    for (int n = 0; n < 3; ++n) {
        for (std::size_t i = 0; texts[n][i] != '\0'; ++i) {
            entries[n].text[i] = static_cast<TCHAR>(texts[n][i]);
        }
    }
    const FArray savedNames = gStubFNameNames;
    gStubFNameNames = {names, 3, 3};
    alignas(16) BYTE package[kStubMatSize]{};
    WriteOffset<INT>(package, kUObjectNameOffset, 0);

    FakeTexture lampTex{}, glowTex{}, maskTex{}, detailTex{}, glowDetailTex{}, normalTex{};
    FakeTexture glowNormalTex{}, bulbTex{};
    lampTex.cacheId = 0x80F1;
    glowTex.cacheId = 0x80F2;
    maskTex.cacheId = 0x80F3;
    detailTex.cacheId = 0x80F4;
    glowDetailTex.cacheId = 0x80F5;
    normalTex.cacheId = 0x80F6;
    glowNormalTex.cacheId = 0x80F7;
    bulbTex.cacheId = 0x80F8;
    normalTex.bgra[0] = glowNormalTex.bgra[0] = 255; // B
    StubMat lamp = MakeTexture(lampTex), glow = MakeTexture(glowTex), mask = MakeTexture(maskTex);
    StubMat detail = MakeTexture(detailTex), glowDetail = MakeTexture(glowDetailTex);
    StubMat normal = MakeTexture(normalTex), glowNormal = MakeTexture(glowNormalTex);
    StubMat bulb = MakeTexture(bulbTex);
    WriteOffset<void*>(lamp.mem, kUObjectOuterOffset, package);
    WriteOffset<INT>(lamp.mem, kUObjectNameOffset, 1);
    WriteOffset<void*>(bulb.mem, kUObjectOuterOffset, package);
    WriteOffset<INT>(bulb.mem, kUObjectNameOffset, 2);
    WriteOffset<UMaterial*>(lamp.mem, kUTextureDetailOffset, detail.Ptr());
    WriteOffset<FLOAT>(lamp.mem, kUTextureDetailScaleOffset, 8.0f);
    WriteOffset<UMaterial*>(glow.mem, kUTextureDetailOffset, glowDetail.Ptr());
    WriteOffset<FLOAT>(glow.mem, kUTextureDetailScaleOffset, 5.0f);
    StubMat mix = MakeCombiner(2, 3, glow.Ptr(), mask.Ptr());

    SidecarStore sidecars;
    sidecars.Configure(dir, {iniPath});
    backend.SetSidecarPbr(true);
    for (UMaterial* picture : {glow.Ptr(), mix.Ptr()}) {
        for (UMaterial* glowMask : {static_cast<UMaterial*>(nullptr), mask.Ptr()}) {
            StubMat sh = MakeShader(lamp.Ptr(), nullptr, nullptr, nullptr, picture);
            WriteOffset<UMaterial*>(sh.mem, kUShaderSelfIlluminationMaskOffset, glowMask);
            const MaterialDesc d =
                TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
            CHECK(d.stages[4].isValid && d.stages[4].texCacheId >= kSidecarCacheIdBase);
            CHECK(d.selfIllumExprRef == kExprUnused);
            CHECK(d.hasDetail && d.detailCacheId == detailTex.cacheId);
            CHECK(Near(d.detailScale, 8.0f) && !d.detailOnGlow);
            CHECK(d.hasNormalMap && d.normalMapCacheId >= kSidecarCacheIdBase);
        }
    }
    // The normal map of the pack stays, also next to one kept in the detail slot.
    WriteOffset<UMaterial*>(lamp.mem, kUTextureDetailOffset, normal.Ptr());
    WriteOffset<FLOAT>(lamp.mem, kUTextureDetailScaleOffset, 1.0f);
    StubMat sh = MakeShader(lamp.Ptr(), nullptr, nullptr, nullptr, glow.Ptr());
    const MaterialDesc d = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(!d.hasDetail && d.hasNormalMap && d.normalMapCacheId >= kSidecarCacheIdBase);

    // A pack without a normal map: that of the surface counts, never that of the old glow.
    WriteOffset<UMaterial*>(glow.mem, kUTextureDetailOffset, glowNormal.Ptr());
    WriteOffset<FLOAT>(glow.mem, kUTextureDetailScaleOffset, 1.0f);
    WriteOffset<FLOAT>(bulb.mem, kUTextureDetailScaleOffset, 1.0f);
    StubMat bare = MakeShader(bulb.Ptr(), nullptr, nullptr, nullptr, glow.Ptr());
    for (UMaterial* own : {normal.Ptr(), detail.Ptr(), static_cast<UMaterial*>(nullptr)}) {
        WriteOffset<UMaterial*>(bulb.mem, kUTextureDetailOffset, own);
        const MaterialDesc e =
            TranslateMaterial(backend, sidecars, bare.Ptr(), nullptr, 0.0f, false);
        CHECK(e.stages[4].isValid && e.stages[4].texCacheId >= kSidecarCacheIdBase);
        CHECK(e.hasNormalMap == (own == normal.Ptr()));
        CHECK(!e.hasNormalMap || e.normalMapCacheId == normalTex.cacheId);
        CHECK(e.hasDetail == (own == detail.Ptr()));
    }

    // The shape of a cut-out stays the original's: the alpha of the glow that the pack replaces.
    StubMat fence = MakeShader(lamp.Ptr(), nullptr, nullptr, nullptr, glow.Ptr());
    WriteOffset<BYTE>(fence.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    const MaterialDesc f = TranslateMaterial(backend, sidecars, fence.Ptr(), nullptr, 0.0f, false);
    CHECK(f.stages[4].isValid && f.stages[4].texCacheId >= kSidecarCacheIdBase);
    CHECK(AlphaPicture(f) == glowTex.cacheId);
    CHECK(f.stages[0].texCacheId == lampTex.cacheId && f.ignoreVertexAlpha);
    // Even when the colors below it ask for all the room there is.
    std::array<FakeTexture, 4> moreTex{};
    std::deque<StubMat> more;
    UMaterial* rest = nullptr;
    for (std::size_t i = 0; i < moreTex.size(); ++i) {
        moreTex[i].cacheId = 0x8111 + i;
        UMaterial* picture = more.emplace_back(MakeTexture(moreTex[i])).Ptr();
        rest = rest ? more.emplace_back(MakeCombiner(2, 3, rest, picture)).Ptr() : picture;
    }
    StubMat five = MakeCombiner(2, 3, lamp.Ptr(), rest);
    WriteOffset<UMaterial*>(fence.mem, kUShaderDiffuseOffset, five.Ptr());
    const MaterialDesc g = TranslateMaterial(backend, sidecars, fence.Ptr(), nullptr, 0.0f, false);
    CHECK(g.stages[4].isValid && g.stages[4].texCacheId >= kSidecarCacheIdBase);
    CHECK(g.stages[0].texCacheId == lampTex.cacheId && g.diffuseExprRef >= kExprNodeBase);
    CHECK(AlphaPicture(g) == glowTex.cacheId);
    // A mix may pass on the alpha of the last of them. Its own picture is a color nobody sees.
    FakeTexture unseenTex{};
    unseenTex.cacheId = 0x8115;
    StubMat unseen = MakeTexture(unseenTex);
    for (StubMat* outer : {&more.back(), &five}) {
        WriteOffset<BYTE>(outer->mem, kUCombinerAlphaOperationOffset, 4); // AO_Use_Alpha_From_Mat2
    }
    StubMat glowMix = MakeCombiner(2, 4, unseen.Ptr(), five.Ptr());
    WriteOffset<UMaterial*>(fence.mem, kUShaderSelfIlluminationOffset, glowMix.Ptr());
    const MaterialDesc h = TranslateMaterial(backend, sidecars, fence.Ptr(), nullptr, 0.0f, false);
    CHECK(h.stages[4].isValid && h.stages[4].texCacheId >= kSidecarCacheIdBase);
    CHECK(AlphaPicture(h) == moreTex[3].cacheId && h.numCombineNodes == 4);
    for (const FakeTexture& own : {lampTex, moreTex[0], moreTex[1], moreTex[2], moreTex[3]}) {
        CHECK(std::any_of(std::begin(h.stages), std::end(h.stages), [&](const TexStageDesc& stage) {
            return stage.isValid && stage.texCacheId == own.cacheId;
        }));
    }

    gStubFNameNames = savedNames;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// Stock SetSimpleMaterial (0x2e121) reads a texture's own flags and detail only when no FinalBlend
// is around it. SetShaderMaterial takes the detail either way, but the FinalBlend's TwoSided
// replaces the shader's (0x2dbb8).
void TestFinalBlendReplacesTextureRules(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture leafTex{}, detailTex{}, normalTex{};
    leafTex.cacheId = 0x8041;
    detailTex.cacheId = 0x8042;
    normalTex.cacheId = 0x8043;
    normalTex.bgra[0] = 255; // B
    StubMat leaf = MakeTexture(leafTex), detail = MakeTexture(detailTex);
    StubMat normal = MakeTexture(normalTex);
    WriteOffset<UMaterial*>(leaf.mem, kUTextureDetailOffset, detail.Ptr());
    WriteOffset<FLOAT>(leaf.mem, kUTextureDetailScaleOffset, 5.0f);
    const auto translate = [&](StubMat& m) {
        return TranslateMaterial(backend, sidecars, m.Ptr(), nullptr, 0.0f, false);
    };

    StubMat tinted = MakeColorMod(leaf.Ptr(), FColor{255, 255, 255, 255});
    CHECK(translate(leaf).hasDetail && translate(tinted).hasDetail);
    StubMat blended = MakeFinalBlend(leaf.Ptr(), 0);
    StubMat tintedBlend = MakeColorMod(blended.Ptr(), FColor{255, 255, 255, 255});
    CHECK(!translate(blended).hasDetail && !translate(tintedBlend).hasDetail);
    StubMat sh = MakeShader(leaf.Ptr());
    StubMat blendedShader = MakeFinalBlend(sh.Ptr(), 0);
    CHECK(translate(sh).hasDetail && translate(blendedShader).hasDetail);

    // A normal map kept in the detail slot is ours, not stock's: it stays.
    WriteOffset<UMaterial*>(leaf.mem, kUTextureDetailOffset, normal.Ptr());
    WriteOffset<FLOAT>(leaf.mem, kUTextureDetailScaleOffset, 1.0f);
    const MaterialDesc d = translate(blended);
    CHECK(!d.hasDetail && d.hasNormalMap && d.normalMapCacheId == normalTex.cacheId);

    const DWORD kDepth = 0x03u, kTwoSided = 0x08u;
    StubMat open = MakeShader(leaf.Ptr(), nullptr, nullptr, nullptr, nullptr, 0x01u);
    StubMat closed = MakeShader(leaf.Ptr());
    StubMat frontOnly = MakeFinalBlend(open.Ptr(), 0, kDepth);
    StubMat bothSides = MakeFinalBlend(closed.Ptr(), 0, kDepth | kTwoSided);
    CHECK(translate(open).twoSided && !translate(frontOnly).twoSided);
    CHECK(!translate(closed).twoSided && translate(bothSides).twoSided);
    StubMat openTint = MakeColorMod(closed.Ptr(), FColor{255, 255, 255, 255}, 0x01u);
    StubMat frontOnlyTint = MakeFinalBlend(openTint.Ptr(), 0, kDepth);
    CHECK(translate(frontOnlyTint).twoSided); // ColorModifier.RenderTwoSided adds to it
    WriteOffset<DWORD>(leaf.mem, kUTextureFlagsOffset, 0x05u); // bMasked, bTwoSided
    CHECK(translate(leaf).twoSided && !translate(blended).twoSided);
}

// Rules of OpenGLDrv HandleCombinedMaterial (0x32e60): which picture comes first (and gets the
// light), what an empty mask means, and when InvertMask counts.
void TestCombinerStockRules(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex1{}, tex2{}, tex3{};
    tex1.cacheId = 0x8051;
    tex2.cacheId = 0x8052;
    tex3.cacheId = 0x8053;
    StubMat t1 = MakeTexture(tex1), t2 = MakeTexture(tex2), t3 = MakeTexture(tex3);
    StubMat grey = MakeConstant(FColor{10, 20, 30, 40});
    StubMat vcol = MakeVertexColor();
    const auto translate = [&](StubMat& m) {
        return TranslateMaterial(backend, sidecars, m.Ptr(), nullptr, 0.0f, false);
    };
    const DWORD kInvert = 1u, k2X = 2u;
    const int kLit1 = kCombineLitArg1, kLit2 = kCombineLitArg2, kLitMask = kCombineLitMask;
    const int kInv1 = kCombineInvertAlpha1, kInv2 = kCombineInvertAlpha2;

    const struct {
        const char* name;
        BYTE op, alphaOp;
        UMaterial *m1, *m2, *mask;
        DWORD flags;
        CombineOp wantOp;
        AlphaOp wantAlpha;
        std::uint64_t second, third; // cache ids in stages 1 and 2, 0 = unused
        bool invert;
        int marks;
        bool lightsFirst;
    } cases[] = {
        {"multiply, no mask", 2, 0, t1.Ptr(), t2.Ptr(), nullptr, k2X, CombineOp::Multiply,
         AlphaOp::UseAlphaMat1, tex2.cacheId, 0, false, kLit1, true},
        {"mask is material 1", 3, 0, t1.Ptr(), t2.Ptr(), t1.Ptr(), 0, CombineOp::Add,
         AlphaOp::UseAlphaMat1, tex2.cacheId, 0, false, kLit1, true},
        {"inverted mask is material 1", 3, 0, t1.Ptr(), t2.Ptr(), t1.Ptr(), kInvert, CombineOp::Add,
         AlphaOp::UseAlphaMat1, tex2.cacheId, 0, false, kLit1 | kInv1, true},
        {"inverted mask is material 2", 3, 0, t1.Ptr(), t2.Ptr(), t2.Ptr(), kInvert, CombineOp::Add,
         AlphaOp::UseAlphaMat2, tex2.cacheId, 0, false, kLit2 | kInv2, true},
        {"mask is material 2", 3, 0, t1.Ptr(), t2.Ptr(), t2.Ptr(), 0, CombineOp::Add,
         AlphaOp::UseMask, tex2.cacheId, tex2.cacheId, false, kLit1, true},
        {"own mask", 3, 0, t1.Ptr(), t2.Ptr(), t3.Ptr(), kInvert, CombineOp::Add, AlphaOp::UseMask,
         tex2.cacheId, tex3.cacheId, true, kLit1, true},
        {"blend, no mask", 5, 0, t1.Ptr(), t2.Ptr(), nullptr, kInvert, CombineOp::AlphaBlendWithMask,
         AlphaOp::UseMask, tex2.cacheId, tex1.cacheId, false, kLit1 | kLitMask, true},
        {"blend, inverted mask is material 1", 5, 1, t1.Ptr(), t2.Ptr(), t1.Ptr(), kInvert,
         CombineOp::AlphaBlendWithMask, AlphaOp::Multiply, tex2.cacheId, tex1.cacheId, true,
         kLit1 | kLitMask | kInv1, true},
        {"blend, mask is material 2", 5, 0, t1.Ptr(), t2.Ptr(), t2.Ptr(), 0,
         CombineOp::AlphaBlendWithMask, AlphaOp::UseMask, tex2.cacheId, tex2.cacheId, false, kLit1,
         true},
        {"blend, inverted mask is material 2", 5, 0, t1.Ptr(), t2.Ptr(), t2.Ptr(), kInvert,
         CombineOp::AlphaBlendWithMask, AlphaOp::UseMask, tex2.cacheId, tex2.cacheId, true,
         kLit2 | kLitMask | kInv2, true},
        {"blend, own mask", 5, 3, t1.Ptr(), t2.Ptr(), t3.Ptr(), 0, CombineOp::AlphaBlendWithMask,
         AlphaOp::UseAlphaMat1, tex2.cacheId, tex3.cacheId, false, kLit1, true},
        {"no material 2", 2, 1, t1.Ptr(), nullptr, nullptr, k2X, CombineOp::UseMat1,
         AlphaOp::UseAlphaMat1, 0, 0, false, kLit1, true},
        {"add with mask", 6, 0, t1.Ptr(), t2.Ptr(), t3.Ptr(), 0, CombineOp::AddWithMaskMod,
         AlphaOp::UseMask, tex2.cacheId, tex3.cacheId, false, 0, false},
        {"add with mask, no mask", 6, 0, t1.Ptr(), t2.Ptr(), nullptr, 0, CombineOp::AddWithMaskMod,
         AlphaOp::UseAlphaMat1, tex2.cacheId, 0, false, 0, false},
        {"add with mask, inverted material 2", 6, 3, t1.Ptr(), t2.Ptr(), t2.Ptr(), kInvert,
         CombineOp::AddWithMaskMod, AlphaOp::UseAlphaMat1, tex2.cacheId, 0, false, kInv2, false},
    };
    for (const auto& c : cases) {
        StubMat m = MakeCombiner(c.op, c.alphaOp, c.m1, c.m2, c.mask, c.flags);
        const MaterialDesc d = translate(m);
        const auto stageIs = [&](int i, std::uint64_t id) {
            return id ? d.stages[i].isValid && d.stages[i].texCacheId == id : !d.stages[i].isValid;
        };
        const bool ok = d.mode == MaterialMode::Combiner && d.combinerExprRef < 0 &&
                        d.combineOp == c.wantOp && d.alphaOp == c.wantAlpha &&
                        d.invertMask == c.invert && d.combineMarks == c.marks &&
                        d.combinerLightsFirst == c.lightsFirst &&
                        d.ignoreVertexAlpha == !c.lightsFirst && stageIs(0, tex1.cacheId) &&
                        stageIs(1, c.second) && stageIs(2, c.third);
        if (!ok) {
            std::printf("combiner case '%s': op %d alpha %d invert %d marks %d first %d\n", c.name,
                        static_cast<int>(d.combineOp), static_cast<int>(d.alphaOp), d.invertMask,
                        d.combineMarks, d.combinerLightsFirst);
        }
        CHECK(ok);
    }

    const auto root = [](const MaterialDesc& d) {
        const int i = d.combinerExprRef - kExprNodeBase;
        return i >= 0 && i < d.numCombineNodes ? d.combineNodes[i] : CombineNode{};
    };
    const auto isConst = [](int ref) {
        return ref >= kExprConstBase && ref < kExprConstBase + static_cast<int>(kMaxExtraConstColors);
    };

    // Material1 is not read at all: no light, and Material2 owns stage 0.
    StubMat secondOnly = MakeCombiner(1, 4, t1.Ptr(), t2.Ptr());
    MaterialDesc d = translate(secondOnly);
    CHECK(d.combinerLightsFirst && d.stages[0].texCacheId == tex2.cacheId && !d.stages[1].isValid);
    CHECK(root(d).op == CombineOp::UseMat2 && root(d).arg2 == kExprStageBase && root(d).marks == 0);

    // A constant or vertex color mask is never inverted.
    for (StubMat* mask : {&grey, &vcol}) {
        StubMat m = MakeCombiner(5, 0, t1.Ptr(), t2.Ptr(), mask->Ptr(), kInvert);
        d = translate(m);
        CHECK(d.combinerLightsFirst && root(d).op == CombineOp::AlphaBlendWithMask);
        CHECK(!root(d).invertMask && root(d).marks == kLit1);
        CHECK(root(d).mask == kExprVertexColor || isConst(root(d).mask));
    }

    // Anything but a bitmap as Material2 goes first, so it gets the light and is the empty mask.
    StubMat constSecond = MakeCombiner(5, 0, t1.Ptr(), grey.Ptr());
    d = translate(constSecond);
    CHECK(d.combinerLightsFirst && isConst(root(d).arg2) && root(d).mask == root(d).arg2);
    CHECK(root(d).marks == (kLit2 | kLitMask));
    StubMat innerMul = MakeCombiner(2, 0, t2.Ptr(), t3.Ptr());
    StubMat nestedSecond = MakeCombiner(3, 0, t1.Ptr(), innerMul.Ptr());
    d = translate(nestedSecond);
    CHECK(d.combinerLightsFirst && d.numCombineNodes == 2 && d.combineNodes[0].marks == kLit1);
    CHECK(root(d).marks == 0 && root(d).alphaOp == AlphaOp::UseAlphaMat2);

    // The light goes to the first picture of the first picture, tints included.
    StubMat nestedFirst = MakeCombiner(4, 0, innerMul.Ptr(), t1.Ptr());
    d = translate(nestedFirst);
    CHECK(d.combinerLightsFirst && d.numCombineNodes == 2 && d.combineNodes[0].marks == kLit1);
    CHECK(root(d).marks == 0 && root(d).alphaOp == AlphaOp::UseAlphaMat1);
    StubMat tinted = MakeColorMod(t1.Ptr(), FColor{50, 100, 200, 255});
    StubMat tintedFirst = MakeCombiner(3, 0, tinted.Ptr(), t2.Ptr());
    d = translate(tintedFirst);
    CHECK(d.combinerLightsFirst && d.numCombineNodes == 2 && d.combineNodes[0].marks == kLit1);
    CHECK(root(d).marks == 0);
    // The same mix, lit in one place and not in the other, must not share a step.
    StubMat innerCopy = MakeCombiner(2, 0, t2.Ptr(), t3.Ptr());
    StubMat twice = MakeCombiner(5, 3, innerMul.Ptr(), t1.Ptr(), innerCopy.Ptr());
    d = translate(twice);
    CHECK(d.numCombineNodes == 3 && d.combineNodes[0].marks == kLit1 &&
          d.combineNodes[1].marks == 0);

    // CO_Add_With_Mask_Modulation anywhere in that chain: stock lights the whole mix instead.
    StubMat innerAddMask = MakeCombiner(6, 0, t2.Ptr(), t3.Ptr(), t3.Ptr());
    StubMat addMaskFirst = MakeCombiner(3, 0, innerAddMask.Ptr(), t1.Ptr());
    d = translate(addMaskFirst);
    CHECK(!d.combinerLightsFirst && d.ignoreVertexAlpha && d.numCombineNodes == 2);
    CHECK(d.combineNodes[0].marks == 0 && root(d).marks == 0);

    // CO_Use_Color_From_Mask shows its mask, so there the mask gets the light and nothing else.
    StubMat innerUseMask = MakeCombiner(7, 0, t1.Ptr(), t2.Ptr(), t3.Ptr());
    StubMat useMaskFirst = MakeCombiner(3, 0, innerUseMask.Ptr(), t1.Ptr());
    d = translate(useMaskFirst);
    CHECK(d.combinerLightsFirst && !d.ignoreVertexAlpha && d.numCombineNodes == 2);
    CHECK(d.combineNodes[0].op == CombineOp::UseMask && d.combineNodes[0].marks == kLitMask);
    CHECK(root(d).marks == 0);

    // Inside a Shader the light comes after the mix and leaves its alpha alone.
    StubMat mixed = MakeCombiner(3, 0, t1.Ptr(), t2.Ptr());
    StubMat mixedShader = MakeShader(mixed.Ptr());
    d = translate(mixedShader);
    CHECK(!d.combinerLightsFirst && d.ignoreVertexAlpha);
    CHECK(d.numCombineNodes == 1 && d.combineNodes[0].marks == 0);
    StubMat single = MakeCombiner(2, 0, t1.Ptr(), nullptr);
    StubMat singleShader = MakeShader(single.Ptr());
    CHECK(!translate(singleShader).ignoreVertexAlpha);
}

// Stored vertex colors are baked light in UT2004, and stock drops their alpha in some materials.
void TestStoredVertexAlpha(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex1{}, tex2{};
    tex1.cacheId = 0x8061;
    tex2.cacheId = 0x8062;
    StubMat t1 = MakeTexture(tex1), t2 = MakeTexture(tex2);
    StubMat vcol = MakeVertexColor();
    const auto translate = [&](StubMat& m) {
        return TranslateMaterial(backend, sidecars, m.Ptr(), nullptr, 0.0f, false);
    };

    MaterialDesc d = translate(t1);
    CHECK(d.vertexColorIsLight && !d.ignoreVertexAlpha && !d.combinerLightsFirst);
    CHECK(!translate(vcol).vertexColorIsLight); // here the vertex color is the picture

    StubMat plain = MakeShader(t1.Ptr());
    StubMat sameOpacity = MakeShader(t1.Ptr(), t1.Ptr());
    StubMat ownOpacity = MakeShader(t1.Ptr(), t2.Ptr());
    CHECK(translate(plain).vertexColorIsLight && !translate(plain).ignoreVertexAlpha);
    CHECK(!translate(sameOpacity).ignoreVertexAlpha);
    CHECK(translate(ownOpacity).ignoreVertexAlpha);

    // Self-illumination without a mask takes the place of the diffuse, alpha included.
    StubMat glow = MakeShader(t1.Ptr(), nullptr, nullptr, nullptr, t2.Ptr());
    WriteOffset<BYTE>(glow.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    d = translate(glow);
    CHECK(d.ignoreVertexAlpha && d.alphaTest && AlphaPicture(d) == tex2.cacheId);
    StubMat clear = MakeConstant(FColor{10, 20, 30, 0});
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationOffset, clear.Ptr());
    const auto alphaIsClear = [&] {
        return d.alphaExpr == kExprStageBase + 4 && d.stages[4].hasConstColor &&
               d.stages[4].constColor.a == 0.0f;
    };
    d = translate(glow);
    CHECK(alphaIsClear() && !d.specularPass && !d.selfIllumPass);
    // Four other colors in the diffuse are all that a mix can hold. This one has its own place.
    std::deque<StubMat> mats;
    UMaterial* mix = t1.Ptr();
    UMaterial* mixOfThree = nullptr;
    for (BYTE grey = 1; grey <= kMaxExtraConstColors; ++grey) {
        UMaterial* color = mats.emplace_back(MakeConstant(FColor{grey, grey, grey, 255})).Ptr();
        mixOfThree = mix;
        mix = mats.emplace_back(MakeCombiner(2, 0, mix, color)).Ptr();
    }
    WriteOffset<UMaterial*>(glow.mem, kUShaderDiffuseOffset, mix);
    gLogged.clear();
    d = translate(glow);
    CHECK(d.numCombineNodes == 4 && d.diffuseExprRef == kExprNodeBase + 3 && gLogged.empty());
    CHECK(alphaIsClear());
    // As the alpha of a mix it is a fifth one, and it goes before the color of the fourth.
    StubMat clearMix = MakeCombiner(2, 4, mix, clear.Ptr());
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationOffset, clearMix.Ptr());
    d = translate(glow);
    CHECK(AlphaIsClearColor(d) && d.diffuseExprRef >= kExprNodeBase);
    // When the fourth gives the alpha itself, others that only add a color must not push it out.
    StubMat clearSkin = MakeCombiner(2, 4, mixOfThree, clear.Ptr());
    StubMat white = MakeConstant(FColor{255, 255, 255, 255});
    StubMat grey = MakeConstant(FColor{128, 128, 128, 255});
    StubMat whiteMix = MakeCombiner(2, 4, white.Ptr(), clearSkin.Ptr());
    StubMat greyMix = MakeCombiner(2, 4, grey.Ptr(), whiteMix.Ptr());
    WriteOffset<UMaterial*>(glow.mem, kUShaderDiffuseOffset, clearSkin.Ptr());
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationOffset, greyMix.Ptr());
    d = translate(glow);
    CHECK(AlphaIsClearColor(d) && d.numCombineNodes == 4);
    CHECK(d.diffuseExprRef == kExprNodeBase + 3 && d.selfIllumExprRef == d.diffuseExprRef);
    WriteOffset<UMaterial*>(glow.mem, kUShaderDiffuseOffset, t1.Ptr());
    StubMat glowMix = MakeCombiner(2, 1, t2.Ptr(), clear.Ptr());
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationOffset, glowMix.Ptr());
    d = translate(glow);
    CHECK(d.numCombineNodes == 1 && d.selfIllumExprRef == kExprNodeBase);
    CHECK(d.alphaExpr == kExprNodeBase && d.diffuseExprRef == kExprUnused);
    CHECK(d.ignoreVertexAlpha && !d.specularPass && !d.selfIllumPass);
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationOffset, t2.Ptr());
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationMaskOffset, t1.Ptr());
    d = translate(glow); // the mask's alpha now, and that one was never multiplied
    CHECK(d.ignoreVertexAlpha && AlphaPicture(d) == tex1.cacheId);
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationMaskOffset, nullptr);
    WriteOffset<BYTE>(glow.mem, kUShaderOutputBlendingOffset, 0); // OB_Normal reads no alpha
    CHECK(translate(glow).ignoreVertexAlpha && translate(glow).alphaExpr == kExprUnused);
}

// Stock SetShaderMaterial loads a glow or shine mask into the alpha (0x2cc49, 0x2d32e) and never
// puts the old one back. Without an Opacity the blending sees that mask: the glass of the health
// pack in PickupSkins (HealthGlass under a FB_Brighten).
void TestAlphaOfLastMask(UrGLBackend& backend, SidecarStore& sidecars) {
    std::array<FakeTexture, 5> pictures{};
    std::deque<StubMat> mats;
    std::array<UMaterial*, 5> pic{};
    for (std::size_t i = 0; i < pic.size(); ++i) {
        pictures[i].cacheId = 0x8421 + i;
        pic[i] = mats.emplace_back(MakeTexture(pictures[i])).Ptr();
    }
    const auto [skin, shine, shineMask, glow, glowMask] = pic;
    StubMat shader = MakeShader(skin, nullptr, shine, shineMask);
    StubMat glass = MakeFinalBlend(shader.Ptr(), 6 /* FB_Brighten */);
    const auto set = [&](std::size_t offset, UMaterial* mat) {
        WriteOffset<UMaterial*>(shader.mem, offset, mat);
    };
    const auto blend = [&](BYTE blending, DWORD flags = 0x03u) {
        WriteOffset<BYTE>(glass.mem, kUFinalBlendFrameBufferBlendingOffset, blending);
        WriteOffset<DWORD>(glass.mem, kUFinalBlendFlagsOffset, flags);
    };
    // True when the picture gives the alpha. Null stands for the diffuse with its vertex alpha.
    const auto alphaIs = [&](StubMat& mat, UMaterial* picture) {
        const MaterialDesc d =
            TranslateMaterial(backend, sidecars, mat.Ptr(), nullptr, 0.0f, false);
        CHECK(!d.specularPass && !d.selfIllumPass && d.diffuseExprRef == kExprUnused);
        // Only a mix may borrow the free stage 1. The alpha is read where its picture is.
        CHECK(!d.stages[1].isValid || (d.numCombineNodes && !(d.legacySlotMask & (1u << 1))));
        if (!picture) return d.alphaExpr == kExprUnused && !d.ignoreVertexAlpha;
        const auto i = std::find(pic.begin(), pic.end(), picture) - pic.begin();
        return d.ignoreVertexAlpha &&
               AlphaPicture(d) == pictures[static_cast<std::size_t>(i)].cacheId;
    };

    // Every blending and test that looks at the alpha.
    for (const BYTE blending : {BYTE{2}, BYTE{3}, BYTE{6}}) {
        blend(blending);
        CHECK(alphaIs(glass, shineMask));
    }
    blend(0, 0x07u); // AlphaTest
    CHECK(alphaIs(glass, shineMask));
    blend(6);
    WriteOffset<BYTE>(shader.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    CHECK(alphaIs(shader, shineMask));
    WriteOffset<BYTE>(shader.mem, kUShaderOutputBlendingOffset, 0);
    StubMat faded = MakeColorMod(shader.Ptr(), FColor{255, 255, 255, 128}, 0x02u); // AlphaBlend
    CHECK(alphaIs(faded, shineMask));

    // The diffuse as mask is not loaded again. A constant one has no alpha to load.
    set(kUShaderSpecularityMaskOffset, skin);
    CHECK(alphaIs(glass, nullptr));
    StubMat half = MakeConstant(FColor{128, 128, 128, 128});
    set(kUShaderSpecularityMaskOffset, half.Ptr());
    CHECK(alphaIs(glass, nullptr));
    set(kUShaderSpecularityMaskOffset, nullptr);
    CHECK(alphaIs(glass, nullptr));
    set(kUShaderSpecularityMaskOffset, shineMask);
    set(kUShaderSpecularOffset, nullptr); // a mask without shine does nothing
    CHECK(alphaIs(glass, nullptr));

    // The masked glow comes before the shine. Afterwards even the diffuse is loaded again.
    set(kUShaderSelfIlluminationOffset, glow);
    set(kUShaderSelfIlluminationMaskOffset, glowMask);
    CHECK(alphaIs(glass, glowMask));
    set(kUShaderSpecularOffset, shine);
    CHECK(alphaIs(glass, shineMask));
    set(kUShaderSpecularityMaskOffset, skin);
    CHECK(alphaIs(glass, skin));
    set(kUShaderSpecularityMaskOffset, half.Ptr());
    CHECK(alphaIs(glass, glowMask));
    // A mask without a picture has no alpha to give.
    StubMat empty = MakeTexture(pictures[2]);
    WriteOffset<FBaseTexture*>(empty.mem, kStubExtraPtrOffset, nullptr);
    set(kUShaderSpecularityMaskOffset, empty.Ptr());
    CHECK(alphaIs(glass, glowMask));
    set(kUShaderSpecularityMaskOffset, shineMask);

    // A mix gets a pass of its own, and so does the shine after such a glow, each with its mask.
    StubMat mix = MakeCombiner(2 /* Multiply */, 1, glow, glowMask);
    set(kUShaderSelfIlluminationOffset, mix.Ptr());
    CHECK(alphaIs(glass, nullptr));
    set(kUShaderSelfIlluminationOffset, glow);
    set(kUShaderSpecularOffset, mix.Ptr());
    CHECK(alphaIs(glass, glowMask));
    set(kUShaderSelfIlluminationOffset, nullptr);
    set(kUShaderSelfIlluminationMaskOffset, nullptr);
    CHECK(alphaIs(glass, nullptr));

    // A glow without a mask gives its own alpha, until the shine's mask replaces that too.
    set(kUShaderSpecularOffset, shine);
    for (UMaterial* picture : {half.Ptr(), glow}) {
        set(kUShaderSelfIlluminationOffset, picture);
        CHECK(alphaIs(glass, shineMask));
    }
    set(kUShaderSpecularityMaskOffset, skin);
    CHECK(alphaIs(glass, glow));
    set(kUShaderSelfIlluminationOffset, skin);
    set(kUShaderSpecularityMaskOffset, shineMask);
    CHECK(alphaIs(glass, shineMask)); // the health pack: one picture for skin, glow and shine
    // It reads that picture through a TexEnvMap. A moved picture is still a plain one.
    StubMat moved(gTexModVtbl, MT_TexModifier, gStubUTexModifierClass);
    WriteOffset<UMaterial*>(moved.mem, kUModifierMaterialOffset, skin);
    for (const std::size_t slot :
         {kUShaderDiffuseOffset, kUShaderSpecularOffset, kUShaderSelfIlluminationOffset}) {
        set(slot, moved.Ptr());
        CHECK(alphaIs(glass, shineMask));
    }
    for (const std::size_t slot : {kUShaderDiffuseOffset, kUShaderSelfIlluminationOffset}) {
        set(slot, skin);
    }
    set(kUShaderSpecularOffset, shine);

    // The alpha of a tinted mask is a mix, and one mix serves both. The colors stay those of the
    // diffuse.
    StubMat dimShine = MakeColorMod(shineMask, FColor{255, 255, 255, 51});
    StubMat dimGlow = MakeColorMod(glowMask, FColor{255, 255, 255, 51});
    const auto alphaIsMix = [&](std::int32_t maskRef, std::size_t picture, const MaterialDesc& d) {
        if (d.alphaExpr != kExprNodeBase || maskRef != d.alphaExpr) return false;
        const CombineNode& mix = d.combineNodes[0];
        return d.numCombineNodes == 1 && mix.op == CombineOp::Multiply &&
               mix.alphaOp == AlphaOp::Multiply &&
               mix.arg1 >= kExprStageBase && mix.arg1 < static_cast<int>(kMaxTexStages) &&
               d.stages[mix.arg1].texCacheId == pictures[picture].cacheId &&
               mix.arg2 == kExprConstBase && Near(d.extraConstColors[0].a, 0.2f) &&
               d.diffuseExprRef == kExprUnused && d.ignoreVertexAlpha;
    };
    set(kUShaderSelfIlluminationOffset, nullptr);
    set(kUShaderSpecularityMaskOffset, dimShine.Ptr());
    MaterialDesc d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
    CHECK(alphaIsMix(d.specMaskExpr, 2, d));
    set(kUShaderSpecularOffset, nullptr);
    set(kUShaderSpecularityMaskOffset, nullptr);
    set(kUShaderSelfIlluminationOffset, glow);
    set(kUShaderSelfIlluminationMaskOffset, dimGlow.Ptr());
    d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
    CHECK(alphaIsMix(d.selfIllumMaskExpr, 4, d));
    set(kUShaderSpecularOffset, shine);
    set(kUShaderSpecularityMaskOffset, shineMask);
    set(kUShaderSelfIlluminationMaskOffset, nullptr);
    CHECK(alphaIs(glass, shineMask));

    // An Opacity decides alone, and a blending that ignores the alpha needs no extra picture.
    StubMat ghost = MakeOpacityMod(glass.Ptr(), glowMask);
    d = TranslateMaterial(backend, sidecars, ghost.Ptr(), nullptr, 0.0f, false);
    CHECK(d.stages[1].isValid && d.stages[1].texCacheId == pictures[4].cacheId);
    CHECK(d.alphaExpr == kExprUnused);
    set(kUShaderOpacityOffset, shine);
    set(kUShaderSelfIlluminationMaskOffset, glowMask);
    for (UMaterial* mask : {shineMask, static_cast<UMaterial*>(nullptr)}) {
        set(kUShaderSpecularityMaskOffset, mask);
        d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
        CHECK(d.stages[1].isValid && d.stages[1].texCacheId == pictures[1].cacheId);
        CHECK(d.alphaExpr == kExprUnused);
    }
    set(kUShaderOpacityOffset, nullptr);
    set(kUShaderSelfIlluminationMaskOffset, nullptr);
    set(kUShaderSpecularityMaskOffset, shineMask);
    for (const BYTE blending : {BYTE{0}, BYTE{1}, BYTE{4}, BYTE{5}}) {
        blend(blending);
        d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
        CHECK(!d.stages[1].isValid && d.alphaExpr == kExprUnused);
    }

    // A glow that is a mix passes on the alpha of one input, or of two of them together.
    blend(6);
    set(kUShaderSpecularOffset, nullptr);
    const auto glowMix = [&](BYTE alphaOp, UMaterial* second, UMaterial* mask, DWORD flags,
                             bool tinted = false) {
        StubMat both = MakeCombiner(2, alphaOp, glow, second, mask, flags);
        StubMat tint = MakeColorMod(both.Ptr(), FColor{255, 255, 255, 128});
        set(kUShaderSelfIlluminationOffset, tinted ? tint.Ptr() : both.Ptr());
        return TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
    };
    CHECK(AlphaPicture(glowMix(0, shine, glowMask, 0)) == pictures[4].cacheId);
    CHECK(AlphaPicture(glowMix(3, shine, glowMask, 0)) == pictures[3].cacheId);
    CHECK(AlphaPicture(glowMix(4, shine, glowMask, 0)) == pictures[1].cacheId);
    // Without its picture an input gives nothing. The mask still does when another one has none.
    CHECK(AlphaPicture(glowMix(4, empty.Ptr(), glowMask, 0)) == pictures[3].cacheId);
    CHECK(AlphaPicture(glowMix(0, empty.Ptr(), glowMask, 0)) == pictures[4].cacheId);
    const auto stepOf = [](const MaterialDesc& m) {
        const bool isStep = m.alphaExpr >= kExprNodeBase;
        CHECK(isStep && m.alphaExpr == m.selfIllumExprRef); // the glow's own, not one more
        return isStep ? m.combineNodes[m.alphaExpr - kExprNodeBase] : CombineNode{};
    };
    CHECK(stepOf(glowMix(1, shine, nullptr, 0)).alphaOp == AlphaOp::Multiply);
    CHECK(stepOf(glowMix(2, shine, nullptr, 0)).alphaOp == AlphaOp::Add);
    CHECK(stepOf(glowMix(0, shine, glowMask, 0x01u)).invertMask);
    CHECK(stepOf(glowMix(0, shine, glow, 0x01u)).marks == kCombineInvertAlpha1);
    CHECK(stepOf(glowMix(0, shine, shine, 0x01u)).marks == kCombineInvertAlpha2);
    CHECK(stepOf(glowMix(4, shine, nullptr, 0, true)).alphaOp == AlphaOp::Multiply); // a tint
    StubMat both = MakeCombiner(2, 4, glow, shine);
    StubMat cut = MakeOpacityMod(both.Ptr(), glowMask);
    set(kUShaderSelfIlluminationOffset, cut.Ptr());
    d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
    CHECK(PictureAt(d, stepOf(d).arg2) == pictures[4].cacheId);
    set(kUShaderSelfIlluminationOffset, glow);
    set(kUShaderSpecularOffset, shine);

    // The alpha takes no room from anything else. A detail with coordinates of its own fits next
    // to five pictures.
    blend(6);
    FakeTexture grainTex{};
    grainTex.cacheId = 0x8426;
    StubMat grain = MakeTexture(grainTex), smallGrain(gTexModVtbl, MT_TexModifier,
                                                      gStubUTexModifierClass);
    WriteOffset<UMaterial*>(smallGrain.mem, kUModifierMaterialOffset, grain.Ptr());
    WriteOffset<BYTE>(smallGrain.mem, kUTexModifierTexCoordSourceOffset, 1);
    set(kUShaderSelfIlluminationMaskOffset, glowMask);
    set(kUShaderDetailOffset, smallGrain.Ptr());
    WriteOffset<FLOAT>(shader.mem, kUShaderDetailScaleOffset, 4.0f);
    d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
    CHECK(d.hasDetail && d.detailCoordStage == 1 && AlphaPicture(d) == pictures[2].cacheId);
    set(kUShaderDetailOffset, nullptr);
    set(kUShaderSelfIlluminationMaskOffset, nullptr);

    // Nor does it need a ninth step when the mask and the diffuse have eight.
    set(kUShaderSelfIlluminationOffset, nullptr);
    set(kUShaderSpecularityMaskOffset, dimShine.Ptr());
    std::deque<StubMat> steps;
    UMaterial* skinMix = skin;
    for (int i = 0; i < 7; ++i) {
        const BYTE op = i % 2 ? 2 : 3; // no two steps are alike
        skinMix = steps.emplace_back(MakeCombiner(op, 0, skinMix, glow)).Ptr();
    }
    set(kUShaderDiffuseOffset, skinMix);
    gLogged.clear();
    d = TranslateMaterial(backend, sidecars, glass.Ptr(), nullptr, 0.0f, false);
    CHECK(d.numCombineNodes == 8 && d.diffuseExprRef >= kExprNodeBase);
    CHECK(d.alphaExpr >= kExprNodeBase && d.alphaExpr == d.specMaskExpr);
    CHECK(gLogged.empty());
}

// Stock SetShaderMaterial (0x2c5ba, 0x2c898): only a Shader with an Opacity, its own or an
// OpacityModifier's, draws the masked self-illumination and the specular in passes of their own.
void TestOverlayPassFlags(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture tex1{}, tex2{}, tex3{}, tex4{};
    tex1.cacheId = 0x8071;
    tex2.cacheId = 0x8072;
    tex3.cacheId = 0x8073;
    tex4.cacheId = 0x8074;
    StubMat t1 = MakeTexture(tex1), t2 = MakeTexture(tex2), t3 = MakeTexture(tex3);
    StubMat t4 = MakeTexture(tex4);
    StubMat quarter = MakeConstant(FColor{0, 0, 0, 64});
    const auto translate = [&](StubMat& m) {
        return TranslateMaterial(backend, sidecars, m.Ptr(), nullptr, 0.0f, false);
    };
    const auto passes = [&](StubMat& m) {
        const MaterialDesc d = translate(m);
        return (d.selfIllumPass ? 1 : 0) | (d.specularPass ? 2 : 0);
    };

    // Specular.
    StubMat solid = MakeShader(t1.Ptr(), nullptr, t3.Ptr());
    StubMat glass = MakeShader(t1.Ptr(), t2.Ptr(), t3.Ptr(), t4.Ptr());
    StubMat lamp = MakeShader(t1.Ptr(), t1.Ptr(), t1.Ptr());
    StubMat water = MakeShader(t1.Ptr(), quarter.Ptr(), t3.Ptr());
    StubMat noSpec = MakeShader(t1.Ptr(), t2.Ptr());
    StubMat mix = MakeCombiner(2, 3, t3.Ptr(), t4.Ptr());
    StubMat mixed = MakeShader(t1.Ptr(), t2.Ptr(), mix.Ptr());
    StubMat mixedOpacity = MakeShader(t1.Ptr(), mix.Ptr(), t3.Ptr());
    CHECK(passes(solid) == 0 && passes(noSpec) == 0);
    CHECK(passes(glass) == 2 && passes(lamp) == 2 && passes(water) == 2);
    CHECK(passes(mixed) == 2 && passes(mixedOpacity) == 2);
    for (const int blending : {1, 2, 3, 5, 6}) { // every OutputBlending that shows something
        WriteOffset<BYTE>(glass.mem, kUShaderOutputBlendingOffset, static_cast<BYTE>(blending));
        CHECK(passes(glass) == 2);
        WriteOffset<BYTE>(solid.mem, kUShaderOutputBlendingOffset, static_cast<BYTE>(blending));
        CHECK(passes(solid) == 0);
    }
    WriteOffset<BYTE>(glass.mem, kUShaderOutputBlendingOffset, 0);
    WriteOffset<BYTE>(solid.mem, kUShaderOutputBlendingOffset, 0);
    StubMat faded = MakeOpacityMod(solid.Ptr(), quarter.Ptr());
    StubMat blended = MakeFinalBlend(glass.Ptr(), 4);
    StubMat tinted = MakeColorMod(glass.Ptr(), FColor{0, 0, 255, 128}, 0x02u);
    CHECK(passes(faded) == 2 && passes(blended) == 2 && passes(tinted) == 2);

    // The specular is never lit, so its vertex colors do not stand in for the surface's.
    StubMat vcol = MakeVertexColor();
    StubMat litSolid = MakeShader(t1.Ptr(), nullptr, vcol.Ptr(), nullptr, nullptr, 0x08u);
    StubMat litGlass = MakeShader(t1.Ptr(), t2.Ptr(), vcol.Ptr(), nullptr, nullptr, 0x08u);
    CHECK(!translate(litSolid).exprUsesVertexColorRgb && passes(litSolid) == 0);
    CHECK(!translate(litGlass).exprUsesVertexColorRgb && passes(litGlass) == 2);

    // Self-illumination: only with a mask. Without one it takes the place of the diffuse.
    StubMat glow = MakeShader(t1.Ptr(), t2.Ptr(), nullptr, nullptr, t3.Ptr());
    CHECK(passes(glow) == 0);
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationMaskOffset, t4.Ptr());
    CHECK(passes(glow) == 1);
    WriteOffset<UMaterial*>(glow.mem, kUShaderSpecularOffset, t1.Ptr());
    CHECK(passes(glow) == 3);
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationMaskOffset, mix.Ptr());
    CHECK(passes(glow) == 3);
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationMaskOffset, t4.Ptr());
    WriteOffset<UMaterial*>(glow.mem, kUShaderSelfIlluminationOffset, mix.Ptr());
    CHECK(passes(glow) == 3);
    WriteOffset<UMaterial*>(glow.mem, kUShaderOpacityOffset, nullptr);
    CHECK(passes(glow) == 0);
    StubMat maskOnly = MakeShader(t1.Ptr(), t2.Ptr());
    WriteOffset<UMaterial*>(maskOnly.mem, kUShaderSelfIlluminationMaskOffset, t4.Ptr());
    CHECK(passes(maskOnly) == 0);

    // Sides: a FinalBlend decides for the surface, the Shader's own TwoSided for the passes.
    // TreatAsTwoSided (0x20) is about lighting and collision.
    StubMat open = MakeShader(t1.Ptr(), t2.Ptr(), t3.Ptr(), nullptr, nullptr, 0x01u);
    StubMat treat = MakeShader(t1.Ptr(), t2.Ptr(), t3.Ptr(), nullptr, nullptr, 0x20u);
    StubMat openFront = MakeFinalBlend(open.Ptr(), 0, 0x03u);
    StubMat glassBoth = MakeFinalBlend(glass.Ptr(), 0, 0x03u | 0x08u);
    CHECK(translate(open).overlayPassTwoSided && !translate(glass).overlayPassTwoSided);
    CHECK(!translate(treat).overlayPassTwoSided);
    CHECK(translate(openFront).overlayPassTwoSided && !translate(openFront).twoSided);
    CHECK(!translate(glassBoth).overlayPassTwoSided && translate(glassBoth).twoSided);
}

// The first draw with a picture that the driver refuses is translated like the ones after it. The
// picture stays in its mix, where the backend can see that it is missing.
void TestRefusedPicture(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture solid{}, refused{};
    solid.cacheId = 0x8501;
    refused.cacheId = 0x8502;
    FakeDxtCube cube;
    cube.cacheId = 0x8503;
    FakeComposite atlas;
    atlas.cacheId = 0x8504;
    atlas.width = atlas.height = 8;

    StubMat base = MakeTexture(solid), extra = MakeTexture(refused);
    StubMat red = MakeConstant(FColor{0, 0, 255, 255});
    StubMat mix = MakeCombiner(2, 3, red.Ptr(), extra.Ptr());
    StubMat shader = MakeShader(base.Ptr(), nullptr, mix.Ptr());
    CHECK(CacheBaseTexture(backend, &solid).valid);
    gRefuse = true;
    for (int draw = 0; draw < 2; ++draw) {
        const MaterialDesc d =
            TranslateMaterial(backend, sidecars, shader.Ptr(), nullptr, 0.0f, false);
        CHECK(d.specularExprRef >= kExprNodeBase);
        if (d.specularExprRef >= kExprNodeBase) {
            const int leaf = d.combineNodes[d.specularExprRef - kExprNodeBase].arg2;
            CHECK(leaf >= 0 && leaf < static_cast<int>(kMaxTexStages) &&
                  d.stages[leaf].texCacheId == refused.cacheId);
        }
        const CachedTexRef sky = CacheBaseTexture(backend, &cube);
        CHECK(sky.valid && sky.isCubemap);
        CHECK(CacheBaseTexture(backend, &atlas).valid);
    }
    gRefuse = false;
    CHECK(!backend.LookupTexture(refused.cacheId) && !backend.LookupTexture(cube.cacheId) &&
          !backend.LookupTexture(atlas.cacheId));
}

void TestProjectorMaterialAndTexCoordCount(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture projTex{};
    projTex.cacheId = 0x8101;
    FakeTexture gradTex{};
    gradTex.cacheId = 0x8102;
    StubMat projected = MakeTexture(projTex);
    StubMat gradient = MakeTexture(gradTex);

    float projMatrix[16]{};
    float gradMatrix[16]{};
    for (int i = 0; i < 16; ++i) {
        projMatrix[i] = static_cast<float>(i + 1);
        gradMatrix[i] = static_cast<float>(100 + i);
    }

    StubMat pm(gBaseVtbl, MT_ProjectorMaterial, gStubUProjectorMaterialClass);
    WriteOffset<UMaterial*>(pm.mem, kUProjectorMaterialProjectedOffset, projected.Ptr());
    WriteOffset<UMaterial*>(pm.mem, kUProjectorMaterialGradientOffset, gradient.Ptr());
    WriteOffset<BYTE>(pm.mem, kUProjectorMaterialFrameBufferBlendingOffset, 3); // PB_Add
    WriteOffset(pm.mem, kUProjectorMaterialMatrixOffset, projMatrix);
    WriteOffset(pm.mem, kUProjectorMaterialGradientMatrixOffset, gradMatrix);
    WriteOffset<DWORD>(pm.mem, kUProjectorMaterialFlagsOffset, 0x05u); // bProjected | bGradient

    MaterialDesc desc = TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Projector);
    CHECK(desc.unlit && !desc.useVertexColor && !desc.zWrite && desc.zTest);
    CHECK(desc.blendMode == BlendMode::Additive);
    CHECK(desc.stages[0].isValid && desc.stages[0].texCacheId == projTex.cacheId);
    CHECK(desc.stages[0].coordSource == kTexCoordSourceProjectorCoords);
    CHECK(desc.stages[0].projected && desc.stages[0].texCoordCount == 3);
    CHECK(std::memcmp(desc.stages[0].texMatrix.m, projMatrix, sizeof(projMatrix)) == 0);
    CHECK(desc.stages[1].isValid && desc.stages[1].texCacheId == gradTex.cacheId);
    CHECK(desc.stages[1].coordSource == kTexCoordSourceProjectorCoords);
    CHECK(!desc.stages[1].projected && desc.stages[1].texCoordCount == 2);
    CHECK(std::memcmp(desc.stages[1].texMatrix.m, gradMatrix, sizeof(gradMatrix)) == 0);

    // bProjected | bStaticProjector: UV0 with identity matrix, no gradient.
    WriteOffset<DWORD>(pm.mem, kUProjectorMaterialFlagsOffset, 0x21u);
    WriteOffset<BYTE>(pm.mem, kUProjectorMaterialFrameBufferBlendingOffset, 2);
    desc = TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    const Mat4 identity = Mat4::Identity();
    CHECK(desc.blendMode == BlendMode::AlphaBlend);
    CHECK(desc.useVertexColor);
    CHECK(desc.stages[0].coordSource == 0);
    CHECK(desc.stages[0].projected && desc.stages[0].texCoordCount == 3);
    CHECK(std::memcmp(desc.stages[0].texMatrix.m, identity.m, sizeof(identity.m)) == 0);
    CHECK(!desc.stages[1].isValid);

    WriteOffset<DWORD>(pm.mem, kUProjectorMaterialFlagsOffset, 0u);
    WriteOffset<BYTE>(pm.mem, kUProjectorMaterialFrameBufferBlendingOffset, 0);
    desc = TranslateMaterial(backend, sidecars, pm.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.blendMode == BlendMode::Modulate);
    CHECK(!desc.stages[0].projected && desc.stages[0].texCoordCount == 2);

    // UTexModifier TexCoordCount: TCN_3DCoords=1 -> 3, TCN_4DCoords=2 -> 4.
    StubMat texMod(gTexModVtbl, MT_TexModifier, gStubUTexModifierClass);
    WriteOffset<UMaterial*>(texMod.mem, kUModifierMaterialOffset, projected.Ptr());
    WriteOffset<BYTE>(texMod.mem, kUTexModifierTexCoordSourceOffset, 0);
    WriteOffset<BYTE>(texMod.mem, kUTexModifierTexCoordCountOffset, 1);
    WriteOffset<DWORD>(texMod.mem, kUTexModifierFlagsOffset, 0x01u);
    desc = TranslateMaterial(backend, sidecars, texMod.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].projected && desc.stages[0].texCoordCount == 3);
    WriteOffset<BYTE>(texMod.mem, kUTexModifierTexCoordCountOffset, 2);
    desc = TranslateMaterial(backend, sidecars, texMod.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.stages[0].texCoordCount == 4);
}

// Stock SetProjectorMaterial also looks at the material of the surface the projector lands on.
void TestProjectorSurfaceMaterial(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture projTex{}, proj2Tex{}, gradTex{}, diffTex{}, diff2Tex{}, maskTex{};
    projTex.cacheId = 0x8301;
    proj2Tex.cacheId = 0x8302;
    gradTex.cacheId = 0x8303;
    diffTex.cacheId = 0x8304;
    diff2Tex.cacheId = 0x8305;
    maskTex.cacheId = 0x8306;
    StubMat proj = MakeTexture(projTex), proj2 = MakeTexture(proj2Tex), grad = MakeTexture(gradTex);
    StubMat diff = MakeTexture(diffTex), diff2 = MakeTexture(diff2Tex), mask = MakeTexture(maskTex);
    StubMat fence = MakeShader(diff.Ptr(), mask.Ptr());

    FMatrix pm{};
    for (int i = 0; i < 16; ++i) reinterpret_cast<float*>(&pm)[i] = static_cast<float>(i + 1);
    StubMat p(gBaseVtbl, MT_ProjectorMaterial, gStubUProjectorMaterialClass);
    WriteOffset<UMaterial*>(p.mem, kUProjectorMaterialProjectedOffset, proj.Ptr());
    WriteOffset<UMaterial*>(p.mem, kUProjectorMaterialGradientOffset, grad.Ptr());
    WriteOffset<BYTE>(p.mem, kUProjectorMaterialFrameBufferBlendingOffset, 1); // PB_Modulate
    WriteOffset<FMatrix>(p.mem, kUProjectorMaterialMatrixOffset, pm);
    const auto translate = [&](DWORD flags, UMaterial* surface, BYTE blending = 0) {
        WriteOffset<DWORD>(p.mem, kUProjectorMaterialFlagsOffset, flags);
        WriteOffset<UMaterial*>(p.mem, kUProjectorMaterialBaseMaterialOffset, surface);
        WriteOffset<BYTE>(p.mem, kUProjectorMaterialMaterialBlendingOffset, blending);
        return TranslateMaterial(backend, sidecars, p.Ptr(), nullptr, 0.0f, false);
    };
    const auto isMask = [](const TexStageDesc& s, std::uint64_t id, int uv) {
        const Mat4 identity = Mat4::Identity();
        return s.isValid && s.texCacheId == id && s.coordSource == uv && !s.projected &&
               s.texCoordCount == 2 &&
               std::memcmp(s.texMatrix.m, identity.m, sizeof(identity.m)) == 0;
    };
    const auto stageOf = [](const MaterialDesc& d, std::int32_t ref) -> const TexStageDesc& {
        static const TexStageDesc none{};
        return ref >= kExprStageBase && ref < kExprStageBase + static_cast<int>(kMaxTexStages)
                   ? d.stages[ref - kExprStageBase] : none;
    };

    // Mask. A moving projector (player shadow, flags as ShadowProjector sets them) asks for it with
    // bProjectOnAlpha and reads UV0. A static one always uses it and reads UV1.
    MaterialDesc d = translate(0x0du, fence.Ptr());
    CHECK(isMask(d.stages[2], maskTex.cacheId, 0));
    CHECK(d.stages[0].texCacheId == projTex.cacheId && d.stages[1].texCacheId == gradTex.cacheId);
    CHECK(d.projectorBaseBlend == kProjectorBaseNone && d.combinerExprRef == kExprUnused);
    CHECK(!translate(0x05u, fence.Ptr()).stages[2].isValid);
    CHECK(isMask(translate(0x20u, fence.Ptr()).stages[2], maskTex.cacheId, 1));
    CHECK(!translate(0x20u, nullptr).stages[2].isValid);

    // A masked or alpha texture is its own mask, a plain one has none.
    CHECK(!translate(0x20u, diff.Ptr()).stages[2].isValid);
    for (const DWORD texFlags : {0x01u, 0x02u}) {
        WriteOffset<DWORD>(diff.mem, kUTextureFlagsOffset, texFlags);
        CHECK(isMask(translate(0x20u, diff.Ptr()).stages[2], diffTex.cacheId, 1));
    }
    WriteOffset<DWORD>(diff.mem, kUTextureFlagsOffset, 0);

    // The mask ignores its own texture movers; the picture of the surface keeps them.
    FMatrix slide{};
    slide.Planes[0].X = slide.Planes[1].Y = slide.Planes[2].Z = slide.Planes[3].W = 1.0f;
    slide.Planes[2].X = 0.25f;
    const auto mover = [&](UMaterial* inner) {
        StubMat m(gTexModVtbl, MT_TexModifier, gStubUTexModifierClass);
        WriteOffset<UMaterial*>(m.mem, kUModifierMaterialOffset, inner);
        WriteOffset<BYTE>(m.mem, kUTexModifierTexCoordSourceOffset, kTexCoordSourceNoChange);
        WriteOffset<FMatrix*>(m.mem, kStubExtraPtrOffset, &slide);
        return m;
    };
    StubMat movingDiff = mover(diff.Ptr()), movingMask = mover(mask.Ptr());
    StubMat movingFence = MakeShader(movingDiff.Ptr(), movingMask.Ptr());
    for (const bool isStatic : {false, true}) {
        d = translate(isStatic ? 0x20u : 0x0du, movingFence.Ptr(), 1);
        CHECK(isMask(d.stages[2], maskTex.cacheId, isStatic ? 1 : 0));
        CHECK(d.projectorBaseBlend == kProjectorBaseModulate2X);
        const TexStageDesc& surface = stageOf(d, d.diffuseExprRef);
        CHECK(surface.isValid && surface.texCacheId == diffTex.cacheId);
        CHECK(surface.coordSource == (isStatic ? 1 : 0) && !surface.projected);
        CHECK(Near(surface.texMatrix.m[8], 0.25f));
    }

    // PB_AlphaBlend mixes by the projected alpha; stock ignores PB_None and PB_Add here.
    CHECK(translate(0x20u, diff.Ptr(), 2).projectorBaseBlend == kProjectorBaseAlphaBlend);
    CHECK(translate(0x20u, diff.Ptr(), 3).projectorBaseBlend == kProjectorBaseNone);
    CHECK(translate(0x20u, diff.Ptr(), 3).diffuseExprRef == kExprUnused);
    CHECK(translate(0x20u, nullptr, 1).projectorBaseBlend == kProjectorBaseNone);

    // A surface that is itself a combiner is evaluated as a whole.
    StubMat wall = MakeCombiner(2 /* Multiply */, 3, diff.Ptr(), diff2.Ptr());
    d = translate(0x20u, wall.Ptr(), 1);
    CHECK(d.projectorBaseBlend == kProjectorBaseModulate2X);
    CHECK(d.diffuseExprRef >= kExprNodeBase && d.numCombineNodes == 1);

    // Stages 1 and 2 fade the projector by their alpha. Without a gradient or a mask they stay
    // empty: the alpha of a mixed-in picture may be anything (AS-Convoy's floor has its shine
    // there).
    for (const BYTE blending : {BYTE{1}, BYTE{2}}) {
        for (UMaterial* surface : {diff.Ptr(), wall.Ptr()}) {
            d = translate(0x20u, surface, blending);
            CHECK(d.projectorBaseBlend == blending && d.diffuseExprRef >= 0);
            CHECK(!d.stages[1].isValid && !d.stages[2].isValid);
        }
    }

    // Fade on faces turned away: moving projectors only, and not with bProjectOnBackfaces.
    CHECK(translate(0x0du, fence.Ptr()).projectorFacingFade);
    CHECK(!translate(0x1du, fence.Ptr()).projectorFacingFade);
    CHECK(!translate(0x20u, fence.Ptr()).projectorFacingFade);

    // Vertex fade of static projectors, as stock decides it.
    CHECK(!translate(0x0du, fence.Ptr()).useVertexColor);
    CHECK(translate(0x20u, diff.Ptr(), 1).useVertexColor);
    CHECK(translate(0x30u, diff.Ptr(), 0).useVertexColor);
    CHECK(!translate(0x30u, diff.Ptr(), 1).useVertexColor);
    CHECK(translate(0x34u, diff.Ptr(), 1).useVertexColor);

    // A two-sided surface shader makes the projector two-sided as well.
    StubMat leaf = MakeShader(diff.Ptr(), mask.Ptr(), nullptr, nullptr, nullptr, 0x01u);
    CHECK(translate(0x20u, leaf.Ptr()).twoSided && !translate(0x20u, fence.Ptr()).twoSided);

    // Water caustics: two moving pictures multiplied. Both must arrive, on the projector's coords.
    StubMat movingA = mover(proj.Ptr());
    StubMat caustics = MakeCombiner(2 /* Multiply */, 3, movingA.Ptr(), proj2.Ptr());
    WriteOffset<UMaterial*>(p.mem, kUProjectorMaterialProjectedOffset, caustics.Ptr());
    for (const bool isStatic : {false, true}) {
        d = translate(isStatic ? 0x20u : 0x0du, fence.Ptr(), 1);
        CHECK(d.numCombineNodes == 1 && d.combinerExprRef == kExprNodeBase);
        if (d.numCombineNodes != 1) continue;
        CHECK(d.combineNodes[0].op == CombineOp::Multiply);
        const TexStageDesc& a = stageOf(d, d.combineNodes[0].arg1);
        const TexStageDesc& b = stageOf(d, d.combineNodes[0].arg2);
        CHECK(a.isValid && a.texCacheId == projTex.cacheId);
        CHECK(b.isValid && b.texCacheId == proj2Tex.cacheId);
        for (const TexStageDesc* s : {&a, &b}) {
            CHECK(s->projected && s->texCoordCount == 3);
            CHECK(s->coordSource == (isStatic ? 0 : kTexCoordSourceProjectorCoords));
        }
        CHECK(isMask(d.stages[2], maskTex.cacheId, isStatic ? 1 : 0));
        CHECK(stageOf(d, d.diffuseExprRef).texCacheId == diffTex.cacheId);
        CHECK(d.stages[0].isValid);

        d = translate(isStatic ? 0x20u : 0x01u, wall.Ptr(), 1);
        CHECK(d.numCombineNodes == 2 && d.combinerExprRef >= kExprNodeBase);
        CHECK(d.diffuseExprRef >= kExprNodeBase && d.diffuseExprRef != d.combinerExprRef);
        CHECK(!d.stages[1].isValid && !d.stages[2].isValid);
    }

    // A FinalBlend around the picture changes nothing.
    StubMat fb = MakeFinalBlend(proj.Ptr(), 3);
    WriteOffset<UMaterial*>(p.mem, kUProjectorMaterialProjectedOffset, fb.Ptr());
    d = translate(0x20u, nullptr);
    CHECK(d.combinerExprRef == kExprUnused && d.stages[0].texCacheId == projTex.cacheId);
    CHECK(d.blendMode == BlendMode::Modulate);
}

// Warnings about content go to the game's log. Nobody sees stderr on Windows.
void TestWarningsReachLog(UrGLBackend& backend, SidecarStore& sidecars) {
    const auto logged = [](const char* text) { return gLogged.find(text) != std::string::npos; };
    std::array<FakeTexture, kMaxTexStages + 1> pictures{};
    std::deque<StubMat> mats;
    UMaterial* chain = nullptr;
    for (std::size_t i = 0; i < pictures.size(); ++i) {
        pictures[i].cacheId = 0x8401 + i;
        UMaterial* picture = mats.emplace_back(MakeTexture(pictures[i])).Ptr();
        chain = chain ? mats.emplace_back(MakeCombiner(2 /* Multiply */, 3, picture, chain)).Ptr()
                      : picture;
    }
    TranslateMaterial(backend, sidecars, chain, nullptr, 0.0f, false);
    CHECK(logged("UrGLDrv: combiner tree exceeds 6 stages, 8 nodes or 4 constants"));

    const auto dir = MakeTestDir("urgl-mat-wide-");
    WriteTga24(dir / "Pkg" / "Wide_D.tga", 8, 4, 20, 40, 60);
    FakeNameEntry pkgName{}, wideName{};
    std::copy_n(L"Pkg", 3, pkgName.text);
    std::copy_n(L"Wide", 4, wideName.text);
    void* names[] = {&pkgName, &wideName};
    const FArray savedNames = gStubFNameNames;
    gStubFNameNames = {names, 2, 2};
    alignas(16) BYTE pkgObj[kStubMatSize]{};
    WriteOffset<INT>(pkgObj, kUObjectNameOffset, 0);
    FakeTexture wideTex{};
    wideTex.cacheId = 0x8410;
    StubMat wide = MakeTexture(wideTex);
    WriteOffset<void*>(wide.mem, kUObjectOuterOffset, pkgObj);
    WriteOffset<INT>(wide.mem, kUObjectNameOffset, 1);
    SidecarStore store;
    store.Configure(dir, {});
    TranslateMaterial(backend, store, wide.Ptr(), nullptr, 0.0f, false);
    CHECK(logged("UrGLDrv: _D sidecar aspect (8x4) differs from original (4x4)"));
    gStubFNameNames = savedNames;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void TestShaderMaskExpressions(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture diffTex{}, specTex{}, siTex{}, maskATex{}, maskBTex{};
    diffTex.cacheId = 0x8201;
    specTex.cacheId = 0x8202;
    siTex.cacheId = 0x8203;
    maskATex.cacheId = 0x8204;
    maskBTex.cacheId = 0x8205;
    StubMat diff = MakeTexture(diffTex);
    StubMat spec = MakeTexture(specTex);
    StubMat si = MakeTexture(siTex);
    StubMat maskA = MakeTexture(maskATex);
    StubMat maskB = MakeTexture(maskBTex);
    StubMat specMask = MakeCombiner(2 /* Multiply */, 1, maskA.Ptr(), maskB.Ptr());
    StubMat siMask = MakeCombiner(3 /* Add */, 2, maskA.Ptr(), maskB.Ptr());

    StubMat sh = MakeShader(diff.Ptr(), nullptr, spec.Ptr(), specMask.Ptr(), si.Ptr());
    WriteOffset<UMaterial*>(sh.mem, kUShaderSelfIlluminationMaskOffset, siMask.Ptr());
    MaterialDesc desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.specMaskExpr >= kExprNodeBase);
    CHECK(desc.selfIllumMaskExpr >= kExprNodeBase);
    CHECK(desc.specMaskExpr != desc.selfIllumMaskExpr);
    CHECK((desc.legacySlotMask & ((1u << 3) | (1u << 5))) == 0);
    CHECK((desc.legacySlotMask & ((1u << 2) | (1u << 4))) == ((1u << 2) | (1u << 4)));

    // Without self-illumination a mask expression must stay unused, or it would darken.
    StubMat noSi = MakeShader(diff.Ptr());
    WriteOffset<UMaterial*>(noSi.mem, kUShaderSelfIlluminationMaskOffset, siMask.Ptr());
    desc = TranslateMaterial(backend, sidecars, noSi.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.selfIllumMaskExpr == kExprUnused);

    // A plain bitmap mask keeps the fixed-slot fast path.
    StubMat plain = MakeShader(diff.Ptr(), nullptr, spec.Ptr(), maskA.Ptr());
    desc = TranslateMaterial(backend, sidecars, plain.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.specMaskExpr == kExprUnused);
    CHECK(desc.stages[3].isValid && desc.stages[3].texCacheId == maskATex.cacheId);
}

// A mask is often the glow or the skin once more. When the stages run out it must not take one of
// its own: the Necris skins of the UT3 characters lost their reflection that way.
void TestMasksShareAPicture(UrGLBackend& backend, SidecarStore& sidecars) {
    enum : std::size_t { kSkin, kLight, kHeat, kShine, kRoom, kGlow, kExtra, kCount };
    std::array<FakeTexture, kCount> pictures{};
    std::deque<StubMat> mats;
    std::array<UMaterial*, kCount> pic{};
    for (std::size_t i = 0; i < kCount; ++i) {
        pictures[i].cacheId = 0x8501 + i;
        pic[i] = mats.emplace_back(MakeTexture(pictures[i])).Ptr();
    }
    const auto refOf = [&](const MaterialDesc& d, std::size_t picture) {
        std::int32_t ref = kExprUnused;
        for (std::size_t s = 0; s < kMaxTexStages; ++s) {
            if (!d.stages[s].isValid || d.stages[s].texCacheId != pictures[picture].cacheId) continue;
            CHECK(ref == kExprUnused); // one stage is enough
            ref = kExprStageBase + static_cast<std::int32_t>(s);
        }
        return ref;
    };
    const auto translate = [&](StubMat& shader, UMaterial* glowMask) {
        WriteOffset<UMaterial*>(shader.mem, kUShaderSelfIlluminationMaskOffset, glowMask);
        gLogged.clear();
        return TranslateMaterial(backend, sidecars, shader.Ptr(), nullptr, 0.0f, false);
    };

    // The glow is its own mask.
    StubMat warm = MakeCombiner(2 /* Multiply */, 0, pic[kLight], pic[kHeat]);
    StubMat warmSkin = MakeCombiner(3 /* Add */, 4, warm.Ptr(), pic[kSkin]);
    StubMat reflection = MakeCombiner(2, 0, pic[kShine], pic[kRoom]);
    StubMat necris = MakeShader(warmSkin.Ptr(), nullptr, reflection.Ptr(), nullptr, pic[kGlow]);
    MaterialDesc d = translate(necris, pic[kGlow]);
    for (std::size_t i = kSkin; i <= kGlow; ++i) CHECK(refOf(d, i) != kExprUnused);
    CHECK(d.selfIllumMaskExpr == refOf(d, kGlow));
    CHECK((d.legacySlotMask & ((1u << 4) | (1u << 5))) == (1u << 4));
    CHECK(d.specularExprRef >= kExprNodeBase);
    if (d.specularExprRef >= kExprNodeBase) {
        const CombineNode& mix = d.combineNodes[d.specularExprRef - kExprNodeBase];
        CHECK(mix.op == CombineOp::Multiply);
        CHECK(mix.arg1 == refOf(d, kShine) && mix.arg2 == refOf(d, kRoom));
    }
    CHECK(gLogged.empty()); // nothing was left out in the end

    // The glow is the mask of the reflection as well.
    StubMat shield = MakeShader(warmSkin.Ptr(), nullptr, reflection.Ptr(), pic[kGlow], pic[kGlow]);
    d = translate(shield, pic[kGlow]);
    for (std::size_t i = kSkin; i <= kGlow; ++i) CHECK(refOf(d, i) != kExprUnused);
    CHECK(d.specMaskExpr == refOf(d, kGlow) && d.selfIllumMaskExpr == refOf(d, kGlow));
    CHECK(gLogged.empty());

    // Both masks are the skin.
    StubMat blend = MakeCombiner(5 /* AlphaBlend */, 0, pic[kLight], pic[kHeat], pic[kShine]);
    StubMat fire = MakeCombiner(3, 0, pic[kRoom], pic[kGlow]);
    StubMat skull = MakeShader(pic[kSkin], nullptr, blend.Ptr(), pic[kSkin], fire.Ptr());
    d = translate(skull, pic[kSkin]);
    for (std::size_t i = kSkin; i <= kGlow; ++i) CHECK(refOf(d, i) != kExprUnused);
    CHECK(d.specMaskExpr == kExprStageBase && d.selfIllumMaskExpr == kExprStageBase);
    CHECK((d.legacySlotMask & ((1u << 3) | (1u << 5))) == 0);
    CHECK(gLogged.empty());

    // The masks are alike, but no other picture is.
    StubMat pair = MakeCombiner(2, 0, pic[kLight], pic[kHeat]);
    StubMat spark = MakeShader(pic[kSkin], nullptr, pair.Ptr(), pic[kExtra], reflection.Ptr());
    d = translate(spark, pic[kExtra]);
    for (std::size_t i = kSkin; i <= kExtra; ++i) CHECK((refOf(d, i) != kExprUnused) == (i != kGlow));
    CHECK(d.specMaskExpr == refOf(d, kExtra));
    CHECK(d.selfIllumMaskExpr == kExprUnused && (d.legacySlotMask & (1u << 5)) != 0);
    CHECK(gLogged.empty());

    // The mask of the shine is the alpha of the surface as well.
    StubMat pane = MakeCombiner(3, 0, warm.Ptr(), pair.Ptr());
    StubMat bubble = MakeCombiner(3, 0, pic[kSkin], pic[kRoom]);
    StubMat crystal = MakeCombiner(3, 0, pane.Ptr(), bubble.Ptr());
    StubMat glass = MakeShader(crystal.Ptr(), nullptr, pic[kShine], pic[kGlow]);
    StubMat window = MakeFinalBlend(glass.Ptr(), 6 /* FB_Brighten */);
    gLogged.clear();
    d = TranslateMaterial(backend, sidecars, window.Ptr(), nullptr, 0.0f, false);
    for (std::size_t i = kSkin; i <= kGlow; ++i) CHECK(refOf(d, i) != kExprUnused);
    CHECK(AlphaPicture(d) == pictures[kGlow].cacheId);
    CHECK(gLogged.empty());
    WriteOffset<BYTE>(necris.mem, kUShaderOutputBlendingOffset, 1); // OB_Masked
    d = translate(necris, pic[kGlow]);
    for (std::size_t i = kSkin; i <= kGlow; ++i) CHECK(refOf(d, i) != kExprUnused);
    CHECK(AlphaPicture(d) == pictures[kGlow].cacheId);
    CHECK(d.selfIllumMaskExpr == refOf(d, kGlow) && gLogged.empty());
    WriteOffset<BYTE>(necris.mem, kUShaderOutputBlendingOffset, 0);

    // Seven different pictures do not fit. Then the log says so.
    d = translate(necris, pic[kExtra]);
    CHECK(gLogged.find("combiner tree exceeds") != std::string::npos);
}

// True when some node replaces its color input's alpha with the given texture's alpha.
bool HasOpacityNode(const MaterialDesc& desc, std::uint64_t colorId, std::uint64_t alphaId) {
    const auto holds = [&desc](std::int32_t ref, std::uint64_t id) {
        return ref >= kExprStageBase && ref < kExprStageBase + static_cast<int>(kMaxTexStages) &&
               desc.stages[ref - kExprStageBase].texCacheId == id;
    };
    for (int i = 0; i < desc.numCombineNodes; ++i) {
        const CombineNode& n = desc.combineNodes[i];
        if (n.alphaOp == AlphaOp::UseAlphaMat2 && holds(n.arg1, colorId) &&
            holds(n.arg2, alphaId)) {
            return true;
        }
    }
    return false;
}

void TestDirectShaderOpacityModifier(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture diffuse{}, opaque{}, transparent{};
    diffuse.cacheId = 0x8401;
    opaque.cacheId = 0x8402;
    transparent.cacheId = 0x8403;
    transparent.bgra[3] = 0;
    StubMat a = MakeTexture(diffuse);
    StubMat b = MakeTexture(opaque);
    StubMat c = MakeTexture(transparent);
    StubMat modifier = MakeOpacityMod(b.Ptr(), c.Ptr());
    StubMat shader = MakeShader(a.Ptr(), modifier.Ptr());
    MaterialDesc desc = TranslateMaterial(backend, sidecars, shader.Ptr(), nullptr, 0.0f, false);

    // Follow the actual alpha inputs from each output, ignoring disconnected nodes.
    const auto alphaOf = [&](int ref) -> int {
        for (int i = 0; i < desc.numCombineNodes && ref >= kExprNodeBase; ++i) {
            if (ref - kExprNodeBase >= desc.numCombineNodes) return -1;
            const auto& node = desc.combineNodes[ref - kExprNodeBase];
            if (node.alphaOp != AlphaOp::UseAlphaMat2) return -1;
            ref = node.arg2;
        }
        if (ref < kExprStageBase || ref >= kExprStageBase + static_cast<int>(kMaxTexStages))
            return -1;
        const auto& stage = desc.stages[ref - kExprStageBase];
        if (!stage.isValid) return -1;
        for (const auto* tex : {&diffuse, &opaque, &transparent}) {
            if (stage.texCacheId == tex->cacheId) return tex->bgra[3];
        }
        return -1;
    };
    CHECK(alphaOf(desc.diffuseExprRef) == 0);
    CHECK(HasOpacityNode(desc, opaque.cacheId, transparent.cacheId));
    CHECK((desc.legacySlotMask & (1u << 1)) == 0);
    CHECK(desc.blendMode == BlendMode::AlphaBlend && !desc.zWrite);

    StubMat masks = MakeShader(a.Ptr(), nullptr, a.Ptr(), modifier.Ptr(), a.Ptr());
    WriteOffset<UMaterial*>(masks.mem, kUShaderSelfIlluminationMaskOffset, modifier.Ptr());
    desc = TranslateMaterial(backend, sidecars, masks.Ptr(), nullptr, 0.0f, false);
    CHECK(alphaOf(desc.specMaskExpr) == 0);
    CHECK(alphaOf(desc.selfIllumMaskExpr) == 0);
    CHECK((desc.legacySlotMask & ((1u << 3) | (1u << 5))) == 0);
}

void TestNestedOpacityModifierInCombiner(UrGLBackend& backend, SidecarStore& sidecars) {
    FakeTexture colorTex{}, alphaTex{}, otherTex{};
    colorTex.cacheId = 0x8301;
    alphaTex.cacheId = 0x8302;
    otherTex.cacheId = 0x8303;
    StubMat color = MakeTexture(colorTex);
    StubMat alpha = MakeTexture(alphaTex);
    StubMat other = MakeTexture(otherTex);
    StubMat opMod = MakeOpacityMod(color.Ptr(), alpha.Ptr());

    StubMat diffComb = MakeCombiner(2 /* Multiply */, 3, opMod.Ptr(), other.Ptr());
    StubMat sh = MakeShader(diffComb.Ptr());
    MaterialDesc desc = TranslateMaterial(backend, sidecars, sh.Ptr(), nullptr, 0.0f, false);
    CHECK(HasOpacityNode(desc, colorTex.cacheId, alphaTex.cacheId));

    // Root combiner that would otherwise take the fixed-slot path.
    StubMat root = MakeCombiner(0, 3, opMod.Ptr(), other.Ptr());
    desc = TranslateMaterial(backend, sidecars, root.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.mode == MaterialMode::Combiner);
    CHECK(desc.combinerExprRef >= kExprNodeBase);
    CHECK(HasOpacityNode(desc, colorTex.cacheId, alphaTex.cacheId));

    // An opacity input that loops back to its own modifier must terminate.
    StubMat loop = MakeOpacityMod(color.Ptr(), nullptr);
    WriteOffset<UMaterial*>(loop.mem, kUOpacityModifierOpacityOffset, loop.Ptr());
    StubMat loopRoot = MakeCombiner(0, 3, loop.Ptr(), other.Ptr());
    desc = TranslateMaterial(backend, sidecars, loopRoot.Ptr(), nullptr, 0.0f, false);
    CHECK(desc.combinerExprRef >= 0);
}

// Expected numbers worked out by hand from the stock SetLight.
void TestLights() {
    alignas(8) BYTE actor[0x100]{};
    FDynamicLight light{};
    light.Actor = actor;
    light.ColorR = 1.0f;
    light.ColorG = 0.5f;
    light.ColorB = 0.25f;
    light.Alpha = 0.5f;
    light.Radius = 100.0f;
    light.Position = {10.0f, 20.0f, 30.0f};
    light.Direction = {0.0f, 0.0f, -2.0f};
    const auto lit = [&light](float distance, float size) {
        return TranslateLight(&light, 2.0f, {{10.0f, 20.0f + distance, 30.0f}, size});
    };
    const auto close = [](float value, float expected) {
        return std::fabs(value - expected) <= 1e-3f * std::fabs(expected);
    };

    // The fade is fitted to the size of the mesh and to how far away it is.
    struct Fit {
        float distance, size, constant, slope;
    };
    for (const Fit& fit : {Fit{40.0f, 20.0f, 0.1268263f, 0.02156047f}, // 20 to 60 away
                           Fit{40.0f, 0.0f, 0.7716049f, 0.0f},         // no size
                           Fit{10.0f, 50.0f, 0.3331925f, 0.01812104f}, // the light is inside it
                           Fit{200.0f, 20.0f, 0.01f, 0.7258475f}}) {   // out of reach: dark
        const LightDesc desc = lit(fit.distance, fit.size);
        CHECK(desc.enabled && !desc.directional && !desc.quadratic && desc.spotCosCutoff == 0.0f);
        CHECK(close(desc.fadeConstant, fit.constant) && close(desc.fadeSlope, fit.slope));
        CHECK(desc.position.x == 10.0f && desc.position.y == 20.0f && desc.position.z == 30.0f);
        CHECK(Near(desc.color.x, 1.25f) && Near(desc.color.y, 0.625f) &&
              Near(desc.color.z, 0.3125f));
    }

    // Without a sphere: 1 / (1 + 8 t^2), no extra brightness and no cone.
    actor[kActorLightEffectOffset] = LE_Spotlight;
    actor[kActorLightConeOffset] = 128;
    LightDesc desc = TranslateLight(&light, 2.0f, LitSphere{});
    CHECK(desc.enabled && desc.quadratic && desc.spotCosCutoff == 0.0f);
    CHECK(desc.fadeConstant == 1.0f && close(desc.fadeSlope, 0.0008f) && Near(desc.color.x, 1.0f));

    // A cone of 128 / 256 * 90 degrees.
    for (const BYTE effect : {LE_Spotlight, LE_StaticSpot}) {
        actor[kActorLightEffectOffset] = effect;
        desc = lit(40.0f, 20.0f);
        CHECK(Near(desc.spotCosCutoff, 0.7071068f) && desc.direction.z < 0.0f);
        CHECK(!desc.quadratic && Near(desc.color.x, 1.25f));
    }

    actor[kActorLightEffectOffset] = LE_Negative;
    CHECK(Near(lit(40.0f, 20.0f).color.x, -1.25f));
    CHECK(Near(TranslateLight(&light, 2.0f, LitSphere{}).color.x, -1.0f));

    actor[kActorLightEffectOffset] = LE_QuadraticNonIncidence;
    desc = lit(40.0f, 20.0f);
    CHECK(desc.enabled && desc.quadratic && desc.fadeConstant == 0.0f);
    CHECK(close(desc.fadeSlope, 0.0008f) && Near(desc.color.x, 1.0f));

    actor[kActorLightEffectOffset] = LE_Sunlight;
    light.Radius = 0.0f; // the sun has none
    desc = lit(40.0f, 20.0f);
    CHECK(desc.enabled && desc.directional && desc.direction.z == -2.0f);
    CHECK(Near(desc.color.x, 2.25f));

    // Nothing that could spread garbage over the mesh.
    CHECK(!TranslateLight(nullptr, 1.0f, LitSphere{}).enabled);
    actor[kActorLightEffectOffset] = 0;
    CHECK(!lit(40.0f, 20.0f).enabled && !TranslateLight(&light, 1.0f, LitSphere{}).enabled);
    for (const float bad : {-1.0f, std::nanf(""), HUGE_VALF}) {
        light.Radius = bad;
        CHECK(!lit(40.0f, 20.0f).enabled);
    }
    light.Radius = 100.0f;
    CHECK(!lit(std::nanf(""), 20.0f).enabled && !lit(40.0f, std::nanf("")).enabled);
    light.Position.X = std::nanf("");
    CHECK(!lit(40.0f, 20.0f).enabled);
}

} // namespace

int main() {
    InitVtables();
    ClearTextureAnalysis();

    UrGLBackend backend(&Keep);
    CHECK(backend.Init(&FakeProc));
    SidecarStore sidecars;
    sidecars.Configure(std::filesystem::temp_directory_path() / "urgl-test-empty-sidecars", {});

    TestCompositeLightmap(backend);
    TestDxtFallback(backend);
    TestVertexColorDetection(backend, sidecars);
    TestConstantDiffuseWithOpacityExpr(backend, sidecars);
    TestResolveStageAndOpacityStage(backend, sidecars);
    TestDetailOnTextureSubclass(backend, sidecars);
    TestSimpleOpacityExprOverride(backend, sidecars);
    TestTextureFlagsAndBlendModes(backend, sidecars);
    TestSidecarDiffuseAlphaAndMasks(backend);
    TestParticleMaterialSoftFlag(backend, sidecars);
    TestV032MaterialFeatures(backend);
    TestProjectorAndOverlayMaterials(backend);
    TestDetailNormalMapNeedsSidecarPbr(backend, sidecars);
    TestDetailCoordinates(backend, sidecars);
    TestDetailTexturesOff(backend, sidecars);
    TestDetailOfCombinedDiffuse(backend, sidecars);
    TestDetailOfShaderInputs(backend, sidecars);
    TestDetailUnderSidecarGlow(backend);
    TestFinalBlendReplacesTextureRules(backend, sidecars);
    TestCombinerStockRules(backend, sidecars);
    TestStoredVertexAlpha(backend, sidecars);
    TestAlphaOfLastMask(backend, sidecars);
    TestOverlayPassFlags(backend, sidecars);
    TestRefusedPicture(backend, sidecars);
    TestProjectorMaterialAndTexCoordCount(backend, sidecars);
    TestProjectorSurfaceMaterial(backend, sidecars);
    TestWarningsReachLog(backend, sidecars);
    TestShaderMaskExpressions(backend, sidecars);
    TestMasksShareAPicture(backend, sidecars);
    TestDirectShaderOpacityModifier(backend, sidecars);
    TestNestedOpacityModifierInCombiner(backend, sidecars);
    TestLights();

    backend.Shutdown();
    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
