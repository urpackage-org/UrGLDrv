# UrGLDrv Modernization Roadmap

Status: Approved planning roadmap (updated 2027-01-01). Baseline: `v0.3.8`.

This roadmap builds on the current pipeline documented in [ARCHITECTURE.md](ARCHITECTURE.md) and our renderer improvement backlog. It maps out how to modernize UT99 and UT2004 across lighting, materials, water, atmosphere, geometry, UI, display output, and authoring tools while preserving three core rules:

- OpenGL 4.3+ Core only, zero vendor-only GL extensions, zero external runtime libraries, MPL-2.0 licensed.
- Stock `.utx`, `.u`, `.ukx`, `.usx`, `.unr`, and `.ut2` packages remain untouched so online checksums and UTComp stay valid.
- Stock parity and the neutral fast path stay intact when modern features are disabled.

## Modernized pipeline overview

Every new visual pass plugs into the existing multi-pass FBO architecture and is skipped when disabled.

```mermaid
flowchart LR
    A["SkyZone Pass"] --> B["Auto Sky IBL<br/>(Compute Prefilter)"]
    C["Opaque 3D + Tessellation<br/>(Linear PBR + Map Lights + DetailN)"] --> D["Depth + Normal/Rough G-Buffer"]
    B --> C
    D --> E["Half-Res Lighting<br/>(GTAO + BentN + SSGI + SSCS + SSR)"]
    E --> F["Refractive & Transparent Pass<br/>(Water, Lava, Glass, Soft Particles, Heat Haze)"]
    F --> G["Volumetrics & Glow<br/>(Light Shafts, 6-Mip Bloom, Coronas)"]
    G --> H["Tone Map + Upscale + AA<br/>(FSR1/SMAA/CAS, HDR10 or Dithered SDR)"]
    H --> I["Native-Res UI & Menus<br/>(Sharp HUD, MSAA Previews, In-Game Drawer)"]
```

## Version plan

| Version | Focus | Core deliverables |
| :--- | :--- | :--- |
| **v0.4.0** | Foundation, speed, ultrawide scaling, and remaining streaming polish | UT99 lightmapped wall batching with bicubic lightmaps (P1), fast table-driven Inflate + UT99 async PBO `.upbr` streaming (UT2004 background streaming shipped in `v0.3.8`), GL 4.1+ shader program binary cache (L8), ultrawide horizontal scaling (aspect-preserving pillarbox scaling + opt-in `HudAspectLock=16:9` for 21:9/32:9 monitors), bloom glass fix (G2), pack tooling polish (A2), structured logs + presets + installer (U1, U2, U3, U5, U8). *(Note: SSR/GTAO over smoke/glass shipped in `v0.3.7`; AMD Windows first-draw layout warmup and UT2004 background `StreamSidecars` shipped in `v0.3.8`.)* |
| **v0.5.0** | True map lighting, live SkyZone IBL, water, and linear PBR | Live SkyZone IBL capture + compute prefiltering, sidecar `.urgl_lights` clustered static map lights + lightmap luminance-gradient fallback (G12), Water/Slime/Lava/Glass refractive shader suite, 6-mip Karis-average bloom (G11), linear PBR lighting math (G5), roughness-aware SSR (G8). |
| **v0.6.0** | Shadows, SSGI, atmosphere, and deeper skin/detail PBR | Dual-lobe pre-integrated Skin SSS, Reoriented Detail Normals (`_DN`), POM self-shadowing, optional wetness/puddles, 1-bounce SSGI + bent normals, SSCS contact shadows, UT2004 soft `ShadowBitmapMaterial` + grate mask fix (S3), screen-space light shafts, optional height fog. *(Note: `EyeProfile`/`EyeAmbientLift`, `HairProfile`/`HairShift`, `Sheen`, `Clearcoat`, and `AlphaToCoverage` shipped in `v0.3.8`.)* |
| **v0.7.0** | Modern displays, 4K HUD, live UX, and GPU geometry | 3D `RenderScale` + FSR 1 spatial upscaling + SMAA 1x (G1, G10), HDR10/scRGB output probe + SDR dithering (BB7, G7), borderless fullscreen + multi-monitor + high-DPI + low-latency frame pacing (U9, U10, P10), sharp 4K HUD/font filtering, MSAA 3D menu previews (`MenuPreviewPBR` in UT99 Player Setup shipped in `v0.3.8`), built-in zero-dependency in-game settings drawer + live split-screen A/B wipe + `URGL DEBUG` buffer views, opt-in GPU Phong tessellation and height displacement. |
| **v1.0.0+** | Full polish and optional UE1/UE2 expansion | Cross-platform stability across all 7 UT99 and UT2004 builds, then evaluate thin ABI adapters for sister UE1/UE2 games (Unreal Gold v227k, Deus Ex, UT2003 / Unreal II). |

