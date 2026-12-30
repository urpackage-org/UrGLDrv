// UrGLDrv.UrGLRenderDevice for retail UT2004 v3369, Windows x86.
//
// The URenderDevice vtables exported by Engine.dll are cloned and the device slots replaced.
// A __fastcall free function with a dummy second argument is call-compatible with a
// __thiscall member function: this in ECX, the rest on the stack, callee cleans up.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "../../../include/ue2_abi_3369_win32.h"
#include "../../gl/gl_backend.h"
#include "../device_lifetime.h"
#include "../linux_3374/material_translate.h"
#include "win32_mode_select.h"
#include "win32_platform.h"

extern "C" {
__declspec(dllexport) wchar_t GPackage[] = L"UrGLDrv";
__declspec(dllexport) void* autoclassUUrGLRenderDevice = nullptr;
}

namespace {

using urgl_win32::gImports;

void Log(const char* message) {
    FOutputDevice* out = gImports.log ? *gImports.log : nullptr;
    if (!out || !gImports.logf) {
        urgl_win32::DebugOut(message);
        return;
    }
    TCHAR wide[1024];
    urgl_win32::Utf8ToWide(message, wide, 1024);
    gImports.logf(out, L"%s", wide);
}

// --- render interface -------------------------------------------------------
urgl::Color4f ToColor4f(FColor c) {
    return {c.R / 255.0f, c.G / 255.0f, c.B / 255.0f, c.A / 255.0f};
}

std::uint16_t ComponentByteSize(INT type) {
    switch (type) {
    case CT_Float4: return 16;
    case CT_Float3: return 12;
    case CT_Float2: return 8;
    case CT_Float1: return 4;
    case CT_Color: return 4;
    default: return 0;
    }
}

void AdvanceStreamTexCoords(FVertexStream* stream, int& nextTexCoord) {
    FVertexComponent comps[16]{};
    const INT count = std::min<INT>(stream->GetComponents(comps), 16);
    for (INT i = 0; i < count; ++i) {
        if (ComponentByteSize(comps[i].Type) == 0) continue;
        if (comps[i].Function >= FVF_TexCoord0 && comps[i].Function <= FVF_TexCoord7 &&
            nextTexCoord < 8) {
            ++nextTexCoord;
        }
    }
}

void FillStreamBinding(urgl::StreamBinding& sb, FVertexStream* stream, std::uint64_t cacheId,
                       urgl::GLuint vbo, bool rgbaColor, int& nextTexCoord) {
    sb = urgl::StreamBinding{};
    sb.cacheId = cacheId;
    sb.vbo = vbo;
    sb.stride = stream->GetStride();
    sb.baseOffset = 0;

    FVertexComponent comps[16]{};
    const INT count = std::min<INT>(stream->GetComponents(comps), 16);
    std::uint16_t offset = 0;
    for (INT i = 0; i < count; ++i) {
        const std::uint16_t sz = ComponentByteSize(comps[i].Type);
        if (sz == 0) continue;
        INT func = comps[i].Function;
        if (func >= FVF_TexCoord0 && func <= FVF_TexCoord7) {
            if (nextTexCoord >= 8) {
                offset = static_cast<std::uint16_t>(offset + sz);
                continue;
            }
            func = FVF_TexCoord0 + nextTexCoord++;
        }
        const std::uint8_t type =
            (comps[i].Type == CT_Color && rgbaColor)
                ? static_cast<std::uint8_t>(urgl::VertexAttribType::ColorRGBA)
                : static_cast<std::uint8_t>(comps[i].Type);
        if (func >= 0 && func < static_cast<INT>(urgl::kMaxVertexAttribs) &&
            sb.attribCount < urgl::kMaxVertexAttribs) {
            sb.attribs[sb.attribCount++] = {
                static_cast<std::uint8_t>(func),
                type,
                offset,
            };
        }
        offset = static_cast<std::uint16_t>(offset + sz);
    }
}

class FUrGLRenderInterface final : public FRenderInterface {
public:
    FUrGLRenderInterface(urgl::UrGLBackend& backend, urgl::SidecarStore& sidecars)
        : B(backend), Sidecars(sidecars) {}

    void SetCurrentViewport(UViewport* viewport) { currentViewport = viewport; }
    void SetDetailTextures(bool on) { detailTextures = on; }

