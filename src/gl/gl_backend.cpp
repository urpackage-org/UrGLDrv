#include "gl_backend.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace urgl {

namespace {

constexpr GLenum kGL_RG8 = 0x822B;
constexpr std::size_t kTextureStagingCapacity = 1024 * 1024;

struct GLTexFormatInfo {
    bool supported = false;
    bool compressed = false;
    GLenum internalFormat = 0;
    GLenum format = 0;
    GLenum type = 0;
    std::size_t blockBytes = 0;
    std::size_t bytesPerPixel = 0;
    bool swizzleGrayscale = false;
};

GLTexFormatInfo MapTexFormat(TexFormat fmt, bool hasS3tc) {
    switch (fmt) {
    case TexFormat::RGBA8:
        return {true, false, GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 0, 4, false};
    case TexFormat::RGB8:
        return {true, false, GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE, 0, 3, false};
    case TexFormat::L8:
        return {true, false, GL_R8, GL_RED, GL_UNSIGNED_BYTE, 0, 1, true};
    case TexFormat::RG8:
        return {true, false, kGL_RG8, GL_RG, GL_UNSIGNED_BYTE, 0, 2, false};
    case TexFormat::G16:
        return {true, false, GL_R16, GL_RED, GL_UNSIGNED_SHORT, 0, 2, true};
    case TexFormat::DXT1:
        if (!hasS3tc) return {};
        return {true, true, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 0, 8, 0, false};
    case TexFormat::DXT3:
        if (!hasS3tc) return {};
        return {true, true, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, 16, 0, false};
    case TexFormat::DXT5:
        if (!hasS3tc) return {};
        return {true, true, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, 16, 0, false};
    case TexFormat::BC4:
        return {true, true, GL_COMPRESSED_RED_RGTC1, 0, 0, 8, 0, true};
    case TexFormat::BC5:
        return {true, true, GL_COMPRESSED_RG_RGTC2, 0, 0, 16, 0, false};
    case TexFormat::BC7:
        return {true, true, GL_COMPRESSED_RGBA_BPTC_UNORM, 0, 0, 16, 0, false};
    default:
        return {};
    }
}

bool MinCompressedMipSize(int w, int h, std::size_t blockBytes, std::size_t* outBytes) {
    if (w <= 0 || h <= 0 || blockBytes == 0 || !outBytes) return false;
    const std::size_t bw = (static_cast<std::size_t>(w) + 3u) / 4u;
    const std::size_t bh = (static_cast<std::size_t>(h) + 3u) / 4u;
    const std::size_t maxSize = std::numeric_limits<std::size_t>::max();
    if (bw > maxSize / bh) return false;
    const std::size_t blocks = bw * bh;
    if (blocks > maxSize / blockBytes) return false;
    *outBytes = blocks * blockBytes;
    return true;
}

bool MinUncompressedMipSize(int w, int h, std::size_t bytesPerPixel, std::size_t* outBytes) {
    if (w <= 0 || h <= 0 || bytesPerPixel == 0 || !outBytes) return false;
    const std::size_t sw = static_cast<std::size_t>(w);
    const std::size_t sh = static_cast<std::size_t>(h);
    const std::size_t maxSize = std::numeric_limits<std::size_t>::max();
    if (sw > maxSize / sh) return false;
    const std::size_t pixels = sw * sh;
    if (pixels > maxSize / bytesPerPixel) return false;
    *outBytes = pixels * bytesPerPixel;
    return true;
}

void SetTexture2DParameters(const GLApi& gl, const TextureUploadDesc& desc, int mipCount,
                            bool swizzleGrayscale) {
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mipCount - 1);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                      mipCount > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S,
                      desc.uClamp == TexClamp::Clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
                      desc.vClamp == TexClamp::Clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    if (swizzleGrayscale) {
        const GLint swizzle[4] = {static_cast<GLint>(GL_RED), static_cast<GLint>(GL_RED),
                                  static_cast<GLint>(GL_RED), static_cast<GLint>(GL_ONE)};
        gl.TexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
    } else {
        const GLint swizzle[4] = {static_cast<GLint>(GL_RED), static_cast<GLint>(GL_GREEN),
                                  static_cast<GLint>(GL_BLUE), static_cast<GLint>(GL_ALPHA)};
        gl.TexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
    }
}

GLenum MapCompareFunc(std::int32_t fn) {
    const int clamped = std::clamp(fn, 1, 8);
    return GL_NEVER + static_cast<GLenum>(clamped - 1);
}

GLenum MapStencilOp(std::int32_t op) {
    switch (op) {
    case 1: return GL_KEEP;
    case 2: return GL_ZERO;
    case 3: return GL_REPLACE;
    case 4: return GL_INCR;
    case 5: return GL_DECR;
    case 6: return GL_INVERT;
    case 7: return GL_INCR_WRAP;
    case 8: return GL_DECR_WRAP;
    default: return GL_KEEP;
    }
}

bool MapPrimitive(PrimitiveType type, std::int32_t numPrimitives, GLenum* outMode,
                  GLsizei* outCount) {
    if (numPrimitives <= 0) return false;
    const std::int64_t n = numPrimitives;
    std::int64_t count = 0;
    GLenum mode = GL_TRIANGLES;
    switch (type) {
    case PrimitiveType::TriangleList:
        mode = GL_TRIANGLES;
        count = n * 3;
        break;
    case PrimitiveType::TriangleStrip:
        mode = GL_TRIANGLE_STRIP;
        count = n + 2;
        break;
    case PrimitiveType::TriangleFan:
        mode = GL_TRIANGLE_FAN;
        count = n + 2;
        break;
    case PrimitiveType::PointList:
        mode = GL_POINTS;
        count = n;
        break;
    case PrimitiveType::LineList:
        mode = GL_LINES;
        count = n * 2;
        break;
    default:
        return false;
    }
    // Every supported mode expands a positive primitive count by at least one vertex per primitive.
    if (count > std::numeric_limits<GLsizei>::max()) {
        return false;
    }
    *outMode = mode;
    *outCount = static_cast<GLsizei>(count);
    return true;
}

constexpr std::size_t AlignUp16(std::size_t n) {
    return (n + 15u) & ~static_cast<std::size_t>(15u);
}

constexpr std::size_t kMaxDynamicUploadBytes = 1u << 30;

Vec3 ComputeCamWorldPos(const Mat4& view) {
    const float tx = view.m[12];
    const float ty = view.m[13];
    const float tz = view.m[14];
    return {
        -(tx * view.m[0] + ty * view.m[1] + tz * view.m[2]),
        -(tx * view.m[4] + ty * view.m[5] + tz * view.m[6]),
        -(tx * view.m[8] + ty * view.m[9] + tz * view.m[10]),
    };
}

// A camera that moved further than this since the last frame belongs to the sky zone.
constexpr float kMaxWorldEyeStep = 2000.0f;

// Edges in pixels of a block in kGtaoBlockFragmentShaderSrc and a tile in kGtaoMarkFragmentShaderSrc.
constexpr int kGtaoBlock = 8;
constexpr int kGtaoMarkTile = 32;

bool EyesWithin(const Vec3& a, const Vec3& b, float distance) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz <= distance * distance;
}

// Whether an input of a material can be read. `ref` is a kExpr reference, and `readable` has a bit
// for each stage that gives a color. The steps of a mix only read earlier ones. With `alphaOnly`
// an input that gives a step no more than its color does not count.
bool CanRead(const MaterialDesc& mat, std::uint32_t readable, std::int32_t ref,
             bool alphaOnly = false) {
    if (ref >= kExprNodeBase && ref < kExprNodeBase + static_cast<int>(kMaxCombineNodes)) {
        const CombineNode& node = mat.combineNodes[ref - kExprNodeBase];
        const auto can = [&](std::int32_t arg) {
            return arg >= ref || CanRead(mat, readable, arg, alphaOnly);
        };
        if (alphaOnly) {
            if (node.alphaOp == AlphaOp::UseMask) return can(node.mask);
            if (node.alphaOp == AlphaOp::UseAlphaMat1) return can(node.arg1);
            if (node.alphaOp == AlphaOp::UseAlphaMat2) return can(node.arg2);
            return can(node.arg1) && can(node.arg2);
        }
        return can(node.arg1) && can(node.arg2) && can(node.mask);
    }
    if (ref < kExprStageBase || ref >= static_cast<int>(kMaxTexStages)) return true;
    return ((readable >> ref) & 1u) != 0;
}

// Whether the pictures of a material are mixed by its list of steps, or picked by reference. Only
// the mixing twin of a surface program reads those fields.
bool NeedsMixing(const MaterialDesc& mat) {
    return mat.numCombineNodes > 0 || mat.diffuseExprRef >= 0 || mat.specularExprRef >= 0 ||
           mat.selfIllumExprRef >= 0 || mat.combinerExprRef >= 0 || mat.specMaskExpr >= 0 ||
           mat.selfIllumMaskExpr >= 0 || mat.alphaExpr >= 0;
}

struct Overlays {
    bool selfIllum = false;
    bool specular = false;
};

// Which overlays a Shader can show. A picture that is not there reads as white, so it must neither
// glow or shine itself nor open the mask for the whole surface.
Overlays UsableOverlays(const MaterialDesc& mat, std::uint32_t readable) {
    const auto usable = [&](std::int32_t exprRef, int slot, bool isMask) {
        if (exprRef >= 0) return CanRead(mat, readable, exprRef);
        const TexStageDesc& stage = mat.stages[slot];
        const bool used = ((mat.legacySlotMask >> slot) & 1u) != 0 &&
                          (stage.isValid || stage.hasConstColor);
        return used ? ((readable >> slot) & 1u) != 0 : isMask;
    };
    Overlays out{};
    out.selfIllum =
        usable(mat.selfIllumExprRef, 4, false) && usable(mat.selfIllumMaskExpr, 5, true);
    out.specular = usable(mat.specularExprRef, 2, false) &&
                   (mat.modulateSpecular2X || usable(mat.specMaskExpr, 3, true));
    return out;
}

// Eye, hair, cloth and clear coat layers need the PBR program even without any PBR map.
bool HasCharacterLayers(const MaterialDesc& mat) {
    return mat.eyeProfile || mat.eyeAmbientLift > 0.0f || mat.hairProfile || mat.sheen > 0.0f ||
           mat.clearcoat > 0.0f;
}

bool IsIdentityView(const Mat4& view) {
    const Mat4 identity = Mat4::Identity();
    return std::equal(std::begin(view.m), std::end(view.m), std::begin(identity.m));
}

bool IsAffineColumn(const Mat4& m, float eps = 1e-5f) {
    return std::fabs(m.m[3]) < eps && std::fabs(m.m[7]) < eps && std::fabs(m.m[11]) < eps;
}

bool IsAffineMvp(const Mat4& model, const Mat4& view, const Mat4& proj) {
    if (IsAffineColumn(model, 1e-7f) && IsAffineColumn(view, 1e-7f)) {
        if (IsAffineColumn(proj, 1e-7f)) return true;
        const float p0 = proj.m[3];
        const float p1 = proj.m[7];
        const float p2 = proj.m[11];
        const float v0 = view.m[0] * p0 + view.m[1] * p1 + view.m[2] * p2;
        const float v1 = view.m[4] * p0 + view.m[5] * p1 + view.m[6] * p2;
        const float v2 = view.m[8] * p0 + view.m[9] * p1 + view.m[10] * p2;
        const float m0 = model.m[0] * v0 + model.m[1] * v1 + model.m[2] * v2;
        const float m1 = model.m[4] * v0 + model.m[5] * v1 + model.m[6] * v2;
        const float m2 = model.m[8] * v0 + model.m[9] * v1 + model.m[10] * v2;
        return std::fabs(m0) < 1e-5f && std::fabs(m1) < 1e-5f && std::fabs(m2) < 1e-5f;
    }
    const Mat4 mv = Mat4::Multiply(model, view);
    const Mat4 mvp = Mat4::Multiply(mv, proj);
    return IsAffineColumn(mvp);
}

} // namespace

void UrGLBackend::Log(const char* fmt, ...) const {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (log_) log_(buf);
    else std::fprintf(stderr, "%s\n", buf);
}

void URGL_APIENTRY UrGLBackend::DebugCallback(GLenum, GLenum type, GLuint id, GLenum, GLsizei,
                                              const GLchar* message, const void* user) {
    if (type != GL_DEBUG_TYPE_ERROR || !user) return;
    // GL hands back the pointer we registered, which was a non-const backend.
    auto* self = static_cast<UrGLBackend*>(const_cast<void*>(user));
    const std::lock_guard<std::mutex> lock(self->debugMutex_);
    if (self->debugQueued_ >= kDebugQueueSize) return; // drop: the frame is already flooded
    DebugMessage& slot = self->debugQueue_[self->debugQueued_++];
    slot.id = id;
    std::snprintf(slot.text, sizeof(slot.text), "%s", message ? message : "");
}

void UrGLBackend::DrainDebugMessages() {
    std::array<DebugMessage, kDebugQueueSize> pending;
    std::size_t count = 0;
    {
        const std::lock_guard<std::mutex> lock(debugMutex_);
        count = debugQueued_;
        std::copy_n(debugQueue_.begin(), count, pending.begin());
        debugQueued_ = 0;
    }
    for (std::size_t i = 0; i < count && debugLogged_ < kMaxDebugLogged; ++i) {
        Log("UrGLDrv: GL error %u: %s", pending[i].id, pending[i].text);
        if (++debugLogged_ == kMaxDebugLogged) {
            Log("UrGLDrv: further GL errors are not logged");
        }
    }
}

void UrGLBackend::CountFrame() {
    const auto now = FrameTiming::Clock::now();
    const auto event = timing_.Record(now, frameCounter_);
    if (event == FrameTiming::Event::Slow) {
        Log("UrGLDrv: FPS slow frame: %.3f ms ending at frame %llu (%.3fs since first frame)",
            timing_.lastMs, static_cast<unsigned long long>(frameCounter_),
            std::chrono::duration<double>(now - timing_.first).count());
    } else if (event == FrameTiming::Event::Gap) {
        Log("UrGLDrv: FPS gap: %.1f ms ending at frame %llu (excluded from summary)",
            timing_.lastMs, static_cast<unsigned long long>(frameCounter_));
    }
}

void UrGLBackend::LogFpsSummary() {
    const auto& t = timing_;
    if (t.slow) {
        Log("UrGLDrv: FPS slow frames: %llu (100 to <1000 ms), worst %.3f ms at frame %llu "
            "(%.3fs since first frame)", static_cast<unsigned long long>(t.slow), t.maxMs,
            static_cast<unsigned long long>(t.worstFrame),
            std::chrono::duration<double>(t.worst - t.first).count());
    }
    if (t.frames && t.seconds > 0.0) {
        Log("UrGLDrv: FPS summary: %.1f avg (%llu frames in %.2fs, min/max frame %.1f/%.1f ms)",
            static_cast<double>(t.frames) / t.seconds,
            static_cast<unsigned long long>(t.frames), t.seconds, t.minMs, t.maxMs);
    }
    timing_ = {};
}

void UrGLBackend::FlushDiagnostics() {
    DrainDebugMessages();
}

void UrGLBackend::TraceNote(const char* note) const {
    if (!TracingDraws() || !note) return;
    Log("UrGLDrv: trace: %s", note);
}

void UrGLBackend::TraceDraw(const char* kind, int count) {
    if (!TracingDraws()) return;
    const bool affineMvp = IsAffineMvp(state_.model, state_.view, state_.proj);
    const bool perspProj = !IsAffineColumn(state_.proj);
    const Vec3 eye = ComputeCamWorldPos(state_.view);
    const MaterialDesc& m = state_.material;
    Log("UrGLDrv: trace: #%u %s n=%d off=%d sd=%zu aff=%d persp=%d blend=%d zT=%d zW=%d mode=%d "
        "vp=%d,%d,%dx%d proj=[%.3f,%.3f,%.3f,%.3f|%.3f,%.3f] eye=(%.0f,%.0f,%.0f) detail=%d/%d "
        "color=%d/%d dyn=%d stat=%d 2x=%d lm=%d only=%d mix=%d ambient=%.2f,%.2f,%.2f",
        traceDrawIndex_++, kind, count, state_.offscreenTarget ? 1 : 0, StateDepth(),
        affineMvp ? 1 : 0, perspProj ? 1 : 0, static_cast<int>(m.blendMode), m.zTest ? 1 : 0,
        m.zWrite ? 1 : 0, static_cast<int>(m.mode), state_.viewport.x, state_.viewport.y,
        state_.viewport.w, state_.viewport.h, state_.proj.m[0], state_.proj.m[5], state_.proj.m[10],
        state_.proj.m[11], state_.proj.m[14], state_.proj.m[15], eye.x, eye.y, eye.z,
        m.hasDetail ? 1 : 0, m.detailCoordStage, glState_.hasColor ? 1 : 0,
        m.useVertexColor ? 1 : 0, state_.useDynamicLighting ? 1 : 0,
        state_.useStaticLighting ? 1 : 0, state_.modulateLighting2X ? 1 : 0,
        state_.lightmapCacheId != 0 ? 1 : 0, state_.lightingOnly ? 1 : 0, NeedsMixing(m) ? 1 : 0,
        state_.ambientLight.r, state_.ambientLight.g, state_.ambientLight.b);
}

void UrGLBackend::SetAnisotropy(int level) {
    anisotropy_ = std::clamp(level, 1, 16);
}

void UrGLBackend::SetMenuPreviewPbr(bool enable) {
    menuPreviewPbr_ = enable;
    materialDirty_ = true;
}

void UrGLBackend::SetAlphaToCoverage(bool enable) {
    alphaToCoverage_ = enable;
    materialDirty_ = true;
}

bool UrGLBackend::UseAlphaToCoverage(const MaterialDesc& mat) const {
    return alphaToCoverage_ && scene_.multisampled && scene_.active.samples > 1 &&
           !state_.offscreenTarget && !uiPhase_ && mat.blendMode == BlendMode::Overwrite &&
           !mat.alphaHud && (mat.alphaTest || mat.alphaCutout > 0.0f);
}

void UrGLBackend::DisableAlphaToCoverage() {
    gl_.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glState_.alphaToCoverage = false;
}

void UrGLBackend::SetPom(bool enable, float scale) {
    pomEnabled_ = enable;
    if (std::isfinite(scale)) pomScale_ = std::clamp(scale, 0.0f, 0.1f);
    materialDirty_ = true;
}

void UrGLBackend::SetSpecularAA(bool enable) {
    specularAA_ = enable;
    materialDirty_ = true;
}

void UrGLBackend::SetSkinScatter(bool enable) {
    skinScatter_ = enable;
    materialDirty_ = true;
}

void UrGLBackend::SetAmbientIbl(bool enable) {
    ambientIbl_ = enable;
    materialDirty_ = true;
}

void UrGLBackend::SetBicubicLightmaps(bool enable) {
    bicubicLightmaps_ = enable;
    objectLightDirty_ = true;
}

void UrGLBackend::SetToneMap(int mode, float exposure) {
    toneMapMode_ = std::clamp(mode, 0, 3);
    if (std::isfinite(exposure)) exposure_ = std::clamp(exposure, 0.1f, 8.0f);
    viewFogDirty_ = true;
}

void UrGLBackend::SetSoftParticles(bool enable, float depth) {
    softParticles_ = enable;
    if (std::isfinite(depth)) softParticleDepth_ = std::clamp(depth, 1.0f, 256.0f);
    materialDirty_ = true;
}

void UrGLBackend::SetGtao(bool enable, float strength, float radius) {
    gtaoEnabled_ = enable;
    if (std::isfinite(strength)) gtaoStrength_ = std::clamp(strength, 0.0f, 1.5f);
    if (std::isfinite(radius)) gtaoRadius_ = std::clamp(radius, 1.0f, 256.0f);
}

void UrGLBackend::SetSsr(bool enable, float strength) {
    ssrEnabled_ = enable;
    if (std::isfinite(strength)) ssrStrength_ = std::clamp(strength, 0.0f, 1.0f);
}

void UrGLBackend::SetFxaa(bool enable) {
    fxaaEnabled_ = enable;
}

void UrGLBackend::SetSharpen(float amount) {
    if (std::isfinite(amount)) sharpen_ = std::clamp(amount, 0.0f, 1.0f);
}

void UrGLBackend::SetDetailMax(int octaves) {
    detailMax_ = std::clamp(octaves, 1, 3);
}

void UrGLBackend::ApplyConfig(const Config& config) {
    SetMsaaSamples(config.msaa);
    SetBloom(config.bloom, config.bloomThreshold, config.bloomIntensity);
    SetToneMap(config.toneMap, config.exposure);
    SetSoftParticles(config.softParticles, config.softParticleDepth);
    SetGtao(config.gtao, config.gtaoStrength, config.gtaoRadius);
    SetSsr(config.ssr, config.ssrStrength);
    SetFxaa(config.fxaa);
    SetSharpen(config.sharpen);
    SetAnisotropy(config.anisotropy);
    SetSidecarPbr(config.sidecarPbr);
    SetSidecarDiffuse(config.sidecarDiffuse);
    SetMenuPreviewPbr(config.menuPreviewPbr);
    SetAlphaToCoverage(config.alphaToCoverage);
    SetPom(config.pom, config.pomScale);
    SetSpecularAA(config.specularAA);
    SetSkinScatter(config.skinScatter);
    SetAmbientIbl(config.ambientIbl);
    SetBicubicLightmaps(config.bicubicLightmaps);
    SetOneXBlending(config.oneXBlending);
    SetDetailMax(config.detailMax);
    configApplied_ = true;
}

bool UrGLBackend::HasGLExtension(const char* name) const {
    if (!name || !gl_.GetStringi) return false;
    GLint numExt = 0;
    gl_.GetIntegerv(GL_NUM_EXTENSIONS, &numExt);
    if (numExt <= 0) return false;
    for (GLint i = 0; i < numExt; ++i) {
        const GLubyte* ext = gl_.GetStringi(GL_EXTENSIONS, static_cast<GLuint>(i));
        if (ext && std::strcmp(reinterpret_cast<const char*>(ext), name) == 0) return true;
    }
    return false;
}

bool UrGLBackend::EnsureShaderPair(ShaderPair& pair, bool pbr, bool soft, bool ssr,
                                   const char* failure) {
    if (pair.plain.Handle()) return true;
    if (pair.attempted) return false;
    pair.attempted = true;
    glState_.programBound = false;
    glState_.program = 0;
    const bool ok = pair.plain.Init(gl_, log_, pbr, soft, ssr, false);
    if (!ok) {
        Log("UrGLDrv: %s", failure);
    } else if (!pair.mixing.Init(gl_, log_, pbr, soft, ssr, true)) {
        Log("UrGLDrv: shader init for mixed materials failed; drawing them simplified");
    }
    return ok;
}

void UrGLBackend::WarmupShaders(bool sidecarsActive, bool warmVertexLayouts) {
    if (!ready_) return;
    PrepareSceneTargets(/*shadersOnly=*/true);
    const bool pbr = sidecarPbr_ && sidecarsActive;
    const bool reflections = ssrEnabled_ && ssrStrength_ > 0.0f;
    const bool newPbr = pbr && !pbrShader_.attempted && EnsurePbrShader();
    // The stock programs stall as well, so this does not wait for a texture pack.
    if (warmVertexLayouts && (newPbr || !layoutWarmupRequested_)) {
        layoutWarmupRequested_ = true;
        const auto* vendor = reinterpret_cast<const char*>(gl_.GetString(GL_VENDOR));
        layoutWarmupPending_ = vendor && (std::strstr(vendor, "ATI Technologies") ||
                                           std::strstr(vendor, "Advanced Micro Devices") ||
                                           std::strstr(vendor, "AMD"));
        // Only PBR surfaces are traced.
        ssrWarmupPending_ = layoutWarmupPending_ && reflections && PbrShaderHandle();
        compositeWarmupPending_ = layoutWarmupPending_;
    }
    if (pbr && reflections && StockSsrShaderHandle()) EnsurePbrSsrShader();
}

bool UrGLBackend::HasSsrCaps() const {
    return gl_.DrawBuffers && gl_.ReadBuffer && gl_.ColorMaski && gl_.ClearBufferfv;
}

bool UrGLBackend::EnsureStockSsrShader() {
    return EnsureShaderPair(stockSsrShader_, false, false, true,
                            "stock SSR shader init failed; SSR disabled");
}

bool UrGLBackend::EnsurePbrShader() {
    return EnsureShaderPair(pbrShader_, true, false, false,
                            "PBR shader init failed; falling back to stock shader");
}

bool UrGLBackend::EnsurePbrSsrShader() {
    return EnsureShaderPair(pbrSsrShader_, true, false, true,
                            "PBR SSR shader init failed; falling back to stock SSR shader");
}

bool UrGLBackend::EnsureSoftShader() {
    return EnsureShaderPair(softShader_, false, true, false,
                            "soft-particle shader init failed; soft particles disabled");
}

bool UrGLBackend::CheckGLErrors(const char* stage) {
    if (!gl_.GetError) return false;
    bool found = false;
    for (int i = 0; i < 16; ++i) {
        const GLenum err = gl_.GetError();
        if (err == 0u) break; // GL_NO_ERROR
        found = true;
        if (i < 8 && debugLogged_ < kMaxDebugLogged) {
            Log("UrGLDrv: OpenGL error 0x%04x during %s", static_cast<unsigned>(err),
                stage ? stage : "unknown");
            if (++debugLogged_ == kMaxDebugLogged) {
                Log("UrGLDrv: further GL errors are not logged");
            }
        }
    }
    return found;
}

bool UrGLBackend::InitPipelineObjects() {
    // Compile only the lean stock shader during Init() so cold first-run startup never stalls
    // the UI thread compiling unused PBR/SSR/soft-particle variants.
    if (!EnsureShaderPair(stockShader_, false, false, false, "shader init failed")) return false;

    gl_.GenVertexArrays(1, &vao_);
    gl_.BindVertexArray(vao_);

    dynVbo_.assign(kRingSlots, 0);
    dynIbo_.assign(kRingSlots, 0);
    gl_.GenBuffers(kRingSlots, dynVbo_.data());
    gl_.GenBuffers(kRingSlots, dynIbo_.data());
    gl_.GenBuffers(1, &quadIbo_);
    gl_.GenBuffers(1, &uboViewFog_);
    gl_.GenBuffers(1, &uboObjectLight_);
    gl_.GenBuffers(1, &uboMaterial_);

    // Triple-buffered streaming dynamic ring buffers (rotate on wrap so saved slices stay valid).
    // Start full so the first upload picks a checked slot even before BeginFrame.
    dynVboIndex_ = 0;
    dynVboSlots_.assign(kRingSlots, {});
    dynVboOffset_ = dynVboCapacity_ = kDynVboInitialCapacity;
    dynIboIndex_ = 0;
    dynIboSlots_.assign(kRingSlots, {});
    dynIboOffset_ = dynIboCapacity_ = kDynIboInitialCapacity;

    // Prebuild quad index buffer for up to kMaxQuads quads (uint32 indices).
    std::vector<std::uint32_t> quadIndices;
    quadIndices.resize(static_cast<std::size_t>(kMaxQuads) * 6);
    for (std::uint32_t q = 0; q < kMaxQuads; ++q) {
        const std::uint32_t v = q * 4;
        const std::size_t i = static_cast<std::size_t>(q) * 6;
        quadIndices[i + 0] = v + 0;
        quadIndices[i + 1] = v + 1;
        quadIndices[i + 2] = v + 2;
        quadIndices[i + 3] = v + 0;
        quadIndices[i + 4] = v + 2;
        quadIndices[i + 5] = v + 3;
    }
    gl_.BindBuffer(GL_ARRAY_BUFFER, quadIbo_);
    gl_.BufferData(GL_ARRAY_BUFFER,
                   static_cast<GLsizeiptr>(quadIndices.size() * sizeof(std::uint32_t)),
                   quadIndices.data(), GL_STATIC_DRAW);
    gl_.BindVertexArray(0);

    // Allocate std140 UBO storage and bind fixed binding points 0, 1, 2.
    gl_.BindBuffer(GL_UNIFORM_BUFFER, uboViewFog_);
    gl_.BufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(sizeof(ViewFogUBO)), nullptr,
                   GL_DYNAMIC_DRAW);
    gl_.BindBuffer(GL_UNIFORM_BUFFER, uboObjectLight_);
    gl_.BufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(sizeof(ObjectLightUBO)), nullptr,
                   GL_DYNAMIC_DRAW);
    gl_.BindBuffer(GL_UNIFORM_BUFFER, uboMaterial_);
    gl_.BufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(sizeof(MaterialUBO)), nullptr,
                   GL_DYNAMIC_DRAW);
    gl_.BindBuffer(GL_UNIFORM_BUFFER, 0);
    gl_.BindBufferBase(GL_UNIFORM_BUFFER, 0, uboViewFog_);
    gl_.BindBufferBase(GL_UNIFORM_BUFFER, 1, uboObjectLight_);
    gl_.BindBufferBase(GL_UNIFORM_BUFFER, 2, uboMaterial_);

    // 1x1 white 2D fallback texture.
    const std::uint8_t white[4] = {255, 255, 255, 255};
    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl_.GenTextures(1, &whiteTex2D_);
    gl_.BindTexture(GL_TEXTURE_2D, whiteTex2D_);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    if (glState_.activeTexUnit < glState_.boundTex2D.size())
        glState_.boundTex2D[glState_.activeTexUnit] = 0;

    // 1x1 black cubemap fallback texture.
    const std::uint8_t black[4] = {0, 0, 0, 255};
    gl_.GenTextures(1, &blackCubemap_);
    gl_.BindTexture(GL_TEXTURE_CUBE_MAP, blackCubemap_);
    for (int f = 0; f < static_cast<int>(kMaxCubemapFaces); ++f) {
        gl_.TexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + static_cast<GLenum>(f), 0, GL_RGBA8, 1, 1,
                       0, GL_RGBA, GL_UNSIGNED_BYTE, black);
    }
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_BASE_LEVEL, 0);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAX_LEVEL, 0);
    gl_.BindTexture(GL_TEXTURE_CUBE_MAP, 0);

    InitSamplers();
    gl_.Enable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
    return true;
}

void UrGLBackend::InitSamplers() {
    // Samplers: 0=WW, 1=WC, 2=CW, 3=CC (trilinear, lodBias_, up to 8x aniso),
    // 4=Clamp/Clamp linear with 0 bias and 1x aniso (lightmaps/render targets).
    GLint major = 0, minor = 0;
    gl_.GetIntegerv(GL_MAJOR_VERSION, &major);
    gl_.GetIntegerv(GL_MINOR_VERSION, &minor);
    hasS3tc_ = HasGLExtension("GL_EXT_texture_compression_s3tc");
    float maxAniso = 0.0f;
    if (major > 4 || (major == 4 && minor >= 6) ||
        HasGLExtension("GL_ARB_texture_filter_anisotropic") ||
        HasGLExtension("GL_EXT_texture_filter_anisotropic")) {
        gl_.GetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    }
    const bool useAniso = (maxAniso >= 2.0f);
    const float targetAniso =
        useAniso ? std::min(static_cast<float>(anisotropy_), maxAniso) : 1.0f;

    gl_.GenSamplers(static_cast<GLsizei>(kSamplerCount), samplers_.data());
    constexpr GLenum kWrapModes[4][2] = {
        {GL_REPEAT, GL_REPEAT},
        {GL_REPEAT, GL_CLAMP_TO_EDGE},
        {GL_CLAMP_TO_EDGE, GL_REPEAT},
        {GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE},
    };
    for (std::size_t i = 0; i < 4; ++i) {
        const GLuint s = samplers_[i];
        gl_.SamplerParameteri(s, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        gl_.SamplerParameteri(s, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_S, static_cast<GLint>(kWrapModes[i][0]));
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_T, static_cast<GLint>(kWrapModes[i][1]));
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_R, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        gl_.SamplerParameterf(s, GL_TEXTURE_LOD_BIAS, lodBias_);
        if (useAniso) gl_.SamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY, targetAniso);
    }
    for (const std::size_t i : {std::size_t{4}, std::size_t{9}}) {
        const GLuint s = samplers_[i];
        const auto filter = static_cast<GLint>(i == 4 ? GL_LINEAR : GL_NEAREST);
        gl_.SamplerParameteri(s, GL_TEXTURE_MIN_FILTER, filter);
        gl_.SamplerParameteri(s, GL_TEXTURE_MAG_FILTER, filter);
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_R, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        gl_.SamplerParameterf(s, GL_TEXTURE_LOD_BIAS, 0.0f);
        if (useAniso) gl_.SamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY, 1.0f);
    }
    for (std::size_t i = 0; i < 4; ++i) {
        const GLuint s = samplers_[5 + i];
        // Stock UT99 PF_NoSmooth: blocky up close, still mipmapped in the distance.
        gl_.SamplerParameteri(s, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
        gl_.SamplerParameteri(s, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_S, static_cast<GLint>(kWrapModes[i][0]));
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_T, static_cast<GLint>(kWrapModes[i][1]));
        gl_.SamplerParameteri(s, GL_TEXTURE_WRAP_R, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        gl_.SamplerParameterf(s, GL_TEXTURE_LOD_BIAS, 0.0f);
        if (useAniso) gl_.SamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY, 1.0f);
    }
}

