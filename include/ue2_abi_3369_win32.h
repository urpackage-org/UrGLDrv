// Retail UT2004 v3369, Windows x86 (MSVC ABI). See docs/ARCHITECTURE.md.
//
// Only what UrGLDrv touches is modelled. Nothing links against a .lib: every Core.dll and
// Engine.dll export is resolved at runtime into urgl_win32::gImports.
//
// This header must not share a translation unit with <windows.h> (its DWORD differs).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

using BYTE = std::uint8_t;
using SBYTE = std::int8_t;
using WORD = std::uint16_t;
using SWORD = std::int16_t;
using INT = std::int32_t;
using DWORD = std::uint32_t;
using QWORD = std::uint64_t;
using UBOOL = std::int32_t;
using FLOAT = float;
using TCHAR = wchar_t; // UTF-16

struct FColor { BYTE B, G, R, A; };
struct FVector { FLOAT X, Y, Z; };
struct FPlane { FLOAT X, Y, Z, W; };
struct FSphere { FLOAT X, Y, Z, W; };
struct FMatrix { FPlane Planes[4]; };
struct FGuid { DWORD A, B, C, D; };
struct FName { INT Index; };
struct FArray { void* Data; INT ArrayNum; INT ArrayMax; };
struct FString : FArray {};

struct FRenderCaps {
    INT MaxSimultaneousTerrainLayers;
    INT PixelShaderVersion;
    INT Reserved0;
    INT TerrainWeightMaps; // v3374; the v3369 engine goes by GIsOpenGL instead
};

// What we tell the engine we can do. With TerrainWeightMaps the terrain layers come as
// weights that add up to one and must be summed. Without it (stock OpenGLDrv) each layer
// comes with its own alpha map and is blended over the ones below, which is how
// MaterialMode::Terrain draws. No pixel shaders, so UHardwareShader uses its
// FallbackMaterial instead of drawing vertex color.
inline constexpr FRenderCaps kRenderCaps{1, 0, 1, 0};

struct FOutputDevice;
struct UClass;
struct UMaterial;
struct UTexture;
struct UViewport;
struct FBaseTexture;
struct FTexture;
struct FCubemap;
struct FCompositeTexture;
struct FRenderTarget;
struct FVertexStream;
struct FIndexBuffer;

enum ECullMode : INT { CM_CW = 0, CM_CCW = 1, CM_None = 2 };
enum ETransformType : INT { TT_LocalToWorld = 0, TT_WorldToCamera = 1, TT_CameraToScreen = 2 };
enum ECompareFunction : INT {
    CF_Never = 1, CF_Less, CF_Equal, CF_LessEqual, CF_Greater, CF_NotEqual, CF_GreaterEqual,
    CF_Always,
};
enum EStencilOp : INT {
    SO_Keep = 1, SO_Zero, SO_Replace, SO_IncrementSat, SO_DecrementSat, SO_Invert, SO_Increment,
    SO_Decrement,
};
enum EPrimitiveType : INT {
    PT_TriangleList = 0, PT_TriangleStrip, PT_TriangleFan, PT_PointList, PT_LineList,
};
enum EVertexComponentType : INT { CT_Float4 = 0, CT_Float3, CT_Float2, CT_Float1, CT_Color };
enum EVertexComponentFunction : INT {
    FVF_Position = 0,
    FVF_Normal = 1,
    FVF_Diffuse = 2,
    FVF_Specular = 3,
    FVF_TexCoord0 = 4,
    FVF_TexCoord1 = 5,
    FVF_TexCoord2 = 6,
    FVF_TexCoord3 = 7,
    FVF_TexCoord4 = 8,
    FVF_TexCoord5 = 9,
    FVF_TexCoord6 = 10,
    FVF_TexCoord7 = 11,
};
enum ETextureFormat : INT {
    TEXF_P8 = 0, TEXF_RGBA7, TEXF_RGB16, TEXF_DXT1, TEXF_RGB8, TEXF_RGBA8, TEXF_NODATA,
    TEXF_DXT3, TEXF_DXT5, TEXF_L8, TEXF_G16, TEXF_RRRGGGBBB,
};
enum ETexClampMode : INT { TC_Wrap = 0, TC_Clamp = 1 };
enum EMaterialType : DWORD {
    MT_Modifier = 0x1,
    MT_Combiner = 0x2,
    MT_Shader = 0x4,
    MT_ColorModifier = 0x8,
    MT_FinalBlend = 0x10,
    MT_OpacityModifier = 0x20,
    MT_BitmapMaterial = 0x40,
    MT_ProjectorMaterial = 0x80,
    MT_TerrainMaterial = 0x100,
    MT_ParticleMaterial = 0x200,
    MT_ConstantMaterial = 0x400,
    MT_VertexColor = 0x800,
    MT_TexModifier = 0x1000,
    MT_Texture = 0x2000,
};
enum ELightEffect : BYTE {
    LE_StaticSpot = 8,
    LE_Spotlight = 12,
    LE_Negative = 19,
    LE_Sunlight = 20,
    LE_QuadraticNonIncidence = 21,
};
enum EPrecacheMode : INT {};
enum EVertexShader : INT {};
enum EHardwareEmulationMode : INT {};

