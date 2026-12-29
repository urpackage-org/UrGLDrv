// OldUnreal UT99 v469f, Linux x86_64 (Itanium C++ ABI).
//
// Only what UrGLDrv touches is modelled. Engine objects are opaque storage of the
// right size; engine vtables are never re-declared from C++ virtuals (UObject's
// slot order is taken from Engine.so's URenderDeviceOldUnreal469 vtable at runtime).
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
using QWORD = unsigned long; // mangles as 'm' on LP64
using UBOOL = std::int32_t;
using FLOAT = float;
using TCHAR = wchar_t; // 4 bytes UTF-32LE on Linux; symbols mangle as PKw

// UT99 FColor is always RGBA (opposite of UT2004's BGRA).
struct alignas(4) FColor {
    BYTE R, G, B, A;
};

// User-declared copy constructors make FVector and FPlane non-trivially-copyable,
// matching Engine.so's Itanium x86_64 ABI (passed by hidden pointer in GP registers).
struct alignas(16) FVector {
    FLOAT X, Y, Z;
    FVector() = default;
    FVector(FLOAT x, FLOAT y, FLOAT z) : X(x), Y(y), Z(z) {}
    FVector(const FVector& o) : X(o.X), Y(o.Y), Z(o.Z) {}
    FVector& operator=(const FVector& o) = default;
};

struct alignas(16) FPlane {
    FLOAT X, Y, Z, W;
    FPlane() = default;
    FPlane(FLOAT x, FLOAT y, FLOAT z, FLOAT w) : X(x), Y(y), Z(z), W(w) {}
    FPlane(const FPlane& o) : X(o.X), Y(o.Y), Z(o.Z), W(o.W) {}
    FPlane& operator=(const FPlane& o) = default;
};

struct alignas(16) FCoords {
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

// Only the non-virtual Logf symbol from Core.so is used.
struct FOutputDevice {
    void Logf(const TCHAR* Fmt, ...);
};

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
    PF_AlphaTexture = 0x00020000u,
    PF_AlphaBlend = PF_AlphaTexture,
    PF_Gouraud = 0x00200000u,
    PF_Unlit = 0x00400000u,
    PF_Selected = 0x02000000u,
    PF_Portal = 0x04000000u,
    PF_Mirrored = 0x08000000u,
    PF_Highlighted = 0x10000000u, // premultiplied alpha blending in OldUnreal v469
    PF_FlatShaded = 0x40000000u,
    PF_RenderFog = 0x40000000u,
    PF_Occlude = 0x80000000u,
    PF_NoOcclude = PF_Invisible | PF_Highlighted | PF_AlphaTexture | PF_Translucent |
                   PF_Modulated | PF_Masked,
};

enum { MAX_MIPS = 12 };

struct FMipmapBase {
    BYTE* DataPtr;
    INT USize;
    INT VSize;
    BYTE UBits;
    BYTE VBits;
};

struct FTextureInfo {
    UTexture* Texture;          // +0x00
    QWORD CacheID;              // +0x08
    QWORD PaletteCacheID;       // +0x10
    FVector Pan;                // +0x20 (aligned to 16)
    FColor* MaxColor;           // +0x30
    ETextureFormat Format;      // +0x38
    FLOAT UScale;               // +0x3c
    FLOAT VScale;               // +0x40
    INT USize;                  // +0x44
    INT VSize;                  // +0x48
    INT UClamp;                 // +0x4c
    INT VClamp;                 // +0x50
    INT NumMips;                // +0x54
    INT LOD;                    // +0x58
    FColor* Palette;            // +0x60
    DWORD bHighColorQuality : 1;
    DWORD bHighTextureQuality : 1;
    DWORD bRealtime : 1;
    DWORD bParametric : 1;
    DWORD bRealtimeChanged : 1;
    FMipmapBase* Mips[MAX_MIPS]; // +0x70

    void Load();
    void Unload();
    void CacheMaxColor();
};

