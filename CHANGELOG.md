# Changelog

All notable changes to UrGLDrv are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.3.8] - 2027-01-02

### Added
- Pre-draw shader variant warmup (`WarmupVertexLayouts`) for UT2004 on Windows with AMD drivers, eliminating mid-match shader rebuild freezes (longest `DM-Rankin` frame dropped from `2.27 s` to under `0.1 s`).
- Background PBR texture streaming in UT2004 (`StreamSidecars`, default `True`) so original textures remain visible while replacements load.
- `AlphaToCoverage=True` option for smoother MSAA cutout edges on hair, grates, and foliage.
- Character material profile keys (`EyeProfile`, `EyeAmbientLift`, `HairProfile`, `HairShift`, `Sheen`, `SheenColor`, `SheenRoughness`, `Clearcoat`, `ClearcoatRoughness`) in `UrGLDrv_Materials.ini`.
- Studio preview lighting (`MenuPreviewPBR`) in UT99 Player Setup.
- Opt-in Linux UT2004 renderer PNG capture (`URGL_SHOT_DIR`) for `SHOT` commands on SDL 3.4+.

### Fixed
- Refreshed textures cleanly when the game modifies them in place instead of keeping stale image contents.
- Fixed shutdown during a resolution change in both games.
- Fixed UT99 v436 crash when closing a fullscreen window externally (Alt+F4 or taskbar) on AMD drivers while Bloom, SSR, or GTAO is active.
- Fixed Linux below-native fullscreen scaling via `SDL_GetWindowSizeInPixels` (linear in UT2004, nearest-neighbor in UT99, `SHOT` kept at render resolution).
- Matched stock UT99 v469 OpenGL brightness curve including `GammaOffset=0.1` across Linux x64, Win64, and Win32.

## [0.3.7] - 2026-12-29

### Added
- `scripts/package_release.py` to validate binaries and build all seven deterministic release archives with per-game `INSTALL.txt` files and `SHA256SUMS.txt`.
- `ShaderAlphaHUD` setting for UT99 (`True` on v469f, `False` on v436) so translucent HUD elements stay readable over bright scenes.
- Headless fake-GL device tests (`tests/test_ut2004_device.cpp`, `tests/test_ut99_draw.cpp`) and Windows display/window/import tests.

### Changed
- Moved engine-owned renderer switches (`HighDetailActors`, `SuperHighDetailActors`, `DetailTextures`, `VolumetricLighting`, `ShinySurfaces`, `Coronas`) to the game's own INI (`UT2004.ini` / `UnrealTournament.ini`) on every target.
- Improved normal-path UT2004 GPU frame time by up to 12% and refreshed benchmark tables without the 1,000 FPS engine cap.

### Fixed
- Resolved over 90 rendering, ABI, and stability bugs across UT2004 and UT99: stock lighting, combiner stage order, saturation clamping (including `ToneMap=3`), terrain, projectors, dynamic lightmaps, UT99 detail textures, actor lighting, fog, and smooth lightmap banding.
- Prevented GTAO and SSR from darkening or occluding smoke, glass, and light glows.
- Fixed Windows fullscreen sizing on UT2004 (Win64/Win32) and UT99 v436, plus `Alt+Enter` recovery on Win64 UT99 v469f and Win32 UT2004.
- Hardened out-of-VRAM, lost-context, and corrupt sidecar pack handling (190M+ fuzz runs clean) and added clear log diagnostics when a DLL is placed in the wrong game.
- Hardened `scripts/pack_upbr.py` case-insensitive texture matching, shared skin masks, and safe failure handling.

## [0.3.6] - 2026-12-28

### Added
- Nearest display-mode snapping (`win32_mode_select.h`) matching OldUnreal v469f `OpenGLDrv` mode selection for fullscreen aspect mismatches.
- Real Win32 WGL test (`tests/test_win_wgl.cpp`), DPI-aware Windows UT99 smoke suite (`scripts/smoke_test_win.ps1`), and Linux default-fullscreen smoke coverage.

### Fixed
- Fixed UT99 v469f-rc7 cold blank white startup freeze by compiling optional shader variants lazily on demand and clearing the initial backbuffer immediately.
- Hardened Win32 / UT99 render-device startup and teardown: fullscreen `BLIT_HardwarePaint` parity, stencil-less reused-HWND support with `Rebind()`, zero-allocation display mode enumeration, refresh-rate rollback on failure, and explicit GL diagnostics.

## [0.3.5] - 2026-12-28

### Added
- `MenuPreviewPBR` (default `True`) 3-point studio lighting for 3D character and weapon previews in UT2004 Character Select and Player Settings menus when `.upbr` PBR maps are active.

