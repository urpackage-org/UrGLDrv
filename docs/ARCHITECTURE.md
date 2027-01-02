# UrGLDrv Architecture and Verified ABIs

## Layered design (UT2004 and UT99 across Linux and Windows)

```
src/
├── gl/          # Platform/version-independent C++20 + OpenGL 4.3+ Core
│   ├── frame_timing.h         # Per-frame swap/slow-frame timing helpers
│   ├── gl_loader.{h,cpp}      # Minimal GL 4.3+ proc loader (SDL_GL_GetProcAddress / wglGetProcAddress)
│   ├── gl_types.h             # Shared draw, material, light, and vertex descriptors
│   ├── gl_shaders.{h,cpp}     # GLSL 430 Core shaders (27 stages, 25 linked programs)
│   ├── gl_backend.{h,cpp}     # FBO/MRT targets, MSAA, HDR/tone map, bloom, GTAO, SSR, FXAA/CAS, AMD layout warmup, UBOs, ring buffers
│   ├── sidecar_pbr.{h,cpp}    # TexturesPBR/ loose + .zip/.upbr loader (RFC 1951 Inflate + CRC-32), async worker streaming + UrGLDrv_Materials.ini
│   └── urgl_config.{h,cpp}    # INI + URGL_* environment override parser
└── abi/
    ├── device_lifetime.h      # Thread-local nested DeviceCall lifetime & deferred teardown guards
    ├── linux_frame_dump.h     # Safe O_NOFOLLOW/O_EXCL Linux frame dump helper
    ├── linux_3374/            # UT2004 OldUnreal v3374 Linux x86_64 (Itanium ABI + SDL3 + device_impl.h + material_translate + screenshot.h)
    ├── win64_3374/            # UT2004 OldUnreal v3374 Windows x86_64 (MSVC ABI + WGL)
    ├── win32_3369/            # UT2004 Retail/Steam v3369 Windows x86 (MSVC ABI + WGL + shared win32_platform + win32_mode_select.h)
    ├── ut99_469_linux/        # UT99 OldUnreal v469f Linux x86_64 (Itanium ABI + SDL3 + device_impl.h)
    └── ut99_469_win/          # UT99 OldUnreal v469f Win64/Win32 + Classic Retail v436 Win32 (/DURGL_UT99_436)
```

All seven targets share the same `urgl_core` OpenGL 4.3+ Core backend and `TexturesPBR/` sidecar loader with zero external runtime libraries and zero vendor-specific GL extensions.

## Rendering pipeline (v0.3.8)

### FBO and MRT layout (`UrGLBackend`)

When MSAA, HDR (`ToneMap` or `Bloom`), soft particles, GTAO, SSR, FXAA, CAS, and color grading (`0.5 / 0.5 / 1.0`) are all off, `PrepareSceneTargets()` skips offscreen target creation and draws directly to FBO 0.

When any offscreen stage is active, `CreateSceneTargets()` allocates only the targets needed by the active feature set:

