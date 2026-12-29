// OldUnreal UT99 v469f, Windows x64 and x86 (MSVC ABI).
//
// Only what UrGLDrv touches is modelled. Engine objects are opaque storage of the
// right size; engine vtables are never re-declared from C++ virtuals (UObject's
// slot order is taken from Engine.dll's URenderDeviceOldUnreal469 vtable at runtime).
//
// Every struct size and field offset below was verified directly against MSVC x64
// (16-byte vector/object alignment) and MSVC x86 (4-byte packing).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

using BYTE = std::uint8_t;
using SBYTE = std::int8_t;
using WORD = std::uint16_t;
using SWORD = std::int16_t;
using INT = std::int32_t;
using DWORD = std::uint32_t;
using QWORD = std::uint64_t;
using UBOOL = std::int32_t;
using FLOAT = float;
using TCHAR = wchar_t; // 2 bytes UTF-16LE on Windows

#if !defined(URGL_UT99_FLAGS_ONLY)
// UT99 FColor is RGBA in palettes (ReadPixels expects top-down BGRA with A=255).
struct alignas(4) FColor {
    BYTE R, G, B, A;
};
static_assert(sizeof(FColor) == 4);

#if defined(_WIN64)
#define URGL_UE1_VEC_ALIGN 16
#define URGL_UE1_OBJ_ALIGN 16
#else
#define URGL_UE1_VEC_ALIGN 4
#define URGL_UE1_OBJ_ALIGN 4
#endif

#pragma pack(push, URGL_UE1_OBJ_ALIGN)

struct alignas(URGL_UE1_VEC_ALIGN) FVector {
    FLOAT X, Y, Z;
#if defined(_WIN64)
    FLOAT _Pad;
#endif
};

struct alignas(URGL_UE1_VEC_ALIGN) FPlane {
    FLOAT X, Y, Z, W;
};

// MSVC x64 passes >8-byte by-value structs via hidden pointer to an 8-byte-aligned
// caller stack temporary, NOT 16-byte aligned. Using FPlane/FVector directly as
// by-value hook parameters causes MSVC to emit aligned movaps loads and #GP crash.
#if defined(_WIN64)
struct FPlaneParam {
    FLOAT X, Y, Z, W;
};
struct FVectorParam {
    FLOAT X, Y, Z, _Pad;
};
static_assert(sizeof(FPlaneParam) == sizeof(FPlane) && alignof(FPlaneParam) == 4);
static_assert(sizeof(FVectorParam) == sizeof(FVector) && alignof(FVectorParam) == 4);
#else
using FPlaneParam = FPlane;
using FVectorParam = FVector;
#endif

struct alignas(URGL_UE1_VEC_ALIGN) FCoords {
    FVector Origin;
    FVector XAxis;
    FVector YAxis;
    FVector ZAxis;
};

struct FGuid {
    DWORD A, B, C, D;
};

struct FName {
    INT Index;
};

struct FArray {
    void* Data;
    INT ArrayNum;
    INT ArrayMax;
};

struct FString : FArray {};

struct FOutputDevice;
struct FArchive;
struct FSpanBuffer;
struct FStaticBspInfoBase;
struct UClass;
struct ULevel;
struct UTexture;
struct UViewport;
struct AZoneInfo;

enum ENativeConstructor { EC_NativeConstructor };

enum ELockRenderFlags : DWORD {
    LOCKR_ClearScreen = 1,
    LOCKR_LightDiminish = 2,
};

enum EViewportBlitFlags : DWORD {
    BLIT_Fullscreen = 0x0001,
    BLIT_OpenGL = 0x0080,
    BLIT_HardwarePaint = 0x0100,
};

enum ETextureFormat : INT {
    TEXF_P8 = 0x00,
    TEXF_BGRA8_LM = 0x01, // 7-bit 0..127 per channel in B,G,R,A order
    TEXF_R5G6B5 = 0x02,
    TEXF_BC1 = 0x03,
    TEXF_RGB8 = 0x04,
    TEXF_BGRA8 = 0x05,
    TEXF_BC2 = 0x06,
    TEXF_BC3 = 0x07,
    TEXF_BC4 = 0x08,
    TEXF_BC5 = 0x0a,
    TEXF_BC7 = 0x0c,
    TEXF_NODATA = 0x13,
    TEXF_BC1_PA = 0x1a,
    TEXF_R8 = 0x1b,
    TEXF_RG8 = 0x21,
    TEXF_RGBA8_ = 0x2c,
};

