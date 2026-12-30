// OldUnreal UT2004 v3374, Linux x86_64 (Itanium C++ ABI). See docs/ARCHITECTURE.md.
//
// Only what UrGLDrv touches is modelled. Engine objects are opaque storage of the
// right size; engine vtables are never re-declared from C++ virtuals (UObject's
// slot order is taken from Engine.so's URenderDevice vtable at runtime).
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
using QWORD = unsigned long; // mangles as 'm' on LP64, matching FlushResource(m)
using UBOOL = std::int32_t;
using FLOAT = float;
using TCHAR = wchar_t; // 4 bytes on Linux; symbols mangle as PKw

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

// Only the non-virtual Logf symbol from Core.so is used.
struct FOutputDevice {
    void Logf(const TCHAR* Fmt, ...);
};

struct FArchive;
struct FFrame;
struct FScriptDelegate;
struct ALevelInfo;
struct UFunction;
struct UProperty;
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

enum ECullMode : INT {
    CM_CW = 0,
    CM_CCW = 1,
    CM_None = 2,
};

enum ETransformType : INT {
    TT_LocalToWorld = 0,
    TT_WorldToCamera = 1,
    TT_CameraToScreen = 2,
};

enum ECompareFunction : INT {
    CF_Never = 1,
    CF_Less = 2,
    CF_Equal = 3,
    CF_LessEqual = 4,
    CF_Greater = 5,
    CF_NotEqual = 6,
    CF_GreaterEqual = 7,
    CF_Always = 8,
};

enum EStencilOp : INT {
    SO_Keep = 1,
    SO_Zero = 2,
    SO_Replace = 3,
    SO_IncrementSat = 4,
    SO_DecrementSat = 5,
    SO_Invert = 6,
    SO_Increment = 7,
    SO_Decrement = 8,
};

enum EPrimitiveType : INT {
    PT_TriangleList = 0,
    PT_TriangleStrip = 1,
    PT_TriangleFan = 2,
    PT_PointList = 3,
    PT_LineList = 4,
};

// Verified against OpenGLDrv.so CommitStreams .rodata size table [16, 12, 8, 4, 4]
// and FOpenGLDynVertStream::GetComponents.
enum EVertexComponentType : INT {
    CT_Float4 = 0, // 16 bytes
    CT_Float3 = 1, // 12 bytes
    CT_Float2 = 2, // 8 bytes
    CT_Float1 = 3, // 4 bytes
    CT_Color = 4,  // 4 bytes BGRA
};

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
    TEXF_P8 = 0,
    TEXF_RGBA7 = 1,
    TEXF_RGB16 = 2,
    TEXF_DXT1 = 3,
    TEXF_RGB8 = 4,
    TEXF_RGBA8 = 5,
    TEXF_NODATA = 6,
    TEXF_DXT3 = 7,
    TEXF_DXT5 = 8,
    TEXF_L8 = 9,
    TEXF_G16 = 10,
    TEXF_RRRGGGBBB = 11,
};

enum ETexClampMode : INT {
    TC_Wrap = 0,
    TC_Clamp = 1,
};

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

// Verified LockDynBuffer componentFlags bits (FOpenGLDynVertStream::GetComponents).
enum EDynBufferComponent : DWORD {
    DBC_Position = 0x01,  // CT_Float3, FVF_Position
    DBC_Normal = 0x02,    // CT_Float3, FVF_Normal
    DBC_Diffuse = 0x04,   // CT_Color,  FVF_Diffuse
    DBC_Specular = 0x08,  // CT_Color,  FVF_Specular
    DBC_TexCoord0 = 0x10, // CT_Float2, FVF_TexCoord0
    DBC_TexCoord1 = 0x20, // CT_Float2, FVF_TexCoord1
};

enum ELightEffect : BYTE {
    LE_StaticSpot = 8,             // 0x08
    LE_Spotlight = 12,             // 0x0c
    LE_Negative = 19,              // 0x13
    LE_Sunlight = 20,              // 0x14
    LE_QuadraticNonIncidence = 21, // 0x15
};

