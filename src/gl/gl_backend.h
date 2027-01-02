// Platform-independent OpenGL 4.3 Core backend. State is tracked even without a
// context, so the logic can be unit tested headless.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "frame_timing.h"
#include "gl_loader.h"
#include "gl_shaders.h"
#include "gl_types.h"
#include "urgl_config.h"

namespace urgl {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0; // top-left origin, as the engine supplies it
};

struct RenderState {
    Rect viewport;
    Rect mainViewport{};
    int cullMode = 0;
    int zBias = 0;
    std::uint32_t globalColor = 0xffffffffu;
    bool globalColorAfterMaterial = false; // set since SetMaterial: replaces a ColorModifier's tint
    bool offscreenTarget = false;

    Mat4 model = Mat4::Identity();
    Mat4 view = Mat4::Identity();
    Mat4 proj = Mat4::Identity();

    Color4f ambientLight{0.0f, 0.0f, 0.0f, 1.0f};
    bool useDynamicLighting = false;
    bool useStaticLighting = false;
    bool modulateLighting2X = false;
    bool lightingOnly = false;
    bool allowBicubicLightmap = true;
    std::uint64_t lightmapCacheId = 0;
    float lightmapBounds[4]{0.0f, 0.0f, 1.0f, 1.0f};
    std::array<LightDesc, kMaxLights> lights{};
    LitSphere litSphere{}; // for the adapters: stock keeps it in the state it pushes and pops

    FogDesc fog{};
    bool clipPlaneEnabled = false;
    float clipPlane[4]{0.0f, 0.0f, 0.0f, 0.0f};
    Vec3 upDir{0.0f, 0.0f, 1.0f};
    StencilDesc stencil{};
    MaterialDesc material{};

    StreamLayout streams{};
    std::uint64_t indexBufferCacheId = 0;
    GLuint indexBufferHandle = 0;
    bool indexBufferInvalid = false; // a requested index buffer failed: skip indexed draws
    std::int32_t indexSize = 2;
    std::int32_t baseIndex = 0;
    std::int32_t indexBufferByteOffset = 0;

    std::uint64_t renderTargetCacheId = 0;
};

class UrGLBackend {
public:
    using LogFn = void (*)(const char*);
    static constexpr std::size_t kMaxStateDepth = 256;
    static constexpr std::uint32_t kMaxQuads = 65536;

    explicit UrGLBackend(LogFn log = nullptr) : log_(log) {}

    bool Init(GetProcFn getProc);
    // Compile configured effects and active sidecar programs after Init(), with the context current.
    // warmVertexLayouts: AMD drivers also get every vertex layout before the first visible draw.
    void WarmupShaders(bool sidecarsActive, bool warmVertexLayouts = false);
    void WarmupTextureStreaming();
    // Releases GL objects. Call while the context is still current.
    void Shutdown();
    // Drains queued GL debug messages and logs the optional FPS summary (no GL calls).
    void FlushDiagnostics();
    bool Ready() const { return ready_; }
    bool TracingDraws() const { return traceDraws_ && frameCounter_ == traceFrame_; }
    void TraceNote(const char* note) const;
    // To the LogFn of the constructor, or stderr without one.
    void Log(const char* fmt, ...) const;