#endif

enum ELineFlags : DWORD {
    LINE_None = 0,
    LINE_Transparent = 1,
    LINE_DepthCued = 2,
};

enum EPolyFlags : DWORD {
    PF_None = 0x00000000u,
    PF_Invisible = 0x00000001u,
    PF_Masked = 0x00000002u,
    PF_Translucent = 0x00000004u,
    PF_NotSolid = 0x00000008u,
    PF_Environment = 0x00000010u,
    PF_Modulated = 0x00000040u,
    PF_FakeBackdrop = 0x00000080u,
    PF_TwoSided = 0x00000100u,
    PF_NoSmooth = 0x00000800u,
#if defined(URGL_UT99_436)
    // In retail UT99 v436, 0x00020000 is PF_CloudWavy (opaque), not v469 PF_AlphaTexture.
    PF_AlphaTexture = 0x00000000u,
#else
    PF_AlphaTexture = 0x00020000u,
#endif
    PF_AlphaBlend = PF_AlphaTexture,
    PF_Gouraud = 0x00200000u,
    PF_Unlit = 0x00400000u,
    PF_Selected = 0x02000000u,
    PF_Portal = 0x04000000u,
    PF_Mirrored = 0x08000000u,
#if defined(URGL_UT99_436)
    PF_Highlighted = 0u, // Retail does not use this bit for premultiplied alpha.
#else
    PF_Highlighted = 0x10000000u,
#endif
    PF_FlatShaded = 0x40000000u,
    PF_RenderFog = 0x40000000u,
    PF_Occlude = 0x80000000u,
    PF_NoOcclude = PF_Invisible | PF_Highlighted | PF_AlphaTexture | PF_Translucent |
                   PF_Modulated | PF_Masked,
};

#if !defined(URGL_UT99_FLAGS_ONLY)
enum { MAX_MIPS = 12 };

struct FMipmapBase {
    BYTE* DataPtr;
    INT USize;
    INT VSize;
    BYTE UBits;
    BYTE VBits;
};

struct FTextureInfo {
    UTexture* Texture;
    QWORD CacheID;
    QWORD PaletteCacheID;
    FVector Pan;
    FColor* MaxColor;
    ETextureFormat Format;
    FLOAT UScale;
    FLOAT VScale;
    INT USize;
    INT VSize;
    INT UClamp;
    INT VClamp;
    INT NumMips;
    INT LOD;
    FColor* Palette;
    DWORD bHighColorQuality : 1;
    DWORD bHighTextureQuality : 1;
    DWORD bRealtime : 1;
    DWORD bParametric : 1;
    DWORD bRealtimeChanged : 1;
    FMipmapBase* Mips[MAX_MIPS];
};

struct FSceneNode {
    UViewport* Viewport;
    ULevel* Level;
    FSceneNode* Parent;
    FSceneNode* Sibling;
    FSceneNode* Child;
    INT iSurf;
    INT ZoneNumber;
    INT Recursion;
    FLOAT Mirror;
    FPlane NearClip;
    FCoords Coords;
    FCoords Uncoords;
    FSpanBuffer* Span;
    void* Draw[3];
    void* Sprite;
    INT X;
    INT Y;
    INT XB;
    INT YB;
    FLOAT FX;
    FLOAT FY;
    FLOAT FX15;
    FLOAT FY15;
    FLOAT FX2;
    FLOAT FY2;
    FLOAT Zoom;
    FVector Proj;
    FVector RProj;
    FLOAT PrjXM;
    FLOAT PrjYM;
    FLOAT PrjXP;
    FLOAT PrjYP;
    FVector ViewSides[4];
    FPlane ViewPlanes[4];
    INT SiblingOrder;
};

struct FOutVector {
    FVector Point;
    BYTE Flags;
};

struct FTransform : FOutVector {
    FLOAT ScreenX;
    FLOAT ScreenY;
    INT IntY;
    FLOAT RZ;
};

struct FTransSample : FTransform {
    FPlane Normal;
    FPlane Light;
    FPlane Fog;
};

struct FTransTexture : FTransSample {
    FLOAT U;
    FLOAT V;
};

struct FSurfaceInfo {
    DWORD PolyFlags;
    FColor FlatColor;
    ULevel* Level;
    FTextureInfo* Texture;
    FTextureInfo* LightMap;
    FTextureInfo* MacroTexture;
    FTextureInfo* DetailTexture;
    FTextureInfo* FogMap;
    AZoneInfo* Zone;
};