enum EPrecacheMode : INT {};
enum EVertexShader : INT {};
enum EHardwareEmulationMode : INT {};
enum ENativeConstructor { EC_NativeConstructor };

struct FVertexComponent {
    INT Type;     // EVertexComponentType
    INT Function; // EVertexComponentFunction
};

// Verified Engine.so / OpenGLDrv.so resource interfaces: NO virtual destructors.
struct FRenderResource {
    virtual QWORD GetCacheId() = 0;   // [0] +0x00
    virtual INT GetRevision() = 0;    // [1] +0x08
};

struct FVertexStream : FRenderResource {
    virtual INT GetStride() = 0;                                   // [2] +0x10
    virtual INT GetSize() = 0;                                     // [3] +0x18
    virtual UBOOL HintDynamic() = 0;                               // [4] +0x20
    virtual UBOOL UseNPatches() = 0;                               // [5] +0x28
    virtual INT GetComponents(FVertexComponent* OutComponents) = 0; // [6] +0x30
    virtual void GetStreamData(void* Dest) = 0;                    // [7] +0x38
    virtual void GetRawStreamData(void** Dest, INT FirstVertex) = 0; // [8] +0x40
};

struct FIndexBuffer : FRenderResource {
    virtual INT GetSize() = 0;          // [2] +0x10
    virtual void GetContents(void*) = 0; // [3] +0x18
    virtual INT GetIndexSize() = 0;     // [4] +0x20 (2 = uint16, 4 = uint32)
};

struct FBaseTexture : FRenderResource {
    virtual FBaseTexture* GetBaseTextureInterface() = 0;           // [2] +0x10
    virtual FCubemap* GetCubemapInterface() = 0;                   // [3] +0x18
    virtual FTexture* GetTextureInterface() = 0;                   // [4] +0x20
    virtual FCompositeTexture* GetCompositeTextureInterface() = 0; // [5] +0x28
    virtual FRenderTarget* GetRenderTargetInterface() = 0;         // [6] +0x30
    virtual INT GetWidth() = 0;                                    // [7] +0x38
    virtual INT GetHeight() = 0;                                   // [8] +0x40
    virtual INT GetFirstMip() = 0;                                 // [9] +0x48
    virtual INT GetNumMips() = 0;                                  // [10] +0x50
    virtual ETextureFormat GetFormat() = 0;                        // [11] +0x58
    virtual ETexClampMode GetUClamp() = 0;                         // [12] +0x60
    virtual ETexClampMode GetVClamp() = 0;                         // [13] +0x68
};

struct FTexture : FBaseTexture {
    virtual void* GetRawTextureData(INT MipIndex) = 0; // [14] +0x70
    virtual void GetTextureData(INT MipIndex, void* Dest, INT DestStride,
                                ETextureFormat DestFormat, UBOOL ColoredMips) = 0; // [15] +0x78
    virtual void UnloadRawTextureData(INT MipIndex) = 0; // [16] +0x80
    virtual UTexture* GetUTexture() = 0;                 // [17] +0x88
    virtual UBOOL IsValidMip(INT MipIndex) = 0;          // [18] +0x90
};

struct FCompositeTexture : FBaseTexture {
    virtual INT GetNumChildren() = 0; // [14]
    virtual FTexture* GetChild(INT index, INT* x, INT* y) = 0; // [15]
};

struct FCubemap : FBaseTexture {
    virtual FTexture* GetFace(INT FaceIndex) = 0; // [14] +0x70
};

struct FRenderTarget : FBaseTexture {};