## Pillar 1: Lighting, global illumination, and shadows

### 1.1 Live SkyZone IBL capture and prefiltered environment maps
`AmbientIBL` currently uses a flat two-color hemisphere gradient, so brushed metal and visors reflect the same generic tint in `CTF-Face`, `DM-Deck16][`, and `DM-Rankin`.

- Capture the SkyZone rendered before the main pass into a low-resolution (64x64 or 128x128) octahedral or cubemap target on map load (and periodically for animated skies), then run a GL 4.3 compute shader to generate diffuse SH irradiance and roughness-prefiltered specular mips.
- Support optional per-map sidecar HDRI cubemaps (`EnvMaps/<MapName>.dds`) inside `.upbr` packs for indoor arenas without a SkyZone.
- Result: chrome armor, visors, wet stone, and metal decks reflect the actual sky, moon, lava glow, or neon palette of each map, with roughness blurring reflections physically.

### 1.2 Sidecar map light manifests and clustered per-pixel lighting
UT99 passes zero light positions to `URenderDevice`, which forces static PBR walls to shade from a camera-attached fake light whose highlights slide as the player turns. UT2004 sends at most 8 dynamic lights per draw and no directional data for BSP lightmaps.

- Static map lights never move. Unrealizer can export static `Light`, `Sunlight`, and emissive light actors from stock `.unr` and `.ut2` files into a small read-only sidecar manifest inside `.upbr` (for example `Maps/DM-Deck16.urgl_lights.ini` with position, radius, color, cone direction, and type).
- UrGLDrv identifies the active map from level package names and loads the sidecar manifest automatically without touching map packages or online checksums.
- A GL 4.3 compute shader bins active lights into a 3D view-frustum cluster grid (for example 16x9x24 clusters, supporting 256+ lights per map under 0.15 ms on modern GPUs).
- When no manifest exists (custom maps), fall back to lightmap luminance-gradient direction recovery (extending card G12 to both UT99 and UT2004) so highlights lock to bright lightmap regions instead of sliding with the camera.

### 1.3 One-bounce screen-space global illumination (SSGI) and bent normals
UrGLDrv already builds half-res depth, view normals, and `GL_RGBA16F` scene color for GTAO and SSR.

- Extend the half-res GTAO horizon trace to output bent normals (average unoccluded direction) and sample the HDR color buffer along visible directions for 1-bounce colored indirect diffuse light (SSGI).
- Green slime in `DM-Deck16][`, lava in `CTF-LavaGiant`, blue forcefields in `CTF-Coret`, and warm brick in `DM-Rankin` bounce colored light onto nearby walls, ceilings, and character armor.
- Keep `SSGIStrength` configurable and off in Stock and Competitive presets so competitive dark-corner readability stays untouched unless enabled.

### 1.4 Screen-space contact shadows (SSCS) and soft character shadows
- **Contact shadows in both games:** Run a short 8-to-12-step screen-space depth ray march toward the strongest local clustered or dynamic light after the opaque depth pass so feet, weapon pickups, health vials, and trim gain tight grounding shadows.
- **UT2004 soft `ShadowBitmapMaterial`:** Filter UT2004's low-res 128x128/256x256 character and vehicle shadow projectors with rotated Vogel-disk PCF blurring, distance-based softening, and alpha-cutout grate respect (card S3).
- **UT99 grounding occlusion:** Pair near-field GTAO with contact shadows under Gouraud pawns so characters feel grounded on bright floors even without engine shadow projectors.