struct FSavedPoly {
    FSavedPoly* Next;
    INT iNode;
    void* User;
    INT NumPts;
    FTransform* Pts[1];
};

struct FSurfaceFacet {
    FCoords MapCoords;
    FCoords MapUncoords;
    FSpanBuffer* Span;
    FSavedPoly* Polys;
};

struct FTileRect {
    FLOAT X, Y, XL, YL;
    FLOAT U, V, UL, VL;
};

struct UObject {
    void** VTable;
    INT Index;
    UObject* HashNext;
    void* StateFrame;
    void* _Linker;
    INT _LinkerIndex;
    UObject* Outer;
    DWORD ObjectFlags;
    FName Name;
    UClass* Class;
};

struct FExec {
    void** VTable;
};

struct USubsystem : UObject {
    FExec ExecBase;
};

struct URenderDevice : USubsystem {
    BYTE DecompFormat;
    INT RecommendedLOD;
    UViewport* Viewport;
    FString Description;
    DWORD DescFlags;
    UBOOL SpanBased;
    UBOOL FullscreenOnly;
    UBOOL SupportsFogMaps;
    UBOOL SupportsDistanceFog;
    UBOOL VolumetricLighting;
    UBOOL ShinySurfaces;
    UBOOL Coronas;
    UBOOL HighDetailActors;
    UBOOL SupportsTC;
    UBOOL PrecacheOnFlip;
    UBOOL SupportsLazyTextures;
    UBOOL PrefersDeferredLoad;
    UBOOL DetailTextures;
    UBOOL Pad1[8];
    DWORD Pad0[8];
};

struct URenderDeviceOldUnreal469 : URenderDevice {
    FLOAT Dot[32];
    UBOOL NeedsMaskedFonts;
    UBOOL UseLightmapAtlas;
    UBOOL SupportsUpdateTextureRect;
    INT MaxTextureSize;
    UBOOL SupportsStaticBsp;
    UBOOL UseAmbientlessLightmaps;
    UBOOL SupportsDrawTileList;
    UBOOL SupportsCoronaDepth;
    INT Padding[249];
};

#if defined(URGL_UT99_436) && defined(_WIN64)
#error "Retail UT99 v436 is Windows x86 (32-bit) only."
#endif

#if defined(_WIN64)
constexpr std::size_t kUClassSize = 0x970; // 2416 bytes
constexpr std::size_t kUObjectOuterOffset = 0x30;
constexpr std::size_t kTextureRealtimeChangeCountOffset = 0x128;
constexpr std::size_t kViewportSizeXOffset = 0xb8;
constexpr std::size_t kViewportSizeYOffset = 0xbc;
constexpr std::size_t kViewportColorBytesOffset = 0xc8;
constexpr std::size_t kViewportHitTestingOffset = 0x114;
constexpr std::size_t kViewportHitXOffset = 0x118;
constexpr std::size_t kViewportHitYOffset = 0x11c;
constexpr std::size_t kViewportHitXLOffset = 0x120;
constexpr std::size_t kViewportHitYLOffset = 0x124;
constexpr std::size_t kUClientBrightnessOffset = 0x98;
#else
constexpr std::size_t kUClassSize = 0x4f8; // 1272 bytes
constexpr std::size_t kUObjectOuterOffset = 0x18;
constexpr std::size_t kViewportSizeXOffset = 0x70;
constexpr std::size_t kViewportSizeYOffset = 0x74;
#if defined(URGL_UT99_436)
constexpr std::size_t kViewportColorBytesOffset = 0x78;
constexpr std::size_t kViewportHitTestingOffset = 0xb8;
constexpr std::size_t kViewportHitXOffset = 0xbc;
constexpr std::size_t kViewportHitYOffset = 0xc0;
constexpr std::size_t kViewportHitXLOffset = 0xc4;
constexpr std::size_t kViewportHitYLOffset = 0xc8;
#else
constexpr std::size_t kTextureRealtimeChangeCountOffset = 0xc8;
constexpr std::size_t kViewportColorBytesOffset = 0x80;
constexpr std::size_t kViewportHitTestingOffset = 0xc0;
constexpr std::size_t kViewportHitXOffset = 0xc4;
constexpr std::size_t kViewportHitYOffset = 0xc8;
constexpr std::size_t kViewportHitXLOffset = 0xcc;
constexpr std::size_t kViewportHitYLOffset = 0xd0;
#endif
constexpr std::size_t kUClientBrightnessOffset = 0x70;
#endif