struct FDynamicLight {
    void* Actor;       // +0x00 (if non-null, *(BYTE*)(Actor + 0x51) is LightEffect)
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

constexpr std::size_t kUObjectSize = 0x50;
constexpr std::size_t kRenderDeviceSize = 0xe8;

// URenderDevice capability flags verified against OpenGLDrv.so Init/SetRes and
// Engine.so UShadowBitmapMaterial::Get (+0x80 enables dynamic shadow render targets).
constexpr std::size_t kRenderDeviceHighDetailActorsOffset = 0x64;       // UBOOL, config
constexpr std::size_t kRenderDeviceSuperHighDetailActorsOffset = 0x68;  // UBOOL, config
constexpr std::size_t kRenderDeviceDetailTexturesOffset = 0x70;         // UBOOL, config
constexpr std::size_t kRenderDevicePrecacheOnFlipOffset = 0x74;         // UBOOL, consumed by UGameEngine::Draw
constexpr std::size_t kRenderDeviceSupportsCubemapsOffset = 0x78;       // UBOOL
constexpr std::size_t kRenderDeviceSupportsZTrickOffset = 0x7c;         // UBOOL
constexpr std::size_t kRenderDeviceSupportsRenderTargetsOffset = 0x80;  // UBOOL
constexpr std::size_t kRenderDeviceSupportsAuxRenderTargetsOffset = 0x84; // UBOOL
constexpr std::size_t kRenderDeviceSupportsNpotOffset = 0x88;           // UBOOL (v3374 only)

struct UClass;

struct UObject {
    alignas(8) BYTE Opaque[kUObjectSize];
    static UClass PrivateStaticClass;
};

// Core.so owns the real layout; the storage here is deliberately oversized and
// checked against the real sizeof(UClass) before construction.
constexpr std::size_t kUClassStorage = 4096;
struct UClass {
    UClass(ENativeConstructor, DWORD InSize, DWORD InClassFlags, UClass* InBaseClass,
           UClass* InWithinClass, FGuid InGuid, const TCHAR* InNameStr,
           const TCHAR* InPackageName, const TCHAR* InClassConfigName, DWORD InFlags,
           void (*InClassConstructor)(void*), void (UObject::*InClassStaticConstructor)());
    alignas(16) BYTE Opaque[kUClassStorage];
};

struct FExec {
    void* VTable;
};

struct USubsystem : UObject {
    FExec ExecBase; // secondary base at +0x50
};

struct URenderDevice : USubsystem {
    BYTE RenderDeviceFields[kRenderDeviceSize - kUObjectSize - sizeof(FExec)];
    static UClass PrivateStaticClass;
};

// Raw vtable indices in Engine.so's _ZTV13URenderDevice (47 entries, 376 bytes):
// [0] offset-to-top, [1] RTTI, [2..28] UObject/USubsystem, [29..43] URenderDevice,
// [44] FExec offset-to-top (-0x50), [45] FExec RTTI, [46] FExec::Exec thunk.
enum ERenderDeviceSlot {
    SLOT_Init = 29,
    SLOT_SetRes = 30,
    SLOT_Exit = 31,
    SLOT_Flush = 32,
    SLOT_FlushResource = 33,
    SLOT_ResourceCached = 34,
    SLOT_UpdateGamma = 35,
    SLOT_RestoreGamma = 36,
    SLOT_Exec = 37,
    SLOT_Lock = 38,
    SLOT_Unlock = 39,
    SLOT_Present = 40,
    SLOT_ReadPixels = 41,
    SLOT_SetEmulationMode = 42,
    SLOT_GetRenderCaps = 43,
    SLOT_Count = 44,
};

constexpr int kVtPrimary = 2;
constexpr int kVtExecOffsetToTop = SLOT_Count;          // [44]
constexpr int kVtExecAddressPoint = SLOT_Count + 2;     // [46]
constexpr int kVtEntries = SLOT_Count + 3;              // 47 entries (376 bytes)

// UViewport is only reached through these offsets.
constexpr std::size_t kViewportActorOffset = 0x60;
constexpr std::size_t kViewportSizeXOffset = 0xec;
constexpr std::size_t kViewportSizeYOffset = 0xf0;
constexpr std::size_t kViewportResizeSlot = 0x110 / sizeof(void*);
constexpr std::size_t kViewportGetWindowSlot = 0x140 / sizeof(void*);
constexpr std::size_t kActorLightEffectOffset = 0x51;
constexpr std::size_t kActorLightConeOffset = 0x5e;
constexpr std::size_t kActorLevelOffset = 0xe8;
constexpr std::size_t kLevelTimeSecondsOffset = 0x564;

// UViewport is WITHIN(UClient), so its UObject::Outer is the UClient holding the video settings.
constexpr std::size_t kUObjectOuterOffset = 0x38;
// Verified by objdump of Core.so _ZNK7UObject11GetFullNameEPw.
constexpr std::size_t kUObjectNameOffset = 0x44;    // INT index into FName::Names
constexpr std::size_t kFNameEntryNameOffset = 0x10; // TCHAR[] inside FNameEntry
constexpr std::size_t kUClientBrightnessOffset = 0xc4; // FLOAT
constexpr std::size_t kUClientContrastOffset = 0xc8;   // FLOAT
constexpr std::size_t kUClientGammaOffset = 0xcc;      // FLOAT

constexpr std::size_t kUTextureDetailOffset = 0x90;      // UMaterial*
constexpr std::size_t kUTextureDetailScaleOffset = 0x98; // FLOAT
// Verified against Engine.so UTexture::IsTransparent/RequiresSorting and OpenGLDrv.so 0x2e383.
constexpr std::size_t kUTextureFlagsOffset = 0xc8; // bit 0 bMasked, 1 bAlphaTexture, 2 bTwoSided
constexpr std::size_t kUTextureMipsOffset = 0x100;
constexpr std::size_t kMipmapStride = 0x40;
constexpr std::size_t kMipmapDataOffset = 0x30; // FArray in the lazy byte array

// UObject / UClass / UMaterial verified v3374 Linux x86_64 RTTI & field offsets.
constexpr std::size_t kUObjectClassOffset = 0x48;
constexpr std::size_t kUClassSuperClassOffset = 0x50;
constexpr std::size_t kUMaterialFallbackMaterialOffset = 0x50; // UMaterial*
constexpr std::size_t kUMaterialTypeOffset = 0x68;

constexpr std::size_t kUMaterialPreSetMaterialSlot = 0xe8 / sizeof(void*);      // [29]
constexpr std::size_t kUMaterialCheckFallbackSlot = 0x120 / sizeof(void*);      // [36]
constexpr std::size_t kUBitmapGetRenderInterfaceSlot = 0x130 / sizeof(void*);   // [38]
constexpr std::size_t kUBitmapGetSlot = 0x138 / sizeof(void*);                  // [39]
constexpr std::size_t kUConstantMaterialGetColorSlot = 0x130 / sizeof(void*);   // [38]
constexpr std::size_t kUTexModifierGetMatrixSlot = 0x130 / sizeof(void*);       // [38]

constexpr std::size_t kUModifierMaterialOffset = 0x70;

constexpr std::size_t kUTexModifierTexCoordSourceOffset = 0x78;
constexpr std::size_t kUTexModifierTexCoordCountOffset = 0x79;
constexpr std::size_t kUTexModifierFlagsOffset = 0x7c; // bit 0: TexCoordProjected

constexpr std::size_t kUFinalBlendFrameBufferBlendingOffset = 0x78;
constexpr std::size_t kUFinalBlendFlagsOffset = 0x7c; // bits 0..3: ZWrite/ZTest/AlphaTest/TwoSided
constexpr std::size_t kUFinalBlendAlphaRefOffset = 0x80;

constexpr std::size_t kUColorModifierColorOffset = 0x78;
constexpr std::size_t kUColorModifierFlagsOffset = 0x7c; // bit 0: RenderTwoSided, bit 1: AlphaBlend

constexpr std::size_t kUOpacityModifierOpacityOffset = 0x78;
constexpr std::size_t kUOpacityModifierFlagsOffset = 0x80; // bit 0: bOverrideTexModifier

constexpr std::size_t kUShaderDiffuseOffset = 0x70;
constexpr std::size_t kUShaderOpacityOffset = 0x78;
constexpr std::size_t kUShaderSpecularOffset = 0x80;
constexpr std::size_t kUShaderSpecularityMaskOffset = 0x88;
constexpr std::size_t kUShaderSelfIlluminationOffset = 0x90;
constexpr std::size_t kUShaderSelfIlluminationMaskOffset = 0x98;
constexpr std::size_t kUShaderDetailOffset = 0xa0;
constexpr std::size_t kUShaderDetailScaleOffset = 0xa8;
constexpr std::size_t kUShaderOutputBlendingOffset = 0xac;
// bits 0..5: TwoSided, Wireframe, ModulateStaticLighting2X,
// PerformLightingOnSpecularPass, ModulateSpecular2X, TreatAsTwoSided
constexpr std::size_t kUShaderFlagsOffset = 0xb0;

constexpr std::size_t kUCombinerCombineOperationOffset = 0x70;
constexpr std::size_t kUCombinerAlphaOperationOffset = 0x71;
constexpr std::size_t kUCombinerMaterial1Offset = 0x78;
constexpr std::size_t kUCombinerMaterial2Offset = 0x80;
constexpr std::size_t kUCombinerMaskOffset = 0x88;
constexpr std::size_t kUCombinerFlagsOffset = 0x90; // bits 0..2: InvertMask, Modulate2X, Modulate4X

// ETexCoordSource values verified against OpenGLDrv.so CheckMaterial (cmp $0xd, %al).
constexpr BYTE kTexCoordSourceWorldCoords = 8;
constexpr BYTE kTexCoordSourceProjectorCoords = 12;
constexpr BYTE kTexCoordSourceNoChange = 13;

// UTerrainMaterial verified against OpenGLDrv.so SetTerrainMaterial.
constexpr std::size_t kUTerrainMaterialLayersOffset = 0x70; // FArray of FTerrainMaterialLayer
constexpr std::size_t kTerrainLayerStride = 0x50;
constexpr std::size_t kTerrainLayerTextureOffset = 0x00;
constexpr std::size_t kTerrainLayerAlphaWeightOffset = 0x08;
constexpr std::size_t kTerrainLayerTextureMatrixOffset = 0x10;
constexpr std::size_t kUTerrainMaterialRenderMethodOffset = 0x80; // 1=RM_CombinedWeightMap, 2=RM_AlphaMap
constexpr std::size_t kUTerrainMaterialFlagsOffset = 0x84;        // bit 0: FirstPass

// UParticleMaterial verified against OpenGLDrv.so SetParticleMaterial.
constexpr std::size_t kUParticleMaterialBlendingOffset = 0x70;       // INT EParticleDrawStyle (0..6)
constexpr std::size_t kUParticleMaterialBlendFramesOffset = 0x74;    // UBOOL BlendBetweenSubdivisions
constexpr std::size_t kUParticleMaterialRenderTwoSidedOffset = 0x78; // UBOOL
constexpr std::size_t kUParticleMaterialUseTFactorOffset = 0x7c;     // UBOOL
constexpr std::size_t kUParticleMaterialBitmapMaterialOffset = 0x80; // UBitmapMaterial*
constexpr std::size_t kUParticleMaterialAlphaTestOffset = 0x88;      // UBOOL
constexpr std::size_t kUParticleMaterialAlphaRefOffset = 0x8c;       // BYTE
constexpr std::size_t kUParticleMaterialZTestOffset = 0x90;          // UBOOL
constexpr std::size_t kUParticleMaterialZWriteOffset = 0x94;         // UBOOL

// UProjectorMaterial verified against OpenGLDrv.so SetProjectorMaterial:
// +0x70 Gradient, +0x78 Projected, +0x80 BaseMaterial, +0x88 MaterialBlending,
// +0x89 FrameBufferBlending, +0x8c Matrix (unaligned FMatrix), +0xcc GradientMatrix, +0x10c Flags.
constexpr std::size_t kUProjectorMaterialGradientOffset = 0x70;
constexpr std::size_t kUProjectorMaterialProjectedOffset = 0x78;
constexpr std::size_t kUProjectorMaterialBaseMaterialOffset = 0x80;
constexpr std::size_t kUProjectorMaterialMaterialBlendingOffset = 0x88;
constexpr std::size_t kUProjectorMaterialFrameBufferBlendingOffset = 0x89;
constexpr std::size_t kUProjectorMaterialMatrixOffset = 0x8c;
constexpr std::size_t kUProjectorMaterialGradientMatrixOffset = 0xcc;
// UProjectorMaterial flags. Bits 1 to 4 are the Projector properties of the same name; the names of
// the others describe what the engine sets them for.
constexpr DWORD kProjectorFlagProjected = 0x01;     // FOV != 0: divide the coordinates by q
constexpr DWORD kProjectorFlagGradient = 0x04;      // bGradient
constexpr DWORD kProjectorFlagOnAlpha = 0x08;       // bProjectOnAlpha: use the surface's mask
constexpr DWORD kProjectorFlagOnBackfaces = 0x10;   // bProjectOnBackfaces: no fade by facing
constexpr DWORD kProjectorFlagStatic = 0x20;        // batch with ready-made UVs and vertex fade
constexpr DWORD kProjectorFlagTwoSided = 0x40;      // the surface is two-sided
constexpr std::size_t kUProjectorMaterialFlagsOffset = 0x10c;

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

inline bool TextureMipValid(FTexture* tex, INT mip) { return tex->IsValidMip(mip) != 0; }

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
    if (!mat) return FColor{255, 255, 255, 255};
    using Fn = FColor (*)(UMaterial*, FLOAT);
    return reinterpret_cast<Fn>(VTableSlot(mat, kUConstantMaterialGetColorSlot))(mat, timeSeconds);
}