void UrGLBackend::DestroyPipelineObjects() {
    for (ShaderPair* pair :
         {&stockShader_, &stockSsrShader_, &pbrShader_, &pbrSsrShader_, &softShader_}) {
        pair->plain.Destroy(gl_);
        pair->mixing.Destroy(gl_);
        pair->attempted = false;
    }
    bool anySampler = false;
    for (GLuint s : samplers_) anySampler = anySampler || (s != 0);
    if (anySampler) {
        gl_.DeleteSamplers(static_cast<GLsizei>(kSamplerCount), samplers_.data());
        samplers_.fill(0);
    }
    if (whiteTex2D_) {
        gl_.DeleteTextures(1, &whiteTex2D_);
        whiteTex2D_ = 0;
    }
    if (blackCubemap_) {
        gl_.DeleteTextures(1, &blackCubemap_);
        blackCubemap_ = 0;
    }
    if (uboViewFog_) {
        gl_.DeleteBuffers(1, &uboViewFog_);
        uboViewFog_ = 0;
    }
    if (uboObjectLight_) {
        gl_.DeleteBuffers(1, &uboObjectLight_);
        uboObjectLight_ = 0;
    }
    if (uboMaterial_) {
        gl_.DeleteBuffers(1, &uboMaterial_);
        uboMaterial_ = 0;
    }
    for (std::vector<GLuint>* ring : {&dynVbo_, &dynIbo_}) {
        if (!ring->empty()) gl_.DeleteBuffers(static_cast<GLsizei>(ring->size()), ring->data());
        ring->clear();
    }
    if (quadIbo_) {
        gl_.DeleteBuffers(1, &quadIbo_);
        quadIbo_ = 0;
    }
    if (vao_) {
        gl_.DeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    dynVboIndex_ = 0;
    dynVboCapacity_ = 0;
    dynVboOffset_ = 0;
    hasS3tc_ = false;
    lastDynVboOffset_ = 0;
    dynVboLegacyPending_ = false;
    dynIboIndex_ = 0;
    dynIboCapacity_ = 0;
    dynIboOffset_ = 0;
    lastDynIboOffset_ = 0;
    dynIboLegacyPending_ = false;
    viewFogDirty_ = objectLightDirty_ = materialDirty_ = true;
    viewFogUploaded_ = objectLightUploaded_ = materialUploaded_ = false;
    glState_ = CachedGLState{};
}

bool UrGLBackend::Init(GetProcFn getProc) {
    ready_ = false;
    debugEnabled_ = false;
    copyFbo_ = copyRbo_ = 0;
    width_ = height_ = 0;
#if !defined(_WIN32)
    windowWidth_ = windowHeight_ = 0;
    smoothStretch_ = true;
#endif
    presented_ = false;
    presentedFromUiFbo_ = false;
    scene_ = SceneTargets{};
    gbufDirty_ = false;
    bloomTargets_ = BloomTargets{};
    gtao_ = GtaoTargets{};
    ssr_ = SsrTarget{};
    ldr_ = LdrTarget{};
    ui_ = UiTarget{};
    depthResolve_ = DepthResolveTarget{};
    appliedDepth_ = DepthResolveTarget{};
    keepResolvedDepth_ = false;
    readback_ = ReadbackTargets{};
    post_ = PostPrograms{};
    postVao_ = 0;
    uiPhase_ = false;
    segmentFlushedForUi_ = false;
    hasPerspectiveDraw_ = false;
    hasMainWorldPerspective_ = false;
    hasPreSceneUiDraw_ = false;
    hasPerspBounds_ = false;
    perspMinX_ = perspMinY_ = perspMaxX_ = perspMaxY_ = 0;
    minPerspectiveDepth_ = kMaxStateDepth + 1;
    softDepthValid_ = false;
    aoEligible_ = true;
    ResetSegment();
    gbufDirty_ = false;
    sceneColorResolved_ = false;
    segmentProj_ = Mat4::Identity();
    segmentEye_ = Vec3{};
    segmentDrawEye_ = Vec3{};
    hasFrameEye_ = false;
    frameEye_ = Vec3{};
    hasLastWorldEye_ = false;
    lastWorldEye_ = Vec3{};
    maxSamples_ = 0;
    sceneFailed_ = false;
    failedConfig_ = SceneTargetConfig{};
    // Drop stale handles from any lost context without calling glDelete*.
    textureStream_ = {};
    textureStagingBuffers_ = {};
    layoutWarmupRequested_ = layoutWarmupPending_ = false;
    ssrWarmupPending_ = compositeWarmupPending_ = false;
    textureStagingWarmupAttempted_ = usePersistentTextureStaging_ = false;
    vboCache_.clear();
    iboCache_.clear();
    texCache_.clear();
    rtCache_.clear();
    stockShader_ = stockSsrShader_ = pbrShader_ = pbrSsrShader_ = softShader_ = ShaderPair{};
    vao_ = 0;
    dynVbo_.clear();
    dynVboIndex_ = 0;
    trimDynamicRings_ = false;
    dynIbo_.clear();
    dynIboIndex_ = 0;
    quadIbo_ = 0;
    uboViewFog_ = 0;
    uboObjectLight_ = 0;
    uboMaterial_ = 0;
    whiteTex2D_ = 0;
    blackCubemap_ = 0;
    samplers_.fill(0);
    dynVboCapacity_ = 0;
    dynVboOffset_ = 0;
    lastDynVboOffset_ = 0;
    dynVboLegacyPending_ = false;
    dynIboCapacity_ = 0;
    dynIboOffset_ = 0;
    lastDynIboOffset_ = 0;
    dynIboLegacyPending_ = false;
    viewFogDirty_ = objectLightDirty_ = materialDirty_ = true;
    viewFogUploaded_ = objectLightUploaded_ = materialUploaded_ = false;
    lastViewFog_ = ViewFogUBO{};
    lastObjectLight_ = ObjectLightUBO{};
    lastMaterial_ = MaterialUBO{};
    glState_ = CachedGLState{};
    LogFpsSummary();
    if (!getProc) return false; // the caller only wanted the handles of a lost context forgotten

    if (const char* missing = LoadGL(gl_, getProc)) {
        Log("UrGLDrv: missing OpenGL function %s", missing);
        return false;
    }
    const auto str = [this](GLenum name) {
        const GLubyte* s = gl_.GetString(name);
        return s ? reinterpret_cast<const char*>(s) : "?";
    };
    Log("UrGLDrv: GL_VENDOR   %s", str(GL_VENDOR));
    Log("UrGLDrv: GL_RENDERER %s", str(GL_RENDERER));
    Log("UrGLDrv: GL_VERSION  %s", str(GL_VERSION));
    Log("UrGLDrv: GLSL        %s", str(GL_SHADING_LANGUAGE_VERSION));

    GLint major = 0, minor = 0;
    gl_.GetIntegerv(GL_MAJOR_VERSION, &major);
    gl_.GetIntegerv(GL_MINOR_VERSION, &minor);
    if (major < 4 || (major == 4 && minor < 3)) {
        Log("UrGLDrv: OpenGL 4.3 required, got %d.%d", major, minor);
        return false;
    }

    debugEnabled_ = EnvFlagSet("URGL_GL_DEBUG");
    fpsLog_ = EnvFlagSet("URGL_FPS_LOG");
    traceDraws_ = EnvFlagSet("URGL_TRACE_DRAWS");
    if (const char* tf = std::getenv("URGL_TRACE_FRAME"); tf && *tf) {
        const long long parsed = std::atoll(tf);
        if (parsed > 0) traceFrame_ = static_cast<std::uint64_t>(parsed);
    }
    frameCounter_ = 0;
    hasCompletedFrame_ = false;
    traceDrawIndex_ = 0;
    if (debugEnabled_) {
        gl_.Enable(GL_DEBUG_OUTPUT);
        gl_.DebugMessageCallback(&UrGLBackend::DebugCallback, this);
    }
    if (!configApplied_) {
        // Standalone callers may invoke Init() without ApplyConfig(); reuse urgl_config parsing
        // so invalid env values cannot clobber previously set values.
        Config envCfg;
        envCfg.msaa = msaaSamples_;
        envCfg.bloom = bloomEnabled_;
        envCfg.bloomThreshold = bloomThreshold_;
        envCfg.bloomIntensity = bloomIntensity_;
        envCfg.toneMap = toneMapMode_;
        envCfg.exposure = exposure_;
        envCfg.softParticles = softParticles_;
        envCfg.softParticleDepth = softParticleDepth_;
        envCfg.gtao = gtaoEnabled_;
        envCfg.gtaoStrength = gtaoStrength_;
        envCfg.gtaoRadius = gtaoRadius_;
        envCfg.ssr = ssrEnabled_;
        envCfg.ssrStrength = ssrStrength_;
        envCfg.fxaa = fxaaEnabled_;
        envCfg.sharpen = sharpen_;
        envCfg.anisotropy = anisotropy_;
        envCfg.sidecarPbr = sidecarPbr_;
        envCfg.sidecarDiffuse = sidecarDiffuse_;
        envCfg.menuPreviewPbr = menuPreviewPbr_;
        envCfg.alphaToCoverage = alphaToCoverage_;
        envCfg.pom = pomEnabled_;
        envCfg.pomScale = pomScale_;
        envCfg.specularAA = specularAA_;
        envCfg.skinScatter = skinScatter_;
        envCfg.ambientIbl = ambientIbl_;
        envCfg.bicubicLightmaps = bicubicLightmaps_;
        envCfg.oneXBlending = oneXBlending_;
        envCfg.detailMax = detailMax_;
        ApplyConfigEnv(envCfg);
        SetMsaaSamples(envCfg.msaa);
        SetBloom(envCfg.bloom, envCfg.bloomThreshold, envCfg.bloomIntensity);
        SetToneMap(envCfg.toneMap, envCfg.exposure);
        SetSoftParticles(envCfg.softParticles, envCfg.softParticleDepth);
        SetGtao(envCfg.gtao, envCfg.gtaoStrength, envCfg.gtaoRadius);
        SetSsr(envCfg.ssr, envCfg.ssrStrength);
        SetFxaa(envCfg.fxaa);
        SetSharpen(envCfg.sharpen);
        SetAnisotropy(envCfg.anisotropy); // read by InitPipelineObjects()
        SetSidecarPbr(envCfg.sidecarPbr);
        SetSidecarDiffuse(envCfg.sidecarDiffuse);
        SetMenuPreviewPbr(envCfg.menuPreviewPbr);
        SetAlphaToCoverage(envCfg.alphaToCoverage);
        SetPom(envCfg.pom, envCfg.pomScale);
        SetSpecularAA(envCfg.specularAA);
        SetSkinScatter(envCfg.skinScatter);
        SetAmbientIbl(envCfg.ambientIbl);
        SetBicubicLightmaps(envCfg.bicubicLightmaps);
        SetOneXBlending(envCfg.oneXBlending);
        SetDetailMax(envCfg.detailMax);
    }
    if (!InitPipelineObjects()) {
        DestroyPipelineObjects();
        if (debugEnabled_) {
            gl_.DebugMessageCallback(nullptr, nullptr);
            debugEnabled_ = false;
        }
        DrainDebugMessages(); // no EndFrame() will follow
        return false;
    }
    gl_.GetIntegerv(GL_MAX_SAMPLES, &maxSamples_);
    ready_ = true;
    CheckGLErrors("Init");
    return true;
}

void UrGLBackend::SetColorCorrection(float brightness, float contrast, float gamma) {
    if (!std::isfinite(brightness) || !std::isfinite(contrast) || !std::isfinite(gamma)) return;
    brightness_ = brightness;
    contrast_ = contrast;
    gamma_ = gamma;
}

#if !defined(_WIN32)
void UrGLBackend::SetWindowSize(int width, int height, bool smooth) {
    windowWidth_ = std::max(width, 0);
    windowHeight_ = std::max(height, 0);
    smoothStretch_ = smooth;
}
#endif

void UrGLBackend::SetMsaaSamples(int samples) {
    msaaSamples_ = std::max(samples, 0);
}

void UrGLBackend::SetBloom(bool enable, float threshold, float intensity) {
    bloomEnabled_ = enable;
    if (std::isfinite(threshold)) bloomThreshold_ = std::clamp(threshold, 0.0f, 16.0f);
    if (std::isfinite(intensity)) bloomIntensity_ = std::clamp(intensity, 0.0f, 4.0f);
}

GLuint UrGLBackend::CreateColorTexture(int w, int h, GLenum internalFormat, bool nearest) {
    GLuint tex = 0;
    gl_.GenTextures(1, &tex);
    gl_.BindTexture(GL_TEXTURE_2D, tex);
    const GLenum texFormat = (internalFormat == GL_RG16F) ? GL_RG : GL_RGBA;
    const GLenum texType =
        (internalFormat == GL_RGBA16F || internalFormat == GL_RG16F) ? GL_FLOAT : GL_UNSIGNED_BYTE;
    gl_.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internalFormat), w, h, 0, texFormat,
                   texType, nullptr);
    const GLint filter = static_cast<GLint>(nearest ? GL_NEAREST : GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    if (glState_.activeTexUnit < glState_.boundTex2D.size())
        glState_.boundTex2D[glState_.activeTexUnit] = 0;
    return tex;
}

GLuint UrGLBackend::CreateDepthTexture(int w, int h) {
    GLuint tex = 0;
    gl_.GenTextures(1, &tex);
    gl_.BindTexture(GL_TEXTURE_2D, tex);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_DEPTH24_STENCIL8), w, h, 0,
                   GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    if (glState_.activeTexUnit < glState_.boundTex2D.size())
        glState_.boundTex2D[glState_.activeTexUnit] = 0;
    return tex;
}

bool UrGLBackend::CreateSceneTargets(const SceneTargetConfig& cfg) {
    const GLenum colorFormat = cfg.hdr ? GL_RGBA16F : GL_RGBA8;
    const auto complete = [this] {
        return gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    };
    const auto makeRbo = [this](GLenum format, int samples) {
        GLuint rbo = 0;
        gl_.GenRenderbuffers(1, &rbo);
        gl_.BindRenderbuffer(GL_RENDERBUFFER, rbo);
        if (samples > 1) {
            gl_.RenderbufferStorageMultisample(GL_RENDERBUFFER, samples, format, width_, height_);
        } else {
            gl_.RenderbufferStorage(GL_RENDERBUFFER, format, width_, height_);
        }
        gl_.BindRenderbuffer(GL_RENDERBUFFER, 0);
        return rbo;
    };
    const auto makeTextureFbo = [this](GLuint tex) {
        GLuint fbo = 0;
        gl_.GenFramebuffers(1, &fbo);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        glState_.fboValid = false;
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        return fbo;
    };

    bool ok = true;
    scene_.multisampled = cfg.samples > 1;
    // The scene always has a single-sample color texture for post-processing.
    // With MSAA the draw framebuffer is separate. Resolve it before sampling.
    // SSR needs the same split for its normal and roughness attachment.
    scene_.active = cfg;
    scene_.colorTex = CreateColorTexture(width_, height_, colorFormat);
    if (cfg.ssr) {
        scene_.gbufTex = CreateColorTexture(width_, height_, GL_RGB10_A2, /*nearest=*/true);
    }
    if (scene_.multisampled) {
        scene_.resolveFbo = makeTextureFbo(scene_.colorTex);
        ok = complete();
        if (ok && cfg.ssr) {
            scene_.gbufResolveFbo = makeTextureFbo(scene_.gbufTex);
            ok = complete();
        }
        scene_.colorRbo = makeRbo(colorFormat, cfg.samples);
        gl_.GenFramebuffers(1, &scene_.fbo);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, scene_.fbo);
        glState_.fboValid = false;
        gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER,
                                    scene_.colorRbo);
        if (cfg.ssr) {
            gl_.GenTextures(1, &scene_.msaaGbufTex);
            gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, scene_.msaaGbufTex);
            gl_.TexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, cfg.samples, GL_RGB10_A2,
                                      width_, height_, GL_TRUE);
            gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                                     GL_TEXTURE_2D_MULTISAMPLE, scene_.msaaGbufTex, 0);
        }
    } else {
        scene_.fbo = makeTextureFbo(scene_.colorTex);
        if (cfg.ssr) {
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                                     scene_.gbufTex, 0);
        }
    }
    if (cfg.ssr && gl_.DrawBuffers) {
        const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        gl_.DrawBuffers(2, bufs);
    }
    if (scene_.multisampled && cfg.needDepthTex) {
        gl_.GenTextures(1, &scene_.depthTexMs);
        gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, scene_.depthTexMs);
        gl_.TexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, cfg.samples, GL_DEPTH24_STENCIL8,
                                  width_, height_, GL_TRUE);
        gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                                 GL_TEXTURE_2D_MULTISAMPLE, scene_.depthTexMs, 0);
    } else {
        scene_.depthRbo = makeRbo(GL_DEPTH24_STENCIL8, cfg.samples);
        gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                    scene_.depthRbo);
    }
    ok = ok && complete();

    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.DepthMask(GL_TRUE);
    gl_.StencilMask(~0u);
    gl_.ClearDepthf(1.0f);
    gl_.ClearStencil(0);
    gl_.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    if (ok) {
        // New storage is undefined: clear it once.
        gl_.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        if (cfg.ssr && gl_.ClearBufferfv) {
            const GLfloat zeros[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            gl_.ClearBufferfv(GL_COLOR, 1, zeros);
        }
        gbufDirty_ = false;
        sceneColorResolved_ = false;
    }

    // Both screen-space passes need depth as input. Use a color-only framebuffer
    // so the sampled depth texture is not attached to the active draw target.
    if (ok && (cfg.gtao || cfg.ssr)) {
        gl_.GenFramebuffers(1, &scene_.colorOnlyFbo);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, scene_.colorOnlyFbo);
        glState_.fboValid = false;
        if (scene_.multisampled) {
            gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER,
                                        scene_.colorRbo);
        } else {
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                     scene_.colorTex, 0);
        }
        ok = complete();
    }

    // Build dependent targets only while the previous framebuffer is complete.
    // A failed chain must be discarded before trying a simpler configuration.
    if (ok && cfg.bloom) {
        bloomTargets_.width = std::max(1, width_ / 2);
        bloomTargets_.height = std::max(1, height_ / 2);
        for (int i = 0; i < 2 && ok; ++i) {
            bloomTargets_.tex[i] =
                CreateColorTexture(bloomTargets_.width, bloomTargets_.height, GL_RGBA16F);
            bloomTargets_.fbo[i] = makeTextureFbo(bloomTargets_.tex[i]);
            ok = complete();
        }
    }

    if (ok && cfg.gtao) {
        gtao_.width = std::max(1, width_ / 2);
        gtao_.height = std::max(1, height_ / 2);
        gl_.ClearColor(1.0f, 60000.0f, 0.0f, 1.0f);
        for (int i = 0; i < 2 && ok; ++i) {
            gtao_.tex[i] =
                CreateColorTexture(gtao_.width, gtao_.height, GL_RG16F, /*nearest=*/true);
            gtao_.fbo[i] = makeTextureFbo(gtao_.tex[i]);
            ok = complete();
            if (ok) gl_.Clear(GL_COLOR_BUFFER_BIT);
        }
        gl_.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        if (ok) {
            gtao_.blockWidth = (width_ + kGtaoBlock - 1) / kGtaoBlock;
            gtao_.blockHeight = (height_ + kGtaoBlock - 1) / kGtaoBlock;
            gtao_.blockTex = CreateColorTexture(gtao_.blockWidth, gtao_.blockHeight, GL_R8,
                                                /*nearest=*/true);
            gtao_.blockFbo = makeTextureFbo(gtao_.blockTex);
            ok = complete();
        }
        if (ok) {
            gtao_.markWidth = (width_ + kGtaoMarkTile - 1) / kGtaoMarkTile;
            gtao_.markHeight = (height_ + kGtaoMarkTile - 1) / kGtaoMarkTile;
            gtao_.markTex = CreateColorTexture(gtao_.markWidth, gtao_.markHeight, GL_R8);
            gtao_.markFbo = makeTextureFbo(gtao_.markTex);
            ok = complete();
        }
    }

    if (ok && cfg.ssr) {
        ssr_.width = std::max(1, width_ / 2);
        ssr_.height = std::max(1, height_ / 2);
        ssr_.tex = CreateColorTexture(ssr_.width, ssr_.height, GL_RGBA16F);
        ssr_.fbo = makeTextureFbo(ssr_.tex);
        ok = complete();
        if (ok) {
            gl_.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            gl_.Clear(GL_COLOR_BUFFER_BIT);
            gl_.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        }
    }

    if (ok && cfg.needLdr) {
        ldr_.tex = CreateColorTexture(width_, height_, GL_RGBA8);
        ldr_.fbo = makeTextureFbo(ldr_.tex);
        ok = complete();
        if (ok) gl_.Clear(GL_COLOR_BUFFER_BIT);
    }

    if (ok && cfg.needUi) {
        ui_.colorTex = CreateColorTexture(width_, height_, GL_RGBA8);
        ui_.fbo = makeTextureFbo(ui_.colorTex);
        ui_.depthRbo = makeRbo(GL_DEPTH24_STENCIL8, 0);
        gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                    ui_.depthRbo);
        ok = complete();
        if (ok) {
            gl_.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        }
    }

    for (DepthResolveTarget* target : {&depthResolve_, &appliedDepth_}) {
        const bool wanted = cfg.needDepthTex && (target == &depthResolve_ || cfg.gtao);
        if (!ok || !wanted) continue;
        target->tex = CreateDepthTexture(width_, height_);
        gl_.GenFramebuffers(1, &target->fbo);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, target->fbo);
        glState_.fboValid = false;
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D,
                                 target->tex, 0);
        if (gl_.DrawBuffers) {
            const GLenum none = GL_NONE;
            gl_.DrawBuffers(1, &none);
        }
        if (gl_.ReadBuffer) gl_.ReadBuffer(GL_NONE);
        ok = complete();
        if (ok) {
            gl_.Clear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        }
    }

    gl_.Enable(GL_SCISSOR_TEST);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glState_.fboValid = false;
    glState_.valid = false;

    if (!ok) {
        Log("UrGLDrv: scene buffer incomplete (%dx%d, %d samples, hdr %d, bloom %d, depth %d, "
            "ui %d, gtao %d, ssr %d, ldr %d)",
            width_, height_, cfg.samples, cfg.hdr ? 1 : 0, cfg.bloom ? 1 : 0,
            cfg.needDepthTex ? 1 : 0, cfg.needUi ? 1 : 0, cfg.gtao ? 1 : 0, cfg.ssr ? 1 : 0,
            cfg.needLdr ? 1 : 0);
        CheckGLErrors("CreateSceneTargets");
        DestroySceneTargets();
    }
    return ok;
}

void UrGLBackend::PrepareSceneTargets(bool shadersOnly) {
    int samples = std::min(msaaSamples_, maxSamples_);
    if (samples <= 1) samples = 0;
    const bool requestBloom = bloomEnabled_ && bloomIntensity_ > 0.0f;
    const bool requestGtao = gtaoEnabled_ && gtaoStrength_ > 0.0f;
    const bool requestSsr = ssrEnabled_ && ssrStrength_ > 0.0f;
    // Bloom alone keeps the 0..1 scene, so stock clamping and the Translucent screen blend stay.
    const bool hdr = toneMapMode_ != 0;
    const bool gradeIsIdentity = std::fabs(brightness_ - 0.5f) < 1e-4f &&
                                 std::fabs(contrast_ - 0.5f) < 1e-4f &&
                                 std::fabs(gamma_ - 1.0f) < 1e-4f;
#if defined(_WIN32)
    const bool needGrade = !gradeIsIdentity;
#else
    // A picture that gets stretched needs a target of its own, like one that is graded. A smaller
    // window would cut it off, and after the stretch the window's buffer no longer holds the
    // picture that a frame without a clear draws on.
    const bool needGrade = !gradeIsIdentity || NeedsStretch();
#endif
    const bool anyRequested = samples > 0 || hdr || requestBloom || softParticles_ ||
                              requestGtao || requestSsr || fxaaEnabled_ || (sharpen_ > 0.0f) ||
                              needGrade;
    if (shadersOnly && !anyRequested) return;
    if (!shadersOnly && (width_ <= 0 || height_ <= 0 || !anyRequested)) {
        DestroySceneTargets();
        return;
    }

    if (sceneFailed_ && !post_.composite) return;
    using Feature = PostPrograms::Feature;
    const auto ensure = [&](Feature feature) { post_.Ensure(gl_, log_, feature); };
    ensure(Feature::Composite);
    if (!post_.composite) {
        if (!shadersOnly) DestroySceneTargets();
        if (!sceneFailed_) {
            sceneFailed_ = true;
            Log("UrGLDrv: post-processing unavailable, rendering directly");
        }
        return;
    }

    if (requestBloom) ensure(Feature::Bloom);
    if (requestGtao) ensure(Feature::Gtao);
    if (fxaaEnabled_) ensure(Feature::Fxaa);
    if (sharpen_ > 0.0f) ensure(Feature::Cas);
    const bool canSsr = requestSsr && HasSsrCaps() && EnsureStockSsrShader();
    if (canSsr) ensure(Feature::Ssr);
    const bool ssrReady = canSsr && post_.ssrTrace && post_.ssrApply;
    if (samples && ssrReady) ensure(Feature::SsrResolve);
    const bool wantBloom = requestBloom && post_.bright && post_.blur;
    const bool wantSoft = softParticles_ && EnsureSoftShader();
    const bool wantGtao =
        requestGtao && (post_.gtao != 0 && post_.gtaoBlur != 0 && post_.gtaoApply != 0);
    if (samples && (wantSoft || wantGtao || ssrReady)) ensure(Feature::DepthResolve);
    if (shadersOnly) return; // no sized targets or framebuffer changes until BeginFrame
    const bool wantSsr = ssrReady &&
                         (!samples || (post_.ssrResolve && post_.depthResolve));
    const bool wantFxaa = fxaaEnabled_ && (post_.fxaa != 0);
    const bool wantCas = (sharpen_ > 0.0f) && (post_.cas != 0);
    const bool needLdr = wantFxaa || wantCas;
    const bool needDepthTex = wantSoft || wantGtao || wantSsr;
    // Every full-screen effect needs the HUD on a layer of its own.
    const auto needsUi = [](const SceneTargetConfig& c) {
        return c.hdr || c.bloom || c.needLdr || c.gtao || c.ssr;
    };
    const auto hasAny = [](const SceneTargetConfig& c) {
        return c.samples > 0 || c.hdr || c.bloom || c.needDepthTex || c.needLdr || c.needGrade;
    };

    SceneTargetConfig desired{width_, height_, samples, hdr, wantBloom, needDepthTex,
                              false, wantGtao, wantSsr, needLdr, needGrade};
    desired.needUi = needsUi(desired);
    if (!hasAny(desired)) {
        DestroySceneTargets();
        return;
    }
    if (scene_.fbo && scene_.requested == desired) return;
    DestroySceneTargets();
    if (sceneFailed_ && failedConfig_ == desired) return;

    if (!postVao_) gl_.GenVertexArrays(1, &postVao_);
    // Fallback order: full -> drop SSR -> drop GTAO -> drop soft particles ->
    // drop FXAA/CAS -> drop MSAA -> drop HDR and bloom -> direct FBO 0.
    SceneTargetConfig attempt = desired;
    bool ok = CreateSceneTargets(attempt);
    if (!ok && attempt.ssr) {
        attempt.ssr = false;
        attempt.needDepthTex = wantSoft || attempt.gtao;
        attempt.needUi = needsUi(attempt);
        if (hasAny(attempt)) ok = CreateSceneTargets(attempt);
    }
    if (!ok && attempt.gtao) {
        attempt.gtao = false;
        attempt.needDepthTex = wantSoft;
        attempt.needUi = needsUi(attempt);
        if (hasAny(attempt)) ok = CreateSceneTargets(attempt);
    }
    if (!ok && attempt.needDepthTex) {
        attempt.needDepthTex = false;
        if (hasAny(attempt)) ok = CreateSceneTargets(attempt);
    }
    if (!ok && attempt.needLdr) {
        attempt.needLdr = false;
        attempt.needUi = needsUi(attempt);
        if (hasAny(attempt)) ok = CreateSceneTargets(attempt);
    }
    if (!ok && attempt.samples > 0) {
        attempt.samples = 0;
        if (hasAny(attempt)) ok = CreateSceneTargets(attempt);
    }
    if (!ok && (attempt.hdr || attempt.bloom)) {
        attempt.hdr = false;
        attempt.bloom = false;
        attempt.needUi = needsUi(attempt);
        if (hasAny(attempt)) ok = CreateSceneTargets(attempt);
    }

    sceneFailed_ = !ok;
    if (ok) {
        scene_.requested = desired;
    } else {
        failedConfig_ = desired;
        Log("UrGLDrv: post-processing unavailable, rendering directly");
    }
}

void UrGLBackend::DestroySceneTargets() {
    // Handles are only ever non-zero while a context is live (Init() drops stale ones).
    const auto delFbo = [this](GLuint& h) {
        if (h) {
            gl_.DeleteFramebuffers(1, &h);
            glState_.fboValid = false;
        }
        h = 0;
    };
    const auto delRbo = [this](GLuint& h) {
        if (h) gl_.DeleteRenderbuffers(1, &h);
        h = 0;
    };
    const auto delTex = [this](GLuint& h) {
        if (h) {
            ForgetTextureHandle(h);
            gl_.DeleteTextures(1, &h);
        }
        h = 0;
    };
    delFbo(scene_.fbo);
    delFbo(scene_.colorOnlyFbo);
    delFbo(scene_.resolveFbo);
    delFbo(scene_.gbufResolveFbo);
    delRbo(scene_.colorRbo);
    delRbo(scene_.depthRbo);
    delTex(scene_.colorTex);
    delTex(scene_.msaaGbufTex);
    delTex(scene_.depthTexMs);
    delTex(scene_.gbufTex);
    for (int i = 0; i < 2; ++i) {
        delFbo(bloomTargets_.fbo[i]);
        delTex(bloomTargets_.tex[i]);
        delFbo(gtao_.fbo[i]);
        delTex(gtao_.tex[i]);
    }
    delFbo(gtao_.blockFbo);
    delTex(gtao_.blockTex);
    delFbo(gtao_.markFbo);
    delTex(gtao_.markTex);
    delFbo(ssr_.fbo);
    delTex(ssr_.tex);
    delFbo(ldr_.fbo);
    delTex(ldr_.tex);
    delFbo(ui_.fbo);
    delRbo(ui_.depthRbo);
    delTex(ui_.colorTex);
    delFbo(depthResolve_.fbo);
    delTex(depthResolve_.tex);
    delFbo(appliedDepth_.fbo);
    delTex(appliedDepth_.tex);
    delFbo(readback_.hdrFbo);
    delTex(readback_.hdrTex);
    delFbo(readback_.ldrFbo);
    delTex(readback_.ldrTex);
    scene_ = SceneTargets{};
    gbufDirty_ = false;
    bloomTargets_ = BloomTargets{};
    gtao_ = GtaoTargets{};
    ssr_ = SsrTarget{};
    ldr_ = LdrTarget{};
    ui_ = UiTarget{};
    depthResolve_ = DepthResolveTarget{};
    appliedDepth_ = DepthResolveTarget{};
    keepResolvedDepth_ = false;
    readback_ = ReadbackTargets{};
    softDepthValid_ = false;
    gbufDirty_ = false;
    sceneColorResolved_ = false;
    presentedFromUiFbo_ = false;
}

void UrGLBackend::RestoreDrawState() {
    // Unbind post-pass textures (units 0..3, avoids feedback loops) and force draw state reapply.
    constexpr GLuint kPostUnits = 4;
    for (GLuint u = 0; u < kPostUnits; ++u) {
        gl_.ActiveTexture(GL_TEXTURE0 + u);
        gl_.BindTexture(GL_TEXTURE_2D, whiteTex2D_);
        gl_.BindSampler(u, samplers_[4]);
        glState_.boundTex2D[u] = whiteTex2D_;
        glState_.boundSampler[u] = samplers_[4];
    }
    glState_.activeTexUnit = kPostUnits - 1;
    gl_.UseProgram(0);
    gl_.BindVertexArray(vao_);
    glState_.vaoBound = true; // vao_ keeps its own attribute and element bindings
    glState_.programBound = false;
    glState_.valid = false;
    glState_.blendFuncValid = false;
    glState_.blend1Disabled = false;
    glState_.fboValid = false; // blits and post passes bound framebuffers directly
    DisableAlphaToCoverage();
    gl_.Enable(GL_SCISSOR_TEST);
    ApplyActiveFramebuffer();
    ApplyViewport();
}