    void PushState() override { B.PushState(); }
    void PopState() override { B.PopState(); }
    UBOOL SetRenderTarget(FRenderTarget* Target) override {
        if (!Target) return B.SetRenderTarget(0, 0, 0) ? 1 : 0;
        return B.SetRenderTarget(static_cast<std::uint64_t>(Target->GetCacheId()),
                                 Target->GetWidth(), Target->GetHeight())
                   ? 1
                   : 0;
    }
    void SetViewport(INT X, INT Y, INT Width, INT Height) override {
        B.SetViewport(X, Y, Width, Height);
    }
    void Clear(UBOOL UseColor, FColor C, UBOOL UseDepth, FLOAT Depth, UBOOL UseStencil,
               DWORD Stencil) override {
        B.Clear(UseColor != 0, C.R / 255.f, C.G / 255.f, C.B / 255.f, C.A / 255.f,
                UseDepth != 0, Depth, UseStencil != 0, Stencil);
    }
    void PushHit(const BYTE*, INT) override {}
    void PopHit(INT, UBOOL) override {}
    void SetCullMode(ECullMode Mode) override { B.State().cullMode = Mode; }
    void SetAmbientLight(FColor C) override { B.SetAmbientLight(ToColor4f(C)); }
    void EnableLighting(UBOOL UseDynamic, UBOOL UseStatic, UBOOL Modulate2X,
                        FBaseTexture* LightmapTexture, UBOOL LightingOnly,
                        FSphere LitSphere) override {
        std::uint64_t lmCacheId = 0;
        if (LightmapTexture) {
            const urgl_linux::CachedTexRef ref =
                urgl_linux::CacheBaseTexture(B, LightmapTexture);
            if (ref.valid && !ref.isCubemap) lmCacheId = ref.cacheId;
        }
        // UE2 packs multiple BSP surface lightmaps into shared 512x512 atlases without per-chart
        // UV bounds, so disable 4-tap bicubic filtering on UT2004 lightmaps to avoid atlas bleed.
        B.SetLighting(UseDynamic != 0, UseStatic != 0, Modulate2X != 0, lmCacheId,
                      LightingOnly != 0, false);
        B.State().litSphere = {{LitSphere.X, LitSphere.Y, LitSphere.Z}, LitSphere.W};
    }
    void SetLight(INT LightIndex, FDynamicLight* Light, FLOAT Scale) override {
        B.SetLight(LightIndex, urgl_linux::TranslateLight(Light, Scale, B.State().litSphere));
    }
    void SetNPatchTesselation(FLOAT) override {}
    void SetDistanceFog(UBOOL Enable, FLOAT FogStart, FLOAT FogEnd, FColor C) override {
        B.SetFog({Enable != 0, FogStart, FogEnd, ToColor4f(C)});
    }
    void SetGlobalColor(FColor C) override { B.SetGlobalColor(ToColor4f(C)); }
    void SetTransform(ETransformType Type, const FMatrix& Matrix) override {
        static_assert(sizeof(FMatrix) == sizeof(urgl::Mat4::m));
        urgl::Mat4 m{};
        std::memcpy(m.m, &Matrix, sizeof(m.m));
        B.SetTransform(static_cast<urgl::TransformType>(Type), m);
    }
    void SetMaterial(UMaterial* Material, FString*, UMaterial**, INT* NumPasses) override {
        const float timeSeconds = ViewportTimeSeconds(currentViewport);
        const urgl::MaterialDesc desc = urgl_linux::TranslateMaterial(
            B, Sidecars, Material, currentViewport, timeSeconds, B.State().lightingOnly,
            detailTextures);
        B.SetMaterial(desc);
        if (NumPasses) *NumPasses = 1;
    }
    void SetStencilOp(ECompareFunction Test, DWORD Ref, DWORD Mask, EStencilOp FailOp,
                      EStencilOp ZFailOp, EStencilOp PassOp, DWORD WriteMask) override {
        B.SetStencil({static_cast<std::int32_t>(Test), Ref, Mask,
                      static_cast<std::int32_t>(FailOp), static_cast<std::int32_t>(ZFailOp),
                      static_cast<std::int32_t>(PassOp), WriteMask});
    }
    void SetPrecacheMode(EPrecacheMode) override {}
    void SetZBias(INT ZBias) override { B.State().zBias = ZBias; }
    INT SetVertexStreams(EVertexShader, FVertexStream** Streams, INT NumStreams) override {
        urgl::StreamLayout layout{};
        if (Streams && NumStreams > 0) {
            const INT count = std::min<INT>(NumStreams, static_cast<INT>(urgl::kMaxVertexStreams));
            int nextTexCoord = 0;
            for (INT i = 0; i < count; ++i) {
                FVertexStream* stream = Streams[i];
                if (!stream) continue;
                const std::uint64_t cacheId = static_cast<std::uint64_t>(stream->GetCacheId());
                const std::int32_t revision = stream->GetRevision();
                const INT sizeBytes = stream->GetSize();
                if (!cacheId || sizeBytes <= 0) {
                    AdvanceStreamTexCoords(stream, nextTexCoord);
                    continue;
                }

                urgl::GLuint vbo = 0;
                if (B.IsBufferCached(cacheId, revision, false,
                                     static_cast<std::size_t>(sizeBytes))) {
                    vbo = B.LookupBuffer(cacheId, false);
                } else {
                    void* raw = nullptr;
                    stream->GetRawStreamData(&raw, 0);
                    if (!raw) {
                        streamScratch_.resize(static_cast<std::size_t>(sizeBytes));
                        stream->GetStreamData(streamScratch_.data());
                        raw = streamScratch_.data();
                    }
                    vbo = B.UploadVertexBuffer(cacheId, revision, raw,
                                               static_cast<std::size_t>(sizeBytes));
                }
                if (vbo) {
                    FillStreamBinding(layout.streams[layout.streamCount++], stream, cacheId, vbo,
                                      stream->HintDynamic() != 0, nextTexCoord);
                } else {
                    AdvanceStreamTexCoords(stream, nextTexCoord);
                }
            }
        }
        B.BindVertexStreams(layout);
        return 0;
    }
    INT SetDynamicStream(EVertexShader, FVertexStream* Stream) override {
        urgl::StreamLayout layout{};
        if (Stream) {
            const INT sizeBytes = Stream->GetSize();
            if (sizeBytes > 0) {
                void* raw = nullptr;
                Stream->GetRawStreamData(&raw, 0);
                if (!raw) {
                    streamScratch_.resize(static_cast<std::size_t>(sizeBytes));
                    Stream->GetStreamData(streamScratch_.data());
                    raw = streamScratch_.data();
                }
                std::int32_t byteOffset = 0;
                const urgl::GLuint vbo = B.UploadDynamicVertexBuffer(
                    raw, static_cast<std::size_t>(sizeBytes), &byteOffset);
                if (vbo) {
                    int nextTexCoord = 0;
                    FillStreamBinding(layout.streams[0], Stream, 0, vbo, true, nextTexCoord);
                    layout.streams[0].baseOffset = byteOffset;
                    layout.streamCount = 1;
                }
            }
        }
        B.BindVertexStreams(layout);
        return 0;
    }
    INT SetIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex) override {
        if (!IndexBuffer) {
            B.BindIndexBuffer(0, 0, 2, BaseIndex, 0, false); // intentionally non-indexed
            return 0;
        }
        const std::uint64_t cacheId = static_cast<std::uint64_t>(IndexBuffer->GetCacheId());
        const std::int32_t revision = IndexBuffer->GetRevision();
        const INT sizeBytes = IndexBuffer->GetSize();
        const INT indexSize = (IndexBuffer->GetIndexSize() == 4) ? 4 : 2;
        if (!cacheId || sizeBytes <= 0) {
            B.BindIndexBuffer(0, 0, 2, BaseIndex, 0, true); // suppresses the broken draw
            return 0;
        }

        urgl::GLuint ibo = 0;
        std::int32_t cachedIndexSize = 2;
        if (B.IsBufferCached(cacheId, revision, true, static_cast<std::size_t>(sizeBytes))) {
            const urgl::GLuint candidate = B.LookupBuffer(cacheId, true, &cachedIndexSize);
            if (candidate && cachedIndexSize == indexSize) ibo = candidate;
        }
        if (!ibo) {
            indexScratch_.resize(static_cast<std::size_t>(sizeBytes));
            IndexBuffer->GetContents(indexScratch_.data());
            ibo = B.UploadIndexBuffer(cacheId, revision, indexScratch_.data(),
                                      static_cast<std::size_t>(sizeBytes), indexSize);
        }
        B.BindIndexBuffer(ibo ? cacheId : 0, ibo, ibo ? indexSize : 2, BaseIndex, 0, ibo == 0);
        return 0;
    }
    INT SetDynamicIndexBuffer(FIndexBuffer* IndexBuffer, INT BaseIndex) override {
        if (!IndexBuffer) {
            B.BindIndexBuffer(0, 0, 2, BaseIndex, 0, false); // intentionally non-indexed
            return 0;
        }
        const INT sizeBytes = IndexBuffer->GetSize();
        const INT indexSize = (IndexBuffer->GetIndexSize() == 4) ? 4 : 2;
        if (sizeBytes <= 0) {
            B.BindIndexBuffer(0, 0, 2, BaseIndex, 0, true); // suppresses the broken draw
            return 0;
        }
        indexScratch_.resize(static_cast<std::size_t>(sizeBytes));
        IndexBuffer->GetContents(indexScratch_.data());
        std::int32_t byteOffset = 0;
        const urgl::GLuint ibo = B.UploadDynamicIndexBuffer(
            indexScratch_.data(), static_cast<std::size_t>(sizeBytes), indexSize, &byteOffset);
        B.BindIndexBuffer(0, ibo, ibo ? indexSize : 2, BaseIndex, byteOffset, ibo == 0);
        return 0;
    }
    void DrawPrimitive(EPrimitiveType PrimitiveType, INT FirstIndex, INT NumPrimitives,
                       INT MinIndex, INT MaxIndex) override {
        B.DrawPrimitive(static_cast<urgl::PrimitiveType>(PrimitiveType), FirstIndex, NumPrimitives,
                        MinIndex, MaxIndex);
    }
    void PixoSetHint(DWORD) override {}
    void PixoResetHint(DWORD) override {}
    FRenderTarget* PixoCreateTexture(FRenderTarget*, UBOOL) override { return nullptr; }
    INT LockDynBuffer(BYTE** Out, INT NumVerts, INT ComponentSize, DWORD ComponentFlags) override {
        const INT granted = B.LockScratch(Out, NumVerts, ComponentSize);
        if (granted > 0) { // a rejected lock must not change the active format
            dynStride = ComponentSize;
            dynFlags = ComponentFlags;
        }
        return granted;
    }
    INT UnlockDynBuffer() override {
        B.UnlockScratch();
        return 1;
    }
    void DrawDynQuads(INT NumPrimitives) override {
        B.DrawDynQuads(NumPrimitives, dynStride, dynFlags, true);
    }
    void DrawQuads(INT FirstVertex, INT NumPrimitives) override {
        B.DrawQuads(FirstVertex, NumPrimitives);
    }

private:
    urgl::UrGLBackend& B;
    urgl::SidecarStore& Sidecars;
    UViewport* currentViewport = nullptr;
    bool detailTextures = true;
    INT dynStride = 0;
    DWORD dynFlags = 0;
    std::vector<std::uint8_t> streamScratch_;
    std::vector<std::uint8_t> indexScratch_;
};

