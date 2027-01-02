#pragma once

// Private to one translation unit per target. The device tests supply the engine
// and SDL imports and exercise these callbacks without registering a package.
// UrGLDrv.UrGLRenderDevice for OldUnreal UT2004 v3374, Linux x86_64.
//
// UObject's virtual functions are not re-declared. Instead the vtable exported by
// Engine.so for URenderDevice is cloned and slots 29..43 plus the FExec thunk are
// replaced, as are the two destructor slots. Under the Itanium x86_64 ABI a free
// function taking `this` as its first argument is call-compatible with a member function.

#include <dlfcn.h>
#include <elf.h>
#include <link.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "../../../include/ue2_abi_3374_linux.h"
#include "../../gl/gl_backend.h"
#include "../device_lifetime.h"
#include "../linux_frame_dump.h"
#include "../win32_3369/win32_mode_select.h"
#include "material_translate.h"
#include "screenshot.h"

// --- SDL3 (the copy shipped with the game) ----------------------------------
extern "C" {
struct SDL_Window;
struct SDL_GLContextState;
bool SDL_GL_LoadLibrary(const char* path);
void SDL_GL_UnloadLibrary(void);
void SDL_GL_ResetAttributes(void);
bool SDL_GL_SetAttribute(int attr, int value);
SDL_GLContextState* SDL_GL_CreateContext(SDL_Window* window);
bool SDL_GL_DestroyContext(SDL_GLContextState* context);
bool SDL_GL_MakeCurrent(SDL_Window* window, SDL_GLContextState* context);
bool SDL_GL_SetSwapInterval(int interval);
bool SDL_GL_SwapWindow(SDL_Window* window);
bool SDL_GetWindowSizeInPixels(SDL_Window* window, int* w, int* h);
void (*SDL_GL_GetProcAddress(const char* proc))(void);
const char* SDL_GetError(void);
// Leading fields of SDL_DisplayMode; only pointers returned by SDL are read.
struct SDL_DisplayMode {
    std::uint32_t displayID, format;
    int w, h;
};
std::uint32_t SDL_GetPrimaryDisplay(void);
const SDL_DisplayMode* SDL_GetDesktopDisplayMode(std::uint32_t displayID);
SDL_DisplayMode** SDL_GetFullscreenDisplayModes(std::uint32_t displayID, int* count);
void SDL_free(void* memory);

// Engine.so / Core.so symbols with no C++ spelling.
extern void* URenderDeviceVTable[] __asm__("_ZTV13URenderDevice");
void UObjectBaseConstructor(void*) __asm__("_ZN7UObjectC2Ev");
void URenderDeviceBaseDtor(void*) __asm__("_ZN13URenderDeviceD2Ev");
void UObjectOperatorDelete(void*, std::size_t) __asm__("_ZN7UObjectdlEPvm");
}