void UrGLBackend::ClearSceneGbuf() {
    if (!gbufDirty_ || !scene_.active.ssr || !scene_.fbo) return;
    gbufDirty_ = false;
    gl_.BindFramebuffer(GL_FRAMEBUFFER, scene_.fbo);
    glState_.fboValid = false;
    if (gl_.DrawBuffers) {
        const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        gl_.DrawBuffers(2, bufs);
    }
    if (gl_.ColorMaski) {
        gl_.ColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glState_.colorMask1 = true;
    }
    if (gl_.ClearBufferfv) {
        const GLfloat zeros[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        gl_.ClearBufferfv(GL_COLOR, 1, zeros);
    }
    gbufDirty_ = false;
}

void UrGLBackend::ResolveSceneDepth() {
    if (!scene_.fbo || !depthResolve_.fbo || !depthResolve_.tex) return;
    if (keepResolvedDepth_ && appliedDepth_.tex) std::swap(depthResolve_, appliedDepth_);
    keepResolvedDepth_ = false;
    if (glState_.boundTex2D[kSoftDepthTexUnit] == depthResolve_.tex) {
        if (glState_.activeTexUnit != kSoftDepthTexUnit) {
            gl_.ActiveTexture(GL_TEXTURE0 + kSoftDepthTexUnit);
            glState_.activeTexUnit = kSoftDepthTexUnit;
        }
        gl_.BindTexture(GL_TEXTURE_2D, whiteTex2D_);
        glState_.boundTex2D[kSoftDepthTexUnit] = whiteTex2D_;
    }
    if (scene_.multisampled && scene_.depthTexMs && post_.depthResolve) {
        DisableAlphaToCoverage();
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.Disable(GL_STENCIL_TEST);
        gl_.Disable(GL_BLEND);
        gl_.Disable(GL_CULL_FACE);
        gl_.Disable(GL_CLIP_DISTANCE0);
        gl_.Disable(GL_POLYGON_OFFSET_FILL);
        gl_.Disable(GL_POLYGON_OFFSET_LINE);
        gl_.PolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        gl_.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_ALWAYS);
        gl_.DepthMask(GL_TRUE);
        glState_.depthFunc = GL_ALWAYS;
        gl_.BindFramebuffer(GL_FRAMEBUFFER, depthResolve_.fbo);
        gl_.Viewport(0, 0, width_, height_);
        gl_.BindVertexArray(postVao_);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, scene_.depthTexMs);
        gl_.BindSampler(0, 0);
        gl_.UseProgram(post_.depthResolve);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);
        gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glState_.fboValid = false;
        glState_.valid = false;
        glState_.blendFuncValid = false;
        glState_.blend1Disabled = false;
        glState_.programBound = false;
        glState_.vaoBound = false;
        glState_.activeTexUnit = 0;
        glState_.boundSampler[0] = 0;
        return;
    }
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_.fbo);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, depthResolve_.fbo);
    gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_,
                        GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glState_.fboValid = false;
}

bool UrGLBackend::EnsureReadbackHdrTarget(GLenum format) {
    if (readback_.hdrFbo && readback_.hdrTex && readback_.hdrFormat == format) return true;
    if (readback_.hdrFbo) {
        gl_.DeleteFramebuffers(1, &readback_.hdrFbo);
        glState_.fboValid = false;
        readback_.hdrFbo = 0;
    }
    if (readback_.hdrTex) {
        ForgetTextureHandle(readback_.hdrTex);
        gl_.DeleteTextures(1, &readback_.hdrTex);
        readback_.hdrTex = 0;
    }
    readback_.hdrFormat = 0;
    if (width_ <= 0 || height_ <= 0) return false;
    readback_.hdrTex = CreateColorTexture(width_, height_, format);
    gl_.GenFramebuffers(1, &readback_.hdrFbo);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, readback_.hdrFbo);
    glState_.fboValid = false;
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, readback_.hdrTex,
                             0);
    const bool ok = gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (!ok) {
        gl_.DeleteFramebuffers(1, &readback_.hdrFbo);
        ForgetTextureHandle(readback_.hdrTex);
        gl_.DeleteTextures(1, &readback_.hdrTex);
        readback_.hdrFbo = 0;
        readback_.hdrTex = 0;
        return false;
    }
    readback_.hdrFormat = format;
    return true;
}

bool UrGLBackend::EnsureReadbackLdrTarget() {
    if (readback_.ldrFbo && readback_.ldrTex) return true;
    if (readback_.ldrFbo) {
        gl_.DeleteFramebuffers(1, &readback_.ldrFbo);
        glState_.fboValid = false;
        readback_.ldrFbo = 0;
    }
    if (readback_.ldrTex) {
        ForgetTextureHandle(readback_.ldrTex);
        gl_.DeleteTextures(1, &readback_.ldrTex);
        readback_.ldrTex = 0;
    }
    if (width_ <= 0 || height_ <= 0) return false;
    readback_.ldrTex = CreateColorTexture(width_, height_, GL_RGBA8);
    gl_.GenFramebuffers(1, &readback_.ldrFbo);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, readback_.ldrFbo);
    glState_.fboValid = false;
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, readback_.ldrTex,
                             0);
    const bool ok = gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (!ok) {
        gl_.DeleteFramebuffers(1, &readback_.ldrFbo);
        ForgetTextureHandle(readback_.ldrTex);
        gl_.DeleteTextures(1, &readback_.ldrTex);
        readback_.ldrFbo = 0;
        readback_.ldrTex = 0;
        return false;
    }
    return true;
}

void UrGLBackend::RunSegmentPostPasses(GLuint applyFbo, GLuint traceColorTex,
                                       bool resolveColorBeforeSsr, const SegmentPasses& passes,
                                       const Mat4& proj, bool depthAlreadyResolved) {
    DisableAlphaToCoverage();
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_STENCIL_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_CLIP_DISTANCE0);
    gl_.Disable(GL_POLYGON_OFFSET_FILL);
    gl_.Disable(GL_POLYGON_OFFSET_LINE);
    gl_.PolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // 1. Resolve depth into single-sample NEAREST texture (exact sample 0 on MSAA).
    if (passes.warmup) {
        gl_.Enable(GL_SCISSOR_TEST);
        gl_.Scissor(0, 0, 0, 0);
    } else if (!depthAlreadyResolved) {
        ResolveSceneDepth();
    }

    gl_.BindVertexArray(postVao_);

    // 2. GTAO trace -> 2-pass separable bilateral blur -> full-res bilateral upsample apply.
    if (passes.gtao) {
        const bool marked = passes.lateOnly && post_.gtaoMark;
        GLfloat markUv[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
        gl_.BindSampler(0, samplers_[9]); // nearest clamp
        gl_.ActiveTexture(GL_TEXTURE0 + 1);
        if (marked) {
            // Often only a few small things were drawn since the pass before. Find out where, so
            // that the rest of the screen costs next to nothing.
            gl_.BindFramebuffer(GL_FRAMEBUFFER, gtao_.blockFbo);
            gl_.Viewport(0, 0, gtao_.blockWidth, gtao_.blockHeight);
            gl_.BindTexture(GL_TEXTURE_2D, appliedDepth_.tex);
            gl_.BindSampler(1, samplers_[9]);
            gl_.UseProgram(post_.gtaoBlock);
            gl_.DrawArrays(GL_TRIANGLES, 0, 3);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, gtao_.markFbo);
            gl_.Viewport(0, 0, gtao_.markWidth, gtao_.markHeight);
            gl_.ActiveTexture(GL_TEXTURE0);
            gl_.BindTexture(GL_TEXTURE_2D, gtao_.blockTex);
            gl_.UseProgram(post_.gtaoMark);
            gl_.DrawArrays(GL_TRIANGLES, 0, 3);
            gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
            gl_.ActiveTexture(GL_TEXTURE0 + 1);
            markUv[0] = static_cast<GLfloat>(width_) /
                        static_cast<GLfloat>(gtao_.markWidth * kGtaoMarkTile);
            markUv[1] = static_cast<GLfloat>(height_) /
                        static_cast<GLfloat>(gtao_.markHeight * kGtaoMarkTile);
        }
        gl_.BindTexture(GL_TEXTURE_2D, marked ? gtao_.markTex : whiteTex2D_);
        gl_.BindSampler(1, samplers_[4]);
        gl_.ActiveTexture(GL_TEXTURE0);

        gl_.BindFramebuffer(GL_FRAMEBUFFER, gtao_.fbo[0]);
        gl_.Viewport(0, 0, gtao_.width, gtao_.height);
        gl_.UseProgram(post_.gtao);
        gl_.UniformMatrix4fv(0, 1, GL_FALSE, proj.m);
        const GLfloat gtaoParams[4] = {
            gtaoRadius_, static_cast<GLfloat>(width_), static_cast<GLfloat>(height_), 0.0f,
        };
        gl_.Uniform4fv(4, 1, gtaoParams);
        gl_.Uniform4fv(5, 1, markUv);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);

        // Horizontal bilateral blur: gtao_.tex[0] -> gtao_.fbo[1] (nearest / texelFetch)
        gl_.BindFramebuffer(GL_FRAMEBUFFER, gtao_.fbo[1]);
        gl_.BindTexture(GL_TEXTURE_2D, gtao_.tex[0]);
        gl_.BindSampler(0, samplers_[9]); // nearest clamp
        gl_.UseProgram(post_.gtaoBlur);
        gl_.Uniform4fv(1, 1, markUv);
        const GLfloat stepX[4] = {1.0f / static_cast<GLfloat>(gtao_.width), 0.0f, 0.0f, 0.0f};
        gl_.Uniform4fv(0, 1, stepX);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);

        // Vertical bilateral blur: gtao_.tex[1] -> gtao_.fbo[0]
        gl_.BindFramebuffer(GL_FRAMEBUFFER, gtao_.fbo[0]);
        gl_.BindTexture(GL_TEXTURE_2D, gtao_.tex[1]);
        const GLfloat stepY[4] = {0.0f, 1.0f / static_cast<GLfloat>(gtao_.height), 0.0f, 0.0f};
        gl_.Uniform4fv(0, 1, stepY);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);

        // Apply multiplicatively into color-only target (no gbuf attached).
        gl_.BindFramebuffer(GL_FRAMEBUFFER, applyFbo);
        gl_.Viewport(0, 0, width_, height_);
        gl_.Enable(GL_BLEND);
        gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gl_.BlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, gtao_.tex[0]);
        gl_.BindSampler(0, samplers_[9]);
        gl_.ActiveTexture(GL_TEXTURE0 + 1);
        gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
        gl_.BindSampler(1, samplers_[9]);
        gl_.ActiveTexture(GL_TEXTURE0 + 2);
        gl_.BindTexture(GL_TEXTURE_2D, passes.lateOnly ? appliedDepth_.tex : whiteTex2D_);
        gl_.BindSampler(2, samplers_[9]);
        gl_.ActiveTexture(GL_TEXTURE0 + 3);
        gl_.BindTexture(GL_TEXTURE_2D, marked ? gtao_.blockTex : whiteTex2D_);
        gl_.BindSampler(3, samplers_[9]);
        gl_.UseProgram(post_.gtaoApply);
        gl_.UniformMatrix4fv(0, 1, GL_FALSE, proj.m);
        const GLfloat applyParams[4] = {gtaoStrength_, passes.lateOnly ? 1.0f : 0.0f,
                                        marked ? 1.0f : 0.0f, 0.0f};
        gl_.Uniform4fv(4, 1, applyParams);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);
        gl_.Disable(GL_BLEND);
    }

    // 3 & 4. Resolve color + exact sample-0 gbuf (MSAA), then half-res SSR trace -> full-res apply.
    if (passes.ssr) {
        if (resolveColorBeforeSsr && scene_.multisampled && scene_.resolveFbo) {
            gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_.fbo);
            gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, scene_.resolveFbo);
            if (gl_.ReadBuffer) gl_.ReadBuffer(GL_COLOR_ATTACHMENT0);
            gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_,
                                GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        if (scene_.multisampled && scene_.gbufResolveFbo && scene_.msaaGbufTex &&
            post_.ssrResolve) {
            gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, scene_.gbufResolveFbo);
            gl_.Viewport(0, 0, width_, height_);
            gl_.ActiveTexture(GL_TEXTURE0);
            gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, scene_.msaaGbufTex);
            gl_.BindSampler(0, 0);
            gl_.UseProgram(post_.ssrResolve);
            gl_.DrawArrays(GL_TRIANGLES, 0, 3);
            gl_.BindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
        }

        // Half-res SSR trace into ssr_.fbo.
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, ssr_.fbo);
        gl_.Viewport(0, 0, ssr_.width, ssr_.height);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, traceColorTex);
        gl_.BindSampler(0, samplers_[4]);
        gl_.ActiveTexture(GL_TEXTURE0 + 1);
        gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
        gl_.BindSampler(1, samplers_[9]);
        gl_.ActiveTexture(GL_TEXTURE0 + 2);
        gl_.BindTexture(GL_TEXTURE_2D, scene_.gbufTex);
        gl_.BindSampler(2, samplers_[9]);
        gl_.UseProgram(post_.ssrTrace);
        gl_.UniformMatrix4fv(0, 1, GL_FALSE, proj.m);
        const GLfloat ssrParams[4] = {1200.0f, 0.35f, ssrStrength_, 0.0f};
        gl_.Uniform4fv(4, 1, ssrParams);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);

        // Full-res SSR apply into color-only target (no COLOR_ATTACHMENT1 -> zero feedback loop).
        gl_.BindFramebuffer(GL_FRAMEBUFFER, applyFbo);
        gl_.Viewport(0, 0, width_, height_);
        gl_.Enable(GL_BLEND);
        gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, ssr_.tex);
        gl_.BindSampler(0, samplers_[4]);
        gl_.ActiveTexture(GL_TEXTURE0 + 1);
        gl_.BindTexture(GL_TEXTURE_2D, scene_.gbufTex);
        gl_.BindSampler(1, samplers_[9]);
        gl_.ActiveTexture(GL_TEXTURE0 + 2);
        gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
        gl_.BindSampler(2, samplers_[9]);
        gl_.UseProgram(post_.ssrApply);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);
        gl_.Disable(GL_BLEND);
    }
}

void UrGLBackend::ResetSegment() {
    segmentHasPerspective_ = false;
    segmentHadAoEligible_ = false;
    segmentFullViewport_ = true;
    segmentHasIneligible_ = false;
    segmentProjMismatch_ = false;
    segmentHasSsrCandidate_ = false;
    segmentPendingSolid_ = false;
    segmentEarlyPasses_ = 0;
}

bool UrGLBackend::SegmentEligible() const {
    return segmentHasPerspective_ && segmentHadAoEligible_ && segmentFullViewport_ &&
           !segmentHasIneligible_ && !segmentProjMismatch_;
}

UrGLBackend::SegmentPasses UrGLBackend::PendingSegmentPasses() const {
    SegmentPasses passes;
    if (!SegmentEligible() || !depthResolve_.tex) return passes;
    passes.lateOnly = segmentEarlyPasses_ > 0;
    passes.gtao = scene_.active.gtao && gtao_.fbo[0] && gtao_.fbo[1] && gtaoStrength_ > 0.0f &&
                  (!passes.lateOnly || segmentPendingSolid_);
    passes.ssr = scene_.active.ssr && ssr_.fbo && scene_.gbufTex && ssrStrength_ > 0.0f &&
                 segmentHasSsrCandidate_;
    return passes;
}

void UrGLBackend::ApplyEffectsBeforeForeground(bool sprites) {
    // GTAO and SSR belong to the solid surfaces. Run them before a see-through draw, so smoke,
    // glass and coronas are neither darkened nor covered by reflections. Solid geometry that
    // follows gets a pass of its own, limited to the pixels it changed.
    constexpr int kMaxEarlyPasses = 3;
    if (!scene_.fbo || !(scene_.active.gtao || scene_.active.ssr)) return;
    if (state_.offscreenTarget || uiPhase_ || !finiteMvp_) return;
    const MaterialDesc& mat = state_.material;
    if (!affineMvp_ && (mat.zWrite || !IsIdentityView(state_.view))) {
        segmentDrawEye_ = ComputeCamWorldPos(state_.view); // camera-space sprites keep the last one
    }
    if (mat.zWrite) {
        if (!affineMvp_ && mat.blendMode != BlendMode::Invisible) segmentPendingSolid_ = true;
        return;
    }
    if (!segmentPendingSolid_ || state_.lightingOnly) return;
    if (mat.mode == MaterialMode::Terrain || mat.mode == MaterialMode::Projector) return;
    switch (mat.blendMode) {
    case BlendMode::AlphaBlend:
    case BlendMode::AlphaModulate:
    case BlendMode::Translucent:
    case BlendMode::Brighten:
    case BlendMode::Premultiplied:
    case BlendMode::Additive:
        break;
    default: // Modulate and Darken scale what is behind them, just like GTAO
        // The passes that a Shader adds for its glow and shine do not.
        if (mat.mode != MaterialMode::Shader ||
            !(mat.selfIllumPass || (mat.specularPass && !mat.modulateSpecular2X))) {
            return;
        }
        break;
    }
    // Most see-through meshes can only start the first pass. On AMD, drawing a Shader's
    // additive shine while a later mirror is pending can stall the first use of that draw.
    // Finish the mirror first, keeping the last pass for particles and sprites.
    const bool particle = sprites || affineMvp_ || mat.softParticle;
    if (segmentEarlyPasses_ >= kMaxEarlyPasses) return;
    if (!particle && segmentEarlyPasses_ > 0) {
        if (segmentEarlyPasses_ != 1 || !segmentHasSsrCandidate_ ||
            mat.mode != MaterialMode::Shader || !mat.specularPass || mat.modulateSpecular2X ||
            !UsableOverlays(mat, ReadableStages(mat)).specular) {
            return;
        }
    }
    // Leave the sky zone alone: its camera is far from the one of the world.
    if (!EyesWithin(segmentDrawEye_, segmentEye_, 1.0f)) return;
    if (hasLastWorldEye_ && !EyesWithin(segmentEye_, lastWorldEye_, kMaxWorldEyeStep)) return;
    const SegmentPasses passes = PendingSegmentPasses();
    if (!passes) return;

    if (TracingDraws()) TraceNote("ApplyEffectsBeforeForeground");
    RunSegmentPostPasses(scene_.colorOnlyFbo ? scene_.colorOnlyFbo : scene_.fbo, scene_.colorTex,
                         /*resolveColorBeforeSsr=*/scene_.multisampled, passes, segmentProj_,
                         softDepthValid_);
    ++segmentEarlyPasses_;
    segmentPendingSolid_ = false;
    segmentHasSsrCandidate_ = false;
    keepResolvedDepth_ = true;
    softDepthValid_ = true;
    ClearSceneGbuf(); // the surfaces drawn so far have their reflections
    RestoreDrawState();
}

void UrGLBackend::FlushSegmentEffects(bool endingInDepthClear) {
    const bool hadPersp = segmentHasPerspective_;
    const bool segEligible = SegmentEligible();
    const SegmentPasses passes = PendingSegmentPasses();
    const bool wasSoftDepthValid = softDepthValid_;
    const Mat4 proj = segmentProj_;
    const Vec3 eye = segmentEye_;
    ResetSegment();
    softDepthValid_ = false;

    if (!ready_ || !scene_.fbo || !hadPersp) return;
    if (!(scene_.active.gtao || scene_.active.ssr)) return;

    const bool skipEffects =
        !segEligible || (endingInDepthClear && hasLastWorldEye_ &&
                         !EyesWithin(eye, lastWorldEye_, kMaxWorldEyeStep));
    if (segEligible) {
        frameEye_ = eye;
        hasFrameEye_ = true;
    }

    if (skipEffects) {
        if (scene_.active.ssr && gbufDirty_) {
            gl_.Disable(GL_SCISSOR_TEST);
            ClearSceneGbuf();
            RestoreDrawState();
        }
        return;
    }

    if (passes) {
        if (!endingInDepthClear && scene_.multisampled && scene_.resolveFbo) {
            // Final 3D segment: resolve MSAA color once and apply GTAO/SSR directly to the
            // single-sample resolve target so CompositeFromScene can skip a second MSAA resolve.
            gl_.Disable(GL_SCISSOR_TEST);
            gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_.fbo);
            gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, scene_.resolveFbo);
            if (scene_.active.ssr && gl_.ReadBuffer) gl_.ReadBuffer(GL_COLOR_ATTACHMENT0);
            gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT,
                                GL_NEAREST);
            glState_.fboValid = false;
            RunSegmentPostPasses(scene_.resolveFbo, scene_.colorTex,
                                 /*resolveColorBeforeSsr=*/false, passes, proj,
                                 wasSoftDepthValid);
            sceneColorResolved_ = true;
        } else {
            const GLuint applyFbo = scene_.colorOnlyFbo ? scene_.colorOnlyFbo : scene_.fbo;
            RunSegmentPostPasses(applyFbo, scene_.colorTex,
                                 /*resolveColorBeforeSsr=*/scene_.multisampled, passes, proj,
                                 wasSoftDepthValid);
        }
        // 5. Clear gbuf at segment end so stale reflection masks never bleed into the next segment.
        if (scene_.active.ssr && gbufDirty_) {
            ClearSceneGbuf();
        }
        // 6. Unbind post textures and restore draw state cleanly.
        RestoreDrawState();
    } else if (scene_.active.ssr && gbufDirty_) {
        gl_.Disable(GL_SCISSOR_TEST);
        ClearSceneGbuf();
        RestoreDrawState();
    }
}

void UrGLBackend::RunFxaa(GLuint dstFbo, GLuint srcTex) {
    DisableAlphaToCoverage();
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_STENCIL_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_CLIP_DISTANCE0);
    gl_.PolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    gl_.BindVertexArray(postVao_);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, srcTex);
    gl_.BindSampler(0, samplers_[4]);

    const GLfloat params[4] = {
        1.0f / static_cast<GLfloat>(std::max(1, width_)),
        1.0f / static_cast<GLfloat>(std::max(1, height_)),
        0.0f,
        0.0f,
    };
    gl_.BindFramebuffer(GL_FRAMEBUFFER, dstFbo);
    gl_.Viewport(0, 0, width_, height_);
    gl_.UseProgram(post_.fxaa);
    gl_.Uniform4fv(0, 1, params);
    gl_.DrawArrays(GL_TRIANGLES, 0, 3);
}

void UrGLBackend::RunCas(GLuint dstFbo, GLuint srcTex) {
    DisableAlphaToCoverage();
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_STENCIL_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_CLIP_DISTANCE0);
    gl_.PolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    gl_.BindVertexArray(postVao_);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, srcTex);
    gl_.BindSampler(0, samplers_[4]);

    const GLfloat params[4] = {sharpen_, 0.0f, 0.0f, 0.0f};
    gl_.BindFramebuffer(GL_FRAMEBUFFER, dstFbo);
    gl_.Viewport(0, 0, width_, height_);
    gl_.UseProgram(post_.cas);
    gl_.Uniform4fv(0, 1, params);
    gl_.DrawArrays(GL_TRIANGLES, 0, 3);
}

void UrGLBackend::CompositeFromScene(GLuint dstFbo, bool applyGrade, GLuint srcColorTex,
                                     bool resolveMsaa) {
    DisableAlphaToCoverage();
    gl_.Disable(GL_SCISSOR_TEST); // also affects blits
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_STENCIL_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_CLIP_DISTANCE0);
    gl_.PolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // A screenshot can supply its own resolved color. Resolving the live scene a
    // second time here would overwrite work already done for the current segment.
    if (resolveMsaa && scene_.multisampled && !(sceneColorResolved_ && srcColorTex == 0)) {
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_.fbo);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, scene_.resolveFbo);
        if (scene_.active.ssr && gl_.ReadBuffer) gl_.ReadBuffer(GL_COLOR_ATTACHMENT0);
        gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT,
                            GL_NEAREST);
    }

    const GLuint colorTex = srcColorTex ? srcColorTex : scene_.colorTex;

    gl_.BindVertexArray(postVao_);
    gl_.BindSampler(0, samplers_[4]);
    gl_.BindSampler(1, samplers_[4]);

    const auto pass1 = [this](GLuint fbo, int w, int h, GLuint program, GLuint source,
                              const GLfloat (&params)[4]) {
        gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl_.Viewport(0, 0, w, h);
        gl_.UseProgram(program);
        gl_.Uniform4fv(0, 1, params);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, source);
        gl_.DrawArrays(GL_TRIANGLES, 0, 3);
    };

    const bool hasScene = HasWorldScene();
    const bool clippedBloom =
        hasPerspBounds_ && (perspMinX_ > 0 || perspMinY_ > 0 || perspMaxX_ < width_ ||
                            perspMaxY_ < height_);
    const int effToneMode = (hasScene && scene_.active.hdr) ? toneMapMode_ : 0;
    GLuint bloomTex = whiteTex2D_;
    float intensity = 0.0f;
    if (hasScene && scene_.active.bloom && bloomTargets_.fbo[0]) {
        const BloomTargets& bt = bloomTargets_;
        const GLfloat threshold[4] = {bloomThreshold_, effToneMode != 0 ? 1.0f : 0.0f, 0.0f, 0.0f};
        const GLfloat stepX[4] = {1.0f / static_cast<float>(bt.width), 0.0f, 0.0f, 0.0f};
        const GLfloat stepY[4] = {0.0f, 1.0f / static_cast<float>(bt.height), 0.0f, 0.0f};
        if (clippedBloom) {
            gl_.BindFramebuffer(GL_FRAMEBUFFER, bt.fbo[0]);
            gl_.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            gl_.Clear(GL_COLOR_BUFFER_BIT);
            const std::int64_t safeW = std::max(width_, 1);
            const std::int64_t safeH = std::max(height_, 1);
            const int bx0 = static_cast<int>(
                (static_cast<std::int64_t>(perspMinX_) * bt.width) / safeW);
            const int by0 = static_cast<int>(
                (static_cast<std::int64_t>(perspMinY_) * bt.height) / safeH);
            const int bx1 = static_cast<int>(
                (static_cast<std::int64_t>(perspMaxX_) * bt.width + safeW - 1) / safeW);
            const int by1 = static_cast<int>(
                (static_cast<std::int64_t>(perspMaxY_) * bt.height + safeH - 1) / safeH);
            gl_.Enable(GL_SCISSOR_TEST);
            gl_.Scissor(bx0, by0, std::max(0, bx1 - bx0), std::max(0, by1 - by0));
            pass1(bt.fbo[0], bt.width, bt.height, post_.bright, colorTex, threshold);
            gl_.Disable(GL_SCISSOR_TEST);
        } else {
            pass1(bt.fbo[0], bt.width, bt.height, post_.bright, colorTex, threshold);
        }
        pass1(bt.fbo[1], bt.width, bt.height, post_.blur, bt.tex[0], stepX);
        pass1(bt.fbo[0], bt.width, bt.height, post_.blur, bt.tex[1], stepY);
        bloomTex = bt.tex[0];
        intensity = std::clamp(bloomIntensity_, 0.0f, 4.0f);
    }

    gl_.ActiveTexture(GL_TEXTURE0 + 1);
    gl_.BindTexture(GL_TEXTURE_2D, bloomTex);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, colorTex);
    // Limit bloom to the perspective rectangle. A bright object touching its edge
    // must leave the black bars around a letterboxed view black.
    const GLfloat bloomMinX = clippedBloom ? static_cast<GLfloat>(perspMinX_) : 0.0f;
    const GLfloat bloomMinY = clippedBloom ? static_cast<GLfloat>(perspMinY_) : 0.0f;
    const GLfloat bloomMaxX = static_cast<GLfloat>(clippedBloom ? perspMaxX_ : width_);
    const GLfloat bloomMaxY = static_cast<GLfloat>(clippedBloom ? perspMaxY_ : height_);
    const GLfloat params[12] = {
        applyGrade ? brightness_ : 0.5f,
        applyGrade ? contrast_ : 0.5f,
        applyGrade ? gamma_ : 1.0f,
        intensity,
        static_cast<float>(effToneMode),
        exposure_,
        0.0f,
        0.0f,
        bloomMinX,
        bloomMinY,
        bloomMaxX,
        bloomMaxY,
    };
    gl_.BindFramebuffer(GL_FRAMEBUFFER, dstFbo);
    gl_.Viewport(0, 0, width_, height_);
    gl_.UseProgram(post_.composite);
    gl_.Uniform4fv(0, 3, params);
    gl_.DrawArrays(GL_TRIANGLES, 0, 3);
}

void UrGLBackend::GradeTexture(GLuint dstFbo, GLuint srcTex, bool warmup) {
    DisableAlphaToCoverage();
    if (warmup) {
        gl_.Enable(GL_SCISSOR_TEST);
        gl_.Scissor(0, 0, 0, 0);
    } else {
        gl_.Disable(GL_SCISSOR_TEST);
    }
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_STENCIL_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_CLIP_DISTANCE0);
    gl_.PolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    gl_.BindVertexArray(postVao_);
    gl_.BindSampler(0, samplers_[4]);
    gl_.BindSampler(1, samplers_[4]);
    gl_.ActiveTexture(GL_TEXTURE0 + 1);
    gl_.BindTexture(GL_TEXTURE_2D, whiteTex2D_);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, srcTex);

    const GLfloat params[12] = {
        brightness_, contrast_, gamma_, 0.0f,
        0.0f,        1.0f,      0.0f,   0.0f,
        0.0f,        0.0f,      static_cast<GLfloat>(width_), static_cast<GLfloat>(height_),
    };
    gl_.BindFramebuffer(GL_FRAMEBUFFER, dstFbo);
    gl_.Viewport(0, 0, width_, height_);
    gl_.UseProgram(post_.composite);
    gl_.Uniform4fv(0, 3, params);
    gl_.DrawArrays(GL_TRIANGLES, 0, 3);
}

void UrGLBackend::BeginUiPhase() {
    if (!ready_ || uiPhase_ || state_.offscreenTarget) return;
    if (!scene_.fbo) {
        uiPhase_ = true;
        materialDirty_ = true;
        return;
    }
    if (segmentHasPerspective_ && !segmentFlushedForUi_) {
        FlushSegmentEffects(/*endingInDepthClear=*/false);
    }
    segmentFlushedForUi_ = true;
    if (!ui_.fbo) {
        uiPhase_ = true;
        materialDirty_ = true;
        return;
    }
    if (TracingDraws()) TraceNote("BeginUiPhase");
    const bool hasScene = HasWorldScene();
    const bool runFxaa =
        hasScene && scene_.active.needLdr && ldr_.fbo && fxaaEnabled_ && post_.fxaa != 0;
    const bool runCas = hasScene && scene_.active.needLdr && ldr_.fbo &&
                        (sharpen_ > 0.0f) && post_.cas != 0;
    if (runFxaa && runCas) {
        CompositeFromScene(ui_.fbo, /*applyGrade=*/false);
        RunFxaa(ldr_.fbo, ui_.colorTex);
        RunCas(ui_.fbo, ldr_.tex);
    } else if (runFxaa) {
        CompositeFromScene(ldr_.fbo, /*applyGrade=*/false);
        RunFxaa(ui_.fbo, ldr_.tex);
    } else if (runCas) {
        CompositeFromScene(ldr_.fbo, /*applyGrade=*/false);
        RunCas(ui_.fbo, ldr_.tex);
    } else {
        CompositeFromScene(ui_.fbo, /*applyGrade=*/false);
    }
    // Preserve resolved depth/stencil for depth-tested UI elements and 3D menu previews.
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_.fbo);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, ui_.fbo);
    gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_,
                        GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
    uiPhase_ = true;
    softDepthValid_ = false;
    viewFogDirty_ = true;
    materialDirty_ = true;
    RestoreDrawState();
}

void UrGLBackend::UpdateMvpFlags() {
    const Mat4 mv = Mat4::Multiply(state_.model, state_.view);
    const Mat4 mvp = Mat4::Multiply(mv, state_.proj);
    finiteMvp_ = std::all_of(std::begin(mvp.m), std::end(mvp.m),
                             [](float x) { return std::isfinite(x); });
    affineMvp_ = std::fabs(mvp.m[3]) < 1e-5f && std::fabs(mvp.m[7]) < 1e-5f &&
                 std::fabs(mvp.m[11]) < 1e-5f;
}

