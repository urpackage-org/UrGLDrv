// OldUnreal UT2004 v3374, Windows x86-64 (MSVC ABI). See docs/ARCHITECTURE.md.
//
// Only what UrGLDrv touches is modelled. Nothing links against a .lib: every Core.dll and
// Engine.dll export is resolved at runtime into urgl_win64::gImports.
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
    INT TerrainWeightMaps;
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

struct FTexture : FBaseTexture { // 19 slots: v3374 has IsValidMip at [18]
    virtual void* GetRawTextureData(INT MipIndex) = 0; // [14]
    virtual void GetTextureData(INT MipIndex, void* Dest, INT DestStride,
                                ETextureFormat DestFormat, UBOOL ColoredMips) = 0;
    virtual void UnloadRawTextureData(INT MipIndex) = 0;
    virtual UTexture* GetUTexture() = 0;          // [17]
    virtual UBOOL IsValidMip(INT MipIndex) = 0;   // [18]
};

struct FCompositeTexture : FBaseTexture {
    virtual INT GetNumChildren() = 0; // [14]
    virtual FTexture* GetChild(INT index, INT* x, INT* y) = 0; // [15]
};

struct FCubemap : FBaseTexture { // 15 slots
    virtual FTexture* GetFace(INT FaceIndex) = 0; // [14]
};

struct FRenderTarget : FBaseTexture {};

struct FDynamicLight {
    void* Actor;       // +0x00
    BYTE Pad08[4];     // +0x08
    FLOAT ColorR;      // +0x0c
    FLOAT ColorG;      // +0x10
    FLOAT ColorB;      // +0x14
    BYTE Pad18[4];     // +0x18
    FVector Position;  // +0x1c
    FVector Direction; // +0x28
    FLOAT Radius;      // +0x34
    BYTE Pad38[12];    // +0x38
    FLOAT Alpha;       // +0x44
};

constexpr std::size_t kUObjectSize = 0x50; // the FExec vptr of URenderDevice follows
constexpr std::size_t kRenderDeviceSize = 0xe8;
constexpr std::size_t kUClassSize = 0x9c0;
constexpr std::size_t kUClassStorage = 0xa00; // a little slack; Core owns the layout

// URenderDevice capability flags (same 64-bit v3374 layout as Linux).
constexpr std::size_t kRenderDeviceHighDetailActorsOffset = 0x64;       // UBOOL, config
constexpr std::size_t kRenderDeviceSuperHighDetailActorsOffset = 0x68;  // UBOOL, config
constexpr std::size_t kRenderDeviceDetailTexturesOffset = 0x70;         // UBOOL, config
constexpr std::size_t kRenderDevicePrecacheOnFlipOffset = 0x74;         // UBOOL, consumed by UGameEngine::Draw
constexpr std::size_t kRenderDeviceSupportsCubemapsOffset = 0x78;       // UBOOL
constexpr std::size_t kRenderDeviceSupportsZTrickOffset = 0x7c;         // UBOOL
constexpr std::size_t kRenderDeviceSupportsRenderTargetsOffset = 0x80;  // UBOOL
constexpr std::size_t kRenderDeviceSupportsAuxRenderTargetsOffset = 0x84; // UBOOL
constexpr std::size_t kRenderDeviceSupportsNpotOffset = 0x88;           // UBOOL (v3374 only)

struct UObject {
    alignas(8) BYTE Opaque[kUObjectSize];
};

struct UClass {
    alignas(16) BYTE Opaque[kUClassStorage];
};

struct URenderDevice : UObject {
    void* ExecVTable; // FExec secondary vtable at +0x50
    BYTE RenderDeviceFields[kRenderDeviceSize - kUObjectSize - sizeof(void*)];
};

// URenderDevice primary vtable (40 slots [0..39]): [0..24] UObject, [25] Tick, then these.
// Exec lives only in the secondary FExec vtable at +0x50.
enum ERenderDeviceSlot {
    SLOT_Destroy = 7,
    SLOT_Init = 26,
    SLOT_SetRes = 27,
    SLOT_Exit = 28,
    SLOT_Flush = 29,
    SLOT_FlushResource = 30,
    SLOT_ResourceCached = 31,
    SLOT_UpdateGamma = 32,
    SLOT_RestoreGamma = 33,
    SLOT_Lock = 34,
    SLOT_Unlock = 35,
    SLOT_Present = 36,
    SLOT_ReadPixels = 37,
    SLOT_SetEmulationMode = 38,
    SLOT_GetRenderCaps = 39,
    SLOT_Count = 40,
};