    // Post-processing settings. They survive Init() and take effect at the next BeginFrame().
    // Stock UT2004 identity is brightness 0.5, contrast 0.5, gamma 1.0.
    void SetColorCorrection(float brightness, float contrast, float gamma);
    void SetMsaaSamples(int samples); // <= 1 disables MSAA
    void SetBloom(bool enable, float threshold, float intensity);
    void SetToneMap(int mode, float exposure); // 0 = off, 1 = ACES, 2 = AgX, 3 = Neutral
    void SetSoftParticles(bool enable, float depth);
    void SetGtao(bool enable, float strength, float radius);
    void SetSsr(bool enable, float strength);
    void SetFxaa(bool enable);
    void SetSharpen(float amount);
    // Clamped to 1..16 and the driver limit; takes effect at the next Init().
    void SetAnisotropy(int level);
    // Mip bias of the mipmapped samplers. Stock UT2004 uses -0.5 (the default), stock UT99 uses 0.
    // Takes effect at the next Init().
    void SetLodBias(float bias) { lodBias_ = bias; }
    void SetSidecarPbr(bool enable) { sidecarPbr_ = enable; }
    bool SidecarPbrEnabled() const { return sidecarPbr_; }
    void SetSidecarDiffuse(bool enable) { sidecarDiffuse_ = enable; }
    bool SidecarDiffuseEnabled() const { return sidecarDiffuse_; }
    void SetMenuPreviewPbr(bool enable);
    bool MenuPreviewPbrEnabled() const { return menuPreviewPbr_; }
    // Alpha-tested and cutout surfaces get MSAA coverage edges instead of a hard discard.
    void SetAlphaToCoverage(bool enable);
    bool SupportsS3tc() const { return hasS3tc_; }
    void SetPom(bool enable, float scale);
    void SetSpecularAA(bool enable);
    void SetSkinScatter(bool enable);
    void SetAmbientIbl(bool enable);
    void SetBicubicLightmaps(bool enable);
    void SetOneXBlending(bool enable) { oneXBlending_ = enable; }
    bool OneXBlending() const { return oneXBlending_; }
    void SetDetailMax(int octaves);
    int DetailMax() const { return detailMax_; }
    // MSAA, bloom, tone mapping, soft particles, anisotropy, sidecar PBR/diffuse, and shading toggles.
    // VSync belongs to the adapter.
    void ApplyConfig(const Config& config);

    // Marks the end of 3D HDR rendering and transitions to the LDR UI/HUD phase (idempotent).
    void BeginUiPhase();
    bool InUiPhase() const { return uiPhase_; }
    bool HasPerspectiveDraw() const { return hasPerspectiveDraw_; }
    // Child scene nodes (e.g. UT99 skyboxes/portals) disable screen-space depth effects.
    void SetAoEligible(bool eligible) { aoEligible_ = eligible; }

    void Resize(int w, int h);
    void BeginFrame(int w, int h);
    void SetViewport(int x, int y, int w, int h);
    void Clear(bool useColor, float r, float g, float b, float a, bool useDepth, float depth,
               bool useStencil, std::uint32_t stencil);
    // Call just before swapping: keeps a copy so ReadPixels works after present.
    void EndFrame();
#if !defined(_WIN32)
    // Size of the game's window in pixels, 0 x 0 if unknown. Both Linux games can cover the
    // screen with their window and still draw a smaller picture. EndFrame() then stretches the
    // finished picture over the whole window, smooth or in hard blocks. ReadPixels() keeps
    // returning the picture in its own size.
    void SetWindowSize(int width, int height, bool smooth);
#endif
    // Clears the default framebuffer to opaque black without advancing frame counters.
    void ClearDefaultFramebufferBlack();
    // out_bgra must hold w*h*4 bytes. flipped=false gives top row first.
    void ReadPixels(int w, int h, std::uint8_t* out_bgra, bool flipped);

    void PushState();
    void PopState();
    RenderState& State() { return state_; }
    const RenderState& State() const { return state_; }
    std::size_t StateDepth() const { return stack_.size() + overflow_; }

    // State setters (all stored in RenderState for PushState/PopState).
    void SetTransform(TransformType type, const Mat4& matrix);
    void SetGlobalColor(const Color4f& color);
    void SetAmbientLight(const Color4f& color);
    void SetLighting(bool useDynamic, bool useStatic, bool modulate2X,
                     std::uint64_t lightmapCacheId, bool lightingOnly,
                     bool allowBicubic = true);
    void SetLightmapBounds(float minU, float minV, float maxU, float maxV);
    void SetLight(int index, const LightDesc& light);
    void SetFog(const FogDesc& fog);
    void SetClipPlane(bool enabled, float x, float y, float z, float w);
    void SetUpVector(const Vec3& up);
    void SetStencil(const StencilDesc& stencil);
    void SetMaterial(const MaterialDesc& material);
    void BindVertexStreams(const StreamLayout& layout);
    void BindIndexBuffer(std::uint64_t cacheId, GLuint handle, std::int32_t indexSize,
                         std::int32_t baseIndex, std::int32_t byteOffset = 0,
                         bool invalid = false);