// --- device -----------------------------------------------------------------
struct DeviceState {
    DeviceState() {
        backend.ApplyConfig(config);
        sidecars.SetPbrEnabled(config.sidecarPbr);
        sidecars.SetDiffuseEnabled(config.sidecarDiffuse);
        sidecars.SetHeightEnabled(config.pom);
    }

    urgl::Config config = urgl::LoadConfig(&Log);
    urgl::UrGLBackend backend{&Log};
    urgl::SidecarStore sidecars{&Log};
    FUrGLRenderInterface renderInterface{backend, sidecars};
    urgl_win32::WglContext gl;
    bool hasMode = false;
    urgl_win32::ContextRecovery recovery;
    bool fullscreen = false;
    // Invalidations that arrived while the context could not be bound.
    bool pendingFlushAll = false;
    std::vector<std::uint64_t> pendingFlushIds;
    FRenderCaps caps = kRenderCaps;
};

constexpr std::size_t kMaxPendingFlushIds = 256;

void ClearPendingFlushes(DeviceState& s) {
    s.pendingFlushAll = false;
    s.pendingFlushIds.clear();
}

void DeferFlushAll(DeviceState& s) {
    if (!s.backend.Ready()) return;
    s.pendingFlushAll = true;
    s.pendingFlushIds.clear();
}

void DeferFlushResource(DeviceState& s, std::uint64_t cacheId) {
    if (!s.backend.Ready() || s.pendingFlushAll) return;
    if (s.pendingFlushIds.size() >= kMaxPendingFlushIds) {
        DeferFlushAll(s);
        return;
    }
    s.pendingFlushIds.push_back(cacheId);
}

// The context must be current.
void ReplayPendingFlushes(DeviceState& s) {
    if (s.pendingFlushAll) {
        s.backend.FlushAllResources();
        s.sidecars.Clear();
        urgl_linux::ClearTextureAnalysis();
    } else {
        for (const std::uint64_t cacheId : s.pendingFlushIds) s.backend.FlushResource(cacheId);
    }
    ClearPendingFlushes(s);
}

enum class DevicePhase { Active, Exiting, Destroyed };

struct UUrGLRenderDevice : URenderDevice {
    DeviceState* Device;
    DevicePhase phase; // private tail, registered with the engine via sizeof below
};
static_assert(sizeof(UUrGLRenderDevice) == 0xc4);

using DeviceCall = urgl::DeviceCall<UUrGLRenderDevice, DeviceState>;

