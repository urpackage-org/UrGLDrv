# CONTEXT — UrGLDrv

## Current Phase
- **Milestone 1 (Linux x64 OldUnreal v3374):**
  - M1.1 (DONE, verified live + Codex cross-family reviewed): Bootable `UrGLDrv.so` (`CMakeLists.txt`, `include/ue2_abi_3374_linux.h`, `src/gl/gl_loader.{h,cpp}`, `src/gl/gl_backend.{h,cpp}`, `src/abi/linux_3374/UrGLRenderDevice.cpp`, `tests/test_abi_layout.cpp`). Loads cleanly into UT2004 v3374 Linux x64 on RX 9070 XT (`GL 4.6 Core Mesa 26.3.3`), clears/presents, implements FBO-backed `ReadPixels`, passes CTest `abi_layout`. All 4 Codex HIGH review findings fixed.
  - M1.2 (DONE, verified live + benchmarked + Claude Opus vetted & signed off): Full stock UT2004 rendering (`src/gl/gl_types.h`, `src/gl/gl_shaders.{h,cpp}`, `src/gl/gl_backend.{h,cpp}`, `src/abi/linux_3374/material_translate.{h,cpp}`, `src/abi/linux_3374/UrGLRenderDevice.cpp`). Features 3 `std140` UBOs with dirty flags, double-buffered 8MB/2MB dynamic ring buffers, GL state shadow cache, 5 sampler objects (`-0.5` LOD bias, 8x aniso), full `UShader`/`UCombiner`/`UFinalBlend`/`UTexModifier`/`UColorModifier`/`UOpacityModifier`/`UTexture`/`UTerrainMaterial`/`UParticleMaterial`/`UProjectorMaterial`. Live benchmark on RX 9070 XT (1280x720, 0 GL errors): `DM-Rankin` 998.5 FPS (stock 997.2), `DM-Antalus` 998.3 FPS, `ONS-Torlan` 997.0 FPS vs stock 824.9 FPS (+21% faster). All Claude Opus audit & sign-off findings fixed; CTest + `glslangValidator` passing with 0 warnings.
  - M1.3 (NEXT): Modern PBR & normal-map pipeline (Sidecar `TexturesPBR/` loader + `DetailScale=1.0`, tangent-space normal maps, Cook-Torrance/Blinn-Phong specular, bare-skin matte lock, normal-perturbed cubemap reflections, alpha hair cutout, Brightness/Contrast/Gamma final pass, HDR bloom, MSAA) and live test on Selket.
- **Milestone 2 (Windows x64 OldUnreal v3374):** Thin Win64 ABI + WGL adapter over shared `src/gl/` core, verified on Wine and Legion PC.
- **Milestone 3 (Windows x86 Retail v3369):** Thin Win32 ABI + WGL adapter over shared `src/gl/` core, verified on Wine and Legion PC, bundled cleanly for urPackage character pack releases.

## Rules & Testing
- Never modify live UT2004 installs (`~/Games/ut2004-3374`, Steam, `~/Games/ut2004-selket-test`). Always test in isolated `/tmp/ut2004-urgldrv-sb` sandboxes.
- Always run live UT2004 visual tests offscreen (`gamescope --backend headless` with `WAYLAND_DISPLAY` unset and `AMD_DEBUG=nohyperz`).
- Reference binaries (read-only): `/home/jaredf/Games/ut2004-3374/System/{Core.so,Engine.so,AntiDrv.so,OpenGLDrv.so,libSDL3.so.0}`.