struct FVertexComponent {
    INT Type;     // EVertexComponentType
    INT Function; // EVertexComponentFunction
};

// Resource interfaces: no virtual destructors; declaration order is vtable order.
struct FRenderResource {
    virtual QWORD GetCacheId() = 0; // [0]
    virtual INT GetRevision() = 0;  // [1]
};

struct FVertexStream : FRenderResource { // 9 slots
    virtual INT GetStride() = 0;
    virtual INT GetSize() = 0;
    virtual UBOOL HintDynamic() = 0;
    virtual UBOOL UseNPatches() = 0;
    virtual INT GetComponents(FVertexComponent* OutComponents) = 0;
    virtual void GetStreamData(void* Dest) = 0;
    virtual void GetRawStreamData(void** Dest, INT FirstVertex) = 0; // [8]
};

struct FIndexBuffer : FRenderResource { // 5 slots
    virtual INT GetSize() = 0;
    virtual void GetContents(void*) = 0;
    virtual INT GetIndexSize() = 0; // [4]
};

struct FBaseTexture : FRenderResource { // 14 slots
    virtual FBaseTexture* GetBaseTextureInterface() = 0;
    virtual FCubemap* GetCubemapInterface() = 0;
    virtual FTexture* GetTextureInterface() = 0;
    virtual FCompositeTexture* GetCompositeTextureInterface() = 0;
    virtual FRenderTarget* GetRenderTargetInterface() = 0;
    virtual INT GetWidth() = 0;
    virtual INT GetHeight() = 0;
    virtual INT GetFirstMip() = 0;
    virtual INT GetNumMips() = 0;
    virtual ETextureFormat GetFormat() = 0;
    virtual ETexClampMode GetUClamp() = 0;
    virtual ETexClampMode GetVClamp() = 0; // [13]
};

struct FTexture : FBaseTexture { // 18 slots: v3369 has no IsValidMip
    virtual void* GetRawTextureData(INT MipIndex) = 0; // [14]
    virtual void GetTextureData(INT MipIndex, void* Dest, INT DestStride,
                                ETextureFormat DestFormat, UBOOL ColoredMips) = 0;
    virtual void UnloadRawTextureData(INT MipIndex) = 0;
    virtual UTexture* GetUTexture() = 0; // [17]
};

struct FCompositeTexture : FBaseTexture {
    virtual INT GetNumChildren() = 0; // [14]
    virtual FTexture* GetChild(INT index, INT* x, INT* y) = 0; // [15]
};

struct FCubemap : FBaseTexture {
    virtual FTexture* GetFace(INT FaceIndex) = 0; // [14]
};

struct FRenderTarget : FBaseTexture {};

struct FDynamicLight {
    void* Actor;       // +0x00
    BYTE Pad04[4];     // +0x04
    FLOAT ColorR;      // +0x08
    FLOAT ColorG;      // +0x0c
    FLOAT ColorB;      // +0x10
    BYTE Pad14[4];     // +0x14
    FVector Position;  // +0x18
    FVector Direction; // +0x24
    FLOAT Radius;      // +0x30
    BYTE Pad34[12];    // +0x34
    FLOAT Alpha;       // +0x40
};

constexpr std::size_t kUObjectSize = 0x2c; // the FExec vptr of URenderDevice follows
constexpr std::size_t kRenderDeviceSize = 0xbc;
constexpr std::size_t kUClassSize = 0x524;
constexpr std::size_t kUClassStorage = 0x600; // a little slack; Core owns the layout