void UrGLBackend::CheckUiPhaseTransition() {
    if (state_.offscreenTarget || uiPhase_ || !finiteMvp_) return;
    // UT99 also queries this flag when rendering directly to the default framebuffer,
    // and MenuPreviewPBR uses it under default UrGLDrv.ini (scene_.fbo == 0).
    if (!affineMvp_) {
        // On 2D-first UI screens (e.g. UT2004 Main Menu / Entry.ut2 / Settings -> Player
        // with bRenderWorld=False), opaque/alpha-blended 2D GUI quads draw before any 3D
        // geometry, followed by a 3D menu preview actor (SpinnyDude/SpinnyWeap). Promote
        // into uiPhase_ only when MenuPreviewPBR + SidecarPBR are active and this sub-viewport
        // unlit opaque mesh actually binds PBR maps, so non-PBR or disabled-toggle draws never
        // trap later world draws in UI mode. Auxiliary non-preview sub-viewport sections (e.g.
        // translucent/unlit hair or visor passes) leave hasMainWorldPerspective_ false so the
        // immediately following opaque PBR body can still promote cleanly.
        const MaterialDesc& mat = state_.material;
        const bool hasLm = state_.lightmapCacheId != 0 &&
            LookupTextureInfo(state_.lightmapCacheId, nullptr, nullptr) != 0;
        const bool isLit = !mat.unlit &&
            (state_.useDynamicLighting || state_.useStaticLighting || hasLm || mat.ue1BakedPbr);
        const bool subViewport =
            state_.viewport.x > 0 || state_.viewport.y > 0 ||
            state_.viewport.w < width_ || state_.viewport.h < height_;
        // UT99 menu meshes are lit by the CPU (ue1BakedPbr) with no engine dynamic lights or
        // lightmap. Default OneXBlending=False enables useStaticLighting for 2X overbright, so
        // accept static lighting here too.
        const bool ut99MenuPreview = menuPreviewPbr_ && sidecarPbr_ && subViewport &&
            mat.ue1BakedPbr && !state_.useDynamicLighting && !hasLm;
        if (hasPreSceneUiDraw_ && !hasMainWorldPerspective_) {
            const bool previewSurface = mat.zWrite &&
                (mat.blendMode == BlendMode::Overwrite ||
                 (mat.blendMode == BlendMode::AlphaBlend &&
                  (mat.alphaTest || mat.alphaCutout > 0.0f)));
            if (menuPreviewPbr_ && sidecarPbr_ && subViewport && (!isLit || ut99MenuPreview) &&
                !mat.unlit && previewSurface && WillUsePbr()) {
                BeginUiPhase();
                return;
            }
        }
        // A see-through UT99 preview section must not block the opaque body that follows it.
        if (!subViewport || (isLit && !ut99MenuPreview)) {
            hasMainWorldPerspective_ = true;
        }
        hasPerspectiveDraw_ = true;
        minPerspectiveDepth_ = std::min(minPerspectiveDepth_, StateDepth());
        if (!scene_.fbo) return;
        const Rect& vp = state_.viewport;
        const auto x0 = static_cast<int>(std::clamp<std::int64_t>(vp.x, 0, width_));
        const auto x1 = static_cast<int>(
            std::clamp<std::int64_t>(static_cast<std::int64_t>(vp.x) + vp.w, 0, width_));
        const auto glY0 = static_cast<int>(std::clamp<std::int64_t>(
            static_cast<std::int64_t>(height_) - vp.y - vp.h, 0, height_));
        const auto glY1 = static_cast<int>(
            std::clamp<std::int64_t>(static_cast<std::int64_t>(height_) - vp.y, 0, height_));
        if (x1 > x0 && glY1 > glY0) {
            if (!hasPerspBounds_) {
                perspMinX_ = x0;
                perspMinY_ = glY0;
                perspMaxX_ = x1;
                perspMaxY_ = glY1;
                hasPerspBounds_ = true;
            } else {
                perspMinX_ = std::min(perspMinX_, x0);
                perspMinY_ = std::min(perspMinY_, glY0);
                perspMaxX_ = std::max(perspMaxX_, x1);
                perspMaxY_ = std::max(perspMaxY_, glY1);
            }
        }
        const bool fullViewport =
            (state_.viewport.x == 0 && state_.viewport.y == 0 &&
             state_.viewport.w == width_ && state_.viewport.h == height_);
        const bool drawEligible = aoEligible_ && fullViewport;
        if (fullViewport && state_.material.zWrite) {
            if (!aoEligible_) {
                segmentHasIneligible_ = true;
            } else if (segmentHadAoEligible_) {
                for (int i = 0; i < 16; ++i) {
                    if (std::fabs(state_.proj.m[i] - segmentProj_.m[i]) > 1e-3f) {
                        segmentProjMismatch_ = true;
                        break;
                    }
                }
            }
        }
        if (!segmentHasPerspective_ || (drawEligible && !segmentHadAoEligible_)) {
            segmentProj_ = state_.proj;
            segmentEye_ = ComputeCamWorldPos(state_.view);
        }
        if (!fullViewport) segmentFullViewport_ = false;
        segmentHasPerspective_ = true;
        if (drawEligible) segmentHadAoEligible_ = true;
        return;
    }
    const BlendMode b = state_.material.blendMode;
    // Skybox portal stencil/depth quads (Invisible), additive/screen sprites (coronas,
    // muzzle flashes), and modulate/darken decals/shadows must not mark or end the 3D phase.
    if (b == BlendMode::Invisible || b == BlendMode::Translucent ||
        b == BlendMode::Brighten || b == BlendMode::Additive ||
        b == BlendMode::Modulate || b == BlendMode::Darken) {
        return;
    }
    // Pure 2D frames stay outside uiPhase_ until a 3D UI preview follows (preserving tests
    // that assert !InUiPhase() on pure 2D frames), while recording that 2D GUI already drew
    // so a subsequent SpinnyDude/SpinnyWeap preview promotes into uiPhase_ automatically.
    if (!hasPerspectiveDraw_) {
        hasPreSceneUiDraw_ = true;
        return;
    }
    // In-world UE2 sprites (DT_Sprite via FCanvasUtil inside RenderLevel) push state deeper
    // than the enclosing 3D scene scope; wait until the stack unwinds to HUD depth.
    if (StateDepth() > minPerspectiveDepth_) return;
    if (!scene_.fbo) {
        uiPhase_ = true;
        materialDirty_ = true;
        return;
    }
    if (ui_.fbo) {
        BeginUiPhase();
    } else {
        if (segmentHasPerspective_ && !segmentFlushedForUi_) {
            FlushSegmentEffects(/*endingInDepthClear=*/false);
        }
        segmentFlushedForUi_ = true;
        uiPhase_ = true;
        materialDirty_ = true;
    }
}

bool UrGLBackend::HasWorldScene() const {
    return hasPerspectiveDraw_ && (hasMainWorldPerspective_ || !hasPreSceneUiDraw_);
}

bool UrGLBackend::DrawsHdrScene() const {
    // Frames without a world scene (menus, loading screens) are composited without tone mapping,
    // so their draws keep the stock 0..1 clamp and screen blend.
    return scene_.active.hdr && !state_.offscreenTarget && !uiPhase_ && HasWorldScene();
}

bool UrGLBackend::WillUsePbr() {
    const MaterialDesc& mat = state_.material;
    const std::int32_t effMode = state_.lightingOnly
        ? static_cast<std::int32_t>(MaterialMode::LightingOnly)
        : static_cast<std::int32_t>(mat.mode);
    if (!(effMode <= 2 || effMode == static_cast<std::int32_t>(MaterialMode::Terrain))) return false;
    bool hasPbr = mat.hasPbrOrm || HasCharacterLayers(mat);
    if (!hasPbr && mat.hasNormalMap && mat.normalMapCacheId) {
        bool isCube = false;
        const GLuint tex = LookupTextureInfo(mat.normalMapCacheId, &isCube, nullptr);
        if (tex && !isCube) hasPbr = true;
    }
    return hasPbr && EnsurePbrShader();
}

bool UrGLBackend::IsSoftParticleEligible(bool wantPbr) const {
    if (!softParticles_ || !depthResolve_.tex || !SoftShaderHandle()) return false;
    if (state_.offscreenTarget || uiPhase_ || !aoEligible_) return false;
    if (wantPbr) return false;
    const MaterialDesc& m = state_.material;
    if (!m.softParticle || !m.zTest || m.zWrite) return false;
    if (!finiteMvp_ || affineMvp_) return false;
    switch (m.blendMode) {
    case BlendMode::AlphaBlend:
    case BlendMode::AlphaModulate:
    case BlendMode::Translucent:
    case BlendMode::Brighten:
    case BlendMode::Premultiplied:
    case BlendMode::Additive:
        return true;
    default:
        return false;
    }
}

void UrGLBackend::PrepareSoftDepth() {
    if (!softParticles_ || softDepthValid_ || !IsSoftParticleEligible(WillUsePbr())) return;
    if (!scene_.fbo || !depthResolve_.fbo || !depthResolve_.tex) return;
    const bool msaaShaderResolve = scene_.multisampled && scene_.depthTexMs && post_.depthResolve;
    gl_.Disable(GL_SCISSOR_TEST);
    ResolveSceneDepth();
    if (msaaShaderResolve) {
        RestoreDrawState();
    } else {
        gl_.BindFramebuffer(GL_FRAMEBUFFER, DefaultFramebuffer());
        glState_.fboValid = false;
        gl_.Enable(GL_SCISSOR_TEST);
    }
    softDepthValid_ = true;
}

void UrGLBackend::DestroyCopyTarget() {
    if (ready_ && copyFbo_) {
        gl_.DeleteFramebuffers(1, &copyFbo_);
        glState_.fboValid = false;
    }
    if (ready_ && copyRbo_) gl_.DeleteRenderbuffers(1, &copyRbo_);
    copyFbo_ = copyRbo_ = 0;
    presented_ = false;
    presentedFromUiFbo_ = false;
}

void UrGLBackend::ForgetTextureHandle(GLuint handle) {
    if (!handle) return;
    for (GLuint& b : glState_.boundTex2D) {
        if (b == handle) b = 0;
    }
    for (GLuint& b : glState_.boundTexCube) {
        if (b == handle) b = 0;
    }
}

void UrGLBackend::DestroyRenderTarget(RenderTargetEntry& rt) {
    if (rt.colorTex) ForgetTextureHandle(rt.colorTex);
    if (ready_) {
        if (rt.fbo) {
            gl_.DeleteFramebuffers(1, &rt.fbo);
            glState_.fboValid = false;
        }
        if (rt.colorTex) gl_.DeleteTextures(1, &rt.colorTex);
        if (rt.depthStencilRbo) gl_.DeleteRenderbuffers(1, &rt.depthStencilRbo);
    }
    rt = RenderTargetEntry{};
}

void UrGLBackend::Shutdown() {
    CancelStream();
    glState_.layout.streamCount = 0;
    if (ready_) {
        FlushAllResources();
        for (auto& buffer : textureStagingBuffers_) DeleteTextureStagingBuffer(buffer);
        DestroySceneTargets();
        post_.Destroy(gl_);
        if (postVao_) gl_.DeleteVertexArrays(1, &postVao_);
        postVao_ = 0;
        DestroyPipelineObjects();
    } else {
        vboCache_.clear();
        iboCache_.clear();
        texCache_.clear();
        rtCache_.clear();
    }
    DestroyCopyTarget();
    if (ready_ && debugEnabled_) gl_.DebugMessageCallback(nullptr, nullptr);
    debugEnabled_ = false;
    ready_ = false;
    width_ = height_ = 0;
#if !defined(_WIN32)
    windowWidth_ = windowHeight_ = 0;
    smoothStretch_ = true;
#endif
    DrainDebugMessages();
    LogFpsSummary();
}

void UrGLBackend::Resize(int w, int h) {
    w = std::max(w, 0);
    h = std::max(h, 0);
    if (w == width_ && h == height_) return;
    DestroyCopyTarget();
    DestroySceneTargets(); // recreated at the new size by the next BeginFrame()
    sceneFailed_ = false;
    width_ = w;
    height_ = h;
    if (!ready_ || !w || !h) return;

    gl_.GenRenderbuffers(1, &copyRbo_);
    gl_.BindRenderbuffer(GL_RENDERBUFFER, copyRbo_);
    gl_.RenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
    gl_.GenFramebuffers(1, &copyFbo_);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, copyFbo_);
    gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, copyRbo_);
    const bool complete = gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glState_.fboValid = false;
    if (!complete) {
        Log("UrGLDrv: screenshot copy buffer incomplete (%dx%d)", w, h);
        DestroyCopyTarget();
    }
}

void UrGLBackend::SetDefaultVertexAttributes() {
    gl_.VertexAttrib3f(static_cast<GLuint>(VertexAttribFunc::Normal), 0.0f, 0.0f, 1.0f);
    gl_.VertexAttrib4f(static_cast<GLuint>(VertexAttribFunc::Diffuse), 1.0f, 1.0f, 1.0f, 1.0f);
    gl_.VertexAttrib4f(static_cast<GLuint>(VertexAttribFunc::Specular), 0.0f, 0.0f, 0.0f, 0.0f);
}

void UrGLBackend::BeginFrame(int w, int h) {
    Resize(w, h);
    if (hasFrameEye_) {
        lastWorldEye_ = frameEye_;
        hasLastWorldEye_ = true;
        hasFrameEye_ = false;
    }
    ++frameCounter_;
    traceDrawIndex_ = 0;
    if (TracingDraws()) {
        Log("UrGLDrv: trace: === BeginFrame %llu (%dx%d) ===",
            static_cast<unsigned long long>(frameCounter_), width_, height_);
    }
    presented_ = false;
    presentedFromUiFbo_ = false;
    uiPhase_ = false;
    segmentFlushedForUi_ = false;
    hasPerspectiveDraw_ = false;
    hasMainWorldPerspective_ = false;
    hasPreSceneUiDraw_ = false;
    hasPerspBounds_ = false;
    perspMinX_ = perspMinY_ = perspMaxX_ = perspMaxY_ = 0;
    minPerspectiveDepth_ = kMaxStateDepth + 1;
    softDepthValid_ = false;
    aoEligible_ = true;
    ResetSegment();
    sceneColorResolved_ = false;
    segmentProj_ = Mat4::Identity();
    segmentEye_ = Vec3{};
    segmentDrawEye_ = Vec3{};
    stack_.clear();
    overflow_ = 0;
    state_ = RenderState{};
    affineMvp_ = finiteMvp_ = true;
    dynVboLegacyPending_ = false;
    dynIboLegacyPending_ = false;
    lastDynVboOffset_ = 0;
    lastDynIboOffset_ = 0;
    glState_ = CachedGLState{};
    viewFogDirty_ = objectLightDirty_ = materialDirty_ = true;
    viewFogUploaded_ = objectLightUploaded_ = materialUploaded_ = false;
    if (ready_) {
        if (frameCounter_ == 1) {
            PrimeDynamicRing(dynVbo_, dynVboSlots_, kDynVboInitialCapacity);
            PrimeDynamicRing(dynIbo_, dynIboSlots_, kDynIboInitialCapacity);
        }
        // Rotate and orphan dynamic ring buffers at frame start only if >75% consumed.
        if (!dynVbo_.empty() && dynVboCapacity_ > 0 &&
            dynVboOffset_ > (dynVboCapacity_ * 3u) / 4u &&
            RotateDynamicRing(dynVbo_, dynVboSlots_, dynVboIndex_, dynVboCapacity_, 0)) {
            dynVboOffset_ = 0;
        }
        if (!dynIbo_.empty() && dynIboCapacity_ > 0 &&
            dynIboOffset_ > (dynIboCapacity_ * 3u) / 4u &&
            RotateDynamicRing(dynIbo_, dynIboSlots_, dynIboIndex_, dynIboCapacity_, 0)) {
            dynIboOffset_ = 0;
        }

        PrepareSceneTargets();
        // With either FXAA or sharpening on, the composite pass goes straight to the HUD target
        // only in frames without a world: loading screens and menus. On AMD its first use there
        // can stall as well. Prime it once, as soon as there is a HUD target.
        if (compositeWarmupPending_ && ui_.fbo) {
            compositeWarmupPending_ = false;
            GradeTexture(ui_.fbo, scene_.colorTex, /*warmup=*/true);
            gl_.UseProgram(0);
        }
        // On AMD the first real reflection draw can stall the driver even after linking.
        // Prime the actual targets once, before the normal frame bindings replace ours.
        if (ssrWarmupPending_ && width_ > 0 && height_ > 0) {
            ssrWarmupPending_ = false;
            if (scene_.active.ssr && scene_.colorOnlyFbo && scene_.gbufTex && ssr_.fbo &&
                depthResolve_.tex) {
                SegmentPasses warm;
                warm.ssr = true;
                warm.warmup = true;
                RunSegmentPostPasses(scene_.colorOnlyFbo, scene_.colorTex,
                                     /*resolveColorBeforeSsr=*/false, warm, Mat4::Identity());
                // With MSAA, mirrors that end the world get their reflections in the resolved
                // picture, which is another kind of target. Repeat the last pass there.
                if (scene_.multisampled && scene_.resolveFbo) {
                    gl_.BindFramebuffer(GL_FRAMEBUFFER, scene_.resolveFbo);
                    gl_.Enable(GL_BLEND);
                    gl_.DrawArrays(GL_TRIANGLES, 0, 3);
                    gl_.Disable(GL_BLEND);
                }
                gl_.UseProgram(0);
            }
        }
        if (scene_.active.ssr && gbufDirty_) {
            gl_.Disable(GL_SCISSOR_TEST);
            ClearSceneGbuf();
        }
        gl_.BindFramebuffer(GL_FRAMEBUFFER, DefaultFramebuffer());
        glState_.fboValid = false;
        gl_.Enable(GL_SCISSOR_TEST);
        gl_.StencilMask(0xffffffffu);

        if (vao_) {
            gl_.BindVertexArray(vao_);
            if (trimDynamicRings_) {
                // A flush can occur between upload and draw. Only now are the
                // previous frame's bindings gone and the owning VAO current.
                const auto trim = [this](auto& names, auto& slots, std::size_t& index) {
                    if (names.size() <= kRingSlots) return;
                    // Keep the current buffer and its offset together, including
                    // when BeginFrame just rotated into an overflow slot.
                    if (index >= kRingSlots) {
                        std::swap(names[index], names[kRingSlots - 1]);
                        std::swap(slots[index], slots[kRingSlots - 1]);
                        index = kRingSlots - 1;
                    }
                    gl_.DeleteBuffers(static_cast<GLsizei>(names.size() - kRingSlots),
                                      names.data() + kRingSlots);
                    names.resize(kRingSlots);
                    slots.resize(kRingSlots);
                };
                trim(dynVbo_, dynVboSlots_, dynVboIndex_);
                trim(dynIbo_, dynIboSlots_, dynIboIndex_);
                trimDynamicRings_ = false;
            }
            for (GLuint loc = 0; loc < static_cast<GLuint>(kMaxVertexAttribs); ++loc) {
                gl_.DisableVertexAttribArray(loc);
            }
            SetDefaultVertexAttributes();
            glState_.vaoBound = true;
            glState_.enabledAttribsMask = 0;
        }

        gl_.BindBufferBase(GL_UNIFORM_BUFFER, 0, uboViewFog_);
        gl_.BindBufferBase(GL_UNIFORM_BUFFER, 1, uboObjectLight_);
        gl_.BindBufferBase(GL_UNIFORM_BUFFER, 2, uboMaterial_);

        // Bind fallback textures and linear-clamp sampler once; draws only touch active units.
        for (GLuint u = 0; u < kTexUnitCount; ++u) {
            gl_.ActiveTexture(GL_TEXTURE0 + u);
            if (u >= kCubeTexUnitBase && u < kCubeTexUnitBase + kMaxTexStages) {
                gl_.BindTexture(GL_TEXTURE_CUBE_MAP, blackCubemap_);
                glState_.boundTexCube[u - kCubeTexUnitBase] = blackCubemap_;
            } else {
                gl_.BindTexture(GL_TEXTURE_2D, whiteTex2D_);
                glState_.boundTex2D[u] = whiteTex2D_;
            }
            gl_.BindSampler(u, samplers_[4]);
            glState_.boundSampler[u] = samplers_[4];
        }
        glState_.activeTexUnit = kTexUnitCount - 1;
    }
    SetViewport(0, 0, width_, height_);
}

void UrGLBackend::ApplyActiveFramebuffer() {
    if (!ready_) return;
    GLuint fbo = DefaultFramebuffer();
    if (state_.offscreenTarget && state_.renderTargetCacheId != 0 && !rtCache_.empty()) {
        auto it = rtCache_.find(state_.renderTargetCacheId);
        if (it != rtCache_.end() && it->second.fbo) fbo = it->second.fbo;
    }
    if (!glState_.fboValid || glState_.boundFbo != fbo) {
        gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        glState_.boundFbo = fbo;
        glState_.fboValid = true;
    }
}

void UrGLBackend::ApplyViewport() {
    if (!ready_) return;
    int targetH = height_;
    if (state_.offscreenTarget) {
        if (state_.renderTargetCacheId == 0 || rtCache_.empty()) return;
        auto it = rtCache_.find(state_.renderTargetCacheId);
        if (it == rtCache_.end() || !it->second.fbo) return;
        targetH = it->second.height;
    }
    const Rect& r = state_.viewport;
    // Offscreen targets are already flipped in the vertex shader.
    const int glY = state_.offscreenTarget ? r.y : targetH - r.y - r.h;
    gl_.Viewport(r.x, glY, r.w, r.h);
    gl_.Scissor(r.x, glY, r.w, r.h);
}

void UrGLBackend::SetViewport(int x, int y, int w, int h) {
    state_.viewport = Rect{x, y, std::max(w, 0), std::max(h, 0)};
    ApplyViewport();
}

void UrGLBackend::Clear(bool useColor, float r, float g, float b, float a, bool useDepth,
                        float depth, bool useStencil, std::uint32_t stencil) {
    if (!ready_) return;
    if (state_.offscreenTarget && state_.renderTargetCacheId == 0) return;
    if (TracingDraws()) {
        Log("UrGLDrv: trace: Clear(c=%d d=%d s=%d off=%d vp=%d,%d,%dx%d)", useColor ? 1 : 0,
            useDepth ? 1 : 0, useStencil ? 1 : 0, state_.offscreenTarget ? 1 : 0,
            state_.viewport.x, state_.viewport.y, state_.viewport.w, state_.viewport.h);
    }
    if (useDepth && !state_.offscreenTarget && !uiPhase_) {
        if (segmentHasPerspective_) {
            FlushSegmentEffects(/*endingInDepthClear=*/true);
        } else {
            segmentHasIneligible_ = false;
            segmentProjMismatch_ = false;
        }
    }
    ApplyActiveFramebuffer();
    GLbitfield mask = 0;
    if (useColor) {
        if (!state_.offscreenTarget && !uiPhase_ && !hasPerspectiveDraw_ &&
            state_.viewport.x == 0 && state_.viewport.y == 0 &&
            state_.viewport.w == width_ && state_.viewport.h == height_) {
            hasPreSceneUiDraw_ = false;
        }
        if (!state_.offscreenTarget && (!uiPhase_ || !ui_.fbo)) sceneColorResolved_ = false;
        if (!glState_.valid || !glState_.colorMask) {
            gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glState_.colorMask = true;
            glState_.colorMask1 = true;
        }
        // Keep a clean SSR G-buffer masked off during color clear so glClear never writes the
        // scene clear color (e.g. alpha=1.0) into attachment 1 or wastes 4x MSAA clear bandwidth.
        if (scene_.active.ssr && !state_.offscreenTarget && !uiPhase_ && !gbufDirty_ &&
            gl_.ColorMaski && (!glState_.valid || glState_.colorMask1)) {
            gl_.ColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glState_.colorMask1 = false;
        }
        gl_.ClearColor(r, g, b, a);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (useDepth) {
        if (!state_.offscreenTarget) softDepthValid_ = false;
        if (!glState_.valid || !glState_.depthMask) {
            gl_.DepthMask(GL_TRUE);
            glState_.depthMask = true;
        }
        gl_.ClearDepthf(depth);
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (useStencil) {
        if (!glState_.valid || glState_.stencil.writeMask != 0xffffffffu) {
            gl_.StencilMask(0xffffffffu);
            glState_.stencil.writeMask = 0xffffffffu;
        }
        gl_.ClearStencil(static_cast<GLint>(stencil));
        mask |= GL_STENCIL_BUFFER_BIT;
    }
    if (mask) gl_.Clear(mask);
    if (scene_.active.ssr && !state_.offscreenTarget && !uiPhase_ && (useColor || useDepth)) {
        // A scissored clear cannot certify the rest of the attachment as clean.
        const Rect& vp = state_.viewport;
        const bool full = vp.x == 0 && vp.y == 0 && vp.w == width_ && vp.h == height_;
        if (!gbufDirty_ && (!useColor || gl_.ColorMaski)) return;
        if (full) gbufDirty_ = false;
        if (gl_.ColorMaski) {
            gl_.ColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glState_.colorMask1 = true;
        }
        if (gl_.ClearBufferfv) {
            const GLfloat zeros[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            gl_.ClearBufferfv(GL_COLOR, 1, zeros);
        }
        if (state_.viewport.x == 0 && state_.viewport.y == 0 && state_.viewport.w == width_ &&
            state_.viewport.h == height_) {
            gbufDirty_ = false;
        }
    }
}

#if !defined(_WIN32)
bool UrGLBackend::NeedsStretch() const {
    return ready_ && copyFbo_ && windowWidth_ > 0 && windowHeight_ > 0 &&
           (windowWidth_ != width_ || windowHeight_ != height_);
}

// Last step of a frame: the finished picture over the whole window.
void UrGLBackend::StretchToWindow() {
    if (!NeedsStretch()) return;
    gl_.Disable(GL_SCISSOR_TEST); // blits are scissored too
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, presentedFromUiFbo_ ? ui_.fbo : copyFbo_);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, windowWidth_, windowHeight_,
                        GL_COLOR_BUFFER_BIT, smoothStretch_ ? GL_LINEAR : GL_NEAREST);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl_.Enable(GL_SCISSOR_TEST);
    glState_.fboValid = false;
    glState_.valid = false;
}
#endif

void UrGLBackend::EndFrame() {
    bool skipCopyBlit = false;
    presentedFromUiFbo_ = false;
#if defined(_WIN32)
    constexpr GLuint presentFbo = 0;
#else
    // A picture that gets stretched goes to the copy first, or a smaller window cuts it off.
    const GLuint presentFbo = NeedsStretch() ? copyFbo_ : 0;
#endif
    if (ready_ && scene_.fbo) {
        if (ui_.fbo) {
            if (!uiPhase_) {
                const bool savedOffscreen = state_.offscreenTarget;
                state_.offscreenTarget = false;
                BeginUiPhase();
                state_.offscreenTarget = savedOffscreen;
            }
            const bool identityGrade = std::fabs(brightness_ - 0.5f) < 1e-4f &&
                                       std::fabs(contrast_ - 0.5f) < 1e-4f &&
                                       std::fabs(gamma_ - 1.0f) < 1e-4f;
            if (identityGrade) {
                if (!presentFbo) {
                    gl_.Disable(GL_SCISSOR_TEST);
                    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, ui_.fbo);
                    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                    gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_,
                                        GL_COLOR_BUFFER_BIT, GL_NEAREST);
                    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
                    glState_.fboValid = false;
                }
                presentedFromUiFbo_ = true;
                skipCopyBlit = true;
            } else {
                GradeTexture(presentFbo, ui_.colorTex);
            }
        } else {
            if (segmentHasPerspective_) {
                const bool savedOffscreen = state_.offscreenTarget;
                state_.offscreenTarget = false;
                FlushSegmentEffects(/*endingInDepthClear=*/false);
                state_.offscreenTarget = savedOffscreen;
            }
            CompositeFromScene(presentFbo, /*applyGrade=*/true);
        }
        RestoreDrawState();
#if !defined(_WIN32)
        if (presentFbo) skipCopyBlit = true;
#endif
    }
#if !defined(_WIN32)
    // If no offscreen scene target exists and the window is smaller than the render size, FBO 0
    // only holds the clipped window area; avoid stretching unwritten copyRbo_ memory over it.
    const bool canStretch = scene_.fbo != 0 || !NeedsStretch() ||
                            (windowWidth_ >= width_ && windowHeight_ >= height_);
#endif
    if (ready_ && copyFbo_ && !skipCopyBlit) {
        gl_.Disable(GL_SCISSOR_TEST); // blits are scissored too
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, copyFbo_);
        gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT,
                            GL_NEAREST);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
        glState_.fboValid = false;
        gl_.Enable(GL_SCISSOR_TEST);
    }
#if !defined(_WIN32)
    if (canStretch) StretchToWindow();
#endif
    presented_ = true;
    // UT2004 may begin several precache passes before the first EndFrame.
    if (ready_ && !hasCompletedFrame_) {
        CheckGLErrors("FirstFrame");
        hasCompletedFrame_ = true;
    }
    if (debugEnabled_) DrainDebugMessages();
    if (fpsLog_ && ready_) CountFrame();
}

void UrGLBackend::ClearDefaultFramebufferBlack() {
    if (!ready_) return;
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl_.Clear(GL_COLOR_BUFFER_BIT);
    gl_.Enable(GL_SCISSOR_TEST);
    glState_.fboValid = false;
    glState_.valid = false;
}

void UrGLBackend::ReadPixels(int w, int h, std::uint8_t* out_bgra, bool flipped) {
    if (!out_bgra || w <= 0 || h <= 0) return;
    std::size_t totalBytes = 0;
    if (!MinUncompressedMipSize(w, h, 4u, &totalBytes)) return;
    const std::size_t stride = static_cast<std::size_t>(w) * 4u;
    std::memset(out_bgra, 0, totalBytes);
    if (!ready_) return;

    // Mid-frame on the scene path the image is not in FBO 0 yet: composite it on demand
    // without mutating live scene color/gbuf, UI target, or segment tracking flags.
    const bool composite = !presented_ && scene_.fbo;
    if (composite) {
        if (ui_.fbo && uiPhase_) {
            GradeTexture(copyFbo_, ui_.colorTex);
        } else {
            const SegmentPasses passes = PendingSegmentPasses();
            GLuint srcColorTex = 0;
            bool resolveMsaa = true;
            if (passes) {
                GLuint segTargetFbo = 0;
                GLuint segColorTex = 0;
                if (scene_.multisampled && scene_.resolveFbo) {
                    segTargetFbo = scene_.resolveFbo;
                    segColorTex = scene_.colorTex;
                } else if (!scene_.multisampled &&
                           EnsureReadbackHdrTarget(scene_.active.hdr ? GL_RGBA16F : GL_RGBA8)) {
                    segTargetFbo = readback_.hdrFbo;
                    segColorTex = readback_.hdrTex;
                }
                if (segTargetFbo && segColorTex) {
                    gl_.Disable(GL_SCISSOR_TEST);
                    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_.fbo);
                    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, segTargetFbo);
                    if (scene_.active.ssr && gl_.ReadBuffer) gl_.ReadBuffer(GL_COLOR_ATTACHMENT0);
                    gl_.BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_,
                                        GL_COLOR_BUFFER_BIT, GL_NEAREST);
                    glState_.fboValid = false;
                    RunSegmentPostPasses(segTargetFbo, segColorTex, /*resolveColorBeforeSsr=*/false,
                                         passes, segmentProj_,
                                         /*depthAlreadyResolved=*/softDepthValid_);
                    srcColorTex = segColorTex;
                    resolveMsaa = false;
                }
            }
            const bool hasScene =
                HasWorldScene();
            const bool runFxaa = hasScene && scene_.active.needLdr && ldr_.fbo &&
                                 fxaaEnabled_ && post_.fxaa != 0;
            const bool runCas = hasScene && scene_.active.needLdr && ldr_.fbo &&
                                (sharpen_ > 0.0f) && post_.cas != 0;
            if ((runFxaa || runCas) && EnsureReadbackLdrTarget()) {
                if (runFxaa && runCas) {
                    CompositeFromScene(readback_.ldrFbo, /*applyGrade=*/false, srcColorTex,
                                       resolveMsaa);
                    RunFxaa(ldr_.fbo, readback_.ldrTex);
                    RunCas(readback_.ldrFbo, ldr_.tex);
                    GradeTexture(copyFbo_, readback_.ldrTex);
                } else if (runFxaa) {
                    CompositeFromScene(ldr_.fbo, /*applyGrade=*/false, srcColorTex, resolveMsaa);
                    RunFxaa(readback_.ldrFbo, ldr_.tex);
                    GradeTexture(copyFbo_, readback_.ldrTex);
                } else {
                    CompositeFromScene(ldr_.fbo, /*applyGrade=*/false, srcColorTex, resolveMsaa);
                    RunCas(readback_.ldrFbo, ldr_.tex);
                    GradeTexture(copyFbo_, readback_.ldrTex);
                }
            } else {
                CompositeFromScene(copyFbo_, /*applyGrade=*/true, srcColorTex, resolveMsaa);
            }
        }
        RestoreDrawState();
    }
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    // After a swap the back buffer is undefined (often black): use the saved copy (or ui_.fbo
    // directly when EndFrame presented an identity-grade blit from ui_.fbo).
    if (presented_ && presentedFromUiFbo_ && ui_.fbo) {
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, ui_.fbo);
    } else if ((presented_ || composite) && copyFbo_) {
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, copyFbo_);
    }
    glState_.fboValid = false;
    gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl_.ReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, out_bgra);
    ApplyActiveFramebuffer();
    ApplyViewport();

    if (!flipped) { // GL returns the bottom row first
        for (int y = 0; y < h / 2; ++y) {
            std::uint8_t* top = out_bgra + stride * static_cast<std::size_t>(y);
            std::uint8_t* bottom = out_bgra + stride * static_cast<std::size_t>(h - 1 - y);
            std::swap_ranges(top, top + stride, bottom);
        }
    }
    for (std::size_t i = 3; i < totalBytes; i += 4) out_bgra[i] = 0xff;
}

void UrGLBackend::PushState() {
    // Count pushes past the limit so later pops stay balanced.
    if (stack_.size() >= kMaxStateDepth) {
        ++overflow_;
        return;
    }
    stack_.push_back(state_);
}