struct alignas(16) UClass {
    BYTE Storage[kUClassSize];
};

#pragma pack(pop)

// MSVC primary vtable indices in Engine.dll's ??_7URenderDeviceOldUnreal469@@6BUObject@@@
// (60 entries, identical slot numbers on x64 and x86; FExec::Exec is in the secondary vtable).
enum ERenderDevice469WinSlot {
    SLOT_ScalarDeletingDtor = 3,
    SLOT_Destroy = 9,
    SLOT_ShutdownAfterError = 15,
    SLOT_Placeholder = 22,
    SLOT_Init = 23,
    SLOT_SetRes = 24,
    SLOT_Exit = 25,
    SLOT_Flush = 26,
    SLOT_Lock = 27,
    SLOT_Unlock = 28,
    SLOT_DrawComplexSurface = 29,
    SLOT_DrawGouraudPolygon = 30,
    SLOT_DrawTile = 31,
    SLOT_Draw3DLine = 32,
    SLOT_Draw2DClippedLine = 33,
    SLOT_Draw2DLine = 34,
    SLOT_Draw2DPoint = 35,
    SLOT_ClearZ = 36,
    SLOT_PushHit = 37,
    SLOT_PopHit = 38,
    SLOT_GetStats = 39,
    SLOT_ReadPixels = 40,
    SLOT_EndFlash = 41,
    SLOT_DrawStats = 42,
    SLOT_SetSceneNode = 43,
    SLOT_PrecacheTexture = 44,
    SLOT_V436_Count = 53, // Retail v436 URenderDevice ends at vtblPad7 (slot 52)
    SLOT_DrawGouraudTriangles = 53,
    SLOT_SupportsTextureFormat = 54,
    SLOT_UpdateTextureRect = 55,
    SLOT_SetStaticBsp = 56,
    SLOT_DrawStaticBspNode = 57,
    SLOT_DrawStaticBspSurf = 58,
    SLOT_DrawTileList = 59,
    SLOT_Count = 60,
};

// Verified UWindowsViewport vtable slots in WinDrv.dll (identical on x64 and x86).
constexpr std::size_t kViewportResizeSlot = 25;
constexpr std::size_t kViewportGetWindowSlot = 32;

template <typename T>
inline T ReadOffset(const void* base, std::size_t offset) {
    T value{};
    if (base) std::memcpy(&value, static_cast<const BYTE*>(base) + offset, sizeof(T));
    return value;
}

// Exhaustive compile-time ABI invariants verified against MSVC x64 & x86 SDK probe.
#if defined(_WIN64)
static_assert(sizeof(FVector) == 0x10);
static_assert(sizeof(FPlane) == 0x10);
static_assert(sizeof(FCoords) == 0x40);
static_assert(sizeof(FMipmapBase) == 0x18);
static_assert(sizeof(FTextureInfo) == 0xd0);
static_assert(offsetof(FTextureInfo, Pan) == 0x20);
static_assert(offsetof(FTextureInfo, Format) == 0x38);
static_assert(offsetof(FTextureInfo, Palette) == 0x60);
static_assert(offsetof(FTextureInfo, Mips) == 0x70);
static_assert(sizeof(FSceneNode) == 0x1f0);
static_assert(offsetof(FSceneNode, NearClip) == 0x40);
static_assert(offsetof(FSceneNode, X) == 0xf8);
static_assert(offsetof(FSceneNode, Coords) == 0x50);
static_assert(offsetof(FSceneNode, FX2) == 0x118);
static_assert(offsetof(FSceneNode, Proj) == 0x130);
static_assert(offsetof(FSceneNode, RProj) == 0x140);
static_assert(sizeof(FOutVector) == 0x20);
static_assert(sizeof(FTransform) == 0x30 && offsetof(FTransform, ScreenX) == 0x20 &&
              offsetof(FTransform, RZ) == 0x2c);
static_assert(sizeof(FTransSample) == 0x60 && offsetof(FTransSample, Normal) == 0x30 &&
              offsetof(FTransSample, Light) == 0x40 && offsetof(FTransSample, Fog) == 0x50);
static_assert(sizeof(FTransTexture) == 0x70 && offsetof(FTransTexture, U) == 0x60 &&
              offsetof(FTransTexture, V) == 0x64);
