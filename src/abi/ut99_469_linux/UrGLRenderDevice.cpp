// UrGLDrv.UrGLRenderDevice for OldUnreal UT99 v469f, Linux x86_64.
//
// UObject's virtual functions are not re-declared. Instead the vtable exported by
// Engine.so for URenderDeviceOldUnreal469 is cloned and slots for the render device
// interface plus the FExec thunk are replaced. Under the Itanium x86_64 ABI a free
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
#include <filesystem>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../../include/ue1_abi_469_linux.h"
#include "../../gl/gl_backend.h"
#include "../../gl/sidecar_pbr.h"
#include "../../gl/urgl_config.h"

namespace {

constexpr DWORD kBlendMask = PF_Translucent | PF_Modulated | PF_Highlighted | PF_AlphaBlend;

constexpr bool UsesMask(DWORD flags) {
    return (flags & PF_Masked) && !(flags & kBlendMask);
}

constexpr bool WritesDepth(DWORD flags) {
    return !(flags & PF_NoOcclude) || UsesMask(flags) || (flags & PF_Occlude);
}

constexpr bool UsesPaletteAlpha(DWORD flags) {
    return (flags & (PF_Highlighted | PF_AlphaBlend)) && !(flags & (PF_Translucent | PF_Modulated));
}

constexpr bool UseMacro(const FSurfaceInfo& surface) {
    return surface.MacroTexture && !(surface.PolyFlags & PF_Modulated);
}

constexpr bool UseDetail(const FSurfaceInfo& surface, bool enabled) {
    return enabled && surface.DetailTexture && !(surface.PolyFlags & kBlendMask);
}

// Legacy palettes can have every alpha byte set to zero or every byte set to 255.
bool HasPaletteAlpha(const FColor* palette) {
    if (!palette) return false;
    bool anyNonZero = false;
    bool anyNot255 = false;
    for (int i = 0; i < 256; ++i) {
        anyNonZero |= palette[i].A != 0;
        anyNot255 |= palette[i].A != 255;
        if (anyNonZero && anyNot255) return true;
    }
    return false;
}

// Full uploads and dirty rectangles must expand the same palette identically.
struct P8Palette {
    const FColor* colors;
    bool hasAlpha;
    bool zeroIndex0;

    P8Palette(const FColor* palette, bool masked, bool preserveAlpha)
        : colors(palette), hasAlpha(preserveAlpha && HasPaletteAlpha(palette)),
          zeroIndex0(masked || (preserveAlpha && !hasAlpha)) {}

    void Expand(const BYTE* src, BYTE* dst, std::size_t pixels) const {
        for (std::size_t i = 0; i < pixels; ++i, dst += 4) {
            const BYTE index = src[i];
            if (zeroIndex0 && index == 0) {
                std::memset(dst, 0, 4);
                continue;
            }
            const FColor& pal = colors[index];
            // UT99 palettes are RGBA. TexFormat::RGBA8 expects BGRA.
            dst[0] = pal.B;
            dst[1] = pal.G;
            dst[2] = pal.R;
            dst[3] = hasAlpha ? pal.A : 255;
        }
    }
};

constexpr std::uint64_t kMaskedP8Salt = 0x9e3779b97f4a7c15ULL;
constexpr std::uint64_t kAlphaP8Salt = 0x517cc1b727220a95ULL;
constexpr std::uint64_t kClampTileSalt = 0x2545f4914f6cdd1dULL;

std::uint64_t MakeTextureKey(const FTextureInfo& info, DWORD polyFlags, bool clampTile) {
    std::uint64_t key = static_cast<std::uint64_t>(info.CacheID);
    if (info.Format == TEXF_P8) {
        if (UsesMask(polyFlags)) key ^= kMaskedP8Salt;
        if (UsesPaletteAlpha(polyFlags)) key ^= kAlphaP8Salt;
    }
    if (clampTile) key ^= kClampTileSalt;
    return key;
}

void ConfigureBlendFromPolyFlags(DWORD polyFlags, urgl::MaterialDesc& mat) {
    if (polyFlags & PF_Translucent) {
        mat.blendMode = urgl::BlendMode::Translucent;
    } else if (polyFlags & PF_Modulated) {
        mat.blendMode = urgl::BlendMode::Modulate;
    } else if (polyFlags & PF_Highlighted) {
        mat.blendMode = urgl::BlendMode::Premultiplied;
    } else if (polyFlags & PF_AlphaBlend) {
        mat.blendMode = urgl::BlendMode::AlphaBlend;
    } else if (polyFlags & PF_Masked) {
        mat.alphaTest = true;
        mat.alphaRef = 127;
    }
    mat.unlit = (polyFlags & PF_Unlit) != 0;
    mat.noSmooth = (polyFlags & PF_NoSmooth) != 0;
    mat.twoSided = true;
}

class ScopedDrawState {
public:
    explicit ScopedDrawState(urgl::UrGLBackend& backend, bool save = true)
        : saved_(save ? &backend : nullptr) {
        if (saved_) saved_->PushState();
    }
    ScopedDrawState(const ScopedDrawState&) = delete;
    ScopedDrawState& operator=(const ScopedDrawState&) = delete;
    ~ScopedDrawState() noexcept {
        try {
            if (saved_) saved_->PopState();
        } catch (...) {
        }
    }

private:
    urgl::UrGLBackend* saved_;
};

void SetPixelProjectionDims(urgl::UrGLBackend& backend, INT frameX, INT frameY) {
    // Screen coordinates start at the top left of the current scene viewport.
    urgl::Mat4 ortho = urgl::Mat4::Identity();
    ortho.m[0] = 2.0f / static_cast<float>(std::max(1, frameX));
    ortho.m[5] = -2.0f / static_cast<float>(std::max(1, frameY));
    ortho.m[12] = -1.0f;
    ortho.m[13] = 1.0f;
    backend.SetTransform(urgl::TransformType::CameraToScreen, ortho);
    backend.SetClipPlane(false, 0.0f, 0.0f, 0.0f, 0.0f);
}

void SetPixelProjection(urgl::UrGLBackend& backend, const FSceneNode& frame) {
    SetPixelProjectionDims(backend, frame.X, frame.Y);
}

} // namespace

#if !defined(URGL_UT99_DRAW_TEST)
// --- SDL3 (the copy shipped with the game) ----------------------------------
extern "C" {
struct SDL_Window;
struct SDL_GLContextState;
// Only the fixed prefix of SDL3's SDL_DisplayMode is read.
struct SDL_DisplayMode {
    std::uint32_t displayID, format;
    int w, h;
};
std::uint32_t SDL_GetPrimaryDisplay(void);
std::uint32_t SDL_GetDisplayForWindow(SDL_Window* window);
const SDL_DisplayMode* SDL_GetDesktopDisplayMode(std::uint32_t displayID);
std::uint64_t SDL_GetWindowFlags(SDL_Window* window);
bool SDL_GL_LoadLibrary(const char* path);
void SDL_GL_UnloadLibrary(void);
void SDL_GL_ResetAttributes(void);
bool SDL_GL_SetAttribute(int attr, int value);
SDL_GLContextState* SDL_GL_CreateContext(SDL_Window* window);
bool SDL_GL_DestroyContext(SDL_GLContextState* context);
bool SDL_GL_MakeCurrent(SDL_Window* window, SDL_GLContextState* context);
bool SDL_GL_SetSwapInterval(int interval);
bool SDL_GL_SwapWindow(SDL_Window* window);
void (*SDL_GL_GetProcAddress(const char* proc))(void);
const char* SDL_GetError(void);

// Engine.so / Core.so symbols with no C++ spelling.
extern void* URenderDevice469VTable[] __asm__("_ZTV25URenderDeviceOldUnreal469");
void UObjectBaseConstructor(void*) __asm__("_ZN7UObjectC2Ev");
void URenderDevice469D2(void*) __asm__("_ZN25URenderDeviceOldUnreal469D2Ev");
void UObjectOperatorDelete(void*, std::size_t) __asm__("_ZN7UObjectdlEPvm");
}

namespace {

namespace fs = std::filesystem;

// SDL_GLAttr values from SDL3/SDL_video.h.
enum {
    kSdlRedSize = 0,
    kSdlGreenSize = 1,
    kSdlBlueSize = 2,
    kSdlAlphaSize = 3,
    kSdlDoubleBuffer = 5,
    kSdlDepthSize = 6,
    kSdlStencilSize = 7,
    kSdlMajorVersion = 17,
    kSdlMinorVersion = 18,
    kSdlContextFlags = 19,
    kSdlProfileMask = 20,
};
constexpr int kSdlProfileCore = 1;
constexpr int kSdlContextDebugFlag = 0x0001;

constexpr std::int32_t kDefaultMaxTextureSize = 4096;

struct UrGLVertex {
    float pos[3];
    float norm[3];
    std::uint32_t diffuse;
    std::uint32_t specular;
    float uv0[2];
    float uv1[2];
    float uv2[2];
    float uv3[2];
    float uv4[2];
};
static_assert(sizeof(UrGLVertex) == 72);

struct TexMeta {
    std::int32_t revision = 0;
    std::uint64_t paletteCacheId = 0;
    ETextureFormat format = TEXF_P8;
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool masked = false;
    bool preserveAlpha = false;
    bool isLightmap = false;
    bool isFogMap = false;
    bool clamped = false;
    bool stale = false;
};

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

std::string WideToUtf8(const TCHAR* in) {
    std::string out;
    if (!in) return out;
    for (const TCHAR* p = in; *p; ++p) {
        const std::uint32_t cp = static_cast<std::uint32_t>(*p);
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.append("\xEF\xBF\xBD");
        }
    }
    return out;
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

inline float Clamp01(float v) {
    if (!(v > 0.0f)) return 0.0f;
    return v > 1.0f ? 1.0f : v;
}

inline std::uint8_t FloatToByte(float v) {
    return static_cast<std::uint8_t>(Clamp01(v) * 255.0f + 0.5f);
}

inline std::uint32_t PackBGRA(std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a) {
    return static_cast<std::uint32_t>(b) | (static_cast<std::uint32_t>(g) << 8) |
           (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(a) << 24);
}

inline std::uint32_t PackPlaneBGRA(const FPlane& p, float alphaOverride = -1.0f) {
    const float a = alphaOverride >= 0.0f ? alphaOverride : p.W;
    return PackBGRA(FloatToByte(p.Z), FloatToByte(p.Y), FloatToByte(p.X), FloatToByte(a));
}

inline float DotVec(const FVector& a, const FVector& b) {
    return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
}

inline FVector SubVec(const FVector& a, const FVector& b) {
    return {a.X - b.X, a.Y - b.Y, a.Z - b.Z};
}

inline float SafeInvScale(FLOAT scale, INT size) {
    const float denom = scale * static_cast<float>(size);
    return (denom != 0.0f && std::isfinite(denom)) ? (1.0f / denom) : 0.0f;
}

inline std::uint8_t Expand5(unsigned v) { return static_cast<std::uint8_t>((v << 3) | (v >> 2)); }
inline std::uint8_t Expand6(unsigned v) { return static_cast<std::uint8_t>((v << 2) | (v >> 4)); }

inline std::uint8_t ScaleLmChannel(std::uint8_t c, bool isFogMap) {
    const unsigned v = std::min<unsigned>(c, 127u);
    if (isFogMap) return static_cast<std::uint8_t>(std::min(255u, (v * 255u) / 127u));
    return static_cast<std::uint8_t>(std::min(255u, v * 2u));
}

fs::path ModuleDir() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<const void*>(&ModuleDir), &info) || !info.dli_fname) return {};
    return fs::path(info.dli_fname).parent_path();
}

urgl::Config LoadUt99Config(const fs::path& libDir, const fs::path& cwd) {
    std::vector<fs::path> inis;
    if (!libDir.empty()) {
        inis.push_back(libDir / "UnrealTournament.ini");
        inis.push_back(libDir / "UrGLDrv.ini");
    }
    if (!cwd.empty() && cwd != libDir) {
        inis.push_back(cwd / "UnrealTournament.ini");
        inis.push_back(cwd / "UrGLDrv.ini");
    }
    return urgl::LoadConfig(inis);
}

void ConfigureUt99Sidecars(urgl::SidecarStore& sidecars, const fs::path& libDir,
                           const fs::path& cwd) {
    std::error_code ec;
    fs::path root;
    if (const char* env = std::getenv("URGL_SIDECAR_DIR"); env && *env) {
        root = env;
    } else if (!libDir.empty() && fs::is_directory(libDir / "../TexturesPBR", ec)) {
        root = libDir / "../TexturesPBR";
    } else if (!cwd.empty() && fs::is_directory(cwd / "../TexturesPBR", ec)) {
        root = cwd / "../TexturesPBR";
    } else if (!libDir.empty() && fs::is_directory(libDir / "TexturesPBR", ec)) {
        root = libDir / "TexturesPBR";
    } else if (!cwd.empty() && fs::is_directory(cwd / "TexturesPBR", ec)) {
        root = cwd / "TexturesPBR";
    } else if (!libDir.empty()) {
        root = libDir / "../TexturesPBR";
    } else {
        root = "../TexturesPBR";
    }

    constexpr const char* kIni = "UrGLDrv_Materials.ini";
    std::vector<fs::path> inis{root / kIni};
    if (!libDir.empty()) inis.push_back(libDir / kIni);
    if (!cwd.empty() && cwd != libDir) inis.push_back(cwd / kIni);
    sidecars.Configure(std::move(root), std::move(inis));
}