DeviceState* StateOf(UUrGLRenderDevice* self) {
    if (!self || self->phase != DevicePhase::Active) return nullptr;
    if (!self->Device) self->Device = new DeviceState();
    return self->Device;
}

int ViewportInt(UViewport* viewport, std::size_t offset) {
    return ReadOffset<INT>(viewport, offset);
}

void* ViewportWindow(UViewport* viewport) {
    using Fn = void*(__thiscall*)(UViewport*);
    return reinterpret_cast<Fn>(VTableSlot(viewport, kViewportGetWindowSlot))(viewport);
}

// Only logs a failure: a shifted picture is better than a game that does not start.
void CoverScreen(UViewport* viewport, const DeviceCall& call) {
    void* window = ViewportWindow(viewport);
    if (call.Cancelled()) return;
    if (!urgl_win32::CoverScreen(window,
                                 ViewportInt(viewport, kViewportSizeXOffset),
                                 ViewportInt(viewport, kViewportSizeYOffset), true)) {
        Log("UrGLDrv: the fullscreen window does not cover the screen");
    }
}

void ApplySwapInterval(DeviceState& s) { s.gl.SetSwapInterval(s.config.vsync ? 1 : 0); }

// Keeps the context, moving it to a new window if needed; rebuilds only when that fails.
bool EnsureContext(DeviceState& s, void* window) {
    if (s.gl.HasContext()) {
        if (s.gl.MakeCurrent(window)) return true;
        if (s.gl.Rebind(window)) {
            ApplySwapInterval(s);
            return true;
        }
        s.backend.Init(nullptr); // forgets every handle without calling GL
        s.sidecars.Clear();
        urgl_linux::ClearTextureAnalysis();
        ClearPendingFlushes(s);
        s.gl.Destroy();
    }
    bool ok = false;
    try {
        ok = s.gl.Create(window, &Log) && s.backend.Init(&urgl_win32::GetGLProc);
        if (ok) {
            const bool warmupPbr = s.backend.SidecarPbrEnabled();
            const bool streamSidecars = s.config.streamSidecars &&
                (warmupPbr || s.backend.SidecarDiffuseEnabled());
            const bool sidecarsActive = (warmupPbr || streamSidecars) && s.sidecars.Active();
            s.backend.WarmupShaders(warmupPbr && sidecarsActive, /*warmVertexLayouts=*/true);
            if (streamSidecars && sidecarsActive) s.backend.WarmupTextureStreaming();
        }
    } catch (...) { // most likely out of memory
        Log(ok ? "UrGLDrv: exception while preparing shaders"
               : "UrGLDrv: exception while setting up OpenGL");
    }
    if (!ok) {
        s.gl.Destroy(); // or the next Lock would take it for a working one
        return false;
    }
    ApplySwapInterval(s);
    return true;
}

// Binds the context for work outside SetRes/Lock; never creates one.
bool BindContext(DeviceState& s, UViewport* viewport, const DeviceCall& call) {
    if (!viewport || !s.gl.HasContext()) return false;
    void* window = ViewportWindow(viewport);
    return !call.Cancelled() && window && s.gl.MakeCurrent(window) && !call.Cancelled();
}

void SetRenderDeviceCaps(UUrGLRenderDevice* self, bool hasGl) {
    // Match Win32 OpenGLDrv.dll Init/SetRes so Engine enables cubemaps and FBO shadows.
    const UBOOL yes = 1;
    const UBOOL glCap = hasGl ? 1 : 0;
    WriteOffset<UBOOL>(self, kRenderDeviceSupportsCubemapsOffset, yes);
    WriteOffset<UBOOL>(self, kRenderDeviceSupportsZTrickOffset, yes);
    WriteOffset<UBOOL>(self, kRenderDeviceSupportsRenderTargetsOffset, glCap);
    WriteOffset<UBOOL>(self, kRenderDeviceSupportsAuxRenderTargetsOffset, glCap);
}

void CleanupDetachedDevice(UUrGLRenderDevice* self, DeviceState* state) {
    std::unique_ptr<DeviceState> s(state);
    s->hasMode = false;
    s->renderInterface.SetCurrentViewport(nullptr);
    if (s->gl.HasContext()) {
        // The window may be gone already; then the handles die with the context.
        if (s->gl.MakeCurrent()) s->backend.Shutdown();
        else {
            s->backend.FlushDiagnostics();
            s->backend.Init(nullptr);
        }
    } else {
        s->backend.FlushDiagnostics();
    }
    s->sidecars.Clear();
    urgl_linux::ClearTextureAnalysis();
    s->gl.Destroy();
    (void)urgl_win32::RestoreFullscreenMode(s.get(), &Log, /*releaseOwnerOnFailure=*/true);
    s.reset();
    // Exit permits a later Init. Destroy and the deleting destructor are final.
    if (DeviceCall::OwnerAlive(self) && self->phase == DevicePhase::Exiting) {
        self->phase = DevicePhase::Active;
    }
}

void CleanupDevice(UUrGLRenderDevice* self) {
    if (!self || !self->Device) return;
    DeviceState* s = self->Device;
    // Detach before entering SDL/WGL. SetRes may still be inside an engine callback.
    self->Device = nullptr;
    if (self->phase == DevicePhase::Active) self->phase = DevicePhase::Exiting;
    WriteOffset<UBOOL>(self, kRenderDevicePrecacheOnFlipOffset, 0);
    SetRenderDeviceCaps(self, false);
    DeviceCall::DeferCleanup(self, s, &CleanupDetachedDevice);
}

// --- URenderDevice slots ----------------------------------------------------
// Options the engine itself reads from this device; they come from the game's own INI.
void LogEngineOptions(UUrGLRenderDevice* self) {
    char line[128];
    std::snprintf(line, sizeof(line),
                  "UrGLDrv: HighDetailActors=%d SuperHighDetailActors=%d DetailTextures=%d",
                  ReadOffset<UBOOL>(self, kRenderDeviceHighDetailActorsOffset) != 0,
                  ReadOffset<UBOOL>(self, kRenderDeviceSuperHighDetailActorsOffset) != 0,
                  ReadOffset<UBOOL>(self, kRenderDeviceDetailTexturesOffset) != 0);
    Log(line);
}