void UrGLBackend::PopState() {
    if (overflow_) {
        --overflow_;
        return;
    }
    if (stack_.empty()) return;
    const RenderState& saved = stack_.back();
    const auto changed = [](const auto& a, const auto& b) {
        return std::memcmp(&a, &b, sizeof(a)) != 0;
    };
    const bool targetChanged = state_.offscreenTarget != saved.offscreenTarget;
    const bool lightsChanged = state_.useDynamicLighting != saved.useDynamicLighting ||
                               state_.useStaticLighting != saved.useStaticLighting;
    const bool viewChanged = changed(state_.view, saved.view) || changed(state_.proj, saved.proj);
    const bool modelChanged = changed(state_.model, saved.model);
    viewFogDirty_ = viewFogDirty_ || targetChanged || viewChanged || changed(state_.fog, saved.fog) ||
                    state_.clipPlaneEnabled != saved.clipPlaneEnabled ||
                    changed(state_.clipPlane, saved.clipPlane) || changed(state_.upDir, saved.upDir);
    objectLightDirty_ = objectLightDirty_ || modelChanged || state_.globalColor != saved.globalColor ||
        changed(state_.ambientLight, saved.ambientLight) || changed(state_.lights, saved.lights) ||
        lightsChanged || state_.modulateLighting2X != saved.modulateLighting2X ||
        state_.allowBicubicLightmap != saved.allowBicubicLightmap ||
        state_.lightmapCacheId != saved.lightmapCacheId ||
        changed(state_.lightmapBounds, saved.lightmapBounds);
    materialDirty_ = materialDirty_ || changed(state_.material, saved.material) ||
        state_.lightingOnly != saved.lightingOnly || lightsChanged ||
        state_.lightmapCacheId != saved.lightmapCacheId;
    state_ = saved;
    stack_.pop_back();
    if (modelChanged || viewChanged) UpdateMvpFlags();
    if (targetChanged) softDepthValid_ = false;
    UnbindRenderTargetTexture();
    ApplyActiveFramebuffer();
    ApplyViewport();
}

void UrGLBackend::SetTransform(TransformType type, const Mat4& matrix) {
    switch (type) {
    case TransformType::LocalToWorld:
        state_.model = matrix;
        objectLightDirty_ = true;
        break;
    case TransformType::WorldToCamera:
        state_.view = matrix;
        viewFogDirty_ = true;
        break;
    case TransformType::CameraToScreen:
        state_.proj = matrix;
        viewFogDirty_ = true;
        break;
    }
    UpdateMvpFlags();
}

void UrGLBackend::SetGlobalColor(const Color4f& color) {
    state_.globalColorAfterMaterial = true;
    const std::uint32_t bgra = color.ToBGRA();
    if (state_.globalColor == bgra) return;
    state_.globalColor = bgra;
    objectLightDirty_ = true;
}

void UrGLBackend::SetAmbientLight(const Color4f& color) {
    if (state_.ambientLight.r == color.r && state_.ambientLight.g == color.g &&
        state_.ambientLight.b == color.b && state_.ambientLight.a == color.a) {
        return;
    }
    state_.ambientLight = color;
    objectLightDirty_ = true;
}

void UrGLBackend::SetLighting(bool useDynamic, bool useStatic, bool modulate2X,
                              std::uint64_t lightmapCacheId, bool lightingOnly,
                              bool allowBicubic) {
    const bool boundsDefault = state_.lightmapBounds[0] == 0.0f &&
                               state_.lightmapBounds[1] == 0.0f &&
                               state_.lightmapBounds[2] == 1.0f &&
                               state_.lightmapBounds[3] == 1.0f;
    if (state_.useDynamicLighting == useDynamic && state_.useStaticLighting == useStatic &&
        state_.modulateLighting2X == modulate2X && state_.lightmapCacheId == lightmapCacheId &&
        state_.lightingOnly == lightingOnly && state_.allowBicubicLightmap == allowBicubic &&
        boundsDefault) {
        return;
    }
    state_.useDynamicLighting = useDynamic;
    state_.useStaticLighting = useStatic;
    state_.modulateLighting2X = modulate2X;
    state_.lightmapCacheId = lightmapCacheId;
    state_.lightingOnly = lightingOnly;
    state_.allowBicubicLightmap = allowBicubic;
    state_.lightmapBounds[0] = 0.0f;
    state_.lightmapBounds[1] = 0.0f;
    state_.lightmapBounds[2] = 1.0f;
    state_.lightmapBounds[3] = 1.0f;
    objectLightDirty_ = true;
    materialDirty_ = true;
}

void UrGLBackend::SetLightmapBounds(float minU, float minV, float maxU, float maxV) {
    if (std::isfinite(minU) && std::isfinite(minV) && std::isfinite(maxU) && std::isfinite(maxV) &&
        minU <= maxU && minV <= maxV) {
        state_.lightmapBounds[0] = minU;
        state_.lightmapBounds[1] = minV;
        state_.lightmapBounds[2] = maxU;
        state_.lightmapBounds[3] = maxV;
    } else {
        state_.lightmapBounds[0] = 0.0f;
        state_.lightmapBounds[1] = 0.0f;
        state_.lightmapBounds[2] = 1.0f;
        state_.lightmapBounds[3] = 1.0f;
    }
    objectLightDirty_ = true;
}

void UrGLBackend::SetLight(int index, const LightDesc& light) {
    if (index < 0 || index >= static_cast<int>(kMaxLights)) return;
    LightDesc& slot = state_.lights[static_cast<std::size_t>(index)];
    slot = light;
    // One bad number would spread over everything the light reaches.
    for (const float value :
         {light.position.x, light.position.y, light.position.z, light.direction.x,
          light.direction.y, light.direction.z, light.color.x, light.color.y, light.color.z,
          light.fadeConstant, light.fadeSlope, light.spotCosCutoff}) {
        if (!std::isfinite(value)) slot.enabled = false;
    }
    objectLightDirty_ = true;
}

void UrGLBackend::SetFog(const FogDesc& fog) {
    state_.fog = fog;
    viewFogDirty_ = true;
}

void UrGLBackend::SetClipPlane(bool enabled, float x, float y, float z, float w) {
    state_.clipPlaneEnabled = enabled;
    state_.clipPlane[0] = x;
    state_.clipPlane[1] = y;
    state_.clipPlane[2] = z;
    state_.clipPlane[3] = w;
    viewFogDirty_ = true;
}

void UrGLBackend::SetUpVector(const Vec3& up) {
    const float lenSq = up.x * up.x + up.y * up.y + up.z * up.z;
    if (std::isfinite(lenSq) && lenSq > 1e-8f) {
        const float inv = 1.0f / std::sqrt(lenSq);
        state_.upDir = {up.x * inv, up.y * inv, up.z * inv};
    } else {
        state_.upDir = {0.0f, 0.0f, 1.0f};
    }
    viewFogDirty_ = true;
}

void UrGLBackend::SetStencil(const StencilDesc& stencil) {
    state_.stencil = stencil;
}

void UrGLBackend::SetMaterial(const MaterialDesc& material) {
    if (material.modulateLighting2X != state_.material.modulateLighting2X) {
        objectLightDirty_ = true;
    }
    state_.material = material;
    state_.globalColorAfterMaterial = false;
    materialDirty_ = true;
}

void UrGLBackend::BindVertexStreams(const StreamLayout& layout) {
    state_.streams = layout;
    if (state_.streams.streamCount > kMaxVertexStreams)
        state_.streams.streamCount = static_cast<std::uint32_t>(kMaxVertexStreams);
    if (dynVboLegacyPending_) {
        const GLuint activeDynVbo = dynVbo_.empty() ? 0 : dynVbo_[dynVboIndex_];
        for (std::uint32_t s = 0; s < state_.streams.streamCount; ++s) {
            StreamBinding& sb = state_.streams.streams[s];
            if (sb.cacheId == 0 && sb.vbo == activeDynVbo && sb.baseOffset == 0) {
                sb.baseOffset = lastDynVboOffset_;
                dynVboLegacyPending_ = false;
                break;
            }
        }
    }
}

void UrGLBackend::BindIndexBuffer(std::uint64_t cacheId, GLuint handle, std::int32_t indexSize,
                                  std::int32_t baseIndex, std::int32_t byteOffset, bool invalid) {
    if (invalid) handle = 0;
    state_.indexBufferInvalid = invalid;
    state_.indexBufferCacheId = cacheId;
    state_.indexBufferHandle = handle;
    state_.indexSize = (indexSize == 4) ? 4 : 2;
    state_.baseIndex = baseIndex;
    if (byteOffset == 0 && dynIboLegacyPending_ && cacheId == 0 && !dynIbo_.empty() &&
        handle == dynIbo_[dynIboIndex_]) {
        state_.indexBufferByteOffset = lastDynIboOffset_;
        dynIboLegacyPending_ = false;
    } else {
        state_.indexBufferByteOffset = byteOffset;
    }
}

GLuint UrGLBackend::UploadVertexBuffer(std::uint64_t cacheId, std::int32_t revision,
                                       const void* data, std::size_t sizeBytes) {
    if (!ready_ || !cacheId || !data || !sizeBytes) return 0;
    auto& entry = vboCache_[cacheId];
    if (entry.handle && entry.revision == revision && sizeBytes <= entry.size) return entry.handle;
    return FillStaticBuffer(entry, revision, data, sizeBytes) ? entry.handle : 0;
}

bool UrGLBackend::FillStaticBuffer(BufferEntry& entry, std::int32_t revision, const void* data,
                                   std::size_t sizeBytes) {
    // Reading errors can stall a threaded driver, so skip it for same-size updates: animated
    // meshes do those every frame.
    const bool newStorage = !entry.handle || sizeBytes != entry.size;
    if (newStorage) CheckGLErrors("an earlier call");
    if (!entry.handle) gl_.GenBuffers(1, &entry.handle);
    gl_.BindBuffer(GL_ARRAY_BUFFER, entry.handle);
    gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeBytes), data, GL_STATIC_DRAW);
    if (newStorage && CheckGLErrors("a buffer upload")) {
        entry.revision = -1;
        entry.size = 0; // never matches, so the next draw uploads again
        return false;
    }
    entry.revision = revision;
    entry.size = sizeBytes;
    return true;
}

bool UrGLBackend::StateDrawsFrom(GLuint buffer) const {
    const auto uses = [buffer](const RenderState& s) {
        if (s.indexBufferHandle == buffer) return true;
        for (std::uint32_t i = 0; i < s.streams.streamCount; ++i) {
            if (s.streams.streams[i].vbo == buffer) return true;
        }
        return false;
    };
    return uses(state_) || std::any_of(stack_.begin(), stack_.end(), uses);
}

// Allocate the normal working set on the loading frame. An upload before BeginFrame
// can already own a slot. Leave it intact and let larger uploads grow as usual.
void UrGLBackend::PrimeDynamicRing(const std::vector<GLuint>& ring,
                                   std::vector<DynamicSlot>& slots, std::size_t capacity) {
    CheckGLErrors("an earlier call");
    for (std::size_t i = 0; i < ring.size(); ++i) {
        if (slots[i].size || !ring[i]) continue;
        gl_.BindBuffer(GL_ARRAY_BUFFER, ring[i]);
        gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(capacity), nullptr, GL_DYNAMIC_DRAW);
        // A failed slot stays empty. Rotation will check the allocation again on demand.
        if (CheckGLErrors("dynamic buffer warmup")) break;
        slots[i] = {capacity, true};
    }
}

bool UrGLBackend::RotateDynamicRing(std::vector<GLuint>& ring, std::vector<DynamicSlot>& slots,
                                    std::size_t& index, std::size_t& capacity,
                                    std::size_t sizeBytes) {
    // Orphaning drops a buffer's contents, so step over every slot the live or a pushed state
    // still draws from. The current slot is never reused either: an upload the caller has not
    // bound yet may be in it.
    std::size_t next = index;
    for (std::size_t step = 1; step < ring.size(); ++step) {
        const std::size_t candidate = (index + step) % ring.size();
        if (!StateDrawsFrom(ring[candidate])) {
            next = candidate;
            break;
        }
    }
    const std::size_t wanted = std::max(capacity, AlignUp16(sizeBytes));
    const bool added = next == index;
    if (added) next = ring.size();
    const bool newStorage = added || wanted != slots[next].size;
    if (newStorage) CheckGLErrors("an earlier call");
    if (added) {
        slots.emplace_back(); // first: if the other one runs out of memory, a size too many is fine
        ring.push_back(0);
        gl_.GenBuffers(1, &ring[next]);
    }
    gl_.BindBuffer(GL_ARRAY_BUFFER, ring[next]);
    // A primed slot has never been used. Orphan only after it has held real data.
    if (newStorage || !slots[next].unused) {
        gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(wanted), nullptr, GL_DYNAMIC_DRAW);
    }
    if (newStorage && CheckGLErrors("a dynamic buffer upload")) {
        // Stay on the current slot. Whatever slot is picked next gets its storage again.
        slots[next] = {};
        if (added) {
            gl_.DeleteBuffers(1, &ring[next]);
            ring.pop_back();
            slots.pop_back();
        }
        return false;
    }
    slots[next] = {wanted, false};
    index = next;
    capacity = wanted;
    return true;
}

GLuint UrGLBackend::UploadDynamicVertexBuffer(const void* data, std::size_t sizeBytes,
                                              std::int32_t* outByteOffset) {
    if (outByteOffset) *outByteOffset = 0;
    if (!ready_ || dynVbo_.empty() || !data || !sizeBytes || sizeBytes > kMaxDynamicUploadBytes)
        return 0;

    std::size_t offset = AlignUp16(dynVboOffset_);
    if (offset + sizeBytes > dynVboCapacity_) {
        if (!RotateDynamicRing(dynVbo_, dynVboSlots_, dynVboIndex_, dynVboCapacity_,
                               sizeBytes)) {
            return 0;
        }
        offset = 0;
    } else {
        gl_.BindBuffer(GL_ARRAY_BUFFER, dynVbo_[dynVboIndex_]);
    }
    gl_.BufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(offset),
                      static_cast<GLsizeiptr>(sizeBytes), data);
    dynVboOffset_ = offset + sizeBytes;

    const auto offset32 = static_cast<std::int32_t>(offset);
    if (outByteOffset) {
        *outByteOffset = offset32;
        dynVboLegacyPending_ = false;
        lastDynVboOffset_ = 0;
    } else {
        lastDynVboOffset_ = offset32;
        dynVboLegacyPending_ = true;
    }
    return dynVbo_[dynVboIndex_];
}

GLuint UrGLBackend::UploadIndexBuffer(std::uint64_t cacheId, std::int32_t revision,
                                      const void* data, std::size_t sizeBytes,
                                      std::int32_t indexSize) {
    if (!ready_ || !cacheId || !data || !sizeBytes) return 0;
    const std::int32_t idxBytes = (indexSize == 4) ? 4 : 2;
    auto& entry = iboCache_[cacheId];
    if (entry.handle && entry.revision == revision && sizeBytes <= entry.size &&
        entry.indexSize == idxBytes) {
        return entry.handle;
    }
    if (!FillStaticBuffer(entry, revision, data, sizeBytes)) return 0;
    entry.indexSize = idxBytes;
    return entry.handle;
}

GLuint UrGLBackend::UploadDynamicIndexBuffer(const void* data, std::size_t sizeBytes,
                                             std::int32_t /*indexSize*/,
                                             std::int32_t* outByteOffset) {
    if (outByteOffset) *outByteOffset = 0;
    if (!ready_ || dynIbo_.empty() || !data || !sizeBytes || sizeBytes > kMaxDynamicUploadBytes)
        return 0;

    std::size_t offset = AlignUp16(dynIboOffset_);
    if (offset + sizeBytes > dynIboCapacity_) {
        if (!RotateDynamicRing(dynIbo_, dynIboSlots_, dynIboIndex_, dynIboCapacity_,
                               sizeBytes)) {
            return 0;
        }
        offset = 0;
    } else {
        gl_.BindBuffer(GL_ARRAY_BUFFER, dynIbo_[dynIboIndex_]);
    }
    gl_.BufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(offset),
                      static_cast<GLsizeiptr>(sizeBytes), data);
    dynIboOffset_ = offset + sizeBytes;

    const auto offset32 = static_cast<std::int32_t>(offset);
    if (outByteOffset) {
        *outByteOffset = offset32;
        dynIboLegacyPending_ = false;
        lastDynIboOffset_ = 0;
    } else {
        lastDynIboOffset_ = offset32;
        dynIboLegacyPending_ = true;
    }
    return dynIbo_[dynIboIndex_];
}

bool UrGLBackend::UploadDeferred(const TextureEntry& entry) const {
    return !entry.handle && frameCounter_ < entry.retryFrame;
}

// Called after an upload into new storage. A texture the driver had no room for is not kept: its
// uses fall back as if it were missing, and it is tried again a little later.
bool UrGLBackend::RejectFailedTexture(std::uint64_t cacheId, GLuint tex, bool isCubemap,
                                      bool keepPrevious) {
    if (!CheckGLErrors("a texture upload")) return false;
    ForgetTextureHandle(tex);
    gl_.DeleteTextures(1, &tex);
    if (keepPrevious) return true;
    TextureEntry failed{};
    failed.isCubemap = isCubemap;
    failed.retryFrame = frameCounter_ + kUploadRetryFrames;
    texCache_[cacheId] = failed;
    objectLightDirty_ = true;
    materialDirty_ = true;
    return true;
}

UrGLBackend::TextureStagingBuffer* UrGLBackend::IdleTextureStagingBuffer() {
    // Sidecars take slots from the front. Reserve slot zero for their next
    // upload and leave their publication fence untouched until consumed.
    for (auto i = textureStagingBuffers_.size() - 1; i > 0; --i) {
        if (textureStream_.cacheId && textureStream_.lastBuffer == i) continue;
        auto& buffer = textureStagingBuffers_[i];
        if (buffer.mapped && PollTextureStagingBuffer(buffer) == StreamResult::Ready)
            return &buffer;
    }
    return nullptr;
}

GLuint UrGLBackend::UploadTexture2D(const TextureUploadDesc& desc) {
    if (textureStream_.cacheId != 0 && desc.cacheId == textureStream_.cacheId) return 0;
    if (!ready_ || !desc.cacheId || desc.width <= 0 || desc.height <= 0 || desc.numMips <= 0)
        return 0;
    auto it = texCache_.find(desc.cacheId);
    if (it != texCache_.end() && UploadDeferred(it->second)) return 0;
    if (it != texCache_.end() && it->second.handle && it->second.revision == desc.revision &&
        !it->second.isCubemap) {
        return it->second.handle;
    }

    if (desc.rectsUpdated) {
        if (it == texCache_.end()) return 0;
        auto& entry = it->second;
        if (!entry.handle || entry.isCubemap || entry.width != desc.width ||
            entry.height != desc.height || entry.format != desc.format ||
            entry.numMips != desc.numMips) return 0;
        entry.revision = desc.revision;
        return entry.handle;
    }

    const GLTexFormatInfo fmt = MapTexFormat(desc.format, hasS3tc_);
    if (!fmt.supported) {
        Log("UrGLDrv: unsupported 2D texture format %d (cacheId %llu)",
            static_cast<int>(desc.format), static_cast<unsigned long long>(desc.cacheId));
        return 0;
    }

    const int mipCap = std::min(desc.numMips, static_cast<int>(kMaxTexMips));
    if (!desc.mips[0][0].data || !desc.mips[0][0].size) return 0;

    GLuint tex = 0;
    GLuint previous = 0;
    if (it != texCache_.end()) {
        if (it->second.immutable) {
            // TexImage2D cannot redefine immutable storage. Keep the complete
            // texture available until its replacement has uploaded successfully.
            previous = it->second.handle;
        } else if (it->second.isCubemap) {
            ForgetTextureHandle(it->second.handle);
            gl_.DeleteTextures(1, &it->second.handle);
            texCache_.erase(it);
        } else {
            tex = it->second.handle;
        }
    }
    const bool created = (tex == 0);
    // Not for same-size updates: animated textures do those every frame.
    const bool newStorage = created || it->second.width != desc.width ||
                            it->second.height != desc.height || it->second.format != desc.format ||
                            mipCap > it->second.numMips;
    if (newStorage) CheckGLErrors("an earlier call");
    if (created) {
        gl_.GenTextures(1, &tex);
        if (!tex) {
            CheckGLErrors("texture creation");
            return 0;
        }
    }

    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl_.BindTexture(GL_TEXTURE_2D, tex);

    constexpr std::size_t kMaxGLSizei =
        static_cast<std::size_t>(std::numeric_limits<GLsizei>::max());
    // During play a first compressed upload from client memory can drain the
    // render queue. Never wait for space or change a caller's unpack buffer.
    TextureStagingBuffer* staging = nullptr;
    std::size_t stagedBytes = 0;
    if (fmt.compressed && newStorage && usePersistentTextureStaging_ && hasCompletedFrame_ &&
        desc.mips[0][0].size >= 4096 && desc.mips[0][0].size <= kTextureStagingCapacity) {
        GLint unpack = 0;
        gl_.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
        GLint blockSize = 0;
        gl_.GetIntegerv(GL_UNPACK_COMPRESSED_BLOCK_SIZE, &blockSize);
        if (!unpack && !blockSize) staging = IdleTextureStagingBuffer();
    }

    int uploadedMips = 0;
    for (int m = 0; m < mipCap; ++m) {
        const MipData& mip = desc.mips[0][m];
        if (!mip.data || !mip.size) break;
        const int mw = mip.width > 0 ? mip.width : std::max(1, desc.width >> m);
        const int mh = mip.height > 0 ? mip.height : std::max(1, desc.height >> m);
        if (fmt.compressed) {
            std::size_t minBytes = 0;
            if (!MinCompressedMipSize(mw, mh, fmt.blockBytes, &minBytes) ||
                mip.size < minBytes || mip.size > kMaxGLSizei) {
                break;
            }
            const bool stage = staging && mip.size == minBytes &&
                               mip.size <= kTextureStagingCapacity - stagedBytes;
            const void* data = mip.data;
            if (stage) {
                std::memcpy(staging->mapped + stagedBytes, data, mip.size);
                gl_.BindBuffer(GL_PIXEL_UNPACK_BUFFER, staging->handle);
                data = reinterpret_cast<const void*>(stagedBytes);
                stagedBytes += mip.size;
            }
            gl_.CompressedTexImage2D(GL_TEXTURE_2D, m, fmt.internalFormat, mw, mh, 0,
                                     static_cast<GLsizei>(mip.size), data);
            if (stage) gl_.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        } else {
            std::size_t minBytes = 0;
            if (!MinUncompressedMipSize(mw, mh, fmt.bytesPerPixel, &minBytes) ||
                minBytes > kMaxGLSizei || mip.size < minBytes || mip.size > kMaxGLSizei) {
                break;
            }
            gl_.TexImage2D(GL_TEXTURE_2D, m, static_cast<GLint>(fmt.internalFormat), mw, mh, 0,
                           fmt.format, fmt.type, mip.data);
        }
        ++uploadedMips;
    }

    if (uploadedMips == 0) {
        gl_.BindTexture(GL_TEXTURE_2D, 0);
        if (glState_.activeTexUnit < glState_.boundTex2D.size())
            glState_.boundTex2D[glState_.activeTexUnit] = 0;
        if (created) {
            ForgetTextureHandle(tex);
            gl_.DeleteTextures(1, &tex);
        }
        return 0;
    }

    SetTexture2DParameters(gl_, desc, uploadedMips, fmt.swizzleGrayscale);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    if (glState_.activeTexUnit < glState_.boundTex2D.size())
        glState_.boundTex2D[glState_.activeTexUnit] = 0;

    if (newStorage && RejectFailedTexture(desc.cacheId, tex, false, previous != 0)) {
        if (stagedBytes) DeleteTextureStagingBuffer(*staging);
        return 0;
    }
    if (stagedBytes) {
        // Check the texture itself first. A missing fence only costs us the
        // staging slot. GL keeps its storage alive for already queued reads.
        staging->fence = gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (staging->fence) {
            staging->uploadFence = true;
        } else {
            CheckGLErrors("compressed upload fence");
            DeleteTextureStagingBuffer(*staging);
        }
    }

    if (previous) {
        ForgetTextureHandle(previous);
        gl_.DeleteTextures(1, &previous);
    }
    texCache_[desc.cacheId] = TextureEntry{
        tex, desc.revision, desc.width, desc.height, false, desc.uClamp, desc.vClamp,
        desc.format, uploadedMips};
    objectLightDirty_ = true;
    materialDirty_ = true;
    return tex;
}

void UrGLBackend::CancelStream() {
    const GLuint handle = textureStream_.texture.handle;
    textureStream_ = {};
    if (handle) {
        ForgetTextureHandle(handle);
        if (ready_) gl_.DeleteTextures(1, &handle);
    }
}

void UrGLBackend::WarmupTextureStreaming() {
    if (!ready_ || textureStagingWarmupAttempted_) return;
    textureStagingWarmupAttempted_ = true;
    if (!gl_.BufferStorage) return;
    GLint major = 0, minor = 0;
    gl_.GetIntegerv(GL_MAJOR_VERSION, &major);
    gl_.GetIntegerv(GL_MINOR_VERSION, &minor);
    if (!(major > 4 || (major == 4 && minor >= 4)) &&
        !HasGLExtension("GL_ARB_buffer_storage")) return;

    // A standalone caller may have started streaming before warmup. Keep its
    // current staging mode rather than replacing any buffers it has in flight.
    for (const auto& buffer : textureStagingBuffers_) {
        if (buffer.handle) return;
    }

    CheckGLErrors("an earlier call");
    GLint previous = 0;
    gl_.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previous);
    usePersistentTextureStaging_ = true;
    for (auto& buffer : textureStagingBuffers_) {
        if (!InitTextureStagingBuffer(buffer)) {
            usePersistentTextureStaging_ = false;
            break;
        }
    }
    gl_.BindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(previous));
    if (!usePersistentTextureStaging_) {
        for (auto& buffer : textureStagingBuffers_) DeleteTextureStagingBuffer(buffer);
        Log("UrGLDrv: persistent texture staging unavailable, using transient buffers");
    }
}

bool UrGLBackend::InitTextureStagingBuffer(TextureStagingBuffer& buffer) {
    gl_.GenBuffers(1, &buffer.handle);
    if (!buffer.handle) {
        CheckGLErrors("streaming PBO creation");
        return false;
    }
    gl_.BindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer.handle);
    if (!usePersistentTextureStaging_) {
        gl_.BufferData(GL_PIXEL_UNPACK_BUFFER, kTextureStagingCapacity, nullptr, GL_STREAM_DRAW);
        return !CheckGLErrors("streaming PBO allocation");
    }

    constexpr GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    gl_.BufferStorage(GL_PIXEL_UNPACK_BUFFER, kTextureStagingCapacity, nullptr,
                      flags | GL_CLIENT_STORAGE_BIT);
    if (CheckGLErrors("persistent PBO allocation")) return false;
    buffer.mapped = static_cast<std::uint8_t*>(gl_.MapBufferRange(
        GL_PIXEL_UNPACK_BUFFER, 0, kTextureStagingCapacity, flags));
    const bool error = CheckGLErrors("persistent PBO map");
    if (error || !buffer.mapped) return false;
    // Touch backing pages here so our first gameplay copy needn't fault them in.
    std::memset(buffer.mapped, 0, kTextureStagingCapacity);
    return true;
}

void UrGLBackend::DeleteTextureStagingBuffer(TextureStagingBuffer& buffer) {
    if (ready_) {
        if (buffer.fence) gl_.DeleteSync(buffer.fence);
        // GL deletes the mapping with the buffer and retains storage for queued GPU reads.
        if (buffer.handle) gl_.DeleteBuffers(1, &buffer.handle);
    }
    buffer = {};
}

UrGLBackend::StreamResult UrGLBackend::PollTextureStagingBuffer(TextureStagingBuffer& buffer) {
    if (!buffer.fence) return StreamResult::Ready;
    switch (gl_.ClientWaitSync(buffer.fence, GL_SYNC_FLUSH_COMMANDS_BIT, 0)) {
    case GL_ALREADY_SIGNALED:
    case GL_CONDITION_SATISFIED:
        gl_.DeleteSync(buffer.fence);
        buffer.fence = nullptr;
        buffer.uploadFence = false;
        return StreamResult::Ready;
    case GL_TIMEOUT_EXPIRED:
        return StreamResult::Pending;
    default:
        CheckGLErrors("streaming texture fence poll");
        DeleteTextureStagingBuffer(buffer);
        return StreamResult::Failed;
    }
}

UrGLBackend::StreamResult UrGLBackend::StreamTexture2D(const TextureUploadDesc& desc,
                                                        std::size_t byteBudget) {
    if (!ready_) return StreamResult::Failed;
    auto& stream = textureStream_;
    if (stream.cacheId != 0 && stream.cacheId != desc.cacheId) return StreamResult::Failed;

    const auto reject = [this] {
        CancelStream();
        return StreamResult::Failed;
    };
    const GLTexFormatInfo fmt = MapTexFormat(desc.format, hasS3tc_);
    if (!desc.cacheId || !fmt.supported || desc.isCubemap || desc.rectsUpdated ||
        desc.width <= 0 || desc.height <= 0 || desc.numMips <= 0 ||
        desc.numMips > static_cast<int>(kMaxTexMips) || texCache_.contains(desc.cacheId) ||
        ResourceCached(desc.cacheId))
        return reject();

    const auto& texture = stream.texture;
    if (stream.cacheId != 0 &&
        (desc.width != texture.width || desc.height != texture.height ||
         desc.format != texture.format || desc.revision != texture.revision ||
         desc.numMips != texture.numMips || desc.uClamp != texture.uClamp ||
         desc.vClamp != texture.vClamp))
        return reject();

    if (stream.level == desc.numMips) {
        // Publish after the last batch completes. The first sampling draw must
        // not have to wait for an unfinished PBO transfer.
        const auto status = PollTextureStagingBuffer(textureStagingBuffers_[stream.lastBuffer]);
        if (status == StreamResult::Pending) return status;
        if (status == StreamResult::Failed) return reject();
        try {
            if (!texCache_.emplace(stream.cacheId, stream.texture).second) return reject();
        } catch (...) {
            return reject();
        }
        stream = {};
        objectLightDirty_ = true;
        materialDirty_ = true;
        return StreamResult::Ready;
    }

    byteBudget = std::min(byteBudget, kTextureStagingCapacity);
    struct MipLayout {
        int width, height;
        std::size_t rows, rowBytes;
    };
    std::array<MipLayout, kMaxTexMips> layout{};
    const std::size_t rowHeight = fmt.compressed ? 4u : 1u;
    for (int m = 0, w = desc.width, h = desc.height; m < desc.numMips; ++m) {
        const MipData& mip = desc.mips[0][m];
        std::size_t bytes = 0;
        const bool sized = fmt.compressed
            ? MinCompressedMipSize(w, h, fmt.blockBytes, &bytes)
            : MinUncompressedMipSize(w, h, fmt.bytesPerPixel, &bytes);
        if (!sized || !mip.data || (mip.width != 0 && mip.width != w) ||
            (mip.height != 0 && mip.height != h) || mip.size < bytes ||
            (fmt.compressed && mip.size != bytes) ||
            (w == 1 && h == 1 && m + 1 < desc.numMips))
            return reject();
        const auto rows = (static_cast<std::size_t>(h) + rowHeight - 1) / rowHeight;
        layout[static_cast<std::size_t>(m)] = {w, h, rows, bytes / rows};
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }
    if (layout[0].rowBytes > byteBudget) return reject();

    std::size_t bufferIndex = 0;
    for (; bufferIndex < textureStagingBuffers_.size(); ++bufferIndex) {
        auto& slot = textureStagingBuffers_[bufferIndex];
        const bool independent = slot.uploadFence;
        const auto status = PollTextureStagingBuffer(slot);
        if (status == StreamResult::Failed) {
            if (!independent) return reject();
            break; // unrelated upload lost its slot, re-create it below
        }
        if (status == StreamResult::Ready) break;
    }
    if (bufferIndex == textureStagingBuffers_.size()) return StreamResult::Pending;
    auto& buffer = textureStagingBuffers_[bufferIndex];

    struct Chunk {
        const std::uint8_t* data;
        std::size_t bytes;
        int level, width, y, height;
    };
    std::array<Chunk, kMaxTexMips> chunks{};
    std::size_t chunkCount = 0, stagedBytes = 0;
    int nextLevel = stream.level;
    auto nextRow = stream.row;
    while (nextLevel < desc.numMips) {
        const auto& mip = layout[static_cast<std::size_t>(nextLevel)];
        const auto rows = std::min(mip.rows - nextRow, (byteBudget - stagedBytes) / mip.rowBytes);
        if (!rows) break;
        const auto offset = nextRow * mip.rowBytes;
        const auto y = nextRow * rowHeight;
        const auto height = std::min(static_cast<std::size_t>(mip.height) - y, rows * rowHeight);
        const auto* data = static_cast<const std::uint8_t*>(desc.mips[0][nextLevel].data) + offset;
        const auto bytes = rows * mip.rowBytes;
        chunks[chunkCount++] = {data, bytes, nextLevel, mip.width,
                                static_cast<int>(y), static_cast<int>(height)};
        stagedBytes += bytes;
        nextRow += rows;
        if (nextRow == mip.rows) {
            ++nextLevel;
            nextRow = 0;
        }
    }

    CheckGLErrors("an earlier call");
    GLint priorTexture = 0, priorPbo = 0;
    gl_.GetIntegerv(GL_TEXTURE_BINDING_2D, &priorTexture);
    gl_.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &priorPbo);

    // Return with the real bindings restored so draw-time texture and unpack
    // operations see the same state, including failed allocations and maps.
    const auto submit = [&] {
        if (buffer.handle) {
            gl_.BindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer.handle);
        } else if (!InitTextureStagingBuffer(buffer)) {
            // A replacement persistent slot can fail even after successful startup.
            // Retry this batch with transient storage, keeping the other slots intact.
            if (!usePersistentTextureStaging_) return false;
            DeleteTextureStagingBuffer(buffer);
            usePersistentTextureStaging_ = false;
            if (!InitTextureStagingBuffer(buffer)) return false;
        }

        if (!stream.texture.handle) {
            GLuint handle = 0;
            gl_.GenTextures(1, &handle);
            if (!handle) {
                CheckGLErrors("streaming texture creation");
                return false;
            }
            stream.cacheId = desc.cacheId;
            stream.texture = {handle, desc.revision, desc.width, desc.height, false,
                              desc.uClamp, desc.vClamp, desc.format, desc.numMips, true};
            gl_.BindTexture(GL_TEXTURE_2D, handle);
            gl_.TexStorage2D(GL_TEXTURE_2D, desc.numMips, fmt.internalFormat,
                             desc.width, desc.height);
            if (CheckGLErrors("streaming texture allocation")) return false;
            SetTexture2DParameters(gl_, desc, desc.numMips, fmt.swizzleGrayscale);
        } else {
            gl_.BindTexture(GL_TEXTURE_2D, stream.texture.handle);
        }

        auto* mapped = buffer.mapped;
        if (!mapped) {
            mapped = static_cast<std::uint8_t*>(gl_.MapBufferRange(
                GL_PIXEL_UNPACK_BUFFER, 0, static_cast<GLsizeiptr>(stagedBytes),
                GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT));
            if (!mapped) {
                CheckGLErrors("streaming PBO map");
                return false;
            }
        }
        // The slot has no outstanding GPU reads. A coherent mapping makes
        // these writes visible to the texture upload commands issued below.
        for (std::size_t i = 0; i < chunkCount; ++i) {
            std::memcpy(mapped, chunks[i].data, chunks[i].bytes);
            mapped += chunks[i].bytes;
        }
        if (!buffer.mapped && !gl_.UnmapBuffer(GL_PIXEL_UNPACK_BUFFER)) {
            CheckGLErrors("streaming PBO unmap");
            return false;
        }

        struct UnpackParameter {
            GLenum name;
            GLint standard;
            GLint previous;
        };
        UnpackParameter unpack[] = {
            {GL_UNPACK_ALIGNMENT, 1, 0}, {GL_UNPACK_ROW_LENGTH, 0, 0},
            {GL_UNPACK_SKIP_ROWS, 0, 0}, {GL_UNPACK_SKIP_PIXELS, 0, 0},
            {GL_UNPACK_SWAP_BYTES, 0, 0}, {GL_UNPACK_COMPRESSED_BLOCK_WIDTH, 0, 0},
            {GL_UNPACK_COMPRESSED_BLOCK_HEIGHT, 0, 0}, {GL_UNPACK_COMPRESSED_BLOCK_DEPTH, 0, 0},
            {GL_UNPACK_COMPRESSED_BLOCK_SIZE, 0, 0},
        };
        for (auto& param : unpack) {
            gl_.GetIntegerv(param.name, &param.previous);
            if (param.previous != param.standard) gl_.PixelStorei(param.name, param.standard);
        }

        std::size_t offset = 0;
        for (std::size_t i = 0; i < chunkCount; ++i) {
            const auto& chunk = chunks[i];
            const auto* pboOffset = reinterpret_cast<const void*>(offset);
            if (fmt.compressed) {
                gl_.CompressedTexSubImage2D(GL_TEXTURE_2D, chunk.level, 0, chunk.y, chunk.width,
                                           chunk.height, fmt.internalFormat,
                                           static_cast<GLsizei>(chunk.bytes), pboOffset);
            } else {
                gl_.TexSubImage2D(GL_TEXTURE_2D, chunk.level, 0, chunk.y, chunk.width,
                                  chunk.height, fmt.format, fmt.type, pboOffset);
            }
            offset += chunk.bytes;
        }
        buffer.fence = gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        for (const auto& param : unpack) {
            if (param.previous != param.standard) gl_.PixelStorei(param.name, param.previous);
        }
        const bool error = CheckGLErrors("streaming texture upload");
        return buffer.fence && !error;
    };

    const bool submitted = submit();
    gl_.BindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(priorPbo));
    gl_.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(priorTexture));
    if (!submitted) {
        // Even a failed batch can have submitted earlier reads. Deletion
        // defers reclamation of its storage until the queued commands finish.
        DeleteTextureStagingBuffer(buffer);
        return reject();
    }
    stream.level = nextLevel;
    stream.row = nextRow;
    stream.lastBuffer = bufferIndex;
    return StreamResult::Pending;
}