// URenderDevice capability flags verified against Win32 OpenGLDrv.dll Init/SetRes and
// Engine.dll UShadowBitmapMaterial::Get (+0x54 enables dynamic shadow render targets).
// Retail v3369 has no SupportsNPOT field (+0x5c is UseCompressedLightmaps).
constexpr std::size_t kRenderDeviceHighDetailActorsOffset = 0x3c;       // UBOOL, config
constexpr std::size_t kRenderDeviceSuperHighDetailActorsOffset = 0x40;  // UBOOL, config
constexpr std::size_t kRenderDeviceDetailTexturesOffset = 0x44;         // UBOOL, config
constexpr std::size_t kRenderDevicePrecacheOnFlipOffset = 0x48;         // UBOOL, consumed by UGameEngine::Draw
constexpr std::size_t kRenderDeviceSupportsCubemapsOffset = 0x4c;       // UBOOL
constexpr std::size_t kRenderDeviceSupportsZTrickOffset = 0x50;         // UBOOL
constexpr std::size_t kRenderDeviceSupportsRenderTargetsOffset = 0x54;  // UBOOL
constexpr std::size_t kRenderDeviceSupportsAuxRenderTargetsOffset = 0x58; // UBOOL

struct UObject {
    BYTE Opaque[kUObjectSize];
};

struct UClass {
    alignas(16) BYTE Opaque[kUClassStorage];
};

struct URenderDevice : UObject {
    void* ExecVTable; // FExec at +0x2c
    BYTE RenderDeviceFields[kRenderDeviceSize - kUObjectSize - sizeof(void*)];
};

// URenderDevice primary vtable: [0..27] UObject, [28] Tick, then these.
enum ERenderDeviceSlot {
    SLOT_Destroy = 10,
    SLOT_Init = 29,
    SLOT_SetRes = 30,
    SLOT_Exit = 31,
    SLOT_Flush = 32,
    SLOT_FlushResource = 33,
    SLOT_ResourceCached = 34,
    SLOT_UpdateGamma = 35,
    SLOT_RestoreGamma = 36,
    SLOT_Lock = 37,
    SLOT_Unlock = 38,
    SLOT_Present = 39,
    SLOT_ReadPixels = 40,
    SLOT_SetEmulationMode = 41,
    SLOT_GetRenderCaps = 42,
    SLOT_Count = 43,
};

// UViewport. Blit flags read from OpenGLDrv.dll SetRes: (Fullscreen ? 1 : 0) | 0x80.
constexpr DWORD kBlitFullscreen = 0x01;
constexpr DWORD kBlitOpenGL = 0x80;
constexpr std::size_t kViewportActorOffset = 0x34;
constexpr std::size_t kViewportSizeXOffset = 0x94;
constexpr std::size_t kViewportSizeYOffset = 0x98;
constexpr std::size_t kViewportResizeSlot = 34;
constexpr std::size_t kViewportGetWindowSlot = 40;
constexpr std::size_t kActorLightEffectOffset = 0x2d;
constexpr std::size_t kActorLightConeOffset = 0x3a;
constexpr std::size_t kActorLevelOffset = 0x94;
constexpr std::size_t kLevelTimeSecondsOffset = 0x424;

constexpr std::size_t kUObjectOuterOffset = 0x1c;
constexpr std::size_t kUObjectNameOffset = 0x24;
constexpr std::size_t kFNameEntryNameOffset = 0x0c;
constexpr std::size_t kUClientBrightnessOffset = 0x80;
constexpr std::size_t kUClientContrastOffset = 0x84;
constexpr std::size_t kUClientGammaOffset = 0x88;

constexpr std::size_t kUTextureDetailOffset = 0x60;
constexpr std::size_t kUTextureDetailScaleOffset = 0x64;
constexpr std::size_t kUTextureFlagsOffset = 0x88; // bit 0 bMasked, 1 bAlphaTexture, 2 bTwoSided
constexpr std::size_t kUTextureMipsOffset = 0xb4;
constexpr std::size_t kMipmapStride = 0x28;
constexpr std::size_t kMipmapDataOffset = 0x1c; // FArray in the lazy byte array

constexpr std::size_t kUObjectClassOffset = 0x28;
constexpr std::size_t kUClassSuperClassOffset = 0x2c;
constexpr std::size_t kUMaterialFallbackMaterialOffset = 0x2c; // UMaterial*
constexpr std::size_t kUMaterialTypeOffset = 0x3c;