UBOOL __fastcall DeviceInit(UUrGLRenderDevice* self, void*) {
    // A new device can reuse the address of one still unwinding from Exit.
    if (!self || DeviceCall::Active(self)) return 0;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState* s = StateOf(self);
    if (!s) return 0;
    if (!s->hasMode) SetRenderDeviceCaps(self, false);
    Log("UrGLDrv: Init (v3369 Win32: OpenGL 4.3+ Core draw pipeline)");
    if (call.Cancelled()) return 0;
    LogEngineOptions(self);
    return call.Cancelled() ? 0 : 1;
}

UBOOL __fastcall DeviceSetRes(UUrGLRenderDevice* self, void*, UViewport* viewport, INT newX,
                              INT newY, UBOOL fullscreen, INT /*colorBytes*/, UBOOL saveSize) {
    if (!viewport || DeviceCall::Active(self)) return 0;
    urgl_win32::OpenGLFlags engineFlags(gImports.isOpenGL, gImports.isPixomatic);
    DeviceCall call(self, &CleanupDetachedDevice);
    urgl_win32::FullscreenSnapshot prevFullscreen{};
    DeviceState* devicePtr = nullptr;
    bool displayChanged = false;
    urgl_win32::ViewportRollback previous{};
    const auto resize = [viewport, &previous, &call](bool full, int x, int y, int save) {
        using ResizeFn = INT(__thiscall*)(UViewport*, DWORD, INT, INT, INT);
        if (!reinterpret_cast<ResizeFn>(VTableSlot(viewport, kViewportResizeSlot))(
                viewport, kBlitOpenGL | (full ? kBlitFullscreen : 0u), x, y, save)) {
            return false;
        }
        if (call.Cancelled()) return false;
        previous.resized = true;
        if (full) CoverScreen(viewport, call);
        return !call.Cancelled();
    };
    const auto rollback = [&]() {
        if (!devicePtr || call.Cancelled()) return;
        try {
            const bool restored = !displayChanged ||
                urgl_win32::RollbackFullscreenState(devicePtr, prevFullscreen, &Log);
            if (call.Cancelled()) return;
            if (!previous.Restore(restored, resize, devicePtr->fullscreen) && !call.Cancelled()) {
                Log("UrGLDrv: could not restore the previous viewport size");
            }
        } catch (...) {
            Log("UrGLDrv: exception during SetRes rollback");
        }
    };
    try {
        devicePtr = StateOf(self);
        if (!devicePtr || call.Cancelled()) return 0;
        DeviceState& s = *devicePtr;
        previous = {ViewportInt(viewport, kViewportSizeXOffset),
                    ViewportInt(viewport, kViewportSizeYOffset), s.hasMode, s.fullscreen, saveSize};

        // As the stock driver does, the display mode is ours to change, not WinDrv's.
        prevFullscreen = urgl_win32::SaveFullscreenState();
        if (fullscreen) {
            const bool applied =
                urgl_win32::ApplyFullscreenMode(&s, newX, newY, 32, &newX, &newY, &Log);
            if (call.Cancelled()) return 0;
            if (applied) {
                displayChanged = true;
            } else {
                Log("UrGLDrv: display mode not available, using the desktop resolution");
                if (call.Cancelled()) return 0;
                if (!urgl_win32::RestoreFullscreenMode(&s, &Log) || call.Cancelled()) return 0;
                urgl_win32::DesktopSize(&newX, &newY);
                if (call.Cancelled()) return 0;
                displayChanged = (prevFullscreen.owner == &s);
            }
        } else {
            if (!urgl_win32::RestoreFullscreenMode(&s, &Log) || call.Cancelled()) return 0;
            displayChanged = (prevFullscreen.owner == &s);
        }

        const bool resized = resize(fullscreen != 0, newX, newY, saveSize);
        if (call.Cancelled()) return 0;
        if (!resized) {
            Log("UrGLDrv: ResizeViewport returned 0");
            rollback();
            return 0;
        }

        void* window = ViewportWindow(viewport);
        if (call.Cancelled()) return 0;
        const bool ready = window && EnsureContext(s, window);
        if (call.Cancelled()) return 0;
        if (!ready) {
            Log(window ? "UrGLDrv: SetRes failed" : "UrGLDrv: viewport has no window");
            if (call.Cancelled()) return 0;
            if (!s.gl.HasContext()) SetRenderDeviceCaps(self, false);
            rollback();
            return 0;
        }
        s.backend.Resize(ViewportInt(viewport, kViewportSizeXOffset),
                         ViewportInt(viewport, kViewportSizeYOffset));
        if (call.Cancelled()) return 0;
        // Ask the engine for its material and static mesh passes before the first present.
        if (!s.hasMode) WriteOffset<UBOOL>(self, kRenderDevicePrecacheOnFlipOffset, 1);
        s.hasMode = true;
        s.recovery = {};
        s.fullscreen = fullscreen != 0;
        SetRenderDeviceCaps(self, true);
        engineFlags.Keep();
        return 1;
    } catch (...) {
        Log("UrGLDrv: exception during SetRes");
        rollback();
        return 0;
    }
}

void __fastcall DeviceExit(UUrGLRenderDevice* self, void*, UViewport*) { CleanupDevice(self); }

constexpr int kDeletingDtorSlot = 3;
using DeletingDtorFn = void* (__thiscall*)(UUrGLRenderDevice*, unsigned);
DeletingDtorFn gBaseDeletingDtor = nullptr;

void* __fastcall DeviceDeletingDtor(UUrGLRenderDevice* self, void*, unsigned flags) {
    self->phase = DevicePhase::Destroyed;
    return urgl_win32::DeleteRenderDevice(self, flags, [](UUrGLRenderDevice* device) {
        CleanupDevice(device);
        DeviceCall::ForgetOwner(device);
    }, gBaseDeletingDtor);
}

using DestroyFn = void(__thiscall*)(UUrGLRenderDevice*);
DestroyFn gBaseDestroy = nullptr;

void __fastcall DeviceDestroy(UUrGLRenderDevice* self, void*) {
    self->phase = DevicePhase::Destroyed;
    CleanupDevice(self);
    if (gBaseDestroy) gBaseDestroy(self);
}