### Fixed
- Promoted 2D-first menu screens cleanly into the UI pass only when an opaque PBR preview mesh is drawn, preserving crisp un-tonemapped 2D menus without trapping gameplay viewports.
- Prevented translucent/unlit auxiliary preview sections from blocking subsequent opaque PBR body sections, guarded draws after `FlushAllResources()`, and suppressed grazing rim light on black vertex-color fadeouts.

## [0.3.4] - 2026-12-27

### Added
- UT99 `OneXBlending` (`URGL_ONE_X_BLENDING`) and `DetailMax` (`URGL_DETAIL_MAX`, 1–3 octave `DetailTexture` cascade).
- Simultaneous `DetailTexture` and `_E` emissive sidecar PBR on UT99.
- Support for `TEXF_BC4`, `TEXF_BC5`, `TEXF_BC7`, `TEXF_R8`, `TEXF_RG8`, and `TEXF_RGBA8_` formats on UT99, plus `RealtimeChangeCount` animated texture tracking, `TEXF_P8` masked edge dilation, and `TEXF_BGRA8_LM` bit-7 masking.
- UT99 `zBias` polygon offset for decals and shadows, `PF_FlatShaded` / `PF_Selected` rendering, `Draw2DLine` / `Draw2DPoint` parity, `~/.utpg/System/` Linux config fallback, and bounds-checked UnrealEd hit-picking (`PushHit` / `PopHit`).

### Fixed
- Matched UT99 `SyncViewportBrightness` to stock `Brightness * 2.0` gamma curve (`0.9999` UWindow SSIM, `0.9836–0.9927` 3D demo SSIM).
- Fixed UT99 `MacroTexture` 1X modulation, `PF_Unlit` Gouraud 1X lighting, `PF_Modulated` fog fade-to-0.5, `AlphaBlend` double fog, and `PF_Highlighted` PBR specular alpha fading.
- Expanded UT2004 runtime overlay `UShader` detection (`IsOverlayShader`) for `Transient` and `UFinalBlend`-fallback `Opacity`/`SelfIllumination` overlays.

## [0.3.3] - 2026-12-27

### Added
- Neutral HDR tone mapping (`ToneMap=3`, recommended HDR default) and configurable bloom (`BloomThreshold`, `BloomIntensity`).
- Dedicated `MaterialMode::Projector` with projective `coord.z` UV division, `Gradient` / `GradientMatrix`, and 3D `TexCoord0` streams for `bStaticProjector`.

### Changed
- Batched UT99 Gouraud, Tile, and Complex draws (up to 4.4x faster), added VAO layout caching, triple-buffered dynamic VBO/IBO rings, and selective UBO diffing.

### Fixed
- Published `URenderDevice` capability flags across all UT2004 ABIs (`linux_3374`, `win64_3374`, `win32_3369`) so real-time `ShadowBitmapMaterial` and `BlobShadow` floor projections render natively.
- Preserved `ApplyOverlayMaterial` shaders (`PlayerShieldSh`, `LightningHit`, `LinkHit`, `WeaponUDamageShader`, `PlayerTrans*`) on PBR-overridden meshes with `invariant gl_Position`.
- Fixed UT2004 static BSP lightmaps with `UseStatic=0`, `UColorModifier` / `SetGlobalColor` 2X scaling on DecoLayers, spotlight `LightCone` falloff, `SpecularityMask` / `SelfIlluminationMask` combiner expressions, Linux `D1`/`D0` teardown, UT99 `OneXBlending=False` Gouraud 2X overbright, and Mesa/ACO `isnan()` safety.

## [0.3.2] - 2026-12-26

### Added
- Per-pixel skin masking in packed `_ORM` alpha (`SkinMaskInOrmAlpha`) so bare skin stays matte with `SkinScatter` while armor, visors, and eyes on the same atlas remain glossy.
- Guarded UE2 combiner PBR replacement (`PBRReplaceCombiner`), emissive override and scaling (`EmissiveOverride`, `EmissiveScale`), Fresnel rim lighting (`RimColor`, `RimStrength`, `RimPower`), and cross-texture map aliasing (`NormalFrom`, `OrmFrom`).

### Fixed
- Fixed archive file permissions on Windows DLLs (`0755`) and `.int`/documentation files (`0644`).

## [0.3.1] - 2026-12-26

### Added
- Direct GPU compressed DDS sidecar upload (`BC4`, `BC5`, `BC7`, and multi-mip `DXT1`/`DXT3`/`DXT5` with legacy FourCC and `DX10` extended headers).
- BC5 2-channel normal Z-reconstruction in the PBR fragment shader with zero vendor extensions.
- Single-file packed `_ORM` and `_ORMH` sidecar maps and exact Khronos BC7 mode 0–7 per-texel alpha inspection.
- `scripts/pack_upbr.py` packer for building compressed `.upbr` texture packs with BC5 normals and packed `_ORM`/`_ORMH` maps.