// UViewport.
constexpr DWORD kBlitFullscreen = 0x01;
constexpr DWORD kBlitOpenGL = 0x80;
constexpr std::size_t kViewportActorOffset = 0x60;
constexpr std::size_t kViewportSizeXOffset = 0xec;
constexpr std::size_t kViewportSizeYOffset = 0xf0;
constexpr std::size_t kViewportColorBytesOffset = 0x104;
constexpr std::size_t kViewportCurrentTimeOffset = 0x1c0;
constexpr std::size_t kViewportIsFullscreenSlot = 30;
constexpr std::size_t kViewportResizeSlot = 31;
constexpr std::size_t kViewportGetWindowSlot = 37;
constexpr std::size_t kActorLightEffectOffset = 0x51;
constexpr std::size_t kActorLightConeOffset = 0x5e;
constexpr std::size_t kActorLevelOffset = 0xe8;
constexpr std::size_t kLevelTimeSecondsOffset = 0x564;

constexpr std::size_t kUObjectOuterOffset = 0x38;
constexpr std::size_t kUObjectNameOffset = 0x44;
constexpr std::size_t kUObjectClassOffset = 0x48;
constexpr std::size_t kUClassSuperClassOffset = 0x50;
constexpr std::size_t kFNameEntryNameOffset = 0x10;
constexpr std::size_t kUClientBrightnessOffset = 0xc4;
constexpr std::size_t kUClientContrastOffset = 0xc8;
constexpr std::size_t kUClientGammaOffset = 0xcc;

constexpr std::size_t kUTextureDetailOffset = 0x98;
constexpr std::size_t kUTextureDetailScaleOffset = 0xa0;
constexpr std::size_t kUTextureFlagsOffset = 0xd0; // bit 0 bMasked, 1 bAlphaTexture, 2 bTwoSided
constexpr std::size_t kUTextureMipsOffset = 0x108;
constexpr std::size_t kMipmapStride = 0x40;
constexpr std::size_t kMipmapDataOffset = 0x30; // FArray in the lazy byte array

constexpr std::size_t kUMaterialFallbackMaterialOffset = 0x50; // UMaterial*
constexpr std::size_t kUMaterialTypeOffset = 0x68;

constexpr std::size_t kUMaterialPreSetMaterialSlot = 28;
constexpr std::size_t kUMaterialCheckFallbackSlot = 35;
constexpr std::size_t kUBitmapGetRenderInterfaceSlot = 37;
constexpr std::size_t kUBitmapGetSlot = 38;
constexpr std::size_t kUConstantMaterialGetColorSlot = 37;
constexpr std::size_t kUTexModifierGetMatrixSlot = 37;

constexpr std::size_t kUModifierMaterialOffset = 0x70;

constexpr std::size_t kUTexModifierTexCoordSourceOffset = 0x78;
constexpr std::size_t kUTexModifierTexCoordCountOffset = 0x79;
constexpr std::size_t kUTexModifierFlagsOffset = 0x7c;

constexpr std::size_t kUFinalBlendFrameBufferBlendingOffset = 0x78;
constexpr std::size_t kUFinalBlendFlagsOffset = 0x7c;
constexpr std::size_t kUFinalBlendAlphaRefOffset = 0x80;

constexpr std::size_t kUColorModifierColorOffset = 0x78;
constexpr std::size_t kUColorModifierFlagsOffset = 0x7c;

constexpr std::size_t kUOpacityModifierOpacityOffset = 0x78;
constexpr std::size_t kUOpacityModifierFlagsOffset = 0x80;

constexpr std::size_t kUShaderDiffuseOffset = 0x78;
constexpr std::size_t kUShaderOpacityOffset = 0x80;
constexpr std::size_t kUShaderSpecularOffset = 0x88;
constexpr std::size_t kUShaderSpecularityMaskOffset = 0x90;
constexpr std::size_t kUShaderSelfIlluminationOffset = 0x98;
constexpr std::size_t kUShaderSelfIlluminationMaskOffset = 0xa0;
constexpr std::size_t kUShaderDetailOffset = 0xa8;
constexpr std::size_t kUShaderDetailScaleOffset = 0xb0;
constexpr std::size_t kUShaderOutputBlendingOffset = 0xb4;
constexpr std::size_t kUShaderFlagsOffset = 0xb8;

