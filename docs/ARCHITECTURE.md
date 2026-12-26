# UrGLDrv Architecture & Verified ABIs

## Layered Design (UT2004 + UT99 across Linux & Windows)

```
src/
├── gl/          # 100% platform/version-independent C++20 + OpenGL 4.3+ Core
│   ├── gl_loader.{h,cpp}      # Minimal GL 4.3+ proc loader (SDL_GL_GetProcAddress / wglGetProcAddress)
│   ├── gl_types.h             # Shared draw/material/light/vertex descriptors
│   ├── gl_shaders.{h,cpp}     # GLSL 430 Core shaders (scene uber-shader + bloom/gamma post-process)
│   ├── gl_backend.{h,cpp}     # FBO/MSAA, Bloom, ReadPixels, UBOs, ring buffers, draw pipeline
│   ├── sidecar_pbr.{h,cpp}    # TexturesPBR/<Pkg>/<Tex>_{N,R,S,M,A,E}.(dds|tga) + UrGLDrv_Materials.ini
│   └── urgl_config.{h,cpp}    # INI + URGL_* environment override parser
└── abi/
    ├── linux_3374/            # UT2004 OldUnreal v3374 Linux x86_64 (Itanium ABI + SDL3 + material_translate)
    ├── win64_3374/            # UT2004 OldUnreal v3374 Windows x86_64 (MSVC ABI + WGL)
    ├── win32_3369/            # UT2004 Retail/Steam v3369 Windows x86 (MSVC ABI + WGL + shared win32_platform)
    ├── ut99_469_linux/        # UT99 OldUnreal v469f Linux x86_64 (Itanium ABI + SDL3)
    └── ut99_469_win/          # UT99 OldUnreal v469f Win64/Win32 + Classic Retail v436 Win32 (/DURGL_UT99_436)
```

All seven targets share the exact same `urgl_core` OpenGL 4.3+ Core backend and `TexturesPBR/` sidecar PBR pipeline.

---

## Verified UT2004 Linux x86_64 OldUnreal v3374 ABI (`include/ue2_abi_3374_linux.h`)

### Object & Class Layout
- `sizeof(UObject)` = `0x50` (80 bytes)
- `FExec` secondary base inside `USubsystem`/`URenderDevice` starts at offset `+0x50` (8-byte vptr)
- `sizeof(URenderDevice)` = `0xe8` (232 bytes)
- Exported symbols required by `Core.so` (`RenderDevice=UrGLDrv.UrGLRenderDevice`):
  - `GPackageUrGLDrv` (`const wchar_t*` = `L"UrGLDrv"`)
  - `UUrGLRenderDevice::PrivateStaticClass` (`UClass`)
  - `autoclassUUrGLRenderDevice` (`UClass*`)
  - `UUrGLRenderDevice::InternalConstructor(void* X)`
  - `UUrGLRenderDevice::StaticConstructor()`
- The `URenderDevice` vtable is cloned from `Engine.so` (`_ZTV13URenderDevice`) at runtime and slots 29..43 plus the `FExec` thunk are replaced after checking symbol size, slot count, and `FExec` offset.
- `UViewport` vtable slot at `+0x140` returns `SDL_Window*` (SDL3).

### `URenderDevice` Vtable Layout (Slots 0..43 + `FExec` at `+0x50`)
- `[0..28]`: `UObject` (slots 2..27) + `USubsystem::Tick(float)` (slot 28)
- `[29] +0x0e8`: `UBOOL Init()`
- `[30] +0x0f0`: `UBOOL SetRes(UViewport* Viewport, INT NewX, INT NewY, UBOOL Fullscreen, INT ColorBytes, UBOOL bSaveSize)`
- `[31] +0x0f8`: `void Exit(UViewport* Viewport)`
- `[32] +0x100`: `void Flush(UViewport* Viewport)`
- `[33] +0x108`: `void FlushResource(QWORD CacheId)`
- `[34] +0x110`: `UBOOL ResourceCached(QWORD CacheId)`
- `[35] +0x118`: `void UpdateGamma(UViewport* Viewport)`
- `[36] +0x120`: `void RestoreGamma()`
- `[37] +0x128`: `UBOOL Exec(const TCHAR* Cmd, FOutputDevice& Ar)`
- `[38] +0x130`: `FRenderInterface* Lock(UViewport* Viewport, BYTE* HitData, INT* HitSize)`
- `[39] +0x138`: `void Unlock(FRenderInterface* RI)`
- `[40] +0x140`: `void Present(UViewport* Viewport)`
- `[41] +0x148`: `void ReadPixels(UViewport* Viewport, FColor* Pixels, UBOOL Flipped)`
- `[42] +0x150`: `void SetEmulationMode(EHardwareEmulationMode Mode)`
- `[43] +0x158`: `FRenderCaps* GetRenderCaps()`