urgl::StreamLayout MakeVertexLayout(urgl::GLuint vbo, std::int32_t byteOffset) {
    urgl::StreamLayout layout{};
    layout.streamCount = 1;
    urgl::StreamBinding& sb = layout.streams[0];
    sb.vbo = vbo;
    sb.stride = static_cast<std::int32_t>(sizeof(UrGLVertex));
    sb.baseOffset = byteOffset;
    const auto add = [&](urgl::VertexAttribFunc func, urgl::VertexAttribType type,
                         std::size_t off) {
        sb.attribs[sb.attribCount++] = {
            static_cast<std::uint8_t>(func),
            static_cast<std::uint8_t>(type),
            static_cast<std::uint16_t>(off),
        };
    };
    add(urgl::VertexAttribFunc::Position, urgl::VertexAttribType::Float3, offsetof(UrGLVertex, pos));
    add(urgl::VertexAttribFunc::Normal, urgl::VertexAttribType::Float3, offsetof(UrGLVertex, norm));
    add(urgl::VertexAttribFunc::Diffuse, urgl::VertexAttribType::Color, offsetof(UrGLVertex, diffuse));
    add(urgl::VertexAttribFunc::Specular, urgl::VertexAttribType::Color, offsetof(UrGLVertex, specular));
    add(urgl::VertexAttribFunc::TexCoord0, urgl::VertexAttribType::Float2, offsetof(UrGLVertex, uv0));
    add(urgl::VertexAttribFunc::TexCoord1, urgl::VertexAttribType::Float2, offsetof(UrGLVertex, uv1));
    add(urgl::VertexAttribFunc::TexCoord2, urgl::VertexAttribType::Float2, offsetof(UrGLVertex, uv2));
    add(urgl::VertexAttribFunc::TexCoord3, urgl::VertexAttribType::Float2, offsetof(UrGLVertex, uv3));
    add(urgl::VertexAttribFunc::TexCoord4, urgl::VertexAttribType::Float2, offsetof(UrGLVertex, uv4));
    return layout;
}

struct DeviceState {
    DeviceState() {
        std::error_code ec;
        const fs::path libDir = ModuleDir();
        const fs::path cwd = fs::current_path(ec);
        config = LoadUt99Config(libDir, ec ? fs::path{} : cwd);
        backend.ApplyConfig(config);
        ConfigureUt99Sidecars(sidecars, libDir, ec ? fs::path{} : cwd);
        sidecars.SetPbrEnabled(config.sidecarPbr);
        sidecars.SetDiffuseEnabled(config.sidecarDiffuse);
        sidecars.SetHeightEnabled(config.pom);
    }

    urgl::Config config{};
    urgl::UrGLBackend backend{&Log};
    urgl::SidecarStore sidecars{&Log};
    SDL_GLContextState* context = nullptr;
    SDL_Window* window = nullptr;
    bool glLibraryLoaded = false;
    bool frameActive = false;
    bool flashPending = false;
    FPlane flashScale{0.5f, 0.5f, 0.5f, 0.0f};
    FPlane flashFog{0.0f, 0.0f, 0.0f, 0.0f};
    int width = 0;
    int height = 0;
    std::unordered_map<std::uint64_t, TexMeta> texMeta;
    std::unordered_set<std::uint64_t> warnedAspectIds;
    std::unordered_set<std::uint64_t> realtimeChangedKeys;
    std::vector<UrGLVertex> vertScratch;
    std::vector<std::uint8_t> rectScratch;
    std::vector<std::vector<std::uint8_t>> mipScratch;

    enum class BatchKind : std::uint8_t { None = 0, Gouraud = 1, Tile = 2, Complex = 3 };
    static constexpr std::size_t kMaxBatchVerts = 12288;
    struct DrawBatch {
        BatchKind kind = BatchKind::None;
        std::uint64_t texKey = 0;
        std::uint64_t lmKey = 0;
        std::uint64_t macroKey = 0;
        std::uint64_t fogKey = 0;
        std::uint64_t detKey = 0;
        DWORD polyFlags = 0;
        bool hud = false;
        bool clampUV = false;
        bool useOverbright = false;
        bool hasFog = false;
        INT frameX = 0;
        INT frameY = 0;
        float detailScale = 0.0f;
        float detailScaleV = 0.0f;
        bool hasLmBounds = false;
        float lmMinU = 0.0f;
        float lmMinV = 0.0f;
        float lmMaxU = 1.0f;
        float lmMaxV = 1.0f;
        urgl::MaterialDesc mat{};
        std::vector<UrGLVertex> verts;
    } batch;
};

struct TextureLoadGuard {
    FTextureInfo* info = nullptr;
    bool loaded = false;

    explicit TextureLoadGuard(FTextureInfo& tex) : info(&tex) {
        if (!info->Texture) return;
        const int numMips = std::min<int>(info->NumMips, MAX_MIPS);
        bool needsLoad = false;
        for (int i = 0; i < numMips; ++i) {
            if (info->Mips[i] && !info->Mips[i]->DataPtr) {
                needsLoad = true;
                break;
            }
        }
        if (needsLoad) {
            info->Load();
            loaded = true;
        }
    }
    ~TextureLoadGuard() noexcept {
        if (loaded && info) {
            try {
                info->Unload();
            } catch (...) {
            }
        }
    }
};

bool MapCompressedFormat(ETextureFormat fmt, urgl::TexFormat& outFmt, std::size_t& outBlockBytes) {
    switch (fmt) {
    case TEXF_BC1:
    case TEXF_BC1_PA:
        outFmt = urgl::TexFormat::DXT1;
        outBlockBytes = 8;
        return true;
    case TEXF_BC2:
        outFmt = urgl::TexFormat::DXT3;
        outBlockBytes = 16;
        return true;
    case TEXF_BC3:
        outFmt = urgl::TexFormat::DXT5;
        outBlockBytes = 16;
        return true;
    default:
        return false;
    }
}

std::size_t CompressedMipBytes(INT w, INT h, std::size_t blockBytes) {
    const std::size_t bw = static_cast<std::size_t>(std::max(1, (w + 3) / 4));
    const std::size_t bh = static_cast<std::size_t>(std::max(1, (h + 3) / 4));
    return bw * bh * blockBytes;
}

int CollectSiblingKeys(const FTextureInfo& info, std::uint64_t (&out)[6]) {
    const std::uint64_t baseKey = static_cast<std::uint64_t>(info.CacheID);
    // Masking and palette alpha are mutually exclusive.
    const int variants = (info.Format == TEXF_P8) ? 3 : 1;
    int n = 0;
    for (int v = 0; v < variants; ++v) {
        std::uint64_t k = baseKey;
        if (v & 1) k ^= kMaskedP8Salt;
        if (v & 2) k ^= kAlphaP8Salt;
        out[n++] = k;
        out[n++] = k ^ kClampTileSalt;
    }
    return n;
}

void FlushBatch(DeviceState& s);

std::uint64_t EnsureTexture(DeviceState& s, const FTextureInfo& infoConst, DWORD polyFlags,
                            bool isLightmap, bool isFogMap, bool clampTile = false) {
    auto& info = const_cast<FTextureInfo&>(infoConst);
    if (!info.CacheID || info.NumMips <= 0 || !info.Mips[0]) return 0;

    const bool masked = !isLightmap && !isFogMap && UsesMask(polyFlags);
    const bool preserveAlpha = !isLightmap && !isFogMap && UsesPaletteAlpha(polyFlags);
    const bool clamp = isLightmap || isFogMap || clampTile;
    const bool saltClamp = !isLightmap && !isFogMap && clampTile;
    const std::uint64_t glKey =
        MakeTextureKey(info, (isLightmap || isFogMap) ? 0u : polyFlags, saltClamp);
    if (!glKey) return 0;

    const auto existingIt = s.texMeta.find(glKey);
    const TexMeta* existing = (existingIt != s.texMeta.end()) ? &existingIt->second : nullptr;
    const std::int32_t prevRevision = existing ? existing->revision : 0;
    const bool realtimeDirty = info.bRealtimeChanged != 0;
    const bool paletteDirty =
        existing && (info.Format == TEXF_P8) && (prevRevision > 0) &&
        (existing->paletteCacheId != static_cast<std::uint64_t>(info.PaletteCacheID));
    const bool roleDirty =
        existing && (prevRevision > 0) &&
        (existing->isFogMap != isFogMap || existing->isLightmap != isLightmap ||
         existing->masked != masked || existing->preserveAlpha != preserveAlpha ||
         existing->clamped != clamp);

    if (existing && !realtimeDirty && !paletteDirty && !roleDirty && !existing->stale &&
        prevRevision > 0 && s.backend.IsTextureCached(glKey, prevRevision)) {
        return glKey;
    }

    TextureLoadGuard guard(info);
    if (!info.Mips[0] || !info.Mips[0]->DataPtr) return 0;

    const int maxMips = std::min<int>(info.NumMips, MAX_MIPS);
    urgl::TextureUploadDesc desc{};
    desc.cacheId = glKey;
    desc.revision = (prevRevision < std::numeric_limits<std::int32_t>::max()) ? (prevRevision + 1) : 1;
    desc.width = info.Mips[0]->USize > 0 ? info.Mips[0]->USize : info.USize;
    desc.height = info.Mips[0]->VSize > 0 ? info.Mips[0]->VSize : info.VSize;
    if (desc.width <= 0 || desc.height <= 0) return 0;
    desc.isCubemap = false;
    desc.uClamp = clamp ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap;
    desc.vClamp = clamp ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap;

    urgl::TexFormat compFmt = urgl::TexFormat::DXT1;
    std::size_t blockBytes = 0;
    const bool isCompressed = MapCompressedFormat(info.Format, compFmt, blockBytes);

    s.mipScratch.clear();
    if (!isCompressed && info.Format != TEXF_BGRA8 && info.Format != TEXF_RGB8) {
        s.mipScratch.resize(static_cast<std::size_t>(maxMips));
    }

    const P8Palette palette(info.Format == TEXF_P8 ? info.Palette : nullptr, masked, preserveAlpha);
    int uploadedMips = 0;
    for (int m = 0; m < maxMips; ++m) {
        const FMipmapBase* mip = info.Mips[m];
        if (!mip || !mip->DataPtr || mip->USize <= 0 || mip->VSize <= 0) break;
        if (static_cast<std::size_t>(mip->USize) >
            (std::numeric_limits<std::size_t>::max() / 4u) /
                static_cast<std::size_t>(mip->VSize)) {
            return 0;
        }
        const std::size_t pixels =
            static_cast<std::size_t>(mip->USize) * static_cast<std::size_t>(mip->VSize);
        urgl::MipData& dst = desc.mips[0][uploadedMips];
        dst.width = mip->USize;
        dst.height = mip->VSize;

        if (isCompressed) {
            desc.format = compFmt;
            dst.data = mip->DataPtr;
            dst.size = CompressedMipBytes(mip->USize, mip->VSize, blockBytes);
        } else if (info.Format == TEXF_BGRA8) {
            desc.format = urgl::TexFormat::RGBA8;
            dst.data = mip->DataPtr;
            dst.size = pixels * 4u;
        } else if (info.Format == TEXF_RGB8) {
            desc.format = urgl::TexFormat::RGB8;
            dst.data = mip->DataPtr;
            dst.size = pixels * 3u;
        } else if (info.Format == TEXF_P8) {
            if (!info.Palette) return 0;
            desc.format = urgl::TexFormat::RGBA8;
            std::vector<std::uint8_t>& buf = s.mipScratch[static_cast<std::size_t>(m)];
            buf.resize(pixels * 4u);
            palette.Expand(mip->DataPtr, buf.data(), pixels);
            dst.data = buf.data();
            dst.size = buf.size();
        } else if (info.Format == TEXF_BGRA8_LM) {
            desc.format = urgl::TexFormat::RGBA8;
            std::vector<std::uint8_t>& buf = s.mipScratch[static_cast<std::size_t>(m)];
            buf.resize(pixels * 4u);
            for (std::size_t i = 0; i < pixels; ++i) {
                const std::uint8_t* src = mip->DataPtr + i * 4u;
                buf[i * 4 + 0] = ScaleLmChannel(src[0], isFogMap);
                buf[i * 4 + 1] = ScaleLmChannel(src[1], isFogMap);
                buf[i * 4 + 2] = ScaleLmChannel(src[2], isFogMap);
                buf[i * 4 + 3] = isFogMap ? ScaleLmChannel(src[3], true) : 255u;
            }
            dst.data = buf.data();
            dst.size = buf.size();
        } else if (info.Format == TEXF_R5G6B5) {
            desc.format = urgl::TexFormat::RGBA8;
            std::vector<std::uint8_t>& buf = s.mipScratch[static_cast<std::size_t>(m)];
            buf.resize(pixels * 4u);
            for (std::size_t i = 0; i < pixels; ++i) {
                const std::uint16_t p =
                    static_cast<std::uint16_t>(mip->DataPtr[i * 2u]) |
                    static_cast<std::uint16_t>(mip->DataPtr[i * 2u + 1u] << 8);
                buf[i * 4 + 0] = Expand5(p & 31u);
                buf[i * 4 + 1] = Expand6((p >> 5) & 63u);
                buf[i * 4 + 2] = Expand5((p >> 11) & 31u);
                buf[i * 4 + 3] = 255u;
            }
            dst.data = buf.data();
            dst.size = buf.size();
        } else {
            return 0;
        }
        ++uploadedMips;
    }

    if (uploadedMips <= 0) return 0;
    desc.numMips = uploadedMips;
    if (existing && (realtimeDirty || paletteDirty || roleDirty || existing->stale)) {
        FlushBatch(s);
    }
    if (!s.backend.UploadTexture2D(desc)) return 0;

    TexMeta meta{};
    meta.revision = desc.revision;
    meta.paletteCacheId = static_cast<std::uint64_t>(info.PaletteCacheID);
    meta.format = info.Format;
    meta.width = desc.width;
    meta.height = desc.height;
    meta.masked = masked;
    meta.preserveAlpha = preserveAlpha;
    meta.isLightmap = isLightmap;
    meta.isFogMap = isFogMap;
    meta.clamped = clamp;
    meta.stale = false;
    s.texMeta[glKey] = meta;
    if (realtimeDirty) {
        std::uint64_t sibKeys[6];
        const int numSibs = CollectSiblingKeys(info, sibKeys);
        for (int i = 0; i < numSibs; ++i) {
            s.realtimeChangedKeys.insert(sibKeys[i]);
            if (sibKeys[i] == glKey) continue;
            auto it = s.texMeta.find(sibKeys[i]);
            if (it != s.texMeta.end()) it->second.stale = true;
        }
    }
    info.bRealtimeChanged = 0;
    return glKey;
}