## Pillar 2: Next-generation materials and specialty surfaces

### 2.1 Water, slime, lava, and glass shader suite
Because UrGLDrv already resolves scene depth (`depthResolve_`) and scene color before transparent draws, `UrGLDrv_Materials.ini` can tag surfaces via `SurfaceType=Water|Slime|Lava|Glass|Ice|Energy`:

- **Water and slime:** Depth-based Beer-Lambert absorption (clear shallow edges fading into deep murky water or glowing slime), dual-scrolling animated ripple normals driven by `uTime`, screen-space background refraction, Schlick Fresnel reflections (SSR + Sky IBL), soft shoreline foam where `sceneDepth - waterDepth < FoamDepth`, and projected animated caustics on submerged floors.
- **Lava and plasma:** Scrolling noise height mask driving an HDR blackbody temperature ramp (dark crust to white-hot fissures) feeding linear bloom, paired with subtle rising heat-haze refraction.
- **Glass, ice, and forcefields:** Fresnel sky/SSR reflections, subtle edge refraction, thickness tint, and roughness-blurred frosted glass.

### 2.2 Character material suite (skin, eyes, hair, cloth, clearcoat)
- **Shipped in v0.3.8:**
  - **Eye shader and recessed socket lift (`EyeProfile=1`, `EyeAmbientLift`):** Prevents recessed eye sockets (seen on ported UT3/UC2 characters) from crushing to black while adding a wet cornea catchlight.
  - **Hair shading and smooth cutouts (`HairProfile=1`, `HairShift`, `AlphaToCoverage`):** Shifted Kajiya-Kay anisotropic highlights along hair strands paired with opt-in `AlphaToCoverage` for smoother cutout edges.
  - **Cloth and leather sheen (`Sheen`, `SheenColor`, `SheenRoughness`):** Charlie micro-fiber grazing scatter for capes, fabric tunics, and leather straps.
  - **Dual-lobe Clearcoat (`Clearcoat`, `ClearcoatRoughness`):** Lacquered paint and glossy coating for UT2004 ONS vehicles, polished helmets, and visors.
- **Planned (v0.6.0):**
  - **Pre-integrated dual-lobe skin SSS:** Upgrade `SkinScatter` from wrap diffuse to reddish-orange shadow terminator scattering plus a controlled secondary micro-oil GGX lobe, keeping skin natural without wet plastic shine.
  - **Coverage-preserving alpha mipmaps (card G4):** Preserve hair and foliage silhouette density at distance alongside `AlphaToCoverage`.

### 2.3 Detail normals, POM self-shadowing, wetness, and linear PBR
- **Reoriented Detail Normal Maps (`_DN`, `DetailNormalScale`):** Blend tileable micro-grain normal maps (skin pores, brushed metal grain, concrete grit, cloth weave) over base `_N` maps via Reoriented Normal Mapping for crisp 4K close-ups at low VRAM cost.
- **POM heightfield self-shadowing (`POMSelfShadow`):** Add a 5-step heightfield march toward the dominant light direction inside the POM shader so recessed grates, bricks, and deck plates cast micro-shadows into their own crevices.
- **Optional wetness and rain puddles (`Wetness`, `_W` puddle mask):** Darkens porous stone albedo, flattens puddle normals, drops puddle roughness to `0.05` for crisp SSR, and supports optional procedural rain-ripple rings.
- **Linear PBR energy conservation and multi-pass bloom (cards G5 + G11):** Move PBR lighting into proper linear space (reviewed against every shipped pack) and upgrade bloom to a 6-mip Karis-average downsample/upsample chain for resolution-independent halos without specular firefly flicker.

## Pillar 3: Atmosphere, volumetrics, and FX

