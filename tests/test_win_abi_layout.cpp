// Windows engine layouts and backend state without an engine or GL context.
#include <cstddef>
#include <cstdio>

#include "../src/abi/win32_3369/win32_mode_select.h"
#include "../src/gl/gl_backend.h"
#include "../src/gl/sidecar_pbr.h"

#if !defined(_WIN32)
#error This test requires a Windows target.
#elif defined(URGL_TEST_UT99_WIN)
#include "../include/ue1_abi_469_win.h"
#elif defined(_WIN64)
#include "../include/ue2_abi_3374_win64.h"
#else
#include "../include/ue2_abi_3369_win32.h"
#endif

constexpr bool win64 = sizeof(void*) == 8;
static_assert(urgl::kMaxSidecarDimension == (win64 ? 8192 : 4096));
static_assert(sizeof(FColor) == 4 && sizeof(TCHAR) == 2);
static_assert(sizeof(URenderDevice) == (win64 ? 0xe8 : 0xbc));

#if defined(URGL_TEST_UT99_WIN)
static_assert(sizeof(FPlaneParam) == 16 && alignof(FPlaneParam) == 4);
static_assert(sizeof(FVectorParam) == (win64 ? 16 : 12) && alignof(FVectorParam) == 4);
static_assert(alignof(FPlane) == (win64 ? 16 : 4) && alignof(FVector) == alignof(FPlane));
static_assert(sizeof(FTextureInfo) == (win64 ? 0xd0 : 0x80));
static_assert(offsetof(FTextureInfo, Mips) == (win64 ? 0x70 : 0x50));
static_assert(sizeof(FSceneNode) == (win64 ? 0x1f0 : 0x170));
static_assert(offsetof(FSceneNode, NearClip) == (win64 ? 0x40 : 0x24));
static_assert(offsetof(URenderDevice, Viewport) == (win64 ? 0x58 : 0x34));
static_assert(SLOT_Init == 23 && SLOT_Lock == 27 && SLOT_DrawTile == 31 && SLOT_ReadPixels == 40);
static_assert(kViewportResizeSlot == 25 && kViewportGetWindowSlot == 32);
static_assert(PF_Selected == 0x02000000u);
static_assert(LINE_None == 0 && LINE_Transparent == 1 && LINE_DepthCued == 2);
static_assert(TEXF_BC4 == 0x08 && TEXF_BC5 == 0x0a && TEXF_BC7 == 0x0c &&
              TEXF_R8 == 0x1b && TEXF_RG8 == 0x21 && TEXF_RGBA8_ == 0x2c);
#if defined(URGL_UT99_436)
static_assert(!win64 && SLOT_V436_Count == 53 && kViewportColorBytesOffset == 0x78);
static_assert(kViewportHitTestingOffset == 0xb8 && kViewportHitXOffset == 0xbc &&
              kViewportHitYOffset == 0xc0 && kViewportHitXLOffset == 0xc4 &&
              kViewportHitYLOffset == 0xc8);
static_assert(PF_AlphaTexture == 0);
#else
static_assert(sizeof(URenderDeviceOldUnreal469) == (win64 ? 0x570 : 0x540));
static_assert(SLOT_UpdateTextureRect == 55 && SLOT_DrawTileList == 59 && SLOT_Count == 60);
static_assert(kViewportColorBytesOffset == (win64 ? 0xc8 : 0x80) && PF_AlphaTexture == 0x20000);
static_assert(kTextureRealtimeChangeCountOffset == (win64 ? 0x128 : 0xc8));
static_assert(kViewportHitTestingOffset == (win64 ? 0x114 : 0xc0) &&
              kViewportHitXOffset == (win64 ? 0x118 : 0xc4) &&
              kViewportHitYOffset == (win64 ? 0x11c : 0xc8) &&
              kViewportHitXLOffset == (win64 ? 0x120 : 0xcc) &&
              kViewportHitYLOffset == (win64 ? 0x124 : 0xd0));
#endif
#else
static_assert(sizeof(FMatrix) == 64 && sizeof(FRenderCaps) == 16);
// Terrain layers are drawn one by one with their alpha maps, never as summed weights.
static_assert(offsetof(FRenderCaps, TerrainWeightMaps) == 0xc && kRenderCaps.TerrainWeightMaps == 0);
static_assert(sizeof(FArray) == (win64 ? 16 : 12));
static_assert(sizeof(UObject) == (win64 ? 0x50 : 0x2c));
static_assert(offsetof(URenderDevice, ExecVTable) == sizeof(UObject));
static_assert(offsetof(FDynamicLight, Position) == (win64 ? 0x1c : 0x18));
static_assert(offsetof(FDynamicLight, Alpha) == (win64 ? 0x44 : 0x40));
static_assert(SLOT_Init == (win64 ? 26 : 29) && SLOT_Lock == (win64 ? 34 : 37));
static_assert(SLOT_Present == (win64 ? 36 : 39) && SLOT_Count == (win64 ? 40 : 43));
static_assert(kViewportResizeSlot == (win64 ? 31 : 34));
static_assert(kViewportGetWindowSlot == (win64 ? 37 : 40));
static_assert(kUMaterialPreSetMaterialSlot == (win64 ? 28 : 31));
static_assert(kRenderDeviceHighDetailActorsOffset == (win64 ? 0x64 : 0x3c));
static_assert(kRenderDeviceSuperHighDetailActorsOffset == (win64 ? 0x68 : 0x40));
static_assert(kRenderDeviceDetailTexturesOffset == (win64 ? 0x70 : 0x44));
static_assert(kRenderDevicePrecacheOnFlipOffset == (win64 ? 0x74 : 0x48));
static_assert(kRenderDeviceSupportsCubemapsOffset == (win64 ? 0x78 : 0x4c));
static_assert(kRenderDeviceSupportsZTrickOffset == (win64 ? 0x7c : 0x50));
static_assert(kRenderDeviceSupportsRenderTargetsOffset == (win64 ? 0x80 : 0x54));
static_assert(kRenderDeviceSupportsAuxRenderTargetsOffset == (win64 ? 0x84 : 0x58));
static_assert(kRenderDeviceSupportsAuxRenderTargetsOffset + sizeof(UBOOL) <= kRenderDeviceSize);
#if defined(_WIN64)
static_assert(kRenderDeviceSupportsNpotOffset == 0x88);
static_assert(kRenderDeviceSupportsNpotOffset + sizeof(UBOOL) <= kRenderDeviceSize);
#endif
static_assert(kUMaterialFallbackMaterialOffset == (win64 ? 0x50 : 0x2c));
static_assert(kUProjectorMaterialGradientMatrixOffset == (win64 ? 0xd4 : 0x94));
#endif