bool UrGLBackend::UpdateTextureRect(std::uint64_t cacheId, std::int32_t x, std::int32_t y,
                                    std::int32_t w, std::int32_t h, const void* pixelData) {
    if (!ready_ || !cacheId || !pixelData || x < 0 || y < 0 || w <= 0 || h <= 0) return false;
    auto it = texCache_.find(cacheId);
    if (it == texCache_.end()) return false;
    const TextureEntry& entry = it->second;
    if (!entry.handle || entry.isCubemap) return false;

    GLenum pixelFormat = 0;
    std::size_t bytesPerPixel = 0;
    switch (entry.format) {
    case TexFormat::RGBA8:
    case TexFormat::RGB8:
        pixelFormat = GL_BGRA;
        bytesPerPixel = 4u;
        break;
    case TexFormat::L8:
        pixelFormat = GL_RED;
        bytesPerPixel = 1u;
        break;
    case TexFormat::RG8:
        pixelFormat = GL_RG;
        bytesPerPixel = 2u;
        break;
    default:
        return false;
    }
    if (x > entry.width || y > entry.height || w > entry.width - x || h > entry.height - y) {
        return false;
    }
    std::size_t subBytes = 0;
    if (!MinUncompressedMipSize(w, h, bytesPerPixel, &subBytes)) {
        return false;
    }

    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl_.BindTexture(GL_TEXTURE_2D, entry.handle);
    gl_.TexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, pixelFormat, GL_UNSIGNED_BYTE, pixelData);
    if (entry.numMips > 1) gl_.GenerateMipmap(GL_TEXTURE_2D);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    if (glState_.activeTexUnit < glState_.boundTex2D.size())
        glState_.boundTex2D[glState_.activeTexUnit] = 0;
    return true;
}

GLuint UrGLBackend::UploadCubemap(const TextureUploadDesc& desc) {
    if (!ready_ || !desc.cacheId || desc.width <= 0 || desc.height <= 0 || desc.numMips <= 0)
        return 0;
    auto it = texCache_.find(desc.cacheId);
    if (it != texCache_.end() && UploadDeferred(it->second)) return 0;
    if (it != texCache_.end() && it->second.handle && it->second.revision == desc.revision &&
        it->second.isCubemap) {
        return it->second.handle;
    }

    const GLTexFormatInfo fmt = MapTexFormat(desc.format, hasS3tc_);
    if (!fmt.supported) {
        Log("UrGLDrv: unsupported cubemap format %d (cacheId %llu)",
            static_cast<int>(desc.format), static_cast<unsigned long long>(desc.cacheId));
        return 0;
    }

    if (desc.width != desc.height) return 0;
    const int mipCap = std::min(desc.numMips, static_cast<int>(kMaxTexMips));
    for (std::size_t f = 0; f < kMaxCubemapFaces; ++f) {
        if (!desc.mips[f][0].data || !desc.mips[f][0].size) return 0;
        for (int m = 0; m < mipCap; ++m) {
            const MipData& mip = desc.mips[f][m];
            if (!mip.data || !mip.size) break;
            const int side = std::max(1, desc.width >> m);
            if ((mip.width && mip.width != side) || (mip.height && mip.height != side)) return 0;
        }
    }

    GLuint tex = 0;
    if (it != texCache_.end()) {
        if (!it->second.isCubemap) {
            ForgetTextureHandle(it->second.handle);
            gl_.DeleteTextures(1, &it->second.handle);
            texCache_.erase(it);
        } else {
            tex = it->second.handle;
        }
    }
    const bool created = (tex == 0);
    // Not for same-size updates: animated textures do those every frame.
    const bool newStorage = created || it->second.width != desc.width ||
                            it->second.height != desc.height || it->second.format != desc.format ||
                            mipCap > it->second.numMips;
    if (newStorage) CheckGLErrors("an earlier call");
    if (created) gl_.GenTextures(1, &tex);

    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl_.BindTexture(GL_TEXTURE_CUBE_MAP, tex);

    constexpr std::size_t kMaxGLSizei =
        static_cast<std::size_t>(std::numeric_limits<GLsizei>::max());
    // The sampler has one mip range for all six faces. Limit it to the shortest
    // complete chain so a turn across a face boundary never reads a missing mip.
    // Do this after choosing storage, even when updating an existing cubemap.
    int minMipsAcrossFaces = mipCap;
    for (std::size_t f = 0; f < kMaxCubemapFaces; ++f) {
        const GLenum target = GL_TEXTURE_CUBE_MAP_POSITIVE_X + static_cast<GLenum>(f);
        int faceMips = 0;
        for (int m = 0; m < mipCap; ++m) {
            const MipData& mip = desc.mips[f][m];
            if (!mip.data || !mip.size) break;
            const int mw = mip.width > 0 ? mip.width : std::max(1, desc.width >> m);
            const int mh = mip.height > 0 ? mip.height : std::max(1, desc.height >> m);
            if (fmt.compressed) {
                std::size_t minBytes = 0;
                if (!MinCompressedMipSize(mw, mh, fmt.blockBytes, &minBytes) ||
                    mip.size < minBytes || mip.size > kMaxGLSizei) {
                    break;
                }
                gl_.CompressedTexImage2D(target, m, fmt.internalFormat, mw, mh, 0,
                                         static_cast<GLsizei>(mip.size), mip.data);
            } else {
                std::size_t minBytes = 0;
                if (!MinUncompressedMipSize(mw, mh, fmt.bytesPerPixel, &minBytes) ||
                    minBytes > kMaxGLSizei || mip.size < minBytes || mip.size > kMaxGLSizei) {
                    break;
                }
                gl_.TexImage2D(target, m, static_cast<GLint>(fmt.internalFormat), mw, mh, 0,
                               fmt.format, fmt.type, mip.data);
            }
            ++faceMips;
        }
        minMipsAcrossFaces = std::min(minMipsAcrossFaces, faceMips);
    }

    if (minMipsAcrossFaces == 0) {
        gl_.BindTexture(GL_TEXTURE_CUBE_MAP, 0);
        if (glState_.activeTexUnit >= kCubeTexUnitBase &&
            glState_.activeTexUnit < kCubeTexUnitBase + kMaxTexStages)
            glState_.boundTexCube[glState_.activeTexUnit - kCubeTexUnitBase] = 0;
        if (created) {
            ForgetTextureHandle(tex);
            gl_.DeleteTextures(1, &tex);
        }
        return 0;
    }

    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_BASE_LEVEL, 0);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAX_LEVEL, minMipsAcrossFaces - 1);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER,
                      minMipsAcrossFaces > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    if (fmt.swizzleGrayscale) {
        const GLint swizzle[4] = {static_cast<GLint>(GL_RED), static_cast<GLint>(GL_RED),
                                  static_cast<GLint>(GL_RED), static_cast<GLint>(GL_ONE)};
        gl_.TexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
    } else {
        const GLint swizzle[4] = {static_cast<GLint>(GL_RED), static_cast<GLint>(GL_GREEN),
                                  static_cast<GLint>(GL_BLUE), static_cast<GLint>(GL_ALPHA)};
        gl_.TexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
    }
    gl_.BindTexture(GL_TEXTURE_CUBE_MAP, 0);
    if (glState_.activeTexUnit >= kCubeTexUnitBase &&
        glState_.activeTexUnit < kCubeTexUnitBase + kMaxTexStages)
        glState_.boundTexCube[glState_.activeTexUnit - kCubeTexUnitBase] = 0;

    if (newStorage && RejectFailedTexture(desc.cacheId, tex, true)) return 0;

    texCache_[desc.cacheId] = TextureEntry{
        tex, desc.revision, desc.width, desc.height, true, TexClamp::Clamp, TexClamp::Clamp,
        desc.format, minMipsAcrossFaces};
    objectLightDirty_ = true;
    materialDirty_ = true;
    return tex;
}

GLuint UrGLBackend::LookupTextureInfo(std::uint64_t cacheId, bool* outIsCubemap,
                                      int* outSamplerIdx, TexFormat* outFormat, bool forSampling) const {
    if (outIsCubemap) *outIsCubemap = false;
    if (outSamplerIdx) *outSamplerIdx = 4;
    if (outFormat) *outFormat = TexFormat::RGBA8;
    if (!cacheId) return 0;
    auto tit = texCache_.find(cacheId);
    if (tit != texCache_.end() && tit->second.handle) {
        if (outIsCubemap) *outIsCubemap = tit->second.isCubemap;
        if (outFormat) *outFormat = tit->second.format;
        if (outSamplerIdx) {
            if (tit->second.isCubemap) {
                *outSamplerIdx = 3; // Clamp/Clamp/Clamp with -0.5 bias & aniso
            } else {
                *outSamplerIdx = TextureSamplerIndex(tit->second.uClamp, tit->second.vClamp);
            }
        }
        return tit->second.handle;
    }
    // Public handle queries may inspect the current target. Draws must never sample it.
    if (rtCache_.empty() || (forSampling && cacheId == state_.renderTargetCacheId))
        return 0;
    auto rit = rtCache_.find(cacheId);
    if (rit != rtCache_.end() && rit->second.colorTex) {
        if (outSamplerIdx) *outSamplerIdx = 4; // Render targets use linear clamp, 0 bias, 1x aniso.
        return rit->second.colorTex;
    }
    return 0;
}

GLuint UrGLBackend::LookupTexture(std::uint64_t cacheId, bool* outIsCubemap) const {
    return LookupTextureInfo(cacheId, outIsCubemap, nullptr, nullptr, /*forSampling=*/false);
}

bool UrGLBackend::IsTextureCached(std::uint64_t cacheId, std::int32_t revision,
                                  bool* outIsCubemap, bool* outUploadDeferred) const {
    if (outIsCubemap) *outIsCubemap = false;
    if (outUploadDeferred) *outUploadDeferred = false;
    if (!cacheId) return false;
    auto it = texCache_.find(cacheId);
    if (it == texCache_.end()) return false;
    const bool deferred = UploadDeferred(it->second);
    if (outUploadDeferred) *outUploadDeferred = deferred;
    if (!deferred && (!it->second.handle || it->second.revision != revision)) {
        return false;
    }
    if (outIsCubemap) *outIsCubemap = it->second.isCubemap;
    return true;
}

bool UrGLBackend::IsBufferCached(std::uint64_t cacheId, std::int32_t revision, bool isIndex,
                                 std::size_t minSize) const {
    if (!cacheId) return false;
    const auto& cache = isIndex ? iboCache_ : vboCache_;
    auto it = cache.find(cacheId);
    return it != cache.end() && it->second.handle && it->second.revision == revision &&
           it->second.size != 0 && minSize <= it->second.size;
}

GLuint UrGLBackend::LookupBuffer(std::uint64_t cacheId, bool isIndex,
                                 std::int32_t* outIndexSize) const {
    if (outIndexSize) *outIndexSize = 2;
    if (!cacheId) return 0;
    const auto& cache = isIndex ? iboCache_ : vboCache_;
    auto it = cache.find(cacheId);
    if (it == cache.end() || !it->second.handle || !it->second.size) return 0;
    if (outIndexSize) *outIndexSize = it->second.indexSize;
    return it->second.handle;
}

bool UrGLBackend::EnsureRenderTarget(std::uint64_t cacheId, std::int32_t width,
                                     std::int32_t height) {
    if (!ready_ || !cacheId || width <= 0 || height <= 0) return false;
    auto& rt = rtCache_[cacheId];
    if (rt.fbo && rt.width == width && rt.height == height) return true;
    DestroyRenderTarget(rt);

    gl_.GenTextures(1, &rt.colorTex);
    gl_.BindTexture(GL_TEXTURE_2D, rt.colorTex);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                   nullptr);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    if (glState_.activeTexUnit < glState_.boundTex2D.size())
        glState_.boundTex2D[glState_.activeTexUnit] = 0;

    gl_.GenRenderbuffers(1, &rt.depthStencilRbo);
    gl_.BindRenderbuffer(GL_RENDERBUFFER, rt.depthStencilRbo);
    gl_.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
    gl_.BindRenderbuffer(GL_RENDERBUFFER, 0);

    gl_.GenFramebuffers(1, &rt.fbo);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
    glState_.fboValid = false;
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt.colorTex, 0);
    gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                rt.depthStencilRbo);
    const bool complete = gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

    if (!complete) {
        Log("UrGLDrv: render target FBO incomplete (%dx%d, cacheId %llu)", width, height,
            static_cast<unsigned long long>(cacheId));
        DestroyRenderTarget(rt);
        rtCache_.erase(cacheId);
        if (state_.renderTargetCacheId == cacheId) state_.renderTargetCacheId = 0;
        for (RenderState& rs : stack_) {
            if (rs.renderTargetCacheId == cacheId) rs.renderTargetCacheId = 0;
        }
        ApplyActiveFramebuffer();
        return false;
    }
    rt.width = width;
    rt.height = height;

    // New storage is undefined: clear it once.
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.DepthMask(GL_TRUE);
    gl_.StencilMask(~0u);
    gl_.ClearDepthf(1.0f);
    gl_.ClearStencil(0);
    gl_.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    gl_.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    gl_.Enable(GL_SCISSOR_TEST);
    glState_.valid = false;
    glState_.stencil.writeMask = ~0u;
    ApplyActiveFramebuffer(); // back to the previously active target
    return true;
}

void UrGLBackend::UnbindRenderTargetTexture() {
    if (!ready_ || !state_.offscreenTarget || rtCache_.empty()) return;
    const auto it = rtCache_.find(state_.renderTargetCacheId);
    if (it == rtCache_.end() || !it->second.colorTex) return;
    for (GLuint unit = 0; unit < kTexUnitCount; ++unit) {
        if (glState_.boundTex2D[unit] != it->second.colorTex) continue;
        gl_.ActiveTexture(GL_TEXTURE0 + unit);
        glState_.activeTexUnit = unit;
        gl_.BindTexture(GL_TEXTURE_2D, whiteTex2D_);
        glState_.boundTex2D[unit] = whiteTex2D_;
    }
}

bool UrGLBackend::SetRenderTarget(std::uint64_t cacheId, std::int32_t width, std::int32_t height) {
    viewFogDirty_ = true;
    materialDirty_ = true;
    softDepthValid_ = false;
    if (!cacheId) {
        if (state_.offscreenTarget) state_.viewport = state_.mainViewport;
        state_.offscreenTarget = false;
        state_.renderTargetCacheId = 0;
        ApplyActiveFramebuffer();
        ApplyViewport();
        return true;
    }
    if (!state_.offscreenTarget) state_.mainViewport = state_.viewport;
    if (!EnsureRenderTarget(cacheId, width, height)) {
        state_.offscreenTarget = true;
        state_.renderTargetCacheId = 0;
        return false;
    }
    state_.offscreenTarget = true;
    state_.renderTargetCacheId = cacheId;
    UnbindRenderTargetTexture();
    state_.viewport = Rect{0, 0, width, height};
    ApplyActiveFramebuffer();
    ApplyViewport();
    return true;
}

void UrGLBackend::ResolveRenderTarget(std::uint64_t /*cacheId*/) {
    // Non-MSAA render targets are backed directly by colorTex, already sampleable.
}

void UrGLBackend::FlushResource(std::uint64_t cacheId) {
    if (!cacheId) return;
    if (textureStream_.cacheId == cacheId) CancelStream();
    if (auto it = vboCache_.find(cacheId); it != vboCache_.end()) {
        glState_.layout.streamCount = 0;
        if (ready_ && it->second.handle) gl_.DeleteBuffers(1, &it->second.handle);
        vboCache_.erase(it);
    }
    if (auto it = iboCache_.find(cacheId); it != iboCache_.end()) {
        if (it->second.handle && glState_.boundElementArray == it->second.handle) {
            glState_.boundElementArray = 0;
            glState_.elementArrayValid = false;
        }
        glState_.layout.streamCount = 0;
        if (ready_ && it->second.handle) gl_.DeleteBuffers(1, &it->second.handle);
        iboCache_.erase(it);
    }
    if (auto it = texCache_.find(cacheId); it != texCache_.end()) {
        const GLuint h = it->second.handle;
        ForgetTextureHandle(h);
        if (ready_ && h) gl_.DeleteTextures(1, &it->second.handle);
        texCache_.erase(it);
        objectLightDirty_ = true;
        materialDirty_ = true;
    }
    if (auto it = rtCache_.empty() ? rtCache_.end() : rtCache_.find(cacheId);
        it != rtCache_.end()) {
        DestroyRenderTarget(it->second);
        rtCache_.erase(it);
        objectLightDirty_ = true;
        materialDirty_ = true;
    }
    const auto clearHandles = [cacheId](RenderState& rs) {
        if (rs.indexBufferCacheId == cacheId) {
            if (rs.indexBufferHandle != 0) rs.indexBufferInvalid = true;
            rs.indexBufferCacheId = 0;
            rs.indexBufferHandle = 0;
            rs.indexBufferByteOffset = 0;
        }
        if (rs.renderTargetCacheId == cacheId) {
            rs.renderTargetCacheId = 0;
        }
        for (std::uint32_t s = 0; s < rs.streams.streamCount && s < kMaxVertexStreams; ++s) {
            if (rs.streams.streams[s].cacheId == cacheId) {
                rs.streams.streams[s].cacheId = 0;
                rs.streams.streams[s].vbo = 0;
            }
        }
    };
    clearHandles(state_);
    for (RenderState& rs : stack_) clearHandles(rs);
}

bool UrGLBackend::ResourceCached(std::uint64_t cacheId) const {
    if (!cacheId) return false;
    if (LookupBuffer(cacheId, false) || LookupBuffer(cacheId, true)) return true;
    const auto it = texCache_.find(cacheId);
    if (it != texCache_.end() && (it->second.handle || UploadDeferred(it->second))) return true;
    return !rtCache_.empty() && rtCache_.contains(cacheId);
}

void UrGLBackend::FlushAllResources() {
    CancelStream();
    // Keep the staging buffers and fences across map travel and other cache flushes.
    // Drop the previous map's upload limits. Keep existing storage and offsets
    // until rotation can safely replace each slot, including pending uploads.
    dynVboCapacity_ = std::min(dynVboCapacity_, kDynVboInitialCapacity);
    dynIboCapacity_ = std::min(dynIboCapacity_, kDynIboInitialCapacity);
    trimDynamicRings_ = dynVbo_.size() > kRingSlots || dynIbo_.size() > kRingSlots;
    glState_.layout.streamCount = 0;
    if (ready_) {
        for (auto& [id, buf] : vboCache_) {
            (void)id;
            if (buf.handle) gl_.DeleteBuffers(1, &buf.handle);
        }
        for (auto& [id, buf] : iboCache_) {
            (void)id;
            if (buf.handle) gl_.DeleteBuffers(1, &buf.handle);
        }
        for (auto& [id, tex] : texCache_) {
            (void)id;
            if (tex.handle) gl_.DeleteTextures(1, &tex.handle);
        }
        for (auto& [id, rt] : rtCache_) {
            (void)id;
            DestroyRenderTarget(rt);
        }
    }
    vboCache_.clear();
    iboCache_.clear();
    texCache_.clear();
    rtCache_.clear();
    glState_.boundTex2D.fill(0);
    glState_.boundTexCube.fill(0);
    glState_.boundElementArray = 0;
    glState_.elementArrayValid = false;
    objectLightDirty_ = true;
    materialDirty_ = true;
    const auto clearAllHandles = [](RenderState& rs) {
        if (rs.indexBufferHandle != 0) rs.indexBufferInvalid = true;
        rs.indexBufferCacheId = 0;
        rs.indexBufferHandle = 0;
        rs.indexBufferByteOffset = 0;
        rs.renderTargetCacheId = 0;
        rs.streams = StreamLayout{};
    };
    clearAllHandles(state_);
    for (RenderState& rs : stack_) clearAllHandles(rs);
}

void UrGLBackend::BindElementArray(GLuint ibo) {
    if (!glState_.elementArrayValid || glState_.boundElementArray != ibo) {
        gl_.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        glState_.boundElementArray = ibo;
        glState_.elementArrayValid = true;
    }
}

void UrGLBackend::ApplyRenderState(bool writeGbuf) {
    const MaterialDesc& mat = state_.material;
    const bool valid = glState_.valid;

    // Culling (matches OpenGLDrv.so: default GL_CCW front face; CM_CW culls BACK, CM_CCW culls FRONT).
    const bool cullEnabled = !(mat.twoSided || state_.cullMode == static_cast<int>(CullMode::None));
    if (!valid || glState_.cullEnabled != cullEnabled) {
        if (cullEnabled) {
            gl_.Enable(GL_CULL_FACE);
            gl_.FrontFace(GL_CCW);
        } else {
            gl_.Disable(GL_CULL_FACE);
        }
        glState_.cullEnabled = cullEnabled;
    }
    if (cullEnabled) {
        GLenum cullFace =
            state_.cullMode == static_cast<int>(CullMode::CCW) ? GL_FRONT : GL_BACK;
        if (state_.offscreenTarget) {
            cullFace = (cullFace == GL_FRONT) ? GL_BACK : GL_FRONT;
        }
        if (!valid || glState_.cullFace != cullFace) {
            gl_.CullFace(cullFace);
            glState_.cullFace = cullFace;
        }
    }

    // Wireframe.
    if (!valid || glState_.wireframe != mat.wireframe) {
        gl_.PolygonMode(GL_FRONT_AND_BACK, mat.wireframe ? GL_LINE : GL_FILL);
        glState_.wireframe = mat.wireframe;
    }

    // Depth: keep GL_DEPTH_TEST enabled with GL_ALWAYS when zTest=false && zWrite=true so depth writes occur.
    const bool depthTestEnabled = mat.zTest || mat.zWrite;
    const GLenum depthFunc = mat.zTest ? GL_LEQUAL : GL_ALWAYS;
    if (!valid || glState_.depthTestEnabled != depthTestEnabled) {
        if (depthTestEnabled) gl_.Enable(GL_DEPTH_TEST);
        else gl_.Disable(GL_DEPTH_TEST);
        glState_.depthTestEnabled = depthTestEnabled;
    }
    if (depthTestEnabled && (!valid || glState_.depthFunc != depthFunc)) {
        gl_.DepthFunc(depthFunc);
        glState_.depthFunc = depthFunc;
    }
    if (!valid || glState_.depthMask != mat.zWrite) {
        gl_.DepthMask(mat.zWrite ? GL_TRUE : GL_FALSE);
        glState_.depthMask = mat.zWrite;
    }
    if (mat.zWrite && !state_.offscreenTarget && !uiPhase_) {
        softDepthValid_ = false;
    }

    // ZBias polygon offset.
    const bool polyOffsetEnabled = (state_.zBias != 0);
    if (!valid || glState_.polyOffsetEnabled != polyOffsetEnabled) {
        if (polyOffsetEnabled) {
            gl_.Enable(GL_POLYGON_OFFSET_FILL);
            gl_.Enable(GL_POLYGON_OFFSET_LINE); // wireframe
        } else {
            gl_.Disable(GL_POLYGON_OFFSET_FILL);
            gl_.Disable(GL_POLYGON_OFFSET_LINE);
        }
        glState_.polyOffsetEnabled = polyOffsetEnabled;
    }
    if (polyOffsetEnabled && (!valid || glState_.zBias != state_.zBias)) {
        gl_.PolygonOffset(-1.0f, -static_cast<GLfloat>(state_.zBias));
        glState_.zBias = state_.zBias;
    }

    const bool alphaToCoverage = UseAlphaToCoverage(mat);
    if (!valid || glState_.alphaToCoverage != alphaToCoverage) {
        if (alphaToCoverage) gl_.Enable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        else gl_.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glState_.alphaToCoverage = alphaToCoverage;
    }

    // Blending & color mask (plus MRT attachment 1 gbuf mask when SSR is active).
    const bool colorMask = (mat.blendMode != BlendMode::Invisible);
    if (colorMask && !state_.offscreenTarget && (!uiPhase_ || !ui_.fbo)) {
        sceneColorResolved_ = false;
    }
    bool colorMaskChanged = false;
    if (!valid || glState_.colorMask != colorMask) {
        const GLboolean m = colorMask ? GL_TRUE : GL_FALSE;
        gl_.ColorMask(m, m, m, m);
        glState_.colorMask = colorMask;
        glState_.colorMask1 = colorMask;
        colorMaskChanged = true;
    }
    if (scene_.active.ssr && gl_.ColorMaski) {
        const bool gbufMask = !state_.offscreenTarget && !uiPhase_ && writeGbuf;
        if (!valid || colorMaskChanged || glState_.colorMask1 != gbufMask) {
            const GLboolean gm = gbufMask ? GL_TRUE : GL_FALSE;
            gl_.ColorMaski(1, gm, gm, gm, gm);
            glState_.colorMask1 = gbufMask;
        }
    }
    const bool blendEnabled =
        (mat.blendMode != BlendMode::Invisible && mat.blendMode != BlendMode::Overwrite);
    // Attachment 1 never blends. Keep that true for HUD and offscreen targets as well: AMD builds
    // a separate program variant once blending has been enabled for all attachments together.
    const bool splitBlend = scene_.active.ssr && gl_.Enablei && gl_.Disablei;
    if (!valid || glState_.blendEnabled != blendEnabled ||
        (blendEnabled && splitBlend && !glState_.blend1Disabled)) {
        if (blendEnabled) {
            if (splitBlend) {
                if (!valid) gl_.Disable(GL_BLEND); // a post pass may have enabled both
                gl_.Enablei(GL_BLEND, 0);
                gl_.Disablei(GL_BLEND, 1);
                glState_.blend1Disabled = true;
            } else {
                gl_.Enable(GL_BLEND);
                glState_.blend1Disabled = false;
            }
            gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        } else {
            gl_.Disable(GL_BLEND);
            glState_.blend1Disabled = false;
        }
        glState_.blendEnabled = blendEnabled;
    }
    const bool hdrScene = DrawsHdrScene();
    if (blendEnabled &&
        (!valid || !glState_.blendFuncValid || glState_.blendMode != mat.blendMode ||
         glState_.blendHdrScene != hdrScene)) {
        gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        switch (mat.blendMode) {
        case BlendMode::Modulate:
            gl_.BlendFuncSeparate(GL_DST_COLOR, GL_SRC_COLOR, GL_DST_ALPHA, GL_SRC_ALPHA);
            break;
        case BlendMode::AlphaBlend:
            gl_.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                  GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::AlphaModulate:
            // Verified against OpenGLDrv.so FB_AlphaModulate / PTDS_AlphaModulate (0x1ed10).
            gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                  GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Translucent:
            if (hdrScene) {
                // Screen blend (ONE, ONE_MINUS_SRC_COLOR) darkens HDR dst > 1.0; use additive in HDR.
                gl_.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            } else {
                // Screen blend: UT99 PF_Translucent, UT2004 FB_Translucent / PTDS_Brighten / OB_Brighten.
                gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            }
            break;
        case BlendMode::Darken:
            gl_.BlendFuncSeparate(GL_ZERO, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);
            break;
        case BlendMode::Brighten:
            // Verified against OpenGLDrv.so FB_Brighten (0x1eab0).
            gl_.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
            break;
        case BlendMode::Premultiplied:
            gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Additive:
            // Verified against OpenGLDrv.so PTDS_Translucent / OB_Translucent (0x1ec90).
            gl_.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
            break;
        case BlendMode::Overwrite:
        case BlendMode::Invisible:
            break;
        }
        glState_.blendMode = mat.blendMode;
        glState_.blendHdrScene = hdrScene;
        glState_.blendFuncValid = true;
    }

    // Stencil.
    const StencilDesc& st = state_.stencil;
    const bool stencilActive =
        (st.compareFunc != 8) || (st.failOp != 1) || (st.zFailOp != 1) || (st.passOp != 1);
    if (stencilActive) {
        const bool needEnable = !valid || !glState_.stencilEnabled;
        if (needEnable) {
            gl_.Enable(GL_STENCIL_TEST);
            glState_.stencilEnabled = true;
        }
        if (needEnable || st.compareFunc != glState_.stencil.compareFunc ||
            st.ref != glState_.stencil.ref || st.mask != glState_.stencil.mask) {
            gl_.StencilFuncSeparate(GL_FRONT_AND_BACK, MapCompareFunc(st.compareFunc),
                                    static_cast<GLint>(st.ref), st.mask);
            glState_.stencil.compareFunc = st.compareFunc;
            glState_.stencil.ref = st.ref;
            glState_.stencil.mask = st.mask;
        }
        if (needEnable || st.failOp != glState_.stencil.failOp ||
            st.zFailOp != glState_.stencil.zFailOp || st.passOp != glState_.stencil.passOp) {
            gl_.StencilOpSeparate(GL_FRONT_AND_BACK, MapStencilOp(st.failOp),
                                  MapStencilOp(st.zFailOp), MapStencilOp(st.passOp));
            glState_.stencil.failOp = st.failOp;
            glState_.stencil.zFailOp = st.zFailOp;
            glState_.stencil.passOp = st.passOp;
        }
        if (needEnable || st.writeMask != glState_.stencil.writeMask) {
            gl_.StencilMask(st.writeMask);
            glState_.stencil.writeMask = st.writeMask;
        }
    } else if (!valid || glState_.stencilEnabled) {
        gl_.Disable(GL_STENCIL_TEST);
        glState_.stencilEnabled = false;
    }

    if (state_.clipPlaneEnabled) {
        if (!valid || !glState_.clipPlaneEnabled) {
            gl_.Enable(GL_CLIP_DISTANCE0);
            glState_.clipPlaneEnabled = true;
        }
    } else if (!valid || glState_.clipPlaneEnabled) {
        gl_.Disable(GL_CLIP_DISTANCE0);
        glState_.clipPlaneEnabled = false;
    }

    glState_.valid = true;
}

