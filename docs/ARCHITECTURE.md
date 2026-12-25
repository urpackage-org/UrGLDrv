# UrGLDrv Architecture & Verified Linux v3374 ABI

## Layered Design (3374 Linux + 3374 Win64 + 3369 Win32)

```
src/
├── gl/          # 100% platform/version-independent C++20 + OpenGL 4.5 Core
│   ├── gl_loader.{h,cpp}      # Minimal GL 4.5 proc loader (SDL_GL_GetProcAddress / wglGetProcAddress)
│   ├── gl_backend.{h,cpp}     # Context, FBO/MSAA, ReadPixels, shaders, draw pipeline
│   ├── material_graph.{h,cpp} # Stock UE2.5 combiners + Sidecar PBR + DetailScale=1.0 normal maps
│   └── sidecar_pbr.{h,cpp}    # TexturesPBR/<TexName>_{N,R,M,E,A}.(dds|tga|png) + UrGLDrv_Materials.ini
└── abi/
    ├── linux_3374/            # OldUnreal v3374 Linux x86_64 (Itanium ABI + SDL3)
    ├── win64_3374/            # OldUnreal v3374 Windows x86_64 (MSVC ABI + WGL) [Milestone 2]
    └── win32_3369/            # Retail v3369 Windows x86 (MSVC ABI + WGL) [Milestone 3]
```

## Verified Linux x86_64 OldUnreal v3374 ABI (Extracted from `Engine.so` & `AntiDrv.so`)

### Object & Class Layout
- `sizeof(UObject)` = `0x50` (80 bytes)
- `FExec` secondary base inside `USubsystem`/`URenderDevice` starts at offset `+0x50` (8 bytes vptr)
- `sizeof(URenderDevice)` = `0xe8` (232 bytes; first derived member of `UAntiRenderDevice` starts at `+0xe8`)
- Exported symbols required by `Core.so` package loader (`RenderDevice=UrGLDrv.UrGLRenderDevice`):
  - `extern "C"` / C++ symbol `GPackageUrGLDrv` (const `wchar_t*` = `L"UrGLDrv"`)
  - `UUrGLRenderDevice::PrivateStaticClass` (`UClass`)
  - `autoclassUUrGLRenderDevice` (`UClass*`, initialized to `&UUrGLRenderDevice::PrivateStaticClass`)
  - `UUrGLRenderDevice::InternalConstructor(void* X)` -> placement `new(X) UUrGLRenderDevice()`
  - `UUrGLRenderDevice::StaticConstructor()`
- `UClass::UClass` registration signature in `Core.so`:
  ```cpp
  UClass(ENativeConstructor, DWORD InSize, DWORD InClassFlags, UClass* InBaseClass, UClass* InWithinClass,
         FGuid InGuid, const TCHAR* InNameStr, const TCHAR* InPackageName, const TCHAR* InClassConfigName,
         DWORD InFlags, void(*InClassConstructor)(void*), void(UObject::*InClassStaticConstructor)());
  ```
  - Verified values from `AntiDrv.so`:
    - `InClassFlags = 0x4` (`CLASS_Config`)
    - `InFlags = 0x04084004` (`RF_Public | RF_Standalone | RF_Transient | RF_Native | RF_Marked`)
    - `InBaseClass = &URenderDevice::PrivateStaticClass`
    - `InWithinClass = &UObject::PrivateStaticClass`
    - `InNameStr = L"UrGLRenderDevice"`
    - `InPackageName = GPackageUrGLDrv` (`L"UrGLDrv"`)
    - `InClassConfigName = L"UrGLDrv"`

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
- Secondary vtable (`FExec` at `+0x50`): `Exec(const TCHAR*, FOutputDevice&)`