#define CHECK(expr) do { if (!(expr)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
    return 1; \
} } while (0)

int main() {
    urgl::UrGLBackend backend;
    auto model = urgl::Mat4::Identity();
    model.m[12] = 7.0f;
    urgl::MaterialDesc material{};
    material.mode = urgl::MaterialMode::Shader;
    material.detailScale = 4.0f;
    backend.SetTransform(urgl::TransformType::LocalToWorld, model);
    backend.SetMaterial(material);
    backend.SetClipPlane(true, 0, 0, 1, 12.5f);

    backend.PushState();
    CHECK(backend.StateDepth() == 1);
    backend.SetTransform(urgl::TransformType::LocalToWorld, urgl::Mat4::Identity());
    backend.SetMaterial({});
    backend.SetClipPlane(false, 0, 0, 0, 0);
    CHECK(backend.State().model.m[12] == 0 && !backend.State().clipPlaneEnabled);
    CHECK(backend.State().material.mode != urgl::MaterialMode::Shader);
    backend.PopState();
    const auto& state = backend.State();
    CHECK(backend.StateDepth() == 0 && state.model.m[12] == 7.0f);
    CHECK(state.material.mode == urgl::MaterialMode::Shader && state.material.detailScale == 4.0f);
    CHECK(state.clipPlaneEnabled && state.clipPlane[2] == 1 && state.clipPlane[3] == 12.5f);
    backend.PopState();
    CHECK(backend.StateDepth() == 0);

    std::uint8_t* data = nullptr;
    CHECK(backend.LockScratch(&data, 1025, 32) == 1025 && data);
    CHECK(backend.ScratchSize() >= 1025 * 64);
    CHECK(backend.LockScratch(&data, 1, 32) == 0 && !data);
    backend.UnlockScratch();
    CHECK(backend.LockScratch(&data, 1, 32) == 1 && data);
    backend.UnlockScratch();

    // Verify Windows fullscreen display-mode snapping and pixel-format rules.
    const urgl_win32::DisplayModeInfo modes[] = {
        {640, 480, 32, 60},
        {960, 600, 32, 60},
        {1280, 800, 32, 60},
        {1920, 1200, 32, 144},
    };
    const auto snapped = urgl_win32::SelectClosestDisplayMode(
        modes, sizeof(modes) / sizeof(modes[0]), 1024, 768, 32, 60);
    CHECK(snapped.found && !snapped.exactSize && snapped.width == 960 && snapped.height == 600);
    const auto exact = urgl_win32::SelectClosestDisplayMode(
        modes, sizeof(modes) / sizeof(modes[0]), 1920, 1200, 32, 144);
    CHECK(exact.found && exact.exactSize && exact.width == 1920 && exact.height == 1200);

    urgl_win32::PixelFormatSummary stockGl{};
    stockGl.drawToWindow = true;
    stockGl.supportOpenGL = true;
    stockGl.doubleBuffer = true;
    stockGl.rgba = true;
    stockGl.colorBits = 32;
    stockGl.depthBits = 24;
    stockGl.stencilBits = 0;
    CHECK(urgl_win32::IsUsablePixelFormatSummary(stockGl, false));
    CHECK(!urgl_win32::IsUsablePixelFormatSummary(stockGl, true));
#if defined(URGL_TEST_UT99_WIN)
    const DWORD fullFlags = urgl_win32::MakeUt99BlitFlags(
        true, BLIT_Fullscreen, BLIT_OpenGL, BLIT_HardwarePaint);
    const DWORD winFlags = urgl_win32::MakeUt99BlitFlags(
        false, BLIT_Fullscreen, BLIT_OpenGL, BLIT_HardwarePaint);
    CHECK(fullFlags == (BLIT_Fullscreen | BLIT_OpenGL));
    CHECK((fullFlags & BLIT_HardwarePaint) == 0);
    CHECK(winFlags == (BLIT_HardwarePaint | BLIT_OpenGL));
#endif
    std::puts("Windows ABI and headless state checks passed");
    return 0;
}