| Target | Attachments / Format | Purpose |
| :--- | :--- | :--- |
| `scene_.fbo` | Color `GL_RGBA16F` (HDR) or `GL_RGBA8` (LDR), optional MRT `COLOR_ATTACHMENT1` `GL_RGB10_A2` (`gbufTex` / `msaaGbufTex` for SSR), `GL_DEPTH24_STENCIL8` RBO (or multisample texture `depthTexMs` when MSAA + depth effects are active) | Primary 3D scene target (single-sampled or MSAA). |
| `scene_.colorOnlyFbo` | `COLOR_ATTACHMENT0` only (`colorRbo` or `colorTex`) | Target for GTAO and SSR apply passes so `gbufTex` can be sampled with zero framebuffer feedback loops. |
| `scene_.resolveFbo`, `scene_.gbufResolveFbo` | Single-sample `colorTex`, single-sample `gbufTex` (`GL_RGB10_A2`) | MSAA resolve targets (color via `BlitFramebuffer`, gbuf exact sample 0 via `post_.ssrResolve`). |
| `depthResolve_` | Single-sample `GL_DEPTH24_STENCIL8` texture (`GL_NONE` color) | Resolved scene depth read by soft particles, GTAO, and SSR (`post_.depthResolve` exact sample 0 on MSAA; `BlitFramebuffer` when single-sampled). |
| `appliedDepth_` | Same as `depthResolve_`, only with GTAO | Scene depth at the previous GTAO pass of the segment. A later pass shades only the pixels whose depth changed since. |
| `gtao_[2]` | Half-res `GL_RG16F` ping-pong (AO + linear depth, nearest) | GTAO horizon trace and 2-pass separable bilateral blur. |
| `gtao_.blockFbo` | `GL_R8`, one pixel per 8x8 screen block | Blocks with a changed depth. A later GTAO pass applies its result only there. |
| `gtao_.markFbo` | `GL_R8`, one pixel per 32x32 screen tile | The same for tiles. A later GTAO pass traces and blurs only in and around them. |
| `ssr_` | Half-res `GL_RGBA16F` | Screen-space reflection ray-march hit buffer. |
| `bloomTargets_[2]` | Half-res `GL_RGBA16F` ping-pong | Bright-pass extraction and separable H/V Gaussian blur (linear HDR when `ToneMap` > 0). |
| `ldr_` | Full-res `GL_RGBA8` | Scratch LDR buffer used between `composite`, `FXAA`, and `CAS`. |
| `ui_` | Full-res `GL_RGBA8` + `GL_DEPTH24_STENCIL8` RBO | LDR UI/HUD target populated by `BeginUiPhase()` so HUD and menus stay un-tonemapped, un-bloomed, and untouched by FXAA/CAS while preserving depth/stencil for 3D menu previews. |
| `readback_` (`hdrFbo`, `ldrFbo`) | Lazily allocated full-res `GL_RGBA16F`/`GL_RGBA8` | Non-destructive mid-frame `ReadPixels()` compositing without mutating live scene or segment state. |
| `copyFbo_` | Full-res color RBO | Saved post-composite copy so `ReadPixels()` works reliably after `SwapBuffers`. |

### Shader stages and linked programs (27 stages, 25 programs)

All shaders compile as strict `#version 430 core` with zero `#extension` directives and are verified offline by `scripts/validate_shaders.py` via Khronos `glslangValidator`.

5 kinds of scene program built from `kVertexShaderSrc` + `kFragmentShaderSrc` with compile-time preprocessor variants:
1. Stock (no defines): lean stock UE1/UE2 shading, combiners, fog, lightmaps, detail maps.
2. Stock + `URGL_SSR`: stock shading with `COLOR_ATTACHMENT1` gbuf zero/mask output for SSR.
3. `URGL_PBR`: screen-space cotangent normals, Cook-Torrance GGX specular, steep POM (`_H`), Kaplanyan-Hill Specular AA, Skin Scatter wrap lighting, Ambient Hemisphere IBL, and normal-perturbed cubemaps.
4. `URGL_PBR` + `URGL_SSR`: PBR shading plus view-space normal/roughness packing into `RGB10_A2` gbuf.
5. `URGL_SOFT`: depth-faded soft particles sampling `depthResolve_.tex`.

Each kind is linked twice (`ShaderPair`). The twin with `URGL_MIX` also evaluates a material's combiner nodes and expression references, and `NeedsMixing()` picks it per draw. That code needs so many registers that one program for everything cost weak GPUs about a quarter of their speed, although only a few materials use it.

14 fullscreen-triangle post-process program kinds sharing `kPostVertexShaderSrc` (15 linked programs validated by `scripts/validate_shaders.py`, which checks `composite` twice — base UT2004 and `URGL_UT99_469` — alongside the 10 scene programs for 25 linked programs total):
- `composite`, `bright`, `blur`
- `gtao`, `gtaoBlur`, `gtaoApply`, `gtaoBlock`, `gtaoMark`
- `depthResolve`
- `ssrResolve`, `ssrTrace`, `ssrApply`
- `fxaa`, `cas`

### `std140` uniform buffer layouts (`src/gl/gl_shaders.h`)

All three UBOs are checked with `static_assert` at compile time and uploaded only when dirty:

- `ViewFogUBO` (224 bytes): `view`, `proj`, `camWorldPos`, `fogParams`, `fogColor`, `viewFlags` (`flipY`, `fogEnabled`, `clipPlaneEnabled`, `hdrScene`), `clipPlane`, and `upDir` (offset 208; `xyz` = lighting-space up vector, `w` = SSR max roughness `0.35`).
- `ObjectLightUBO` (592 bytes): `model`, `ambientColor`, `globalColor`, `lightFlags`, `objectFlags` (offset 112; `x` = lightmap UV slot, `y` = `bicubicLightmaps`), 8 dynamic lights (`lightPos` with the fade constant in `w`, `lightDir` with the spot cutoff in `w`, `lightColor` with the fade slope in `w`, `lightEnabled`, `lightDirectional`), and `lightmapBounds` (offset 576; atlas chart `minUV`/`maxUV` clamp).
- `MaterialUBO` (1216 bytes): 8 texture stage matrices and constant colors, `constantColor`, `colorModTint`, `matParams` (`alphaRef`, `detailScale`, `alphaCutout`, `flipNormalY`), stage metadata flags, `matFlags0..3` (`matFlags3` at offset 736), `pbrParams`, nested combiner AST (`combineOps`, `combineArgs`, `extraConstColors`, `exprRefs`, `combineInfo` at offset 1104), `fxParams` (offset 1120; `POMScale`, UT99 `detailScaleV`, skin wrap, IBL strength), `fxParams2` (offset 1136; `softParticleDepth`, `emissiveScale`), `rimParams` (offset 1152; `rimColor * rimStrength`, `rimPower`), and `charParams0..2` (offset 1168; `EyeProfile`/`EyeAmbientLift`, `HairProfile`/`HairShift`, `Sheen`/`SheenColor`/`SheenRoughness`, `Clearcoat`/`ClearcoatRoughness`).

### Zero-dependency `.zip` / `.upbr` pack loader (`src/gl/sidecar_pbr.{h,cpp}`)

`SidecarStore` indexes `<GameDir>/TexturesPBR/` once per session (and again after `Clear()`), avoiding per-draw filesystem I/O:

- Built-in ZIP reader: self-contained IEEE 802.3 `Crc32`, RFC 1951 `InflateRaw` (Store method 0 and Deflate method 8), and End-of-Central-Directory + Central Directory parser. No `zlib` or `libzip` dependency.
- Safety bounds: rejects ZIP64, symlinks, NUL/control bytes, drive letters, leading slashes, and `..` path traversal; caps Central Directory reads at 16 MB and 16,384 entries per archive, indexed sidecar entries at 8,192, per-INI files at 1 MB, and decoded texture dimensions at 8192x8192 (4096x4096 on 32-bit Windows).
- Layering priority: `.zip`/`.upbr` archives in `TexturesPBR/` scan in alphabetical order so later packs override earlier ones (including per-archive `UrGLDrv_Materials.ini` at the archive root or under `TexturesPBR/`). Loose files in `TexturesPBR/` and loose `UrGLDrv_Materials.ini` files always take highest priority over all packs.
- Channel packing: `_D` replaces diffuse while preserving stock alpha masks (skipping procedural/render-target textures); `_N` uploads tangent-space normals; `_A` (R), `_R` or inverted `_S` (G), `_M` (B), and `_H` (A) pack into a single RGBA8 ORM texture with box-filtered mip chains; `_E` uploads emissive with RGB peak stored in alpha.
- Base `.utx` retention constraint: UE1/UE2 cannot reference `.upbr` packs natively. The engine loads `.utx` objects first and UrGLDrv resolves sidecars at render time by `Package.TexName` (UT2004: `ReadObjectPackageAndName` -> `SidecarStore::Resolve` in `material_translate.cpp`; UT99: `ParseUTextureFullName` -> `SidecarStore::Resolve` in `ApplySidecar`, skipping realtime/parametric textures by flags). Public mod packs must keep real, compressed textures inside `.utx` so multiplayer servers (`ServerPackages`) can ship one network-compatible `.utx` build for both stock-renderer and UrGLDrv players, stock renderers and fallback (`SidecarDiffuse=False` restores `.utx` diffuse; `SidecarPBR=False` alone leaves `_D` active) stay intact, and the engine provides portraits, material trees, clamp modes (on UT2004; caller-supplied on UT99), matching aspect ratios (recommended; `AspectMismatch` logs a warning), and original alpha/cutout masks preserved when `_D` lacks an alpha channel (UT2004 keeps original diffuse if no stage/node can preserve needed alpha; UT99 copies original into stage 1 only when free). Shrunk stub `.utx` textures only make sense in closed UrGLDrv+PBR-only setups (stock clients would see poor stubs) that still preserve names, material trees, portraits, and alpha masks.