urgl::TexFormat MapSidecarFormat(urgl::SidecarPixelFormat fmt) {
    switch (fmt) {
    case urgl::SidecarPixelFormat::DXT1: return urgl::TexFormat::DXT1;
    case urgl::SidecarPixelFormat::DXT3: return urgl::TexFormat::DXT3;
    case urgl::SidecarPixelFormat::DXT5: return urgl::TexFormat::DXT5;
    case urgl::SidecarPixelFormat::BC4: return urgl::TexFormat::BC4;
    case urgl::SidecarPixelFormat::BC5: return urgl::TexFormat::BC5;
    case urgl::SidecarPixelFormat::BC7: return urgl::TexFormat::BC7;
    case urgl::SidecarPixelFormat::BGRA8:
    default:
        return urgl::TexFormat::RGBA8;
    }
}

bool UploadSidecarTexture(urgl::UrGLBackend& backend, std::uint64_t cacheId,
                          const urgl::SidecarTextureData& tex, urgl::TexClamp uClamp,
                          urgl::TexClamp vClamp) {
    if (tex.mips.empty()) return false;
    urgl::TextureUploadDesc desc{};
    desc.cacheId = cacheId;
    desc.revision = 1;
    desc.width = tex.mips[0].width;
    desc.height = tex.mips[0].height;
    desc.numMips = static_cast<std::int32_t>(
        std::min<std::size_t>(tex.mips.size(), urgl::kMaxTexMips));
    desc.format = MapSidecarFormat(tex.format);
    desc.uClamp = uClamp;
    desc.vClamp = vClamp;
    for (std::int32_t m = 0; m < desc.numMips; ++m) {
        const urgl::SidecarMip& mip = tex.mips[static_cast<std::size_t>(m)];
        desc.mips[0][m] = {mip.bytes.data(), mip.bytes.size(), mip.width, mip.height};
    }
    return backend.UploadTexture2D(desc) != 0;
}

bool AspectMismatch(int origW, int origH, int newW, int newH) {
    if (origW <= 0 || origH <= 0 || newW <= 0 || newH <= 0) return false;
    const double a0 = static_cast<double>(origW) / static_cast<double>(origH);
    const double a1 = static_cast<double>(newW) / static_cast<double>(newH);
    return std::fabs(a0 - a1) / std::max(a0, 1e-6) > 0.01;
}

void ApplySidecar(DeviceState& s, const FTextureInfo& info, std::uint64_t glKey,
                  DWORD polyFlags, urgl::MaterialDesc& mat, bool realtimeChanged,
                  bool clamp = false) {
    const bool wantPbr = s.backend.SidecarPbrEnabled();
    const bool wantDiff = s.backend.SidecarDiffuseEnabled();
    if (!info.Texture || (!wantPbr && !wantDiff) || !s.sidecars.Active()) return;

    const urgl::TexClamp clampMode = clamp ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap;
    const urgl::SidecarLookupResult* side = s.sidecars.Find(glKey);
    if (side) {
        const auto lost = [&s](std::uint64_t id) {
            return id != 0 && !s.backend.ResourceCached(id);
        };
        if (lost(side->diffuseId) || lost(side->normalId) || lost(side->ormId) ||
            lost(side->emissiveId)) {
            s.sidecars.Forget(glKey, true);
            side = nullptr;
        }
    }
    if (!side) {
        TCHAR wideName[1024]{};
        const TCHAR* full = reinterpret_cast<const UObject*>(info.Texture)->GetFullName(wideName);
        std::string pkg;
        std::string tex;
        if (full) urgl::ParseUTextureFullName(WideToUtf8(full).c_str(), pkg, tex);
        s.sidecars.SetS3tcUploadEnabled(s.backend.SupportsS3tc());
        side = &s.sidecars.Resolve(
            glKey, pkg, tex,
            [&s, clampMode](std::uint64_t id, const urgl::SidecarTextureData& data) {
                return UploadSidecarTexture(s.backend, id, data, clampMode, clampMode);
            });
    }

    const urgl::TexStageDesc origStage0 = mat.stages[0];
    if (wantPbr) {
        const urgl::MaterialOverrides& ini = side->ini;
        if (side->normalId) {
            mat.hasNormalMap = true;
            mat.normalMapCacheId = side->normalId;
        }
        if (side->ormId) {
            mat.hasPbrOrm = true;
            mat.pbrOrmCacheId = side->ormId;
            mat.ormChannels = side->ormChannels;
            mat.ormHasSkinMask = side->ormHasSkinMask;
        } else if (ini.RequestsPbr()) {
            mat.hasPbrOrm = true;
            mat.ormChannels = 0;
            mat.ormHasSkinMask = false;
        }
        if ((side->ormChannels & (urgl::kOrmHasRoughness | urgl::kOrmHasMetallic)) != 0 ||
            ini.HasPbrRmOverride()) {
            mat.hasPbrRm = true;
        }
        if (ini.roughness) mat.roughness = *ini.roughness;
        if (ini.metallic) mat.metallic = *ini.metallic;
        if (ini.normalStrength) mat.normalStrength = *ini.normalStrength;
        if (ini.specularScale) mat.specularScale = *ini.specularScale;
        if (ini.pomScale) mat.pomScale = *ini.pomScale;
        if (ini.bareSkinMatte) mat.bareSkinMatte = *ini.bareSkinMatte;
        if (ini.skinMaskInOrmAlpha) mat.skinMaskInOrmAlpha = *ini.skinMaskInOrmAlpha;
        if (mat.skinMaskInOrmAlpha && mat.hasPbrOrm) {
            mat.ormChannels = static_cast<std::uint8_t>(mat.ormChannels & ~urgl::kOrmHasHeight);
        }
        if (ini.emissiveScale) mat.emissiveScale = *ini.emissiveScale;
        if (ini.rimColor) {
            mat.rimColor = {(*ini.rimColor)[0], (*ini.rimColor)[1], (*ini.rimColor)[2]};
        }
        if (ini.rimStrength) mat.rimStrength = *ini.rimStrength;
        if (ini.rimPower) mat.rimPower = *ini.rimPower;
        if (ini.flipNormalY) mat.flipNormalY = *ini.flipNormalY;
        if (ini.alphaCutout) {
            mat.alphaCutout = *ini.alphaCutout;
        } else if (UsesMask(polyFlags)) {
            mat.alphaCutout = 0.5f;
        }

        // Bind _E via Shader self-illumination slots when MacroTexture (stage 2) and DetailTexture
        // (vStageUV[4]) are absent so UE1 multi-texture stage assignments do not conflict.
        if (side->emissiveId && (polyFlags & PF_Modulated) == 0 && origStage0.isValid &&
            !origStage0.isCubemap && !mat.hasMacro && !mat.hasDetail &&
            !mat.stages[4].isValid && !mat.stages[4].hasConstColor &&
            !mat.stages[5].isValid && !mat.stages[5].hasConstColor) {
            mat.stages[4] = origStage0;
            mat.stages[4].texCacheId = side->emissiveId;
            mat.stages[5] = mat.stages[4];
            mat.legacySlotMask |= (1u << 4) | (1u << 5);
            mat.legacySlotMask &= ~((1u << 2) | (1u << 3));
            if (mat.mode == urgl::MaterialMode::Simple) mat.mode = urgl::MaterialMode::Shader;
        }
    }

    // High-res diffuse replacement (_D): skip realtime/procedural textures; preserve alpha.
    if (wantDiff && side->diffuseId && info.bRealtime == 0 && info.bParametric == 0 &&
        !realtimeChanged && info.bRealtimeChanged == 0 &&
        s.realtimeChangedKeys.count(glKey) == 0 && origStage0.isValid && !origStage0.isCubemap) {
        if (AspectMismatch(info.USize, info.VSize, side->diffuseWidth, side->diffuseHeight) &&
            s.warnedAspectIds.insert(origStage0.texCacheId).second) {
            char msg[192];
            std::snprintf(msg, sizeof(msg),
                          "UrGLDrv: _D sidecar aspect (%dx%d) differs from original (%dx%d)",
                          side->diffuseWidth, side->diffuseHeight, info.USize, info.VSize);
            Log(msg);
        }
        const bool needsAlpha =
            mat.alphaTest || mat.alphaCutout > 0.0f ||
            mat.blendMode == urgl::BlendMode::AlphaBlend ||
            mat.blendMode == urgl::BlendMode::AlphaModulate ||
            mat.blendMode == urgl::BlendMode::Premultiplied;
        mat.stages[0].texCacheId = side->diffuseId;
        if (needsAlpha && !side->diffuseHasAlpha && !mat.stages[1].isValid &&
            !mat.stages[1].hasConstColor) {
            mat.stages[1] = origStage0;
        }
        mat.noSmooth = false;
    }

    mat.ue1BakedPbr = ((polyFlags & (PF_Modulated | PF_Unlit)) == 0) &&
                      (mat.hasNormalMap || mat.hasPbrOrm);
}

void EmitDynamicAndDraw(DeviceState& s, urgl::PrimitiveType type, std::int32_t numPrimitives) {
    if (s.vertScratch.empty() || numPrimitives <= 0) return;
    std::int32_t byteOffset = 0;
    const std::size_t bytes = s.vertScratch.size() * sizeof(UrGLVertex);
    const urgl::GLuint vbo =
        s.backend.UploadDynamicVertexBuffer(s.vertScratch.data(), bytes, &byteOffset);
    if (!vbo) return;
    s.backend.BindVertexStreams(MakeVertexLayout(vbo, byteOffset));
    s.backend.BindIndexBuffer(0, 0, 2, 0, 0, false);
    s.backend.DrawPrimitive(type, 0, numPrimitives, 0,
                            static_cast<std::int32_t>(s.vertScratch.size()) - 1);
}

void DiscardBatch(DeviceState& s) {
    s.batch.verts.clear();
    s.batch.kind = DeviceState::BatchKind::None;
}