### `FRenderInterface` Vtable Layout (Slots 2..34)
- `[ 2] +0x010`: `void PushState()`
- `[ 3] +0x018`: `void PopState()`
- `[ 4] +0x020`: `UBOOL SetRenderTarget(FRenderTarget* RenderTarget)`
- `[ 5] +0x028`: `void SetViewport(INT X, INT Y, INT Width, INT Height)`
- `[ 6] +0x030`: `void Clear(UBOOL UseColor, FColor Color, UBOOL UseDepth, FLOAT Depth, UBOOL UseStencil, DWORD Stencil)`
- `[ 7] +0x038`: `void PushHit(const BYTE* Data, INT Count)`
- `[ 8] +0x040`: `void PopHit(INT Count, UBOOL Force)`
- `[ 9] +0x048`: `void SetCullMode(ECullMode CullMode)`
- `[10] +0x050`: `void SetAmbientLight(FColor Color)`
- `[11] +0x058`: `void EnableLighting(UBOOL UseDynamic, UBOOL UseStatic, UBOOL Modulate2X, FBaseTexture* LightmapTexture, UBOOL LightingOnly, FSphere LitSphere)`
- `[12] +0x060`: `void SetLight(INT LightIndex, FDynamicLight* Light, FLOAT Scale)`
- `[13] +0x068`: `void SetNPatchTesselation(FLOAT Tesselation)`
- `[14] +0x070`: `void SetDistanceFog(UBOOL Enable, FLOAT FogStart, FLOAT FogEnd, FColor Color)`
- `[15] +0x078`: `void SetGlobalColor(FColor Color)`
- `[16] +0x080`: `void SetTransform(ETransformType Type, const FMatrix& Matrix)`
- `[17] +0x088`: `void SetMaterial(UMaterial* Material, FString* ErrorString, UMaterial** ErrorMaterial, INT* NumPasses)`
- `[18] +0x090`: `void SetStencilOp(ECompareFunction Test, DWORD Ref, DWORD Mask, EStencilOp FailOp, EStencilOp ZFailOp, EStencilOp PassOp, DWORD WriteMask)`
- `[19] +0x098`: `void SetPrecacheMode(EPrecacheMode PrecacheMode)`
- `[20] +0x0a0`: `void SetZBias(INT ZBias)`
- `[21] +0x0a8`: `INT SetVertexStreams(EVertexShader Shader, FVertexStream** Streams, INT NumStreams)`
- `[22] +0x0b0`: `INT SetDynamicStream(EVertexShader Shader, FVertexStream* Stream)`
- `[23] +0x0b8`: `INT SetIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex)`
- `[24] +0x0c0`: `INT SetDynamicIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex)`
- `[25] +0x0c8`: `void DrawPrimitive(EPrimitiveType PrimitiveType, INT FirstIndex, INT NumPrimitives, INT MinIndex, INT MaxIndex)`
- `[26] +0x0d0`: `void PixoSetHint(DWORD)`
- `[27] +0x0d8`: `void PixoResetHint(DWORD)`
- `[28] +0x0e0`: `FRenderTarget* PixoCreateTexture(FRenderTarget*, UBOOL)`
- `[29] +0x0e8`: `INT LockDynBuffer(BYTE** pOutBuffer, INT numVerts, INT componentSize, DWORD componentFlags)`
- `[30] +0x0f0`: `INT UnlockDynBuffer()`
- `[31] +0x0f8`: `void DrawDynQuads(INT NumPrimitives)`
- `[32] +0x100`: `void DrawQuads(INT FirstVertex, INT NumPrimitives)`
- `[33] +0x108`: `UBOOL IsLightmapping() const`
- `[34] +0x110`: `void ResolveRenderTarget(FRenderTarget* RenderTarget)`

### M1.1 implementation notes
- The `URenderDevice` vtable is cloned from `Engine.so` (`_ZTV13URenderDevice`) at runtime and slots 29..43 plus the `FExec` thunk are replaced. Size, slot numbering and `FExec` offset are checked first; a mismatch aborts with a message.
- **Not yet verified against the binaries or a live game:**
  - `GetRenderCaps()` contents (placeholder `{1,0,0,0}`; compare with `AntiDrv.so`).
  - `UAntiRenderDevice::Init()` base fields at `+0x78..0x88` (currently left untouched).
  - `ReadPixels` meaning of `Flipped`.
  - `LockDynBuffer` return value and `componentSize` meaning.
  - `FColor` by-value passing; `GPackageUrGLDrv` as array rather than pointer.

## Windows x86 Retail v3369 (`win32_3369`)

Layouts and slot numbers are in `include/ue2_abi_3369_win32.h`. Not yet compiled or run.

- `Core.dll` / `Engine.dll` exports are resolved with `GetProcAddress`; no `.lib` files. The class is registered from `DllMain`.
- `FExec::Exec` receives `this = device + 0x2c`.
- `FRenderInterface` has 31 slots; `FTexture` has 18 (no `IsValidMip`).
- `ResizeViewport` flags are `(Fullscreen ? 0x01 : 0) | 0x80`, read from `OpenGLDrv.dll` bytes.
- `EnableLighting` takes `FSphere` by value (assumed from `ret 0x24` in `OpenGLDrv.dll`; confirm in a disassembler).
- The driver switches the display mode itself for fullscreen.

### `UViewport` Window Handle (Linux)
- `UViewport` vtable slot at `+0x140` returns `void*` (`SDL_Window*` on Linux SDL3).
- `Present(Viewport)` calls `SDL_GL_SwapWindow((SDL_Window*)Viewport->GetWindow())`.