struct FSceneNode {
    UViewport* Viewport;    // +0x00
    ULevel* Level;          // +0x08
    FSceneNode* Parent;     // +0x10
    FSceneNode* Sibling;    // +0x18
    FSceneNode* Child;      // +0x20
    INT iSurf;              // +0x28
    INT ZoneNumber;         // +0x2c
    INT Recursion;          // +0x30
    FLOAT Mirror;           // +0x34
    FPlane NearClip;        // +0x40
    FCoords Coords;         // +0x50
    FCoords Uncoords;       // +0x90
    FSpanBuffer* Span;      // +0xd0
    void* Draw[3];          // +0xd8
    void* Sprite;           // +0xf0
    INT X;                  // +0xf8
    INT Y;                  // +0xfc
    INT XB;                 // +0x100
    INT YB;                 // +0x104
    FLOAT FX;               // +0x108
    FLOAT FY;               // +0x10c
    FLOAT FX15;             // +0x110
    FLOAT FY15;             // +0x114
    FLOAT FX2;              // +0x118
    FLOAT FY2;              // +0x11c
    FLOAT Zoom;             // +0x120
    FVector Proj;           // +0x130
    FVector RProj;          // +0x140
    FLOAT PrjXM;            // +0x150
    FLOAT PrjYM;            // +0x154
    FLOAT PrjXP;            // +0x158
    FLOAT PrjYP;            // +0x15c
    FVector ViewSides[4];   // +0x160
    FPlane ViewPlanes[4];   // +0x1a0
    INT SiblingOrder;       // +0x1e0 (+12B tail pad -> 0x1f0)
};

struct FOutVector {
    FVector Point; // +0x00
    BYTE Flags;    // +0x10
};

struct FTransform : FOutVector {
    FLOAT ScreenX; // +0x14 (tail-packed into FOutVector under Itanium ABI)
    FLOAT ScreenY; // +0x18
    INT IntY;      // +0x1c
    FLOAT RZ;      // +0x20
};

struct FTransSample : FTransform {
    FPlane Normal; // +0x30
    FPlane Light;  // +0x40
    FPlane Fog;    // +0x50
};

struct FTransTexture : FTransSample {
    FLOAT U; // +0x60
    FLOAT V; // +0x64
};

struct FSurfaceInfo {
    DWORD PolyFlags;             // +0x00
    FColor FlatColor;            // +0x04
    ULevel* Level;               // +0x08
    FTextureInfo* Texture;       // +0x10
    FTextureInfo* LightMap;      // +0x18
    FTextureInfo* MacroTexture;  // +0x20
    FTextureInfo* DetailTexture; // +0x28
    FTextureInfo* FogMap;        // +0x30
    AZoneInfo* Zone;             // +0x38
};

struct FSavedPoly {
    FSavedPoly* Next;
    INT iNode;
    void* User;
    INT NumPts;
    FTransform* Pts[1];
};

struct FSurfaceFacet {
    FCoords MapCoords;   // +0x00
    FCoords MapUncoords; // +0x40
    FSpanBuffer* Span;   // +0x80
    FSavedPoly* Polys;   // +0x88
};

struct FTileRect {
    FLOAT X, Y, XL, YL;
    FLOAT U, V, UL, VL;
};

constexpr std::size_t kUObjectSize = 0x48;
constexpr std::size_t kUSubsystemSize = 0x50;
constexpr std::size_t kURenderDeviceSize = 0xe8;
constexpr std::size_t kURenderDevice469Size = 0x570;

struct UObject {
    void** VTable;         // +0x00
    INT Index;             // +0x08 (+4B pad)
    UObject* HashNext;     // +0x10
    void* StateFrame;      // +0x18
    void* _Linker;         // +0x20
    INT _LinkerIndex;      // +0x28 (+4B pad)
    UObject* Outer;        // +0x30
    DWORD ObjectFlags;     // +0x38
    FName Name;            // +0x3c
    UClass* Class;         // +0x40

    const TCHAR* GetFullName(TCHAR* Str = nullptr) const;
    static UClass PrivateStaticClass;
};

