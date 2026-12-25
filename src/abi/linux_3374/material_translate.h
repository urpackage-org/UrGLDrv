// OldUnreal UT2004 v3374 Linux material & texture translator for UrGLDrv.
#pragma once

#include <cstdint>

#include "../../../include/ue2_abi_3374_linux.h"
#include "../../gl/gl_backend.h"
#include "../../gl/sidecar_pbr.h"

namespace urgl_linux {

struct CachedTexRef {
    std::uint64_t cacheId = 0;
    bool isCubemap = false;
    bool valid = false;
};

CachedTexRef CacheBaseTexture(urgl::UrGLBackend& backend, FBaseTexture* baseTex);

// Drops remembered per-texture pixel checks (cache ids may be reused after a flush).
void ForgetTextureAnalysis(std::uint64_t cacheId);
void ClearTextureAnalysis();

urgl::MaterialDesc TranslateMaterial(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars,
                                     UMaterial* material, UViewport* viewport, float timeSeconds,
                                     bool lightingOnly);

} // namespace urgl_linux