// The exported device class stores a pointer to a named type. Keep the
// implementation private to the module, including in static test builds.
namespace [[gnu::visibility("hidden")]] ut2004_device {

// SDL_GLAttr values from SDL3/SDL_video.h.
enum {
    kSdlRedSize = 0, kSdlGreenSize = 1, kSdlBlueSize = 2, kSdlAlphaSize = 3,
    kSdlDoubleBuffer = 5, kSdlDepthSize = 6, kSdlStencilSize = 7,
    kSdlMajorVersion = 17, kSdlMinorVersion = 18, kSdlContextFlags = 19, kSdlProfileMask = 20,
};
constexpr int kSdlProfileCore = 1;
constexpr int kSdlContextDebugFlag = 0x0001;

// Decodes UTF-8 to UTF-32, replacing malformed sequences with U+FFFD. Always terminates out.
void Utf8ToWide(const char* in, TCHAR* out, std::size_t capacity) {
    const auto* p = reinterpret_cast<const unsigned char*>(in);
    std::size_t n = 0;
    while (*p && n + 1 < capacity) {
        const unsigned char lead = *p++;
        std::uint32_t cp = 0xFFFD;
        std::uint32_t minimum = 0;
        int extra = 0;
        if (lead < 0x80) {
            cp = lead;
        } else if ((lead & 0xE0) == 0xC0) {
            cp = lead & 0x1Fu;
            extra = 1;
            minimum = 0x80;
        } else if ((lead & 0xF0) == 0xE0) {
            cp = lead & 0x0Fu;
            extra = 2;
            minimum = 0x800;
        } else if ((lead & 0xF8) == 0xF0) {
            cp = lead & 0x07u;
            extra = 3;
            minimum = 0x10000;
        }
        for (; extra > 0 && (*p & 0xC0) == 0x80; --extra) cp = (cp << 6) | (*p++ & 0x3Fu);
        if (extra || cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        out[n++] = static_cast<TCHAR>(cp);
    }
    out[n] = 0;
}

void Log(const char* message) {
    if (!GLog) {
        std::fprintf(stderr, "%s\n", message);
        return;
    }
    TCHAR wide[1024];
    Utf8ToWide(message, wide, 1024);
    GLog->Logf(L"%s", wide);
}

void* GetProc(const char* name) {
    return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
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
            // OpenGLDrv.so CommitStreams (0x47480..0x474c1): separate FStaticMeshUVStream
            // instances each report FVF_TexCoord0 and map to sequential UV slots.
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
                        const FSphere& LitSphere) override {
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
    UBOOL IsLightmapping() const override { return 0; }
    void ResolveRenderTarget(FRenderTarget* Target) override {
        if (Target) B.ResolveRenderTarget(static_cast<std::uint64_t>(Target->GetCacheId()));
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
    SDL_GLContextState* context = nullptr;
    SDL_Window* window = nullptr;
    bool glLibraryLoaded = false;
    // Last successful SetRes, for rollback.
    bool hasMode = false;
    urgl_win32::ContextRecovery recovery;
    UBOOL fullscreen = 0;
    // Invalidations that arrived while the context could not be bound.
    bool pendingFlushAll = false;
    std::vector<std::uint64_t> pendingFlushIds;
    FRenderCaps caps = kRenderCaps;
    urgl_linux::Screenshots screenshots;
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

} // namespace ut2004_device
using namespace ut2004_device;

enum class DevicePhase : UBOOL { Active, Exiting, Destroyed };

// Only the engine registration symbols cross the module boundary.
class [[gnu::visibility("hidden")]] UUrGLRenderDevice : public URenderDevice {
public:
    DeviceState* Device;
    DevicePhase phase;

    [[gnu::visibility("default")]] static UClass PrivateStaticClass;
    [[gnu::visibility("default")]] static void InternalConstructor(void* X);
    [[gnu::visibility("default")]] void StaticConstructor();
};
static_assert(sizeof(UUrGLRenderDevice) == 0xf8);

namespace {

using DeviceCall = urgl::DeviceCall<UUrGLRenderDevice, DeviceState>;

// Null while tearing down and after destruction, so teardown never rebuilds the state.
DeviceState* StateOf(UUrGLRenderDevice* self) {
    if (!self || self->phase != DevicePhase::Active) return nullptr;
    if (!self->Device) self->Device = new DeviceState();
    return self->Device;
}

// URenderDevice capability flags; the render target ones need a live GL context.
void SetRenderDeviceCaps(UUrGLRenderDevice* self, bool hasGl) {
    const UBOOL yes = 1;
    const UBOOL glCap = hasGl ? 1 : 0;
    WriteOffset(self, kRenderDeviceSupportsCubemapsOffset, yes);
    WriteOffset(self, kRenderDeviceSupportsZTrickOffset, yes);
    WriteOffset(self, kRenderDeviceSupportsRenderTargetsOffset, glCap);
    WriteOffset(self, kRenderDeviceSupportsAuxRenderTargetsOffset, glCap);
    WriteOffset(self, kRenderDeviceSupportsNpotOffset, glCap);
}

int ViewportInt(UViewport* viewport, std::size_t offset) {
    int value = 0;
    std::memcpy(&value, reinterpret_cast<const BYTE*>(viewport) + offset, sizeof(value));
    return value;
}

void* ViewportSlot(UViewport* viewport, std::size_t slot) {
    return (*reinterpret_cast<void***>(viewport))[slot];
}

SDL_Window* ViewportWindow(UViewport* viewport) {
    using Fn = void* (*)(UViewport*);
    return static_cast<SDL_Window*>(
        reinterpret_cast<Fn>(ViewportSlot(viewport, kViewportGetWindowSlot))(viewport));
}

void DestroyContext(DeviceState& s) {
    if (!s.context) return;
    if (s.window && SDL_GL_MakeCurrent(s.window, s.context)) {
        s.backend.Shutdown();
    } else {
        s.backend.FlushDiagnostics();
        s.backend.Init(nullptr); // forgets every handle without calling GL
    }
    s.sidecars.Clear(); // its texture ids die with the context
    urgl_linux::ClearTextureAnalysis();
    ClearPendingFlushes(s);
    SDL_GL_DestroyContext(s.context);
    s.context = nullptr;
    s.window = nullptr;
}

void CleanupDetachedDevice(UUrGLRenderDevice* self, DeviceState* state) {
    std::unique_ptr<DeviceState> s(state);
    s->renderInterface.SetCurrentViewport(nullptr);
    DestroyContext(*s);
    if (s->glLibraryLoaded) {
        SDL_GL_UnloadLibrary();
        s->glLibraryLoaded = false;
    }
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

// --- destructor slots -------------------------------------------------------
// Engine.so's URenderDevice deleting destructor is a ud2 trap, and UViewport::Destroy()
// does `delete RenDev`, so both destructor slots must be ours.
void DeviceDtorComplete(UUrGLRenderDevice* self) {
    self->phase = DevicePhase::Destroyed;
    CleanupDevice(self);
    URenderDeviceBaseDtor(self);
}

void DeviceDtorDeleting(UUrGLRenderDevice* self) {
    DeviceDtorComplete(self);
    DeviceCall::ForgetOwner(self);
    UObjectOperatorDelete(self, sizeof(UUrGLRenderDevice));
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

UBOOL DeviceInit(UUrGLRenderDevice* self) {
    // A new device can reuse the address of one still unwinding from Exit.
    if (!self || DeviceCall::Active(self)) return 0;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState* s = StateOf(self);
    if (!s) return 0;
    if (!s->hasMode) SetRenderDeviceCaps(self, false);
    Log("UrGLDrv: Init (UT2004 v3374 Linux: OpenGL 4.3+ Core draw pipeline)");
    if (call.Cancelled()) return 0;
    LogEngineOptions(self);
    return call.Cancelled() ? 0 : 1;
}

INT ResizeViewport(UViewport* viewport, UBOOL fullscreen, INT newX, INT newY, UBOOL saveSize) {
    using ResizeFn = INT (*)(UViewport*, DWORD, INT, INT, INT);
    return reinterpret_cast<ResizeFn>(ViewportSlot(viewport, kViewportResizeSlot))(
        viewport, fullscreen ? 0x181u : 0x180u, newX, newY, saveSize);
}

// Puts the viewport back after a failed SetRes. Without an earlier good mode it goes back
// windowed and nothing is saved to the user's config.
void RollbackResize(const DeviceState& s, UViewport* viewport, INT prevX, INT prevY,
                    UBOOL saveSize) {
    if (prevX <= 0 || prevY <= 0) return;
    if (!ResizeViewport(viewport, s.fullscreen, prevX, prevY, s.hasMode ? saveSize : 0)) {
        Log("UrGLDrv: could not restore the previous viewport size");
    }
}

void ConfigureContext() {
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(kSdlMajorVersion, 4);
    SDL_GL_SetAttribute(kSdlMinorVersion, 3);
    SDL_GL_SetAttribute(kSdlProfileMask, kSdlProfileCore);
    if (urgl::EnvFlagSet("URGL_GL_DEBUG")) {
        SDL_GL_SetAttribute(kSdlContextFlags, kSdlContextDebugFlag);
    }
    SDL_GL_SetAttribute(kSdlRedSize, 8);
    SDL_GL_SetAttribute(kSdlGreenSize, 8);
    SDL_GL_SetAttribute(kSdlBlueSize, 8);
    SDL_GL_SetAttribute(kSdlAlphaSize, 8);
    SDL_GL_SetAttribute(kSdlDepthSize, 24);
    SDL_GL_SetAttribute(kSdlStencilSize, 8);
    SDL_GL_SetAttribute(kSdlDoubleBuffer, 1);
}

bool EnsureContext(DeviceState& s, SDL_Window* window, bool settingMode,
                   bool initialFullscreen = false) {
    if (s.context) {
        s.window = window;
        if (SDL_GL_MakeCurrent(window, s.context)) {
            if (settingMode) SDL_GL_SetSwapInterval(s.config.vsync ? 1 : 0);
            return true;
        }
        DestroyContext(s);
    }
    if (!settingMode) ConfigureContext();
    s.context = SDL_GL_CreateContext(window);
    if (!s.context) {
        Log(SDL_GetError());
        return false;
    }
    s.window = window;
    bool ok = false;
    try {
        ok = SDL_GL_MakeCurrent(window, s.context) && s.backend.Init(&GetProc);
        if (ok) {
            SDL_GL_SetSwapInterval(s.config.vsync ? 1 : 0);
            const bool warmupPbr = s.backend.SidecarPbrEnabled();
            const bool streamSidecars = s.config.streamSidecars &&
                (warmupPbr || s.backend.SidecarDiffuseEnabled());
            const bool sidecarsActive = (warmupPbr || streamSidecars) && s.sidecars.Active();
            // Give the compositor a defined first buffer while the shaders load.
            // Never replace a game frame on a resize or after context loss.
            if (initialFullscreen && warmupPbr && sidecarsActive) {
                s.backend.ClearDefaultFramebufferBlack();
                if (!SDL_GL_SwapWindow(window)) Log("UrGLDrv: initial fullscreen swap failed");
            }
            s.backend.WarmupShaders(warmupPbr && sidecarsActive);
            if (streamSidecars && sidecarsActive) s.backend.WarmupTextureStreaming();
        }
    } catch (...) { // most likely out of memory
        Log(ok ? "UrGLDrv: exception while preparing shaders"
               : "UrGLDrv: exception during OpenGL backend Init");
    }
    if (!ok) {
        DestroyContext(s); // or the next Lock would take it for a working one
        return false;
    }
    return true;
}

UBOOL DeviceSetRes(UUrGLRenderDevice* self, UViewport* viewport, INT newX, INT newY,
                   UBOOL fullscreen, INT /*colorBytes*/, UBOOL saveSize) {
    if (!viewport || DeviceCall::Active(self)) return 0;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState* state = StateOf(self);
    if (!state) return 0;
    DeviceState& s = *state;

    if (!s.glLibraryLoaded) {
        if (!SDL_GL_LoadLibrary(nullptr)) {
            Log(SDL_GetError());
            return 0;
        }
        s.glLibraryLoaded = true;
    }
    if (call.Cancelled()) return 0;
    ConfigureContext();
    if (call.Cancelled()) return 0;

    const INT prevX = ViewportInt(viewport, kViewportSizeXOffset);
    const INT prevY = ViewportInt(viewport, kViewportSizeYOffset);
    const bool resized = ResizeViewport(viewport, fullscreen, newX, newY, saveSize) != 0;
    if (call.Cancelled()) return 0;
    if (!resized) {
        Log("UrGLDrv: ResizeViewport returned 0");
        return 0;
    }

    SDL_Window* window = ViewportWindow(viewport);
    if (call.Cancelled()) return 0;
    if (!window) {
        Log("UrGLDrv: viewport has no window");
        if (!call.Cancelled()) RollbackResize(s, viewport, prevX, prevY, saveSize);
        return 0;
    }
    const bool ready = EnsureContext(s, window, true, !s.hasMode && fullscreen);
    if (call.Cancelled()) return 0;
    if (!ready) {
        SetRenderDeviceCaps(self, false);
        RollbackResize(s, viewport, prevX, prevY, saveSize);
        return 0;
    }
    s.backend.Resize(ViewportInt(viewport, kViewportSizeXOffset),
                     ViewportInt(viewport, kViewportSizeYOffset));
    if (call.Cancelled()) return 0;
    // Ask the engine for its material and static mesh passes before the first present.
    if (!s.hasMode) WriteOffset<UBOOL>(self, kRenderDevicePrecacheOnFlipOffset, 1);
    s.hasMode = true;
    s.recovery = {};
    s.fullscreen = fullscreen;
    SetRenderDeviceCaps(self, true);
    GIsOpenGL = 1;
    GIsPixomatic = 0;
    return 1;
}

void DeviceExit(UUrGLRenderDevice* self, UViewport*) {
    CleanupDevice(self);
}

using DestroyFn = void (*)(UUrGLRenderDevice*);
DestroyFn gBaseDestroy = nullptr;

void DeviceDestroy(UUrGLRenderDevice* self) {
    self->phase = DevicePhase::Destroyed;
    CleanupDevice(self);
    if (gBaseDestroy) gBaseDestroy(self);
}

void DeviceFlush(UUrGLRenderDevice* self, UViewport*) {
    if (!self || !self->Device) return;
    DeviceState& s = *self->Device;
    // The stock OpenGL driver requests another pass after a full cache flush.
    if (s.hasMode) WriteOffset<UBOOL>(self, kRenderDevicePrecacheOnFlipOffset, 1);
    if (s.window && s.context && SDL_GL_MakeCurrent(s.window, s.context)) {
        s.backend.FlushAllResources();
        ClearPendingFlushes(s); // covered by the full flush
    } else {
        DeferFlushAll(s);
    }
    s.sidecars.Clear(); // also rescans TexturesPBR/ on next use
    urgl_linux::ClearTextureAnalysis();
}
void DeviceFlushResource(UUrGLRenderDevice* self, QWORD cacheId) {
    if (!self || !self->Device) return;
    DeviceState& s = *self->Device;
    if (s.window && s.context && SDL_GL_MakeCurrent(s.window, s.context)) {
        ReplayPendingFlushes(s);
        s.backend.FlushResource(static_cast<std::uint64_t>(cacheId));
    } else {
        DeferFlushResource(s, static_cast<std::uint64_t>(cacheId));
    }
    s.sidecars.Forget(static_cast<std::uint64_t>(cacheId));
    urgl_linux::ForgetTextureAnalysis(static_cast<std::uint64_t>(cacheId));
}
UBOOL DeviceResourceCached(UUrGLRenderDevice* self, QWORD cacheId) {
    if (!self || !self->Device) return 0;
    const DeviceState& s = *self->Device;
    const auto id = static_cast<std::uint64_t>(cacheId);
    if (s.pendingFlushAll) return 0;
    for (std::uint64_t pending : s.pendingFlushIds) {
        if (pending == id) return 0;
    }
    return s.backend.ResourceCached(id) ? 1 : 0;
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

void DeviceUpdateGamma(UUrGLRenderDevice* self, UViewport* viewport) {
    if (!self || !viewport) return;
    if (self->Device) SyncViewportGamma(viewport, self->Device->backend);
}
void DeviceRestoreGamma(UUrGLRenderDevice* self) {
    if (self && self->Device) self->Device->backend.SetColorCorrection(0.5f, 0.5f, 1.0f);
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

// Unique resolutions of the primary display, smallest first, as "WxH WxH ...".
std::wstring DisplayResolutions() {
    std::vector<std::pair<int, int>> sizes;
    const std::uint32_t display = SDL_GetPrimaryDisplay();
    if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display)) {
        sizes.emplace_back(desktop->w, desktop->h);
    }
    int count = 0;
    if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &count)) {
        for (int i = 0; i < count; ++i) sizes.emplace_back(modes[i]->w, modes[i]->h);
        SDL_free(modes);
    }
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());

    std::wstring out;
    for (const auto& [w, h] : sizes) {
        if (w <= 0 || h <= 0) continue;
        const std::wstring entry = std::to_wstring(w) + L'x' + std::to_wstring(h);
        if (out.size() + entry.size() + 1 > 4000) break; // Logf formats into a fixed buffer
        if (!out.empty()) out += L' ';
        out += entry;
    }
    return out;
}

UBOOL DeviceExec(UUrGLRenderDevice* self, const TCHAR* cmd, FOutputDevice* ar) {
    if (self && !DeviceCall::Active(self) && self->Device && self->Device->hasMode &&
        self->Device->context && self->Device->screenshots.Request(cmd)) return 1;
    if (!IsGetResCommand(cmd)) return 0;
    if (ar) ar->Logf(L"%s", DisplayResolutions().c_str());
    return 1;
}

FRenderInterface* DeviceLock(UUrGLRenderDevice* self, UViewport* viewport, BYTE*, INT* hitSize) {
    if (hitSize) *hitSize = 0;
    if (!self || DeviceCall::Active(self) || !self->Device) return nullptr;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState& s = *self->Device;
    s.renderInterface.SetCurrentViewport(nullptr);
    if (!viewport || !s.hasMode) return nullptr;
    auto* window = ViewportWindow(viewport);
    if (call.Cancelled() || !window) return nullptr;
    if (!s.recovery.TryLock(s.hasMode, s.context != nullptr, urgl_win32::ContextRecovery::Clock::now(),
                            [&] { return EnsureContext(s, window, false) && s.backend.Ready(); },
                            [&](bool ready) {
                                if (!call.Cancelled()) SetRenderDeviceCaps(self, ready);
                            }) || call.Cancelled()) {
        return nullptr;
    }
    // Before BeginFrame(), which decides whether the post-processing pass is needed.
    SyncViewportGamma(viewport, s.backend);
    ReplayPendingFlushes(s);
    urgl_linux::PumpSidecars(s.backend, s.sidecars, s.config.streamSidecars);
    int windowW = 0, windowH = 0;
    if (!SDL_GetWindowSizeInPixels(window, &windowW, &windowH)) windowW = windowH = 0;
    s.backend.SetWindowSize(windowW, windowH, /*smooth=*/true); // as the stock renderer
    s.backend.BeginFrame(ViewportInt(viewport, kViewportSizeXOffset),
                         ViewportInt(viewport, kViewportSizeYOffset));
    s.renderInterface.SetCurrentViewport(viewport);
    // Read every frame: the options menu changes it while the game runs.
    s.renderInterface.SetDetailTextures(
        ReadOffset<UBOOL>(self, kRenderDeviceDetailTexturesOffset) != 0);
    return &s.renderInterface;
}

void DeviceUnlock(UUrGLRenderDevice* self, FRenderInterface*) {
    if (self && self->Device) self->Device->renderInterface.SetCurrentViewport(nullptr);
}

void MaybeDumpFrame(DeviceState& s, UViewport* viewport) {
    static int frameNum = 0;
    static const std::string dumpPath = [] {
        const char* path = std::getenv("URGL_DUMP_PATH");
        return std::string(path ? path : "");
    }();
    static const int targetFrame = [] {
        const char* env = std::getenv("URGL_DUMP_FRAME");
        return env ? std::atoi(env) : 90;
    }();
    if (dumpPath.empty()) return;
    if (++frameNum != targetFrame) return;
    const int w = ViewportInt(viewport, kViewportSizeXOffset);
    const int h = ViewportInt(viewport, kViewportSizeYOffset);
    if (w <= 0 || h <= 0) return;
    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    s.backend.ReadPixels(w, h, bgra.data(), false);
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * 3);
    if (FILE* f = urgl::OpenFrameDump(dumpPath.c_str())) {
        bool ok = std::fprintf(f, "P6\n%d %d\n255\n", w, h) > 0;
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
    } else {
        Log("UrGLDrv: failed to create frame screenshot");
    }
}

void DevicePresent(UUrGLRenderDevice* self, UViewport* viewport) {
    DeviceState* state = self ? self->Device : nullptr;
    if (!state || !viewport || !state->context) return;
    if (DeviceCall::Active(self)) return;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState& s = *state;
    SDL_Window* window = ViewportWindow(viewport);
    if (call.Cancelled() || !window || !SDL_GL_MakeCurrent(window, s.context) ||
        call.Cancelled()) return;
    s.window = window;
    int windowW = 0, windowH = 0;
    if (!SDL_GetWindowSizeInPixels(window, &windowW, &windowH)) windowW = windowH = 0;
    s.backend.SetWindowSize(windowW, windowH, /*smooth=*/true); // as the stock renderer
    s.backend.EndFrame();
    MaybeDumpFrame(s, viewport);
    if (!s.screenshots.Present(s.backend, ViewportInt(viewport, kViewportSizeXOffset),
                               ViewportInt(viewport, kViewportSizeYOffset)))
        Log("UrGLDrv: failed to capture PNG");
    if (call.Cancelled()) return;
    SDL_GL_SwapWindow(window);
}

void DeviceReadPixels(UUrGLRenderDevice* self, UViewport* viewport, FColor* pixels,
                      UBOOL flipped) {
    DeviceState* state = self ? self->Device : nullptr;
    if (!state || !viewport || !pixels || !state->context) return;
    if (DeviceCall::Active(self)) return;
    DeviceCall call(self, &CleanupDetachedDevice);
    DeviceState& s = *state;
    SDL_Window* window = ViewportWindow(viewport);
    if (call.Cancelled() || !window || !SDL_GL_MakeCurrent(window, s.context) ||
        call.Cancelled()) return;
    s.window = window;
    s.backend.ReadPixels(ViewportInt(viewport, kViewportSizeXOffset),
                         ViewportInt(viewport, kViewportSizeYOffset),
                         reinterpret_cast<std::uint8_t*>(pixels), flipped != 0);
}

void DeviceSetEmulationMode(UUrGLRenderDevice*, EHardwareEmulationMode) {}
FRenderCaps* DeviceGetRenderCaps(UUrGLRenderDevice* self) {
    if (self && self->Device) return &self->Device->caps;
    static FRenderCaps capsWithoutDevice = kRenderCaps; // the engine dereferences the result
    return &capsWithoutDevice;
}

UBOOL DeviceExecThunk(void* execThis, const TCHAR* cmd, FOutputDevice* ar) {
    auto* self = reinterpret_cast<UUrGLRenderDevice*>(static_cast<BYTE*>(execThis) - kUObjectSize);
    return DeviceExec(self, cmd, ar);
}

// --- vtable and class registration ------------------------------------------
[[noreturn]] void AbiFailure(const char* what) {
    std::fprintf(stderr, "UrGLDrv: ABI check failed: %s\n", what);
    std::abort();
}

std::size_t SymbolSize(const void* address) {
    Dl_info info{};
    const ElfW(Sym)* symbol = nullptr;
    if (!dladdr1(address, &info, reinterpret_cast<void**>(const_cast<ElfW(Sym)**>(&symbol)),
                 RTLD_DL_SYMENT) || !symbol || info.dli_saddr != address)
        return 0;
    return symbol->st_size;
}

void** DeviceVTable() {
    static void* table[kVtEntries];
    static const bool built = [] {
        if (SymbolSize(URenderDeviceVTable) != sizeof(table))
            AbiFailure("URenderDevice vtable size");
        std::memcpy(table, URenderDeviceVTable, sizeof(table));
        Dl_info slot{};
        if (!dladdr(table[SLOT_ResourceCached], &slot) || !slot.dli_sname ||
            std::strcmp(slot.dli_sname, "_ZN13URenderDevice14ResourceCachedEm") != 0)
            AbiFailure("URenderDevice vtable slot numbering");
        if (reinterpret_cast<std::intptr_t>(table[kVtExecOffsetToTop]) !=
            -static_cast<std::intptr_t>(kUObjectSize))
            AbiFailure("FExec offset");
        // Both destructor slots must come from Engine.so, like the ResourceCached slot above.
        Dl_info complete{}, deleting{};
        if (!dladdr(table[kVtPrimary], &complete) || !dladdr(table[kVtPrimary + 1], &deleting) ||
            complete.dli_fbase != slot.dli_fbase || deleting.dli_fbase != slot.dli_fbase)
            AbiFailure("URenderDevice destructor slots");

        const auto set = [](int slot, auto* fn) {
            table[slot] = reinterpret_cast<void*>(fn);
        };
        gBaseDestroy = reinterpret_cast<DestroyFn>(table[10]); // UObject::Destroy slot
        set(10, &DeviceDestroy);
        set(kVtPrimary, &DeviceDtorComplete);     // primary slot 0: D1
        set(kVtPrimary + 1, &DeviceDtorDeleting); // primary slot 1: D0
        set(SLOT_Init, &DeviceInit);
        set(SLOT_SetRes, &DeviceSetRes);
        set(SLOT_Exit, &DeviceExit);
        set(SLOT_Flush, &DeviceFlush);
        set(SLOT_FlushResource, &DeviceFlushResource);
        set(SLOT_ResourceCached, &DeviceResourceCached);
        set(SLOT_UpdateGamma, &DeviceUpdateGamma);
        set(SLOT_RestoreGamma, &DeviceRestoreGamma);
        set(SLOT_Exec, &DeviceExec);
        set(SLOT_Lock, &DeviceLock);
        set(SLOT_Unlock, &DeviceUnlock);
        set(SLOT_Present, &DevicePresent);
        set(SLOT_ReadPixels, &DeviceReadPixels);
        set(SLOT_SetEmulationMode, &DeviceSetEmulationMode);
        set(SLOT_GetRenderCaps, &DeviceGetRenderCaps);
        table[kVtExecAddressPoint] = reinterpret_cast<void*>(&DeviceExecThunk);
        return true;
    }();
    (void)built;
    return table;
}

// Evaluated before the UClass constructor writes into our static storage.
DWORD CheckedInstanceSize() {
    const std::size_t realClassSize = SymbolSize(&URenderDevice::PrivateStaticClass);
    if (!realClassSize || realClassSize > sizeof(UClass)) AbiFailure("sizeof(UClass)");
    return sizeof(UUrGLRenderDevice);
}

} // namespace

void UUrGLRenderDevice::InternalConstructor(void* X) {
    if (!X) return;
    UObjectBaseConstructor(X);
    auto* self = static_cast<UUrGLRenderDevice*>(X);
    void** table = DeviceVTable();
    void** primary = table + kVtPrimary;
    std::memcpy(X, &primary, sizeof(primary));
    self->ExecBase.VTable = table + kVtExecAddressPoint;
    self->Device = nullptr;
    self->phase = DevicePhase::Active;
}

void UUrGLRenderDevice::StaticConstructor() {
    // The engine's own defaults are off. These are the values of the stock renderer's section in
    // the game's INI, so they hold until the INI says otherwise.
    WriteOffset<UBOOL>(this, kRenderDeviceHighDetailActorsOffset, 1);
    WriteOffset<UBOOL>(this, kRenderDeviceSuperHighDetailActorsOffset, 1);
    WriteOffset<UBOOL>(this, kRenderDeviceDetailTexturesOffset, 1);
}