### `FRenderInterface` Vtable Layout (Slots 2..34)
- `[ 2.. 8]`: `PushState`, `PopState`, `SetRenderTarget`, `SetViewport`, `Clear`, `PushHit`, `PopHit`
- `[ 9..18]`: `SetCullMode`, `SetAmbientLight`, `EnableLighting`, `SetLight`, `SetNPatchTesselation`, `SetDistanceFog`, `SetGlobalColor`, `SetTransform`, `SetMaterial`, `SetStencilOp`
- `[19..25]`: `SetPrecacheMode`, `SetZBias`, `SetVertexStreams`, `SetDynamicStream`, `SetIndexBuffer`, `SetDynamicIndexBuffer`, `DrawPrimitive`
- `[26..34]`: `PixoSetHint`, `PixoResetHint`, `PixoCreateTexture`, `LockDynBuffer`, `UnlockDynBuffer`, `DrawDynQuads`, `DrawQuads`, `IsLightmapping`, `ResolveRenderTarget`

---

## Verified UT2004 Windows ABIs (`win64_3374` & `win32_3369`)

- Layouts and slot numbers are locked down in `include/ue2_abi_3374_win64.h`, `include/ue2_abi_3369_win32.h`, and tested in `tests/test_win_abi_layout.cpp`.
- `Core.dll` and `Engine.dll` exports are resolved at runtime with `GetProcAddress` — zero engine `.lib` files required.
- Static CRT (`/MT`) and reproducible linker output (`/Brepro`) require no Visual C++ Redistributable.
- `win32_3369` (Retail / Steam v3369): `FExec::Exec` receives `this = device + 0x2c`; `FRenderInterface` has 31 slots; `FTexture` has 18 slots; `EnableLighting` takes `FSphere` by value; display mode switching and rollback are handled in `win32_platform.cpp`.

---

## Verified UT99 ABIs (`ut99_469_linux` & `ut99_469_win`)

- **OldUnreal v469f Linux x64 (`include/ue1_abi_469_linux.h`):** Clean-room UE1 `URenderDeviceOldUnreal469` adapter over SDL3 and `urgl_core`. Supports `NearClip` WarpZone portals and mirrors via `GL_CLIP_DISTANCE0`, `PF_Highlighted` premultiplied blending, `PF_NoSmooth` nearest-neighbor sampling, `UpdateTextureRect`, F9 `ReadPixels`, and baked-light `TexturesPBR/` normal/ORM PBR shading.
- **OldUnreal v469f Windows x64/x86 (`include/ue1_abi_469_win.h`):** Unified MSVC adapter reusing `win32_platform.{h,cpp}` and runtime `GetProcAddress` resolution. Handles MSVC x64 8-byte-aligned hidden-pointer by-value 16-byte struct parameters (`FPlaneParam`/`FVectorParam`, `alignof == 4`).
- **Classic Retail v436 Windows x86 (`/DURGL_UT99_436`):** Exports inline UTF-16LE `GPackage[]`, inherits `URenderDevice` (`0xbc`/`0xc0`, 53-slot vtable), reads `kViewportColorBytesOffset = 0x78`, and disables `PF_AlphaTexture` so retail `PF_CloudWavy` skies stay opaque.

---

## Verification & Automated Testing

- **Unit & ABI tests (`ctest`, 7/7 on Linux + 5/6 on Windows MSVC x64/x86):** `abi_layout`, `ut99_abi_layout`, `sidecar_pbr`, `config`, `material_translate`, `parser_fuzz`, `gl_backend_headless`, and `test_win_abi_layout`.
- **Shader compliance:** `scripts/validate_shaders.py` validates all 6 embedded GLSL 430 Core shaders and all 4 linked programs with Khronos `glslangValidator`.
- **Static & dynamic analysis:** GitHub Actions CI runs ASan + UBSan + LSan, Mesa `llvmpipe` headless OpenGL + UBSan, parallel `clang-tidy`, CodeQL, and Windows MSVC x64/x86 builds + tests on every push.
- **Live offscreen smoke suite:** `scripts/smoke_test_linux.sh` tests UT2004 (`DM-Rankin`, `ONS-Torlan`) and UT99 (`DM-Deck16][`, `CTF-Coret`, `DM-Fractal`) inside `bwrap` read-only sandboxes under `gamescope --backend headless` with `MSAA=4`, `Bloom=1`, and `URGL_GL_DEBUG=1`.