void __fastcall DeviceFlush(UUrGLRenderDevice* self, void*, UViewport*) {
    if (!self || !self->Device) return;
    DeviceState& s = *self->Device;
    // The stock OpenGL driver requests another pass after a full cache flush.
    if (s.hasMode) WriteOffset<UBOOL>(self, kRenderDevicePrecacheOnFlipOffset, 1);
    if (s.gl.MakeCurrent()) {
        s.backend.FlushAllResources();
        ClearPendingFlushes(s); // covered by the full flush
    } else {
        DeferFlushAll(s);
    }
    s.sidecars.Clear(); // also rescans TexturesPBR/ on next use
    urgl_linux::ClearTextureAnalysis();
}

void __fastcall DeviceFlushResource(UUrGLRenderDevice* self, void*, QWORD cacheId) {
    if (!self || !self->Device) return;
    DeviceState& s = *self->Device;
    if (s.gl.MakeCurrent()) {
        ReplayPendingFlushes(s);
        s.backend.FlushResource(cacheId);
    } else {
        DeferFlushResource(s, cacheId);
    }
    s.sidecars.Forget(cacheId);
    urgl_linux::ForgetTextureAnalysis(cacheId);
}

UBOOL __fastcall DeviceResourceCached(UUrGLRenderDevice* self, void*, QWORD cacheId) {
    if (!self || !self->Device) return 0;
    const DeviceState& s = *self->Device;
    if (s.pendingFlushAll) return 0;
    for (std::uint64_t pending : s.pendingFlushIds) {
        if (pending == cacheId) return 0;
    }
    return s.backend.ResourceCached(cacheId) ? 1 : 0;
}

// Copies the user's Brightness/Contrast/Gamma from UClient; implausible values are ignored.
void SyncViewportGamma(UViewport* viewport, urgl::UrGLBackend& backend) {
    const void* client = ReadOffset<void*>(viewport, kUObjectOuterOffset);
    if (!client) return;
    const FLOAT brightness = ReadOffset<FLOAT>(client, kUClientBrightnessOffset);
    const FLOAT contrast = ReadOffset<FLOAT>(client, kUClientContrastOffset);
    const FLOAT gamma = ReadOffset<FLOAT>(client, kUClientGammaOffset);
    const auto inRange = [](FLOAT v, FLOAT lo, FLOAT hi) {
        return std::isfinite(v) && v >= lo && v <= hi;
    };
    if (!inRange(brightness, -2.0f, 4.0f) || !inRange(contrast, 0.0f, 4.0f) ||
        !inRange(gamma, 0.05f, 10.0f)) {
        return;
    }
    backend.SetColorCorrection(brightness, contrast, gamma);
}

void __fastcall DeviceUpdateGamma(UUrGLRenderDevice* self, void*, UViewport* viewport) {
    if (self && self->Device && viewport) SyncViewportGamma(viewport, self->Device->backend);
}

void __fastcall DeviceRestoreGamma(UUrGLRenderDevice* self, void*) {
    if (self && self->Device) self->Device->backend.SetColorCorrection(0.5f, 0.5f, 1.0f);
}

FRenderInterface* __fastcall DeviceLock(UUrGLRenderDevice* self, void*, UViewport* viewport,
                                        BYTE*, INT* hitSize) {
    if (hitSize) *hitSize = 0;
    if (!self || DeviceCall::Active(self) || !self->Device) return nullptr;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState& s = *self->Device;
    s.renderInterface.SetCurrentViewport(nullptr);
    if (!viewport || !s.hasMode) return nullptr;
    auto* window = ViewportWindow(viewport);
    if (call.Cancelled() || !window) return nullptr;
    if (!s.recovery.TryLock(s.hasMode, s.gl.HasContext(), urgl_win32::ContextRecovery::Clock::now(),
                            [&] { return EnsureContext(s, window) && s.backend.Ready(); },
                            [&](bool ready) {
                                if (!call.Cancelled()) SetRenderDeviceCaps(self, ready);
                            }) || call.Cancelled()) {
        return nullptr;
    }
    // Before BeginFrame(), which decides whether the post-processing pass is needed.
    SyncViewportGamma(viewport, s.backend);
    ReplayPendingFlushes(s);
    urgl_linux::PumpSidecars(s.backend, s.sidecars, s.config.streamSidecars);
    s.backend.BeginFrame(ViewportInt(viewport, kViewportSizeXOffset),
                         ViewportInt(viewport, kViewportSizeYOffset));
    s.renderInterface.SetCurrentViewport(viewport);
    // Read every frame: the options menu changes it while the game runs.
    s.renderInterface.SetDetailTextures(
        ReadOffset<UBOOL>(self, kRenderDeviceDetailTexturesOffset) != 0);
    return &s.renderInterface;
}

void __fastcall DeviceUnlock(UUrGLRenderDevice* self, void*, FRenderInterface*) {
    if (self && self->Device) self->Device->renderInterface.SetCurrentViewport(nullptr);
}

void MaybeDumpFrame(DeviceState& s, UViewport* viewport) {
    static int frameNum = 0;
    static const char* dumpPath = std::getenv("URGL_DUMP_PATH");
    static const int targetFrame = [] {
        const char* env = std::getenv("URGL_DUMP_FRAME");
        return env ? std::atoi(env) : 90;
    }();
    if (!dumpPath || !*dumpPath) return;
    if (++frameNum != targetFrame) return;
    const int w = ViewportInt(viewport, kViewportSizeXOffset);
    const int h = ViewportInt(viewport, kViewportSizeYOffset);
    if (w <= 0 || h <= 0) return;
    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    s.backend.ReadPixels(w, h, bgra.data(), false);
    if (FILE* f = std::fopen(dumpPath, "wb")) {
        bool ok = std::fprintf(f, "P6\n%d %d\n255\n", w, h) > 0;
        std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * 3);
        for (int y = 0; y < h && ok; ++y) {
            const std::uint8_t* row = bgra.data() + static_cast<std::size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x) {
                rgb[x * 3 + 0] = row[x * 4 + 2];
                rgb[x * 3 + 1] = row[x * 4 + 1];
                rgb[x * 3 + 2] = row[x * 4 + 0];
            }
            if (std::fwrite(rgb.data(), 1, rgb.size(), f) != rgb.size()) ok = false;
        }
        if (std::fclose(f) != 0) ok = false;
        if (ok) Log("UrGLDrv: dumped frame screenshot");
        else Log("UrGLDrv: failed to write frame screenshot");
    }
}