inline FMatrix* TexModifierGetMatrix(UMaterial* mat, FLOAT timeSeconds) {
    if (!mat) return nullptr;
    using Fn = FMatrix* (*)(UMaterial*, FLOAT);
    return reinterpret_cast<Fn>(VTableSlot(mat, kUTexModifierGetMatrixSlot))(mat, timeSeconds);
}

// Declaration order is the exact vtable order: NO virtual destructor (raw [2] = PushState).
struct FRenderInterface {
    virtual void PushState() = 0;
    virtual void PopState() = 0;
    virtual UBOOL SetRenderTarget(FRenderTarget* RenderTarget) = 0;
    virtual void SetViewport(INT X, INT Y, INT Width, INT Height) = 0;
    virtual void Clear(UBOOL UseColor, FColor Color, UBOOL UseDepth, FLOAT Depth,
                       UBOOL UseStencil, DWORD Stencil) = 0;
    virtual void PushHit(const BYTE* Data, INT Count) = 0;
    virtual void PopHit(INT Count, UBOOL Force) = 0;
    virtual void SetCullMode(ECullMode CullMode) = 0;
    virtual void SetAmbientLight(FColor Color) = 0;
    // The engine passes LitSphere by value, but its FSphere has a copy constructor, so what arrives
    // is a pointer to a copy. A plain struct by value would be read from the SSE registers.
    virtual void EnableLighting(UBOOL UseDynamic, UBOOL UseStatic, UBOOL Modulate2X,
                                FBaseTexture* LightmapTexture, UBOOL LightingOnly,
                                const FSphere& LitSphere) = 0;
    virtual void SetLight(INT LightIndex, FDynamicLight* Light, FLOAT Scale) = 0;
    virtual void SetNPatchTesselation(FLOAT Tesselation) = 0;
    virtual void SetDistanceFog(UBOOL Enable, FLOAT FogStart, FLOAT FogEnd, FColor Color) = 0;
    virtual void SetGlobalColor(FColor Color) = 0;
    virtual void SetTransform(ETransformType Type, const FMatrix& Matrix) = 0;
    virtual void SetMaterial(UMaterial* Material, FString* ErrorString,
                             UMaterial** ErrorMaterial, INT* NumPasses) = 0;
    virtual void SetStencilOp(ECompareFunction Test, DWORD Ref, DWORD Mask, EStencilOp FailOp,
                              EStencilOp ZFailOp, EStencilOp PassOp, DWORD WriteMask) = 0;
    virtual void SetPrecacheMode(EPrecacheMode PrecacheMode) = 0;
    virtual void SetZBias(INT ZBias) = 0;
    virtual INT SetVertexStreams(EVertexShader Shader, FVertexStream** Streams,
                                 INT NumStreams) = 0;
    virtual INT SetDynamicStream(EVertexShader Shader, FVertexStream* Stream) = 0;
    virtual INT SetIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex) = 0;
    virtual INT SetDynamicIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex) = 0;
    virtual void DrawPrimitive(EPrimitiveType PrimitiveType, INT FirstIndex, INT NumPrimitives,
                               INT MinIndex, INT MaxIndex) = 0;
    virtual void PixoSetHint(DWORD Hint) = 0;
    virtual void PixoResetHint(DWORD Hint) = 0;
    virtual FRenderTarget* PixoCreateTexture(FRenderTarget* Target, UBOOL Flag) = 0;
    virtual INT LockDynBuffer(BYTE** OutBuffer, INT NumVerts, INT ComponentSize,
                              DWORD ComponentFlags) = 0;
    virtual INT UnlockDynBuffer() = 0;
    virtual void DrawDynQuads(INT NumPrimitives) = 0;
    virtual void DrawQuads(INT FirstVertex, INT NumPrimitives) = 0;
    virtual UBOOL IsLightmapping() const = 0;
    virtual void ResolveRenderTarget(FRenderTarget* RenderTarget) = 0;
};