constexpr std::size_t kUMaterialPreSetMaterialSlot = 31;
constexpr std::size_t kUMaterialCheckFallbackSlot = 38;
constexpr std::size_t kUBitmapGetRenderInterfaceSlot = 40;
constexpr std::size_t kUBitmapGetSlot = 41;
constexpr std::size_t kUConstantMaterialGetColorSlot = 40;
constexpr std::size_t kUTexModifierGetMatrixSlot = 40;

constexpr std::size_t kUModifierMaterialOffset = 0x40;

constexpr std::size_t kUTexModifierTexCoordSourceOffset = 0x44;
constexpr std::size_t kUTexModifierTexCoordCountOffset = 0x45;
constexpr std::size_t kUTexModifierFlagsOffset = 0x48;

constexpr std::size_t kUFinalBlendFrameBufferBlendingOffset = 0x44;
constexpr std::size_t kUFinalBlendFlagsOffset = 0x48;
constexpr std::size_t kUFinalBlendAlphaRefOffset = 0x4c;

constexpr std::size_t kUColorModifierColorOffset = 0x44;
constexpr std::size_t kUColorModifierFlagsOffset = 0x48;

constexpr std::size_t kUOpacityModifierOpacityOffset = 0x44;
constexpr std::size_t kUOpacityModifierFlagsOffset = 0x48;

constexpr std::size_t kUShaderDiffuseOffset = 0x44;
constexpr std::size_t kUShaderOpacityOffset = 0x48;
constexpr std::size_t kUShaderSpecularOffset = 0x4c;
constexpr std::size_t kUShaderSpecularityMaskOffset = 0x50;
constexpr std::size_t kUShaderSelfIlluminationOffset = 0x54;
constexpr std::size_t kUShaderSelfIlluminationMaskOffset = 0x58;
constexpr std::size_t kUShaderDetailOffset = 0x5c;
constexpr std::size_t kUShaderDetailScaleOffset = 0x60;
constexpr std::size_t kUShaderOutputBlendingOffset = 0x64;
constexpr std::size_t kUShaderFlagsOffset = 0x68;

constexpr std::size_t kUCombinerCombineOperationOffset = 0x44;
constexpr std::size_t kUCombinerAlphaOperationOffset = 0x45;
constexpr std::size_t kUCombinerMaterial1Offset = 0x48;
constexpr std::size_t kUCombinerMaterial2Offset = 0x4c;
constexpr std::size_t kUCombinerMaskOffset = 0x50;
constexpr std::size_t kUCombinerFlagsOffset = 0x54;

constexpr BYTE kTexCoordSourceWorldCoords = 8;
constexpr BYTE kTexCoordSourceProjectorCoords = 12;
constexpr BYTE kTexCoordSourceNoChange = 13;

constexpr std::size_t kUTerrainMaterialLayersOffset = 0x44;
constexpr std::size_t kTerrainLayerStride = 0x48;
constexpr std::size_t kTerrainLayerTextureOffset = 0x00;
constexpr std::size_t kTerrainLayerAlphaWeightOffset = 0x04;
constexpr std::size_t kTerrainLayerTextureMatrixOffset = 0x08;
constexpr std::size_t kUTerrainMaterialRenderMethodOffset = 0x50;
constexpr std::size_t kUTerrainMaterialFlagsOffset = 0x54;

constexpr std::size_t kUParticleMaterialBlendingOffset = 0x44;
// Order verified against Engine.dll USpriteEmitter::RenderParticles (0x104f130d..0x104f138d).
constexpr std::size_t kUParticleMaterialBlendFramesOffset = 0x48;
constexpr std::size_t kUParticleMaterialRenderTwoSidedOffset = 0x4c;
constexpr std::size_t kUParticleMaterialUseTFactorOffset = 0x50;
constexpr std::size_t kUParticleMaterialBitmapMaterialOffset = 0x54;
constexpr std::size_t kUParticleMaterialAlphaTestOffset = 0x58;
constexpr std::size_t kUParticleMaterialAlphaRefOffset = 0x5c;
constexpr std::size_t kUParticleMaterialZTestOffset = 0x60;
constexpr std::size_t kUParticleMaterialZWriteOffset = 0x64;