    // Resource caches keyed by engine CacheId.
    GLuint UploadVertexBuffer(std::uint64_t cacheId, std::int32_t revision, const void* data,
                              std::size_t sizeBytes);
    GLuint UploadDynamicVertexBuffer(const void* data, std::size_t sizeBytes,
                                     std::int32_t* outByteOffset = nullptr);
    GLuint UploadIndexBuffer(std::uint64_t cacheId, std::int32_t revision, const void* data,
                             std::size_t sizeBytes, std::int32_t indexSize);
    GLuint UploadDynamicIndexBuffer(const void* data, std::size_t sizeBytes,
                                    std::int32_t indexSize,
                                    std::int32_t* outByteOffset = nullptr);
    GLuint UploadTexture2D(const TextureUploadDesc& desc);
    enum class StreamResult { Pending, Ready, Failed };
    // Stream one new sidecar texture on the current context. Supply the same description
    // and source contents until Ready, with a budget of at least one base row (one block
    // row for BCn). No source pointers survive a call. Pending textures are invisible.
    StreamResult StreamTexture2D(const TextureUploadDesc& desc, std::size_t byteBudget);
    void CancelStream(); // call on the current context
    bool UpdateTextureRect(std::uint64_t cacheId, std::int32_t x, std::int32_t y,
                           std::int32_t w, std::int32_t h, const void* pixelData);
    GLuint UploadCubemap(const TextureUploadDesc& desc);
    GLuint LookupTexture(std::uint64_t cacheId, bool* outIsCubemap = nullptr) const;
    // A refused upload counts as cached until its retry. The optional flag distinguishes it
    // from a usable texture when the caller needs to preserve its own dirty state.
    bool IsTextureCached(std::uint64_t cacheId, std::int32_t revision,
                         bool* outIsCubemap = nullptr, bool* outUploadDeferred = nullptr) const;
    bool IsBufferCached(std::uint64_t cacheId, std::int32_t revision, bool isIndex,
                        std::size_t minSize = 0) const;
    GLuint LookupBuffer(std::uint64_t cacheId, bool isIndex,
                        std::int32_t* outIndexSize = nullptr) const;
    GLuint QuadIndexBuffer() const { return quadIbo_; }

    bool EnsureRenderTarget(std::uint64_t cacheId, std::int32_t width, std::int32_t height);
    bool SetRenderTarget(std::uint64_t cacheId, std::int32_t width, std::int32_t height);
    void ResolveRenderTarget(std::uint64_t cacheId);

    void FlushResource(std::uint64_t cacheId);
    bool ResourceCached(std::uint64_t cacheId) const;
    void FlushAllResources();

    // Draw entrypoints.
    void DrawPrimitive(PrimitiveType type, std::int32_t firstIndex, std::int32_t numPrimitives,
                       std::int32_t minIndex, std::int32_t maxIndex);
    void DrawDynQuads(std::int32_t numQuads, std::int32_t vertexStride,
                      std::uint32_t componentFlags, bool rgbaColor = false);
    void DrawQuads(std::int32_t firstVertex, std::int32_t numQuads);

    // Scratch memory for the engine's dynamic vertex writes; returns granted vertex count.
    int LockScratch(std::uint8_t** outBuf, int numVerts, int componentSize);
    void UnlockScratch();
    std::size_t ScratchSize() const { return scratch_.size(); }

    int Width() const { return width_; }
    int Height() const { return height_; }
    bool BicubicLightmaps() const { return bicubicLightmaps_; }
    GLuint ShaderHandle(bool mixing = false) const { return stockShader_.For(mixing); }
    GLuint StockSsrShaderHandle(bool mixing = false) const { return stockSsrShader_.For(mixing); }
    GLuint PbrShaderHandle(bool mixing = false) const { return pbrShader_.For(mixing); }
    GLuint PbrSsrShaderHandle(bool mixing = false) const { return pbrSsrShader_.For(mixing); }
    GLuint SoftShaderHandle(bool mixing = false) const { return softShader_.For(mixing); }
    GLuint ActiveProgramHandle() const { return glState_.program; }

private:
    // The surface program comes in five kinds. Each has a twin for materials that mix pictures
    // (NeedsMixing), which is too big to draw everything with. Twins are built together, so that
    // the first mixed material never holds up a running game.
    struct ShaderPair {
        ShaderProgram plain;
        ShaderProgram mixing;
        bool attempted = false;