// Core.so owns the real layout (verified 2424 bytes in Core.so and Engine.so).
constexpr std::size_t kUClassSize = 2424;
struct UClass {
    UClass(ENativeConstructor, DWORD InSize, DWORD InClassFlags, UClass* InBaseClass,
           UClass* InWithinClass, FGuid InGuid, const TCHAR* InNameStr,
           const TCHAR* InPackageName, const TCHAR* InClassConfigName, DWORD InFlags,
           void (*InClassConstructor)(void*), void (UObject::*InClassStaticConstructor)());
    alignas(8) BYTE Storage[kUClassSize];
};

struct FExec {
    void* VTable;
};

struct USubsystem : UObject {
    FExec ExecBase; // secondary base at +0x48
};

struct URenderDevice : USubsystem {
    BYTE DecompFormat;          // +0x50 (+3B pad)
    INT RecommendedLOD;         // +0x54
    UViewport* Viewport;        // +0x58
    FString Description;        // +0x60
    DWORD DescFlags;            // +0x70
    UBOOL SpanBased;            // +0x74
    UBOOL FullscreenOnly;       // +0x78
    UBOOL SupportsFogMaps;      // +0x7c
    UBOOL SupportsDistanceFog;  // +0x80
    UBOOL VolumetricLighting;   // +0x84
    UBOOL ShinySurfaces;        // +0x88
    UBOOL Coronas;              // +0x8c
    UBOOL HighDetailActors;     // +0x90
    UBOOL SupportsTC;           // +0x94
    UBOOL PrecacheOnFlip;       // +0x98
    UBOOL SupportsLazyTextures; // +0x9c
    UBOOL PrefersDeferredLoad;  // +0xa0
    UBOOL DetailTextures;       // +0xa4
    UBOOL Pad1[8];              // +0xa8..+0xc7
    DWORD Pad0[8];              // +0xc8..+0xe7

    static UClass PrivateStaticClass;
};

struct URenderDeviceOldUnreal469 : URenderDevice {
    FLOAT Dot[32];                  // +0x0e8..+0x167
    UBOOL NeedsMaskedFonts;         // +0x168
    UBOOL UseLightmapAtlas;         // +0x16c
    UBOOL SupportsUpdateTextureRect; // +0x170
    INT MaxTextureSize;             // +0x174
    UBOOL SupportsStaticBsp;        // +0x178
    UBOOL UseAmbientlessLightmaps;  // +0x17c
    UBOOL SupportsDrawTileList;     // +0x180
    UBOOL SupportsCoronaDepth;      // +0x184
    INT Padding[249];               // +0x188..+0x56b (+4B tail pad -> 0x570)

    static UClass PrivateStaticClass;
};

// Raw vtable indices in Engine.so's _ZTV25URenderDeviceOldUnreal469 (67 entries, 536 bytes):
// [0] offset-to-top, [1] RTTI, [2..24] UObject/USubsystem, [25..48] URenderDevice,
// [49..56] vtblPad0..7, [57..63] URenderDeviceOldUnreal469,
// [64] FExec offset-to-top (-0x48), [65] FExec RTTI, [66] FExec::Exec thunk.
enum ERenderDevice469Slot {
    SLOT_D1 = 5,
    SLOT_D0 = 6,
    SLOT_Destroy = 12,
    SLOT_ShutdownAfterError = 18,
    SLOT_Placeholder = 25,
    SLOT_Init = 26,
    SLOT_SetRes = 27,
    SLOT_Exit = 28,
    SLOT_Flush = 29,
    SLOT_Exec = 30,
    SLOT_Lock = 31,
    SLOT_Unlock = 32,
    SLOT_DrawComplexSurface = 33,
    SLOT_DrawGouraudPolygon = 34,
    SLOT_DrawTile = 35,
    SLOT_Draw3DLine = 36,
    SLOT_Draw2DClippedLine = 37,
    SLOT_Draw2DLine = 38,
    SLOT_Draw2DPoint = 39,
    SLOT_ClearZ = 40,
    SLOT_PushHit = 41,
    SLOT_PopHit = 42,
    SLOT_GetStats = 43,
    SLOT_ReadPixels = 44,
    SLOT_EndFlash = 45,
    SLOT_DrawStats = 46,
    SLOT_SetSceneNode = 47,
    SLOT_PrecacheTexture = 48,
    SLOT_DrawGouraudTriangles = 57,
    SLOT_SupportsTextureFormat = 58,
    SLOT_UpdateTextureRect = 59,
    SLOT_SetStaticBsp = 60,
    SLOT_DrawStaticBspNode = 61,
    SLOT_DrawStaticBspSurf = 62,
    SLOT_DrawTileList = 63,
};