constexpr std::size_t kUProjectorMaterialGradientOffset = 0x44;
constexpr std::size_t kUProjectorMaterialProjectedOffset = 0x48;
constexpr std::size_t kUProjectorMaterialBaseMaterialOffset = 0x4c;
constexpr std::size_t kUProjectorMaterialMaterialBlendingOffset = 0x50;
constexpr std::size_t kUProjectorMaterialFrameBufferBlendingOffset = 0x51;
constexpr std::size_t kUProjectorMaterialMatrixOffset = 0x54;
constexpr std::size_t kUProjectorMaterialGradientMatrixOffset = 0x94;
// Flag names: see ue2_abi_3374_linux.h.
constexpr DWORD kProjectorFlagProjected = 0x01;
constexpr DWORD kProjectorFlagGradient = 0x04;
constexpr DWORD kProjectorFlagOnAlpha = 0x08;
constexpr DWORD kProjectorFlagOnBackfaces = 0x10;
constexpr DWORD kProjectorFlagStatic = 0x20;
constexpr DWORD kProjectorFlagTwoSided = 0x40;
constexpr std::size_t kUProjectorMaterialFlagsOffset = 0xd4;

// --- Runtime imports ---------------------------------------------------------
namespace urgl_win32 {

struct Imports {
    // Core.dll
    void* uclassConstructor = nullptr;
    UClass*(__cdecl* objectStaticClass)() = nullptr;
    const TCHAR*(__cdecl* staticConfigName)() = nullptr;
    FOutputDevice** log = nullptr;
    void(__cdecl* logf)(FOutputDevice*, const TCHAR*, ...) = nullptr;
    INT* isOpenGL = nullptr;
    INT* isPixomatic = nullptr; // optional
    FArray* names = nullptr;    // TArray<FNameEntry*> FName::Names
    // Engine.dll
    UClass*(__cdecl* renderDeviceStaticClass)() = nullptr;
    void* renderDeviceConstructor = nullptr;
    void** renderDeviceVTable = nullptr;
    void** renderDeviceExecVTable = nullptr;
    UClass* modifier = nullptr;
    UClass* texModifier = nullptr;
    UClass* finalBlend = nullptr;
    UClass* colorModifier = nullptr;
    UClass* opacityModifier = nullptr;
    UClass* shader = nullptr;
    UClass* combiner = nullptr;
    UClass* bitmapMaterial = nullptr;
    UClass* texture = nullptr;
    UClass* cubemap = nullptr;
    UClass* constantMaterial = nullptr;
    UClass* vertexColor = nullptr;
    UClass* terrainMaterial = nullptr;
    UClass* particleMaterial = nullptr;
    UClass* projectorMaterial = nullptr;
};

inline Imports gImports;

} // namespace urgl_win32

// Names the shared material translator uses for the Linux data symbols.
#define UModifierClass (*urgl_win32::gImports.modifier)
#define UTexModifierClass (*urgl_win32::gImports.texModifier)
#define UFinalBlendClass (*urgl_win32::gImports.finalBlend)
#define UColorModifierClass (*urgl_win32::gImports.colorModifier)
#define UOpacityModifierClass (*urgl_win32::gImports.opacityModifier)
#define UShaderClass (*urgl_win32::gImports.shader)
#define UCombinerClass (*urgl_win32::gImports.combiner)
#define UBitmapMaterialClass (*urgl_win32::gImports.bitmapMaterial)
#define UTextureClass (*urgl_win32::gImports.texture)
#define UCubemapClass (*urgl_win32::gImports.cubemap)
#define UConstantMaterialClass (*urgl_win32::gImports.constantMaterial)
#define UVertexColorClass (*urgl_win32::gImports.vertexColor)
#define UTerrainMaterialClass (*urgl_win32::gImports.terrainMaterial)
#define UParticleMaterialClass (*urgl_win32::gImports.particleMaterial)
#define UProjectorMaterialClass (*urgl_win32::gImports.projectorMaterial)
#define FNameNames (*urgl_win32::gImports.names)

template <typename T>
inline T ReadOffset(const void* base, std::size_t offset) {
    T value{};
    if (base) std::memcpy(&value, static_cast<const BYTE*>(base) + offset, sizeof(T));
    return value;
}

// The constraint also lets this win over a test's own unconstrained WriteOffset found by ADL.
template <typename T>
    requires std::is_trivially_copyable_v<T>