void FlushBatch(DeviceState& s) {
    auto& b = s.batch;
    if (b.kind == DeviceState::BatchKind::None || b.verts.empty()) {
        b.verts.clear();
        b.kind = DeviceState::BatchKind::None;
        return;
    }
    const auto kind = b.kind;
    b.kind = DeviceState::BatchKind::None;
    const std::size_t numVerts = b.verts.size();
    const std::int32_t numTris = static_cast<std::int32_t>(numVerts / 3u);
    if (numTris <= 0 || !s.backend.Ready()) {
        b.verts.clear();
        return;
    }

    ScopedDrawState saved(s.backend, kind == DeviceState::BatchKind::Tile && b.hud);
    if (kind == DeviceState::BatchKind::Tile) {
        if (b.hud) SetPixelProjectionDims(s.backend, b.frameX, b.frameY);
        s.backend.SetLighting(false, false, false, 0, false);
    } else if (kind == DeviceState::BatchKind::Gouraud) {
        if (b.useOverbright) {
            s.backend.SetAmbientLight({0.0f, 0.0f, 0.0f, 0.0f});
            s.backend.SetLighting(false, true, true, 0, false);
        } else {
            s.backend.SetLighting(false, false, false, 0, false);
        }
    } else if (kind == DeviceState::BatchKind::Complex) {
        s.backend.SetLighting(false, b.lmKey != 0, true, b.lmKey, false);
        if (b.lmKey != 0 && b.hasLmBounds) {
            s.backend.SetLightmapBounds(b.lmMinU, b.lmMinV, b.lmMaxU, b.lmMaxV);
        }
    }
    s.backend.SetMaterial(b.mat);
    std::int32_t byteOffset = 0;
    const urgl::GLuint vbo = s.backend.UploadDynamicVertexBuffer(
        b.verts.data(), numVerts * sizeof(UrGLVertex), &byteOffset);
    if (vbo) {
        s.backend.BindVertexStreams(MakeVertexLayout(vbo, byteOffset));
        s.backend.BindIndexBuffer(0, 0, 2, 0, 0, false);
        s.backend.DrawPrimitive(urgl::PrimitiveType::TriangleList, 0, numTris, 0,
                                static_cast<std::int32_t>(numVerts) - 1);
    }
    b.verts.clear();
}

int ViewportInt(UViewport* viewport, std::size_t offset) {
    return ReadOffset<INT>(viewport, offset);
}

void* ViewportSlot(UViewport* viewport, std::size_t slot) {
    return (*reinterpret_cast<void***>(viewport))[slot];
}

SDL_Window* ViewportWindow(UViewport* viewport) {
    using Fn = void* (*)(UViewport*);
    return static_cast<SDL_Window*>(
        reinterpret_cast<Fn>(ViewportSlot(viewport, kViewportGetWindowSlot))(viewport));
}

void SyncViewportBrightness(UViewport* viewport, urgl::UrGLBackend& backend) {
    const void* client = ReadOffset<void*>(viewport, kUObjectOuterOffset);
    if (!client) return;
    const FLOAT brightness = ReadOffset<FLOAT>(client, kUClientBrightnessOffset);
    if (!std::isfinite(brightness) || brightness < 0.0f || brightness > 4.0f) return;
    // UT99 Brightness is a gamma slider (classic default 0.5 -> ~1.1, OldUnreal v469f default 1.0 -> ~1.5).
    const float gamma = std::clamp(0.7f + brightness * 0.8f, 0.5f, 2.5f);
    backend.SetColorCorrection(0.5f, 0.5f, gamma);
}

