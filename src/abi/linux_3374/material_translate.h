// Material, texture and light translator for UrGLDrv, shared by the v3374 Linux, v3374 Win64, and
// v3369 Win32 adapters. All layout differences live in the ABI headers.
#pragma once

#include <cstdint>

#if defined(_WIN64)
#include "../../../include/ue2_abi_3374_win64.h"
#elif defined(_WIN32)
#include "../../../include/ue2_abi_3369_win32.h"
#else
#include "../../../include/ue2_abi_3374_linux.h"
#endif
#include "../../gl/gl_backend.h"
#include "../../gl/sidecar_pbr.h"

namespace urgl_linux {

struct CachedTexRef {
    std::uint64_t cacheId = 0;
    bool isCubemap = false;
    bool valid = false;
};

CachedTexRef CacheBaseTexture(urgl::UrGLBackend& backend, FBaseTexture* baseTex);

// Complete and publish queued replacements between flush replay and BeginFrame.
void PumpSidecars(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars, bool stream);

// Drops remembered per-texture pixel checks (cache ids may be reused after a flush).
void ForgetTextureAnalysis(std::uint64_t cacheId);
void ClearTextureAnalysis();

// detailTextures is the engine's URenderDevice.DetailTextures setting.
urgl::MaterialDesc TranslateMaterial(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars,
                                     UMaterial* material, UViewport* viewport, float timeSeconds,
                                     bool lightingOnly, bool detailTextures = true);

// litSphere is the bounding sphere the engine passed to EnableLighting.
urgl::LightDesc TranslateLight(const FDynamicLight* light, float scale,
                               const urgl::LitSphere& litSphere);

} // namespace urgl_linux