### Per-frame pass order and fallback cascade

1. `BeginFrame()`: runs `PrepareSceneTargets()`. On neutral fast-path frames, binds FBO 0 and skips steps 3 to 5.
2. 3D scene rendering: perspective draws run into `scene_.fbo` using the stock, PBR, SSR MRT, or soft-particle shader. Before a soft-particle draw, `PrepareSoftDepth()` lazily calls `ResolveSceneDepth()`. Before a see-through draw that follows solid geometry, `ApplyEffectsBeforeForeground()` runs the GTAO and SSR passes of step 3 early, so that smoke, glass and coronas are neither darkened nor covered by reflections. Solid geometry after that gets a pass of its own that touches only the pixels it changed (at most three early passes per segment).
3. Segment boundary (`Clear` with depth clear, or `BeginUiPhase()`): `FlushSegmentEffects()` checks viewport/projection eligibility (skipping skyboxes, child portals, and partial viewports) and runs `RunSegmentPostPasses()`:
   - `ResolveSceneDepth()` -> single-sample `depthResolve_.tex`.
   - Half-res GTAO trace -> horizontal and vertical bilateral blur in `gtao_[2]` -> full-res multiplicative apply into `scene_.colorOnlyFbo`.
   - MSAA color resolve + sample-0 gbuf resolve (`post_.ssrResolve`) -> half-res SSR trace into `ssr_` -> full-res premultiplied apply into `scene_.colorOnlyFbo`.
   - `ClearSceneGbuf()` so reflection masks never leak across depth-cleared segments.