void SetSdlGlAttributes() {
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

bool MakeDeviceCurrent(DeviceState& s) {
    return s.context && s.window && SDL_GL_MakeCurrent(s.window, s.context) && s.backend.Ready();
}

void DestroyContext(DeviceState& s) {
    DiscardBatch(s);
    if (!s.context) return;
    if (s.window && SDL_GL_MakeCurrent(s.window, s.context)) {
        s.backend.Shutdown();
    } else {
        s.backend.FlushDiagnostics();
        s.backend.Init(nullptr);
    }
    s.sidecars.Clear();
    s.texMeta.clear();
    s.realtimeChangedKeys.clear();
    s.warnedAspectIds.clear();
    s.frameActive = false;
    s.flashPending = false;
    SDL_GL_DestroyContext(s.context);
    s.context = nullptr;
    s.window = nullptr;
}

bool EnsureContext(DeviceState& s, SDL_Window* window) {
    if (!window) return false;
    if (s.context) {
        if (SDL_GL_MakeCurrent(window, s.context) && s.backend.Ready()) {
            s.window = window;
            return true;
        }
        DestroyContext(s);
    }
    if (!s.glLibraryLoaded) {
        if (!SDL_GL_LoadLibrary(nullptr)) {
            Log(SDL_GetError());
            return false;
        }
        s.glLibraryLoaded = true;
    }
    SetSdlGlAttributes();
    s.context = SDL_GL_CreateContext(window);
    if (!s.context) {
        Log(SDL_GetError());
        return false;
    }
    s.window = window;
    bool ok = false;
    try {
        ok = SDL_GL_MakeCurrent(window, s.context) && s.backend.Init(&GetProc);
    } catch (...) {
        ok = false;
    }
    if (!ok) {
        DestroyContext(s);
        return false;
    }
    SDL_GL_SetSwapInterval(s.config.vsync ? 1 : 0);
    return true;
}

void CleanupDevice(DeviceState* d) {
    if (!d) return;
    DestroyContext(*d);
    if (d->glLibraryLoaded) {
        SDL_GL_UnloadLibrary();
        d->glLibraryLoaded = false;
    }
}

void MaybeDumpFrame(DeviceState& s, UViewport* viewport) {
    static int frameNum = 0;
    static const char* dumpPath = std::getenv("URGL_DUMP_PATH");
    static const int targetFrame = [] {
        const char* env = std::getenv("URGL_DUMP_FRAME");
        return env ? std::atoi(env) : 90;
    }();
    if (!dumpPath || !*dumpPath || !viewport) return;
    if (++frameNum != targetFrame) return;
    if (!s.backend.Ready()) return;
    const int w = ViewportInt(viewport, kViewportSizeXOffset);
    const int h = ViewportInt(viewport, kViewportSizeYOffset);
    const int bw = s.backend.Width();
    const int bh = s.backend.Height();
    if (w <= 0 || h <= 0 || bw <= 0 || bh <= 0 || w > bw || h > bh) return;
    if (static_cast<std::size_t>(w) >
        (std::numeric_limits<std::size_t>::max() / 4u) / static_cast<std::size_t>(h)) {
        return;
    }
    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    s.backend.ReadPixels(w, h, bgra.data(), false);
    if (FILE* f = std::fopen(dumpPath, "wb")) {
        bool ok = std::fprintf(f, "P6\n%d %d\n255\n", w, h) > 0;
        std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * 3u);
        for (int y = 0; y < h && ok; ++y) {
            const std::uint8_t* row = bgra.data() + static_cast<std::size_t>(y) * w * 4u;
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

} // namespace

class UUrGLRenderDevice : public URenderDeviceOldUnreal469 {
public:
    DeviceState* Device;

    static UClass PrivateStaticClass;
    static void InternalConstructor(void* X);
    void StaticConstructor();
};
static_assert(sizeof(UUrGLRenderDevice) == 0x578);

namespace {

DeviceState& StateOf(UUrGLRenderDevice* self) {
    if (!self->Device) self->Device = new DeviceState();
    return *self->Device;
}

void DeleteDevice(UUrGLRenderDevice* self) {
    if (!self || !self->Device) return;
    CleanupDevice(self->Device);
    delete self->Device;
    self->Device = nullptr;
}

void ApplyDeviceCaps(UUrGLRenderDevice* self) {
    self->SpanBased = 0;
    self->FullscreenOnly = 0;
    self->SupportsFogMaps = 1;
    self->SupportsDistanceFog = 0;
    self->VolumetricLighting = 1;
    self->ShinySurfaces = 1;
    self->Coronas = 1;
    self->HighDetailActors = 1;
    self->SupportsTC = 1;
    self->PrecacheOnFlip = 0;
    self->SupportsLazyTextures = 0;
    self->PrefersDeferredLoad = 0;
    self->DetailTextures = 1;

    self->NeedsMaskedFonts = 0;
    self->UseLightmapAtlas = 1;
    self->SupportsUpdateTextureRect = 1;
    self->MaxTextureSize = kDefaultMaxTextureSize;
    self->SupportsStaticBsp = 0;
    self->UseAmbientlessLightmaps = 0;
    self->SupportsDrawTileList = 1;
    self->SupportsCoronaDepth = 0;
}

// --- URenderDeviceOldUnreal469 slots ----------------------------------------
UBOOL DeviceSetRes(UUrGLRenderDevice* self, INT newX, INT newY, INT newColorBytes,
                   UBOOL fullscreen) {
    try {
        UViewport* viewport = self ? self->Viewport : nullptr;
        if (!viewport) return 0;
        DeviceState& s = StateOf(self);

        if (!s.glLibraryLoaded) {
            if (!SDL_GL_LoadLibrary(nullptr)) {
                Log(SDL_GetError());
                return 0;
            }
            s.glLibraryLoaded = true;
        }
        SetSdlGlAttributes();

        const INT prevX = ViewportInt(viewport, kViewportSizeXOffset);
        const INT prevY = ViewportInt(viewport, kViewportSizeYOffset);
        const INT prevBytes = ViewportInt(viewport, kViewportColorBytesOffset);
        SDL_Window* oldWindow = ViewportWindow(viewport);
        constexpr std::uint64_t kSdlWindowFullscreen = 0x1;
        const bool wasFullscreen = oldWindow && (SDL_GetWindowFlags(oldWindow) & kSdlWindowFullscreen);
        if (newX <= 0 || newY <= 0) {
            newX = prevX;
            newY = prevY;
            if (fullscreen) {
                const auto display = oldWindow ? SDL_GetDisplayForWindow(oldWindow) : 0;
                const auto* mode = SDL_GetDesktopDisplayMode(display ? display : SDL_GetPrimaryDisplay());
                if (mode && mode->w > 0 && mode->h > 0) {
                    newX = mode->w;
                    newY = mode->h;
                }
            }
            if (newX <= 0 || newY <= 0) {
                newX = 1280;
                newY = 720;
            }
        }

        using ResizeFn = UBOOL (*)(UViewport*, DWORD, INT, INT, INT);
        const auto resize = reinterpret_cast<ResizeFn>(ViewportSlot(viewport, kViewportResizeSlot));
        const auto apply = [&](INT x, INT y, INT bytes, bool full) {
            const DWORD flags = (full ? BLIT_Fullscreen : 0u) | BLIT_OpenGL | BLIT_HardwarePaint;
            if (!resize(viewport, flags, x, y, std::max(bytes, 4))) return false;
            // ResizeViewport can replace the SDL window, including on rollback.
            const INT width = ViewportInt(viewport, kViewportSizeXOffset);
            const INT height = ViewportInt(viewport, kViewportSizeYOffset);
            if (width <= 0 || height <= 0 || !EnsureContext(s, ViewportWindow(viewport))) {
                return false;
            }
            SDL_GL_SetSwapInterval(s.config.vsync ? 1 : 0);
            s.backend.Resize(width, height);
            s.width = width;
            s.height = height;
            return true;
        };
        try {
            if (apply(newX, newY, newColorBytes, fullscreen != 0)) return 1;
        } catch (...) {
            // The viewport may have changed before the context or backend failed.
        }
        Log("UrGLDrv: failed to resize viewport or bind OpenGL context");
        if (prevX > 0 && prevY > 0 && !apply(prevX, prevY, prevBytes, wasFullscreen)) {
            Log("UrGLDrv: could not restore previous viewport");
        }
        return 0;
    } catch (...) {
        return 0;
    }
}

UBOOL DeviceInit(UUrGLRenderDevice* self, UViewport* inViewport, INT newX, INT newY,
                 INT newColorBytes, UBOOL fullscreen) {
    try {
        if (!self) return 0;
        self->Viewport = inViewport;
        ApplyDeviceCaps(self);
        StateOf(self);
        Log("UrGLDrv: Init (UT99 v469f, OpenGL 4.3+ Core)");
        return DeviceSetRes(self, newX, newY, newColorBytes, fullscreen);
    } catch (...) {
        return 0;
    }
}

void DeviceExit(UUrGLRenderDevice* self) {
    try {
        DeleteDevice(self);
    } catch (...) {
    }
}

using DestroyFn = void (*)(UUrGLRenderDevice*);
DestroyFn gBaseDestroy = nullptr;
DestroyFn gBaseShutdownAfterError = nullptr;

void DeviceDestroy(UUrGLRenderDevice* self) {
    try {
        DeleteDevice(self);
    } catch (...) {
    }
    try {
        if (gBaseDestroy) gBaseDestroy(self);
    } catch (...) {
    }
}

void DeviceShutdownAfterError(UUrGLRenderDevice* self) {
    // Skip GL teardown and SDL_GL_UnloadLibrary() after an engine crash so an
    // unstable driver/context cannot mask the original crash log.
    try {
        if (self && self->Device) {
            self->Device->frameActive = false;
            self->Device->flashPending = false;
        }
    } catch (...) {
    }
    try {
        if (gBaseShutdownAfterError) gBaseShutdownAfterError(self);
    } catch (...) {
    }
}

void DeviceD1(UUrGLRenderDevice* self) {
    try {
        DeleteDevice(self);
    } catch (...) {
    }
    try {
        URenderDevice469D2(self);
    } catch (...) {
    }
}

void DeviceD0(UUrGLRenderDevice* self) {
    DeviceD1(self);
    try {
        UObjectOperatorDelete(self, sizeof(UUrGLRenderDevice));
    } catch (...) {
    }
}

void DeviceFlush(UUrGLRenderDevice* self, UBOOL /*allowPrecache*/) {
    try {
        if (!self || !self->Device) return;
        DeviceState& s = *self->Device;
        if (s.context && s.window && SDL_GL_MakeCurrent(s.window, s.context)) {
            FlushBatch(s);
            s.backend.FlushAllResources();
        } else if (s.context) {
            DestroyContext(s);
        } else {
            DiscardBatch(s);
        }
        s.texMeta.clear();
        s.warnedAspectIds.clear();
        s.realtimeChangedKeys.clear();
        s.sidecars.Clear();
    } catch (...) {
    }
}

void DeviceSetSceneNode(UUrGLRenderDevice* self, FSceneNode* frame) {
    try {
        if (!self || !self->Device || !frame) return;
        if (!std::isfinite(frame->FX) || frame->FX <= 0.0f ||
            !std::isfinite(frame->FY) || frame->FY <= 0.0f ||
            !std::isfinite(frame->FX2) || frame->FX2 <= 0.0f ||
            !std::isfinite(frame->FY2) || frame->FY2 <= 0.0f ||
            !std::isfinite(frame->Proj.Z) || frame->Proj.Z <= 0.0f) {
            return;
        }
        DeviceState& s = *self->Device;
        if (!s.backend.Ready()) return;
        FlushBatch(s);
        if (s.backend.TracingDraws()) {
            char buf[192];
            std::snprintf(buf, sizeof(buf), "UT99 SetSceneNode parent=%d rec=%d vp=%d,%d,%dx%d",
                          frame->Parent != nullptr ? 1 : 0, frame->Recursion, frame->XB, frame->YB,
                          frame->X, frame->Y);
            s.backend.TraceNote(buf);
        }

        s.backend.SetViewport(frame->XB, frame->YB, frame->X, frame->Y);
        s.backend.SetAoEligible(frame->Parent == nullptr);
        const float zNear = 0.5f;
        const float zFar = 131072.0f;
        const float sx = frame->Proj.Z / frame->FX2;
        const float sy = -frame->Proj.Z / frame->FY2;
        const float A = (zFar + zNear) / (zFar - zNear);
        const float C = (-2.0f * zFar * zNear) / (zFar - zNear);

        urgl::Mat4 proj{};
        proj.m[0] = sx;
        proj.m[5] = sy;
        proj.m[10] = A;
        proj.m[11] = 1.0f;
        proj.m[14] = C;
        proj.m[15] = 0.0f;

        s.backend.SetTransform(urgl::TransformType::LocalToWorld, urgl::Mat4::Identity());
        s.backend.SetTransform(urgl::TransformType::WorldToCamera, urgl::Mat4::Identity());
        s.backend.SetTransform(urgl::TransformType::CameraToScreen, proj);
        const float ux = frame->Coords.XAxis.Z;
        const float uy = frame->Coords.YAxis.Z;
        const float uz = frame->Coords.ZAxis.Z;
        if (std::isfinite(ux) && std::isfinite(uy) && std::isfinite(uz) &&
            (ux * ux + uy * uy + uz * uz) > 1e-6f) {
            s.backend.SetUpVector({ux, uy, uz});
        } else {
            s.backend.SetUpVector({0.0f, -1.0f, 0.0f});
        }
        s.backend.State().cullMode = static_cast<int>(urgl::CullMode::None);
        s.backend.State().zBias = 0;
        s.backend.SetGlobalColor({1.0f, 1.0f, 1.0f, 1.0f});
        s.backend.SetFog({false, 0.0f, 1.0f, {0.0f, 0.0f, 0.0f, 1.0f}});
        const float ncLenSq = frame->NearClip.X * frame->NearClip.X +
                              frame->NearClip.Y * frame->NearClip.Y +
                              frame->NearClip.Z * frame->NearClip.Z;
        const bool useClip = (ncLenSq > 1e-6f) && std::isfinite(ncLenSq) &&
                             std::isfinite(frame->NearClip.W);
        s.backend.SetClipPlane(useClip, frame->NearClip.X, frame->NearClip.Y, frame->NearClip.Z,
                               frame->NearClip.W);
    } catch (...) {
    }
}

void DeviceLock(UUrGLRenderDevice* self, FPlane flashScale, FPlane flashFog, FPlane screenClear,
                DWORD renderLockFlags, BYTE* /*hitData*/, INT* hitSize) {
    if (hitSize) *hitSize = 0;
    try {
        if (!self || !self->Viewport) return;
        DeviceState& s = StateOf(self);

        SyncViewportBrightness(self->Viewport, s.backend);
        SDL_Window* window = ViewportWindow(self->Viewport);
        if (!window || !EnsureContext(s, window) || !s.backend.Ready()) return;
        s.width = ViewportInt(self->Viewport, kViewportSizeXOffset);
        s.height = ViewportInt(self->Viewport, kViewportSizeYOffset);
        s.flashScale = flashScale;
        s.flashFog = flashFog;
        s.flashPending = true;
        s.frameActive = true;
        DiscardBatch(s);
        s.backend.BeginFrame(s.width, s.height);
        const bool clearColor = (renderLockFlags & LOCKR_ClearScreen) != 0;
        s.backend.Clear(clearColor, Clamp01(screenClear.X), Clamp01(screenClear.Y),
                        Clamp01(screenClear.Z), 1.0f, true, 1.0f, false, 0);
    } catch (...) {
        if (self && self->Device) {
            self->Device->frameActive = false;
            self->Device->flashPending = false;
        }
    }
}

void DeviceEndFlash(UUrGLRenderDevice* self) {
    try {
        if (!self || !self->Device) return;
        DeviceState& s = *self->Device;
        if (!s.frameActive || !s.flashPending || !MakeDeviceCurrent(s)) return;
        FlushBatch(s);
        s.flashPending = false;
        s.backend.TraceNote("UT99 EndFlash");
        s.backend.BeginUiPhase();

        const bool doScale = std::fabs(s.flashScale.X - 0.5f) > 1e-3f ||
                             std::fabs(s.flashScale.Y - 0.5f) > 1e-3f ||
                             std::fabs(s.flashScale.Z - 0.5f) > 1e-3f;
        const bool doFog = std::fabs(s.flashFog.X) > 1e-3f || std::fabs(s.flashFog.Y) > 1e-3f ||
                           std::fabs(s.flashFog.Z) > 1e-3f;
        if (!doScale && !doFog) return;

        s.vertScratch.resize(6);
        ScopedDrawState saved(s.backend);
        s.backend.SetViewport(0, 0, s.width, s.height);
        s.backend.SetTransform(urgl::TransformType::LocalToWorld, urgl::Mat4::Identity());
        s.backend.SetTransform(urgl::TransformType::WorldToCamera, urgl::Mat4::Identity());
        s.backend.SetTransform(urgl::TransformType::CameraToScreen, urgl::Mat4::Identity());
        s.backend.SetLighting(false, false, false, 0, false);
        s.backend.SetFog({false, 0.0f, 1.0f, {0.0f, 0.0f, 0.0f, 1.0f}});
        s.backend.SetClipPlane(false, 0.0f, 0.0f, 0.0f, 0.0f);
        s.backend.SetGlobalColor({1.0f, 1.0f, 1.0f, 1.0f});
        s.backend.State().cullMode = static_cast<int>(urgl::CullMode::None);

        const auto setPos = [&](int i, float x, float y) {
            UrGLVertex& v = s.vertScratch[static_cast<std::size_t>(i)] = {};
            v.pos[0] = x;
            v.pos[1] = y;
            v.pos[2] = 0.0f;
            v.diffuse = 0xffffffffu;
        };
        setPos(0, -1.0f, -1.0f);
        setPos(1, 1.0f, -1.0f);
        setPos(2, 1.0f, 1.0f);
        setPos(3, -1.0f, -1.0f);
        setPos(4, 1.0f, 1.0f);
        setPos(5, -1.0f, 1.0f);

        const auto drawPass = [&](urgl::BlendMode mode, const FPlane& c) {
            urgl::MaterialDesc mat{};
            mat.mode = urgl::MaterialMode::Simple;
            mat.blendMode = mode;
            mat.useConstantColor = true;
            mat.constantColor = {Clamp01(c.X), Clamp01(c.Y), Clamp01(c.Z), 1.0f};
            mat.useVertexColor = false;
            mat.zTest = false;
            mat.zWrite = false;
            mat.twoSided = true;
            s.backend.SetMaterial(mat);
            EmitDynamicAndDraw(s, urgl::PrimitiveType::TriangleList, 2);
        };

        if (doScale) drawPass(urgl::BlendMode::Modulate, s.flashScale);
        if (doFog) drawPass(urgl::BlendMode::Translucent, s.flashFog);
    } catch (...) {
    }
}

void DeviceUnlock(UUrGLRenderDevice* self, UBOOL blit) {
    try {
        if (!self || !self->Device) return;
        DeviceState& s = *self->Device;
        if (!s.frameActive) return;
        if (!MakeDeviceCurrent(s)) {
            DiscardBatch(s);
            s.backend.FlushDiagnostics();
            s.frameActive = false;
            s.flashPending = false;
            return;
        }
        FlushBatch(s);
        DeviceEndFlash(self);
        s.backend.EndFrame();
        MaybeDumpFrame(s, self->Viewport);
        if (blit && s.window) SDL_GL_SwapWindow(s.window);
        s.backend.FlushDiagnostics();
        s.frameActive = false;
    } catch (...) {
        if (self && self->Device) {
            self->Device->frameActive = false;
            self->Device->flashPending = false;
        }
    }
}

void DeviceClearZ(UUrGLRenderDevice* self, FSceneNode* frame) {
    try {
        if (!self || !self->Device || !MakeDeviceCurrent(*self->Device)) return;
        FlushBatch(*self->Device);
        auto& backend = self->Device->backend;
        ScopedDrawState saved(backend, frame != nullptr);
        if (frame) backend.SetViewport(frame->XB, frame->YB, frame->X, frame->Y);
        backend.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    } catch (...) {
    }
}

void DeviceDrawComplexSurface(UUrGLRenderDevice* self, FSceneNode* frame, FSurfaceInfo& surface,
                              FSurfaceFacet& facet) {
    try {
        if (!self || !self->Device || !frame || !surface.Texture || !facet.Polys) return;
        DeviceState& s = *self->Device;
        if (!s.backend.Ready()) return;
        const DWORD polyFlags = surface.PolyFlags;
        if (polyFlags & PF_Invisible) return;

        const bool realtimeChanged = (surface.Texture->bRealtimeChanged != 0);
        const std::uint64_t texKey = EnsureTexture(s, *surface.Texture, polyFlags, false, false);
        if (!texKey) return;

        const bool useLightmap =
            surface.LightMap && !(polyFlags & (PF_Unlit | PF_Modulated));
        const std::uint64_t lmKey =
            useLightmap ? EnsureTexture(s, *surface.LightMap, 0u, true, false) : 0u;
        const std::uint64_t macroKey =
            UseMacro(surface) ? EnsureTexture(s, *surface.MacroTexture, 0u, false, false) : 0u;
        const bool useFogMap = surface.FogMap && !(polyFlags & PF_Modulated);
        const std::uint64_t fogKey =
            useFogMap ? EnsureTexture(s, *surface.FogMap, 0u, false, true) : 0u;
        const std::uint64_t detKey =
            UseDetail(surface, self->DetailTextures != 0)
                ? EnsureTexture(s, *surface.DetailTexture, 0u, false, false)
                : 0u;

        const FTextureInfo& tex = *surface.Texture;
        const float invDiffU = SafeInvScale(tex.UScale, tex.USize);
        const float invDiffV = SafeInvScale(tex.VScale, tex.VSize);
        const float invLmU =
            lmKey ? SafeInvScale(surface.LightMap->UScale, surface.LightMap->USize) : 0.0f;
        const float invLmV =
            lmKey ? SafeInvScale(surface.LightMap->VScale, surface.LightMap->VSize) : 0.0f;
        const float invMacroU =
            macroKey ? SafeInvScale(surface.MacroTexture->UScale, surface.MacroTexture->USize) : 0.0f;
        const float invMacroV =
            macroKey ? SafeInvScale(surface.MacroTexture->VScale, surface.MacroTexture->VSize) : 0.0f;
        const float invFogU =
            fogKey ? SafeInvScale(surface.FogMap->UScale, surface.FogMap->USize) : 0.0f;
        const float invFogV =
            fogKey ? SafeInvScale(surface.FogMap->VScale, surface.FogMap->VSize) : 0.0f;
        const float invDetU =
            detKey ? SafeInvScale(surface.DetailTexture->UScale, surface.DetailTexture->USize) : 0.0f;
        const float invDetV =
            detKey ? SafeInvScale(surface.DetailTexture->VScale, surface.DetailTexture->VSize) : 0.0f;

        float lmMinU = std::numeric_limits<float>::infinity();
        float lmMinV = std::numeric_limits<float>::infinity();
        float lmMaxU = -std::numeric_limits<float>::infinity();
        float lmMaxV = -std::numeric_limits<float>::infinity();
        const auto makeVert = [&](const FTransform* pt) -> UrGLVertex {
            UrGLVertex v{};
            v.pos[0] = pt->Point.X;
            v.pos[1] = pt->Point.Y;
            v.pos[2] = pt->Point.Z;
            v.norm[0] = facet.MapCoords.ZAxis.X;
            v.norm[1] = facet.MapCoords.ZAxis.Y;
            v.norm[2] = facet.MapCoords.ZAxis.Z;
            v.diffuse = 0xffffffffu;
            v.specular = 0u;

            const FVector rel = SubVec(pt->Point, facet.MapCoords.Origin);
            const float u = DotVec(rel, facet.MapCoords.XAxis);
            const float vv = DotVec(rel, facet.MapCoords.YAxis);
            v.uv0[0] = (u - tex.Pan.X) * invDiffU;
            v.uv0[1] = (vv - tex.Pan.Y) * invDiffV;
            if (lmKey) {
                const FTextureInfo& lm = *surface.LightMap;
                v.uv1[0] = (u - lm.Pan.X + 0.5f * lm.UScale) * invLmU;
                v.uv1[1] = (vv - lm.Pan.Y + 0.5f * lm.VScale) * invLmV;
                if (std::isfinite(v.uv1[0]) && std::isfinite(v.uv1[1])) {
                    lmMinU = std::min(lmMinU, v.uv1[0]);
                    lmMinV = std::min(lmMinV, v.uv1[1]);
                    lmMaxU = std::max(lmMaxU, v.uv1[0]);
                    lmMaxV = std::max(lmMaxV, v.uv1[1]);
                }
            }
            if (macroKey) {
                const FTextureInfo& macro = *surface.MacroTexture;
                v.uv2[0] = (u - macro.Pan.X) * invMacroU;
                v.uv2[1] = (vv - macro.Pan.Y) * invMacroV;
            }
            if (fogKey) {
                const FTextureInfo& fm = *surface.FogMap;
                v.uv3[0] = (u - fm.Pan.X + 0.5f * fm.UScale) * invFogU;
                v.uv3[1] = (vv - fm.Pan.Y + 0.5f * fm.VScale) * invFogV;
            }
            if (detKey) {
                const FTextureInfo& det = *surface.DetailTexture;
                v.uv4[0] = (u - det.Pan.X) * invDetU;
                v.uv4[1] = (vv - det.Pan.Y) * invDetV;
            }
            return v;
        };

        const float ratioU = (detKey && invDiffU != 0.0f) ? (invDetU / invDiffU) : 0.0f;
        const float ratioV = (detKey && invDiffV != 0.0f) ? (invDetV / invDiffV) : 0.0f;
        const float effDetScale = (detKey && std::isfinite(ratioU)) ? ratioU : 0.0f;
        const float effDetScaleV = (detKey && std::isfinite(ratioV)) ? ratioV : 0.0f;

        std::size_t addVerts = 0;
        for (FSavedPoly* poly = facet.Polys; poly; poly = poly->Next) {
            if (poly->NumPts >= 3) {
                addVerts += static_cast<std::size_t>(poly->NumPts - 2) * 3u;
            }
        }
        if (addVerts == 0) return;

        const bool allowComplexBatch = !realtimeChanged && (!lmKey || !s.backend.BicubicLightmaps());
        auto& b = s.batch;
        const bool canAppend =
            allowComplexBatch && b.kind == DeviceState::BatchKind::Complex &&
            b.texKey == texKey && b.lmKey == lmKey && b.macroKey == macroKey &&
            b.fogKey == fogKey && b.detKey == detKey && b.polyFlags == polyFlags &&
            b.detailScale == effDetScale && b.detailScaleV == effDetScaleV &&
            (b.verts.size() + addVerts <= DeviceState::kMaxBatchVerts);

        if (!canAppend) {
            FlushBatch(s);
            urgl::MaterialDesc mat{};
            mat.mode = urgl::MaterialMode::Simple;
            mat.useVertexColor = false;
            mat.modulateLighting2X = true;
            mat.zTest = true;
            mat.zWrite = WritesDepth(polyFlags);
            ConfigureBlendFromPolyFlags(polyFlags, mat);

            mat.stages[0].texCacheId = texKey;
            mat.stages[0].isValid = true;
            mat.stages[0].coordSource = 0;

            if (macroKey) {
                mat.hasMacro = true;
                mat.stages[2].texCacheId = macroKey;
                mat.stages[2].isValid = true;
                mat.stages[2].coordSource = 2;
            }
            if (fogKey) {
                mat.hasFogMap = true;
                mat.stages[3].texCacheId = fogKey;
                mat.stages[3].isValid = true;
                mat.stages[3].coordSource = 3;
            }
            if (detKey) {
                mat.hasDetail = true;
                mat.detailCacheId = detKey;
                mat.detailUsesTexCoord = true;
                mat.detailScale = effDetScale;
                mat.detailScaleV = effDetScaleV;
                mat.stages[4].coordSource = 4;
            }
            ApplySidecar(s, tex, texKey, polyFlags, mat, realtimeChanged);

            b.kind = DeviceState::BatchKind::Complex;
            b.texKey = texKey;
            b.lmKey = lmKey;
            b.macroKey = macroKey;
            b.fogKey = fogKey;
            b.detKey = detKey;
            b.polyFlags = polyFlags;
            b.detailScale = effDetScale;
            b.detailScaleV = effDetScaleV;
            b.hasLmBounds = false;
            b.mat = mat;
            b.verts.clear();
        }

        b.verts.reserve(b.verts.size() + addVerts);
        for (FSavedPoly* poly = facet.Polys; poly; poly = poly->Next) {
            if (poly->NumPts < 3) continue;
            const UrGLVertex v0 = makeVert(poly->Pts[0]);
            for (INT i = 1; i + 1 < poly->NumPts; ++i) {
                b.verts.push_back(v0);
                b.verts.push_back(makeVert(poly->Pts[i]));
                b.verts.push_back(makeVert(poly->Pts[i + 1]));
            }
        }
        if (!allowComplexBatch) {
            if (lmKey != 0 && lmMinU <= lmMaxU && lmMinV <= lmMaxV) {
                b.hasLmBounds = true;
                b.lmMinU = lmMinU;
                b.lmMinV = lmMinV;
                b.lmMaxU = lmMaxU;
                b.lmMaxV = lmMaxV;
            }
            FlushBatch(s);
        }
    } catch (...) {
    }
}

void DeviceDrawGouraudPolygon(UUrGLRenderDevice* self, FSceneNode* frame, FTextureInfo& info,
                              FTransTexture** pts, int numPts, DWORD polyFlags,
                              FSpanBuffer* /*span*/) {
    try {
        if (!self || !self->Device || !frame || !pts || numPts < 3) return;
        DeviceState& s = *self->Device;
        if (!s.backend.Ready()) return;
        if (polyFlags & PF_Invisible) return;

        const bool realtimeChanged = (info.bRealtimeChanged != 0);
        const std::uint64_t texKey = EnsureTexture(s, info, polyFlags, false, false);
        if (!texKey) return;

        const float invU = SafeInvScale(info.UScale, info.USize);
        const float invV = SafeInvScale(info.VScale, info.VSize);
        const bool modulated = (polyFlags & PF_Modulated) != 0;
        const bool unlit = (polyFlags & PF_Unlit) != 0;
        const bool highlighted =
            ((polyFlags & PF_Highlighted) != 0) && !(polyFlags & (PF_Translucent | PF_Modulated));
        const bool alphaBlend = (polyFlags & PF_AlphaBlend) != 0;
        const bool hasFog = ((polyFlags & PF_RenderFog) != 0) && !modulated;

        const bool useOverbright = !modulated && !unlit;
        const auto makeVert = [&](const FTransTexture* pt) -> UrGLVertex {
            UrGLVertex v{};
            v.pos[0] = pt->Point.X;
            v.pos[1] = pt->Point.Y;
            v.pos[2] = pt->Point.Z;
            v.norm[0] = pt->Normal.X;
            v.norm[1] = pt->Normal.Y;
            v.norm[2] = pt->Normal.Z;
            if (modulated) {
                v.diffuse = 0xffffffffu;
            } else if (highlighted) {
                const float a = (pt->Light.W > 0.0f) ? Clamp01(pt->Light.W) : 1.0f;
                const float scale = useOverbright ? 0.5f : 1.0f;
                const float r = unlit ? 1.0f : (pt->Light.X * scale);
                const float g = unlit ? 1.0f : (pt->Light.Y * scale);
                const float b = unlit ? 1.0f : (pt->Light.Z * scale);
                v.diffuse = PackBGRA(FloatToByte(b * a), FloatToByte(g * a),
                                     FloatToByte(r * a), FloatToByte(a));
            } else {
                const float alpha = alphaBlend ? pt->Light.W : 1.0f;
                if (unlit) {
                    v.diffuse = PackBGRA(255, 255, 255, FloatToByte(alpha));
                } else {
                    // UE1 OneXBlending=False: pack pt->Light * 0.5 into 8-bit color and
                    // double in shader (modulate2X) so overbright [0..2.0] highlights survive.
                    const FPlane half{pt->Light.X * 0.5f, pt->Light.Y * 0.5f,
                                      pt->Light.Z * 0.5f, alpha};
                    v.diffuse = PackPlaneBGRA(half, alpha);
                }
            }
            v.specular = hasFog ? PackPlaneBGRA(pt->Fog) : 0u;
            v.uv0[0] = pt->U * invU;
            v.uv0[1] = pt->V * invV;
            return v;
        };

        const std::size_t addVerts = static_cast<std::size_t>(numPts - 2) * 3u;
        auto& b = s.batch;
        const bool canAppend =
            !realtimeChanged && b.kind == DeviceState::BatchKind::Gouraud &&
            b.texKey == texKey && b.polyFlags == polyFlags && b.hasFog == hasFog &&
            b.useOverbright == useOverbright &&
            (b.verts.size() + addVerts <= DeviceState::kMaxBatchVerts);

        if (!canAppend) {
            FlushBatch(s);
            urgl::MaterialDesc mat{};
            mat.mode = urgl::MaterialMode::Simple;
            mat.useVertexColor = true;
            mat.modulateLighting2X = useOverbright;
            mat.useVertexFog = hasFog;
            mat.zTest = true;
            mat.zWrite = WritesDepth(polyFlags);
            ConfigureBlendFromPolyFlags(polyFlags, mat);
            mat.stages[0].texCacheId = texKey;
            mat.stages[0].isValid = true;
            mat.stages[0].coordSource = 0;
            ApplySidecar(s, info, texKey, polyFlags, mat, realtimeChanged);

            b.kind = DeviceState::BatchKind::Gouraud;
            b.texKey = texKey;
            b.polyFlags = polyFlags;
            b.hasFog = hasFog;
            b.useOverbright = useOverbright;
            b.mat = mat;
            b.verts.clear();
        }

        b.verts.reserve(b.verts.size() + addVerts);
        const UrGLVertex v0 = makeVert(pts[0]);
        for (int i = 1; i + 1 < numPts; ++i) {
            b.verts.push_back(v0);
            b.verts.push_back(makeVert(pts[i]));
            b.verts.push_back(makeVert(pts[i + 1]));
        }
        if (realtimeChanged) FlushBatch(s);
    } catch (...) {
    }
}

bool TileStaysInBounds(const FTileRect& t, float maxU, float maxV) {
    const float u0 = t.U;
    const float v0 = t.V;
    const float u1 = t.U + t.UL;
    const float v1 = t.V + t.VL;
    return std::isfinite(u0) && std::isfinite(v0) && std::isfinite(u1) && std::isfinite(v1) &&
           std::min(u0, u1) >= 0.0f && std::max(u0, u1) <= maxU && std::min(v0, v1) >= 0.0f &&
           std::max(v0, v1) <= maxV;
}

void EmitTileRun(DeviceState& s, const FSceneNode* frame, const FTextureInfo& info,
                 const FTileRect* tiles, INT numTiles, FLOAT Z, const FPlane& color,
                 const FPlane& fog, DWORD polyFlags, bool clampUV) {
    const bool realtimeChanged = (info.bRealtimeChanged != 0);
    const std::uint64_t texKey = EnsureTexture(s, info, polyFlags, false, false, clampUV);
    if (!texKey) return;

    const bool hud = Z <= 1.01f;
    const float z = (Z < 0.55f) ? 0.55f : Z;
    const float rprojZ = (frame->RProj.Z != 0.0f && std::isfinite(frame->RProj.Z))
                             ? frame->RProj.Z
                             : 1.0f;
    const float rz = z * rprojZ;
    const float invUSize = (info.USize > 0) ? (1.0f / static_cast<float>(info.USize)) : 0.0f;
    const float invVSize = (info.VSize > 0) ? (1.0f / static_cast<float>(info.VSize)) : 0.0f;
    const bool hasFog = ((polyFlags & PF_RenderFog) != 0) && ((polyFlags & PF_Modulated) == 0);

    std::uint32_t diffuse = 0xffffffffu;
    if (polyFlags & PF_Modulated) {
        diffuse = 0xffffffffu;
    } else if ((polyFlags & PF_Highlighted) && !(polyFlags & (PF_Translucent | PF_Modulated))) {
        const float a = (color.W > 0.0f) ? Clamp01(color.W) : 1.0f;
        diffuse = PackBGRA(FloatToByte(color.Z * a), FloatToByte(color.Y * a),
                           FloatToByte(color.X * a), FloatToByte(a));
    } else if (polyFlags & PF_AlphaBlend) {
        const float a = (color.W > 0.0f) ? Clamp01(color.W) : 1.0f;
        diffuse = PackPlaneBGRA(color, a);
    } else {
        diffuse = PackPlaneBGRA(color, 1.0f);
    }
    const std::uint32_t spec = hasFog ? PackPlaneBGRA(fog) : 0u;

    const std::size_t addVerts = static_cast<std::size_t>(numTiles) * 6u;
    auto& b = s.batch;
    const bool canAppend =
        !realtimeChanged && !s.backend.TracingDraws() && b.kind == DeviceState::BatchKind::Tile &&
        b.texKey == texKey && b.polyFlags == polyFlags && b.hud == hud && b.clampUV == clampUV &&
        b.hasFog == hasFog && (!hud || (b.frameX == frame->X && b.frameY == frame->Y)) &&
        (b.verts.size() + addVerts <= DeviceState::kMaxBatchVerts);

    if (!canAppend) {
        FlushBatch(s);
        urgl::MaterialDesc mat{};
        mat.mode = urgl::MaterialMode::Simple;
        mat.useVertexColor = true;
        mat.useVertexFog = hasFog;
        mat.zTest = (Z > 1.01f);
        mat.zWrite = false;
        mat.softParticle = (Z > 1.01f);
        ConfigureBlendFromPolyFlags(polyFlags, mat);
        mat.stages[0].texCacheId = texKey;
        mat.stages[0].isValid = true;
        mat.stages[0].coordSource = 0;

        b.kind = DeviceState::BatchKind::Tile;
        b.texKey = texKey;
        b.polyFlags = polyFlags;
        b.hud = hud;
        b.clampUV = clampUV;
        b.hasFog = hasFog;
        b.frameX = frame->X;
        b.frameY = frame->Y;
        b.mat = mat;
        b.verts.clear();
    }

    b.verts.reserve(b.verts.size() + addVerts);
    const auto makeCorner = [&](float sx, float sy, float u, float v) -> UrGLVertex {
        UrGLVertex out{};
        out.pos[0] = hud ? sx : (sx - frame->FX2) * rz;
        out.pos[1] = hud ? sy : (sy - frame->FY2) * rz;
        out.pos[2] = hud ? 0.0f : z;
        out.norm[2] = 1.0f;
        out.diffuse = diffuse;
        out.specular = spec;
        out.uv0[0] = u * invUSize;
        out.uv0[1] = v * invVSize;
        return out;
    };

    for (INT i = 0; i < numTiles; ++i) {
        const FTileRect& t = tiles[i];
        const float x0 = t.X;
        const float y0 = t.Y;
        const float x1 = t.X + t.XL;
        const float y1 = t.Y + t.YL;
        const float u0 = t.U;
        const float v0 = t.V;
        const float u1 = t.U + t.UL;
        const float v1 = t.V + t.VL;

        const UrGLVertex tl = makeCorner(x0, y0, u0, v0);
        const UrGLVertex tr = makeCorner(x1, y0, u1, v0);
        const UrGLVertex br = makeCorner(x1, y1, u1, v1);
        const UrGLVertex bl = makeCorner(x0, y1, u0, v1);
        b.verts.push_back(tl);
        b.verts.push_back(tr);
        b.verts.push_back(br);
        b.verts.push_back(tl);
        b.verts.push_back(br);
        b.verts.push_back(bl);
    }

    if (s.backend.TracingDraws()) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "UT99 Tile Z=%.3f n=%d flags=0x%08x transl=%d masked=%d alpha=%d high=%d parent=%d",
                      Z, numTiles, polyFlags, (polyFlags & PF_Translucent) ? 1 : 0,
                      (polyFlags & PF_Masked) ? 1 : 0, (polyFlags & PF_AlphaBlend) ? 1 : 0,
                      (polyFlags & PF_Highlighted) ? 1 : 0, frame->Parent != nullptr ? 1 : 0);
        s.backend.TraceNote(buf);
        FlushBatch(s);
    } else if (realtimeChanged) {
        FlushBatch(s);
    }
}

void EmitTileList(DeviceState& s, const FSceneNode* frame, const FTextureInfo& info,
                  const FTileRect* tiles, INT numTiles, FLOAT Z, const FPlane& color,
                  const FPlane& fog, DWORD polyFlags) {
    if (!frame || !tiles || numTiles <= 0 || !s.backend.Ready()) return;
    if (polyFlags & PF_Invisible) return;
    // Fallback UI transition when EndFlash is missing or late; coronas use PF_Translucent and
    // world sprites use Z > 1.01f.
    if (Z <= 1.01f && !(polyFlags & PF_Translucent) && !s.backend.InUiPhase()) {
        if (s.batch.kind != DeviceState::BatchKind::None &&
            s.batch.kind != DeviceState::BatchKind::Tile) {
            FlushBatch(s);
        }
        if (s.backend.HasPerspectiveDraw()) {
            FlushBatch(s);
            s.backend.BeginUiPhase();
        }
    }

    const bool canClamp = (info.USize > 0 && info.VSize > 0);
    const float maxU = static_cast<float>(info.USize);
    const float maxV = static_cast<float>(info.VSize);
    for (INT start = 0; start < numTiles;) {
        const bool clampUV = canClamp && TileStaysInBounds(tiles[start], maxU, maxV);
        INT end = start + 1;
        while (end < numTiles && (canClamp && TileStaysInBounds(tiles[end], maxU, maxV)) == clampUV) {
            ++end;
        }
        EmitTileRun(s, frame, info, tiles + start, end - start, Z, color, fog, polyFlags, clampUV);
        start = end;
    }
}

void DeviceDrawTile(UUrGLRenderDevice* self, FSceneNode* frame, FTextureInfo& info, FLOAT X,
                    FLOAT Y, FLOAT XL, FLOAT YL, FLOAT U, FLOAT V, FLOAT UL, FLOAT VL,
                    FSpanBuffer* /*span*/, FLOAT Z, FPlane color, FPlane fog, DWORD polyFlags) {
    try {
        if (!self || !self->Device) return;
        const FTileRect rect{X, Y, XL, YL, U, V, UL, VL};
        EmitTileList(*self->Device, frame, info, &rect, 1, Z, color, fog, polyFlags);
    } catch (...) {
    }
}

void DeviceDrawTileList(UUrGLRenderDevice* self, const FSceneNode* frame, const FTextureInfo& info,
                        const FTileRect* tiles, INT numTiles, FSpanBuffer* /*span*/, FLOAT Z,
                        FPlane color, FPlane fog, DWORD polyFlags) {
    try {
        if (!self || !self->Device) return;
        EmitTileList(*self->Device, frame, info, tiles, numTiles, Z, color, fog, polyFlags);
    } catch (...) {
    }
}

void DeviceDraw2DLine(UUrGLRenderDevice* self, FSceneNode* frame, FPlane color, DWORD /*lineFlags*/,
                      FVector p1, FVector p2) {
    try {
        if (!self || !self->Device || !frame || !self->Device->backend.Ready()) return;
        DeviceState& s = *self->Device;
        FlushBatch(s);
        s.vertScratch.resize(2);
        auto& v0 = s.vertScratch[0] = {};
        v0.pos[0] = p1.X;
        v0.pos[1] = p1.Y;
        v0.diffuse = 0xffffffffu;
        auto& v1 = s.vertScratch[1] = {};
        v1.pos[0] = p2.X;
        v1.pos[1] = p2.Y;
        v1.diffuse = 0xffffffffu;

        urgl::MaterialDesc mat{};
        mat.mode = urgl::MaterialMode::Simple;
        mat.blendMode = urgl::BlendMode::Overwrite;
        mat.useConstantColor = true;
        mat.constantColor = {Clamp01(color.X), Clamp01(color.Y), Clamp01(color.Z), 1.0f};
        mat.useVertexColor = false;
        mat.zTest = false;
        mat.zWrite = false;
        mat.twoSided = true;

        ScopedDrawState saved(s.backend);
        SetPixelProjection(s.backend, *frame);
        s.backend.SetLighting(false, false, false, 0, false);
        s.backend.SetMaterial(mat);
        EmitDynamicAndDraw(s, urgl::PrimitiveType::LineList, 1);
    } catch (...) {
    }
}

void DeviceDraw2DPoint(UUrGLRenderDevice* self, FSceneNode* frame, FPlane color,
                       DWORD /*lineFlags*/, FLOAT x1, FLOAT y1, FLOAT x2, FLOAT y2, FLOAT /*Z*/) {
    try {
        if (!self || !self->Device || !frame || !self->Device->backend.Ready()) return;
        DeviceState& s = *self->Device;
        FlushBatch(s);
        if (x2 >= x1) x2 += 1.0f;
        if (y2 >= y1) y2 += 1.0f;

        const auto corner = [](float sx, float sy) -> UrGLVertex {
            UrGLVertex v{};
            v.pos[0] = sx;
            v.pos[1] = sy;
            v.diffuse = 0xffffffffu;
            return v;
        };
        const UrGLVertex tl = corner(x1, y1);
        const UrGLVertex tr = corner(x2, y1);
        const UrGLVertex br = corner(x2, y2);
        const UrGLVertex bl = corner(x1, y2);
        s.vertScratch = {tl, tr, br, tl, br, bl};

        urgl::MaterialDesc mat{};
        mat.mode = urgl::MaterialMode::Simple;
        mat.blendMode = urgl::BlendMode::Overwrite;
        mat.useConstantColor = true;
        mat.constantColor = {Clamp01(color.X), Clamp01(color.Y), Clamp01(color.Z), 1.0f};
        mat.useVertexColor = false;
        mat.zTest = false;
        mat.zWrite = false;
        mat.twoSided = true;

        ScopedDrawState saved(s.backend);
        SetPixelProjection(s.backend, *frame);
        s.backend.SetLighting(false, false, false, 0, false);
        s.backend.SetMaterial(mat);
        EmitDynamicAndDraw(s, urgl::PrimitiveType::TriangleList, 2);
    } catch (...) {
    }
}

void DevicePushHit(UUrGLRenderDevice*, const BYTE*, INT) {}
void DevicePopHit(UUrGLRenderDevice*, INT, UBOOL) {}

void DeviceGetStats(UUrGLRenderDevice*, TCHAR* result) {
    if (result) result[0] = 0;
}

void DeviceReadPixels(UUrGLRenderDevice* self, FColor* pixels) {
    try {
        if (!self || !self->Device || !self->Viewport || !pixels) return;
        DeviceState& s = *self->Device;
        if (!s.context || !s.backend.Ready()) return;
        SDL_Window* window = ViewportWindow(self->Viewport);
        if (!window || !SDL_GL_MakeCurrent(window, s.context)) return;
        s.window = window;
        FlushBatch(s);

        const int w = ViewportInt(self->Viewport, kViewportSizeXOffset);
        const int h = ViewportInt(self->Viewport, kViewportSizeYOffset);
        const int bw = s.backend.Width();
        const int bh = s.backend.Height();
        if (w <= 0 || h <= 0 || bw <= 0 || bh <= 0 || w > bw || h > bh) return;

        const std::size_t count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
        // Engine.so ReadPixels expects top-down BGRA with opaque alpha (verified against OpenGLDrv.so).
        auto* bytes = reinterpret_cast<std::uint8_t*>(pixels);
        s.backend.ReadPixels(w, h, bytes, false);
        for (std::size_t i = 0; i < count; ++i) {
            bytes[i * 4u + 3u] = 255u;
        }
    } catch (...) {
    }
}

void DevicePrecacheTexture(UUrGLRenderDevice* self, FTextureInfo& info, DWORD polyFlags) {
    try {
        if (!self || !self->Device || !MakeDeviceCurrent(*self->Device)) return;
        (void)EnsureTexture(*self->Device, info, polyFlags, false, false);
    } catch (...) {
    }
}

UBOOL DeviceSupportsTextureFormat(UUrGLRenderDevice*, ETextureFormat format) {
    switch (format) {
    case TEXF_P8:
    case TEXF_BGRA8_LM:
    case TEXF_BGRA8:
    case TEXF_RGB8:
    case TEXF_R5G6B5:
    case TEXF_BC1:
    case TEXF_BC1_PA:
    case TEXF_BC2:
    case TEXF_BC3:
        return 1;
    default:
        return 0;
    }
}

bool UpdateOneTextureKey(DeviceState& s, const FTextureInfo& info, std::uint64_t glKey,
                         const TexMeta& meta, INT u, INT v, INT ul, INT vl) {
    if (info.NumMips <= 0 || info.NumMips > 1) return false;
    const FMipmapBase* mip = info.Mips[0];
    if (!mip || !mip->DataPtr || mip->USize <= 0 || mip->VSize <= 0) return false;
    if (meta.width <= 0 || meta.height <= 0) return false;
    if (u < 0 || v < 0 || ul <= 0 || vl <= 0 || u > mip->USize || v > mip->VSize ||
        ul > mip->USize - u || vl > mip->VSize - v || u > meta.width || v > meta.height ||
        ul > meta.width - u || vl > meta.height - v) {
        return false;
    }

    const std::size_t rowPixels = static_cast<std::size_t>(ul);
    const std::size_t numRows = static_cast<std::size_t>(vl);
    if (rowPixels > (std::numeric_limits<std::size_t>::max() / 4u) / numRows) return false;
    s.rectScratch.resize(rowPixels * numRows * 4u);
    const P8Palette palette(info.Format == TEXF_P8 ? info.Palette : nullptr, meta.masked,
                            meta.preserveAlpha);

    for (INT y = 0; y < vl; ++y) {
        const std::size_t srcRowOffset =
            static_cast<std::size_t>(v + y) * static_cast<std::size_t>(mip->USize) +
            static_cast<std::size_t>(u);
        std::uint8_t* dstRow =
            s.rectScratch.data() + static_cast<std::size_t>(y) * rowPixels * 4u;

        if (info.Format == TEXF_BGRA8_LM) {
            const std::uint8_t* src = mip->DataPtr + srcRowOffset * 4u;
            for (INT x = 0; x < ul; ++x) {
                dstRow[x * 4 + 0] = ScaleLmChannel(src[x * 4 + 0], meta.isFogMap);
                dstRow[x * 4 + 1] = ScaleLmChannel(src[x * 4 + 1], meta.isFogMap);
                dstRow[x * 4 + 2] = ScaleLmChannel(src[x * 4 + 2], meta.isFogMap);
                dstRow[x * 4 + 3] = meta.isFogMap ? ScaleLmChannel(src[x * 4 + 3], true) : 255u;
            }
        } else if (info.Format == TEXF_BGRA8) {
            std::memcpy(dstRow, mip->DataPtr + srcRowOffset * 4u, rowPixels * 4u);
        } else if (info.Format == TEXF_RGB8) {
            const std::uint8_t* src = mip->DataPtr + srcRowOffset * 3u;
            for (INT x = 0; x < ul; ++x) {
                dstRow[x * 4 + 0] = src[x * 3 + 2];
                dstRow[x * 4 + 1] = src[x * 3 + 1];
                dstRow[x * 4 + 2] = src[x * 3 + 0];
                dstRow[x * 4 + 3] = 255u;
            }
        } else if (info.Format == TEXF_R5G6B5) {
            const std::uint8_t* src = mip->DataPtr + srcRowOffset * 2u;
            for (INT x = 0; x < ul; ++x) {
                const std::uint16_t p =
                    static_cast<std::uint16_t>(src[x * 2]) |
                    static_cast<std::uint16_t>(src[x * 2 + 1] << 8);
                dstRow[x * 4 + 0] = Expand5(p & 31u);
                dstRow[x * 4 + 1] = Expand6((p >> 5) & 63u);
                dstRow[x * 4 + 2] = Expand5((p >> 11) & 31u);
                dstRow[x * 4 + 3] = 255u;
            }
        } else if (info.Format == TEXF_P8) {
            if (!info.Palette) return false;
            palette.Expand(mip->DataPtr + srcRowOffset, dstRow, rowPixels);
        } else {
            return false;
        }
    }

    return s.backend.UpdateTextureRect(glKey, u, v, ul, vl, s.rectScratch.data());
}

void DeviceUpdateTextureRect(UUrGLRenderDevice* self, FTextureInfo& info, INT u, INT v, INT ul,
                             INT vl) {
    try {
        if (!self || !self->Device || !info.CacheID || !info.Mips[0]) return;
        if (info.NumMips <= 0 || info.NumMips > 1) return;
        switch (info.Format) {
        case TEXF_BGRA8_LM:
        case TEXF_BGRA8:
        case TEXF_RGB8:
        case TEXF_R5G6B5:
        case TEXF_P8:
            break;
        default:
            return;
        }
        const FMipmapBase* mip0 = info.Mips[0];
        if (!mip0 || mip0->USize <= 0 || mip0->VSize <= 0) return;
        if (u < 0 || v < 0 || ul <= 0 || vl <= 0 || u > mip0->USize || v > mip0->VSize ||
            ul > mip0->USize - u || vl > mip0->VSize - v) {
            return;
        }

        DeviceState& s = *self->Device;
        if (!MakeDeviceCurrent(s)) return;
        FlushBatch(s);

        std::uint64_t keys[6];
        const int numKeys = CollectSiblingKeys(info, keys);
        bool anyFound = false;
        for (int i = 0; i < numKeys; ++i) {
            if (s.texMeta.find(keys[i]) != s.texMeta.end()) {
                anyFound = true;
                break;
            }
        }
        // Remember dynamic textures across frames and later clamp/alpha variants.
        s.realtimeChangedKeys.insert(keys, keys + numKeys);
        if (!anyFound) return;

        TextureLoadGuard guard(info);
        if (!info.Mips[0] || !info.Mips[0]->DataPtr) return;

        bool allSucceeded = true;
        for (int i = 0; i < numKeys; ++i) {
            const auto it = s.texMeta.find(keys[i]);
            if (it != s.texMeta.end()) {
                if (!UpdateOneTextureKey(s, info, keys[i], it->second, u, v, ul, vl)) {
                    it->second.stale = true;
                    allSucceeded = false;
                }
            }
        }
        if (allSucceeded) info.bRealtimeChanged = 0;
    } catch (...) {
    }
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
                 RTLD_DL_SYMENT) ||
        !symbol || info.dli_saddr != address) {
        return 0;
    }
    return symbol->st_size;
}