constexpr std::size_t kUCombinerCombineOperationOffset = 0x74;
constexpr std::size_t kUCombinerAlphaOperationOffset = 0x75;
constexpr std::size_t kUCombinerMaterial1Offset = 0x78;
constexpr std::size_t kUCombinerMaterial2Offset = 0x80;
constexpr std::size_t kUCombinerMaskOffset = 0x88;
constexpr std::size_t kUCombinerFlagsOffset = 0x90;

constexpr BYTE kTexCoordSourceWorldCoords = 8;
constexpr BYTE kTexCoordSourceProjectorCoords = 12;
constexpr BYTE kTexCoordSourceNoChange = 13;

constexpr std::size_t kUTerrainMaterialLayersOffset = 0x78;
constexpr std::size_t kTerrainLayerStride = 0x50;
constexpr std::size_t kTerrainLayerTextureOffset = 0x00;
constexpr std::size_t kTerrainLayerAlphaWeightOffset = 0x08;
constexpr std::size_t kTerrainLayerTextureMatrixOffset = 0x10;
constexpr std::size_t kUTerrainMaterialRenderMethodOffset = 0x88;
constexpr std::size_t kUTerrainMaterialFlagsOffset = 0x8c;

constexpr std::size_t kUParticleMaterialBlendingOffset = 0x78;
constexpr std::size_t kUParticleMaterialBlendFramesOffset = 0x7c;
constexpr std::size_t kUParticleMaterialRenderTwoSidedOffset = 0x80;
constexpr std::size_t kUParticleMaterialUseTFactorOffset = 0x84;
constexpr std::size_t kUParticleMaterialBitmapMaterialOffset = 0x88;
constexpr std::size_t kUParticleMaterialAlphaTestOffset = 0x90;
constexpr std::size_t kUParticleMaterialAlphaRefOffset = 0x94;
constexpr std::size_t kUParticleMaterialZTestOffset = 0x98;
constexpr std::size_t kUParticleMaterialZWriteOffset = 0x9c;

constexpr std::size_t kUProjectorMaterialGradientOffset = 0x78;
constexpr std::size_t kUProjectorMaterialProjectedOffset = 0x80;
constexpr std::size_t kUProjectorMaterialBaseMaterialOffset = 0x88;
constexpr std::size_t kUProjectorMaterialMaterialBlendingOffset = 0x90;
constexpr std::size_t kUProjectorMaterialFrameBufferBlendingOffset = 0x91;
constexpr std::size_t kUProjectorMaterialMatrixOffset = 0x94;
constexpr std::size_t kUProjectorMaterialGradientMatrixOffset = 0xd4;
// Flag names: see ue2_abi_3374_linux.h.
constexpr DWORD kProjectorFlagProjected = 0x01;
constexpr DWORD kProjectorFlagGradient = 0x04;
constexpr DWORD kProjectorFlagOnAlpha = 0x08;
constexpr DWORD kProjectorFlagOnBackfaces = 0x10;
constexpr DWORD kProjectorFlagStatic = 0x20;
constexpr DWORD kProjectorFlagTwoSided = 0x40;
constexpr std::size_t kUProjectorMaterialFlagsOffset = 0x114;