bool UrGLBackend::HasValidVertexLayout(const StreamLayout& layout) const {
    if (!vao_ || layout.streamCount == 0) return false;
    const std::uint32_t streamCount =
        std::min(layout.streamCount, static_cast<std::uint32_t>(kMaxVertexStreams));
    for (std::uint32_t s = 0; s < streamCount; ++s) {
        const StreamBinding& sb = layout.streams[s];
        if (!sb.vbo || sb.stride <= 0 || sb.baseOffset < 0 || sb.attribCount == 0) continue;
        const std::uint32_t attribCount =
            std::min(sb.attribCount, static_cast<std::uint32_t>(kMaxVertexAttribs));
        for (std::uint32_t a = 0; a < attribCount; ++a) {
            const VertexAttribDesc& attr = sb.attribs[a];
            if (attr.func >= kMaxVertexAttribs) continue;
            switch (static_cast<VertexAttribType>(attr.type)) {
            case VertexAttribType::Float1:
            case VertexAttribType::Float2:
            case VertexAttribType::Float3:
            case VertexAttribType::Float4:
            case VertexAttribType::Color:
            case VertexAttribType::ColorRGBA:
                return true;
            default:
                continue;
            }
        }
    }
    return false;
}

bool UrGLBackend::BindVertexLayout(const StreamLayout& layout, bool* outHasColor,
                                   bool* outHasUV1, bool* outHasUV0Z) {
    if (outHasColor) *outHasColor = false;
    if (outHasUV1) *outHasUV1 = false;
    if (outHasUV0Z) *outHasUV0Z = false;
    if (!vao_ || layout.streamCount == 0) return false;

    if (!glState_.vaoBound) {
        gl_.BindVertexArray(vao_);
        glState_.vaoBound = true;
    }

    bool anyBound = false;
    std::uint32_t newMask = 0;
    GLuint lastVbo = 0;
    const std::uint32_t streamCount =
        std::min(layout.streamCount, static_cast<std::uint32_t>(kMaxVertexStreams));
    auto& cached = glState_.layout;
    const std::size_t bytes = streamCount * sizeof(StreamBinding);
    if (cached.streamCount == streamCount &&
        std::memcmp(cached.streams, layout.streams, bytes) == 0) {
        if (outHasColor) *outHasColor = glState_.hasColor;
        if (outHasUV1) *outHasUV1 = glState_.hasUV1;
        if (outHasUV0Z) *outHasUV0Z = glState_.hasUV0Z;
        return true;
    }
    // Invalidate before touching the VAO. If a stream fails validation partway
    // through the bind, the old layout no longer describes those attribute slots.
    cached.streamCount = 0;
    glState_.hasUV0Z = false;
    for (std::uint32_t s = 0; s < streamCount; ++s) {
        const StreamBinding& sb = layout.streams[s];
        if (!sb.vbo || sb.stride <= 0 || sb.baseOffset < 0 || sb.attribCount == 0) continue;
        if (sb.vbo != lastVbo) {
            gl_.BindBuffer(GL_ARRAY_BUFFER, sb.vbo);
            lastVbo = sb.vbo;
        }
        const std::uint32_t attribCount =
            std::min(sb.attribCount, static_cast<std::uint32_t>(kMaxVertexAttribs));
        for (std::uint32_t a = 0; a < attribCount; ++a) {
            const VertexAttribDesc& attr = sb.attribs[a];
            if (attr.func >= kMaxVertexAttribs) continue;
            const auto ptr = reinterpret_cast<const void*>(
                static_cast<std::uintptr_t>(sb.baseOffset) +
                static_cast<std::uintptr_t>(attr.offset));
            const auto loc = static_cast<GLuint>(attr.func);
            switch (static_cast<VertexAttribType>(attr.type)) {
            case VertexAttribType::Float1:
                gl_.VertexAttribPointer(loc, 1, GL_FLOAT, GL_FALSE, sb.stride, ptr);
                break;
            case VertexAttribType::Float2:
                gl_.VertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, sb.stride, ptr);
                break;
            case VertexAttribType::Float3:
                gl_.VertexAttribPointer(loc, 3, GL_FLOAT, GL_FALSE, sb.stride, ptr);
                break;
            case VertexAttribType::Float4:
                gl_.VertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, sb.stride, ptr);
                break;
            case VertexAttribType::Color:
                gl_.VertexAttribPointer(loc, static_cast<GLint>(GL_BGRA), GL_UNSIGNED_BYTE,
                                        GL_TRUE, sb.stride, ptr);
                break;
            case VertexAttribType::ColorRGBA:
                gl_.VertexAttribPointer(loc, 4, GL_UNSIGNED_BYTE, GL_TRUE, sb.stride, ptr);
                break;
            default:
                continue;
            }
            const std::uint32_t bit = 1u << loc;
            if (!(glState_.enabledAttribsMask & bit)) {
                gl_.EnableVertexAttribArray(loc);
            }
            newMask |= bit;
            anyBound = true;
            if (attr.func == static_cast<std::uint8_t>(VertexAttribFunc::TexCoord0)) {
                const auto atype = static_cast<VertexAttribType>(attr.type);
                if (atype == VertexAttribType::Float3 || atype == VertexAttribType::Float4) {
                    glState_.hasUV0Z = true;
                }
            }
        }
    }
    if (!anyBound) return false;

    // An enabled attribute can keep reading the previous VBO even when the new
    // layout omits that semantic. Disable every slot that the new layout dropped.
    std::uint32_t toDisable = glState_.enabledAttribsMask & ~newMask;
    for (GLuint loc = 0; toDisable != 0 && loc < static_cast<GLuint>(kMaxVertexAttribs); ++loc) {
        const std::uint32_t bit = 1u << loc;
        if (toDisable & bit) {
            gl_.DisableVertexAttribArray(loc);
            toDisable &= ~bit;
        }
    }
    glState_.enabledAttribsMask = newMask;
    glState_.hasColor = (newMask & (1u << static_cast<unsigned>(VertexAttribFunc::Diffuse))) != 0;
    glState_.hasUV1 = (newMask & (1u << static_cast<unsigned>(VertexAttribFunc::TexCoord1))) != 0;
    if (outHasColor) *outHasColor = glState_.hasColor;
    if (outHasUV1) *outHasUV1 = glState_.hasUV1;
    if (outHasUV0Z) *outHasUV0Z = glState_.hasUV0Z;
    cached.streamCount = streamCount;
    std::memcpy(cached.streams, layout.streams, bytes);
    return true;
}

bool UrGLBackend::BindTexturesAndUniforms(bool hasColor, bool hasUV1, bool hasUV0Z) {
    const MaterialDesc& mat = state_.material;

    const auto setActiveUnit = [this](std::uint32_t unit) {
        if (glState_.activeTexUnit != unit) {
            gl_.ActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
            glState_.activeTexUnit = unit;
        }
    };

    // Resolve and bind active material stages only; unbound units keep frame-start fallbacks.
    std::int32_t resolvedValid[kMaxTexStages]{};
    std::int32_t resolvedIsCube[kMaxTexStages]{};
    std::uint32_t readable = 0;
    for (std::size_t i = 0; i < kMaxTexStages; ++i) {
        const TexStageDesc& stage = mat.stages[i];
        bool foundIsCube = false;
        int samplerIdx = 4;
        const GLuint tex = (stage.isValid && stage.texCacheId)
            ? LookupTextureInfo(stage.texCacheId, &foundIsCube, &samplerIdx)
            : 0;
        const bool valid = (tex != 0);
        const bool isCube = valid ? foundIsCube : stage.isCubemap;
        resolvedValid[i] = valid ? 1 : 0;
        resolvedIsCube[i] = isCube ? 1 : 0;
        if (valid || stage.hasConstColor) readable |= 1u << i;

        if (!valid) continue;

        if (!isCube && stage.samplerOverride < 4) samplerIdx = stage.samplerOverride;
        const int clampedIdx = std::clamp(samplerIdx, 0, 4);
        const bool nearest = mat.noSmooth && (i == 0);
        const std::size_t finalSamplerIdx =
            nearest ? static_cast<std::size_t>(clampedIdx < 4 ? 5 + clampedIdx : 9)
                    : static_cast<std::size_t>(clampedIdx);
        const GLuint sampler = samplers_[finalSamplerIdx];
        if (isCube) {
            const std::uint32_t unit = kCubeTexUnitBase + static_cast<std::uint32_t>(i);
            if (glState_.boundTexCube[i] != tex) {
                setActiveUnit(unit);
                gl_.BindTexture(GL_TEXTURE_CUBE_MAP, tex);
                glState_.boundTexCube[i] = tex;
            }
            if (glState_.boundSampler[unit] != sampler) {
                gl_.BindSampler(unit, sampler);
                glState_.boundSampler[unit] = sampler;
            }
        } else {
            const std::uint32_t unit = static_cast<std::uint32_t>(i);
            if (glState_.boundTex2D[i] != tex) {
                setActiveUnit(unit);
                gl_.BindTexture(GL_TEXTURE_2D, tex);
                glState_.boundTex2D[i] = tex;
            }
            if (glState_.boundSampler[unit] != sampler) {
                gl_.BindSampler(unit, sampler);
                glState_.boundSampler[unit] = sampler;
            }
        }
    }

    // Detail and normal map (2D only); a missing texture leaves the feature switched off.
    const auto bindExtra = [this, &setActiveUnit](bool wanted, std::uint64_t cacheId,
                                                  std::uint32_t unit,
                                                  TexFormat* outFormat = nullptr,
                                                  std::uint8_t samplerOverride = kUseTextureSampler)
                                                  -> std::int32_t {
        if (!wanted || !cacheId) return 0;
        bool isCube = false;
        int samplerIdx = 4;
        const GLuint tex = LookupTextureInfo(cacheId, &isCube, &samplerIdx, outFormat);
        if (!tex || isCube) return 0;
        if (samplerOverride < 4) samplerIdx = samplerOverride;
        if (glState_.boundTex2D[unit] != tex) {
            setActiveUnit(unit);
            gl_.BindTexture(GL_TEXTURE_2D, tex);
            glState_.boundTex2D[unit] = tex;
        }
        const GLuint sampler = samplers_[static_cast<std::size_t>(std::clamp(samplerIdx, 0, 4))];
        if (glState_.boundSampler[unit] != sampler) {
            gl_.BindSampler(unit, sampler);
            glState_.boundSampler[unit] = sampler;
        }
        return 1;
    };
    const std::int32_t hasDetail = bindExtra(mat.hasDetail, mat.detailCacheId, kDetailTexUnit)
        ? std::clamp(mat.detailOctaves, 1, 3) : 0;
    TexFormat normalFmt = TexFormat::RGBA8;
    std::int32_t hasNormalMap =
        bindExtra(mat.hasNormalMap, mat.normalMapCacheId, kNormalMapTexUnit, &normalFmt,
                  mat.normalSamplerOverride);
    if (hasNormalMap && (normalFmt == TexFormat::BC5 || normalFmt == TexFormat::RG8)) {
        hasNormalMap = 2; // 2-channel RG normal map: reconstruct Z in shader
    }
    std::int32_t pbrBits = 0;
    if (mat.hasPbrOrm || HasCharacterLayers(mat)) {
        pbrBits = 8;
        if (mat.hasPbrOrm && bindExtra(true, mat.pbrOrmCacheId, kPbrOrmTexUnit, nullptr,
                                       mat.ormSamplerOverride)) {
            pbrBits |= mat.ormChannels & 7;
            if ((mat.ormChannels & 8) && !mat.skinMaskInOrmAlpha) pbrBits |= 16;
        }
    }

    const std::int32_t effMode = state_.lightingOnly
        ? static_cast<std::int32_t>(MaterialMode::LightingOnly)
        : static_cast<std::int32_t>(mat.mode);
    const bool hasRm = ((pbrBits & 6) != 0) || mat.hasPbrRm || mat.eyeProfile ||
                       mat.hairProfile || mat.sheen > 0.0f || mat.clearcoat > 0.0f;
    const bool ssrScene = scene_.active.ssr && !state_.offscreenTarget && !uiPhase_;
    const bool wantPbr = (hasNormalMap || pbrBits) &&
                         (effMode <= 2 || effMode == static_cast<std::int32_t>(MaterialMode::Terrain));
    const bool isGlossyPbr =
        wantPbr && mat.blendMode == BlendMode::Overwrite && mat.zWrite && hasRm;
    const bool needGbufWrite =
        ssrScene && (isGlossyPbr || (gbufDirty_ && mat.zWrite) || !gl_.ColorMaski);
    const bool usePbrSsr = wantPbr && needGbufWrite && EnsurePbrSsrShader();
    const bool usePbr = usePbrSsr || (wantPbr && EnsurePbrShader());
    const bool writeGbuf =
        usePbr ? usePbrSsr : (needGbufWrite && StockSsrShaderHandle() != 0);
    const bool useSoft = IsSoftParticleEligible(usePbr);
    const bool mixing = NeedsMixing(mat) && !state_.lightingOnly;
    GLuint targetProg = (writeGbuf && StockSsrShaderHandle() != 0) ? StockSsrShaderHandle(mixing)
                                                                   : ShaderHandle(mixing);
    if (usePbr) {
        targetProg = usePbrSsr ? PbrSsrShaderHandle(mixing) : PbrShaderHandle(mixing);
        if (ssrScene && isGlossyPbr && usePbrSsr) {
            gbufDirty_ = true;
            if (segmentHasPerspective_) segmentHasSsrCandidate_ = true;
        }
    } else if (useSoft) {
        targetProg = SoftShaderHandle(mixing);
        if (glState_.boundTex2D[kSoftDepthTexUnit] != depthResolve_.tex) {
            setActiveUnit(kSoftDepthTexUnit);
            gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
            glState_.boundTex2D[kSoftDepthTexUnit] = depthResolve_.tex;
        }
        if (glState_.boundSampler[kSoftDepthTexUnit] != 0) {
            gl_.BindSampler(kSoftDepthTexUnit, 0);
            glState_.boundSampler[kSoftDepthTexUnit] = 0;
        }
    }
    if (!glState_.programBound || glState_.program != targetProg) {
        gl_.UseProgram(targetProg);
        glState_.program = targetProg;
        glState_.programBound = true;
    }

    // Lightmap on unit 7 (bind only when active).
    // UE2 BSP passes UseStatic=0, UseDynamic=0 with a non-null LightmapTexture, so never gate
    // lightmap binding on useStaticLighting (matches stock OpenGLDrv.so EnableLighting 0x43036).
    const GLuint lmTex = state_.lightmapCacheId
        ? LookupTextureInfo(state_.lightmapCacheId, nullptr, nullptr)
        : 0;
    if (lmTex != 0) {
        if (glState_.boundTex2D[kLightmapTexUnit] != lmTex) {
            setActiveUnit(kLightmapTexUnit);
            gl_.BindTexture(GL_TEXTURE_2D, lmTex);
            glState_.boundTex2D[kLightmapTexUnit] = lmTex;
        }
        if (glState_.boundSampler[kLightmapTexUnit] != samplers_[4]) {
            gl_.BindSampler(kLightmapTexUnit, samplers_[4]);
            glState_.boundSampler[kLightmapTexUnit] = samplers_[4];
        }
    }

    bool anyUboUploaded = false;

    // UBO 0: ViewFogBlock
    const std::int32_t hdrFlag = DrawsHdrScene() ? (toneMapMode_ == 3 ? 2 : 1) : 0;
    if (viewFogDirty_ || !viewFogUploaded_ || lastViewFog_.viewFlags[3] != hdrFlag) {
        ViewFogUBO ubo{};
        ubo.view = state_.view;
        ubo.proj = state_.proj;
        const Vec3 eye = ComputeCamWorldPos(state_.view);
        ubo.camWorldPos[0] = eye.x;
        ubo.camWorldPos[1] = eye.y;
        ubo.camWorldPos[2] = eye.z;
        ubo.camWorldPos[3] = 1.0f;
        ubo.fogParams[0] = state_.fog.start;
        ubo.fogParams[1] = state_.fog.end;
        ubo.fogColor[0] = state_.fog.color.r;
        ubo.fogColor[1] = state_.fog.color.g;
        ubo.fogColor[2] = state_.fog.color.b;
        ubo.fogColor[3] = state_.fog.color.a;
        ubo.viewFlags[0] = state_.offscreenTarget ? 1 : 0;
        ubo.viewFlags[1] = state_.fog.enabled ? 1 : 0;
        ubo.viewFlags[2] = state_.clipPlaneEnabled ? 1 : 0;
        ubo.viewFlags[3] = hdrFlag;
        ubo.clipPlane[0] = state_.clipPlane[0];
        ubo.clipPlane[1] = state_.clipPlane[1];
        ubo.clipPlane[2] = state_.clipPlane[2];
        ubo.clipPlane[3] = state_.clipPlane[3];
        ubo.upDir[0] = state_.upDir.x;
        ubo.upDir[1] = state_.upDir.y;
        ubo.upDir[2] = state_.upDir.z;
        ubo.upDir[3] = 0.35f;
        if (!viewFogUploaded_ || std::memcmp(&ubo, &lastViewFog_, sizeof(ubo)) != 0) {
            gl_.BindBuffer(GL_UNIFORM_BUFFER, uboViewFog_);
            gl_.BufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(sizeof(ubo)), &ubo);
            lastViewFog_ = ubo;
            viewFogUploaded_ = true;
            anyUboUploaded = true;
        }
        viewFogDirty_ = false;
    }

    // UBO 1: ObjectLightBlock
    const std::int32_t mod2x =
        (!mat.unlit && state_.modulateLighting2X && mat.modulateLighting2X) ? 1 : 0;
    const std::int32_t hasLm = lmTex ? 1 : 0;
    const std::int32_t lmUvSlot = hasUV1 ? 1 : 0;
    const std::int32_t bicubicLm = (bicubicLightmaps_ && state_.allowBicubicLightmap) ? 1 : 0;
    const std::int32_t uv0HasZ = hasUV0Z ? 1 : 0;
    const std::int32_t globalTint = (mat.hasColorMod && state_.globalColorAfterMaterial) ? 1 : 0;
    if (objectLightDirty_ || !objectLightUploaded_ || lastObjectLight_.lightFlags[2] != mod2x ||
        lastObjectLight_.lightFlags[3] != hasLm || lastObjectLight_.objectFlags[0] != lmUvSlot ||
        lastObjectLight_.objectFlags[1] != bicubicLm ||
        lastObjectLight_.objectFlags[2] != uv0HasZ ||
        lastObjectLight_.objectFlags[3] != globalTint) {
        ObjectLightUBO ubo{};
        ubo.model = state_.model;
        ubo.ambientColor[0] = state_.ambientLight.r;
        ubo.ambientColor[1] = state_.ambientLight.g;
        ubo.ambientColor[2] = state_.ambientLight.b;
        ubo.ambientColor[3] = state_.ambientLight.a;
        const Color4f gc = Color4f::FromBGRA(state_.globalColor);
        ubo.globalColor[0] = gc.r;
        ubo.globalColor[1] = gc.g;
        ubo.globalColor[2] = gc.b;
        ubo.globalColor[3] = gc.a;
        ubo.lightFlags[0] = state_.useStaticLighting ? 1 : 0;
        ubo.lightFlags[1] = state_.useDynamicLighting ? 1 : 0;
        ubo.lightFlags[2] = mod2x;
        ubo.lightFlags[3] = hasLm;
        ubo.objectFlags[0] = lmUvSlot;
        ubo.objectFlags[1] = bicubicLm;
        ubo.objectFlags[2] = uv0HasZ;
        ubo.objectFlags[3] = globalTint;
        for (std::size_t i = 0; i < kMaxLights; ++i) {
            const LightDesc& l = state_.lights[i];
            ubo.lightPos[i][0] = l.position.x;
            ubo.lightPos[i][1] = l.position.y;
            ubo.lightPos[i][2] = l.position.z;
            ubo.lightPos[i][3] = l.fadeConstant;
            ubo.lightDir[i][0] = l.direction.x;
            ubo.lightDir[i][1] = l.direction.y;
            ubo.lightDir[i][2] = l.direction.z;
            ubo.lightDir[i][3] = l.spotCosCutoff;
            ubo.lightColor[i][0] = l.color.x;
            ubo.lightColor[i][1] = l.color.y;
            ubo.lightColor[i][2] = l.color.z;
            ubo.lightColor[i][3] = l.fadeSlope;
            ubo.lightEnabled[i >> 2][i & 3] = l.enabled ? 1 : 0;
            ubo.lightDirectional[i >> 2][i & 3] = l.directional ? 1 : (l.quadratic ? 2 : 0);
        }
        ubo.lightmapBounds[0] = state_.lightmapBounds[0];
        ubo.lightmapBounds[1] = state_.lightmapBounds[1];
        ubo.lightmapBounds[2] = state_.lightmapBounds[2];
        ubo.lightmapBounds[3] = state_.lightmapBounds[3];
        if (!objectLightUploaded_ || std::memcmp(&ubo, &lastObjectLight_, sizeof(ubo)) != 0) {
            gl_.BindBuffer(GL_UNIFORM_BUFFER, uboObjectLight_);
            gl_.BufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(sizeof(ubo)), &ubo);
            lastObjectLight_ = ubo;
            objectLightUploaded_ = true;
            anyUboUploaded = true;
        }
        objectLightDirty_ = false;
    }

    // UBO 2: MaterialBlock
    const bool isLit = !mat.unlit &&
        (state_.useDynamicLighting || state_.useStaticLighting || lmTex != 0 || mat.ue1BakedPbr);
    const bool subViewport =
        state_.viewport.x > 0 || state_.viewport.y > 0 ||
        state_.viewport.w < width_ || state_.viewport.h < height_;
    // UT99 menu meshes count as lit (ue1BakedPbr, and useStaticLighting when OneXBlending=False)
    // but get the studio rig all the same when drawn in a sub-viewport during UI phase.
    const bool ut99MenuPreview = menuPreviewPbr_ && sidecarPbr_ && subViewport &&
                                 mat.ue1BakedPbr && !state_.useDynamicLighting && lmTex == 0;
    const bool menuPreviewPbr =
        menuPreviewPbr_ && sidecarPbr_ && uiPhase_ && !state_.offscreenTarget &&
        !affineMvp_ && wantPbr && (!isLit || ut99MenuPreview) && !mat.unlit && mat.zWrite &&
        (mat.blendMode == BlendMode::Overwrite ||
         (mat.blendMode == BlendMode::AlphaBlend && (mat.alphaTest || mat.alphaCutout > 0.0f)));
    const std::int32_t effCombineW =
        ((mat.hasMacro && resolvedValid[2]) ? 1 : 0) |
        ((mat.hasFogMap && resolvedValid[3]) ? 2 : 0) |
        (mat.useVertexFog ? 4 : 0) |
        (mat.detailUsesTexCoord ? 8 : 0) |
        (mat.ue1BakedPbr ? 16 : 0) |
        (specularAA_ ? 32 : 0) |
        (hasRm ? 64 : 0) |
        (mat.preserveSpecularOverlay ? 128 : 0) |
        (menuPreviewPbr ? 256 : 0) |
        (std::clamp(mat.detailCoordStage + 1, 0, static_cast<std::int32_t>(kMaxTexStages)) << 9) |
        (mat.alphaHud ? 4096 : 0) |
        (UseAlphaToCoverage(mat) ? 8192 : 0);
    const float effIbl = (ambientIbl_ && hasRm && (isLit || menuPreviewPbr)) ? 1.0f : 0.0f;
    const std::int32_t skinFlag =
        mat.bareSkinMatte
            ? 1
            : ((mat.skinMaskInOrmAlpha && mat.ormHasSkinMask && ((pbrBits & 7) != 0)) ? 2 : 0);
    bool stageMetaChanged = lastMaterial_.matFlags3[0] != hasDetail ||
                            lastMaterial_.matFlags3[1] != hasNormalMap ||
                            lastMaterial_.matFlags3[2] != pbrBits ||
                            lastMaterial_.matFlags3[3] != skinFlag ||
                            lastMaterial_.combineInfo[3] != effCombineW ||
                            std::memcmp(&lastMaterial_.fxParams[3], &effIbl, sizeof(float)) != 0;
    for (std::size_t i = 0; i < kMaxTexStages; ++i) {
        if (lastMaterial_.texValid[i >> 2][i & 3] != resolvedValid[i] ||
            lastMaterial_.texIsCube[i >> 2][i & 3] != resolvedIsCube[i]) {
            stageMetaChanged = true;
            break;
        }
    }
    const bool storedLight =
        mat.vertexColorIsLight &&
        (effMode <= static_cast<std::int32_t>(MaterialMode::Combiner) ||
         effMode == static_cast<std::int32_t>(MaterialMode::Terrain));
    const std::int32_t useVertCol =
        (mat.useVertexColor && hasColor && (!storedLight || state_.useStaticLighting)) ? 1 : 0;
    constexpr std::int32_t kNoSurface = 1 << 9, kNoSpecular = 2 << 9, kNoSelfIllum = 4 << 9;
    std::int32_t leaveOut = 0;
    if (shaderPass_ == ShaderPass::Specular) {
        leaveOut = kNoSurface | kNoSelfIllum;
    } else if (shaderPass_ == ShaderPass::SelfIllum) {
        leaveOut = kNoSurface | kNoSpecular;
    } else if (effMode == static_cast<std::int32_t>(MaterialMode::Shader)) {
        const Overlays overlays = UsableOverlays(mat, readable);
        if (mat.specularPass || !overlays.specular) leaveOut |= kNoSpecular;
        if (mat.selfIllumPass || !overlays.selfIllum) leaveOut |= kNoSelfIllum;
    }
    const std::int32_t effCombineZ =
        leaveOut | (mat.exprUsesVertexColorRgb ? 1 : 0) |
        ((mat.exprUsesVertexColorAlpha || mat.ignoreVertexAlpha ||
          (storedLight && state_.useDynamicLighting)) ? 2 : 0) |
        (mat.hasColorMod ? 4 : 0) | (mat.particleBlendFrames ? 8 : 0) |
        (mat.particleTintFromGlobal ? 16 : 0) | (mat.projectorFacingFade ? 32 : 0) |
        (mat.projectorBaseBlend == kProjectorBaseModulate2X ? 64 : 0) |
        (mat.projectorBaseBlend == kProjectorBaseAlphaBlend ? 128 : 0) |
        ((mat.combinerLightsFirst && lmTex == 0 &&
          effMode == static_cast<std::int32_t>(MaterialMode::Combiner) &&
          (state_.useStaticLighting || state_.useDynamicLighting)) ? 256 : 0) |
        (mat.detailOnGlow ? 4096 : 0);
    const float effSoftDepth = useSoft ? softParticleDepth_ : 0.0f;
    if (materialDirty_ || !materialUploaded_ || stageMetaChanged ||
        lastMaterial_.matFlags0[0] != effMode || lastMaterial_.matFlags0[3] != useVertCol ||
        lastMaterial_.combineInfo[2] != effCombineZ ||
        std::memcmp(&lastMaterial_.fxParams2[0], &effSoftDepth, sizeof(float)) != 0) {
        MaterialUBO ubo{};
        const auto clampFinite = [](float v, float lo, float hi, float def) {
            return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
        };
        for (std::size_t i = 0; i < kMaxTexStages; ++i) {
            const TexStageDesc& stage = mat.stages[i];
            ubo.texMatrix[i] = stage.texMatrix;
            ubo.texConstColor[i][0] = stage.constColor.r;
            ubo.texConstColor[i][1] = stage.constColor.g;
            ubo.texConstColor[i][2] = stage.constColor.b;
            ubo.texConstColor[i][3] = stage.constColor.a;
            ubo.texCoordSource[i >> 2][i & 3] = stage.coordSource;
            ubo.texValid[i >> 2][i & 3] = resolvedValid[i];
            ubo.texIsCube[i >> 2][i & 3] = resolvedIsCube[i];
            if (stage.projected) ubo.texProjected[0] |= 1 << i;
            const int count = stage.texCoordCount;
            if (count == 3 || count == 4) ubo.texProjected[1] |= count << (4 * i);
            ubo.texHasConst[i >> 2][i & 3] = stage.hasConstColor ? 1 : 0;
        }
        ubo.constantColor[0] = clampFinite(mat.constantColor.r, 0.0f, 16.0f, 1.0f);
        ubo.constantColor[1] = clampFinite(mat.constantColor.g, 0.0f, 16.0f, 1.0f);
        ubo.constantColor[2] = clampFinite(mat.constantColor.b, 0.0f, 16.0f, 1.0f);
        ubo.constantColor[3] = clampFinite(mat.constantColor.a, 0.0f, 1.0f, 1.0f);
        ubo.colorModTint[0] = clampFinite(mat.colorModTint.r, 0.0f, 16.0f, 1.0f);
        ubo.colorModTint[1] = clampFinite(mat.colorModTint.g, 0.0f, 16.0f, 1.0f);
        ubo.colorModTint[2] = clampFinite(mat.colorModTint.b, 0.0f, 16.0f, 1.0f);
        ubo.colorModTint[3] = clampFinite(mat.colorModTint.a, 0.0f, 1.0f, 1.0f);
        ubo.matParams[0] = static_cast<float>(mat.alphaRef) / 255.0f;
        ubo.matParams[1] = clampFinite(mat.detailScale, 0.0f, 65536.0f, 8.0f);
        ubo.matFlags0[0] = effMode;
        ubo.matFlags0[1] = static_cast<std::int32_t>(mat.blendMode);
        ubo.matFlags0[2] = mat.alphaTest ? 1 : 0;
        ubo.matFlags0[3] = useVertCol;
        ubo.matFlags1[0] = mat.useConstantColor ? 1 : 0;
        ubo.matFlags1[1] = static_cast<std::int32_t>(mat.combineOp);
        ubo.matFlags1[2] = static_cast<std::int32_t>(mat.alphaOp);
        ubo.matFlags1[3] = (mat.invertMask ? 1 : 0) | (mat.combineMarks << 3);
        ubo.matFlags2[0] = mat.modulate2X ? 1 : 0;
        ubo.matFlags2[1] = mat.modulate4X ? 1 : 0;
        ubo.matFlags2[3] = mat.modulateSpecular2X ? 1 : 0;
        ubo.matFlags3[0] = hasDetail;
        ubo.matFlags3[1] = hasNormalMap;
        ubo.matFlags3[2] = pbrBits;
        ubo.matFlags3[3] = skinFlag;
        ubo.matParams[2] = clampFinite(mat.alphaCutout, 0.0f, 1.0f, 0.0f);
        ubo.matParams[3] = mat.flipNormalY ? 1.0f : 0.0f;
        ubo.pbrParams[0] = clampFinite(mat.roughness, 0.0f, 1.0f, 0.55f);
        ubo.pbrParams[1] = clampFinite(mat.metallic, 0.0f, 1.0f, 0.0f);
        ubo.pbrParams[2] = clampFinite(mat.normalStrength, 0.0f, 8.0f, 1.0f);
        ubo.pbrParams[3] = clampFinite(mat.specularScale, 0.0f, 16.0f, 1.0f);
        const std::int32_t numNodes = std::clamp<std::int32_t>(
            mat.numCombineNodes, 0, static_cast<std::int32_t>(kMaxCombineNodes));
        for (std::int32_t i = 0; i < numNodes; ++i) {
            const CombineNode& node = mat.combineNodes[i];
            ubo.combineOps[i][0] = static_cast<std::int32_t>(node.op);
            ubo.combineOps[i][1] = static_cast<std::int32_t>(node.alphaOp);
            ubo.combineOps[i][2] = (node.invertMask ? 1 : 0) | (node.modulate2X ? 2 : 0) |
                                   (node.modulate4X ? 4 : 0) | (node.marks << 3);
            ubo.combineArgs[i][0] = node.arg1;
            ubo.combineArgs[i][1] = node.arg2;
            ubo.combineArgs[i][2] = node.mask;
        }
        for (std::size_t i = 0; i < kMaxExtraConstColors; ++i) {
            ubo.extraConstColors[i][0] = mat.extraConstColors[i].r;
            ubo.extraConstColors[i][1] = mat.extraConstColors[i].g;
            ubo.extraConstColors[i][2] = mat.extraConstColors[i].b;
            ubo.extraConstColors[i][3] = mat.extraConstColors[i].a;
        }
        ubo.exprRefs[0] = mat.diffuseExprRef;
        ubo.exprRefs[1] = mat.specularExprRef;
        ubo.exprRefs[2] = mat.selfIllumExprRef;
        ubo.exprRefs[3] = mat.combinerExprRef;
        ubo.exprRefs2[0] = mat.specMaskExpr;
        ubo.exprRefs2[1] = mat.selfIllumMaskExpr;
        // A picture that is not there reads as white. Then the surface keeps its own alpha.
        ubo.exprRefs2[2] =
            CanRead(mat, readable, mat.alphaExpr, true) ? mat.alphaExpr : kExprUnused;
        ubo.combineInfo[0] = numNodes;
        ubo.combineInfo[1] = static_cast<std::int32_t>(mat.legacySlotMask);
        ubo.combineInfo[2] = effCombineZ;
        ubo.combineInfo[3] = effCombineW;
        const float effPomScale = (pomEnabled_ && (pbrBits & 16) != 0)
            ? (mat.pomScale >= 0.0f ? std::clamp(mat.pomScale, 0.0f, 0.1f) : pomScale_)
            : 0.0f;
        ubo.fxParams[0] = effPomScale;
        ubo.fxParams[1] = mat.detailUsesTexCoord
            ? clampFinite(mat.detailScaleV, 0.0f, 65536.0f, 0.0f) : 0.0f;
        ubo.fxParams[2] = skinScatter_ ? 0.35f : 0.0f;
        ubo.fxParams[3] = effIbl;
        ubo.fxParams2[0] = effSoftDepth;
        ubo.fxParams2[1] = clampFinite(mat.emissiveScale, 0.0f, 16.0f, 1.0f);
        const float rimStrength = clampFinite(mat.rimStrength, 0.0f, 4.0f, 0.0f);
        ubo.rimParams[0] = clampFinite(mat.rimColor.x, 0.0f, 4.0f, 0.0f) * rimStrength;
        ubo.rimParams[1] = clampFinite(mat.rimColor.y, 0.0f, 4.0f, 0.0f) * rimStrength;
        ubo.rimParams[2] = clampFinite(mat.rimColor.z, 0.0f, 4.0f, 0.0f) * rimStrength;
        ubo.rimParams[3] = clampFinite(mat.rimPower, 0.5f, 16.0f, 3.0f);
        ubo.charParams0[0] = clampFinite(mat.clearcoat, 0.0f, 1.0f, 0.0f);
        ubo.charParams0[1] = clampFinite(mat.clearcoatRoughness, 0.045f, 1.0f, 0.12f);
        ubo.charParams0[2] = (mat.eyeAmbientLift >= 0.0f)
            ? clampFinite(mat.eyeAmbientLift, 0.0f, 1.0f, 0.0f)
            : (mat.eyeProfile ? 0.22f : 0.0f);
        ubo.charParams0[3] = clampFinite(mat.hairShift, -1.0f, 1.0f, 0.15f);
        const float sheen = clampFinite(mat.sheen, 0.0f, 2.0f, 0.0f);
        ubo.charParams1[0] = clampFinite(mat.sheenColor.x, 0.0f, 2.0f, 1.0f) * sheen;
        ubo.charParams1[1] = clampFinite(mat.sheenColor.y, 0.0f, 2.0f, 1.0f) * sheen;
        ubo.charParams1[2] = clampFinite(mat.sheenColor.z, 0.0f, 2.0f, 1.0f) * sheen;
        ubo.charParams1[3] = clampFinite(mat.sheenRoughness, 0.05f, 1.0f, 0.5f);
        ubo.charFlags[0] = (mat.eyeProfile ? 1 : 0) | (mat.hairProfile ? 2 : 0);
        if (!materialUploaded_ || std::memcmp(&ubo, &lastMaterial_, sizeof(ubo)) != 0) {
            gl_.BindBuffer(GL_UNIFORM_BUFFER, uboMaterial_);
            gl_.BufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(sizeof(ubo)), &ubo);
            lastMaterial_ = ubo;
            materialUploaded_ = true;
            anyUboUploaded = true;
        }
        materialDirty_ = false;
    }

    if (anyUboUploaded) gl_.BindBuffer(GL_UNIFORM_BUFFER, 0);
    return writeGbuf;
}

