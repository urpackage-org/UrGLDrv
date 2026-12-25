# IDENTITY — UrGLDrv

Open-source modern OpenGL 4.5 Core render device (`UrGLDrv.UrGLRenderDevice`) for Unreal Tournament 2004 (OldUnreal v3374 Linux/Windows x64 and Retail v3369 Windows x86).

Built for `urPackage` character packs and general UT2004 play:
- 100% backward compatible with stock UT2004 maps, mods, and online servers.
- Sidecar PBR & normal-map auto-loading (`TexturesPBR/`) so character pack `.utx`/`.u` files stay checksum-clean and UTComp-safe.
- Also supports `DetailScale=1.0` ENDrv-style normal maps in `Shader` materials, with proper alpha-channel Opacity (hair cutouts).
- Clean, cross-platform OpenGL 4.5 / GLSL 410+ Core (tested on AMD Mesa/RADV, NVIDIA, and Windows).

License: MIT.
Owner: Jared (`urpackage`).