- **Screen-space light shafts (god rays):** Quarter-resolution depth-occluded radial scattering from SkyZone sun/moon directions or bright overhead skylights (`CTF-Face`, `ONS-Torlan`, `DM-Antalus`, `DM-Deck17`, `DM-Rankin`) with bilateral upsampling.
- **Height-layered atmospheric fog (optional per-map sidecar):** Replaces sharp linear fog cliffs with smooth exponential distance fog, ground mist, and subtle Mie forward scattering toward the sun. Disabled in Stock and Competitive presets.
- **Screen-space heat haze and shockwave distortion:** Optional distortion tag for explosions, Redeemer shockwaves, shock combos, and vehicle thrusters using the resolved scene buffer.
- **Depth-faded coronas and subtle lens glare:** Smoothly fade UT99/UT2004 coronas against resolved depth to stop hard on/off popping, with optional subtle anamorphic flare on high-HDR emitters.

## Pillar 4: Geometry and silhouette modernization

OpenGL 4.3 Core includes hardware tessellation shaders (`TCS` and `TES`) natively with zero extensions.

- **Distance-adaptive Phong tessellation (opt-in, `Tessellation=0..2`):** Smooths faceted low-poly silhouettes on UT99 characters, weapons, pipes, and arches using screen-space edge-length LOD. Guarded by a crease-angle threshold and UV-seam pinning so non-welded UV borders never crack. Disabled on cutouts, stencil shadow volumes, and UI.
- **Heightmap displacement mapping:** On tessellated world surfaces with `_H` or `_ORMH` height maps (stone walls, rocky cliffs, tiled floors), displace vertices along surface normals for real 3D silhouette depth at grazing angles.
- **Smooth vertex tangent reconstruction:** Compute welded smooth normals and MikkTSpace tangents on cached static and batched Gouraud buffers to eliminate 2x2 screen-space `dFdx/dFdy` normal-map block artifacts on curved meshes.

## Pillar 5: Anti-aliasing, upscaling, latency, and HDR displays

- **3D render scale with sharp native HUD (card G1):** Scale 3D rendering from `0.5x` (handhelds and iGPUs) up to `2.0x` (SSAA supersampling) while keeping HUD and menus at native pixels, paired with a zero-dependency single-frame edge-aware spatial upscaler (FSR 1 EASU + linear-space CAS).
- **SMAA 1x + Alpha-to-Coverage (cards G4 + G10):** Clean morphological anti-aliasing for when MSAA is disabled, preserving thin fences and grates without FXAA blur.
- **True HDR10 / scRGB display output (trial BB7):** Expose native 10-bit/16-bit HDR swapchains with `HdrPeakNits` and `HdrPaperWhite` calibration on supported Windows WGL and Linux Gamescope/Wayland HDR sessions, plus triangular 8-bit dithering (card G7) for banding-free SDR output.
- **Competitive frame pacing and low-latency sync (card P10):** Microsecond `MaxFPS` limiter, Adaptive VSync (`SwapInterval(-1)`), and 1-frame-in-flight `glFenceSync` cap to eliminate 1000 FPS coil whine, micro-stutter, and multi-frame driver queue lag.
- **Modern windowing (cards U9 + U10):** Borderless fullscreen mode with instant Alt-Tab, multi-monitor awareness, and native Wayland/Windows high-DPI scaling.

## Pillar 6: 4K UI, HUD, fonts, and live in-game UX

