# UrGLDrv

An open-source **OpenGL 4.5 Core** render device (`UrGLDrv.UrGLRenderDevice`) for **Unreal Tournament 2004**.

UrGLDrv is a drop-in replacement for UT2004's stock `OpenGLDrv`. It targets full visual parity with stock maps and mods while adding optional modern rendering features—tangent-space normal mapping, Cook-Torrance PBR specular, sidecar `TexturesPBR/` loading, MSAA, shader-based Brightness/Contrast/Gamma, and optional bloom—without modifying `.utx` or `.u` packages so online checksums stay intact.

> **Status:** Milestone 1 (Linux x86_64 OldUnreal v3374) is complete and verified live with 0 GL errors. Windows x64 (v3374) and Windows x86 (Retail v3369) adapters are next.

---

## Screenshots

Captured live on Linux x86_64 (OldUnreal UT2004 v3374, AMD Radeon RX 9070 XT, Mesa 26.3.3, `URGL_GL_DEBUG=1`, 0 GL errors).

| DM-Rankin (4× MSAA + Bloom + Color Correction) | ONS-Torlan (~998 FPS) |
| :---: | :---: |
| ![DM-Rankin](docs/screenshots/dm-rankin-msaa-bloom.jpg) | ![ONS-Torlan](docs/screenshots/ons-torlan.jpg) |

| Selket Character — Front (`TexturesPBR/` + Nested Combiner) | Selket Character — Back (`TexturesPBR/` + `BareSkinMatte=1`) |
| :---: | :---: |
| ![Selket Front](docs/screenshots/selket-pbr-front.jpg) | ![Selket Back](docs/screenshots/selket-pbr-back.jpg) |

---

## Features

### Stock UT2004 Parity
- Full material translation: `UShader`, `UCombiner` (including nested combiner trees), `UFinalBlend`, `UTexModifier` (panners, rotators, oscillated/projected coords, envmaps), `UColorModifier`, `UOpacityModifier`, `UTexture`, `UCubemap`, `UTerrainMaterial`, `UParticleMaterial`, and `UProjectorMaterial`.
- Distance-faded `Detail` textures (`UTexture::Detail` and `UShader::Detail`), distance fog, lightmaps, dynamic lights, stencil shadows/portals, and FBO-backed `ReadPixels` screenshots.
- Built on OpenGL 4.5 Core with 3 `std140` uniform buffers, dirty-flagged state shadowing, double-buffered dynamic ring buffers, and 8× anisotropic filtering with `-0.5` LOD bias.

### Modern Rendering & Sidecar PBR
- **Zero-cost fast path:** Stock maps with neutral color settings (`0.5 / 0.5 / 1.0`) and no sidecars skip the offscreen FBO and PBR shader branches completely.
- **Post-processing:** Offscreen scene FBO with configurable MSAA (`URGL_MSAA`), live UT2004 Brightness/Contrast/Gamma correction, and optional half-res separable Gaussian bloom (`URGL_BLOOM=1`).
- **Sidecar `TexturesPBR/` loader:** Automatically loads external `_N` (normal), `_R` (roughness), `_M` (metallic), `_A` (ambient occlusion), and `_E` (emissive) maps in `.dds` or `.tga` format without touching original `.utx` packages.
- **Normal mapping & PBR:** Screen-space cotangent-frame normal mapping (both via sidecar `_N` and the UT2004 `DetailScale=1.0` convention), Cook-Torrance GGX specular, normal-perturbed cubemap reflections, per-material `BareSkinMatte` lock, and alpha hair cutout.

---

## Performance Benchmark

Measured head-to-head on an AMD Radeon RX 9070 XT (1280×720, `UseVSync=False`, `URGL_GL_DEBUG=0`, identical `SDL_GL_SwapWindow` frame counter over a 4-second window after 120 warmup frames):

| Map | Stock `OpenGLDrv.so` | `UrGLDrv` (Fast-Path `0.5/0.5/1.0`) | `UrGLDrv` (Post-Process `0.8/0.7/0.8`) |
| :--- | :---: | :---: | :---: |
| `ONS-Torlan` | 961.6 FPS | **997.5 FPS** (+3.7%) | **998.4 FPS** (+3.8%) |
| `DM-Rankin` | 998.6 FPS | **999.7 FPS** | **999.5 FPS** |

Both fast-path and post-process modes stay pegged at UT2004's ~1000 FPS engine tick ceiling at 1280×720.

---

## Building (Linux x86_64)

Requirements: CMake 3.20+, a C++20 compiler (`g++` or `clang++`), and standard Linux headers. No external GL or image libraries are required.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

This produces `build/UrGLDrv.so` and runs the ABI layout and sidecar PBR unit tests.

---

## Installation & Configuration

1. Copy `build/UrGLDrv.so` into your OldUnreal UT2004 v3374 `System/` directory.
2. In `UT2004.ini`, set:

```ini
[Engine.Engine]
RenderDevice=UrGLDrv.UrGLRenderDevice
```

### Runtime Environment Variables

| Variable | Default | Description |
| :--- | :---: | :--- |
| `URGL_MSAA` | `0` | MSAA sample count (`0`, `2`, `4`, `8`). |
| `URGL_BLOOM` | `0` | Set to `1` to enable half-resolution Gaussian bloom. |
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

UrGLDrv splits its OpenGL 4.5 Core backend (`src/gl/`) from thin platform/version ABI adapters (`src/abi/`). See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for verified ABI offsets and vtable layouts.

- [x] **Milestone 1 — Linux x86_64 (OldUnreal v3374):** Core GL 4.5 pipeline, stock parity, post-processing, sidecar PBR, normal mapping, nested combiners, and live GPU benchmarks.
- [ ] **Milestone 2 — Windows x86_64 (OldUnreal v3374):** Thin Win64 ABI + WGL adapter over the shared `src/gl/` core.
- [ ] **Milestone 3 — Windows x86 (Retail v3369):** Thin Win32 ABI + WGL adapter for classic retail UT2004 installs.

---

## License

UrGLDrv is licensed under the **Mozilla Public License 2.0 (MPL-2.0)** — see [LICENSE](LICENSE) for full terms. You can freely bundle compiled UrGLDrv binaries with UT2004 or mod packs, while modifications to UrGLDrv's source files remain open-source.

Part of the [urPackage](https://urpackage.net) project.