// --- Runtime imports ---------------------------------------------------------
namespace urgl_win64 {

struct Imports {
    // Core.dll
    void* uclassConstructor = nullptr;
    UClass* (*objectStaticClass)() = nullptr;
    const TCHAR* (*staticConfigName)() = nullptr;
    FOutputDevice** log = nullptr;
    void (*logf)(FOutputDevice*, const TCHAR*, ...) = nullptr;
    INT* isOpenGL = nullptr;
    INT* isPixomatic = nullptr; // optional
    FArray* names = nullptr;    // TArray<FNameEntry*> FName::Names
    // Engine.dll
    UClass* (*renderDeviceStaticClass)() = nullptr;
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

} // namespace urgl_win64

// Names the shared material translator uses for the Linux data symbols.
#define UModifierClass (*urgl_win64::gImports.modifier)
#define UTexModifierClass (*urgl_win64::gImports.texModifier)
#define UFinalBlendClass (*urgl_win64::gImports.finalBlend)
#define UColorModifierClass (*urgl_win64::gImports.colorModifier)
#define UOpacityModifierClass (*urgl_win64::gImports.opacityModifier)
#define UShaderClass (*urgl_win64::gImports.shader)
#define UCombinerClass (*urgl_win64::gImports.combiner)
#define UBitmapMaterialClass (*urgl_win64::gImports.bitmapMaterial)
#define UTextureClass (*urgl_win64::gImports.texture)
#define UCubemapClass (*urgl_win64::gImports.cubemap)
#define UConstantMaterialClass (*urgl_win64::gImports.constantMaterial)
#define UVertexColorClass (*urgl_win64::gImports.vertexColor)
#define UTerrainMaterialClass (*urgl_win64::gImports.terrainMaterial)
#define UParticleMaterialClass (*urgl_win64::gImports.particleMaterial)
#define UProjectorMaterialClass (*urgl_win64::gImports.projectorMaterial)
#define FNameNames (*urgl_win64::gImports.names)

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

inline bool TextureMipValid(FTexture* tex, INT mip) { return tex && tex->IsValidMip(mip) != 0; }

inline void MaterialPreSet(UMaterial* mat, FLOAT timeSeconds) {
    if (!mat) return;
    using Fn = void (*)(UMaterial*, FLOAT);
    reinterpret_cast<Fn>(VTableSlot(mat, kUMaterialPreSetMaterialSlot))(mat, timeSeconds);
}

inline UMaterial* MaterialCheckFallback(UMaterial* mat) {
    if (!mat) return nullptr;
    using Fn = UMaterial* (*)(UMaterial*);
    return reinterpret_cast<Fn>(VTableSlot(mat, kUMaterialCheckFallbackSlot))(mat);
}

inline FBaseTexture* BitmapGetRenderInterface(UMaterial* bitmap) {
    if (!bitmap) return nullptr;
    using Fn = FBaseTexture* (*)(UMaterial*);
    return reinterpret_cast<Fn>(VTableSlot(bitmap, kUBitmapGetRenderInterfaceSlot))(bitmap);
}

inline UMaterial* BitmapGet(UMaterial* bitmap, double time, UViewport* vp) {
    if (!bitmap) return nullptr;
    using Fn = UMaterial* (*)(UMaterial*, double, UViewport*);
    return reinterpret_cast<Fn>(VTableSlot(bitmap, kUBitmapGetSlot))(bitmap, time, vp);
}

inline FColor ConstantMaterialGetColor(UMaterial* mat, FLOAT timeSeconds) {
    FColor out{255, 255, 255, 255};
    if (!mat) return out;
    // MSVC x64 returns UE2's non-POD FColor via hidden sret (rcx=self, rdx=out, xmm2=time).
    using Fn = FColor* (*)(UMaterial*, FColor*, FLOAT);
    reinterpret_cast<Fn>(VTableSlot(mat, kUConstantMaterialGetColorSlot))(mat, &out, timeSeconds);
    return out;
}

inline FMatrix* TexModifierGetMatrix(UMaterial* mat, FLOAT timeSeconds) {
    if (!mat) return nullptr;
    using Fn = FMatrix* (*)(UMaterial*, FLOAT);
    return reinterpret_cast<Fn>(VTableSlot(mat, kUTexModifierGetMatrixSlot))(mat, timeSeconds);
}

// 32 slots [0..31]: v3374 Win64 has IsLightmapping at [31], no ResolveRenderTarget.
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
    virtual UBOOL IsLightmapping() const = 0;                       // [31]
};

static_assert(sizeof(void*) == 8, "the v3374 Win64 adapter is 64-bit only");
static_assert(sizeof(TCHAR) == 2);
static_assert(sizeof(UObject) == 0x50);
static_assert(sizeof(URenderDevice) == 0xe8);
static_assert(offsetof(URenderDevice, ExecVTable) == 0x50);
static_assert(kUClassStorage >= kUClassSize);
static_assert(sizeof(FRenderCaps) == 16);
static_assert(sizeof(FColor) == 4);
static_assert(sizeof(FMatrix) == 64);
static_assert(sizeof(FSphere) == 16);
static_assert(sizeof(FGuid) == 16);
static_assert(sizeof(FArray) == 16);
static_assert(sizeof(FString) == 16);
static_assert(sizeof(FVertexComponent) == 8);
static_assert(sizeof(FDynamicLight) == 0x48);
static_assert(offsetof(FDynamicLight, Actor) == 0x00);
static_assert(offsetof(FDynamicLight, ColorR) == 0x0c);
static_assert(offsetof(FDynamicLight, ColorG) == 0x10);
static_assert(offsetof(FDynamicLight, ColorB) == 0x14);
static_assert(offsetof(FDynamicLight, Position) == 0x1c);
static_assert(offsetof(FDynamicLight, Direction) == 0x28);
static_assert(offsetof(FDynamicLight, Radius) == 0x34);
static_assert(offsetof(FDynamicLight, Alpha) == 0x44);