inline void WriteOffset(void* base, std::size_t offset, const T& value) {
    if (base) std::memcpy(static_cast<BYTE*>(base) + offset, &value, sizeof(T));
}

inline void* VTableSlot(const void* obj, std::size_t slot) {
    return (*reinterpret_cast<void* const* const*>(obj))[slot];
}

inline DWORD MaterialTypeOf(const UMaterial* mat) {
    return mat ? ReadOffset<DWORD>(mat, kUMaterialTypeOffset) : 0u;
}

inline UClass* ObjectClassOf(const void* obj) {
    return obj ? ReadOffset<UClass*>(obj, kUObjectClassOffset) : nullptr;
}

inline UClass* SuperClassOf(const UClass* cls) {
    return cls ? ReadOffset<UClass*>(cls, kUClassSuperClassOffset) : nullptr;
}

inline BYTE LightEffectOf(const FDynamicLight* light) {
    if (!light || !light->Actor) return 0;
    return ReadOffset<BYTE>(light->Actor, kActorLightEffectOffset);
}

inline FLOAT ViewportTimeSeconds(const UViewport* vp) {
    if (!vp) return 0.0f;
    void* actor = ReadOffset<void*>(vp, kViewportActorOffset);
    if (!actor) return 0.0f;
    void* level = ReadOffset<void*>(actor, kActorLevelOffset);
    if (!level) return 0.0f;
    return ReadOffset<FLOAT>(level, kLevelTimeSecondsOffset);
}

// Stock v3369 has no IsValidMip vtable slot; validate against UTexture::Mips count when available.
inline bool TextureMipValid(FTexture* tex, INT mip) {
    if (!tex || mip < 0 || mip >= tex->GetNumMips()) return false;
    if (const UTexture* utex = tex->GetUTexture()) {
        const auto mips = ReadOffset<FArray>(utex, kUTextureMipsOffset);
        if (mips.ArrayNum > 0 && mip >= mips.ArrayNum) return false;
    }
    return true;
}

inline void MaterialPreSet(UMaterial* mat, FLOAT timeSeconds) {
    if (!mat) return;
    using Fn = void(__thiscall*)(UMaterial*, FLOAT);
    reinterpret_cast<Fn>(VTableSlot(mat, kUMaterialPreSetMaterialSlot))(mat, timeSeconds);
}

inline UMaterial* MaterialCheckFallback(UMaterial* mat) {
    if (!mat) return nullptr;
    using Fn = UMaterial*(__thiscall*)(UMaterial*);
    return reinterpret_cast<Fn>(VTableSlot(mat, kUMaterialCheckFallbackSlot))(mat);
}

inline FBaseTexture* BitmapGetRenderInterface(UMaterial* bitmap) {
    if (!bitmap) return nullptr;
    using Fn = FBaseTexture*(__thiscall*)(UMaterial*);
    return reinterpret_cast<Fn>(VTableSlot(bitmap, kUBitmapGetRenderInterfaceSlot))(bitmap);
}

inline UMaterial* BitmapGet(UMaterial* bitmap, double time, UViewport* vp) {
    if (!bitmap) return nullptr;
    using Fn = UMaterial*(__thiscall*)(UMaterial*, double, UViewport*);
    return reinterpret_cast<Fn>(VTableSlot(bitmap, kUBitmapGetSlot))(bitmap, time, vp);
}

inline FColor ConstantMaterialGetColor(UMaterial* mat, FLOAT timeSeconds) {
    FColor out{255, 255, 255, 255};
    if (!mat) return out;
    // FColor is returned through a hidden pointer (callee pops 8 bytes).
    using Fn = FColor*(__thiscall*)(UMaterial*, FColor*, FLOAT);
    reinterpret_cast<Fn>(VTableSlot(mat, kUConstantMaterialGetColorSlot))(mat, &out, timeSeconds);
    return out;
}

inline FMatrix* TexModifierGetMatrix(UMaterial* mat, FLOAT timeSeconds) {
    if (!mat) return nullptr;
    using Fn = FMatrix*(__thiscall*)(UMaterial*, FLOAT);
    return reinterpret_cast<Fn>(VTableSlot(mat, kUTexModifierGetMatrixSlot))(mat, timeSeconds);
}

