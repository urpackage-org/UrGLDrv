# IDENTITY — UrGLDrv

Open-source modern OpenGL 4.3+ Core render device (`UrGLDrv.UrGLRenderDevice`) for Unreal Tournament 2004 (OldUnreal v3374 Linux/Windows x64 and Retail v3369 Windows x86) and Unreal Tournament 1999 (OldUnreal v469f Linux/Windows x64/x86 and Classic Retail v436 Windows x86).

Built for `urPackage` character packs and general UT99/UT2004 play:
- 100% backward compatible with stock maps, mods, and online servers.
- Sidecar PBR & normal-map auto-loading (`TexturesPBR/`) so character pack `.utx`/`.u` files stay checksum-clean and UTComp-safe.
- Also supports `DetailScale=1.0` ENDrv-style normal maps in `Shader` materials, with proper alpha-channel Opacity (hair cutouts).
- Clean, cross-platform OpenGL 4.3+ / GLSL 430 Core (live-verified on AMD Linux & Windows and Mesa `llvmpipe`; shaders verified with Khronos `glslangValidator`).

License: MPL-2.0.
Owner: urPackage.