## [0.3.0] - 2026-12-26

### Added
- Split stock and PBR shader pipelines with drop-in `.zip` / `.upbr` sidecar texture packs, high-resolution `_D` diffuse replacement, `_H` Parallax Occlusion Mapping (`POM`, `POMScale`), Kaplanyan-Hill `SpecularAA`, `SkinScatter`, `AmbientIBL`, and 4-tap `BicubicLightmaps`.
- Unclamped `GL_RGBA16F` HDR rendering with ACES (`ToneMap=1`) and AgX (`ToneMap=2`) tone mapping, `Exposure`, linear-space bloom, clean LDR HUD/menu separation, and depth-faded `SoftParticles`.
- Half-res depth-based `GTAO` contact shadows, PBR-gated half-res `SSR` screen-space reflections, HUD-protected `FXAA`, and AMD FidelityFX CAS (`Sharpen`).

### Fixed
- Fixed UT2004 `CT_Color` RGBA vertex streams, sequential multi-stream static mesh UVs, `OB_Translucent`/`OB_Brighten` and `bMasked` blend states, and `LE_Sunlight`/`LE_QuadraticNonIncidence`/`LE_Negative` dynamic lighting.

## [0.2.0] - 2026-12-26

### Added
- Full Unreal Tournament (1999) support across OldUnreal v469f (Linux x64, Windows x64, Windows x86) and Classic Retail v436 (Windows x86), including UWindow menus, WarpZone portals and mirrors (`NearClip`), `PF_Highlighted` and `PF_NoSmooth`, `UpdateTextureRect`, F9 screenshots, and baked-light `TexturesPBR/` sidecars.
- Expanded automated testing: headless OpenGL 4.3+ golden-pixel tests, deterministic parser fuzzing, `glslangValidator` shader verification, ASan/UBSan/LSan, `clang-tidy`, CodeQL, Windows MSVC CI tests, and isolated offscreen game smoke tests.

### Changed
- Lowered minimum GPU requirement from OpenGL 4.5 to OpenGL 4.3+ Core (`#version 430 core`) with zero vendor extensions.

### Fixed
- Fixed 30+ stability and rendering issues across shaders, GL state tracking, sidecar PBR and INI parsing, UT2004 material translation, UT99 adapters, and Win32 WGL/fullscreen handling.

## [0.1.1] - 2026-12-25

### Fixed
- Fixed flat `UCombiner` clamping, alpha-test threshold parity, non-uniform scale normals, two-sided PBR backface orientation, `AlphaModulate` particle fog, offscreen viewport Y-flip, render-target initial clear, `LockScratch` overflow guard, and failed index-buffer draw suppression.
- Fixed terrain mode preservation under emissive/`AlphaCutout` overrides, `ColorModifier` tint isolation, `OpacityModifier` forwarding, `UVertexColor` double-application, and cycle/mip-overflow guards.
- Fixed `DDSD_PITCH` handling, cubemap/volume DDS rejection, UTF-16LE `Materials.ini` parsing, targeted cache eviction, env override whitespace trimming, and `~/.ut2004/System/UT2004.ini` loading on Linux.
- Deferred `Flush`/`FlushResource` without an active GL context and hardened `SetRes` rollback and WGL pixel format validation across Linux, Win64, and Win32 adapters.

## [0.1.0] - 2026-12-25

### Added
- Initial public release of UrGLDrv for Unreal Tournament 2004 across Linux x64 (OldUnreal v3374), Windows x64 (OldUnreal v3374), and Windows x86 (Retail / Steam v3369).
- Stock UT2004 OpenGL Core rendering parity across all 9 game modes, configurable MSAA (`0`/`2`/`4`/`8`), Brightness/Contrast/Gamma grading, optional half-res Gaussian bloom, and drop-in `TexturesPBR/` sidecar maps (`_N`, `_R`, `_S`, `_M`, `_A`, `_E`) without modifying original `.utx` packages.

[0.3.8]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.7...v0.3.8
[0.3.7]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.6...v0.3.7
[0.3.6]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.5...v0.3.6
[0.3.5]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.4...v0.3.5
[0.3.4]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.3...v0.3.4
[0.3.3]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.2...v0.3.3
[0.3.2]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.1...v0.3.2
[0.3.1]: https://github.com/urpackage-org/UrGLDrv/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/urpackage-org/UrGLDrv/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/urpackage-org/UrGLDrv/compare/v0.1.1...v0.2.0
[0.1.1]: https://github.com/urpackage-org/UrGLDrv/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/urpackage-org/UrGLDrv/releases/tag/v0.1.0