// One bit for each stage that gives a color: the driver has its picture, or it is a plain color.
std::uint32_t UrGLBackend::ReadableStages(const MaterialDesc& mat) const {
    std::uint32_t readable = 0;
    for (std::size_t i = 0; i < kMaxTexStages; ++i) {
        const TexStageDesc& stage = mat.stages[i];
        if (stage.hasConstColor ||
            (stage.isValid && LookupTextureInfo(stage.texCacheId, nullptr, nullptr) != 0)) {
            readable |= 1u << i;
        }
    }
    return readable;
}

// On some Windows GL drivers linking a program does not generate its native
// vertex-fetch variants. First use of a new stream layout can block submission
// for a second or more. Exercise the UT2004 layouts once with every linked
// program, real UBOs and the scene framebuffer, before the first visible draw.
// Never wait for the GPU.
void UrGLBackend::WarmupVertexLayouts() {
    layoutWarmupPending_ = false;
    if (!quadIbo_) return;

    // Use a scratch VAO. The live VAO owns the game's pointers and index buffer.
    CheckGLErrors("an earlier call");
    constexpr GLenum arrayBufferBinding = 0x8894;
    GLint previous = 0;
    gl_.GetIntegerv(arrayBufferBinding, &previous);
    GLuint vao = 0;
    std::array<GLuint, 5> buffers{};
    gl_.GenVertexArrays(1, &vao);
    gl_.GenBuffers(static_cast<GLsizei>(buffers.size()), buffers.data());
    constexpr std::uint64_t scratchTarget = ~0ull;
    const auto cleanup = [&] {
        FlushResource(scratchTarget);
        gl_.BindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(previous));
        gl_.DeleteBuffers(static_cast<GLsizei>(buffers.size()), buffers.data());
        if (vao) gl_.DeleteVertexArrays(1, &vao);
    };
    // Three identical vertices per stream, at most 44 bytes per vertex.
    const std::array<std::uint8_t, 3 * 44> zeros{};
    for (GLuint buffer : buffers) {
        if (!buffer || !vao) break;
        gl_.BindBuffer(GL_ARRAY_BUFFER, buffer);
        gl_.BufferData(GL_ARRAY_BUFFER, sizeof(zeros), zeros.data(), GL_STATIC_DRAW);
    }
    if (CheckGLErrors("vertex warmup allocation") || !vao ||
        std::find(buffers.begin(), buffers.end(), 0u) != buffers.end()) {
        cleanup();
        return;
    }

    const CachedGLState saved = glState_;
    // In-game screens and player shadows are RGBA8 textures, whatever the scene is.
    // The HUD target is one as well. Without it, make one like theirs for the warmup.
    GLuint ldrFbo = ui_.fbo;
    if (!ldrFbo && EnsureRenderTarget(scratchTarget, 256, 256))
        ldrFbo = rtCache_[scratchTarget].fbo;
    gl_.BindVertexArray(vao);
    gl_.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, quadIbo_);
    glState_.layout.streamCount = 0;
    glState_.enabledAttribsMask = 0;
    gl_.Scissor(0, 0, 0, 0);
    StreamLayout layout{};
    const auto stream = [&](int stride, std::initializer_list<VertexAttribDesc> attrs) {
        auto& dst = layout.streams[layout.streamCount];
        dst.vbo = buffers[layout.streamCount++];
        dst.stride = stride;
        dst.attribCount = static_cast<std::uint32_t>(attrs.size());
        std::copy(attrs.begin(), attrs.end(), dst.attribs);
    };
    const auto beginBlend = [&] {
        if (scene_.active.ssr && gl_.Enablei && gl_.Disablei) {
            gl_.Disable(GL_BLEND);
            gl_.Enablei(GL_BLEND, 0);
            gl_.Disablei(GL_BLEND, 1);
        } else {
            gl_.Enable(GL_BLEND);
        }
        gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gl_.DepthMask(GL_FALSE);
    };
    // Every blend function that ApplyRenderState can set.
    static constexpr GLenum kWarmBlends[][4] = {
        {GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
        {GL_ONE, GL_ONE, GL_ZERO, GL_ONE},
        {GL_ONE, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
        {GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
        {GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
        {GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE},
        {GL_ZERO, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE},
        {GL_DST_COLOR, GL_SRC_COLOR, GL_DST_ALPHA, GL_SRC_ALPHA},
    };
    const auto prime = [&] {
        BindVertexLayout(layout, nullptr, nullptr);
        // The quad buffer starts with 32-bit indices 0,1,2. Its first three
        // 16-bit words also address only vertices in these buffers.
        const auto draw = [&] {
            gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
        };
        for (const ShaderPair* pair : {&stockShader_, &softShader_, &pbrShader_,
                                       &stockSsrShader_, &pbrSsrShader_}) {
            const bool ssr = pair == &stockSsrShader_ || pair == &pbrSsrShader_;
            if (!scene_.active.ssr && ssr) continue;
            if (scene_.active.ssr) {
                const GLboolean write = ssr ? GL_TRUE : GL_FALSE;
                gl_.ColorMaski(1, write, write, write, write);
            }
            for (GLuint program : {pair->plain.Handle(), pair->mixing.Handle()}) {
                if (!program) continue;
                gl_.UseProgram(program);
                // A program loaded from AMD's shader cache is rebuilt from source, for up to
                // 1.8 seconds, when it meets a blend mode, color mask or vertex layout that was
                // never cached. Cover each one while the fresh program is cheap to specialize.
                gl_.Disable(GL_BLEND);
                gl_.DepthMask(GL_TRUE);
                draw();
                if (gl_.ColorMaski) {
                    gl_.ColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                    draw(); // BlendMode::Invisible
                    gl_.ColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                }
                beginBlend();
                for (const auto& f : kWarmBlends) {
                    gl_.BlendFuncSeparate(f[0], f[1], f[2], f[3]);
                    draw();
                }
                gl_.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                      GL_ONE_MINUS_SRC_ALPHA);
                if (ldrFbo && (pair == &stockShader_ || pair == &pbrShader_)) {
                    gl_.BindFramebuffer(GL_FRAMEBUFFER, ldrFbo);
                    beginBlend();
                    for (const auto& f : kWarmBlends) {
                        gl_.BlendFuncSeparate(f[0], f[1], f[2], f[3]);
                        draw();
                    }
                    gl_.Disable(GL_BLEND);
                    gl_.DepthMask(GL_TRUE);
                    draw();
                    if (gl_.ColorMaski) { // in-game screens have invisible surfaces as well
                        gl_.ColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                        draw();
                        gl_.ColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    }
                    gl_.BindFramebuffer(GL_FRAMEBUFFER, saved.boundFbo);
                }
            }
        }
        layout.streamCount = 0;
    };
    const auto attr = [](VertexAttribFunc func, VertexAttribType type, std::uint16_t offset) {
        return VertexAttribDesc{static_cast<std::uint8_t>(func),
                                static_cast<std::uint8_t>(type), offset};
    };
    using F = VertexAttribFunc;
    using T = VertexAttribType;
    const auto position = attr(F::Position, T::Float3, 0);
    const auto normal = attr(F::Normal, T::Float3, 12);
    const auto uv = attr(F::TexCoord0, T::Float2, 24);
    const auto color = attr(F::Diffuse, T::ColorRGBA, 12);
    // Terrain, lightmapped BSP and skinned vertices.
    stream(36, {position, normal, attr(F::Diffuse, T::Color, 24), attr(F::TexCoord0, T::Float2, 28)});
    prime();
    // Water and banners have their colors in RGBA order, some lava and pipes a second UV.
    stream(36, {position, normal, attr(F::Diffuse, T::ColorRGBA, 24), attr(F::TexCoord0, T::Float2, 28)});
    prime();
    stream(44, {position, normal, attr(F::Diffuse, T::Color, 24), attr(F::TexCoord0, T::Float2, 28),
                attr(F::TexCoord1, T::Float2, 36)});
    prime();
    stream(40, {position, normal, uv, attr(F::TexCoord1, T::Float2, 32)});
    prime();
    stream(32, {position, normal, uv});
    prime();
    // Dynamic geometry and sprites.
    stream(32, {position, color, attr(F::TexCoord0, T::Float2, 16), attr(F::TexCoord1, T::Float2, 24)});
    prime();
    stream(28, {position, color, attr(F::TexCoord0, T::Float3, 16)});
    prime();
    stream(24, {position, color, attr(F::TexCoord0, T::Float2, 16)});
    prime();
    // Projectors use a three-component projected UV plus a second UV.
    stream(36, {position, color, attr(F::TexCoord0, T::Float3, 16), attr(F::TexCoord1, T::Float2, 28)});
    prime();
    // Static mesh attributes arrive in separate color and UV streams.
    for (int colors = 0; colors <= 2; ++colors) {
        for (int uvs = 1; uvs <= 2; ++uvs) {
            stream(24, {position, normal});
            if (colors == 2) stream(4, {attr(F::Diffuse, T::Color, 0)});
            if (colors >= 1) stream(4, {attr(F::Specular, T::Color, 0)});
            stream(8, {attr(F::TexCoord0, T::Float2, 0)});
            if (uvs == 2) stream(8, {attr(F::TexCoord1, T::Float2, 0)});
            prime();
        }
    }

    // Projectors use a three-component projected UV plus a second UV.
    // Prime only the two observed stock passes, both with 16-bit indices.
    stream(36, {position, color, attr(F::TexCoord0, T::Float3, 16), attr(F::TexCoord1, T::Float2, 28)});
    if (BindVertexLayout(layout, nullptr, nullptr)) {
        if (scene_.active.ssr) gl_.ColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        beginBlend();
        gl_.UseProgram(ShaderHandle(true));
        gl_.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
        gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
        gl_.UseProgram(ShaderHandle());
        gl_.BlendFuncSeparate(GL_DST_COLOR, GL_SRC_COLOR, GL_DST_ALPHA, GL_SRC_ALPHA);
        gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
    }

    // Soft particles and mixed HUD overlays share a two-sided sprite layout.
    // Match their actual depth and blend modes without resolving scene depth.
    layout.streamCount = 0;
    stream(24, {position, color, attr(F::TexCoord0, T::Float2, 16)});
    gl_.Enable(GL_DEPTH_TEST);
    gl_.DepthFunc(GL_LEQUAL);
    gl_.Disable(GL_CULL_FACE);
    if (scene_.active.ssr) gl_.ColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    if (BindVertexLayout(layout, nullptr, nullptr)) {
        if (softParticles_ && depthResolve_.tex && SoftShaderHandle()) {
            beginBlend();
            gl_.UseProgram(SoftShaderHandle());
            gl_.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
            gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
        }
        if (ldrFbo) {
            gl_.BindFramebuffer(GL_FRAMEBUFFER, ldrFbo);
            beginBlend();
            gl_.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                  GL_ONE_MINUS_SRC_ALPHA);
            gl_.DepthMask(GL_TRUE);
            gl_.UseProgram(ShaderHandle(true));
            gl_.DrawArrays(GL_TRIANGLES, 0, 3);

            // Reuse the same RGBA8 target for the skinned shadow draw.
            layout.streamCount = 0;
            stream(32, {position, normal, uv});
            if (BindVertexLayout(layout, nullptr, nullptr)) {
                gl_.Enable(GL_CULL_FACE);
                gl_.CullFace(GL_FRONT); // Offscreen targets reverse the world winding.
                gl_.DepthMask(GL_FALSE);
                gl_.UseProgram(ShaderHandle());
                gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
            }
            gl_.BindFramebuffer(GL_FRAMEBUFFER, saved.boundFbo);
        }
    }

    // AMD can stall on the first modulated shadows after a short visit
    // to a map. Prime the three observed receiver layouts on the scene FBO.
    layout.streamCount = 0;
    gl_.Enable(GL_CULL_FACE);
    gl_.CullFace(GL_BACK);
    gl_.Disable(GL_POLYGON_OFFSET_FILL);
    beginBlend();
    stream(36, {position, normal, attr(F::Diffuse, T::Color, 24), attr(F::TexCoord0, T::Float2, 28)});
    gl_.UseProgram(ShaderHandle());
    gl_.BlendFuncSeparate(GL_DST_COLOR, GL_SRC_COLOR, GL_DST_ALPHA, GL_SRC_ALPHA);
    if (BindVertexLayout(layout, nullptr, nullptr))
        gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);

    layout.streamCount = 0;
    stream(28, {position, color, attr(F::TexCoord0, T::Float3, 16)});
    gl_.Enable(GL_POLYGON_OFFSET_FILL);
    if (BindVertexLayout(layout, nullptr, nullptr))
        gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
    gl_.Disable(GL_POLYGON_OFFSET_FILL);

    layout.streamCount = 0;
    stream(24, {position, normal});
    stream(4, {attr(F::Specular, T::Color, 0)});
    stream(8, {attr(F::TexCoord0, T::Float2, 0)});
    if (BindVertexLayout(layout, nullptr, nullptr))
        gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);

    // The first invisible stencil pass on Rankin writes only to the SSR target.
    // The empty scissor above keeps this draw off both the scene and the stencil.
    if (scene_.active.ssr && StockSsrShaderHandle() && saved.boundFbo == scene_.fbo) {
        layout.streamCount = 0;
        stream(24, {position, color, attr(F::TexCoord0, T::Float2, 16)});
        if (BindVertexLayout(layout, nullptr, nullptr)) {
            gl_.DepthFunc(GL_ALWAYS);
            gl_.DepthMask(GL_TRUE);
            gl_.Disable(GL_BLEND);
            gl_.Disable(GL_CULL_FACE);
            gl_.ColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            gl_.ColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            gl_.Enable(GL_STENCIL_TEST);
            gl_.StencilFuncSeparate(GL_FRONT_AND_BACK, GL_NOTEQUAL, 1, 1u);
            gl_.StencilOpSeparate(GL_FRONT_AND_BACK, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
            gl_.StencilMask(0u);
            gl_.UseProgram(StockSsrShaderHandle());
            gl_.DrawArrays(GL_TRIANGLES, 0, 3);
            gl_.Disable(GL_STENCIL_TEST);
            gl_.StencilMask(saved.stencil.writeMask);
            gl_.ColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            gl_.ColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        }
    }

    // A two-sided skinned mesh in combat uses the stock alpha pass with
    // depth reads only. The generic prime above inherits the first draw's
    // culling mode. Exercise this variant on the scene, not the shadow FBO.
    if (saved.boundFbo == scene_.fbo) {
        layout.streamCount = 0;
        stream(32, {position, normal, uv});
        if (BindVertexLayout(layout, nullptr, nullptr)) {
            gl_.Disable(GL_CULL_FACE);
            gl_.DepthFunc(GL_LEQUAL);
            beginBlend();
            gl_.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                  GL_ONE_MINUS_SRC_ALPHA);
            gl_.UseProgram(ShaderHandle());
            gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
        }
    }

    // Additive mesh particles have a separate UV stream and use scene depth
    // on unit 14. The sprite draw above has neither this layout nor this binding.
    if (softParticles_ && depthResolve_.tex && SoftShaderHandle() &&
        scene_.fbo && saved.boundFbo == scene_.fbo) {
        layout.streamCount = 0;
        stream(24, {position, normal});
        stream(8, {attr(F::TexCoord0, T::Float2, 0)});
        if (BindVertexLayout(layout, nullptr, nullptr)) {
            gl_.ActiveTexture(GL_TEXTURE0 + kSoftDepthTexUnit);
            gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
            gl_.BindSampler(kSoftDepthTexUnit, 0);
            gl_.DepthFunc(GL_LEQUAL);
            gl_.Enable(GL_CULL_FACE);
            gl_.CullFace(GL_BACK);
            beginBlend();
            gl_.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
            gl_.UseProgram(SoftShaderHandle());
            gl_.DrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 0);
            gl_.BindTexture(GL_TEXTURE_2D, saved.boundTex2D[kSoftDepthTexUnit]);
            gl_.BindSampler(kSoftDepthTexUnit, saved.boundSampler[kSoftDepthTexUnit]);
            gl_.ActiveTexture(GL_TEXTURE0 + saved.activeTexUnit);
        }
    }

    // Lines have the sprite layout and no indices. Those of the HUD are opaque and go where
    // the rest of it goes: to its own target or, if it has none, to the scene.
    layout.streamCount = 0;
    stream(24, {position, color, attr(F::TexCoord0, T::Float2, 16)});
    if (BindVertexLayout(layout, nullptr, nullptr)) {
        gl_.Disable(GL_CULL_FACE);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_LEQUAL);
        gl_.Disable(GL_BLEND);
        gl_.DepthMask(GL_TRUE);
        gl_.UseProgram(ShaderHandle());
        if (ui_.fbo) gl_.BindFramebuffer(GL_FRAMEBUFFER, ui_.fbo);
        gl_.DrawArrays(GL_LINES, 0, 2);
        if (ui_.fbo) gl_.BindFramebuffer(GL_FRAMEBUFFER, saved.boundFbo);

        // Sparks go into the scene and only read its depth. Mods can give them every style, also
        // the opaque one. With soft particles on, sparks that fade near surfaces have the soft
        // program, and the others keep the stock one.
        gl_.DepthMask(GL_FALSE);
        gl_.DrawArrays(GL_LINES, 0, 2);
        const GLuint soft = softParticles_ && depthResolve_.tex ? SoftShaderHandle() : 0u;
        if (soft) {
            gl_.ActiveTexture(GL_TEXTURE0 + kSoftDepthTexUnit);
            gl_.BindTexture(GL_TEXTURE_2D, depthResolve_.tex);
            gl_.BindSampler(kSoftDepthTexUnit, 0);
        }
        beginBlend();
        for (const GLuint program : {ShaderHandle(), soft}) {
            if (!program) continue;
            gl_.UseProgram(program);
            for (const auto& f : kWarmBlends) {
                gl_.BlendFuncSeparate(f[0], f[1], f[2], f[3]);
                gl_.DrawArrays(GL_LINES, 0, 2);
            }
        }
        if (soft) {
            gl_.BindTexture(GL_TEXTURE_2D, saved.boundTex2D[kSoftDepthTexUnit]);
            gl_.BindSampler(kSoftDepthTexUnit, saved.boundSampler[kSoftDepthTexUnit]);
            gl_.ActiveTexture(GL_TEXTURE0 + saved.activeTexUnit);
        }
    }

    // Current generic attributes belong to the context, not the VAO. Draws
    // with arrays enabled can leave these values undefined for later draws
    // whose streams omit the corresponding attributes.
    SetDefaultVertexAttributes();
    gl_.VertexAttrib4f(static_cast<GLuint>(F::TexCoord0), 0.0f, 0.0f, 0.0f, 1.0f);
    gl_.VertexAttrib4f(static_cast<GLuint>(F::TexCoord1), 0.0f, 0.0f, 0.0f, 1.0f);
    gl_.BindVertexArray(vao_);
    gl_.UseProgram(saved.program);
    gl_.BindTexture(GL_TEXTURE_2D, saved.boundTex2D[saved.activeTexUnit]);
    gl_.StencilMask(saved.stencil.writeMask);
    glState_ = saved;
    // ApplyRenderState skips these modes while the corresponding test is
    // disabled. Force the next draw that enables it to restore the mode.
    glState_.cullFace = 0;
    glState_.depthFunc = 0;
    // The caller reapplies the actual depth, blending and MRT masks.
    glState_.valid = glState_.blendFuncValid = false;
    ApplyViewport();
    cleanup();
    CheckGLErrors("vertex warmup");
}

// One draw for most materials. A Shader with an Opacity puts its masked self-illumination and then
// its specular over the finished surface, as OpenGLDrv SetShaderMaterial does (0x2c5ba, 0x2c898).
// One difference: stock fogs a ModulateSpecular2X pass to black, which would turn far glass dark.
// Here it fades to neutral gray, like every other Modulate draw.
template <typename Draw>
void UrGLBackend::DrawPasses(const char* kind, int count, bool hasColor, bool hasUV1,
                             bool hasUV0Z, const Draw& draw) {
    const auto pass = [&] {
        TraceDraw(kind, count);
        const bool writeGbuf = BindTexturesAndUniforms(hasColor, hasUV1, hasUV0Z);
        ApplyRenderState(writeGbuf);
        if (layoutWarmupPending_ && !state_.offscreenTarget && !uiPhase_ && glState_.colorMask) {
            WarmupVertexLayouts();
            ApplyRenderState(writeGbuf);
        }
        draw();
    };
    pass();

    MaterialDesc& mat = state_.material;
    if (mat.mode != MaterialMode::Shader || state_.lightingOnly ||
        (!mat.selfIllumPass && !mat.specularPass)) {
        return;
    }
    const MaterialDesc surface = mat;
    const Overlays overlays = UsableOverlays(surface, ReadableStages(surface));
    mat.zTest = true;
    mat.zWrite = false;
    mat.alphaTest = false;
    mat.alphaCutout = 0.0f;
    mat.twoSided = surface.overlayPassTwoSided;
    const auto over = [&](ShaderPass part, BlendMode blend) {
        shaderPass_ = part;
        mat.blendMode = blend;
        materialDirty_ = true;
        pass();
    };
    if (surface.selfIllumPass && overlays.selfIllum) {
        over(ShaderPass::SelfIllum, BlendMode::AlphaBlend);
    }
    if (surface.specularPass && overlays.specular) {
        over(ShaderPass::Specular,
             surface.modulateSpecular2X ? BlendMode::Modulate : BlendMode::Additive);
    }
    shaderPass_ = ShaderPass::Surface;
    mat = surface;
    materialDirty_ = true;
}

void UrGLBackend::DrawPrimitive(PrimitiveType type, std::int32_t firstIndex,
                                std::int32_t numPrimitives, std::int32_t /*minIndex*/,
                                std::int32_t /*maxIndex*/) {
    if (!ready_ || !ShaderHandle()) return;
    if (state_.offscreenTarget && state_.renderTargetCacheId == 0) return;
    if (state_.indexBufferInvalid) return;

    GLenum glMode = GL_TRIANGLES;
    GLsizei indexCount = 0;
    if (!MapPrimitive(type, numPrimitives, &glMode, &indexCount)) return;
    if (!HasValidVertexLayout(state_.streams)) return;

    CheckUiPhaseTransition();
    ApplyEffectsBeforeForeground(/*sprites=*/false);
    PrepareSoftDepth();
    ApplyActiveFramebuffer();

    bool hasColor = false;
    bool hasUV1 = false;
    bool hasUV0Z = false;
    if (!BindVertexLayout(state_.streams, &hasColor, &hasUV1, &hasUV0Z)) return;
    DrawPasses("Prim", numPrimitives, hasColor, hasUV1, hasUV0Z, [&] {
        if (state_.indexBufferHandle != 0) {
            const GLenum idxType = (state_.indexSize == 4) ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
            const auto byteOff =
                static_cast<std::uintptr_t>(std::max(0, state_.indexBufferByteOffset)) +
                static_cast<std::uintptr_t>(std::max(0, firstIndex)) *
                    static_cast<std::uintptr_t>(state_.indexSize == 4 ? 4 : 2);
            BindElementArray(state_.indexBufferHandle);
            gl_.DrawElementsBaseVertex(glMode, indexCount, idxType,
                                       reinterpret_cast<const void*>(byteOff), state_.baseIndex);
        } else {
            BindElementArray(0);
            gl_.DrawArrays(glMode, std::max(0, firstIndex), indexCount);
        }
    });
}

void UrGLBackend::DrawDynQuads(std::int32_t numQuads, std::int32_t vertexStride,
                               std::uint32_t componentFlags, bool rgbaColor) {
    if (!ready_ || !ShaderHandle() || !quadIbo_ || numQuads <= 0 || vertexStride <= 0 ||
        componentFlags == 0 || scratch_.empty()) {
        return;
    }
    if (state_.offscreenTarget && state_.renderTargetCacheId == 0) return;

    const std::int32_t clampedQuads =
        std::min<std::int32_t>(numQuads, static_cast<std::int32_t>(kMaxQuads));
    if (clampedQuads <= 0 || vertexStride <= 0) return;
    const std::size_t vertCount = static_cast<std::size_t>(clampedQuads) * 4u;
    if (static_cast<std::size_t>(vertexStride) > scratch_.size() / vertCount) return;
    const std::size_t bytes = vertCount * static_cast<std::size_t>(vertexStride);

    std::int32_t vboByteOffset = 0;
    const GLuint vbo = UploadDynamicVertexBuffer(scratch_.data(), bytes, &vboByteOffset);
    if (!vbo) return;

    // Decode LockDynBuffer componentFlags in verified FOpenGLDynVertStream order.
    StreamLayout layout{};
    layout.streamCount = 1;
    StreamBinding& sb = layout.streams[0];
    sb.vbo = vbo;
    sb.stride = vertexStride;
    sb.baseOffset = vboByteOffset;

    std::uint16_t off = 0;
    const auto addComp = [&](std::uint32_t bit, VertexAttribFunc func, VertexAttribType type,
                             std::uint16_t size) {
        if ((componentFlags & bit) && sb.attribCount < kMaxVertexAttribs &&
            off + size <= vertexStride) {
            sb.attribs[sb.attribCount++] = {static_cast<std::uint8_t>(func),
                                            static_cast<std::uint8_t>(type), off};
            off = static_cast<std::uint16_t>(off + size);
        }
    };
    const VertexAttribType colorType =
        rgbaColor ? VertexAttribType::ColorRGBA : VertexAttribType::Color;
    addComp(0x01u, VertexAttribFunc::Position, VertexAttribType::Float3, 12);
    addComp(0x02u, VertexAttribFunc::Normal, VertexAttribType::Float3, 12);
    addComp(0x04u, VertexAttribFunc::Diffuse, colorType, 4);
    addComp(0x08u, VertexAttribFunc::Specular, colorType, 4);
    addComp(0x10u, VertexAttribFunc::TexCoord0, VertexAttribType::Float2, 8);
    addComp(0x20u, VertexAttribFunc::TexCoord1, VertexAttribType::Float2, 8);
    if (sb.attribCount == 0) return;
    if (!HasValidVertexLayout(layout)) return;

    CheckUiPhaseTransition();
    ApplyEffectsBeforeForeground(/*sprites=*/true);
    PrepareSoftDepth();
    ApplyActiveFramebuffer();

    bool hasColor = false;
    bool hasUV1 = false;
    bool hasUV0Z = false;
    if (!BindVertexLayout(layout, &hasColor, &hasUV1, &hasUV0Z)) return;
    DrawPasses("DynQ", clampedQuads, hasColor, hasUV1, hasUV0Z, [&] {
        BindElementArray(quadIbo_);
        gl_.DrawElements(GL_TRIANGLES, static_cast<GLsizei>(clampedQuads * 6), GL_UNSIGNED_INT,
                         nullptr);
    });
}

void UrGLBackend::DrawQuads(std::int32_t firstVertex, std::int32_t numQuads) {
    if (!ready_ || !ShaderHandle() || !quadIbo_ || numQuads <= 0) return;
    if (state_.offscreenTarget && state_.renderTargetCacheId == 0) return;

    const std::int32_t clampedQuads =
        std::min<std::int32_t>(numQuads, static_cast<std::int32_t>(kMaxQuads));
    if (!HasValidVertexLayout(state_.streams)) return;

    CheckUiPhaseTransition();
    ApplyEffectsBeforeForeground(/*sprites=*/true);
    PrepareSoftDepth();
    ApplyActiveFramebuffer();

    bool hasColor = false;
    bool hasUV1 = false;
    bool hasUV0Z = false;
    if (!BindVertexLayout(state_.streams, &hasColor, &hasUV1, &hasUV0Z)) return;
    DrawPasses("Quads", clampedQuads, hasColor, hasUV1, hasUV0Z, [&] {
        BindElementArray(quadIbo_);
        gl_.DrawElementsBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(clampedQuads * 6),
                                   GL_UNSIGNED_INT, nullptr, firstVertex);
    });
}

int UrGLBackend::LockScratch(std::uint8_t** outBuf, int numVerts, int componentSize) {
    if (!outBuf) return 0;
    *outBuf = nullptr;
    if (scratchLocked_ || numVerts <= 0 || componentSize <= 0) return 0;
    constexpr int kMaxVerts = 1 << 18;
    const int granted = std::min(numVerts, kMaxVerts);
    const std::size_t stride = static_cast<std::size_t>(std::max(componentSize, 64));
    if (stride > scratch_.max_size() / static_cast<std::size_t>(granted)) return 0;
    const std::size_t bytes =
        std::max<std::size_t>(static_cast<std::size_t>(granted) * stride, 1 << 16);
    if (scratch_.size() < bytes) scratch_.resize(bytes);
    scratchLocked_ = true;
    *outBuf = scratch_.data();
    return granted;
}

void UrGLBackend::UnlockScratch() {
    scratchLocked_ = false;
}

} // namespace urgl