        GLuint For(bool mixed) const {
            return (mixed && mixing.Handle()) ? mixing.Handle() : plain.Handle();
        }
    };

    struct BufferEntry {
        GLuint handle = 0;
        std::int32_t revision = -1;
        std::size_t size = 0;
        std::int32_t indexSize = 2;
    };

    struct TextureEntry {
        GLuint handle = 0;
        std::int32_t revision = -1;
        std::int32_t width = 0;
        std::int32_t height = 0;
        bool isCubemap = false;
        TexClamp uClamp = TexClamp::Wrap;
        TexClamp vClamp = TexClamp::Wrap;
        TexFormat format = TexFormat::RGBA8;
        int numMips = 0;
        bool immutable = false; // streamed with TexStorage2D
        std::uint64_t retryFrame = 0; // no handle: the driver refused it, wait for this frame
    };

    struct TextureStream {
        std::uint64_t cacheId = 0;
        TextureEntry texture;
        int level = 0;
        std::size_t row = 0; // block row for a compressed texture
        std::size_t lastBuffer = 0;
    };

    struct TextureStagingBuffer {
        GLuint handle = 0;
        GLsync fence = nullptr;
        std::uint8_t* mapped = nullptr;
        bool uploadFence = false; // independent of the sidecar stream
    };

    struct RenderTargetEntry {
        GLuint fbo = 0;
        GLuint colorTex = 0;
        GLuint depthStencilRbo = 0;
        std::int32_t width = 0;
        std::int32_t height = 0;
    };

    struct CachedGLState {
        bool valid = false;
        bool programBound = false;
        GLuint program = 0;
        bool cullEnabled = false;
        GLenum cullFace = 0;
        bool wireframe = false;
        bool depthTestEnabled = false;
        GLenum depthFunc = 0;
        bool depthMask = true;
        bool polyOffsetEnabled = false;
        int zBias = 0;
        bool blendEnabled = false;
        bool blendFuncValid = false;
        bool blend1Disabled = false;
        BlendMode blendMode = BlendMode::Overwrite;
        bool blendHdrScene = false;
        bool colorMask = true;
        bool colorMask1 = true;
        bool stencilEnabled = false;
        StencilDesc stencil{};
        bool clipPlaneEnabled = false;
        bool alphaToCoverage = false;
        std::uint32_t activeTexUnit = 0;
        std::array<GLuint, kTexUnitCount> boundTex2D{}; // indexed by unit
        std::array<GLuint, kMaxTexStages> boundTexCube{}; // indexed by stage
        std::array<GLuint, kTexUnitCount> boundSampler{};
        bool vaoBound = false;
        StreamLayout layout{};
        bool hasColor = false;
        bool hasUV1 = false;
        bool hasUV0Z = false;
        std::uint32_t enabledAttribsMask = 0;
        GLuint boundElementArray = 0;
        bool elementArrayValid = false;
        bool fboValid = false; // cleared by every direct framebuffer bind or delete
        GLuint boundFbo = 0;
    };

    struct SceneTargetConfig {
        int width = 0;
        int height = 0;
        int samples = 0;
        bool hdr = false;
        bool bloom = false;
        bool needDepthTex = false;
        bool needUi = false;
        bool gtao = false;
        bool ssr = false;
        bool needLdr = false;
        bool needGrade = false;

        bool operator==(const SceneTargetConfig& o) const {
            return width == o.width && height == o.height && samples == o.samples &&
                   hdr == o.hdr && bloom == o.bloom && needDepthTex == o.needDepthTex &&
                   needUi == o.needUi && gtao == o.gtao && ssr == o.ssr &&
                   needLdr == o.needLdr && needGrade == o.needGrade;
        }
        bool operator!=(const SceneTargetConfig& o) const { return !(*this == o); }
    };