void** DeviceVTable() {
    static void* table[kVtEntries];
    static const bool built = [] {
        if (SymbolSize(URenderDevice469VTable) != sizeof(table)) {
            AbiFailure("URenderDeviceOldUnreal469 vtable size");
        }
        std::memcpy(table, URenderDevice469VTable, sizeof(table));

        Dl_info d1Slot{};
        if (!dladdr(table[SLOT_D1], &d1Slot) || !d1Slot.dli_sname ||
            std::strcmp(d1Slot.dli_sname, "_ZN25URenderDeviceOldUnreal469D2Ev") != 0) {
            AbiFailure("URenderDeviceOldUnreal469 D1/D2 slot");
        }
        Dl_info d0Slot{};
        if (!dladdr(table[SLOT_D0], &d0Slot) || !d0Slot.dli_sname ||
            std::strcmp(d0Slot.dli_sname, "_ZN25URenderDeviceOldUnreal469D0Ev") != 0) {
            AbiFailure("URenderDeviceOldUnreal469 D0 slot");
        }
        Dl_info destroySlot{};
        if (!dladdr(table[SLOT_Destroy], &destroySlot) || !destroySlot.dli_sname ||
            std::strcmp(destroySlot.dli_sname, "_ZN7UObject7DestroyEv") != 0) {
            AbiFailure("URenderDeviceOldUnreal469 Destroy slot");
        }
        Dl_info errSlot{};
        if (!dladdr(table[SLOT_ShutdownAfterError], &errSlot) || !errSlot.dli_sname ||
            std::strcmp(errSlot.dli_sname, "_ZN7UObject18ShutdownAfterErrorEv") != 0) {
            AbiFailure("URenderDeviceOldUnreal469 ShutdownAfterError slot");
        }
        Dl_info stfSlot{};
        if (!dladdr(table[SLOT_SupportsTextureFormat], &stfSlot) || !stfSlot.dli_sname ||
            std::strcmp(stfSlot.dli_sname,
                        "_ZN25URenderDeviceOldUnreal46921SupportsTextureFormatE14ETextureFormat") !=
                0) {
            AbiFailure("URenderDeviceOldUnreal469 SupportsTextureFormat slot");
        }
        if (reinterpret_cast<std::intptr_t>(table[kVtExecOffsetToTop]) !=
            -static_cast<std::intptr_t>(kUObjectSize)) {
            AbiFailure("FExec offset-to-top");
        }

        const auto set = [](int slot, auto* fn) {
            table[slot] = reinterpret_cast<void*>(fn);
        };
        gBaseDestroy = reinterpret_cast<DestroyFn>(table[SLOT_Destroy]);
        gBaseShutdownAfterError = reinterpret_cast<DestroyFn>(table[SLOT_ShutdownAfterError]);
        set(SLOT_D1, &DeviceD1);
        set(SLOT_D0, &DeviceD0);
        set(SLOT_Destroy, &DeviceDestroy);
        set(SLOT_ShutdownAfterError, &DeviceShutdownAfterError);
        set(SLOT_Init, &DeviceInit);
        set(SLOT_SetRes, &DeviceSetRes);
        set(SLOT_Exit, &DeviceExit);
        set(SLOT_Flush, &DeviceFlush);
        // Keep SLOT_Exec and FExec thunk inherited so Engine.so's GetDetailTextures/ToggleDetailTextures work.
        set(SLOT_Lock, &DeviceLock);
        set(SLOT_Unlock, &DeviceUnlock);
        set(SLOT_DrawComplexSurface, &DeviceDrawComplexSurface);
        set(SLOT_DrawGouraudPolygon, &DeviceDrawGouraudPolygon);
        set(SLOT_DrawTile, &DeviceDrawTile);
        // Draw3DLine and Draw2DClippedLine have verified slots only. Keep the engine implementations.
        set(SLOT_Draw2DLine, &DeviceDraw2DLine);
        set(SLOT_Draw2DPoint, &DeviceDraw2DPoint);
        set(SLOT_ClearZ, &DeviceClearZ);
        set(SLOT_PushHit, &DevicePushHit);
        set(SLOT_PopHit, &DevicePopHit);
        set(SLOT_GetStats, &DeviceGetStats);
        set(SLOT_ReadPixels, &DeviceReadPixels);
        set(SLOT_EndFlash, &DeviceEndFlash);
        set(SLOT_SetSceneNode, &DeviceSetSceneNode);
        set(SLOT_PrecacheTexture, &DevicePrecacheTexture);
        // Leave SLOT_DrawGouraudTriangles inherited so Engine.so handles clipping/envmap/culling.
        set(SLOT_SupportsTextureFormat, &DeviceSupportsTextureFormat);
        set(SLOT_UpdateTextureRect, &DeviceUpdateTextureRect);
        set(SLOT_DrawTileList, &DeviceDrawTileList);
        return true;
    }();
    (void)built;
    return table;
}