static_assert(sizeof(FSurfaceInfo) == 0x40 && offsetof(FSurfaceInfo, Texture) == 0x10 &&
              offsetof(FSurfaceInfo, FogMap) == 0x30);
static_assert(offsetof(FSavedPoly, NumPts) == 0x18 && offsetof(FSavedPoly, Pts) == 0x20);
static_assert(sizeof(FSurfaceFacet) == 0x90 && offsetof(FSurfaceFacet, Polys) == 0x88);
static_assert(sizeof(FTileRect) == 0x20);
static_assert(sizeof(UObject) == 0x48 && offsetof(UObject, Outer) == kUObjectOuterOffset);
static_assert(sizeof(USubsystem) == 0x50 && offsetof(USubsystem, ExecBase) == 0x48);
static_assert(sizeof(URenderDevice) == 0xe8 && offsetof(URenderDevice, Viewport) == 0x58 &&
              offsetof(URenderDevice, DetailTextures) == 0xa4);
static_assert(sizeof(URenderDeviceOldUnreal469) == 0x570 &&
              offsetof(URenderDeviceOldUnreal469, Dot) == 0xe8 &&
              offsetof(URenderDeviceOldUnreal469, NeedsMaskedFonts) == 0x168 &&
              offsetof(URenderDeviceOldUnreal469, SupportsCoronaDepth) == 0x184);
#else
static_assert(sizeof(FVector) == 0x0c);
static_assert(sizeof(FPlane) == 0x10);
static_assert(sizeof(FCoords) == 0x30);
static_assert(sizeof(FMipmapBase) == 0x10);
static_assert(sizeof(FTextureInfo) == 0x80);
static_assert(offsetof(FTextureInfo, Pan) == 0x14);
static_assert(offsetof(FTextureInfo, Format) == 0x24);
static_assert(offsetof(FTextureInfo, Palette) == 0x48);
static_assert(offsetof(FTextureInfo, Mips) == 0x50);
static_assert(sizeof(FSceneNode) == 0x170);
static_assert(offsetof(FSceneNode, NearClip) == 0x24);
static_assert(offsetof(FSceneNode, X) == 0xa8);
static_assert(offsetof(FSceneNode, Coords) == 0x34);
static_assert(offsetof(FSceneNode, FX2) == 0xc8);
static_assert(offsetof(FSceneNode, Proj) == 0xd4);
static_assert(offsetof(FSceneNode, RProj) == 0xe0);
static_assert(sizeof(FOutVector) == 0x10);
static_assert(sizeof(FTransform) == 0x20 && offsetof(FTransform, ScreenX) == 0x10 &&
              offsetof(FTransform, RZ) == 0x1c);
static_assert(sizeof(FTransSample) == 0x50 && offsetof(FTransSample, Normal) == 0x20 &&
              offsetof(FTransSample, Light) == 0x30 && offsetof(FTransSample, Fog) == 0x40);
static_assert(sizeof(FTransTexture) == 0x58 && offsetof(FTransTexture, U) == 0x50 &&
              offsetof(FTransTexture, V) == 0x54);
static_assert(sizeof(FSurfaceInfo) == 0x24 && offsetof(FSurfaceInfo, Texture) == 0x0c &&
              offsetof(FSurfaceInfo, FogMap) == 0x1c);
static_assert(offsetof(FSavedPoly, NumPts) == 0x0c && offsetof(FSavedPoly, Pts) == 0x10);
static_assert(sizeof(FSurfaceFacet) == 0x68 && offsetof(FSurfaceFacet, Polys) == 0x64);
static_assert(sizeof(FTileRect) == 0x20);
static_assert(sizeof(UObject) == 0x28 && offsetof(UObject, Outer) == kUObjectOuterOffset);
static_assert(sizeof(USubsystem) == 0x2c && offsetof(USubsystem, ExecBase) == 0x28);
static_assert(sizeof(URenderDevice) == 0xbc && offsetof(URenderDevice, Viewport) == 0x34 &&
              offsetof(URenderDevice, DetailTextures) == 0x78);
static_assert(sizeof(URenderDeviceOldUnreal469) == 0x540 &&
              offsetof(URenderDeviceOldUnreal469, Dot) == 0xbc &&
              offsetof(URenderDeviceOldUnreal469, NeedsMaskedFonts) == 0x13c &&
              offsetof(URenderDeviceOldUnreal469, SupportsCoronaDepth) == 0x158);
#endif
#endif // !URGL_UT99_FLAGS_ONLY