void __fastcall DevicePresent(UUrGLRenderDevice* self, void*, UViewport* viewport) {
    if (!self || DeviceCall::Active(self) || !self->Device) return;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState& s = *self->Device;
    if (!BindContext(s, viewport, call)) return;
    s.backend.EndFrame();
    MaybeDumpFrame(s, viewport);
    s.gl.Swap();
}

void __fastcall DeviceReadPixels(UUrGLRenderDevice* self, void*, UViewport* viewport,
                                 FColor* pixels, UBOOL flipped) {
    if (!self || DeviceCall::Active(self) || !self->Device) return;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState& s = *self->Device;
    if (!pixels || !BindContext(s, viewport, call)) return;
    s.backend.ReadPixels(ViewportInt(viewport, kViewportSizeXOffset),
                         ViewportInt(viewport, kViewportSizeYOffset),
                         reinterpret_cast<std::uint8_t*>(pixels), flipped != 0);
}

void __fastcall DeviceSetEmulationMode(UUrGLRenderDevice*, void*, EHardwareEmulationMode) {}

FRenderCaps* __fastcall DeviceGetRenderCaps(UUrGLRenderDevice* self, void*) {
    if (self && self->Device) return &self->Device->caps;
    static FRenderCaps inactiveCaps = kRenderCaps; // the engine dereferences the result
    return &inactiveCaps;
}

// Like UE2's ParseCommand(&cmd, "GETRES"): leading blanks, any case, whole word.
bool IsGetResCommand(const TCHAR* cmd) {
    if (!cmd) return false;
    while (*cmd == L' ' || *cmd == L'\t') ++cmd;
    for (const char* word = "GETRES"; *word; ++word, ++cmd) {
        const TCHAR c = (*cmd >= L'a' && *cmd <= L'z') ? static_cast<TCHAR>(*cmd - L'a' + L'A')
                                                       : *cmd;
        if (c != static_cast<TCHAR>(*word)) return false;
    }
    const bool longerWord = (*cmd >= L'a' && *cmd <= L'z') || (*cmd >= L'A' && *cmd <= L'Z') ||
                            (*cmd >= L'0' && *cmd <= L'9') || *cmd == L'_';
    return !longerWord;
}

// Unique 32-bit resolutions of the current display, smallest first, as "WxH WxH ...".
// EnumDisplaySettingsW is looked up at runtime: this file cannot include <windows.h>.
std::wstring DisplayResolutions() {
    using EnumFn = int(__stdcall*)(const wchar_t*, DWORD, void*);
    const auto enumerate = reinterpret_cast<EnumFn>(
        urgl_win32::FindExport(L"user32.dll", "EnumDisplaySettingsW"));
    if (!enumerate) return {};

    // DEVMODEW layout: size and the offsets of dmSize, dmBitsPerPel, dmPelsWidth/Height.
    constexpr WORD kDevModeSize = 220;
    constexpr std::size_t kSizeOffset = 68, kBitsOffset = 168, kWidthOffset = 172,
                          kHeightOffset = 176;
    std::vector<std::pair<DWORD, DWORD>> sizes;
    for (DWORD i = 0; i < 4096; ++i) {
        alignas(4) BYTE mode[kDevModeSize]{};
        WriteOffset(mode, kSizeOffset, kDevModeSize);
        if (!enumerate(nullptr, i, mode)) break;
        if (ReadOffset<DWORD>(mode, kBitsOffset) != 32) continue;
        sizes.emplace_back(ReadOffset<DWORD>(mode, kWidthOffset),
                           ReadOffset<DWORD>(mode, kHeightOffset));
    }
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());

    std::wstring out;
    for (const auto& [w, h] : sizes) {
        if (!w || !h) continue;
        const std::wstring entry = std::to_wstring(w) + L'x' + std::to_wstring(h);
        if (out.size() + entry.size() + 1 > 4000) break; // Logf formats into a fixed buffer
        if (!out.empty()) out += L' ';
        out += entry;
    }
    return out;
}

// Only GETRES is ours; returning 0 leaves every other command to the engine.
UBOOL __fastcall DeviceExec(void* /*execThis, i.e. device + 0x2c*/, void*, const TCHAR* cmd,
                            FOutputDevice* ar) {
    if (!IsGetResCommand(cmd)) return 0;
    if (ar && gImports.logf) gImports.logf(ar, L"%s", DisplayResolutions().c_str());
    return 1;
}

// --- vtable and class registration ------------------------------------------
alignas(16) UClass gClassStorage;
void* gVTable[SLOT_Count];
void* gExecVTable[1];

void BuildVTables() {
    std::memcpy(gVTable, gImports.renderDeviceVTable, sizeof(gVTable));
    gExecVTable[0] = reinterpret_cast<void*>(&DeviceExec);

    const auto set = [](int slot, auto* fn) { gVTable[slot] = reinterpret_cast<void*>(fn); };
    gBaseDeletingDtor = reinterpret_cast<DeletingDtorFn>(gVTable[kDeletingDtorSlot]);
    set(kDeletingDtorSlot, &DeviceDeletingDtor);
    gBaseDestroy = reinterpret_cast<DestroyFn>(gVTable[SLOT_Destroy]);
    set(SLOT_Destroy, &DeviceDestroy);
    set(SLOT_Init, &DeviceInit);
    set(SLOT_SetRes, &DeviceSetRes);
    set(SLOT_Exit, &DeviceExit);
    set(SLOT_Flush, &DeviceFlush);
    set(SLOT_FlushResource, &DeviceFlushResource);
    set(SLOT_ResourceCached, &DeviceResourceCached);
    set(SLOT_UpdateGamma, &DeviceUpdateGamma);
    set(SLOT_RestoreGamma, &DeviceRestoreGamma);
    set(SLOT_Lock, &DeviceLock);
    set(SLOT_Unlock, &DeviceUnlock);
    set(SLOT_Present, &DevicePresent);
    set(SLOT_ReadPixels, &DeviceReadPixels);
    set(SLOT_SetEmulationMode, &DeviceSetEmulationMode);
    set(SLOT_GetRenderCaps, &DeviceGetRenderCaps);
}