    // Offscreen scene buffer used instead of FBO 0 when post-processing is needed.
    struct SceneTargets {
        GLuint fbo = 0;
        GLuint colorOnlyFbo = 0;   // COLOR_ATTACHMENT0 only (no gbuf attachment -> no feedback loop)
        GLuint colorRbo = 0;       // multisample color (MSAA only)
        GLuint msaaGbufTex = 0;    // multisample RGB10_A2 gbuf texture (MSAA + SSR only)
        GLuint depthTexMs = 0;     // multisample D24S8 depth texture (MSAA + needDepthTex)
        GLuint depthRbo = 0;
        GLuint resolveFbo = 0;     // MSAA color resolve only
        GLuint gbufResolveFbo = 0; // MSAA single-sample gbuf resolve (MSAA + SSR only)
        GLuint colorTex = 0;       // single-sample color that post passes read
        GLuint gbufTex = 0;        // single-sample RGB10_A2 gbuf (SSR only)
        bool multisampled = false;
        SceneTargetConfig requested{};
        SceneTargetConfig active{};
    };

    struct BloomTargets {
        GLuint fbo[2]{};
        GLuint tex[2]{};
        int width = 0;
        int height = 0;
    };

    // Half-res RG16F ping-pong targets (AO + linear depth) for GTAO + bilateral blur, and two maps
    // of the screen, by blocks and by tiles, that say where a later pass has work to do.
    struct GtaoTargets {
        GLuint fbo[2]{};
        GLuint tex[2]{};
        int width = 0;
        int height = 0;
        GLuint blockFbo = 0;
        GLuint blockTex = 0;
        int blockWidth = 0;
        int blockHeight = 0;
        GLuint markFbo = 0;
        GLuint markTex = 0;
        int markWidth = 0;
        int markHeight = 0;
    };

    // Half-res RGBA16F reflection hit target for SSR.
    struct SsrTarget {
        GLuint fbo = 0;
        GLuint tex = 0;
        int width = 0;
        int height = 0;
    };

    // Full-res RGBA8 scratch target for HUD-protected FXAA / CAS passes.
    struct LdrTarget {
        GLuint fbo = 0;
        GLuint tex = 0;
    };

    // LDR UI/HUD target populated by BeginUiPhase() so HUD never gets bloomed/tonemapped/filtered.
    struct UiTarget {
        GLuint fbo = 0;
        GLuint colorTex = 0;
        GLuint depthRbo = 0;
    };

    // Resolved single-sample D24S8 depth texture read by soft particles, GTAO, and SSR.
    struct DepthResolveTarget {
        GLuint fbo = 0;
        GLuint tex = 0;
    };

    // GTAO/SSR work left for the current depth segment.
    struct SegmentPasses {
        bool gtao = false;
        bool ssr = false;
        bool warmup = false; // run the reflection shaders with an empty scissor
        bool lateOnly = false; // skip pixels that got GTAO in an earlier pass
        explicit operator bool() const { return gtao || ssr; }
    };

    // Lazily allocated scratch targets for non-destructive mid-frame ReadPixels().
    struct ReadbackTargets {
        GLuint hdrFbo = 0;
        GLuint hdrTex = 0;
        GLenum hdrFormat = 0;
        GLuint ldrFbo = 0;
        GLuint ldrTex = 0;
    };

    // Three vertex/index pairs start at 9 MiB total. Larger uploads grow on demand.
    static constexpr std::size_t kDynVboInitialCapacity = 2u * 1024u * 1024u;
    static constexpr std::size_t kDynIboInitialCapacity = 1u * 1024u * 1024u;
    // 0..3 trilinear, 4 linearClamp, 5..8 nearest texel but mipmapped, 9 nearestClamp.
    // 0..3 and 5..8 are ordered by wrap mode: WW/WC/CW/CC.
    static constexpr std::size_t kSamplerCount = 10;
    static constexpr std::uint64_t kUploadRetryFrames = 60;

