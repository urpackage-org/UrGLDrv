# UrGLDrv

[![Release v0.3.8](https://img.shields.io/badge/release-v0.3.8-FFB61C?style=flat-square&labelColor=111111)](https://github.com/urpackage-org/UrGLDrv/releases)
[![ModDB](https://img.shields.io/badge/ModDB-UrGLDrv-FFB61C?style=flat-square&labelColor=111111)](https://www.moddb.com/games/unreal-tournament-2004/downloads/urgldrv-v036-opengl-43-pbrhdr-renderer-ut2004-ut99)
[![Bug Audit CI](https://github.com/urpackage-org/UrGLDrv/actions/workflows/bug-audit-ci.yml/badge.svg)](https://github.com/urpackage-org/UrGLDrv/actions/workflows/bug-audit-ci.yml)
![OpenGL 4.3+ Core](https://img.shields.io/badge/OpenGL-4.3%2B%20Core-26D9B8?style=flat-square&labelColor=111111)
![Games: UT2004 & UT99](https://img.shields.io/badge/games-UT2004%20%26%20UT99-3A7BD5?style=flat-square&labelColor=111111)
[![License: MPL-2.0](https://img.shields.io/badge/license-MPL--2.0-7C8594?style=flat-square&labelColor=111111)](LICENSE)

An open-source OpenGL 4.3+ Core render device (`UrGLDrv.UrGLRenderDevice`) for Unreal Tournament 2004 and Unreal Tournament (1999).

UrGLDrv drops in next to stock `OpenGLDrv` with zero external libraries and zero vendor-specific GL extensions. It keeps stock visual parity across maps and mods while adding optional modern rendering: split stock and PBR shaders, drop-in `.zip` and `.upbr` PBR texture packs, Parallax Occlusion Mapping, `GL_RGBA16F` HDR with Neutral/ACES/AgX tone mapping, tunable linear bloom, and clean HUD separation, soft particles, GTAO contact shadows, screen-space reflections, FXAA, and AMD FidelityFX CAS sharpening. Original `.utx` and `.u` packages stay untouched, so online checksums remain valid.

## Changes in v0.3.8

On Windows with AMD graphics, UT2004 could freeze in the middle of a match, with or without PBR textures. In two fullscreen `DM-Rankin` matches with a texture pack on our AMD laptop, the longest freeze with v0.3.7 took 2.27 seconds. In two matches with v0.3.8 the longest frame took just under 0.1 seconds. Without a texture pack, v0.3.7 froze for 0.48 seconds in one of two matches, and v0.3.8 had no freeze in two.

UT2004 still pauses for a moment when several bots join at once, because the game loads their files then. With a texture pack, v0.3.8 paused for just under 0.1 seconds in our matches, and for up to 0.14 seconds on the first start after an update from v0.3.7. The stock renderer paused for 0.04 to 0.17 seconds.

The longest freezes most likely came from the AMD driver, which rebuilt a shader the first time something on screen used it in a new way. UT2004 now builds its shaders at startup and, with an AMD driver on Windows, runs through those uses once, out of sight, before it shows the first 3D picture. We recorded what the game drew on all 131 stock maps in its Linux version, and this step covers all of it, except with the new setting `AlphaToCoverage=True`. A custom map or mod can still use something new. Because of this step, the first start takes about half a second longer at the default settings, and 2 to 4 seconds longer with the recommended preset and a texture pack.

UT2004 also loads PBR textures in the background by default. The original texture stays visible while its replacement loads. Set `StreamSidecars=False` under `[UrGLDrv.UrGLRenderDevice]` in `System/UrGLDrv.ini` to load replacements synchronously.

This release also fixes textures that kept an old picture after the game changed them, and fixes shutdown during a resolution change. UT99 v436 no longer crashes when its fullscreen window is closed from outside, as Alt+F4 and the taskbar do, while Bloom, SSR or GTAO is on. We saw and tested this only with an AMD driver. The new setting `AlphaToCoverage=True` smooths cut-out edges such as hair, grates and leaves when MSAA is on.

PBR packs can now describe eyes, hair, cloth and clear coats with `EyeProfile`, `HairProfile`, `Sheen` and `Clearcoat` in `UrGLDrv_Materials.ini`. The studio light for PBR character previews (`MenuPreviewPBR`) now also works in UT99's Player Setup.

On Linux, running fullscreen below your monitor's native resolution now fills the screen instead of sitting in the lower-left corner, matching stock scaling (smooth in UT2004, sharp nearest-neighbor in UT99) while keeping `SHOT` at the game's chosen resolution. UT99 v469 brightness now matches the stock OpenGL curve, including stock's `GammaOffset` of `0.1`, across Linux x64, Win64, and Win32.

> **Previous release results (v0.3.7)**
> - UT2004: live-verified with 0 GL errors across all 3 targets: Linux x86_64 (OldUnreal v3374), Windows x86_64 (OldUnreal v3374), and Windows x86 (Retail / Steam v3369). Replayed next to stock `OpenGLDrv`, 11 scenes reach `0.978–0.999` SSIM (v0.3.6: `0.915–0.991`).
> - UT99: live-verified with 0 GL errors across all 4 targets: OldUnreal v469f (Linux x86_64, Windows x86_64, Windows x86) and Classic Retail v436 (Windows x86), with measured stock renderer parity (`0.9999` SSIM on UWindow, `0.997–0.9996` SSIM across 7 replayed 3D scenes, v0.3.6: `0.971–0.995`; `OneXBlending`, multi-octave `DetailMax`, `MacroTexture` 1X, v469f `RealtimeChangeCount` / v436 `bRealtimeChanged`, `Brightness * 2.0` gamma, `TEXF_BC4`/`BC5`/`BC7`/`R8`/`RG8`/`RGBA8_`, `Draw2DLine`/`Draw2DPoint`, UnrealEd viewport/hit-picking), UWindow menus, WarpZone portals, mirrors, F9 screenshots, and `TexturesPBR/` baked-light PBR with `_E` emissive maps.
> - GPU support: requires OpenGL 4.3+ Core (AMD GCN+, NVIDIA GTX 400+, Intel Haswell HD 4200+ / Iris Xe / Arc). Uses standard OpenGL with zero vendor extensions and Khronos `glslangValidator`-verified GLSL 430 Core shaders (26 stages, 24 linked programs). Live-tested on AMD GPUs (Linux and Windows) and Mesa `llvmpipe`; NVIDIA and Intel feedback is welcome.

## Screenshots

All shots below were captured live at native **4K (`3840x2160`)** on Linux x86_64 (`AMD Radeon RX 9070 XT`, `URGL_GL_DEBUG=1`, 0 GL errors). Every comparison pairs stock `OpenGLDrv` on the left with `UrGLDrv v0.3.4` on the right using drop-in `TexturesPBR/` character and artist-faithful inverse-rendered map packs, Neutral HDR (`ToneMap=3`), 4x MSAA, linear bloom, GTAO, SSR, and FidelityFX CAS. Stock `.utx` and `.u` packages were left untouched. Drag the interactive 4K before/after sliders live on [urpackage.net/#urgldrv](https://urpackage.net/#urgldrv).

### Unreal Tournament 2004: Iconic Characters (4K, Stock vs UrGLDrv v0.3.4)

![UT2004 Akasha and Matrix 4K Stock vs UrGLDrv](docs/screenshots/ut2004-akasha-matrix-4k-sbs.jpg)
*Akasha and Matrix in `DM-Rankin` with both character `.upbr` packs and full map PBR loaded (`2,500` sidecar textures, ~172 FPS at 4K). Left runs stock `OpenGLDrv`; right runs UrGLDrv v0.3.4 with Neutral HDR (`ToneMap=3`), `SkinMaskInOrmAlpha` matte skin, brushed GGX metal, and normal-mapped brick and rafters behind them.*

| Akasha & Matrix (Back, 4K Stock vs UrGLDrv) | Lauren & Reaper (Front, 4K Stock vs UrGLDrv) |
| :---: | :---: |
| ![UT2004 Akasha and Matrix Back 4K](docs/screenshots/ut2004-akasha-matrix-back-4k-sbs.jpg) | ![UT2004 Lauren and Reaper 4K](docs/screenshots/ut2004-reaper-lauren-4k-sbs.jpg) |

### Unreal Tournament 2004: Iconic Maps (4K Full Map PBR, Stock vs UrGLDrv v0.3.4)

![UT2004 DM-Deck17 4K Stock vs UrGLDrv](docs/screenshots/dm-deck17-4k-sbs.jpg)
*`DM-Deck17` at 4K with full map `TexturesPBR/` sidecars: GGX specular reflections across the diamond-plate floor, overhead linear bloom, hazard striping, and zero HUD clutter.*

| DM-Rankin (4K Stock vs UrGLDrv Full Map PBR) | ONS-Torlan (4K Stock vs UrGLDrv Full Map PBR) |
| :---: | :---: |
| ![DM-Rankin 4K](docs/screenshots/dm-rankin-4k-sbs.jpg) | ![ONS-Torlan 4K](docs/screenshots/ons-torlan-4k-sbs.jpg) |

### Unreal Tournament (1999): Iconic Maps and `CityIntro` (4K AI-Upscaled PBR, Stock vs UrGLDrv v0.3.4)

![UT99 CityIntro 4K Stock vs UrGLDrv](docs/screenshots/ut99-cityintro-4k-sbs.jpg)
*Unreal Tournament (1999) `CityIntro` at 4K: stock `OpenGLDrv` on the left vs UrGLDrv v0.3.4 with artist-faithful AI-upscaled `TexturesPBR/` normal and roughness maps, 4x MSAA, bloom, and Neutral HDR on the right.*

| DM-Deck16][ (4K Stock vs UrGLDrv) | CTF-Coret (4K Stock vs UrGLDrv) |
| :---: | :---: |
| ![UT99 DM-Deck16 4K](docs/screenshots/ut99-dm-deck16-4k-sbs.jpg) | ![UT99 CTF-Coret 4K](docs/screenshots/ut99-ctf-coret-4k-sbs.jpg) |

| DM-Gothic (4K Stock vs UrGLDrv) | CTF-Face: Facing Worlds (4K Stock vs UrGLDrv) |
| :---: | :---: |
| ![UT99 DM-Gothic 4K](docs/screenshots/ut99-dm-gothic-4k-sbs.jpg) | ![UT99 CTF-Face 4K](docs/screenshots/ut99-ctf-face-4k-sbs.jpg) |

| DM-HyperBlast (4K Stock vs UrGLDrv) | Liandri Arena (`CityIntro`, 4K Stock vs UrGLDrv) |
| :---: | :---: |
| ![UT99 DM-HyperBlast 4K](docs/screenshots/ut99-dm-hyperblast-4k-sbs.jpg) | ![UT99 Liandri Arena 4K](docs/screenshots/ut99-liandri-arena-4k-sbs.jpg) |

## Features

### Stock parity (UT2004 and UT99)

- Full material translation for `UShader`, `UCombiner` (including nested combiner trees), `UFinalBlend`, `UTexModifier` (panners, rotators, oscillated/projected coords, envmaps), `UColorModifier`, `UOpacityModifier`, `UTexture`, `UCubemap`, `UTerrainMaterial`, `UParticleMaterial`, and `UProjectorMaterial`.
- UT2004 parity for `CT_Color` vertex streams, sequential multi-stream static mesh UVs, `OB_Translucent`/`OB_Brighten` and `bMasked` blend state, and `LE_Sunlight`, `LE_QuadraticNonIncidence`, and `LE_Negative` dynamic lights.
- `Detail` textures (`UTexture::Detail` and `UShader::Detail`; UT99 fades them out with distance like its stock renderers, UT2004 does not), distance fog, lightmaps, dynamic lights, stencil shadows and portals, UT99 WarpZone clip planes, and FBO-backed `ReadPixels` screenshots.
- OpenGL 4.3+ Core pipeline with 3 `std140` uniform buffers, dirty-flagged state shadowing, triple-buffered dynamic ring buffers, and configurable anisotropic filtering (8x default; LOD bias `-0.5` on UT2004 and `0` on UT99, like stock).

### Modern rendering and sidecar PBR (v0.3.0+)

- Split stock vs PBR shaders: stock geometry runs on a lean stock program, and neutral settings (`0.5 / 0.5 / 1.0` with post-processing off) bypass offscreen FBOs entirely.
- Drop-in `.zip` and `.upbr` PBR texture packs with GPU compression: self-contained archive loader (built-in RFC 1951 Inflate + IEEE CRC-32, zero external dependencies) scans `TexturesPBR/` for `.zip`/`.upbr` packs with per-archive `UrGLDrv_Materials.ini`, single-file `_ORM`/`_ORMH` maps, and direct GPU compressed DDS upload (`BC4`/`BC5`/`BC7` and multi-mip `DXT1`/`DXT3`/`DXT5` with full mip chains and BC5 normal Z-reconstruction). Packs load alphabetically so later packs override earlier ones, while loose files and loose `UrGLDrv_Materials.ini` always override packs.
- Surface and lighting upgrades: screen-space cotangent normal mapping, Cook-Torrance GGX specular, steep Parallax Occlusion Mapping (`POM`, `POMScale`), Kaplanyan-Hill geometric specular antialiasing (`SpecularAA`), soft skin wrap lighting on `BareSkinMatte=1` materials (`SkinScatter`), hemisphere ambient IBL fallback (`AmbientIBL`), smooth 4-tap cubic B-spline lightmaps on UT99 (`BicubicLightmaps`), normal-perturbed cubemap reflections, and alpha hair cutout.
- True `GL_RGBA16F` HDR and clean HUD separation: unclamped 3D scene rendering, linear-space half-res Gaussian bloom (`Bloom`, `BloomThreshold`, `BloomIntensity`), selectable Neutral HDR (`ToneMap=3`), ACES (`ToneMap=1`), and AgX (`ToneMap=2`) tone mapping with `Exposure`, and a separate LDR UI/HUD phase so menus, crosshairs, and HUD text never get bloomed, tone-mapped, or blurred.
- Depth effects, reflections, and post-process AA: configurable MSAA (`0`/`2`/`4`/`8`), depth-faded `SoftParticles` (`SoftParticleDepth`), half-res depth-based `GTAO` contact shadows (`GTAOStrength`, `GTAORadius`), half-res Screen-Space Reflections on low-roughness PBR surfaces (`SSR`, `SSRStrength`), HUD-protected `FXAA`, AMD FidelityFX CAS sharpening (`Sharpen`), and live Brightness/Contrast/Gamma grading.
- Portable drop-in binaries: static C/C++ runtime on Windows (`/MT`, no Visual C++ Redistributable needed) and Linux (`-static-libstdc++ -static-libgcc`), reproducible stripped builds, and zero network or telemetry code.

## Performance benchmarks

### Linux x86_64, v0.3.7

Milliseconds per picture, so less is better. The test stands at five fixed spots of each map without bots and takes the time at every buffer swap, without vsync and without the game's frame cap. Each number is the median of the quieter run. Stock is the `OpenGLDrv` of OldUnreal UT2004 v3374 and UT99 v469f. "All effects" means 4x MSAA, ACES HDR, bloom, GTAO, SSR, soft particles, sharpening and 16x anisotropic filtering, without a texture pack.

AMD Radeon 610M, the small graphics part inside a desktop Ryzen processor, at 1280x720:

| Map | Stock `OpenGLDrv` | v0.3.6 | v0.3.7 | v0.3.7, all effects |
| :--- | :---: | :---: | :---: | :---: |
| UT2004 `DM-Rankin` | 1.29 | 4.86 | 4.60 | 10.8 |
| UT2004 `ONS-Torlan` | 1.33 | 5.96 | 5.25 | 10.4 |
| UT2004 `DM-Antalus` | 1.18 | 4.98 | 4.52 | 10.3 |
| UT99 `DM-Deck16][` | 1.50 | 2.05 | 1.98 | 6.62 |
| UT99 `CTF-Coret` | 1.66 | 1.56 | 1.56 | 6.29 |
| UT99 `DM-Gothic` | 1.58 | 1.50 | 1.49 | 6.39 |

- On a weak card the stock renderer of UT2004 is still much quicker. v0.3.7 needs 5 to 12 % less time than v0.3.6 there, and up to 6 % more with all effects.
- In matches with 16 bots on that card, the normal picture needs 2 to 13 % less time than in v0.3.6. All effects together take as long as before on `ONS-Torlan`, 8 to 13 % more on `DM-Antalus` and `DM-Rankin`, and 21 % more on `DM-Deck17`. Smoke and glass between moving players split the contact shadows into up to four rounds per picture there.
- In UT99, UrGLDrv is about 6 % quicker than stock on two of the three maps and about a third slower on `DM-Deck16][`.
- On a Radeon RX 9070 XT at 4K, the three UT2004 maps take the same time as in v0.3.6 or up to 6 % less. With all effects they run at 260 to 280 pictures per second. That is 12 to 13 % slower than v0.3.6 on two maps and 3 % quicker on the third: contact shadows and reflections no longer darken or cover smoke and glass, and that takes extra work.
- Per picture, the game's main thread has 6 to 22 % less work than with the stock renderer in UT2004, and 21 to 45 % more in UT99.

### Windows x86_64, AMD Radeon Integrated Graphics (1280x720, `UseVSync=False`)

Measured live via `URGL_FPS_LOG=1` on OldUnreal UT2004 v3374 (0 GL errors with a live OpenGL debug context):

| Map | `UrGLDrv v0.3.3` (Fast-Path) | `UrGLDrv v0.3.3` (Modern Visuals: 4x MSAA + Neutral HDR + Bloom) |
| :--- | :---: | :---: |
| `DM-Rankin` | **242.7 FPS** | **110.2 FPS** |
| `ONS-Torlan` (measured with v0.3.0, without HDR) | **132.8 FPS** | **67.5 FPS** |

## Building

### Linux x86_64 (UT2004 v3374 and UT99 v469f)

Requirements: CMake 3.20+, a C++20 compiler (`g++` or `clang++`), and standard Linux headers. No external GL, compression, or image libraries are required.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

This builds `build/UrGLDrv.so` (UT2004 v3374), `build/ut99/UrGLDrv.so` (UT99 v469f), and runs the unit tests: ABI layouts, both render devices against a fake OpenGL, texture packs, settings, material translation, damaged files, real pictures from the OpenGL backend, and the scripts (these need Python with Pillow and NumPy).

### Windows x64 and Windows x86 (UT2004 and UT99)

Requirements: Visual Studio 2022 Build Tools (MSVC). No engine `.lib` files or external SDKs are needed: `Core.dll` and `Engine.dll` symbols resolve at runtime, and the CRT links statically (`/MT`).

```bat
:: UT2004 Windows x64 (OldUnreal v3374) - from "x64 Native Tools Command Prompt"
scripts\build_win64.bat

:: UT2004 Windows x86 (Retail v3369) - from "x86 Native Tools Command Prompt"
scripts\build_win32.bat

:: UT99 Windows x64 (OldUnreal v469f) - from "x64 Native Tools Command Prompt"
scripts\build_ut99_win64.bat

:: UT99 Windows x86 (OldUnreal v469f) - from "x86 Native Tools Command Prompt"
scripts\build_ut99_win32.bat

:: UT99 Windows x86 (Classic Retail v436) - from "x86 Native Tools Command Prompt"
scripts\build_ut99_436_win32.bat
```

This outputs `build_win64\UrGLDrv.dll`, `build_win32\UrGLDrv.dll`, `build_ut99_win64\UrGLDrv.dll`, `build_ut99_win32\UrGLDrv.dll`, and `build_ut99_436_win32\UrGLDrv.dll`. CMake with `-A x64` or `-A Win32` is also supported for UT2004.

## Quick start

1. Get the file for your game from the [releases page](https://github.com/urpackage-org/UrGLDrv/releases). Every download holds a driver with the same name, but each one only works in its own game:

   | Your game | Download ends in | If you build it yourself |
   | :--- | :--- | :--- |
   | UT2004 v3374 (OldUnreal), 64-bit Windows | `ut2004-win64-v3374.zip` | `build_win64\UrGLDrv.dll` |
   | UT2004 v3369 (retail, Steam), 32-bit Windows | `ut2004-win32-v3369.zip` | `build_win32\UrGLDrv.dll` |
   | UT2004 v3374 (OldUnreal), 64-bit Linux | `ut2004-linux-x64-v3374.tar.gz` | `build/UrGLDrv.so` |
   | UT99 v469f (OldUnreal), 64-bit Windows | `ut99-win64-v469f.zip` | `build_ut99_win64\UrGLDrv.dll` |
   | UT99 v469f (OldUnreal), 32-bit Windows | `ut99-win32-v469f.zip` | `build_ut99_win32\UrGLDrv.dll` |
   | UT99 v436 (retail, Steam), 32-bit Windows | `ut99-win32-v436.zip` | `build_ut99_436_win32\UrGLDrv.dll` |
   | UT99 v469f (OldUnreal), 64-bit Linux | `ut99-linux-x64-v469f.tar.gz` | `build/ut99/UrGLDrv.so` |

   Not sure which one you have? Start the game once and open `UT2004.log` or `UnrealTournament.log` in its `System` folder. The line `Init: Version:` shows the version. UT99 v469f exists as a 32-bit and a 64-bit Windows game, and both use the `System` folder. The line `Init: Memory total:` tells them apart: `Virt=4095M` or less means 32-bit, and a much longer number such as `Virt=134217727M` means 64-bit.

   Both Linux versions need glibc 2.38 or newer, like v0.3.7 (`ldd --version` shows yours). Ubuntu 22.04, Linux Mint 21, Debian 12 and RHEL 9 are too old and cannot load the driver. Ubuntu 24.04, Debian 13 and Fedora 40 are new enough.
2. Copy the driver and `UrGLDrv.int` into your game's `System/` folder. If you built the driver yourself, take `System/UrGLDrv.int` for UT2004 and `System/ut99/UrGLDrv.int` for UT99.
3. Open your game INI and write down the old value. Then enable the driver:
   - UT2004 (`UT2004.ini`): under `[Engine.Engine]`, set `RenderDevice=UrGLDrv.UrGLRenderDevice`
   - UT99 (`UnrealTournament.ini`): under `[Engine.Engine]`, set `GameRenderDevice=UrGLDrv.UrGLRenderDevice` and `WindowedRenderDevice=UrGLDrv.UrGLRenderDevice`

```ini
[Engine.Engine]
; UT2004:
RenderDevice=UrGLDrv.UrGLRenderDevice
; UT99:
; GameRenderDevice=UrGLDrv.UrGLRenderDevice
; WindowedRenderDevice=UrGLDrv.UrGLRenderDevice
```

4. Launch the game.

### Remove UrGLDrv

1. Close the game.
2. Put the old value back in the same INI, for example `D3DDrv.D3DRenderDevice` or `OpenGLDrv.OpenGLRenderDevice`. UT99 has two of these lines.
3. Delete the driver, `UrGLDrv.int` and, if there is one, `UrGLDrv.ini` from the `System` folder. On Linux, `UrGLDrv.ini` can also be in `~/.ut2004/System/` or `~/.utpg/System/`.

If you have added lines of your own under `[UrGLDrv.UrGLRenderDevice]` in `UT2004.ini` or `UnrealTournament.ini`, they stay there and do no harm.

### If UrGLDrv does not load

UT99 v469f then starts with its software renderer. UT99 v436 and UT2004 stop with an error message. Search the game's log for `UrGLDrv`:

- `Can't find file for package UrGLDrv` or `Load failed: 193` (`not a valid Win32 application`): the driver is not in the `System` folder, the download was damaged, or a 32-bit driver sits in a 64-bit game or the other way round. Compare your game with the table above and download the matching file again.
- `this UrGLDrv.dll is made for ... and does not fit this game`: the driver belongs to another game or another version. Take the one from the table.

### If UT2004 shows only part of the picture

When Windows scales your screen above 100 percent, UT2004's window comes out at the wrong size and you see only part of the picture. The stock OpenGL renderer does the same, so the problem comes from the game. You can check the scale in Windows under Settings -> System -> Display. To fix it:

1. Right-click `UT2004.exe` in the game's `System` folder and choose Properties.
2. Open the Compatibility tab and click "Change high DPI settings".
3. Tick "Override high DPI scaling behavior" and choose "Application".
4. Click OK in both windows and start the game again.

On a 1920x1200 screen at 150 percent, the window measured 1950x1230 without this setting and 1920x1200 with it. We have only tested this with UT2004.

### If UT2004 takes long to start

On Windows with an AMD driver, UT2004 draws everything it may need once, out of sight, before it shows the first 3D picture: each vertex format with each blending mode and color mask. This gives the driver a chance to finish shader work that would otherwise interrupt play. It happens at every start, with or without a texture pack, and takes longest when the shader cache is empty. With the recommended preset and a pack, the 64-bit game then showed its first picture after 10.7 and 12.9 seconds on our laptop, and a later start took 2.5 seconds. The log of the 32-bit game shows about 20 and 22 seconds for starting up and preparing meshes on a first start.

After you change effects such as HDR, MSAA or reflections, the next start can take longer than a first start, once per change. In our test program it took 5 to 9 seconds longer than a start with an empty shader cache.

> **Multiplayer, menu, and hybrid laptop notes:**
> - UT2004's in-game Video menu uses a hardcoded renderer list in `GUI2K4.u`, so editing `RenderDevice=` in `UT2004.ini` is the reliable way to enable UrGLDrv. UrGLDrv changes no `.u` packages, so it should also work on standard and OldUnreal v3374 servers, but we have not tested online play. Old servers with the AntiTCC anti-cheat may accept only stock renderers.
> - Windows laptops (Intel + NVIDIA / AMD hybrid graphics): Windows often launches classic `UT2004.exe` and `UnrealTournament.exe` on the integrated GPU. For full performance, add the game `.exe` under Settings -> System -> Display -> Graphics and pick High Performance.

## Configuration

Settings live under `[UrGLDrv.UrGLRenderDevice]` in `UrGLDrv.ini` (or the game's own `UT2004.ini` / `UnrealTournament.ini`). Load order from lowest to highest priority:

**UT2004**

1. `System/UT2004.ini` (next to the driver or working directory)
2. `~/.ut2004/System/UT2004.ini` (Linux only)
3. `System/UrGLDrv.ini` (next to the driver or working directory)
4. `~/.ut2004/System/UrGLDrv.ini` (Linux only)
5. `URGL_*` environment variables

**UT99**

1. `System/UnrealTournament.ini`, then `System/UrGLDrv.ini` (next to the driver)
2. The same two files in the working directory, if that is a different folder
3. `~/.utpg/System/UnrealTournament.ini`, then `~/.utpg/System/UrGLDrv.ini` (Linux only)
4. `URGL_*` environment variables

### Recommended Modern Visuals preset

Copy this into `System/UrGLDrv.ini` for a balanced modern look with Neutral HDR tone mapping (`ToneMap=3`), tunable bloom, clean HUD separation, soft particles, contact shadows, and subtle sharpening:

```ini
[UrGLDrv.UrGLRenderDevice]
MSAA=4
Anisotropy=16
SidecarPBR=True
SidecarDiffuse=True
StreamSidecars=True
POM=True
POMScale=0.035
SpecularAA=True
SkinScatter=True
AmbientIBL=True
BicubicLightmaps=True
ToneMap=3
Exposure=1.0
Bloom=True
BloomThreshold=0.8
BloomIntensity=0.5
SoftParticles=True
SoftParticleDepth=24.0
GTAO=True
GTAOStrength=0.75
GTAORadius=24.0
SSR=True
SSRStrength=0.85
FXAA=False
Sharpen=0.25
```

`ToneMap=3` (Neutral HDR) is the recommended HDR default for stock-matched midtones with smooth highlight rolloff; use `ToneMap=1` (ACES) or `ToneMap=2` (AgX) for filmic curves, or set `MSAA=0` and `FXAA=True` on lighter GPUs.

### All configuration keys (`src/gl/urgl_config.h`)

| INI Key | Environment Variable | Default | Range / Notes |
| :--- | :--- | :---: | :--- |
| `MSAA` | `URGL_MSAA` | `0` | `0`, `2`, `4`, `8` (MSAA sample count). |
| `Bloom` | `URGL_BLOOM` | `False` | `True`/`False` (half-res Gaussian bloom; runs in linear HDR when `ToneMap` > 0). |
| `BloomThreshold` | `URGL_BLOOM_THRESHOLD` | `0.8` | `0.0` to `16.0` (bright-pass threshold for bloom extraction). |
| `BloomIntensity` | `URGL_BLOOM_INTENSITY` | `0.5` | `0.0` to `4.0` (additive bloom strength). |
| `UseVSync` | `URGL_VSYNC` | `False` | `True`/`False` (vertical sync). |
| `Anisotropy` | `URGL_ANISOTROPY` | `8` | `1` to `16` (anisotropic filtering, clamped to driver max). |
| `SidecarPBR` | `URGL_SIDECAR_PBR` | `True` | `True`/`False` (load `TexturesPBR/` sidecars, `.zip`/`.upbr` packs, and `UrGLDrv_Materials.ini`). |
| `StreamSidecars` | `URGL_STREAM_SIDECARS` | `True` | UT2004 loads sidecars in the background and uploads up to 1 MiB each time the engine locks the renderer, usually once per frame. With buffer storage support, the driver keeps three 1 MiB upload buffers mapped and skips busy buffers. Older drivers use temporary mappings. Stock textures stay visible until the material is ready. Set to `False` for synchronous loading. |
| `SidecarDiffuse` | `URGL_SIDECAR_DIFFUSE` | `True` | `True`/`False` (enable `_D` high-resolution diffuse replacement; preserves stock alpha/mask). |
| `MenuPreviewPBR` | `URGL_MENU_PREVIEW_PBR` | `True` | `True`/`False` (camera-relative 3-point studio PBR lighting for 3D UI/menu previews in UT2004 Character Select and UT99 Player Setup). |
| `AlphaToCoverage` | `URGL_ALPHA_TO_COVERAGE` | `False` | `True`/`False` (smooth MSAA alpha-to-coverage edges on hair, grates, and foliage cutouts when `MSAA` >= 2). |
| `POM` | `URGL_POM` | `False` | `True`/`False` (Parallax Occlusion Mapping from `_H` height maps). |
| `POMScale` | `URGL_POM_SCALE` | `0.035` | `0.0` to `0.1` (parallax depth scale). |
| `SpecularAA` | `URGL_SPECULAR_AA` | `True` | `True`/`False` (Kaplanyan-Hill geometric specular antialiasing). |
| `SkinScatter` | `URGL_SKIN_SCATTER` | `True` | `True`/`False` (soft skin wrap lighting on `BareSkinMatte=1` surfaces). |
| `AmbientIBL` | `URGL_AMBIENT_IBL` | `False` | `True`/`False` (hemisphere ambient IBL fallback on lit PBR surfaces without cubemaps). |
| `BicubicLightmaps` | `URGL_BICUBIC_LIGHTMAPS` | `True` | `True`/`False` (UT99 only: 4-tap cubic B-spline lightmap filtering. UT2004 keeps many lightmaps on one page, so it stays off there). |
| `ToneMap` | `URGL_TONEMAP` | `0` | `0` (off), `1` (ACES filmic), `2` (AgX minimal fit), `3` (Neutral HDR; recommended default for HDR). Enables `GL_RGBA16F` HDR scene + clean HUD separation. |
| `Exposure` | `URGL_EXPOSURE` | `1.0` | `0.1` to `8.0` (linear exposure multiplier when `ToneMap` > 0). |
| `SoftParticles` | `URGL_SOFT_PARTICLES` | `False` | `True`/`False` (depth-faded soft particle intersections). |
| `SoftParticleDepth` | `URGL_SOFT_PARTICLE_DEPTH` | `24.0` | `1.0` to `256.0` (fade distance in world/view units). |
| `GTAO` | `URGL_GTAO` | `False` | `True`/`False` (half-res depth-based GTAO contact shadows). |
| `GTAOStrength` | `URGL_GTAO_STRENGTH` | `0.75` | `0.0` to `1.5` (contact shadow intensity). |
| `GTAORadius` | `URGL_GTAO_RADIUS` | `24.0` | `1.0` to `256.0` (sampling radius in world/view units). |
| `SSR` | `URGL_SSR` | `False` | `True`/`False` (half-res Screen-Space Reflections on low-roughness PBR surfaces via optional MRT gbuf). |
| `SSRStrength` | `URGL_SSR_STRENGTH` | `1.0` | `0.0` to `1.0` (reflection intensity). |
| `FXAA` | `URGL_FXAA` | `False` | `True`/`False` (HUD-protected FXAA). |
| `Sharpen` | `URGL_SHARPEN` | `0.0` | `0.0` to `1.0` (AMD FidelityFX CAS strength; `0.0` = off). |
| `OneXBlending` | `URGL_ONE_X_BLENDING` | `False` | `True`/`False` (UT99 1X lightmap/Gouraud blending without 2X overbright). |
| `DetailMax` | `URGL_DETAIL_MAX` | `2` | `1` to `3` (UT99 multi-octave `DetailTexture` cascade depth). |
| `ShaderAlphaHUD` | `URGL_SHADER_ALPHA_HUD` | v469: `True`, v436: `False` | `True`/`False` (UT99: see-through HUD pictures cover the scenery behind them instead of washing out over bright places, like the v469 OpenGL renderer). |

The games also read a few renderer options themselves. Those go under `[UrGLDrv.UrGLRenderDevice]` in the game's own INI (not `UrGLDrv.ini`) and are on unless you set them to `False`:

- UT2004 (`UT2004.ini`): `HighDetailActors`, `SuperHighDetailActors`, `DetailTextures`
- UT99 (`UnrealTournament.ini`): `VolumetricLighting`, `ShinySurfaces`, `Coronas`, `HighDetailActors`, `DetailTextures`

Up to v0.3.6, UT99 and the Linux version of UT2004 kept them in `UrGLDrv.ini`. If you had changed them there, set them once more after the update.

### Diagnostic and path environment variables

| Variable | Default | Description |
| :--- | :---: | :--- |
| `URGL_SIDECAR_DIR` | `../TexturesPBR` | Override path to the `TexturesPBR/` sidecar directory. |
| `URGL_GL_DEBUG` | `0` | Enable OpenGL `KHR_debug` error logging in the game log (`1`/`0`). |
| `URGL_FPS_LOG` | `0` | Log an FPS summary when the renderer shuts down (`1`/`0`). |
| `URGL_DUMP_PATH` | unset | Save one frame as a PPM image. Leave unset to disable. On Linux, choose a new filename in an existing directory. Use an absolute or relative path without symlinks or parent (`..`) components. |
| `URGL_DUMP_FRAME` | `90` | Which frame `URGL_DUMP_PATH` saves, counted from the start of the game. |
| `URGL_SHOT_DIR` | unset | Only for UT2004 on Linux with SDL 3.4 or newer: the absolute path of an existing folder where the `SHOT` command saves its PNG pictures. |
| `URGL_TRACE_DRAWS` | `0` | Log draw calls on frame `URGL_TRACE_FRAME` (default `30`) for debugging (`1`/`0`). |

## Sidecar `TexturesPBR/` format and packs

Place loose sidecar textures or `.zip`/`.upbr` archive packs inside `<GameDir>/TexturesPBR/`, either flat (`<TexName>_N.dds`) or grouped by package (`<PackageName>/<TexName>_N.dds`). Archive entries may optionally sit inside a leading `TexturesPBR/` folder.

With PBR on and sidecars present, UT2004 also builds the PBR shaders at startup, so it starts a little later. The original textures can appear for a moment when you enter a map or see a new material. UT99 loads its sidecars as before.

Packs load in alphabetical order so later packs override earlier ones. Each pack can ship its own `UrGLDrv_Materials.ini` at the archive root (or under `TexturesPBR/UrGLDrv_Materials.ini`). Loose texture files and loose `UrGLDrv_Materials.ini` files always take priority over packs.

| Suffix | Channel / Purpose | Supported Formats |
| :--- | :--- | :--- |
| `_D` | High-resolution diffuse replacement (skips procedural/render-target textures; preserves stock alpha/mask) | `.dds` (DXT1/3/5, BC4, BC7, raw), `.tga` |
| `_N` | Tangent-space normal map (BC5 2-channel RG reconstructs Z in shader) | `.dds` (BC5, BC7, DXT1/3/5, raw), `.tga` |
| `_ORM` | Single-file packed AO (R), Roughness (G), Metallic (B), optional Height or per-pixel Skin Mask (A) | `.dds` (BC7, DXT1/3/5, raw), `.tga` |
| `_ORMH` | Single-file packed AO (R), Roughness (G), Metallic (B), Height (A) | `.dds` (BC7, DXT1/3/5, raw), `.tga` |
| `_A` | Ambient occlusion (packed into ORM red) | `.dds` (BC4, DXT1/3/5, raw), `.tga` |
| `_R` | Roughness (packed into ORM green) | `.dds` (BC4, DXT1/3/5, raw), `.tga` |
| `_M` | Metallic (packed into ORM blue) | `.dds` (BC4, DXT1/3/5, raw), `.tga` |
| `_S` | Specular / gloss, inverted into roughness only when no `_R` map exists | `.dds` (BC4, DXT1/3/5, raw), `.tga` |
| `_H` | Height map for Parallax Occlusion Mapping (packed into ORM alpha) | `.dds` (BC4, DXT1/3/5, raw), `.tga` |
| `_E` | Emissive map (BC7 uses alpha mask; DXT/TGA derive mask from RGB peak) | `.dds` (BC7, DXT1/3/5, raw), `.tga` |

Compressed DDS files (`BC4`/`BC5`/`BC7` and multi-mip `DXT1`/`DXT3`/`DXT5`, legacy FourCC or `DX10` extended headers) upload directly to the GPU with their full mip chain. They need a quarter to an eighth of the GPU memory of uncompressed textures. Use `python3 scripts/pack_upbr.py <TexturesPBR_dir> -o <pack.upbr>` to convert a loose PBR folder into a compressed `.upbr` pack with BC5 normals and packed `_ORM`/`_ORMH` maps.

The packer writes DXT1 for opaque diffuse and RGB `_ORM` maps, and DXT5 for alpha-bearing diffuse, emissive, and `_ORMH` maps. Supply height as a separate `_H` map or as alpha in an explicit `_ORMH` source. For a skin mask in `_ORM` alpha, set `SkinMaskInOrmAlpha=True` in the input folder's `UrGLDrv_Materials.ini`. Use `[TexName]` for flat input or `[Package.TexName]` for a package-specific override in its subfolder. The packer preserves that alpha using DXT5. It scales high-depth grayscale samples from 0–65535 to 0–255.

> **Why base `.utx` files still need real textures:** `.upbr` packs are optional sidecars, not replacements for `.utx` contents. Unreal Engine 1 and 2 cannot reference `.upbr` packs directly; the game loads `.utx` packages first and UrGLDrv swaps textures by `Package.TexName` at render time. Keeping real, DXT-compressed textures in `.utx` keeps a single network-compatible `.utx` package build for stock and UrGLDrv players on multiplayer servers (`ServerPackages`), keeps characters looking right on stock renderers (`OpenGLDrv`/`D3DDrv`/`D3D9Drv`) and when `SidecarDiffuse=False` (or both `SidecarPBR=False` and `SidecarDiffuse=False` for full fallback), and supplies engine-loaded portraits, material trees, clamp modes, matching aspect ratios (recommended; `AspectMismatch` logs a warning), and original cutout/alpha masks whenever an opaque `_D` sidecar has no alpha channel. Shrunk stub `.utx` textures only make sense in a private UrGLDrv+PBR-only setup (stock-renderer clients would see the poor stubs) and still need valid names, material trees, portraits, and alpha masks.

Optional per-texture overrides go in `TexturesPBR/UrGLDrv_Materials.ini` (or `System/UrGLDrv_Materials.ini`), keyed by `[TexName]` or `[Package.TexName]`:

```ini
[S5BodyDiff]
Roughness=0.55
Metallic=0.0
NormalStrength=1.0
SpecularScale=1.0
POMScale=0.035
BareSkinMatte=1
SkinMaskInOrmAlpha=0
AlphaCutout=0.0
FlipNormalY=0
PBRReplaceCombiner=0
EmissiveOverride=0
EmissiveScale=1.0
RimColor=0.0,0.0,0.0
RimStrength=0.0
RimPower=3.0
EyeProfile=0
; EyeAmbientLift=0.22
HairProfile=0
HairShift=0.15
Sheen=0.0
SheenColor=1.0,1.0,1.0
SheenRoughness=0.5
Clearcoat=0.0
ClearcoatRoughness=0.12
; NormalFrom=Package.BaseTex
; OrmFrom=Package.BaseTex
```

Material override keys:
- `SkinMaskInOrmAlpha` uses the alpha channel of a packed `_ORM` map as a per-pixel skin mask for `BareSkinMatte` and `SkinScatter`, so armor, visors, and eyes on the same atlas stay glossy. `SkinMaskInOrmAlpha=True` takes priority over a separate `_H` map. Both use the same alpha channel. `_ORMH` and split maps cannot supply a skin mask.
- `PBRReplaceCombiner`: lets sidecar PBR replace safe untinted UE2 combiners while keeping tinted or vertex-colored combiners intact.
- `EmissiveOverride` and `EmissiveScale`: override emissive output (`0`/`1`) and scale `_E` glow intensity (`0.0` to `16.0`).
- `RimColor`, `RimStrength`, and `RimPower`: Fresnel rim lighting (`R,G,B` floats `0.0` to `4.0`, strength `0.0` to `4.0`, power `0.5` to `16.0`).
- `EyeProfile` and `EyeAmbientLift`: wet cornea clearcoat catchlight plus ambient socket lift (`0.0` to `1.0`, defaults to `0.22` when `EyeProfile=1` and `EyeAmbientLift` is unset) so recessed eyes stay readable in shadowed arenas.
- `HairProfile` and `HairShift`: dual-lobe shifted Kajiya-Kay anisotropic silk highlights for hair cards (`HairShift` `-1.0` to `1.0`, default `0.15`).
- `Sheen`, `SheenColor`, and `SheenRoughness`: Charlie micro-fiber grazing scatter for cloth, capes, and leather (`Sheen` `0.0` to `2.0`, `SheenColor` `0.0` to `2.0` per channel, `SheenRoughness` `0.05` to `1.0`).
- `Clearcoat` and `ClearcoatRoughness`: dielectric glossy top coat (`Clearcoat` `0.0` to `1.0`, `ClearcoatRoughness` `0.045` to `1.0`) for painted armor, visors, helmets, and vehicles.
- `NormalFrom` and `OrmFrom`: share `_N` or `_ORM` maps from another `TexName` or `Package.TexName` across variants without duplicating textures.

## Architecture and milestones

UrGLDrv separates its platform-independent OpenGL 4.3+ Core backend (`src/gl/`) from thin per-version ABI adapters (`src/abi/`). See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the FBO/MRT layout, shader programs, UBO byte layouts, pack loader design, pass order, and verified ABI tables.

- [x] Milestone 1, UT2004 Linux x86_64 (OldUnreal v3374): core GL 4.3+ pipeline, stock parity, post-processing, sidecar PBR, normal mapping, nested combiners, and live GPU benchmarks.
- [x] Milestone 2, UT2004 Windows x86_64 (OldUnreal v3374): thin Win64 ABI + WGL adapter over shared `src/gl/` core, live-verified on AMD Radeon with 0 GL errors.
- [x] Milestone 3, UT2004 Windows x86 (Retail v3369): thin Win32 ABI + WGL adapter for classic retail UT2004 installs, live-verified on AMD Radeon with 0 GL errors.
- [x] Milestone 4, UT99 Linux x86_64 (OldUnreal v469f): clean-room UE1 v469f Linux x64 adapter with portals/mirrors (`NearClip`), `PF_Highlighted`, `UpdateTextureRect`, F9 `ReadPixels`, and baked-light `TexturesPBR/` shading, live-verified with 0 GL errors.
- [x] Milestone 5, UT99 Windows (OldUnreal v469f x64/x86 + Classic Retail v436 x86): unified MSVC Win64/Win32 WGL adapter over shared `urgl_core`, live-verified on AMD Radeon with 0 GL errors and clean exit across OldUnreal v469f and Classic Retail v436.
- [x] v0.3.0: UT2004 parity fixes, split stock/PBR shaders, `.zip`/`.upbr` sidecar packs, `_D` diffuse replacement, `_H` POM, Kaplanyan-Hill Specular AA, Skin Scatter, Ambient IBL, Bicubic Lightmaps, `GL_RGBA16F` HDR + linear bloom + ACES/AgX tone mapping, clean HUD separation, soft particles, GTAO, SSR, FXAA, FidelityFX CAS, and full release audit.
- [x] v0.3.1: Direct GPU compressed DDS upload (`BC4`/`BC5`/`BC7` and multi-mip `DXT1`/`DXT3`/`DXT5`, legacy FourCC + `DX10` extended headers + full mip chains), BC5 2-channel normal Z-reconstruction, exact Khronos BC7 per-texel alpha inspection, single-file `_ORM`/`_ORMH` sidecar maps, and `scripts/pack_upbr.py` packer.
- [x] v0.3.2: Per-pixel skin mask in packed `_ORM` alpha (`SkinMaskInOrmAlpha`), guarded UE2 combiner replacement (`PBRReplaceCombiner`), emissive override and scaling (`EmissiveOverride`, `EmissiveScale`), Fresnel rim lighting (`RimColor`, `RimStrength`, `RimPower`), and cross-texture `_N`/`_ORM` map aliasing (`NormalFrom`, `OrmFrom`).
- [x] v0.3.3: Neutral HDR tone mapping (`ToneMap=3`, recommended HDR default), configurable bloom (`BloomThreshold`, `BloomIntensity`), real-time `ShadowBitmapMaterial` + `BlobShadow` projector fixes across all UT2004 ABIs (`URenderDevice` render-target capabilities, projective `coord.z` UV division, unlit `UProjectorMaterial` gradient/static fading, and 3D `TexCoord0` streams), and PBR overlay shader preservation (`PlayerShieldSh`, `LightningHit`, `LinkHit`, `WeaponUDamageShader`, `PlayerTrans*`) with `invariant gl_Position` (Linux x64 and all 5 Windows MSVC DLLs built and verified).
- [x] v0.3.4: UT99 stock renderer parity (`0.9999` UWindow SSIM, `0.9836–0.9927` 3D demo SSIM) and UT2004 material/PBR parity — added `OneXBlending` (`URGL_ONE_X_BLENDING`), `DetailMax` (`URGL_DETAIL_MAX`, 1–3 octave `DetailTexture` cascade) and `_E` emissive sidecar support on UT99, `MacroTexture` 1X modulation, v469f `RealtimeChangeCount` (v436 `bRealtimeChanged`) dynamic/procedural texture refresh, `TEXF_P8` masked edge dilation, `TEXF_BGRA8_LM` bit-7 mask, `TEXF_BC4`/`BC5`/`BC7`/`R8`/`RG8`/`RGBA8_` texture format support, `PF_Unlit`/`PF_FlatShaded`/`PF_Selected` poly flags, `SyncViewportBrightness` stock `Brightness * 2.0` gamma curve, `Draw2DLine`/`Draw2DPoint` and sub-viewport sync, UnrealEd hit-picking (`PushHit`/`PopHit`), and expanded UT2004 runtime overlay `UShader` detection (`IsOverlayShader` for `Transient` and `UFinalBlend`-fallback `Opacity`/`SelfIllumination` overlays). All 7 Linux and Windows targets verified with 0 GL errors.
- [x] v0.3.5: `MenuPreviewPBR` studio lighting for the character previews in UT2004's menus.
- [x] v0.3.6: no more blank white start in UT99 v469f-rc7, the nearest display mode when the wanted one does not exist, and a safer start and shutdown on Windows.
- [x] v0.3.7: a bug hunt through the whole renderer in both games, with more than 90 fixes: lamp light, material order, terrain, projectors and dynamic lightmaps in UT2004, detail textures, light and engine options in UT99, fullscreen mode and lost contexts on Windows, and texture packs. See [docs/findings.md](docs/findings.md).
- [x] v0.3.8: a step at the start of UT2004 against freezes with AMD's Windows driver, PBR textures that load in the background, material keys for eyes, hair, cloth and clear coats, studio light for PBR previews in UT99's Player Setup, Linux fullscreen scaling below native monitor size, stock UT99 v469 brightness curve parity, a safe shutdown during display changes in both games, and no more crash when the fullscreen window of UT99 v436 is closed from outside.

## License

UrGLDrv is licensed under the Mozilla Public License 2.0 (MPL-2.0). See [LICENSE](LICENSE) for full terms. You can bundle compiled UrGLDrv binaries with UT2004, UT99, or mod packs, while changes to UrGLDrv's own source files remain open-source.

### Third-party notices

Two optional effects are based on code under the MIT License:

- AgX tone mapping (`ToneMap=2`): Copyright (c) 2024 Missing Deadlines (Benjamin Wrensch). Based on AgX by Troy Sobotka.
- Contrast-adaptive sharpening (`Sharpen`), after AMD FidelityFX CAS: Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

The ACES curve (`ToneMap=1`) is Krzysztof Narkowicz's fit, which he released under CC0.

Part of the [urPackage](https://urpackage.net) project.
