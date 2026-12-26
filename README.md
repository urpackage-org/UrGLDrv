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

### Stock UT2004 Parity
- Full material translation: `UShader`, `UCombiner` (including nested combiner trees), `UFinalBlend`, `UTexModifier` (panners, rotators, oscillated/projected coords, envmaps), `UColorModifier`, `UOpacityModifier`, `UTexture`, `UCubemap`, `UTerrainMaterial`, `UParticleMaterial`, and `UProjectorMaterial`.
- Distance-faded `Detail` textures (`UTexture::Detail` and `UShader::Detail`), distance fog, lightmaps, dynamic lights, stencil shadows/portals, and FBO-backed `ReadPixels` screenshots.
- Built on OpenGL 4.3+ Core with 3 `std140` uniform buffers, dirty-flagged state shadowing, double-buffered dynamic ring buffers, and 8× anisotropic filtering with `-0.5` LOD bias.

### Modern Rendering & Sidecar PBR
- **Zero-cost fast path:** Stock maps with neutral color settings (`0.5 / 0.5 / 1.0`) and no sidecars skip the offscreen FBO and PBR shader branches completely.
- **Post-processing:** Offscreen scene FBO with configurable MSAA (`0`/`2`/`4`/`8`), live UT2004 Brightness/Contrast/Gamma correction, and optional half-res separable Gaussian bloom.
- **Sidecar `TexturesPBR/` loader (maps, terrain, meshes, vehicles, weapons & characters):** Automatically upgrades any `UTexture` across BSP world geometry, multi-layer terrain splats, static meshes, vehicles, weapons, and character packs using external `_N` (normal), `_R` (roughness), `_S` (specular/gloss fallback when `_R` is absent), `_M` (metallic), `_A` (ambient occlusion), and `_E` (emissive) maps in `.dds` or `.tga` format — without modifying original `.utx` packages.
- **Normal mapping & PBR:** Screen-space cotangent-frame normal mapping (both via sidecar `_N` and the UT2004 `DetailScale=1.0` convention), Cook-Torrance GGX specular, normal-perturbed cubemap reflections, per-material `BareSkinMatte` lock, and alpha hair cutout.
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

To turn on MSAA, Bloom, VSync, or tweak anisotropy, add this section to `UrGLDrv.ini` (or `UT2004.ini`) right next to the driver in `System/` (`UrGLDrv.ini` takes priority):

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
```

*(Note: On Linux, `UrGLDrv` reads the install `System/UT2004.ini`, then `~/.ut2004/System/UT2004.ini`, and finally `UrGLDrv.ini` next to `UrGLDrv.so` — later files override earlier ones.)*

### Runtime Environment Variables

These override the INI settings.

| Variable | Default | Description |
| :--- | :---: | :--- |
| `URGL_MSAA` | `0` | MSAA sample count (`0`, `2`, `4`, `8`). |
| `URGL_BLOOM` | `0` | Set to `1` to enable half-resolution Gaussian bloom. |
| `URGL_VSYNC` | `0` | Set to `1` to enable vertical sync. |
| `URGL_ANISOTROPY` | `8` | Anisotropic filtering (`1`–`16`). |
| `URGL_SIDECAR_PBR` | `1` | Set to `0` to ignore `TexturesPBR/` and its material overrides. |
| `URGL_FPS_LOG` | `0` | Set to `1` to log an FPS summary when the renderer shuts down. |
| `URGL_SIDECAR_DIR` | `../TexturesPBR` | Override path to the `TexturesPBR/` sidecar directory. |
| `URGL_GL_DEBUG` | `0` | Set to `1` to enable OpenGL `KHR_debug` error logging in `UT2004.log`. |
| `URGL_DUMP_FRAME` | `0` | Frame index to dump to disk via `ReadPixels` (pair with `URGL_DUMP_PATH`). |

---

## Sidecar `TexturesPBR/` Format

Place sidecar textures in `<UT2004>/TexturesPBR/` (either flat as `<TexName>_N.dds` or organized by package as `<PackageName>/<TexName>_N.dds`):

| Suffix | Channel / Purpose | Supported Formats |
| :--- | :--- | :--- |
| `_N` | Tangent-space normal map | `.dds`, `.tga` |
| `_R` | Roughness (packed into ORM green) | `.dds`, `.tga` |
| `_S` | Specular / gloss, inverted into roughness when there is no `_R` | `.dds`, `.tga` |
| `_M` | Metallic (packed into ORM blue) | `.dds`, `.tga` |
| `_A` | Ambient occlusion (packed into ORM red) | `.dds`, `.tga` |
| `_E` | Emissive map | `.dds`, `.tga` |

Optional per-texture material overrides can be placed in `TexturesPBR/UrGLDrv_Materials.ini` (or `System/UrGLDrv_Materials.ini`):

```ini
[S5BodyDiff]
Roughness=0.55
Metallic=0.0
NormalStrength=1.0
SpecularScale=1.0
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

---

## License

UrGLDrv is licensed under the **Mozilla Public License 2.0 (MPL-2.0)** — see [LICENSE](LICENSE) for full terms. You can freely bundle compiled UrGLDrv binaries with UT2004 or mod packs, while modifications to UrGLDrv's source files remain open-source.

Part of the [urPackage](https://urpackage.net) project.