DWORD CheckedInstanceSize() {
    const std::size_t realClassSize = SymbolSize(&URenderDeviceOldUnreal469::PrivateStaticClass);
    if (!realClassSize || realClassSize > sizeof(UClass)) AbiFailure("sizeof(UClass)");
    return sizeof(UUrGLRenderDevice);
}

} // namespace

void UUrGLRenderDevice::InternalConstructor(void* X) {
    try {
        if (!X) return;
        UObjectBaseConstructor(X);
        auto* self = static_cast<UUrGLRenderDevice*>(X);
        void** table = DeviceVTable();
        void** primary = table + kVtPrimary;
        std::memcpy(X, &primary, sizeof(primary));
        self->ExecBase.VTable = table + kVtExecAddressPoint;
        self->Device = nullptr;
    } catch (...) {
    }
}

void UUrGLRenderDevice::StaticConstructor() {}

extern "C" {
const TCHAR* GPackageUrGLDrv = L"UrGLDrv";
BYTE GLoadedUrGLDrv = 0;
}

UClass UUrGLRenderDevice::PrivateStaticClass(
    EC_NativeConstructor, CheckedInstanceSize(), 0x4u /* CLASS_Config */,
    &URenderDeviceOldUnreal469::PrivateStaticClass, &UObject::PrivateStaticClass,
    FGuid{0, 0, 0, 0}, L"UrGLRenderDevice", GPackageUrGLDrv, L"UrGLDrv",
    0x04084004u /* Public | Standalone | Transient | Native | Marked */,
    &UUrGLRenderDevice::InternalConstructor,
    static_cast<void (UObject::*)()>(&UUrGLRenderDevice::StaticConstructor));

extern "C" {
UClass* autoclassUUrGLRenderDevice = &UUrGLRenderDevice::PrivateStaticClass;
}
#endif // !URGL_UT99_DRAW_TEST