void __cdecl InternalConstructor(void* X) {
    if (!X) return;
    using Ctor = void*(__thiscall*)(void*);
    reinterpret_cast<Ctor>(gImports.renderDeviceConstructor)(X);
    auto* self = static_cast<UUrGLRenderDevice*>(X);
    void** primary = gVTable;
    std::memcpy(X, &primary, sizeof(primary));
    self->ExecVTable = gExecVTable;
    self->Device = nullptr;
    self->phase = DevicePhase::Active;
}

// Called as a UObject member function; there are no extra config properties.
void __fastcall StaticConstructor(void* self, void*) {
    if (!self) return;
    // The engine's own defaults are off. These are the values of the stock renderer's section in
    // the game's INI, so they hold until the INI says otherwise.
    WriteOffset<UBOOL>(self, kRenderDeviceHighDetailActorsOffset, 1);
    WriteOffset<UBOOL>(self, kRenderDeviceSuperHighDetailActorsOffset, 1);
    WriteOffset<UBOOL>(self, kRenderDeviceDetailTexturesOffset, 1);
}

template <typename T>
bool Resolve(T& out, const wchar_t* module, const char* name) {
    out = reinterpret_cast<T>(urgl_win32::FindExport(module, name));
    if (!out) urgl_win32::ReportMissingExport(name);
    return out != nullptr;
}

bool ResolveClass(UClass*& out, const char* name) {
    UClass*(__cdecl * staticClass)() = nullptr;
    if (!Resolve(staticClass, L"Engine.dll", name)) return false;
    out = staticClass();
    return out != nullptr;
}

bool ResolveImports() {
    constexpr const wchar_t* core = L"Core.dll";
    constexpr const wchar_t* engine = L"Engine.dll";
    urgl_win32::Imports& i = gImports;
    bool ok = true;
    ok &= Resolve(i.uclassConstructor, core,
                  "??0UClass@@QAE@W4ENativeConstructor@@KKPAV0@1VFGuid@@PBG33KP6AXPAX@Z"
                  "P8UObject@@AEXXZ@Z");
    ok &= Resolve(i.objectStaticClass, core, "?StaticClass@UObject@@SAPAVUClass@@XZ");
    ok &= Resolve(i.staticConfigName, core, "?StaticConfigName@UObject@@SAPBGXZ");
    ok &= Resolve(i.log, core, "?GLog@@3PAVFOutputDevice@@A");
    ok &= Resolve(i.logf, core, "?Logf@FOutputDevice@@QAAXPBGZZ");
    ok &= Resolve(i.isOpenGL, core, "?GIsOpenGL@@3HA");
    Resolve(i.isPixomatic, core, "?GIsPixomatic@@3HA");
    ok &= Resolve(i.names, core, "?Names@FName@@0V?$TArray@PAUFNameEntry@@@@A");

    ok &= Resolve(i.renderDeviceStaticClass, engine,
                  "?StaticClass@URenderDevice@@SAPAVUClass@@XZ");
    ok &= Resolve(i.renderDeviceConstructor, engine, "??0URenderDevice@@QAE@XZ");
    ok &= Resolve(i.renderDeviceVTable, engine, "??_7URenderDevice@@6BUObject@@@");
    ok &= Resolve(i.renderDeviceExecVTable, engine, "??_7URenderDevice@@6BFExec@@@");

#define URGL_CLASS(field, name) \
    ok &= ResolveClass(i.field, "?StaticClass@" name "@@SAPAVUClass@@XZ")
    URGL_CLASS(modifier, "UModifier");
    URGL_CLASS(texModifier, "UTexModifier");
    URGL_CLASS(finalBlend, "UFinalBlend");
    URGL_CLASS(colorModifier, "UColorModifier");
    URGL_CLASS(opacityModifier, "UOpacityModifier");
    URGL_CLASS(shader, "UShader");
    URGL_CLASS(combiner, "UCombiner");
    URGL_CLASS(bitmapMaterial, "UBitmapMaterial");
    URGL_CLASS(texture, "UTexture");
    URGL_CLASS(cubemap, "UCubemap");
    URGL_CLASS(constantMaterial, "UConstantMaterial");
    URGL_CLASS(vertexColor, "UVertexColor");
    URGL_CLASS(terrainMaterial, "UTerrainMaterial");
    URGL_CLASS(particleMaterial, "UParticleMaterial");
    URGL_CLASS(projectorMaterial, "UProjectorMaterial");
#undef URGL_CLASS
    return ok;
}

void RegisterClassWithCore() {
    // FGuid by value is four stack dwords; 15 in total, popped by the callee.
    using UClassCtor = void*(__thiscall*)(
        void*, INT, DWORD, DWORD, UClass*, UClass*, FGuid, const TCHAR*, const TCHAR*,
        const TCHAR*, DWORD, void(__cdecl*)(void*), void*);
    reinterpret_cast<UClassCtor>(gImports.uclassConstructor)(
        &gClassStorage, 0 /* EC_NativeConstructor */,
        static_cast<DWORD>(sizeof(UUrGLRenderDevice)), 0x4u /* CLASS_Config */,
        gImports.renderDeviceStaticClass(), gImports.objectStaticClass(), FGuid{0, 0, 0, 0},
        L"UrGLRenderDevice", GPackage, gImports.staticConfigName(),
        0x04084004u /* Public | Standalone | Transient | Native | Marked */,
        &InternalConstructor, reinterpret_cast<void*>(&StaticConstructor));
}

} // namespace

void UrGLDrvProcessAttach() {
    // On any failure the class stays unregistered and the engine reports the load error.
    if (!ResolveImports()) {
        urgl_win32::ReportWrongGame("UT2004 v3369 (32-bit)", &Log);
        return;
    }
    BuildVTables();
    RegisterClassWithCore();
    autoclassUUrGLRenderDevice = &gClassStorage;
}