extern FOutputDevice* GLog;
extern UBOOL GIsOpenGL;
extern UBOOL GIsPixomatic;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
static_assert(sizeof(TCHAR) == 4);
static_assert(sizeof(UObject) == 0x50);
static_assert(sizeof(URenderDevice) == 0xe8);
static_assert(offsetof(URenderDevice, ExecBase) == 0x50);
static_assert(sizeof(FRenderCaps) == 16);
static_assert(sizeof(FColor) == 4);
static_assert(sizeof(FMatrix) == 64);
static_assert(sizeof(FGuid) == 16);
static_assert(sizeof(FString) == 16);
static_assert(SLOT_GetRenderCaps * 8 == 0x158);
static_assert(SLOT_Init * 8 == 0xe8);
static_assert(sizeof(FVertexComponent) == 8);
static_assert(offsetof(FVertexComponent, Type) == 0);
static_assert(offsetof(FVertexComponent, Function) == 4);
static_assert(sizeof(FDynamicLight) == 0x48);
static_assert(offsetof(FDynamicLight, Actor) == 0x00);
static_assert(offsetof(FDynamicLight, ColorR) == 0x0c);
static_assert(offsetof(FDynamicLight, ColorG) == 0x10);
static_assert(offsetof(FDynamicLight, ColorB) == 0x14);
static_assert(offsetof(FDynamicLight, Position) == 0x1c);
static_assert(offsetof(FDynamicLight, Direction) == 0x28);
static_assert(offsetof(FDynamicLight, Radius) == 0x34);
static_assert(offsetof(FDynamicLight, Alpha) == 0x44);
static_assert(kUMaterialPreSetMaterialSlot == 29);
static_assert(kUMaterialCheckFallbackSlot == 36);
static_assert(kUBitmapGetRenderInterfaceSlot == 38);
static_assert(kUBitmapGetSlot == 39);
static_assert(kUConstantMaterialGetColorSlot == 38);
static_assert(kUTexModifierGetMatrixSlot == 38);
#pragma GCC diagnostic pop