4. `BeginUiPhase()`: triggered on the first affine/orthographic HUD draw after perspective geometry (or at `EndFrame()` if no HUD draws occurred). Resolves MSAA color, runs optional half-res bloom bright-pass + H/V Gaussian blur (scissored to perspective viewport bounds to prevent letterbox bleed), composites HDR + bloom + Neutral HDR (`ToneMap=3`) / ACES (`1`) / AgX (`2`) tone mapping into LDR, runs optional HUD-protected `FXAA` and `CAS` via `ldr_`, writes the result into `ui_.fbo`, and blits depth/stencil from `scene_.fbo` to `ui_.fbo`. All subsequent HUD and menu draws render directly into `ui_.fbo` in LDR (with `MenuPreviewPBR` studio lighting for 3D Character Select / Player Setup previews in both UT2004 and UT99).
5. `EndFrame()`: applies live Brightness/Contrast/Gamma (including UT99 v469's stock `GammaOffset=0.1` curve) via `GradeTexture(presentFbo, ui_.colorTex)` (or `CompositeFromScene(presentFbo, true)` when `ui_.fbo` is inactive), blits to `copyFbo_` for post-present `ReadPixels()`, and on Linux runs `StretchToWindow()` when fullscreen viewport dimensions are below `SDL_GetWindowSizeInPixels()` (`GL_LINEAR` in UT2004, `GL_NEAREST` in UT99, keeping `SHOT` at render resolution). On Windows with AMD drivers in UT2004, `WarmupVertexLayouts()` primes known vertex-layout/blend/color-mask/target combinations into an empty scissor before the first 3D draw so common driver variant rebuilds happen at load instead of stalling mid-match (unseen custom-map layouts can still compile on first encounter).

If any offscreen framebuffer fails completeness checks in `PrepareSceneTargets()`, UrGLDrv degrades step by step without crashing and caches the failed config so it is not retried every frame:

```
full -> drop SSR -> drop GTAO -> drop soft particles -> drop FXAA/CAS -> drop MSAA -> drop HDR -> direct FBO 0
```

## Verified UT2004 Linux x86_64 OldUnreal v3374 ABI (`include/ue2_abi_3374_linux.h`)

### Object and class layout

- `sizeof(UObject)` = `0x50` (80 bytes)
- `FExec` secondary base inside `USubsystem`/`URenderDevice` starts at offset `+0x50` (8-byte vptr)
- `sizeof(URenderDevice)` = `0xe8` (232 bytes)
- Exported symbols required by `Core.so` (`RenderDevice=UrGLDrv.UrGLRenderDevice`):
  - `GPackageUrGLDrv` (`const wchar_t*` = `L"UrGLDrv"`)
  - `UUrGLRenderDevice::PrivateStaticClass` (`UClass`)
  - `autoclassUUrGLRenderDevice` (`UClass*`)
  - `UUrGLRenderDevice::InternalConstructor(void* X)`
  - `UUrGLRenderDevice::StaticConstructor()`
- The `URenderDevice` vtable is cloned from `Engine.so` (`_ZTV13URenderDevice`) at runtime and slots 29..43 plus the `FExec` thunk are replaced after checking symbol size, slot count, and `FExec` offset.
- `UViewport` vtable slot at `+0x140` returns `SDL_Window*` (SDL3).

### `URenderDevice` vtable layout (slots 0..43 + `FExec` at `+0x50`)

- `[0..28]`: `UObject` (slots 2..27) + `USubsystem::Tick(float)` (slot 28)
- `[29] +0x0e8`: `UBOOL Init()`
- `[30] +0x0f0`: `UBOOL SetRes(UViewport* Viewport, INT NewX, INT NewY, UBOOL Fullscreen, INT ColorBytes, UBOOL bSaveSize)`
- `[31] +0x0f8`: `void Exit(UViewport* Viewport)`
- `[32] +0x100`: `void Flush(UViewport* Viewport)`
- `[33] +0x108`: `void FlushResource(QWORD CacheId)`
- `[34] +0x110`: `UBOOL ResourceCached(QWORD CacheId)`
- `[35] +0x118`: `void UpdateGamma(UViewport* Viewport)`
- `[36] +0x120`: `void RestoreGamma()`
- `[37] +0x128`: `UBOOL Exec(const TCHAR* Cmd, FOutputDevice& Ar)`
- `[38] +0x130`: `FRenderInterface* Lock(UViewport* Viewport, BYTE* HitData, INT* HitSize)`
- `[39] +0x138`: `void Unlock(FRenderInterface* RI)`
- `[40] +0x140`: `void Present(UViewport* Viewport)`
- `[41] +0x148`: `void ReadPixels(UViewport* Viewport, FColor* Pixels, UBOOL Flipped)`
- `[42] +0x150`: `void SetEmulationMode(EHardwareEmulationMode Mode)`
- `[43] +0x158`: `FRenderCaps* GetRenderCaps()`

### `FRenderInterface` vtable layout (slots 2..34)

- `[ 2.. 8]`: `PushState`, `PopState`, `SetRenderTarget`, `SetViewport`, `Clear`, `PushHit`, `PopHit`
- `[ 9..18]`: `SetCullMode`, `SetAmbientLight`, `EnableLighting`, `SetLight`, `SetNPatchTesselation`, `SetDistanceFog`, `SetGlobalColor`, `SetTransform`, `SetMaterial`, `SetStencilOp`
- `[19..25]`: `SetPrecacheMode`, `SetZBias`, `SetVertexStreams`, `SetDynamicStream`, `SetIndexBuffer`, `SetDynamicIndexBuffer`, `DrawPrimitive`
- `[26..34]`: `PixoSetHint`, `PixoResetHint`, `PixoCreateTexture`, `LockDynBuffer`, `UnlockDynBuffer`, `DrawDynQuads`, `DrawQuads`, `IsLightmapping`, `ResolveRenderTarget`

`EnableLighting` gets an `FSphere` by value. On Linux that is a hidden pointer (the engine's class has a copy constructor), on Windows x64 a pointer to a copy, and on Windows x86 the 16 bytes lie on the stack. The sphere belongs to the state that `PushState` and `PopState` save.

## Verified UT2004 Windows ABIs (`win64_3374` and `win32_3369`)

- Layouts and slot numbers are defined in `include/ue2_abi_3374_win64.h`, `include/ue2_abi_3369_win32.h`, and verified by `tests/test_win_abi_layout.cpp`.
- `Core.dll` and `Engine.dll` exports resolve at runtime via `GetProcAddress`, requiring zero engine `.lib` files.
- Static CRT (`/MT`) and reproducible linker output (`/Brepro`) require no Visual C++ Redistributable.
- `win32_3369` (Retail / Steam v3369): `FExec::Exec` receives `this = device + 0x2c`; `FRenderInterface` has 31 slots; `FTexture` has 18 slots; `EnableLighting` takes `FSphere` by value; display mode switching and rollback live in `win32_platform.cpp`.

## Verified UT99 ABIs (`ut99_469_linux` and `ut99_469_win`)

- OldUnreal v469f Linux x64 (`include/ue1_abi_469_linux.h`): clean-room UE1 `URenderDeviceOldUnreal469` adapter over SDL3 and `urgl_core`. Supports `NearClip` WarpZone portals and mirrors via `GL_CLIP_DISTANCE0`, `PF_Highlighted` premultiplied blending, `PF_NoSmooth` nearest-neighbor sampling, `UpdateTextureRect`, F9 `ReadPixels`, and baked-light `TexturesPBR/` normal/ORM PBR shading.
- OldUnreal v469f Windows x64/x86 (`include/ue1_abi_469_win.h`): unified MSVC adapter reusing `win32_platform.{h,cpp}` and runtime `GetProcAddress` resolution. Handles MSVC x64 8-byte-aligned hidden-pointer by-value 16-byte struct parameters (`FPlaneParam`/`FVectorParam`, `alignof == 4`).
- Classic Retail v436 Windows x86 (`/DURGL_UT99_436`): exports inline UTF-16LE `GPackage[]`, inherits `URenderDevice` (`0xbc`/`0xc0`, 53-slot vtable), reads `kViewportColorBytesOffset = 0x78`, and disables `PF_AlphaTexture` so retail `PF_CloudWavy` skies stay opaque.

## Verification and automated testing

- Unit and ABI tests: `ctest` runs 18 tests on Linux (`abi_layout`, `ut99_abi_layout`, `ut99_draw`, `ut2004_device`, `linux_screenshot`, `linux_screenshot_fallback`, `linux_screenshot_stored`, `sidecar_pbr`, `frame_timing`, `config`, `material_translate`, `parser_fuzz`, `gl_backend_headless` [83 GL cases], `present_ut2004`, `present_ut99`, `script_results`, `pack_upbr`, `package_release`). `scripts/test_win.bat` builds and runs 11 tests on MSVC x64 and 14 tests on MSVC x86 (including `test_win_abi_layout`, `test_win_wgl`, `test_win_window`, `test_win_setres`, `test_win_load`, and `test_win_imports`).
- Shader compliance: `scripts/validate_shaders.py` validates all 27 embedded GLSL 430 Core shader stages and all 25 linked programs with Khronos `glslangValidator`.
- Static and dynamic analysis: GitHub Actions CI runs ASan + UBSan + LSan, Mesa `llvmpipe` headless OpenGL + UBSan, parallel `clang-tidy`, CodeQL (`0` open alerts on `master`), and Windows MSVC x64/x86 builds and tests on pushes to `master`/`main` and pull requests.
- Live offscreen smoke suite: `scripts/smoke_test_linux.sh` tests UT2004 (`DM-Rankin`, `ONS-Torlan`) and UT99 (`DM-Deck16][`, `CTF-Coret`, `DM-Fractal`, `CityIntro`) inside `bwrap` read-only sandboxes under `gamescope --backend headless` with `URGL_GL_DEBUG=1`.
