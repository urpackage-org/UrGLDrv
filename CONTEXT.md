# CONTEXT — UrGLDrv

## Current Phase
- **Milestone 1 (Linux x64 OldUnreal v3374 — DONE):**
  - M1.1 (DONE): Bootable `UrGLDrv.so` (`CMakeLists.txt`, `include/ue2_abi_3374_linux.h`, `src/gl/gl_loader.{h,cpp}`, `src/gl/gl_backend.{h,cpp}`, `src/abi/linux_3374/UrGLRenderDevice.cpp`, `tests/test_abi_layout.cpp`).
  - M1.2 (DONE): Full stock UT2004 rendering (`src/gl/gl_types.h`, `src/gl/gl_shaders.{h,cpp}`, `src/gl/gl_backend.{h,cpp}`, `src/abi/linux_3374/material_translate.{h,cpp}`). 3 `std140` UBOs with dirty flags, double-buffered 8MB/2MB dynamic ring buffers, GL state shadow cache, 5 sampler objects (`-0.5` LOD bias, 8x aniso), full `UShader`/`UCombiner`/`UFinalBlend`/`UTexModifier`/`UColorModifier`/`UOpacityModifier`/`UTexture`/`UTerrainMaterial`/`UParticleMaterial`/`UProjectorMaterial`.
  - M1.3 (DONE, verified live): Offscreen scene FBO, MSAA, Brightness/Contrast/Gamma post-process (zero-cost bypass when neutral), optional HDR bloom, distance-faded `Detail` textures, `DetailScale=1.0` normal-map hook, sidecar `TexturesPBR/` loader (`src/gl/sidecar_pbr.{h,cpp}`), screen-space cotangent normal mapping, Cook-Torrance GGX specular, bare-skin matte lock, normal-perturbed cubemap reflections, alpha hair cutout, and nested `UCombiner` expression evaluator. Live 1280x720 benchmark (vsync off, 0 GL errors): `ONS-Torlan` 997.5–998.4 FPS vs stock 961.6 FPS; `DM-Rankin` 999.5–999.7 FPS vs stock 998.6 FPS; Selket + `TexturesPBR/` verified live at 1600x900 with 0 GL errors.
- **Milestone 2 (Windows x64 OldUnreal v3374 — DONE):** Thin Win64 ABI + WGL adapter over shared `src/gl/` core, verified live on AMD Radeon with 0 GL errors.
- **Milestone 3 (Windows x86 Retail v3369 — DONE):** `include/ue2_abi_3369_win32.h`, `src/abi/win32_3369/`, shared `src/abi/linux_3374/material_translate.{h,cpp}`, `scripts/build_win32.bat`, verified live on retail v3369 with 0 GL errors.
- **v0.1.1 Released:** Fixed 30+ bugs across GL shaders and backend, material translation, sidecar PBR and config loading, and all three platform adapters, verified live on Linux x64, Windows x64, and Windows x86 with 0 GL errors.
- **Milestone 4 (Linux x64 UT99 OldUnreal v469f — DONE):**
  - Shared `urgl_core` (`src/gl/*`) extended for UE1 without affecting UT2004: `BlendMode::Premultiplied` (`PF_Highlighted`), nearest-neighbor samplers (`PF_NoSmooth` on diffuse stage 0), `UpdateTextureRect`, `GL_CLIP_DISTANCE0` camera-space `NearClip` portal/mirror clipping, `combineInfo[3]` UE1 flags (`hasMacro`, `hasFogMap`, `useVertexFog`, `detailUsesTexCoord`, `ue1BakedPbr`) + `vSpecular`, and UE1 baked-light `TexturesPBR/` normal-relief + GGX specular shading.
  - Clean-room UT99 v469f Linux x64 adapter (`include/ue1_abi_469_linux.h`, `src/abi/ut99_469_linux/UrGLRenderDevice.cpp`, `System/ut99/UrGLDrv.int`, `tests/test_ut99_abi_layout.cpp`, CMake target `UrGLDrv_UT99` -> `build/ut99/UrGLDrv.so`).
  - Verified live offscreen (`gamescope --backend headless`, `URGL_GL_DEBUG=1`, `URGL_MSAA=4`, `URGL_BLOOM=1`) across `UWindow` menus, `DM-Deck16][`, `CTF-Face`, `DM-Morpheus`, `DM-Gothic`, `DM-HyperBlast`, `DM-Fractal` (WarpZone portals), `CTF-Coret` (mirror floor), F9 `ReadPixels` color parity, clean exit (0 crashes), and `TexturesPBR/` sidecar PBR. Cross-family reviewed by Codex and Claude Sonnet; 4/4 CTests pass with 0 warnings.
- **Milestone 5 (Windows UT99 v469f Win64 + Win32 — IN PROGRESS):** Thin MSVC x64/x86 WGL adapters over shared `urgl_core` + `win32_platform`.

## Rules & Testing
- Never modify live UT2004 installs. Always test in isolated `/tmp/ut2004-urgldrv-sb` sandboxes with `-nohomedir`.
- Run live Linux UT2004 visual tests offscreen (`gamescope --backend headless` with `WAYLAND_DISPLAY` unset).
- Reference binaries (read-only): `<ut2004-3374-install>/System/{Core.so,Engine.so,AntiDrv.so,OpenGLDrv.so,libSDL3.so.0}`.