// 31 slots. No SetFillMode, IsLightmapping or ResolveRenderTarget.
struct FRenderInterface {
    virtual void PushState() = 0; // [0]
    virtual void PopState() = 0;
    virtual UBOOL SetRenderTarget(FRenderTarget* RenderTarget) = 0;
    virtual void SetViewport(INT X, INT Y, INT Width, INT Height) = 0;
    virtual void Clear(UBOOL UseColor, FColor Color, UBOOL UseDepth, FLOAT Depth,
                       UBOOL UseStencil, DWORD Stencil) = 0;
    virtual void PushHit(const BYTE* Data, INT Count) = 0;
    virtual void PopHit(INT Count, UBOOL Force) = 0;
    virtual void SetCullMode(ECullMode CullMode) = 0;
    virtual void SetAmbientLight(FColor Color) = 0;
    // LitSphere is by value: OpenGLDrv.dll returns with "ret 0x24".
    virtual void EnableLighting(UBOOL UseDynamic, UBOOL UseStatic, UBOOL Modulate2X,
                                FBaseTexture* LightmapTexture, UBOOL LightingOnly,
                                FSphere LitSphere) = 0;
    virtual void SetLight(INT LightIndex, FDynamicLight* Light, FLOAT Scale) = 0; // [10]
    virtual void SetNPatchTesselation(FLOAT Tesselation) = 0;
    virtual void SetDistanceFog(UBOOL Enable, FLOAT FogStart, FLOAT FogEnd, FColor Color) = 0;
    virtual void SetGlobalColor(FColor Color) = 0;
    virtual void SetTransform(ETransformType Type, const FMatrix& Matrix) = 0;
    virtual void SetMaterial(UMaterial* Material, FString* ErrorString,
                             UMaterial** ErrorMaterial, INT* NumPasses) = 0; // [15]
    virtual void SetStencilOp(ECompareFunction Test, DWORD Ref, DWORD Mask, EStencilOp FailOp,
                              EStencilOp ZFailOp, EStencilOp PassOp, DWORD WriteMask) = 0;
    virtual void SetPrecacheMode(EPrecacheMode PrecacheMode) = 0;
    virtual void SetZBias(INT ZBias) = 0;
    virtual INT SetVertexStreams(EVertexShader Shader, FVertexStream** Streams,
                                 INT NumStreams) = 0;
    virtual INT SetDynamicStream(EVertexShader Shader, FVertexStream* Stream) = 0; // [20]
    virtual INT SetIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex) = 0;
    virtual INT SetDynamicIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex) = 0;
    virtual void DrawPrimitive(EPrimitiveType PrimitiveType, INT FirstIndex, INT NumPrimitives,
                               INT MinIndex, INT MaxIndex) = 0;
    virtual void PixoSetHint(DWORD Hint) = 0;
    virtual void PixoResetHint(DWORD Hint) = 0; // [25]
    virtual FRenderTarget* PixoCreateTexture(FRenderTarget* Target, UBOOL Flag) = 0;
    virtual INT LockDynBuffer(BYTE** OutBuffer, INT NumVerts, INT ComponentSize,
                              DWORD ComponentFlags) = 0;
    virtual INT UnlockDynBuffer() = 0;
    virtual void DrawDynQuads(INT NumPrimitives) = 0;
    virtual void DrawQuads(INT FirstVertex, INT NumPrimitives) = 0; // [30]
};

static_assert(sizeof(void*) == 4, "the v3369 adapter is 32-bit only");
static_assert(sizeof(TCHAR) == 2);
static_assert(sizeof(UObject) == 0x2c);
static_assert(sizeof(URenderDevice) == 0xbc);
static_assert(offsetof(URenderDevice, ExecVTable) == 0x2c);
static_assert(kUClassStorage >= kUClassSize);
static_assert(sizeof(FRenderCaps) == 16);
static_assert(sizeof(FColor) == 4);
static_assert(sizeof(FMatrix) == 64);
static_assert(sizeof(FSphere) == 16);
static_assert(sizeof(FGuid) == 16);
static_assert(sizeof(FArray) == 12);
static_assert(sizeof(FVertexComponent) == 8);
static_assert(offsetof(FDynamicLight, ColorR) == 0x08);
static_assert(offsetof(FDynamicLight, ColorB) == 0x10);
static_assert(offsetof(FDynamicLight, Position) == 0x18);
static_assert(offsetof(FDynamicLight, Direction) == 0x24);
static_assert(offsetof(FDynamicLight, Radius) == 0x30);
static_assert(offsetof(FDynamicLight, Alpha) == 0x40);
