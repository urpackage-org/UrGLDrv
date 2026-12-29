# UrGLDrv: Principles

## How it should work
- Modern OpenGL 4.3+ Core render device (`UrGLDrv.UrGLRenderDevice`) for UT2004 (OldUnreal v3374 Linux/Win64, Retail v3369 Win32) and UT99 (OldUnreal v469f Linux/Win64/Win32, Retail v436 Win32).
- 100% backward compatible with stock maps, stock mods, and online servers; sidecar PBR (`TexturesPBR/` and `.upbr`) keeps core `.utx`/`.u` files checksum-clean and UTComp-safe.
- PBR and material shading must stay artist-faithful: matte bare skin (zero wet plastic), proper hair alpha cutouts, and clean fallback when `SidecarDiffuse=False` or low detail is set.

## How it should look
- Crisp, physically grounded lighting without crushed blacks, blown-out speculars, or broken portals/mirrors/overlays.
- Verify visual changes with clean HUD-free, pixel-aligned A/B captures and offscreen 5-map smoke tests.

## Security and risk posture
- Real risks that matter here:
  - Zero memory corruption, UB, ABI/alignment mismatch, or driver crashes across Linux AMD, Windows AMD, and Mesa `llvmpipe` (ASan/UBSan must stay clean).
  - Never mutate live Steam game installs during automated tests; always test in sandboxes.
  - Keep MPL-2.0 license cleanliness; push as `urpackage`.
- Low-priority tradeoffs:
  - Local game renderer DLL/SO; prioritize frame pacing, GL state hygiene, and zero shader compile errors over network security concerns.