- **Crisp 4K HUD and font filtering:** Add `HudFilter=SharpBilinear|Bicubic|Nearest` for 2D UI draws so classic HUD icons, crosshairs, and bitmap fonts scale cleanly to 1440p and 4K.
- **Sidecar HD UI, HUD, and crosshair packs:** Support `_D` sidecars for HUD icons, crosshairs, weapon silhouettes, and menu backgrounds with clean zero-bias sRGB sampling.
- **Ultrawide horizontal scaling & HUD aspect lock (scheduled for v0.4.0, opt-in):** Add aspect-preserving pillarbox scaling (so 16:9 and 4:3 resolutions stay crisp and centered instead of stretching horizontally across 21:9/32:9 displays like `5120x1440`) alongside optional `HudAspectLock=16:9` to keep gameplay HUD elements, menus, and crosshairs unstretched on ultrawide monitors.
- **Unified MSAA 3D menu previews:** Bring `MenuPreviewPBR` to UT99 Player Setup alongside UT2004 Character/Weapon Select, render 3D previews into an MSAA target, and fix the trigger heuristic so in-world HUD actors stay untouched (card S10).
- **Built-in zero-dependency in-game settings drawer and live A/B split-screen:** Render a lightweight settings drawer using UrGLDrv's own 2D quad/font pass plus live `URGL` console commands (card U4) so players can switch presets (`Stock`, `Competitive`, `Modern`, `Ultra`, `Deck`), tune effects, toggle `.upbr` packs, and slide a real-time **Stock vs Modern split-screen wipe (`URGL SPLIT 0.5`)** without restarting.
- **Installer and safe mode (cards U5 + U6):** Clean install/off/uninstall scripts across all 7 targets plus automatic safe-mode fallback if a bad driver or config crashes at startup.

## Pillar 7: Zero-stutter streaming, VRAM budgets, and performance

- **Background worker pool + PBO streaming (cards L1, L4, L2):** Table-driven RFC 1951 Inflate (3 to 5x faster) on worker threads feeding OpenGL 4.3 Pixel Buffer Objects under a strict per-frame upload budget (for example 1.5 ms/frame), eliminating measured 20 to 45 ms pack hitches.
- **VRAM budget manager and 32-bit safety (card L6):** Track exact VRAM and RAM bytes, enforce `MaxVramMB` and `MaxSidecarRes`, and LRU-evict unused sidecars automatically to keep 32-bit Windows builds stable in 32-bot matches.
- **Shader binary cache + lazy compilation (card L8):** Core OpenGL 4.1+ `glGetProgramBinary` / `glProgramBinary` keyed by GPU, driver, and shader hash to drop cold startup from ~2 seconds to under 150 ms.
- **Full UT99 lightmapped wall batching (card P1):** Pass per-vertex lightmap chart bounds so UT99 keeps full draw-call batching even with `BicubicLightmaps=True`.

## Pillar 8: Pack authoring, debug views, and accessibility

- **Live buffer debug views (`URGL DEBUG`):** Inspect `Normals`, `Roughness`, `Metallic`, `AO`, `Height`, `Emissive`, `Depth`, `GTAO`, `SSGI`, `SSR`, `LightmapDir`, `MissingPBR`, and `Overdraw` inside either game.
- **Live hot-reload (`URGL RELOAD`) and `urgl_packlint` (cards A1, A3, A4):** Reload `TexturesPBR/` and `UrGLDrv_Materials.ini` live, support `urgl_pack.ini` metadata (game target, load priority, conflict reporting), and ship a standalone validator linked directly to `urgl_core`.
- **Clean and super-res capture (`URGL SHOT NOHUD 2X`, `URGL ABSHOT`):** Save HUD-free 4K/8K screenshots or exact same-frame Stock vs Modern pairs on demand.
- **Colorblind accessibility presets (card G14):** Optional Protanopia, Deuteranopia, and Tritanopia color matrices across world and HUD so team colors remain distinct.

## Game-by-game modernization summary