    bool HasGLExtension(const char* name) const;
    bool InitPipelineObjects();
    void InitSamplers();
    void DestroyPipelineObjects();
    void DestroyCopyTarget();
    GLuint DefaultFramebuffer() const { return (uiPhase_ && ui_.fbo) ? ui_.fbo : scene_.fbo; }
    void PrepareSceneTargets(bool shadersOnly = false);
    bool CreateSceneTargets(const SceneTargetConfig& cfg);
    GLuint CreateColorTexture(int w, int h, GLenum internalFormat, bool nearest = false);
    GLuint CreateDepthTexture(int w, int h);
    void DestroySceneTargets();
    void RestoreDrawState();
    void ClearSceneGbuf();
    void ResolveSceneDepth();
    void RunSegmentPostPasses(GLuint applyFbo, GLuint traceColorTex, bool resolveColorBeforeSsr,
                              const SegmentPasses& passes, const Mat4& proj,
                              bool depthAlreadyResolved = false);
    bool EnsureReadbackHdrTarget(GLenum format);
    bool EnsureReadbackLdrTarget();
    void FlushSegmentEffects(bool endingInDepthClear);
    void ResetSegment();
    bool SegmentEligible() const;
    SegmentPasses PendingSegmentPasses() const;
    void ApplyEffectsBeforeForeground(bool sprites);
    void RunFxaa(GLuint dstFbo, GLuint srcTex);
    void RunCas(GLuint dstFbo, GLuint srcTex);
    void CompositeFromScene(GLuint dstFbo, bool applyGrade, GLuint srcColorTex = 0,
                            bool resolveMsaa = true);
    void GradeTexture(GLuint dstFbo, GLuint srcTex, bool warmup = false); // empty scissor
    void CheckUiPhaseTransition();
    bool HasValidVertexLayout(const StreamLayout& layout) const;
    bool EnsureShaderPair(ShaderPair& pair, bool pbr, bool soft, bool ssr, const char* failure);
    bool HasSsrCaps() const;
    bool EnsureStockSsrShader();
    bool EnsurePbrShader();
    bool EnsurePbrSsrShader();
    bool EnsureSoftShader();
    bool CheckGLErrors(const char* stage); // logs pending errors, true when there were any
    TextureStagingBuffer* IdleTextureStagingBuffer();
    bool InitTextureStagingBuffer(TextureStagingBuffer& buffer);
    void DeleteTextureStagingBuffer(TextureStagingBuffer& buffer);
    StreamResult PollTextureStagingBuffer(TextureStagingBuffer& buffer);
    bool WillUsePbr();
    bool HasWorldScene() const;
    bool DrawsHdrScene() const;
    bool StateDrawsFrom(GLuint buffer) const;
    struct DynamicSlot {
        std::size_t size = 0;
        bool unused = false;
    };
    void PrimeDynamicRing(const std::vector<GLuint>& ring, std::vector<DynamicSlot>& slots,
                          std::size_t capacity);
    bool RotateDynamicRing(std::vector<GLuint>& ring, std::vector<DynamicSlot>& slots,
                           std::size_t& index, std::size_t& capacity, std::size_t sizeBytes);
    bool FillStaticBuffer(BufferEntry& entry, std::int32_t revision, const void* data,
                          std::size_t sizeBytes);
    bool UploadDeferred(const TextureEntry& entry) const;
    bool RejectFailedTexture(std::uint64_t cacheId, GLuint tex, bool isCubemap,
                             bool keepPrevious = false);
    bool IsSoftParticleEligible(bool wantPbr) const;
    void PrepareSoftDepth();
    void DestroyRenderTarget(RenderTargetEntry& rt);
    void ForgetTextureHandle(GLuint handle);
    GLuint LookupTextureInfo(std::uint64_t cacheId, bool* outIsCubemap, int* outSamplerIdx,
                             TexFormat* outFormat = nullptr, bool forSampling = true) const;
    void UpdateMvpFlags();
    void UnbindRenderTargetTexture();
    void ApplyActiveFramebuffer();
    void ApplyViewport();
    void WarmupVertexLayouts();
    void SetDefaultVertexAttributes();
    void ApplyRenderState(bool writeGbuf = false);
    bool UseAlphaToCoverage(const MaterialDesc& mat) const;
    // For passes that draw without ApplyRenderState(): coverage must never reach them.
    void DisableAlphaToCoverage();
    bool BindVertexLayout(const StreamLayout& layout, bool* outHasColor, bool* outHasUV1,
                          bool* outHasUV0Z = nullptr);
    bool BindTexturesAndUniforms(bool hasColor, bool hasUV1, bool hasUV0Z = false);
    std::uint32_t ReadableStages(const MaterialDesc& mat) const;
    template <typename Draw>
    void DrawPasses(const char* kind, int count, bool hasColor, bool hasUV1, bool hasUV0Z,
                    const Draw& draw);
    void BindElementArray(GLuint ibo);
    static void URGL_APIENTRY DebugCallback(GLenum, GLenum, GLuint, GLenum, GLsizei,
                                            const GLchar*, const void*);
    void DrainDebugMessages();
    void CountFrame();
    void LogFpsSummary();

