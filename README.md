# UrGLDrv

[![Release v0.2.0](https://img.shields.io/badge/release-v0.2.0-FFB61C?style=flat-square&labelColor=111111)](https://github.com/urpackage-org/UrGLDrv/releases/tag/v0.2.0)
[![Bug Audit CI](https://github.com/urpackage-org/UrGLDrv/actions/workflows/bug-audit-ci.yml/badge.svg)](https://github.com/urpackage-org/UrGLDrv/actions/workflows/bug-audit-ci.yml)
![OpenGL 4.3+ Core](https://img.shields.io/badge/OpenGL-4.3%2B%20Core-26D9B8?style=flat-square&labelColor=111111)
![Games: UT2004 & UT99](https://img.shields.io/badge/games-UT2004%20%26%20UT99-3A7BD5?style=flat-square&labelColor=111111)
[![License: MPL-2.0](https://img.shields.io/badge/license-MPL--2.0-7C8594?style=flat-square&labelColor=111111)](LICENSE)

An open-source **OpenGL 4.3+ Core** render device (`UrGLDrv.UrGLRenderDevice`) for **Unreal Tournament 2004** and **Unreal Tournament (1999)**.

UrGLDrv is a drop-in replacement for stock `OpenGLDrv`. It targets visual parity with stock maps and mods while adding optional modern rendering features (tangent-space normal mapping, Cook-Torrance PBR specular, sidecar `TexturesPBR/` loading, MSAA, shader-based Brightness/Contrast/Gamma, and optional bloom) without modifying `.utx` or `.u` packages, so online checksums stay intact.

> **Status (v0.2.0):**
> - **UT2004:** Live-verified with 0 GL errors on Linux x86_64 (OldUnreal v3374), Windows x86_64 (OldUnreal v3374), and Windows x86 (Retail / Steam v3369).
> - **UT99:** Live-verified with 0 GL errors on OldUnreal v469f (Linux x86_64, Windows x86_64, Windows x86) and Classic Retail v436 (Windows x86), including UWindow menus, WarpZone portals, mirrors, F9 screenshots, and `TexturesPBR/` baked-light PBR.
> - **GPU support:** Requires OpenGL 4.3+ Core (AMD GCN+, NVIDIA GTX 400+, Intel Haswell HD 4200+ / Iris Xe / Arc). Uses standard OpenGL with zero vendor-specific extensions and Khronos `glslangValidator`-verified GLSL 4.30 Core shaders. Live-tested on AMD GPUs (Linux and Windows) and Mesa `llvmpipe`; NVIDIA and Intel feedback is welcome.

---

## Screenshots

All shots below were captured live on Linux x86_64 (`AMD Radeon RX 9070 XT`, `URGL_GL_DEBUG=1`, 0 GL errors) using drop-in `TexturesPBR/` sidecar packs with 4× MSAA and bloom. Stock `.utx` and `.u` files were left untouched.

### UT99 Stock vs UrGLDrv (`CityIntro`)

![UT99 CityIntro Stock vs UrGLDrv v0.2.0](docs/screenshots/ut99-cityintro-stock-vs-pbr.jpg)
*Unreal Tournament (1999) `CityIntro`: stock renderer on the left vs UrGLDrv v0.2.0 with 4× MSAA, bloom, and `TexturesPBR/` sidecar maps on the right.*

### Unreal Tournament 2004: Maps and Characters (1600×900)

![DM-Rankin in UrGLDrv](docs/screenshots/dm-rankin-msaa-bloom.jpg)
*`DM-Rankin` with drop-in `TexturesPBR/` sidecars, 4× MSAA, and half-res Gaussian bloom.*

| ONS-Torlan (`TexturesPBR/` + 4× MSAA + Bloom) | DM-Deck17 (`TexturesPBR/` + 4× MSAA + Bloom) |
| :---: | :---: |
| ![ONS-Torlan](docs/screenshots/ons-torlan.jpg) | ![DM-Deck17](docs/screenshots/dm-deck17-pbr.jpg) |

| Selket: Front (`TexturesPBR/` + Nested Combiner) | Selket: Back (`TexturesPBR/` + `BareSkinMatte=1`) |
| :---: | :---: |
| ![Selket Front](docs/screenshots/selket-pbr-front.jpg) | ![Selket Back](docs/screenshots/selket-pbr-back.jpg) |

### Unreal Tournament (1999): Maps and Characters (1600×900)

![Xan Kriegor in CityIntro Liandri Arena](docs/screenshots/ut99-xan-pbr.jpg)
*Xan Kriegor (`BossSkins`) in the `CityIntro` Liandri Arena with `TexturesPBR/` metallic armor shading, 4× MSAA, and bloom.*

| DM-Deck16][ (`TexturesPBR/` + 4× MSAA + Bloom) | CTF-Face: Facing Worlds (`TexturesPBR/` + 4× MSAA + Bloom) |
| :---: | :---: |
| ![UT99 DM-Deck16 in UrGLDrv](docs/screenshots/ut99-dm-deck16-pbr.jpg) | ![UT99 CTF-Face in UrGLDrv](docs/screenshots/ut99-ctf-face-pbr.jpg) |

| DM-Gothic (`TexturesPBR/` + 4× MSAA + Bloom) | DM-HyperBlast (`TexturesPBR/` + 4× MSAA + Bloom) |
| :---: | :---: |
| ![DM-Gothic](docs/screenshots/ut99-dm-gothic-pbr.jpg) | ![DM-HyperBlast](docs/screenshots/ut99-dm-hyperblast-pbr.jpg) |

---

## Features

### Stock Parity (UT2004 & UT99)
- Full material translation: `UShader`, `UCombiner` (including nested combiner trees), `UFinalBlend`, `UTexModifier` (panners, rotators, oscillated/projected coords, envmaps), `UColorModifier`, `UOpacityModifier`, `UTexture`, `UCubemap`, `UTerrainMaterial`, `UParticleMaterial`, and `UProjectorMaterial`.
- UT2004 renderer parity for `CT_Color` vertex streams, sequential multi-stream static mesh UVs, `OB_Translucent`/`OB_Brighten` and `bMasked` blend state, and `LE_Sunlight`, `LE_QuadraticNonIncidence`, and `LE_Negative` dynamic lighting.
- Distance-faded `Detail` textures (`UTexture::Detail` and `UShader::Detail`), distance fog, lightmaps, dynamic lights, stencil shadows/portals, and FBO-backed `ReadPixels` screenshots.
- Built on OpenGL 4.3+ Core with 3 `std140` uniform buffers, dirty-flagged state shadowing, double-buffered dynamic ring buffers, and 8x anisotropic filtering with `-0.5` LOD bias.

### Modern Rendering & Sidecar PBR (v0.3.0)
- **Zero-cost fast path:** Stock maps with neutral color settings (`0.5 / 0.5 / 1.0`) and no sidecars or post effects skip the offscreen FBO and PBR shader branches completely.
- **HDR pipeline & clean UI separation:** Unclamped `GL_RGBA16F` scene rendering, selectable `ACES` (`ToneMap=1`) and `AgX` (`ToneMap=2`) filmic tone mapping with `Exposure`, linear-space HDR bloom, and separate LDR UI/HUD compositing so menus, crosshairs, and text stay crisp and un-tonemapped.
- **Depth effects, reflections & post AA:** Configurable MSAA (`0`/`2`/`4`/`8`), depth-faded `SoftParticles`, half-res depth-based `GTAO` contact shadows, PBR-gated Screen-Space Reflections (`SSR`), HUD-protected `FXAA`, AMD FidelityFX CAS sharpening (`Sharpen`), and live Brightness/Contrast/Gamma correction.
- **Sidecar `TexturesPBR/` loader & packs:** Loads loose maps or `.zip`/`.upbr` archive packs in `TexturesPBR/` (loose files take priority) without modifying original `.utx` packages. Supports `_D` (high-res diffuse replacement preserving stock alpha masks), `_N` (normal), `_R` (roughness), `_S` (specular/gloss fallback), `_M` (metallic), `_A` (ambient occlusion), `_H` (height for POM), and `_E` (emissive) in `.dds` or `.tga` format.
- **Material & shader upgrades:** Screen-space cotangent normal mapping, Cook-Torrance GGX specular, steep Parallax Occlusion Mapping (`POM`), geometric `SpecularAA`, `SkinScatter` wrap lighting on `BareSkinMatte` surfaces, `AmbientIBL` hemisphere fallback, 4-tap B-spline `BicubicLightmaps` (on single-chart lightmaps), normal-perturbed cubemap reflections, and alpha hair cutout.
- **Drop-in & portable:** Static C/C++ runtime on Windows (`/MT`, no Visual C++ Redistributable required) and Linux (`-static-libstdc++ -static-libgcc`), reproducible stripped release builds, and zero network or telemetry code.

---

## Performance Benchmarks

### Linux x86_64 — AMD Radeon RX 9070 XT (1280×720, `UseVSync=False`, `URGL_GL_DEBUG=0`)

Measured head-to-head with an identical `SDL_GL_SwapWindow` frame counter over a 4-second window after 120 warmup frames:

| Map | Stock `OpenGLDrv.so` | `UrGLDrv` (Fast-Path `0.5/0.5/1.0`) | `UrGLDrv` (Post-Process `0.8/0.7/0.8`) |
| :--- | :---: | :---: | :---: |
| `ONS-Torlan` | 961.6 FPS | **997.5 FPS** (+3.7%) | **998.4 FPS** (+3.8%) |
| `DM-Rankin` | 998.6 FPS | **999.7 FPS** | **999.5 FPS** |

Both fast-path and post-process modes stay pegged at UT2004's ~1000 FPS engine tick ceiling at 1280×720.

### Windows x86_64 — AMD Radeon Integrated Graphics (1280×720, `UseVSync=False`)

Measured live via `URGL_FPS_LOG=1` on OldUnreal UT2004 v3374 (0 GL errors even with a real OpenGL debug context):

| Map | `UrGLDrv` (Fast-Path) | `UrGLDrv` (4× MSAA + Bloom) |
| :--- | :---: | :---: |
| `DM-Rankin` | **197.2 FPS** | **129.0 FPS** |
| `ONS-Torlan` | **132.8 FPS** | **67.5 FPS** |

---

## Building

### Linux x86_64 (OldUnreal v3374)

Requirements: CMake 3.20+, a C++20 compiler (`g++` or `clang++`), and standard Linux headers. No external GL or image libraries are required.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

This produces `build/UrGLDrv.so` (UT2004 v3374), `build/ut99/UrGLDrv.so` (UT99 v469f), and runs the ABI layout, sidecar PBR, and config unit tests.

### Windows x64 & Windows x86 (UT2004 + UT99)

Requirements: Visual Studio 2022 Build Tools (MSVC). No engine `.lib` files or external SDKs are needed — `Core.dll` and `Engine.dll` symbols are resolved at runtime, and the CRT is linked statically (`/MT`).

```bat
:: UT2004 Windows x64 (OldUnreal v3374) — from "x64 Native Tools Command Prompt"
scripts\build_win64.bat

:: UT2004 Windows x86 (Retail v3369) — from "x86 Native Tools Command Prompt"
scripts\build_win32.bat

:: UT99 Windows x64 (OldUnreal v469f) — from "x64 Native Tools Command Prompt"
scripts\build_ut99_win64.bat

:: UT99 Windows x86 (OldUnreal v469f) — from "x86 Native Tools Command Prompt"
scripts\build_ut99_win32.bat

:: UT99 Windows x86 (Classic Retail v436) — from "x86 Native Tools Command Prompt"
scripts\build_ut99_436_win32.bat
```

Outputs `build_win64\UrGLDrv.dll`, `build_win32\UrGLDrv.dll`, `build_ut99_win64\UrGLDrv.dll`, `build_ut99_win32\UrGLDrv.dll`, and `build_ut99_436_win32\UrGLDrv.dll`. CMake with `-A x64` or `-A Win32` is also supported for UT2004.

---

## Quick Start (How to Use)

1. **Pick the right driver for your install:**
   - **UT2004 Windows (OldUnreal v3374 64-bit):** `build_win64\UrGLDrv.dll` + `System/UrGLDrv.int`
   - **UT2004 Windows (Classic Retail / Steam v3369 32-bit):** `build_win32\UrGLDrv.dll` + `System/UrGLDrv.int`
   - **UT2004 Linux (OldUnreal v3374 64-bit):** `build/UrGLDrv.so` + `System/UrGLDrv.int`
   - **UT99 Windows (OldUnreal v469f 64-bit):** `build_ut99_win64\UrGLDrv.dll` + `System/ut99/UrGLDrv.int`
   - **UT99 Windows (OldUnreal v469f 32-bit):** `build_ut99_win32\UrGLDrv.dll` + `System/ut99/UrGLDrv.int`
   - **UT99 Windows (Classic Retail v436 32-bit):** `build_ut99_436_win32\UrGLDrv.dll` + `System/ut99/UrGLDrv.int`
   - **UT99 Linux (OldUnreal v469f 64-bit):** `build/ut99/UrGLDrv.so` + `System/ut99/UrGLDrv.int`
2. **Copy both files into your game's `System/` folder.**
3. **Enable it in your game INI:**
   - **UT2004 (`UT2004.ini`):** under `[Engine.Engine]`, set `RenderDevice=UrGLDrv.UrGLRenderDevice`
   - **UT99 (`UnrealTournament.ini`):** under `[Engine.Engine]`, set `GameRenderDevice=UrGLDrv.UrGLRenderDevice` and `WindowedRenderDevice=UrGLDrv.UrGLRenderDevice`

```ini
[Engine.Engine]
; UT2004:
RenderDevice=UrGLDrv.UrGLRenderDevice
; UT99:
; GameRenderDevice=UrGLDrv.UrGLRenderDevice
; WindowedRenderDevice=UrGLDrv.UrGLRenderDevice
```

4. **Launch UT2004** — that's it! To switch back anytime, just change `RenderDevice=` back to `D3DDrv.D3DRenderDevice` or `OpenGLDrv.OpenGLRenderDevice`.

> **Multiplayer, menu & hybrid laptop notes:**
> - UT2004's in-game Video menu uses a hardcoded renderer list in `GUI2K4.u`, so editing `RenderDevice=` in `UT2004.ini` is the reliable way to enable UrGLDrv. Because UrGLDrv modifies zero `.u` packages, it works on standard and OldUnreal v3374 multiplayer servers out of the box (legacy 2004 AntiTCC servers that enforce a hardcoded renderer whitelist may still require a stock renderer).
> - **Windows laptops (Intel + NVIDIA / AMD hybrid graphics):** Windows often runs classic `UT2004.exe` / `UnrealTournament.exe` on the integrated GPU by default. For maximum performance, add the game `.exe` under **Settings -> System -> Display -> Graphics** and pick **High Performance**.

### Optional Settings (`UrGLDrv.ini` or `UT2004.ini`)

Add this section to `UrGLDrv.ini` (or `UT2004.ini` / `UnrealTournament.ini`) next to the driver in `System/` (`UrGLDrv.ini` takes priority). The values below show every supported key and its default:

```ini
[UrGLDrv.UrGLRenderDevice]
HighDetailActors=True
SuperHighDetailActors=True
DetailTextures=True
MSAA=0
Bloom=False
UseVSync=False
Anisotropy=8
SidecarPBR=True
SidecarDiffuse=True
POM=False
POMScale=0.035
SpecularAA=True
SkinScatter=True
AmbientIBL=False
BicubicLightmaps=True
ToneMap=0
Exposure=1.0
SoftParticles=False
SoftParticleDepth=24.0
GTAO=False
GTAOStrength=0.75
GTAORadius=24.0
SSR=False
SSRStrength=1.0
FXAA=False
Sharpen=0.0
```

*(Note: On Linux, `UrGLDrv` reads the install `System/UT2004.ini`, then `~/.ut2004/System/UT2004.ini`, and finally `UrGLDrv.ini` next to `UrGLDrv.so`. Later files override earlier ones.)*

### Runtime Environment Variables

These override the INI settings.

| Variable | Default | Description |
| :--- | :---: | :--- |
| `URGL_MSAA` | `0` | MSAA sample count (`0`, `2`, `4`, `8`). |
| `URGL_BLOOM` | `0` | Enable half-resolution Gaussian bloom (`1`/`0`; linear HDR when `ToneMap` > 0). |
| `URGL_VSYNC` | `0` | Enable vertical sync (`1`/`0`). |
| `URGL_ANISOTROPY` | `8` | Anisotropic filtering (`1` to `16`). |
| `URGL_SIDECAR_PBR` | `1` | Load `TexturesPBR/` sidecar maps and material overrides (`1`/`0`). |
| `URGL_SIDECAR_DIFFUSE` | `1` | Enable `_D` high-resolution diffuse replacement (`1`/`0`). |
| `URGL_POM` | `0` | Enable Parallax Occlusion Mapping from `_H` height maps (`1`/`0`). |
| `URGL_POM_SCALE` | `0.035` | Parallax occlusion depth scale (`0.0` to `0.1`). |
| `URGL_SPECULAR_AA` | `1` | Enable geometric specular antialiasing (`1`/`0`). |
| `URGL_SKIN_SCATTER` | `1` | Enable wrap subsurface lighting on `BareSkinMatte` materials (`1`/`0`). |
| `URGL_AMBIENT_IBL` | `0` | Enable hemisphere ambient IBL fallback on lit PBR surfaces without cubemaps (`1`/`0`). |
| `URGL_BICUBIC_LIGHTMAPS` | `1` | Enable 4-tap B-spline lightmap filtering on single-chart lightmaps (`1`/`0`). |
| `URGL_TONEMAP` | `0` | HDR tone mapping: `0` (off), `1` (ACES filmic), `2` (AgX). |
| `URGL_EXPOSURE` | `1.0` | Linear exposure multiplier when `ToneMap` is `1` or `2` (`0.1` to `8.0`). |
| `URGL_SOFT_PARTICLES` | `0` | Enable depth-faded soft particle intersections (`1`/`0`). |
| `URGL_SOFT_PARTICLE_DEPTH` | `24.0` | Soft particle fade distance in world/view units (`1.0` to `256.0`). |
| `URGL_GTAO` | `0` | Enable half-resolution depth-based GTAO contact shadows (`1`/`0`). |
| `URGL_GTAO_STRENGTH` | `0.75` | GTAO shadow intensity (`0.0` to `1.5`). |
| `URGL_GTAO_RADIUS` | `24.0` | GTAO sampling radius in world/view units (`1.0` to `256.0`). |
| `URGL_SSR` | `0` | Enable half-resolution Screen-Space Reflections on low-roughness PBR surfaces (`1`/`0`). |
| `URGL_SSR_STRENGTH` | `1.0` | SSR reflection intensity (`0.0` to `1.0`). |
| `URGL_FXAA` | `0` | Enable HUD-protected FXAA (`1`/`0`). |
| `URGL_SHARPEN` | `0.0` | AMD FidelityFX CAS sharpening strength (`0.0` to `1.0`; `0.0` = off). |
| `URGL_FPS_LOG` | `0` | Log an FPS summary when the renderer shuts down (`1`/`0`). |
| `URGL_SIDECAR_DIR` | `../TexturesPBR` | Override path to the `TexturesPBR/` sidecar directory. |
| `URGL_GL_DEBUG` | `0` | Enable OpenGL `KHR_debug` error logging in the game log (`1`/`0`). |
| `URGL_DUMP_FRAME` | `0` | Frame index to dump to disk via `ReadPixels` (pair with `URGL_DUMP_PATH`). |

---

## Sidecar `TexturesPBR/` Format

Place loose sidecar textures or `.zip`/`.upbr` archive packs inside `<GameDir>/TexturesPBR/` (either flat as `<TexName>_N.dds` or organized by package as `<PackageName>/<TexName>_N.dds`). Archive packs load alphabetically so later packs override earlier ones, while loose files and a loose `UrGLDrv_Materials.ini` always override packs:

| Suffix | Channel / Purpose | Supported Formats |
| :--- | :--- | :--- |
| `_D` | High-resolution diffuse replacement (skips procedural/render-target textures; preserves stock alpha masks) | `.dds`, `.tga` |
| `_N` | Tangent-space normal map | `.dds`, `.tga` |
| `_R` | Roughness (packed into ORM green) | `.dds`, `.tga` |
| `_S` | Specular / gloss, inverted into roughness when there is no `_R` | `.dds`, `.tga` |
| `_M` | Metallic (packed into ORM blue) | `.dds`, `.tga` |
| `_A` | Ambient occlusion (packed into ORM red) | `.dds`, `.tga` |
| `_H` | Height map for Parallax Occlusion Mapping (packed into ORM alpha) | `.dds`, `.tga` |
| `_E` | Emissive map | `.dds`, `.tga` |

Optional per-texture material overrides can be placed in `TexturesPBR/UrGLDrv_Materials.ini` (or `System/UrGLDrv_Materials.ini`):

```ini
[S5BodyDiff]
Roughness=0.55
Metallic=0.0
NormalStrength=1.0
SpecularScale=1.0
POMScale=0.035
BareSkinMatte=1
AlphaCutout=0.0
FlipNormalY=0
```

---

## Architecture & Roadmap

UrGLDrv splits its OpenGL 4.3+ Core backend (`src/gl/`) from thin platform/version ABI adapters (`src/abi/`). See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for verified ABI offsets and vtable layouts.

- [x] **Milestone 1 — UT2004 Linux x86_64 (OldUnreal v3374):** Core GL 4.3+ pipeline, stock parity, post-processing, sidecar PBR, normal mapping, nested combiners, and live GPU benchmarks.
- [x] **Milestone 2 — UT2004 Windows x86_64 (OldUnreal v3374):** Thin Win64 ABI + WGL adapter over the shared `src/gl/` core, live-verified on AMD Radeon with 0 GL errors.
- [x] **Milestone 3 — UT2004 Windows x86 (Retail v3369):** Thin Win32 ABI + WGL adapter for classic retail UT2004 installs, live-verified on AMD Radeon with 0 GL errors.
- [x] **Milestone 4 — UT99 Linux x86_64 (OldUnreal v469f):** Clean-room UE1 v469f Linux x64 adapter with portals/mirrors (`NearClip`), `PF_Highlighted`, `UpdateTextureRect`, F9 `ReadPixels`, and baked-light `TexturesPBR/` shading, live-verified with 0 GL errors.
- [x] **Milestone 5 — UT99 Windows (OldUnreal v469f x64/x86 + Classic Retail v436 x86):** Unified MSVC Win64/Win32 WGL adapter over shared `urgl_core`, live-verified on AMD Radeon with 0 GL errors and clean exit across both OldUnreal v469f and Classic Retail v436.
- [ ] **v0.3.0 (Phases 3.1 to 3.4 complete, Phase 3.5 release audit):** UT2004 parity fixes, `.zip`/`.upbr` sidecar packs, `_D` diffuse replacement, `_H` POM, Specular AA, Skin Scatter, Ambient IBL, Bicubic Lightmaps, HDR `GL_RGBA16F` + ACES/AgX tone mapping, clean HUD separation, soft particles, GTAO, SSR, FXAA, and FidelityFX CAS.

---

## License

UrGLDrv is licensed under the **Mozilla Public License 2.0 (MPL-2.0)** — see [LICENSE](LICENSE) for full terms. You can freely bundle compiled UrGLDrv binaries with UT2004 or mod packs, while modifications to UrGLDrv's source files remain open-source.

Part of the [urPackage](https://urpackage.net) project.