constexpr int kVtPrimary = 2;
constexpr int kVtExecOffsetToTop = 64;
constexpr int kVtExecAddressPoint = 66;
constexpr int kVtEntries = 67;

// Verified UTexture / UViewport / UClient offsets and USDLViewport vptr slots
// (from Engine.so, OpenGLDrv.so, SDLDrv.so & UnCamera.h).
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
constexpr std::size_t kViewportResizeSlot = 28;    // vptr + 0xe0
constexpr std::size_t kViewportGetWindowSlot = 35; // vptr + 0x118

template <typename T>
inline T ReadOffset(const void* base, std::size_t offset) {
    T value{};
    if (base) std::memcpy(&value, static_cast<const BYTE*>(base) + offset, sizeof(T));
    return value;
}

extern FOutputDevice* GLog;
extern UBOOL GIsEditor;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
static_assert(sizeof(TCHAR) == 4);
static_assert(sizeof(QWORD) == 8);
static_assert(sizeof(FColor) == 4);
static_assert(offsetof(FColor, R) == 0);
static_assert(offsetof(FColor, G) == 1);
static_assert(offsetof(FColor, B) == 2);
static_assert(offsetof(FColor, A) == 3);
static_assert(!std::is_trivially_copyable_v<FVector>);
static_assert(!std::is_trivially_copyable_v<FPlane>);
static_assert(sizeof(FVector) == 16 && alignof(FVector) == 16);
static_assert(sizeof(FPlane) == 16 && alignof(FPlane) == 16);
static_assert(sizeof(FCoords) == 64 && alignof(FCoords) == 16);
static_assert(sizeof(FString) == 16);
static_assert(sizeof(FGuid) == 16);
static_assert(sizeof(UObject) == kUObjectSize);
static_assert(offsetof(UObject, Outer) == 0x30);
static_assert(offsetof(UObject, ObjectFlags) == 0x38);
static_assert(offsetof(UObject, Name) == 0x3c);
static_assert(offsetof(UObject, Class) == 0x40);
static_assert(sizeof(USubsystem) == kUSubsystemSize);
static_assert(offsetof(USubsystem, ExecBase) == 0x48);
static_assert(sizeof(URenderDevice) == kURenderDeviceSize);
static_assert(offsetof(URenderDevice, DecompFormat) == 0x50);
static_assert(offsetof(URenderDevice, RecommendedLOD) == 0x54);
static_assert(offsetof(URenderDevice, Viewport) == 0x58);
static_assert(offsetof(URenderDevice, Description) == 0x60);
static_assert(offsetof(URenderDevice, DescFlags) == 0x70);
static_assert(offsetof(URenderDevice, SupportsTC) == 0x94);
static_assert(offsetof(URenderDevice, PrecacheOnFlip) == 0x98);
static_assert(offsetof(URenderDevice, DetailTextures) == 0xa4);
static_assert(offsetof(URenderDevice, Pad1) == 0xa8);
static_assert(offsetof(URenderDevice, Pad0) == 0xc8);
static_assert(sizeof(URenderDeviceOldUnreal469) == kURenderDevice469Size);
static_assert(offsetof(URenderDeviceOldUnreal469, Dot) == 0x0e8);
static_assert(offsetof(URenderDeviceOldUnreal469, NeedsMaskedFonts) == 0x168);
static_assert(offsetof(URenderDeviceOldUnreal469, UseLightmapAtlas) == 0x16c);
static_assert(offsetof(URenderDeviceOldUnreal469, SupportsUpdateTextureRect) == 0x170);
static_assert(offsetof(URenderDeviceOldUnreal469, MaxTextureSize) == 0x174);
static_assert(offsetof(URenderDeviceOldUnreal469, SupportsStaticBsp) == 0x178);
static_assert(offsetof(URenderDeviceOldUnreal469, UseAmbientlessLightmaps) == 0x17c);
static_assert(offsetof(URenderDeviceOldUnreal469, SupportsDrawTileList) == 0x180);
static_assert(offsetof(URenderDeviceOldUnreal469, SupportsCoronaDepth) == 0x184);
static_assert(offsetof(URenderDeviceOldUnreal469, Padding) == 0x188);
static_assert(sizeof(UClass) == kUClassSize);
static_assert(sizeof(FMipmapBase) == 24);
static_assert(sizeof(FTileRect) == 32);
static_assert(sizeof(FTextureInfo) == 0xd0);
static_assert(offsetof(FTextureInfo, Pan) == 0x20);
static_assert(offsetof(FTextureInfo, Format) == 0x38);
static_assert(offsetof(FTextureInfo, NumMips) == 0x54);
static_assert(offsetof(FTextureInfo, Palette) == 0x60);
static_assert(offsetof(FTextureInfo, Mips) == 0x70);
static_assert(sizeof(FSceneNode) == 0x1f0);
static_assert(offsetof(FSceneNode, Mirror) == 0x34);
static_assert(offsetof(FSceneNode, NearClip) == 0x40);
static_assert(offsetof(FSceneNode, Coords) == 0x50);
static_assert(offsetof(FSceneNode, Uncoords) == 0x90);
static_assert(offsetof(FSceneNode, X) == 0xf8);
static_assert(offsetof(FSceneNode, Y) == 0xfc);
static_assert(offsetof(FSceneNode, XB) == 0x100);
static_assert(offsetof(FSceneNode, YB) == 0x104);
static_assert(offsetof(FSceneNode, FX) == 0x108);
static_assert(offsetof(FSceneNode, FY) == 0x10c);
static_assert(offsetof(FSceneNode, FX15) == 0x110);
static_assert(offsetof(FSceneNode, FY15) == 0x114);
static_assert(offsetof(FSceneNode, FX2) == 0x118);
static_assert(offsetof(FSceneNode, FY2) == 0x11c);
static_assert(offsetof(FSceneNode, Zoom) == 0x120);
static_assert(offsetof(FSceneNode, Proj) == 0x130);
static_assert(offsetof(FSceneNode, RProj) == 0x140);
static_assert(sizeof(FTransform) == 0x30);
static_assert(offsetof(FTransform, Flags) == 0x10);
static_assert(offsetof(FTransform, ScreenX) == 0x14);
static_assert(offsetof(FTransform, ScreenY) == 0x18);
static_assert(offsetof(FTransform, IntY) == 0x1c);
static_assert(offsetof(FTransform, RZ) == 0x20);
static_assert(sizeof(FTransTexture) == 0x70);
static_assert(offsetof(FTransTexture, Normal) == 0x30);
static_assert(offsetof(FTransTexture, Light) == 0x40);
static_assert(offsetof(FTransTexture, Fog) == 0x50);
static_assert(offsetof(FTransTexture, U) == 0x60);
static_assert(offsetof(FTransTexture, V) == 0x64);
static_assert(sizeof(FSurfaceInfo) == 0x40);
static_assert(sizeof(FSurfaceFacet) == 0x90);
static_assert(kVtEntries * sizeof(void*) == 536);
static_assert(kViewportResizeSlot * sizeof(void*) == 0xe0);
static_assert(kViewportGetWindowSlot * sizeof(void*) == 0x118);
#pragma GCC diagnostic pop