    // The driver may call DebugCallback from its own threads: it only queues.
    static constexpr std::size_t kDebugQueueSize = 64;
    static constexpr unsigned kMaxDebugLogged = 256; // per session
    struct DebugMessage {
        GLuint id = 0;
        char text[256]{};
    };
    std::mutex debugMutex_;
    std::array<DebugMessage, kDebugQueueSize> debugQueue_{};
    std::size_t debugQueued_ = 0;
    unsigned debugLogged_ = 0;

    // URGL_FPS_LOG=1
    bool fpsLog_ = false;
    FrameTiming timing_{};

    // URGL_TRACE_DRAWS=1 (single-frame draw trace on frame URGL_TRACE_FRAME, default 30)
    bool traceDraws_ = false;
    std::uint64_t traceFrame_ = 30;
    std::uint64_t frameCounter_ = 0;
    std::uint32_t traceDrawIndex_ = 0;
    void TraceDraw(const char* kind, int count);

    int anisotropy_ = 8;
    float lodBias_ = -0.5f;
    bool sidecarPbr_ = true;
    bool layoutWarmupRequested_ = false; // once per context
    bool layoutWarmupPending_ = false;
    bool ssrWarmupPending_ = false;
    bool compositeWarmupPending_ = false;
    bool sidecarDiffuse_ = true;
    bool menuPreviewPbr_ = true;
    bool alphaToCoverage_ = false;
    bool pomEnabled_ = false;
    float pomScale_ = 0.035f;
    bool specularAA_ = true;
    bool skinScatter_ = true;
    bool ambientIbl_ = false;
    bool bicubicLightmaps_ = true;
    bool oneXBlending_ = false;
    int detailMax_ = 2;
    bool configApplied_ = false;

    GLApi gl_;
    LogFn log_;
    bool ready_ = false;
    bool debugEnabled_ = false;
    int width_ = 0, height_ = 0;
    GLuint copyFbo_ = 0, copyRbo_ = 0;
    bool presented_ = false;
    bool hasCompletedFrame_ = false;
    bool presentedFromUiFbo_ = false;
#if !defined(_WIN32)
    bool NeedsStretch() const;
    void StretchToWindow();
    int windowWidth_ = 0, windowHeight_ = 0;
    bool smoothStretch_ = true;
#endif

    float brightness_ = 0.5f, contrast_ = 0.5f, gamma_ = 1.0f;
    int msaaSamples_ = 0;
    int maxSamples_ = 0;
    bool bloomEnabled_ = false;
    float bloomThreshold_ = 0.8f, bloomIntensity_ = 0.5f;
    int toneMapMode_ = 0;
    float exposure_ = 1.0f;
    bool softParticles_ = false;
    float softParticleDepth_ = 24.0f;
    bool gtaoEnabled_ = false;
    float gtaoStrength_ = 0.75f;
    float gtaoRadius_ = 24.0f;
    bool ssrEnabled_ = false;
    float ssrStrength_ = 1.0f;
    bool fxaaEnabled_ = false;
    float sharpen_ = 0.0f;
    bool affineMvp_ = true;
    bool finiteMvp_ = true;
    SceneTargets scene_{};
    BloomTargets bloomTargets_{};
    GtaoTargets gtao_{};
    SsrTarget ssr_{};
    LdrTarget ldr_{};
    UiTarget ui_{};
    DepthResolveTarget depthResolve_{};
    DepthResolveTarget appliedDepth_{}; // scene depth at the latest early GTAO pass
    bool keepResolvedDepth_ = false;    // depthResolve_ becomes appliedDepth_ at the next resolve
    ReadbackTargets readback_{};
    PostPrograms post_{};
    GLuint postVao_ = 0;
    bool uiPhase_ = false;
    bool segmentFlushedForUi_ = false;
    bool hasPerspectiveDraw_ = false;
    bool hasMainWorldPerspective_ = false;
    bool hasPreSceneUiDraw_ = false;
    bool hasPerspBounds_ = false;
    int perspMinX_ = 0;
    int perspMinY_ = 0;
    int perspMaxX_ = 0;
    int perspMaxY_ = 0;
    std::size_t minPerspectiveDepth_ = kMaxStateDepth + 1;
    bool softDepthValid_ = false;
    bool aoEligible_ = true;
    bool segmentHasPerspective_ = false;
    bool segmentHadAoEligible_ = false;
    bool segmentFullViewport_ = true;
    bool segmentHasIneligible_ = false;
    bool segmentProjMismatch_ = false;
    bool segmentHasSsrCandidate_ = false;
    bool segmentPendingSolid_ = false; // solid draws since the latest early pass
    int segmentEarlyPasses_ = 0;       // passes run before see-through draws
    Vec3 segmentDrawEye_{};            // camera of the latest perspective draw
    bool gbufDirty_ = false;
    bool sceneColorResolved_ = false;
    Mat4 segmentProj_ = Mat4::Identity();
    Vec3 segmentEye_{};
    bool hasFrameEye_ = false;
    bool hasS3tc_ = false;
    Vec3 frameEye_{};
    bool hasLastWorldEye_ = false;
    Vec3 lastWorldEye_{};
    // Last configuration that could not be created, so it is not retried every frame.
    bool sceneFailed_ = false;
    SceneTargetConfig failedConfig_{};

