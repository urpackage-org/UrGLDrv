# CONTEXT — UrGLDrv

## Current Phase
- **Milestone 1 (Linux x64 OldUnreal v3374):**
  - M1.1: Minimal bootable `UrGLDrv.so` with exact Linux 3374 `URenderDevice` / `FRenderInterface` ABI, SDL3 OpenGL 4.5 Core context, runtime `UClass`/`UProperty` offset verification, clean frame present & `ReadPixels`.
  - M1.2: Full stock UT2004 rendering (static/skeletal meshes, BSP, lightmaps, terrain, combiners, texmodifiers, cubemaps, dynamic quads/HUD, particles, projectors, fog, lighting).
  - M1.3: Modern PBR & normal-map pipeline (Sidecar `TexturesPBR/` loader + `DetailScale=1.0`, tangent-space normal maps, Cook-Torrance/Blinn-Phong specular, bare-skin matte preservation, normal-perturbed cubemap reflections, alpha hair cutout, HDR bloom, MSAA).
- **Milestone 2 (Windows x64 OldUnreal v3374):** Thin Win64 ABI + WGL adapter over shared `src/gl/` core, verified on Wine and Legion PC.
- **Milestone 3 (Windows x86 Retail v3369):** Thin Win32 ABI + WGL adapter over shared `src/gl/` core, verified on Wine and Legion PC, bundled cleanly for urPackage character pack releases.

## Rules & Testing
- Never modify live UT2004 installs (`~/Games/ut2004-3374`, Steam, `~/Games/ut2004-selket-test`). Always test in isolated `/tmp/ut2004-urgldrv-sb` sandboxes.
- Always run live UT2004 visual tests offscreen (`gamescope --backend headless` with `WAYLAND_DISPLAY` unset and `AMD_DEBUG=nohyperz`).
- Reference binaries (read-only): `/home/jaredf/Games/ut2004-3374/System/{Core.so,Engine.so,AntiDrv.so,OpenGLDrv.so,libSDL3.so.0}`.