| Aspect | UT99 (UE1: v469f Linux/Win64/Win32 + v436 Win32) | UT2004 (UE2: v3374 Linux/Win64 + v3369 Win32) |
| :--- | :--- | :--- |
| Lighting and GI | Sidecar `.urgl_lights` map manifests + clustered PBR lighting + lightmap gradient fallback + SkyZone IBL + SSGI | Clustered static map lights + dynamic UE2 lights + live SkyZone IBL + SSGI + smooth UT2004 lightmap check (G16) |
| Shadows | Near-field GTAO + Bent Normals + SSCS contact shadows (grounds floating pawns) | Soft PCF/Vogel-disk `ShadowBitmapMaterial` character/vehicle shadows + grate mask fix (S3) + SSCS |
| Water, lava, glass | Depth-based slime (`DM-Deck16][`), lava (`CTF-LavaGiant`), ocean (`AS-Overlord`), refraction + foam + caustics | Depth-based water (`ONS-Torlan`, `DM-Antalus`), energy shields, glass refraction + vehicle/map SSR |
| Characters and weapons | Skin SSS + matte skin lock + smooth tangent reconstruction + opt-in Phong tessellation + `MenuPreviewPBR` parity | Dual-lobe Skin SSS + Eye socket lift & cornea catchlight + Hair anisotropic sheen & Alpha-to-Coverage + Vehicle Clearcoat |
| World geometry | Full wall batching with bicubic lightmaps (P1) + opt-in Phong tessellation & displacement on arches/pipes/walls | Terrain PBR continuity + DecoLayer Alpha-to-Coverage foliage + optional cliff/stone displacement + smooth static mesh tangents |
| UI, HUD, menus | Sharp 4K HUD/font filtering + MSAA Player Setup preview + `Coronas`/detail INI respect (S2) + UnrealEd 2.2 PBR preview | Sharp 4K HUD/font filtering + MSAA `SpinnyDude`/`SpinnyWeap` preview + Ultrawide HUD aspect lock + `MaterialSequence` fade parity (S4) |
| Performance and UX | Async PBO pack streaming + 32-bit VRAM budget + borderless fullscreen + low-latency frame pacer + live settings drawer | Async PBO pack streaming + 32-bit v3369 VRAM budget + borderless fullscreen + low-latency frame pacer + live settings drawer |

## Optional expansion track: sister UE1 and UE2 classics

Because `src/gl/` (`urgl_core`) is separated from engine ABIs, thin adapters can bring this modernization stack to closely related Unreal Engine titles after UT99 and UT2004 hit `v1.0.0`:

1. **Unreal Gold (OldUnreal v227k/v227i):** Shares nearly the exact UE1 render-device ABI with UT99 v469f, making outdoor single-player environments a natural fit for SkyZone IBL, water refraction, god rays, height fog, and SSGI.
2. **Deus Ex (v1112fm / Revision):** Large UE1 community still relying on legacy DX10/DX11 wrappers without PBR, HDR, GTAO, or SSR.
3. **Unreal II: The Awakening and UT2003 (UE2):** Close ABI cousins to UT2004 v3369.

## Honest renderer boundaries (out of scope)

- **Hardware ray tracing and full-scene cascaded shadow maps:** Both engines frustum-cull geometry on the CPU before `URenderDevice` sees it, so off-screen casters disappear as you turn. Sidecar light manifests, SSGI, SSCS, and soft engine shadow projectors solve the visual gap within real engine constraints.
- **Temporal upscalers (TAA, DLSS, FSR 2+, XeSS) and frame generation:** Neither engine exposes per-vertex motion vectors, and external vendor SDKs break UrGLDrv's zero-dependency MPL-2.0 rule. Single-frame spatial upscaling (FSR 1 + CAS) and SMAA/MSAA stay sharp and zero-lag.
- **Audio, physics, and skeletal mesh geometry overrides:** OpenAL/HRTF lives in `ALAudio`, and skeletal mesh replacements belong in `.ukx` packs where bones and hitboxes stay synchronized.

## Open implementation decisions (lock in per milestone)

- [ ] **v0.5.0:** Confirm `.urgl_lights` manifest schema shared between Unrealizer and UrGLDrv.
- [ ] **v0.5.0:** Confirm `SurfaceType` tags in `UrGLDrv_Materials.ini` for Water, Slime, Lava, and Glass.
- [ ] **v0.7.0:** Decide between a built-in zero-dependency GL overlay drawer vs console commands + native Advanced Options only.
- [ ] **v0.7.0:** Gate GPU Phong tessellation and displacement behind a quick visual seam/crack prototype on UT99 and UT2004 meshes.
- [ ] **v1.0.0+:** Decide whether to begin an Unreal Gold v227k adapter right after UT99/UT2004 `v1.0.0`.