    ShaderPair stockShader_;
    ShaderPair stockSsrShader_;
    ShaderPair pbrShader_;
    ShaderPair pbrSsrShader_;
    ShaderPair softShader_;
    GLuint vao_ = 0;
    // Dynamic ring slots: kRingSlots to start with, plus one whenever saved states pin them all.
    static constexpr int kRingSlots = 3;
    std::vector<GLuint> dynVbo_;
    std::vector<DynamicSlot> dynVboSlots_;
    std::size_t dynVboIndex_ = 0;
    std::size_t dynVboCapacity_ = 0;
    std::size_t dynVboOffset_ = 0;
    std::int32_t lastDynVboOffset_ = 0;
    bool dynVboLegacyPending_ = false;
    bool trimDynamicRings_ = false;
    std::vector<GLuint> dynIbo_;
    std::vector<DynamicSlot> dynIboSlots_;
    std::size_t dynIboIndex_ = 0;
    std::size_t dynIboCapacity_ = 0;
    std::size_t dynIboOffset_ = 0;
    std::int32_t lastDynIboOffset_ = 0;
    bool dynIboLegacyPending_ = false;
    GLuint quadIbo_ = 0;
    GLuint whiteTex2D_ = 0;
    GLuint blackCubemap_ = 0;
    std::array<GLuint, kSamplerCount> samplers_{};
    GLuint uboViewFog_ = 0;
    GLuint uboObjectLight_ = 0;
    GLuint uboMaterial_ = 0;

    bool viewFogDirty_ = true;
    bool objectLightDirty_ = true;
    bool materialDirty_ = true;
    // Which part of a Shader with an Opacity the current draw puts on screen (DrawPasses).
    enum class ShaderPass : std::uint8_t { Surface, SelfIllum, Specular };
    ShaderPass shaderPass_ = ShaderPass::Surface;
    bool viewFogUploaded_ = false;
    bool objectLightUploaded_ = false;
    bool materialUploaded_ = false;
    ViewFogUBO lastViewFog_{};
    ObjectLightUBO lastObjectLight_{};
    MaterialUBO lastMaterial_{};
    CachedGLState glState_{};

    std::unordered_map<std::uint64_t, BufferEntry> vboCache_;
    std::unordered_map<std::uint64_t, BufferEntry> iboCache_;
    std::unordered_map<std::uint64_t, TextureEntry> texCache_;
    TextureStream textureStream_;
    std::array<TextureStagingBuffer, 3> textureStagingBuffers_{};
    bool textureStagingWarmupAttempted_ = false;
    bool usePersistentTextureStaging_ = false;
    std::unordered_map<std::uint64_t, RenderTargetEntry> rtCache_;

    RenderState state_;
    std::vector<RenderState> stack_;
    std::size_t overflow_ = 0;
    std::vector<std::uint8_t> scratch_;
    bool scratchLocked_ = false;
};

} // namespace urgl
