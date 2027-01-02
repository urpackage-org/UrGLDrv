// UrGLDrv.UrGLRenderDevice for OldUnreal UT99 v469f, Windows x64 and x86 (MSVC ABI).
//
// Engine.dll's URenderDeviceOldUnreal469 primary vtable is cloned at DLL attach time and
// device slots are replaced. The secondary FExec vtable stays inherited so Engine.dll's
// detail-texture commands keep working. No engine .lib files are needed.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../../include/ue1_abi_469_win.h"
#include "../../gl/gl_backend.h"
#include "../../gl/sidecar_pbr.h"
#include "../../gl/urgl_config.h"
#include "../device_lifetime.h"
#include "../win32_3369/win32_mode_select.h"
#include "../win32_3369/win32_platform.h"

extern "C" {
#if defined(URGL_UT99_436)
// Classic retail UT99 v436 exports GPackage as an inline UTF-16LE character array.
__declspec(dllexport) wchar_t GPackage[] = L"UrGLDrv";
#else
// OldUnreal UT99 v469f exports GPackage as a const TCHAR* pointer on both Win64 and Win32.
__declspec(dllexport) const wchar_t* GPackage = L"UrGLDrv";
#endif
__declspec(dllexport) void* autoclassUUrGLRenderDevice = nullptr;
}

#if defined(_WIN64)
#define URGL_HOOK
#define URGL_EDX
#define URGL_EDX_COMMA ,
#define URGL_CALL_THIS
#define URGL_CDECL
#else
#define URGL_HOOK __fastcall
#define URGL_EDX , void*
#define URGL_EDX_COMMA , void*,
#define URGL_CALL_THIS __thiscall
#define URGL_CDECL __cdecl
#endif

namespace {

constexpr DWORD kBlendMask = PF_Translucent | PF_Modulated | PF_Highlighted | PF_AlphaBlend;

// Stock keeps one blend mode per draw. Translucent wins, and takes the others' rules along.
constexpr DWORD OneBlendMode(DWORD flags) {
    return (flags & PF_Translucent) ? (flags & ~(kBlendMask & ~DWORD(PF_Translucent))) : flags;
}

// Only the editor shows selected and flat shaded walls. Some maps were saved with one.
constexpr DWORD SurfaceFlags(DWORD flags, bool editor) {
    return OneBlendMode(editor ? flags : (flags & ~DWORD(PF_Selected | PF_FlatShaded)));
}

// Cut-out pictures: alpha test, and palette entry 0 is clear. Modulated ones are cut out too.
constexpr bool UsesMask(DWORD flags) {
    return (flags & PF_Masked) && !(flags & (PF_Translucent | PF_Highlighted | PF_AlphaBlend));
}

// Masked see-through pictures have no cut-out, but palette entry 0 is black, so it adds nothing.
bool UsesBlackKey(const FTextureInfo& info, DWORD flags) {
    if (info.Format != TEXF_P8 || !info.Palette) return false;
    const FColor& first = info.Palette[0];
    return (flags & PF_Masked) && (flags & PF_Translucent) && (first.R | first.G | first.B) != 0;
}

constexpr bool WritesDepth(DWORD flags) {
    return !(flags & PF_NoOcclude) || (UsesMask(flags) && !(flags & PF_Modulated)) ||
           (flags & PF_Occlude);
}

constexpr bool UsesPaletteAlpha(DWORD flags) {
    return (flags & (PF_Highlighted | PF_AlphaBlend)) && !(flags & (PF_Translucent | PF_Modulated));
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

// Dilate RGB of opaque 8-neighbors into transparent (alpha == 0) texels while keeping alpha == 0
// so bilinear filtering does not bleed black halos around masked cutouts.
void DilateMaskedBGRA(BYTE* dst, INT width, INT height) {
    if (!dst || width <= 0 || height <= 0) return;
    const std::size_t w = static_cast<std::size_t>(width);
    for (INT y = 0; y < height; ++y) {
        const INT yMin = (y > 0) ? (y - 1) : 0;
        const INT yMax = (y + 1 < height) ? (y + 1) : (height - 1);
        for (INT x = 0; x < width; ++x) {
            BYTE* px = dst + (static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)) * 4u;
            if (px[3] != 0) continue;
            const INT xMin = (x > 0) ? (x - 1) : 0;
            const INT xMax = (x + 1 < width) ? (x + 1) : (width - 1);
            unsigned sumB = 0, sumG = 0, sumR = 0, count = 0;
            for (INT ny = yMin; ny <= yMax; ++ny) {
                const std::size_t rowOff = static_cast<std::size_t>(ny) * w;
                for (INT nx = xMin; nx <= xMax; ++nx) {
                    if (nx == x && ny == y) continue;
                    const BYTE* nb = dst + (rowOff + static_cast<std::size_t>(nx)) * 4u;
                    if (nb[3] == 0) continue;
                    sumB += nb[0];
                    sumG += nb[1];
                    sumR += nb[2];
                    ++count;
                }
            }
            if (count > 0) {
                px[0] = static_cast<BYTE>((sumB + count / 2u) / count);
                px[1] = static_cast<BYTE>((sumG + count / 2u) / count);
                px[2] = static_cast<BYTE>((sumR + count / 2u) / count);
                px[3] = 0;
            }
        }
    }
}

// Full uploads and dirty rectangles must expand the same palette identically.
struct P8Palette {
    const FColor* colors;
    bool hasAlpha;
    bool zeroIndex0;
    bool dilateMasked;

    P8Palette(const FColor* palette, bool masked, bool preserveAlpha, bool blackKey = false)
        : colors(palette), hasAlpha(preserveAlpha && HasPaletteAlpha(palette)),
          zeroIndex0(masked || blackKey || (preserveAlpha && !hasAlpha)), dilateMasked(masked) {}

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

    void Expand2D(const BYTE* src, BYTE* dst, INT width, INT height) const {
        if (!src || !dst || width <= 0 || height <= 0) return;
        const std::size_t pixels =
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        Expand(src, dst, pixels);
        if (dilateMasked) DilateMaskedBGRA(dst, width, height);
    }
};

inline std::uint8_t ScaleLmChannel(std::uint8_t c, bool isFogMap) {
    // Per UnTexFmt.h (TEXF_BGRA8_LM / TEXF_RGBA7): highest bit is ignored.
    const unsigned v = static_cast<unsigned>(c) & 0x7Fu;
    if (isFogMap) return static_cast<std::uint8_t>(std::min(255u, (v * 255u) / 127u));
    return static_cast<std::uint8_t>(std::min(255u, v * 2u));
}

inline float DepthToNdcZ(float z) {
    constexpr float zNear = 0.5f;
    constexpr float zFar = 131072.0f;
    constexpr float A = (zFar + zNear) / (zFar - zNear);
    constexpr float C = (-2.0f * zFar * zNear) / (zFar - zNear);
    if (!std::isfinite(z) || z <= zNear) return -1.0f;
    const float cz = std::min(z, zFar);
    return A + C / cz;
}

inline float NdcZToDepth(float ndcZ) {
    constexpr double zNear = 0.5;
    constexpr double zFar = 131072.0;
    constexpr double A = (zFar + zNear) / (zFar - zNear);
    constexpr double C = (-2.0 * zFar * zNear) / (zFar - zNear);
    if (!std::isfinite(ndcZ) || ndcZ <= -1.0f) return static_cast<float>(zNear);
    if (ndcZ >= 1.0f) return static_cast<float>(zFar);
    const double denom = static_cast<double>(ndcZ) - A;
    if (denom >= -1e-12) return static_cast<float>(zFar);
    return static_cast<float>(std::clamp(C / denom, zNear, zFar));
}

// A Draw3DLine in view space, while the engine projects it. The engine clips it at depth 1 and hands
// 1/z to Draw2DLine. Retail v436 then trims it to the screen and may swap its ends, but leaves the
// depths as they were.
struct Line3D {
    float end[2][3];

    template <typename Point>
    Line3D(const FSceneNode& frame, const Point& p1, const Point& p2) {
        const FVector* axes[3] = {&frame.Coords.XAxis, &frame.Coords.YAxis, &frame.Coords.ZAxis};
        const FVector& o = frame.Coords.Origin;
        for (int i = 0; i < 3; ++i) {
            const FVector& a = *axes[i];
            end[0][i] = (p1.X - o.X) * a.X + (p1.Y - o.Y) * a.Y + (p1.Z - o.Z) * a.Z;
            end[1][i] = (p2.X - o.X) * a.X + (p2.Y - o.Y) * a.Y + (p2.Z - o.Z) * a.Z;
        }
    }

    // Depth where the line crosses screen point p, which came with p.Z.
    template <typename Point>
    float Depth(const FSceneNode& frame, const Point& p) const {
        const auto same = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
        const auto passed = [&](float z) { return same(p.Z * std::max(z, 1.0f), 1.0f); };
        // The editor's flat views only divide by Zoom. Stock draws those lines at depth 1.
        const auto flat = [&](const float(&e)[3]) {
            return same(p.X, e[0] / frame.Zoom + frame.FX2) &&
                   same(p.Y, e[1] / frame.Zoom + frame.FY2) && same(p.Z, e[2] / frame.Zoom);
        };
        if (flat(end[0]) || flat(end[1]) || (!passed(end[0][2]) && !passed(end[1][2]))) return 1.0f;
        const float ray[2] = {(p.X - frame.FX2) / frame.Proj.Z, (p.Y - frame.FY2) / frame.Proj.Z};
        const float dz = end[1][2] - end[0][2];
        const float run[2] = {end[1][0] - end[0][0] - ray[0] * dz,
                              end[1][1] - end[0][1] - ray[1] * dz};
        const int i = std::fabs(run[0]) > std::fabs(run[1]) ? 0 : 1;
        if (run[i] == 0) return 1 / p.Z; // seen end-on
        const float t = std::clamp((ray[i] * end[0][2] - end[0][i]) / run[i], 0.0f, 1.0f);
        return std::max(end[0][2] + t * dz, 1.0f);
    }
};

bool ClipSegmentToBox(float x0, float y0, float x1, float y1, float bx0, float by0, float bx1,
                      float by1, float& outT0, float& outT1) {
    float t0 = 0.0f;
    float t1 = 1.0f;
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const auto clip = [&](float p, float q) -> bool {
        if (p == 0.0f) return q >= 0.0f;
        const float r = q / p;
        if (p < 0.0f) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    if (!clip(-dx, x0 - bx0)) return false;
    if (!clip(dx, bx1 - x0)) return false;
    if (!clip(-dy, y0 - by0)) return false;
    if (!clip(dy, by1 - y0)) return false;
    outT0 = t0;
    outT1 = t1;
    return true;
}

struct PolyVert2D {
    float x;
    float y;
    float invZ;
};

template <typename EvalFn>
int ClipPoly3D(const FVector* in, int inCount, FVector* out, int maxOut, EvalFn eval) {
    if (inCount < 3) return 0;
    int outCount = 0;
    for (int i = 0; i < inCount; ++i) {
        const FVector& a = in[i];
        const FVector& b = in[(i + 1 < inCount) ? (i + 1) : 0];
        const float da = eval(a);
        const float db = eval(b);
        if (!std::isfinite(da) || !std::isfinite(db)) return 0;
        const bool aIn = da >= 0.0f;
        const bool bIn = db >= 0.0f;
        if (aIn && outCount < maxOut) out[outCount++] = a;
        if (aIn != bIn && outCount < maxOut) {
            const float denom = da - db;
            if (std::isfinite(denom) && std::fabs(denom) > 1e-12f) {
                const float t = std::clamp(da / denom, 0.0f, 1.0f);
                FVector pt{};
                pt.X = a.X + (b.X - a.X) * t;
                pt.Y = a.Y + (b.Y - a.Y) * t;
                pt.Z = a.Z + (b.Z - a.Z) * t;
                out[outCount++] = pt;
            }
        }
    }
    return outCount;
}

template <typename EvalFn>
int ClipPoly2D(const PolyVert2D* in, int inCount, PolyVert2D* out, int maxOut, EvalFn eval) {
    if (inCount < 3) return 0;
    int outCount = 0;
    for (int i = 0; i < inCount; ++i) {
        const PolyVert2D& a = in[i];
        const PolyVert2D& b = in[(i + 1 < inCount) ? (i + 1) : 0];
        const float da = eval(a);
        const float db = eval(b);
        const bool aIn = da >= 0.0f;
        const bool bIn = db >= 0.0f;
        if (aIn && outCount < maxOut) out[outCount++] = a;
        if (aIn != bIn && outCount < maxOut) {
            const float denom = da - db;
            if (std::isfinite(denom) && std::fabs(denom) > 1e-12f) {
                const float t = std::clamp(da / denom, 0.0f, 1.0f);
                out[outCount++] = {
                    a.x + (b.x - a.x) * t,
                    a.y + (b.y - a.y) * t,
                    a.invZ + (b.invZ - a.invZ) * t,
                };
            }
        }
    }
    return outCount;
}

// Bounds-checked software hit-testing for UnrealEd 2.2 viewports.
struct HitTester {
    bool active = false;
    BYTE* hitData = nullptr;
    INT* hitSize = nullptr;
    INT hitCapacity = 0;
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    bool hitDetected = false;
    float bestZ = std::numeric_limits<float>::infinity();
    float pendingZ = std::numeric_limits<float>::infinity();
    std::size_t rejectedDepth = 0;
    std::vector<BYTE> stack;

    void Begin(BYTE* data, INT* size, INT capacity, INT hitX, INT hitY, INT hitXL, INT hitYL) {
        Reset();
        if (!data || !size || capacity <= 0) return;
        *size = 0;
        active = true;
        hitData = data;
        hitSize = size;
        hitCapacity = capacity;
        const INT xl = std::max<INT>(hitXL, 1);
        const INT yl = std::max<INT>(hitYL, 1);
        minX = static_cast<float>(hitX);
        minY = static_cast<float>(hitY);
        maxX = static_cast<float>(hitX) + static_cast<float>(xl);
        maxY = static_cast<float>(hitY) + static_cast<float>(yl);
        bestZ = std::numeric_limits<float>::infinity();
        pendingZ = std::numeric_limits<float>::infinity();
        hitDetected = false;
        rejectedDepth = 0;
        stack.clear();
    }

    void Reset() {
        active = false;
        hitData = nullptr;
        hitSize = nullptr;
        hitCapacity = 0;
        hitDetected = false;
        bestZ = std::numeric_limits<float>::infinity();
        pendingZ = std::numeric_limits<float>::infinity();
        rejectedDepth = 0;
        stack.clear();
    }

    void ClearZ() {
        if (!active) return;
        Commit(false);
        bestZ = std::numeric_limits<float>::infinity();
        pendingZ = std::numeric_limits<float>::infinity();
        hitDetected = false;
    }

    void Commit(bool force) {
        if (!active || !hitData || !hitSize || hitCapacity <= 0) return;
        if (rejectedDepth > 0) {
            hitDetected = false;
            pendingZ = std::numeric_limits<float>::infinity();
            return;
        }
        if (!force && !hitDetected) return;
        if (stack.size() > static_cast<std::size_t>(hitCapacity)) {
            hitDetected = false;
            pendingZ = std::numeric_limits<float>::infinity();
            return;
        }
        if (!stack.empty()) std::memcpy(hitData, stack.data(), stack.size());
        *hitSize = static_cast<INT>(stack.size());
        if (hitDetected) bestZ = std::min(bestZ, pendingZ);
        hitDetected = false;
        pendingZ = std::numeric_limits<float>::infinity();
    }

    void Push(const BYTE* data, INT count) {
        if (!active || !data || count <= 0) return;
        if (rejectedDepth > 0) {
            ++rejectedDepth;
            return;
        }
        Commit(false);
        const std::size_t n = static_cast<std::size_t>(count);
        constexpr std::size_t kMaxHitStackBytes = 1024u * 1024u;
        if (n > kMaxHitStackBytes || stack.size() > kMaxHitStackBytes - n) {
            ++rejectedDepth;
            return;
        }
        stack.insert(stack.end(), data, data + n);
    }

    void Pop(INT count, UBOOL bForce) {
        if (!active) return;
        if (rejectedDepth > 0) {
            if (count > 0) --rejectedDepth;
            hitDetected = false;
            pendingZ = std::numeric_limits<float>::infinity();
            return;
        }
        Commit(bForce != 0);
        if (count <= 0) return;
        const std::size_t n = static_cast<std::size_t>(count);
        if (n >= stack.size()) stack.clear();
        else stack.resize(stack.size() - n);
    }

    void RecordHit(float z, bool depthTested) {
        if (!active || rejectedDepth > 0) return;
        if (!depthTested) {
            hitDetected = true;
            pendingZ = 0.0f;
        } else if (std::isfinite(z) && z <= bestZ) {
            hitDetected = true;
            pendingZ = std::min(pendingZ, z);
        }
    }

    bool EffectiveHitRect(const FSceneNode& frame, float& effMinX, float& effMinY,
                          float& effMaxX, float& effMaxY) const {
        if (frame.X <= 0 || frame.Y <= 0) return false;
        const float vpMinX = static_cast<float>(frame.XB);
        const float vpMinY = static_cast<float>(frame.YB);
        const float vpMaxX = vpMinX + static_cast<float>(frame.X);
        const float vpMaxY = vpMinY + static_cast<float>(frame.Y);
        effMinX = std::max(minX, vpMinX);
        effMinY = std::max(minY, vpMinY);
        effMaxX = std::min(maxX, vpMaxX);
        effMaxY = std::min(maxY, vpMaxY);
        return effMinX < effMaxX && effMinY < effMaxY;
    }

    void TestRect(const FSceneNode& frame, float x0, float y0, float x1, float y1, float z,
                  bool depthTested) {
        if (!active || rejectedDepth > 0) return;
        if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) {
            return;
        }
        float effMinX = 0.0f, effMinY = 0.0f, effMaxX = 0.0f, effMaxY = 0.0f;
        if (!EffectiveHitRect(frame, effMinX, effMinY, effMaxX, effMaxY)) return;
        const float rx0 = std::min(x0, x1);
        const float rx1 = std::max(x0, x1);
        const float ry0 = std::min(y0, y1);
        const float ry1 = std::max(y0, y1);
        if (rx0 < rx1 && ry0 < ry1 && rx1 > effMinX && rx0 < effMaxX && ry1 > effMinY &&
            ry0 < effMaxY) {
            RecordHit(z, depthTested);
        }
    }

    void TestSegment(const FSceneNode& frame, float x0, float y0, float x1, float y1, float z0,
                     float z1, bool depthTested) {
        if (!active || rejectedDepth > 0) return;
        if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) {
            return;
        }
        float effMinX = 0.0f, effMinY = 0.0f, effMaxX = 0.0f, effMaxY = 0.0f;
        if (!EffectiveHitRect(frame, effMinX, effMinY, effMaxX, effMaxY)) return;
        float t0 = 0.0f;
        float t1 = 1.0f;
        if (!ClipSegmentToBox(x0, y0, x1, y1, effMinX, effMinY, effMaxX, effMaxY, t0, t1)) return;
        float z = 0.0f;
        if (depthTested) {
            const float ndcZ0 = DepthToNdcZ(z0);
            const float ndcZ1 = DepthToNdcZ(z1);
            const float ndcAtT0 = ndcZ0 + (ndcZ1 - ndcZ0) * t0;
            const float ndcAtT1 = ndcZ0 + (ndcZ1 - ndcZ0) * t1;
            z = NdcZToDepth(std::min(ndcAtT0, ndcAtT1));
        }
        RecordHit(z, depthTested);
    }

    void TestTriangle3D(const FSceneNode& frame, const FVector& p0, const FVector& p1,
                        const FVector& p2) {
        if (!active || rejectedDepth > 0) return;
        if (!std::isfinite(frame.Proj.Z) || frame.Proj.Z <= 0.0f ||
            !std::isfinite(frame.FX2) || !std::isfinite(frame.FY2)) {
            return;
        }
        if (!std::isfinite(p0.X) || !std::isfinite(p0.Y) || !std::isfinite(p0.Z) ||
            !std::isfinite(p1.X) || !std::isfinite(p1.Y) || !std::isfinite(p1.Z) ||
            !std::isfinite(p2.X) || !std::isfinite(p2.Y) || !std::isfinite(p2.Z)) {
            return;
        }
        float effMinX = 0.0f, effMinY = 0.0f, effMaxX = 0.0f, effMaxY = 0.0f;
        if (!EffectiveHitRect(frame, effMinX, effMinY, effMaxX, effMaxY)) return;

        constexpr float zNear = 0.5f;
        constexpr float zFar = 131072.0f;
        constexpr int kMaxClipVerts = 16;

        FVector bufA[kMaxClipVerts]{};
        FVector bufB[kMaxClipVerts]{};
        bufA[0] = p0;
        bufA[1] = p1;
        bufA[2] = p2;
        int n = 3;

        // (a) Near plane: Z >= 0.5f
        n = ClipPoly3D(bufA, n, bufB, kMaxClipVerts,
                       [&](const FVector& v) { return v.Z - zNear; });
        if (n < 3) return;

        // (b) Far plane: Z <= 131072.0f
        n = ClipPoly3D(bufB, n, bufA, kMaxClipVerts,
                       [&](const FVector& v) { return zFar - v.Z; });
        if (n < 3) return;

        // (c) Optional NearClip plane matching SetSceneNode: dot(p, NearClip.XYZ) - W >= 0
        const float ncLenSq = frame.NearClip.X * frame.NearClip.X +
                              frame.NearClip.Y * frame.NearClip.Y +
                              frame.NearClip.Z * frame.NearClip.Z;
        const bool useClip = (ncLenSq > 1e-6f) && std::isfinite(ncLenSq) &&
                             std::isfinite(frame.NearClip.W);
        const FVector* clipped = bufA;
        if (useClip) {
            n = ClipPoly3D(bufA, n, bufB, kMaxClipVerts, [&](const FVector& v) {
                return v.X * frame.NearClip.X + v.Y * frame.NearClip.Y + v.Z * frame.NearClip.Z -
                       frame.NearClip.W;
            });
            if (n < 3) return;
            clipped = bufB;
        }

        PolyVert2D polyA[kMaxClipVerts]{};
        PolyVert2D polyB[kMaxClipVerts]{};
        float polyMinX = std::numeric_limits<float>::infinity();
        float polyMinY = std::numeric_limits<float>::infinity();
        float polyMaxX = -std::numeric_limits<float>::infinity();
        float polyMaxY = -std::numeric_limits<float>::infinity();
        float minVertZ = std::numeric_limits<float>::infinity();
        float maxVertZ = -std::numeric_limits<float>::infinity();
        for (int i = 0; i < n; ++i) {
            const float z = std::clamp(clipped[i].Z, zNear, zFar);
            const float rz = 1.0f / z;
            const float proj = frame.Proj.Z * rz;
            const float sx = static_cast<float>(frame.XB) + frame.FX2 + clipped[i].X * proj;
            const float sy = static_cast<float>(frame.YB) + frame.FY2 + clipped[i].Y * proj;
            if (!std::isfinite(sx) || !std::isfinite(sy)) return;
            polyA[i] = {sx, sy, rz};
            polyMinX = std::min(polyMinX, sx);
            polyMinY = std::min(polyMinY, sy);
            polyMaxX = std::max(polyMaxX, sx);
            polyMaxY = std::max(polyMaxY, sy);
            minVertZ = std::min(minVertZ, z);
            maxVertZ = std::max(maxVertZ, z);
        }
        if (polyMaxX <= effMinX || polyMinX >= effMaxX ||
            polyMaxY <= effMinY || polyMinY >= effMaxY) {
            return;
        }

        int count = ClipPoly2D(polyA, n, polyB, kMaxClipVerts,
                               [&](const PolyVert2D& v) { return v.x - effMinX; });
        if (count < 3) return;
        count = ClipPoly2D(polyB, count, polyA, kMaxClipVerts,
                           [&](const PolyVert2D& v) { return effMaxX - v.x; });
        if (count < 3) return;
        count = ClipPoly2D(polyA, count, polyB, kMaxClipVerts,
                           [&](const PolyVert2D& v) { return v.y - effMinY; });
        if (count < 3) return;
        count = ClipPoly2D(polyB, count, polyA, kMaxClipVerts,
                           [&](const PolyVert2D& v) { return effMaxY - v.y; });
        if (count < 3) return;

        float twiceArea = 0.0f;
        for (int i = 1; i + 1 < count; ++i) {
            const float ax = polyA[i].x - polyA[0].x;
            const float ay = polyA[i].y - polyA[0].y;
            const float bx = polyA[i + 1].x - polyA[0].x;
            const float by = polyA[i + 1].y - polyA[0].y;
            twiceArea += ax * by - ay * bx;
        }
        const float area = 0.5f * std::fabs(twiceArea);
        if (!std::isfinite(area) || area <= 1e-6f) return;

        float maxInvZ = 0.0f;
        for (int i = 0; i < count; ++i) {
            if (std::isfinite(polyA[i].invZ) && polyA[i].invZ > maxInvZ) {
                maxInvZ = polyA[i].invZ;
            }
        }
        if (maxInvZ <= 1e-9f) return;
        const float hitZ = std::clamp(1.0f / maxInvZ, minVertZ, maxVertZ);
        RecordHit(hitZ, true);
    }
};

inline std::uint32_t PackBGRA(std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a) {
    return static_cast<std::uint32_t>(b) | (static_cast<std::uint32_t>(g) << 8) |
           (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(a) << 24);
}

#if defined(URGL_UT99_436)
// Retail lays half a dark blue over selected walls, and draws flat shaded ones like any other.
constexpr DWORD kEditorMarks = PF_Selected;
inline FColor EditorMark(DWORD, FColor) { return {0, 0, 128, 128}; }
#else
constexpr DWORD kEditorMarks = PF_Selected | PF_FlatShaded;

// The color the editor lays over a marked wall. The wall shows through by 1 - alpha.
inline FColor EditorMark(DWORD flags, FColor color) {
    const bool selected = (flags & PF_Selected) != 0;
    if (!(flags & PF_FlatShaded)) return {0, 0, 31, 31};
    const auto level = [selected](BYTE c) {
        return static_cast<BYTE>(selected ? std::min(c * 3 / 2, 255) : c);
    };
    return {level(color.R), level(color.G), level(color.B), BYTE(selected ? 255 : 216)};
}
#endif

constexpr std::uint64_t kMaskedP8Salt = 0x9e3779b97f4a7c15ULL;
constexpr std::uint64_t kAlphaP8Salt = 0x517cc1b727220a95ULL;
constexpr std::uint64_t kBlackKeyP8Salt = 0x6a09e667f3bcc909ULL;  // hash salt, sqrt(2) bits, not a secret (gitleaks:allow)
constexpr std::uint64_t kClampTileSalt = 0x2545f4914f6cdd1dULL;

std::uint64_t MakeTextureKey(const FTextureInfo& info, DWORD polyFlags, bool clampTile) {
    std::uint64_t key = static_cast<std::uint64_t>(info.CacheID);
    if (info.Format == TEXF_P8) {
        if (UsesMask(polyFlags)) key ^= kMaskedP8Salt;
        if (UsesPaletteAlpha(polyFlags)) key ^= kAlphaP8Salt;
        if (UsesBlackKey(info, polyFlags)) key ^= kBlackKeyP8Salt;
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
    }
    if (UsesMask(polyFlags)) {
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

namespace {

namespace fs = std::filesystem;

#if !defined(URGL_UT99_436)
constexpr std::int32_t kDefaultMaxTextureSize = 4096;
#endif

struct Imports {
    void* uclassConstructor = nullptr;
    UClass* objectStaticClass = nullptr;
    FOutputDevice** log = nullptr;
    void(URGL_CDECL* logf)(FOutputDevice*, const TCHAR*, ...) = nullptr;
    const TCHAR*(URGL_CALL_THIS* getFullName)(const UObject*, TCHAR*) = nullptr;
    void(URGL_CDECL* uobjectDelete)(void*, std::size_t) = nullptr;
    const UBOOL* isEditor = nullptr; // optional; missing means a game

    UClass* renderDeviceStaticClass = nullptr;
    void*(URGL_CALL_THIS* renderDeviceCtor)(void*) = nullptr;
    void(URGL_CALL_THIS* renderDeviceDtor)(void*) = nullptr;
    void** renderDeviceVTable = nullptr;
    void** renderDeviceExecVTable = nullptr;
    void(URGL_CALL_THIS* texLoad)(FTextureInfo*) = nullptr;
    void(URGL_CALL_THIS* texUnload)(FTextureInfo*) = nullptr;
};

Imports gImports{};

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
    INT realtimeChangeRecord = 0;
    bool hasRealtimeRecord = false;
    ETextureFormat format = TEXF_P8;
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool masked = false;
    bool preserveAlpha = false;
    bool blackKey = false;
    bool isLightmap = false;
    bool isFogMap = false;
    bool clamped = false;
    bool stale = false;
};

// Decodes UTF-16LE to UTF-8, replacing unpaired surrogates with U+FFFD.
std::string WideToUtf8(const TCHAR* in) {
    std::string out;
    if (!in) return out;
    for (const TCHAR* p = in; *p;) {
        std::uint32_t cp = static_cast<std::uint16_t>(*p++);
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
            const std::uint32_t lo = static_cast<std::uint16_t>(*p);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                ++p;
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
            } else {
                cp = 0xFFFDu;
            }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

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

inline float Clamp01(float v) {
    if (!(v > 0.0f)) return 0.0f;
    return v > 1.0f ? 1.0f : v;
}

inline std::uint8_t FloatToByte(float v) {
    return static_cast<std::uint8_t>(Clamp01(v) * 255.0f + 0.5f);
}

inline std::uint32_t PackPlaneBGRA(const FPlane& p, float alphaOverride = -1.0f) {
    const float a = alphaOverride >= 0.0f ? alphaOverride : p.W;
    return PackBGRA(FloatToByte(p.Z), FloatToByte(p.Y), FloatToByte(p.X), FloatToByte(a));
}

inline float DotVec(const FVector& a, const FVector& b) {
    return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
}

inline FVector SubVec(const FVector& a, const FVector& b) {
    FVector out{};
    out.X = a.X - b.X;
    out.Y = a.Y - b.Y;
    out.Z = a.Z - b.Z;
    return out;
}

inline float SafeInvScale(FLOAT scale, INT size) {
    const float denom = scale * static_cast<float>(size);
    return (denom != 0.0f && std::isfinite(denom)) ? (1.0f / denom) : 0.0f;
}

inline std::uint8_t Expand5(unsigned v) { return static_cast<std::uint8_t>((v << 3) | (v >> 2)); }
inline std::uint8_t Expand6(unsigned v) { return static_cast<std::uint8_t>((v << 2) | (v >> 4)); }

void SyncViewport(urgl::UrGLBackend& backend, INT xb, INT yb, INT w, INT h) {
    if (w <= 0 || h <= 0) return;
    const urgl::Rect& cur = backend.State().viewport;
    if (cur.x != xb || cur.y != yb || cur.w != w || cur.h != h) {
        backend.SetViewport(xb, yb, w, h);
    }
}

fs::path ModuleDir() {
    wchar_t path[1024]{};
    if (!urgl_win32::ModuleFilePath(path, 1024)) return {};
    return fs::path(path).parent_path();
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
    return urgl::LoadConfig(inis, nullptr, &Log);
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
        backend.SetLodBias(0.0f); // stock UT99 ships LODBias=0
        ConfigureUt99Sidecars(sidecars, libDir, ec ? fs::path{} : cwd);
        sidecars.SetPbrEnabled(config.sidecarPbr);
        sidecars.SetDiffuseEnabled(config.sidecarDiffuse);
        sidecars.SetHeightEnabled(config.pom);
#if defined(URGL_UT99_436)
        shaderAlphaHud = config.shaderAlphaHud.value_or(false);
#else
        shaderAlphaHud = config.shaderAlphaHud.value_or(true);
#endif
    }

    urgl::Config config{};
    urgl::UrGLBackend backend{&Log};
    urgl::SidecarStore sidecars{&Log};
    urgl_win32::WglContext gl;
    bool frameActive = false;
    bool flashPending = false;
    bool shaderAlphaHud = true; // ShaderAlphaHUD
    bool alphaHudTiles = false; // ShaderAlphaHUD, from EndFlash until the next Lock
    bool isFullscreen = false;
    urgl_win32::ContextRecovery recovery;
    unsigned lockContextFailures = 0;
    unsigned lockExceptions = 0;
    unsigned unlockExceptions = 0;
    FPlane flashScale{0.5f, 0.5f, 0.5f, 0.0f};
    FPlane flashFog{0.0f, 0.0f, 0.0f, 0.0f};
    int width = 0;
    int height = 0;
    std::unordered_map<std::uint64_t, TexMeta> texMeta;
    std::unordered_map<std::uint64_t, bool> plainTextureClass;
    std::unordered_set<std::uint64_t> warnedAspectIds;
    std::unordered_set<std::uint64_t> realtimeChangedKeys;
    HitTester hit;
    const Line3D* line3D = nullptr; // set during a Draw3DLine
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
        std::int8_t zBias = 0;
        bool hud = false;
        bool clampUV = false;
        bool useOverbright = false;
        bool hasFog = false;
        INT frameXB = 0;
        INT frameYB = 0;
        INT frameX = 0;
        INT frameY = 0;
        float detailScale = 0.0f;
        float detailScaleV = 0.0f;
        float lmMaxU = 1.0f; // the surface's share of its light page
        float lmMaxV = 1.0f;
        urgl::MaterialDesc mat{};
        std::vector<UrGLVertex> verts;
    } batch;
};

struct TextureLoadGuard {
    FTextureInfo* info = nullptr;
    bool loaded = false;

    explicit TextureLoadGuard(FTextureInfo& tex) : info(&tex) {
        if (!gImports.texLoad || !info->Texture) return;
        const int numMips = std::min<int>(info->NumMips, MAX_MIPS);
        bool needsLoad = false;
        for (int i = 0; i < numMips; ++i) {
            if (info->Mips[i] && !info->Mips[i]->DataPtr) {
                needsLoad = true;
                break;
            }
        }
        if (needsLoad) {
            gImports.texLoad(info);
            loaded = true;
        }
    }
    ~TextureLoadGuard() noexcept {
        if (loaded && info && gImports.texUnload) {
            try {
                gImports.texUnload(info);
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
    case TEXF_BC4:
        outFmt = urgl::TexFormat::BC4;
        outBlockBytes = 8;
        return true;
    case TEXF_BC5:
        outFmt = urgl::TexFormat::BC5;
        outBlockBytes = 16;
        return true;
    case TEXF_BC7:
        outFmt = urgl::TexFormat::BC7;
        outBlockBytes = 16;
        return true;
    default:
        return false;
    }
}

bool SafeCompressedMipBytes(INT w, INT h, std::size_t blockBytes, std::size_t& outBytes) {
    if (w <= 0 || h <= 0 || blockBytes == 0) return false;
    const std::size_t bw = (static_cast<std::size_t>(w) + 3u) / 4u;
    const std::size_t bh = (static_cast<std::size_t>(h) + 3u) / 4u;
    const std::size_t maxSz = std::numeric_limits<std::size_t>::max();
    if (bw > maxSz / bh) return false;
    const std::size_t blocks = bw * bh;
    if (blocks > maxSz / blockBytes) return false;
    outBytes = blocks * blockBytes;
    return true;
}

bool ReadRealtimeChangeCount(const FTextureInfo& info, INT& outCount) {
#if !defined(URGL_UT99_436)
    if (info.Texture) {
        outCount = ReadOffset<INT>(info.Texture, kTextureRealtimeChangeCountOffset);
        return true;
    }
#else
    (void)info;
#endif
    outCount = 0;
    return false;
}

bool NeedsRealtimeUpdate(const FTextureInfo& info, const TexMeta* existing) {
    if (info.bRealtimeChanged != 0) return true;
    INT current = 0;
    if (existing && existing->hasRealtimeRecord && ReadRealtimeChangeCount(info, current)) {
        return current != existing->realtimeChangeRecord;
    }
    return false;
}

int CollectSiblingKeys(const FTextureInfo& info, std::uint64_t (&out)[8]) {
    const std::uint64_t baseKey = static_cast<std::uint64_t>(info.CacheID);
    // MakeTextureKey uses at most one of the palette variants at a time.
    constexpr std::uint64_t kSalts[] = {0, kMaskedP8Salt, kAlphaP8Salt, kBlackKeyP8Salt};
    const int variants = (info.Format == TEXF_P8) ? 4 : 1;
    int n = 0;
    for (int v = 0; v < variants; ++v) {
        const std::uint64_t k = baseKey ^ kSalts[v];
        out[n++] = k;
        out[n++] = k ^ kClampTileSalt;
    }
    return n;
}

void FlushBatch(DeviceState& s);

std::uint64_t EnsureTexture(DeviceState& s, const FTextureInfo& infoConst, DWORD polyFlags,
                            bool isLightmap, bool isFogMap, bool clampTile = false,
                            bool* outRealtimeChanged = nullptr) {
    if (outRealtimeChanged) *outRealtimeChanged = false;
    auto& info = const_cast<FTextureInfo&>(infoConst);
    if (!info.CacheID || info.NumMips <= 0 || !info.Mips[0]) return 0;

    const bool paletteTexture = info.Format == TEXF_P8 && !isLightmap && !isFogMap;
    const bool masked = paletteTexture && UsesMask(polyFlags);
    const bool preserveAlpha = paletteTexture && UsesPaletteAlpha(polyFlags);
    const bool blackKey = paletteTexture && UsesBlackKey(info, polyFlags);
    const bool clamp = isLightmap || isFogMap || clampTile;
    const bool saltClamp = !isLightmap && !isFogMap && clampTile;
    const std::uint64_t glKey =
        MakeTextureKey(info, (isLightmap || isFogMap) ? 0u : polyFlags, saltClamp);
    if (!glKey) return 0;

    const auto existingIt = s.texMeta.find(glKey);
    const TexMeta* existing = (existingIt != s.texMeta.end()) ? &existingIt->second : nullptr;
    const std::int32_t prevRevision = existing ? existing->revision : 0;
    const INT mip0Width = (info.Mips[0]->USize > 0) ? info.Mips[0]->USize : info.USize;
    const INT mip0Height = (info.Mips[0]->VSize > 0) ? info.Mips[0]->VSize : info.VSize;
    const bool realtimeDirty = NeedsRealtimeUpdate(info, existing);
    if (outRealtimeChanged) *outRealtimeChanged = realtimeDirty;
    const bool paletteDirty =
        existing && (info.Format == TEXF_P8) && (prevRevision > 0) &&
        (existing->paletteCacheId != static_cast<std::uint64_t>(info.PaletteCacheID));
    const bool roleDirty =
        existing && (prevRevision > 0) &&
        (existing->format != info.Format || existing->width != mip0Width ||
         existing->height != mip0Height || existing->isFogMap != isFogMap ||
         existing->isLightmap != isLightmap || existing->masked != masked ||
         existing->preserveAlpha != preserveAlpha || existing->blackKey != blackKey ||
         existing->clamped != clamp);

    bool deferred = false;
    const bool cached = s.backend.IsTextureCached(glKey, prevRevision, nullptr, &deferred);
    // Wait before loading or converting source pixels. A failed upload never consumes a change.
    if (deferred) return 0;
    if (existing && !realtimeDirty && !paletteDirty && !roleDirty && !existing->stale &&
        prevRevision > 0 && cached) {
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

    const bool needsScratch =
        info.Format == TEXF_P8 || info.Format == TEXF_BGRA8_LM ||
        info.Format == TEXF_R5G6B5 || info.Format == TEXF_RGBA8_;
    s.mipScratch.clear();
    if (needsScratch) {
        s.mipScratch.resize(static_cast<std::size_t>(maxMips));
    }

    const P8Palette palette(info.Format == TEXF_P8 ? info.Palette : nullptr, masked, preserveAlpha,
                            blackKey);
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
            std::size_t mipBytes = 0;
            if (!SafeCompressedMipBytes(mip->USize, mip->VSize, blockBytes, mipBytes)) return 0;
            desc.format = compFmt;
            dst.data = mip->DataPtr;
            dst.size = mipBytes;
        } else if (info.Format == TEXF_BGRA8) {
            desc.format = urgl::TexFormat::RGBA8;
            dst.data = mip->DataPtr;
            dst.size = pixels * 4u;
        } else if (info.Format == TEXF_RGBA8_) {
            desc.format = urgl::TexFormat::RGBA8;
            std::vector<std::uint8_t>& buf = s.mipScratch[static_cast<std::size_t>(m)];
            buf.resize(pixels * 4u);
            for (std::size_t i = 0; i < pixels; ++i) {
                const std::uint8_t* src = mip->DataPtr + i * 4u;
                buf[i * 4 + 0] = src[2];
                buf[i * 4 + 1] = src[1];
                buf[i * 4 + 2] = src[0];
                buf[i * 4 + 3] = src[3];
            }
            dst.data = buf.data();
            dst.size = buf.size();
        } else if (info.Format == TEXF_RGB8) {
            desc.format = urgl::TexFormat::RGB8;
            dst.data = mip->DataPtr;
            dst.size = pixels * 3u;
        } else if (info.Format == TEXF_R8) {
            desc.format = urgl::TexFormat::L8;
            dst.data = mip->DataPtr;
            dst.size = pixels;
        } else if (info.Format == TEXF_RG8) {
            desc.format = urgl::TexFormat::RG8;
            dst.data = mip->DataPtr;
            dst.size = pixels * 2u;
        } else if (info.Format == TEXF_P8) {
            if (!info.Palette) return 0;
            desc.format = urgl::TexFormat::RGBA8;
            std::vector<std::uint8_t>& buf = s.mipScratch[static_cast<std::size_t>(m)];
            buf.resize(pixels * 4u);
            palette.Expand2D(mip->DataPtr, buf.data(), mip->USize, mip->VSize);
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
    meta.hasRealtimeRecord = ReadRealtimeChangeCount(info, meta.realtimeChangeRecord);
    meta.format = info.Format;
    meta.width = desc.width;
    meta.height = desc.height;
    meta.masked = masked;
    meta.preserveAlpha = preserveAlpha;
    meta.blackKey = blackKey;
    meta.isLightmap = isLightmap;
    meta.isFogMap = isFogMap;
    meta.clamped = clamp;
    meta.stale = false;
    s.texMeta[glKey] = meta;
    if (realtimeDirty) {
        std::uint64_t sibKeys[8];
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

struct ResolvedSidecar {
    const urgl::SidecarLookupResult* maps;
    bool isPlainTexture;
};

ResolvedSidecar ResolveSidecar(DeviceState& s, const FTextureInfo& info, std::uint64_t glKey,
                               bool clamp) {
    const bool wantPbr = s.backend.SidecarPbrEnabled();
    const bool wantDiff = s.backend.SidecarDiffuseEnabled();
    if (!info.Texture || !gImports.getFullName || (!wantPbr && !wantDiff) ||
        !s.sidecars.Active()) {
        return {};
    }

    const urgl::TexClamp clampMode = clamp ? urgl::TexClamp::Clamp : urgl::TexClamp::Wrap;
    const urgl::SidecarLookupResult* side = s.sidecars.Find(glKey);
    if (side) {
        const auto lost = [&s](std::uint64_t id) {
            return id != 0 && !s.backend.ResourceCached(id);
        };
        if (lost(side->diffuseId) || lost(side->normalId) || lost(side->ormId) ||
            lost(side->emissiveId)) {
            s.sidecars.Forget(glKey, true);
            s.plainTextureClass.erase(glKey);
            side = nullptr;
        }
    }
    if (side) {
        const auto cls = s.plainTextureClass.find(glKey);
        if (cls != s.plainTextureClass.end()) return {side, cls->second};
    }
    TCHAR wideName[1024]{};
    const TCHAR* full =
        gImports.getFullName(reinterpret_cast<const UObject*>(info.Texture), wideName);
    const std::string fullUtf8 = full ? WideToUtf8(full) : std::string{};
    const bool isPlainTexture = (fullUtf8.rfind("Texture ", 0) == 0);
    s.plainTextureClass[glKey] = isPlainTexture;
    if (!side) {
        std::string pkg;
        std::string tex;
        if (!fullUtf8.empty()) urgl::ParseUTextureFullName(fullUtf8.c_str(), pkg, tex);
        s.sidecars.SetS3tcUploadEnabled(s.backend.SupportsS3tc());
        side = &s.sidecars.Resolve(
            glKey, pkg, tex,
            [&s, clampMode](std::uint64_t id, const urgl::SidecarTextureData& data) {
                return UploadSidecarTexture(s.backend, id, data, clampMode, clampMode);
            });
    }
    return {side, isPlainTexture};
}

void ApplySidecar(DeviceState& s, const FTextureInfo& info, std::uint64_t glKey,
                  DWORD polyFlags, urgl::MaterialDesc& mat, bool realtimeChanged,
                  bool clamp = false) {
    const auto [side, isPlainTexture] = ResolveSidecar(s, info, glKey, clamp);
    if (!side) return;
    const bool wantPbr = s.backend.SidecarPbrEnabled();
    const bool wantDiff = s.backend.SidecarDiffuseEnabled();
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
        if (ini.eyeProfile) mat.eyeProfile = *ini.eyeProfile;
        if (ini.eyeAmbientLift) mat.eyeAmbientLift = *ini.eyeAmbientLift;
        if (ini.hairProfile) mat.hairProfile = *ini.hairProfile;
        if (ini.hairShift) mat.hairShift = *ini.hairShift;
        if (ini.sheen) mat.sheen = *ini.sheen;
        if (ini.sheenColor) {
            mat.sheenColor = {(*ini.sheenColor)[0], (*ini.sheenColor)[1], (*ini.sheenColor)[2]};
        }
        if (ini.sheenRoughness) mat.sheenRoughness = *ini.sheenRoughness;
        if (ini.clearcoat) mat.clearcoat = *ini.clearcoat;
        if (ini.clearcoatRoughness) mat.clearcoatRoughness = *ini.clearcoatRoughness;
        if (ini.flipNormalY) mat.flipNormalY = *ini.flipNormalY;
        if (ini.alphaCutout) {
            mat.alphaCutout = *ini.alphaCutout;
        } else if (UsesMask(polyFlags)) {
            mat.alphaCutout = 0.5f;
        }

        // Bind _E via Shader self-illumination stage 4 (mask from stage 4 alpha via
        // selfIllumMaskExpr) so stage 5 stays free for UE1 DetailTexture UVs (vStageUV[5]).
        if (side->emissiveId && (polyFlags & PF_Modulated) == 0 && origStage0.isValid &&
            !origStage0.isCubemap && !mat.stages[4].isValid && !mat.stages[4].hasConstColor) {
            mat.stages[4] = origStage0;
            mat.stages[4].texCacheId = side->emissiveId;
            mat.selfIllumMaskExpr = urgl::kExprStageBase + 4;
            mat.legacySlotMask |= (1u << 4);
            mat.legacySlotMask &= ~((1u << 2) | (1u << 3) | (1u << 5));
            if (mat.mode == urgl::MaterialMode::Simple) mat.mode = urgl::MaterialMode::Shader;
        }
    }

    // High-res diffuse replacement (_D): require plain UTexture class and skip realtime/procedural
    // textures (FireTexture/WaterTexture/WetTexture/IceTexture/WaveTexture/ScriptedTexture). It
    // cannot stand in for a see-through picture with a clear color either.
    if (wantDiff && side->diffuseId && isPlainTexture && !UsesBlackKey(info, polyFlags) &&
        info.bRealtime == 0 && info.bParametric == 0 && !realtimeChanged &&
        info.bRealtimeChanged == 0 && s.realtimeChangedKeys.count(glKey) == 0 &&
        origStage0.isValid && !origStage0.isCubemap) {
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
            if (mat.blendMode == urgl::BlendMode::Premultiplied) {
                // Highlighted vertices already carry vertex alpha. Multiply replacement
                // RGB only by the original texture opacity, including any emissive RGB.
                mat.mode = urgl::MaterialMode::Shader;
                mat.legacySlotMask &= ~((1u << 1) | (1u << 2) | (1u << 3) | (1u << 5));
                mat.extraConstColors[0] = {0, 0, 0, 0};
                auto& diffuse = mat.combineNodes[0];
                diffuse.op = urgl::CombineOp::AlphaBlendWithMask;
                diffuse.alphaOp = urgl::AlphaOp::UseMask;
                diffuse.arg1 = urgl::kExprConstBase;
                diffuse.arg2 = urgl::kExprStageBase;
                diffuse.mask = urgl::kExprStageBase + 1;
                mat.diffuseExprRef = urgl::kExprNodeBase;
                mat.numCombineNodes = 1;
                if (mat.stages[4].isValid) {
                    mat.combineNodes[1] = diffuse;
                    mat.combineNodes[1].arg2 = urgl::kExprStageBase + 4;
                    mat.selfIllumExprRef = urgl::kExprNodeBase + 1;
                    mat.numCombineNodes = 2;
                }
            }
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
    if (numTris <= 0 || !s.frameActive || !s.backend.Ready()) {
        b.verts.clear();
        return;
    }

    ScopedDrawState saved(s.backend, kind == DeviceState::BatchKind::Tile && b.hud);
    SyncViewport(s.backend, b.frameXB, b.frameYB, b.frameX, b.frameY);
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
        s.backend.SetLighting(false, b.lmKey != 0, b.useOverbright, b.lmKey, false);
        if (b.lmKey != 0) s.backend.SetLightmapBounds(0.0f, 0.0f, b.lmMaxU, b.lmMaxV);
    }
    const int effZBias = (kind == DeviceState::BatchKind::Gouraud) ? static_cast<int>(b.zBias) : 0;
    s.backend.State().zBias = effZBias;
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
    if (effZBias != 0) s.backend.State().zBias = 0;
    b.verts.clear();
}

int ViewportInt(UViewport* viewport, std::size_t offset) {
    return ReadOffset<INT>(viewport, offset);
}

void* ViewportSlot(UViewport* viewport, std::size_t slot) {
    return (*reinterpret_cast<void***>(viewport))[slot];
}

void* ViewportWindow(UViewport* viewport) {
    using Fn = void*(URGL_CALL_THIS*)(UViewport*);
    return reinterpret_cast<Fn>(ViewportSlot(viewport, kViewportGetWindowSlot))(viewport);
}

void SyncViewportBrightness(UViewport* viewport, urgl::UrGLBackend& backend) {
    const void* client = ReadOffset<void*>(viewport, kUObjectOuterOffset);
    if (!client) return;
    const FLOAT brightness = ReadOffset<FLOAT>(client, kUClientBrightnessOffset);
    if (!std::isfinite(brightness) || brightness < 0.0f || brightness > 4.0f) return;
#if defined(URGL_UT99_436)
    // UT99 Brightness maps to gamma = Brightness * 2.0 in stock OpenGLDrv (0.5 -> 1.0 identity).
    const float gamma = std::clamp(brightness * 2.0f, 0.5f, 2.5f);
    backend.SetColorCorrection(0.5f, 0.5f, gamma);
#else
    // Stock 469 limits 2 x Brightness to 0.05 .. 2.99. The composite shader holds the curve.
    backend.SetColorCorrection(std::clamp(brightness, 0.025f, 1.495f), 0.5f,
                               1.0f + urgl::kUt99GammaOffset);
#endif
}

void DestroyContext(DeviceState& s) {
    DiscardBatch(s);
    s.width = s.height = 0;
    if (!s.gl.HasContext()) {
        s.gl.Destroy(); // a set-up that was cut short may still hold the window
        return;
    }
#if defined(URGL_UT99_436)
    // In UT99 436, AMD's 32-bit driver crashes when a context ends right after its objects were
    // deleted. Nothing else shares them, so they can go with the context.
    constexpr bool deleteObjects = false;
#else
    constexpr bool deleteObjects = true;
#endif
    if (s.gl.MakeCurrent() && deleteObjects) {
        s.backend.Shutdown();
    } else {
        s.backend.FlushDiagnostics();
        s.backend.Init(nullptr);
    }
    s.sidecars.Clear();
    s.texMeta.clear(); // but the game's changes to its pictures stay: keep realtimeChangedKeys
    s.plainTextureClass.clear();
    s.warnedAspectIds.clear();
    s.hit.Reset();
    s.frameActive = false;
    s.flashPending = false;
    s.gl.Destroy();
}

bool EnsureContext(DeviceState& s, void* hwnd) {
    if (!hwnd) return false;
    if (s.gl.HasContext()) {
        const bool currentOk =
            s.gl.IsBoundTo(hwnd) ? s.gl.MakeCurrent(hwnd) : s.gl.Rebind(hwnd);
        if (s.backend.Ready() && currentOk) return true;
        DestroyContext(s);
    }
    // UT99 does not use default-framebuffer stencil, so allow stencil-less existing pixel formats
    // (such as a window previously configured by stock OpenGLDrv) while still preferring stencil=8.
    bool ok = false;
    try {
        ok = s.gl.Create(hwnd, &Log, /*requireStencil=*/false) &&
             s.backend.Init(&urgl_win32::GetGLProc);
    } catch (...) { // most likely out of memory
        Log("UrGLDrv: exception while setting up OpenGL");
    }
    if (!ok) {
        DestroyContext(s);
        return false;
    }
    s.gl.SetSwapInterval(s.config.vsync ? 1 : 0);
    return true;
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

#if defined(URGL_UT99_436)
class UUrGLRenderDevice : public URenderDevice {
public:
    DeviceState* Device;
};
static_assert(sizeof(UUrGLRenderDevice) == 0xc0);
#else
class UUrGLRenderDevice : public URenderDeviceOldUnreal469 {
public:
    DeviceState* Device;
};
#if defined(_WIN64)
static_assert(sizeof(UUrGLRenderDevice) == 0x578);
#else
static_assert(sizeof(UUrGLRenderDevice) == 0x544);
#endif
#endif

DeviceState& StateOf(UUrGLRenderDevice* self) {
    if (!self->Device) self->Device = new DeviceState();
    return *self->Device;
}

using DeviceCall = urgl::DeviceCall<UUrGLRenderDevice, DeviceState>;

void DeleteDetachedDevice(UUrGLRenderDevice* self, DeviceState* detached) {
    std::unique_ptr<DeviceState> state(detached);
    (void)urgl_win32::RestoreFullscreenMode(self, &Log, /*releaseOwnerOnFailure=*/true);
    DestroyContext(*state);
}

void DeleteDevice(UUrGLRenderDevice* self) {
    if (!self) return;
    DeviceCall::DeferCleanup(self, std::exchange(self->Device, nullptr), &DeleteDetachedDevice);
}

void ApplyDeviceCaps(UUrGLRenderDevice* self) {
    self->SpanBased = 0;
    self->FullscreenOnly = 0;
    self->SupportsFogMaps = 1;
    self->SupportsDistanceFog = 0;
    self->SupportsTC = 1;
    self->PrecacheOnFlip = 0;
    self->SupportsLazyTextures = 0;
    self->PrefersDeferredLoad = 0;

#if !defined(URGL_UT99_436)
    self->NeedsMaskedFonts = 0;
    self->UseLightmapAtlas = 1;
    self->SupportsUpdateTextureRect = 1;
    self->MaxTextureSize = kDefaultMaxTextureSize;
    self->SupportsStaticBsp = 0;
    self->UseAmbientlessLightmaps = 0;
    self->SupportsDrawTileList = 1;
    self->SupportsCoronaDepth = 0;
#endif
}

// --- URenderDeviceOldUnreal469 MSVC vtable hooks ----------------------------

UBOOL URGL_HOOK DeviceSetRes(UUrGLRenderDevice* self URGL_EDX_COMMA INT newX, INT newY,
                             INT newColorBytes, UBOOL fullscreen) {
    if (!self || DeviceCall::Active(self) || !self->Viewport) return 0;
    DeviceCall call(self, &DeleteDetachedDevice);
    urgl_win32::FullscreenSnapshot prevMode{};
    bool displayChanged = false;
    bool viewportResized = false;
    UViewport* viewport = self->Viewport;
    int prevX = 0;
    int prevY = 0;
    int prevColorBytes = 4;
    bool prevFullscreen = false;
    const auto resizeViewport = [viewport, &viewportResized, &call](bool full, int x, int y,
                                                             int colorBytes) {
        using ResizeFn = UBOOL(URGL_CALL_THIS*)(UViewport*, DWORD, INT, INT, INT);
        const DWORD blitFlags = urgl_win32::MakeUt99BlitFlags(full, BLIT_Fullscreen, BLIT_OpenGL,
                                                              BLIT_HardwarePaint);
        if (!reinterpret_cast<ResizeFn>(ViewportSlot(viewport, kViewportResizeSlot))(
                viewport, blitFlags, x, y, colorBytes)) {
            return false;
        }
        if (call.Cancelled()) return false;
        viewportResized = true;
        if (full) {
            void* hwnd = ViewportWindow(viewport);
            if (call.Cancelled()) return false;
            if (!urgl_win32::CoverScreen(hwnd, ViewportInt(viewport, kViewportSizeXOffset),
                                        ViewportInt(viewport, kViewportSizeYOffset))) {
                // A shifted picture is better than a game that does not start.
                Log("UrGLDrv: the fullscreen window does not cover the screen");
            }
        }
        return !call.Cancelled();
    };
    try {
        DeviceState& s = StateOf(self);

        // Our WGL context is always 32-bit RGBA, and modern Windows rejects 16bpp modes (v436 default).
        const INT colorBytes = (newColorBytes >= 4) ? newColorBytes : 4;
        prevX = ViewportInt(viewport, kViewportSizeXOffset);
        prevY = ViewportInt(viewport, kViewportSizeYOffset);
        prevColorBytes = ViewportInt(viewport, kViewportColorBytesOffset);
        prevFullscreen = s.isFullscreen;
        prevMode = urgl_win32::SaveFullscreenState();
        int reqX = newX;
        int reqY = newY;
        if (reqX <= 0 || reqY <= 0) {
            if (fullscreen) {
                urgl_win32::DesktopSize(&reqX, &reqY, self);
            } else {
                reqX = prevX;
                reqY = prevY;
                if (reqX <= 0 || reqY <= 0) {
                    reqX = 1280;
                    reqY = 720;
                }
            }
        }

        if (call.Cancelled()) return 0;
        if (fullscreen) {
            const int displayBpp = (colorBytes <= 8) ? std::max(32, colorBytes * 8) : 32;
            displayChanged = urgl_win32::ApplyFullscreenMode(self, reqX, reqY, displayBpp,
                                                               &reqX, &reqY, &Log);
            if (call.Cancelled()) return 0;
            if (!displayChanged) {
                Log("UrGLDrv: fullscreen display mode unavailable; using desktop resolution");
                if (call.Cancelled() || !urgl_win32::RestoreFullscreenMode(self, &Log) ||
                    call.Cancelled()) return 0;
                urgl_win32::DesktopSize(&reqX, &reqY);
                displayChanged = (prevMode.owner == self);
            }
        } else {
            if (!urgl_win32::RestoreFullscreenMode(self, &Log)) return 0;
            displayChanged = (prevMode.owner == self);
        }

        if (call.Cancelled()) return 0;
        if (!resizeViewport(fullscreen != 0, reqX, reqY, colorBytes)) {
            if (call.Cancelled()) return 0;
            (void)urgl_win32::RollbackFullscreenState(self, prevMode, &Log);
            displayChanged = false;
            Log("UrGLDrv: ResizeViewport returned 0");
            return 0;
        }

        void* hwnd = ViewportWindow(viewport);
        if (call.Cancelled()) return 0;
        const bool hadContext = s.gl.HasContext();
        const bool ready = EnsureContext(s, hwnd);
        if (call.Cancelled()) return 0;
        if (!ready) {
            const bool rolledBackDisplay = urgl_win32::RollbackFullscreenState(self, prevMode, &Log);
            displayChanged = false;
            if (!call.Cancelled() && prevX > 0 && prevY > 0) {
                const bool restoreFullscreen = prevFullscreen && rolledBackDisplay;
                if (resizeViewport(restoreFullscreen, prevX, prevY,
                                   prevColorBytes > 0 ? prevColorBytes : 4)) {
                    s.isFullscreen = restoreFullscreen;
                }
            }
            viewportResized = false;
            Log("UrGLDrv: failed to create/bind OpenGL 4.3+ context");
            return 0;
        }

        s.gl.SetSwapInterval(s.config.vsync ? 1 : 0);
        if (call.Cancelled()) return 0;
        int curW = ViewportInt(viewport, kViewportSizeXOffset);
        int curH = ViewportInt(viewport, kViewportSizeYOffset);
        if (curW <= 0 || curH <= 0) {
            curW = std::max(reqX, 0);
            curH = std::max(reqY, 0);
        }
        s.width = curW;
        s.height = curH;
        s.isFullscreen = (fullscreen != 0);
        s.backend.Resize(s.width, s.height);
        s.recovery = {};
        if (!hadContext) {
            // Paint the new window black immediately so Windows never displays an unpainted
            // white client rectangle while the engine finishes loading.
            s.backend.ClearDefaultFramebufferBlack();
            (void)s.gl.Swap();
        }
        char msg[128];
        std::snprintf(msg, sizeof(msg), "UrGLDrv: SetRes %dx%d %s", s.width, s.height,
                      fullscreen ? "fullscreen" : "windowed");
        Log(msg);
        displayChanged = false;
        viewportResized = false;
        return !call.Cancelled();
    } catch (...) {
        if (call.Cancelled()) return 0;
        Log("UrGLDrv: exception during SetRes");
        bool rolledBackDisplay = true;
        if (displayChanged && !call.Cancelled()) {
            rolledBackDisplay = urgl_win32::RollbackFullscreenState(self, prevMode, &Log);
        }
        if (!call.Cancelled() && viewportResized && prevX > 0 && prevY > 0) {
            const bool restoreFullscreen = prevFullscreen && rolledBackDisplay;
            try {
                if (resizeViewport(restoreFullscreen, prevX, prevY,
                                   prevColorBytes > 0 ? prevColorBytes : 4) &&
                    self->Device) {
                    self->Device->isFullscreen = restoreFullscreen;
                }
            } catch (...) {
            }
        }
        return 0;
    }
}

// Options the engine itself reads from this device; they come from the game's own INI.
void LogEngineOptions(const UUrGLRenderDevice* self) {
    char line[160];
    std::snprintf(line, sizeof(line),
                  "UrGLDrv: VolumetricLighting=%d ShinySurfaces=%d Coronas=%d "
                  "HighDetailActors=%d DetailTextures=%d",
                  self->VolumetricLighting != 0, self->ShinySurfaces != 0, self->Coronas != 0,
                  self->HighDetailActors != 0, self->DetailTextures != 0);
    Log(line);
}

UBOOL URGL_HOOK DeviceInit(UUrGLRenderDevice* self URGL_EDX_COMMA UViewport* inViewport, INT newX,
                           INT newY, INT newColorBytes, UBOOL fullscreen) {
    try {
        if (!self || DeviceCall::Active(self)) return 0;
        self->Viewport = inViewport;
        ApplyDeviceCaps(self);
        {
            DeviceCall call(self, &DeleteDetachedDevice);
            StateOf(self);
#if defined(_WIN64)
            Log("UrGLDrv: Init (UT99 v469f Win64, OpenGL 4.3+ Core)");
#elif defined(URGL_UT99_436)
            Log("UrGLDrv: Init (UT99 v436 Win32, OpenGL 4.3+ Core)");
#else
            Log("UrGLDrv: Init (UT99 v469f Win32, OpenGL 4.3+ Core)");
#endif
            if (call.Cancelled()) return 0;
            LogEngineOptions(self);
            if (call.Cancelled()) return 0;
        }
        return DeviceSetRes(self
#if !defined(_WIN64)
                            ,
                            nullptr
#endif
                            ,
                            newX, newY, newColorBytes, fullscreen);
    } catch (...) {
        return 0;
    }
}

void URGL_HOOK DeviceExit(UUrGLRenderDevice* self URGL_EDX) {
    try {
        DeleteDevice(self);
    } catch (...) {
    }
}

using VoidMethodFn = void(URGL_CALL_THIS*)(UUrGLRenderDevice*);
VoidMethodFn gBaseDestroy = nullptr;
VoidMethodFn gBaseShutdownAfterError = nullptr;

void URGL_HOOK DeviceDestroy(UUrGLRenderDevice* self URGL_EDX) {
    try {
        DeleteDevice(self);
    } catch (...) {
    }
    try {
        if (gBaseDestroy) gBaseDestroy(self);
    } catch (...) {
    }
}

void URGL_HOOK DeviceShutdownAfterError(UUrGLRenderDevice* self URGL_EDX) {
    if (self && self->Device) {
        self->Device->hit.Reset();
        self->Device->frameActive = false;
        self->Device->flashPending = false;
    }
    // Only restore display mode after an engine crash; skip GL teardown in case the
    // driver/context is already unstable and would mask the original crash log.
    try {
        urgl_win32::RestoreFullscreenMode(self);
    } catch (...) {
    }
    try {
        if (gBaseShutdownAfterError) gBaseShutdownAfterError(self);
    } catch (...) {
    }
}

void* URGL_HOOK DeviceScalarDeletingDtor(UUrGLRenderDevice* self URGL_EDX_COMMA unsigned int flags) {
    try {
        DeleteDevice(self);
    } catch (...) {
    }
    try {
        if (gImports.renderDeviceDtor) gImports.renderDeviceDtor(self);
    } catch (...) {
    }
    try {
        if ((flags & 1u) != 0 && gImports.uobjectDelete) {
            DeviceCall::ForgetOwner(self);
            gImports.uobjectDelete(self, sizeof(UUrGLRenderDevice));
        }
    } catch (...) {
    }
    return self;
}

void URGL_HOOK DeviceFlush(UUrGLRenderDevice* self URGL_EDX_COMMA UBOOL /*allowPrecache*/) {
    try {
        if (!self || !self->Device) return;
        DeviceState& s = *self->Device;
        if (s.gl.MakeCurrent()) {
            FlushBatch(s);
            s.backend.FlushAllResources();
        } else {
            DestroyContext(s);
        }
        s.texMeta.clear();
        s.plainTextureClass.clear();
        s.warnedAspectIds.clear();
        s.realtimeChangedKeys.clear();
        s.sidecars.Clear();
    } catch (...) {
    }
}

void URGL_HOOK DeviceSetSceneNode(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame) {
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
        if (s.hit.active) return;
        if (!s.frameActive || !s.backend.Ready()) return;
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

inline FPlane ToPlane(const FPlaneParam& p) { return FPlane{p.X, p.Y, p.Z, p.W}; }

void URGL_HOOK DeviceLock(UUrGLRenderDevice* self URGL_EDX_COMMA FPlaneParam flashScale,
                          FPlaneParam flashFog, FPlaneParam screenClear, DWORD renderLockFlags,
                          BYTE* hitData, INT* hitSize) {
    const INT hitCap = hitSize ? *hitSize : 0;
    if (hitSize) *hitSize = 0;
    if (!self || DeviceCall::Active(self) || !self->Device) return;
    DeviceCall call(self, &DeleteDetachedDevice);
    try {
        // UViewport::Lock reports success even when the device skips this frame.
        DeviceState& s = *self->Device;
        UViewport* viewport = self->Viewport;
        s.frameActive = false;
        s.flashPending = false;
        s.alphaHudTiles = false;
        s.hit.Reset();
        DiscardBatch(s);
        if (!viewport) return;
        const bool hitTesting =
            (hitData != nullptr && hitSize != nullptr && hitCap > 0 &&
             ViewportInt(viewport, kViewportHitTestingOffset) != 0);
        if (hitTesting) {
            s.hit.Begin(hitData, hitSize, hitCap,
                        ViewportInt(viewport, kViewportHitXOffset),
                        ViewportInt(viewport, kViewportHitYOffset),
                        ViewportInt(viewport, kViewportHitXLOffset),
                        ViewportInt(viewport, kViewportHitYLOffset));
            s.frameActive = true;
            return;
        }

        SyncViewportBrightness(viewport, s.backend);
        void* hwnd = ViewportWindow(viewport);
        if (call.Cancelled()) return;
        if (!s.recovery.TryLock(hwnd != nullptr, s.gl.HasContext(),
                                urgl_win32::ContextRecovery::Clock::now(),
                                [&] { return EnsureContext(s, hwnd) && s.backend.Ready(); },
                                [&](bool ready) {
                                    if (!ready && ++s.lockContextFailures <= 5) {
                                        Log("UrGLDrv: Lock skipped (OpenGL context not ready)");
                                    }
                                })) {
            return;
        }
        if (call.Cancelled()) return;
        const int vpW = ViewportInt(viewport, kViewportSizeXOffset);
        const int vpH = ViewportInt(viewport, kViewportSizeYOffset);
        if (vpW <= 0 || vpH <= 0) return;
        s.width = vpW;
        s.height = vpH;
        s.flashScale = ToPlane(flashScale);
        s.flashFog = ToPlane(flashFog);
        s.flashPending = true;
        s.frameActive = true;
        s.backend.BeginFrame(s.width, s.height);
        const bool clearColor = (renderLockFlags & LOCKR_ClearScreen) != 0;
        s.backend.Clear(clearColor, Clamp01(screenClear.X), Clamp01(screenClear.Y),
                        Clamp01(screenClear.Z), 1.0f, true, 1.0f, false, 0);
    } catch (...) {
        if (!call.Cancelled() && self->Device) {
            if (++self->Device->lockExceptions <= 5) Log("UrGLDrv: exception during Lock");
            if (call.Cancelled()) return;
            self->Device->hit.Reset();
            self->Device->frameActive = false;
            self->Device->flashPending = false;
        } else {
            Log("UrGLDrv: exception during Lock");
        }
    }
}

void DoEndFlash(DeviceState& s) {
    if (s.hit.active) return;
    if (!s.frameActive || !s.flashPending) return;
    FlushBatch(s);
    s.flashPending = false;
    s.alphaHudTiles = s.shaderAlphaHud;
    s.backend.TraceNote("UT99 EndFlash");
    s.backend.BeginUiPhase();

    // Stock OpenGLDrv::EndFlash compares both full planes before drawing.
    const FPlane& scale = s.flashScale;
    const FPlane& fog = s.flashFog;
    if (scale.X == 0.5f && scale.Y == 0.5f && scale.Z == 0.5f && scale.W == 0.0f &&
        fog.X == 0.0f && fog.Y == 0.0f && fog.Z == 0.0f && fog.W == 0.0f) return;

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

    urgl::MaterialDesc mat{};
    mat.mode = urgl::MaterialMode::Simple;
    mat.blendMode = urgl::BlendMode::Premultiplied;
    mat.useConstantColor = true;
    mat.constantColor = {fog.X, fog.Y, fog.Z, 1.0f - std::min(2.0f * scale.X, 1.0f)};
    mat.useVertexColor = false;
    mat.zTest = false;
    mat.zWrite = false;
    mat.twoSided = true;
    s.backend.SetMaterial(mat);
    EmitDynamicAndDraw(s, urgl::PrimitiveType::TriangleList, 2);
}

void URGL_HOOK DeviceEndFlash(UUrGLRenderDevice* self URGL_EDX) {
    try {
        if (!self || !self->Device) return;
        DeviceState& s = *self->Device;
        if (s.hit.active || !s.frameActive) return;
        if (s.backend.Ready() && s.gl.MakeCurrent()) DoEndFlash(s);
    } catch (...) {
    }
}

void URGL_HOOK DeviceUnlock(UUrGLRenderDevice* self URGL_EDX_COMMA UBOOL blit) {
    try {
        if (!self || !self->Device) return;
        DeviceState& s = *self->Device;
        if (s.hit.active) {
            s.hit.Reset();
            s.frameActive = false;
            s.flashPending = false;
            return;
        }
        if (!s.frameActive) return;
        if (!s.gl.MakeCurrent()) {
            DiscardBatch(s);
            s.backend.FlushDiagnostics();
            s.frameActive = false;
            s.flashPending = false;
            return;
        }
        FlushBatch(s);
        DoEndFlash(s);
        s.backend.EndFrame();
        MaybeDumpFrame(s, self->Viewport);
        if (blit) (void)s.gl.Swap();
        s.backend.FlushDiagnostics();
        s.frameActive = false;
    } catch (...) {
        if (self && self->Device) {
            if (++self->Device->unlockExceptions <= 5) Log("UrGLDrv: exception during Unlock");
            self->Device->hit.Reset();
            self->Device->frameActive = false;
            self->Device->flashPending = false;
        } else {
            Log("UrGLDrv: exception during Unlock");
        }
    }
}

void URGL_HOOK DeviceClearZ(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame) {
    try {
        if (!self || !self->Device) return;
        if (self->Device->hit.active) {
            self->Device->hit.ClearZ();
            return;
        }
        if (!self->Device->frameActive) return;
        if (!self->Device->backend.Ready() || !self->Device->gl.MakeCurrent()) {
            return;
        }
        FlushBatch(*self->Device);
        auto& backend = self->Device->backend;
        ScopedDrawState saved(backend, frame != nullptr);
        if (frame) backend.SetViewport(frame->XB, frame->YB, frame->X, frame->Y);
        backend.Clear(false, 0.0f, 0.0f, 0.0f, 1.0f, true, 1.0f, false, 0);
    } catch (...) {
    }
}

void URGL_HOOK DeviceDrawComplexSurface(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame,
                                        FSurfaceInfo& surface, FSurfaceFacet& facet) {
    try {
        if (!self || !self->Device || !frame || !facet.Polys) return;
        DeviceState& s = *self->Device;
        const bool editor = gImports.isEditor && *gImports.isEditor != 0;
        const DWORD polyFlags = SurfaceFlags(surface.PolyFlags, editor);
        if (polyFlags & PF_Invisible) return;
        if (s.hit.active) {
            for (FSavedPoly* poly = facet.Polys; poly; poly = poly->Next) {
                if (poly->NumPts < 3) continue;
                const FVector& p0 = poly->Pts[0]->Point;
                for (INT i = 1; i + 1 < poly->NumPts; ++i) {
                    s.hit.TestTriangle3D(*frame, p0, poly->Pts[i]->Point, poly->Pts[i + 1]->Point);
                }
            }
            return;
        }
        if (!s.frameActive || !s.backend.Ready()) return;

        if (!surface.Texture) return;
        const bool marked = (polyFlags & kEditorMarks) != 0;

        bool realtimeChanged = false;
        const std::uint64_t texKey = EnsureTexture(s, *surface.Texture, polyFlags, false, false,
                                                   false, &realtimeChanged);
        if (!texKey) return;

        const std::uint64_t lmKey =
            surface.LightMap ? EnsureTexture(s, *surface.LightMap, 0u, true, false) : 0u;
        const std::uint64_t macroKey =
            surface.MacroTexture ? EnsureTexture(s, *surface.MacroTexture, 0u, false, false) : 0u;
        // Allow FogMap on PF_Modulated so applyLayeredFog fades modulated surfaces toward 0.5.
        const bool useFogMap = surface.FogMap != nullptr;
        const std::uint64_t fogKey =
            useFogMap ? EnsureTexture(s, *surface.FogMap, 0u, false, true) : 0u;
        const std::uint64_t detKey =
            (surface.DetailTexture && self->DetailTextures)
                ? EnsureTexture(s, *surface.DetailTexture, 0u, false, false)
                : 0u;

        const float invDiffU = SafeInvScale(surface.Texture->UScale, surface.Texture->USize);
        const float invDiffV = SafeInvScale(surface.Texture->VScale, surface.Texture->VSize);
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
            const FTextureInfo& tex = *surface.Texture;
            v.uv0[0] = (u - tex.Pan.X) * invDiffU;
            v.uv0[1] = (vv - tex.Pan.Y) * invDiffV;
            if (lmKey) {
                const FTextureInfo& lm = *surface.LightMap;
                v.uv1[0] = (u - lm.Pan.X + 0.5f * lm.UScale) * invLmU;
                v.uv1[1] = (vv - lm.Pan.Y + 0.5f * lm.VScale) * invLmV;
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

        const bool useOverbright = !s.backend.OneXBlending();
        const bool allowComplexBatch = !realtimeChanged && !marked;
        auto& b = s.batch;
        const bool canAppend =
            allowComplexBatch && b.kind == DeviceState::BatchKind::Complex &&
            b.texKey == texKey && b.lmKey == lmKey && b.macroKey == macroKey &&
            b.fogKey == fogKey && b.detKey == detKey && b.polyFlags == polyFlags &&
            b.useOverbright == useOverbright && b.frameXB == frame->XB && b.frameYB == frame->YB &&
            b.frameX == frame->X && b.frameY == frame->Y && b.detailScale == effDetScale &&
            b.detailScaleV == effDetScaleV &&
            (b.verts.size() + addVerts <= DeviceState::kMaxBatchVerts);

        if (!canAppend) {
            FlushBatch(s);
            urgl::MaterialDesc mat{};
            mat.mode = urgl::MaterialMode::Simple;
            mat.useVertexColor = false;
            mat.modulateLighting2X = useOverbright;
            mat.zTest = true;
            mat.zWrite = WritesDepth(polyFlags);
            ConfigureBlendFromPolyFlags(polyFlags, mat);
            if (lmKey) mat.unlit = false;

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
                mat.detailOctaves = s.backend.DetailMax();
                mat.detailScale = effDetScale;
                mat.detailScaleV = effDetScaleV;
                mat.stages[5].coordSource = 4;
            }
            ApplySidecar(s, *surface.Texture, texKey, polyFlags, mat, realtimeChanged);

            b.kind = DeviceState::BatchKind::Complex;
            b.texKey = texKey;
            b.lmKey = lmKey;
            b.macroKey = macroKey;
            b.fogKey = fogKey;
            b.detKey = detKey;
            b.polyFlags = polyFlags;
            b.zBias = 0;
            b.useOverbright = useOverbright;
            b.frameXB = frame->XB;
            b.frameYB = frame->YB;
            b.frameX = frame->X;
            b.frameY = frame->Y;
            b.detailScale = effDetScale;
            b.detailScaleV = effDetScaleV;
            // The engine may cut the polygon, but the light picture is always the whole wall's.
            const auto share = [](INT dots, INT size) {
                return dots > 0 && dots < size ? static_cast<float>(dots) / static_cast<float>(size)
                                               : 1.0f;
            };
            b.lmMaxU = lmKey ? share(surface.LightMap->UClamp, surface.LightMap->USize) : 1.0f;
            b.lmMaxV = lmKey ? share(surface.LightMap->VClamp, surface.LightMap->VSize) : 1.0f;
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
        if (marked) s.vertScratch.assign(b.verts.begin(), b.verts.end());
        if (!allowComplexBatch) FlushBatch(s);
        if (marked && s.vertScratch.size() >= 3u) {
            ScopedDrawState saved(s.backend);
            SyncViewport(s.backend, frame->XB, frame->YB, frame->X, frame->Y);
            s.backend.SetLighting(false, false, false, 0, false);
            s.backend.State().zBias = 1;
            const FColor c = EditorMark(polyFlags, surface.FlatColor);
            urgl::MaterialDesc mark{};
            mark.mode = urgl::MaterialMode::Simple;
            mark.blendMode = urgl::BlendMode::Premultiplied;
            mark.useConstantColor = true;
            mark.constantColor = {c.R / 255.0f, c.G / 255.0f, c.B / 255.0f, c.A / 255.0f};
            mark.useVertexColor = false;
            mark.zTest = true;
            mark.zWrite = false;
            mark.twoSided = true;
            s.backend.SetMaterial(mark);
            EmitDynamicAndDraw(s, urgl::PrimitiveType::TriangleList,
                               static_cast<std::int32_t>(s.vertScratch.size() / 3u));
        }
    } catch (...) {
    }
}

void URGL_HOOK DeviceDrawGouraudPolygon(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame,
                                        FTextureInfo& info, FTransTexture** pts, int numPts,
                                        DWORD polyFlags, FSpanBuffer* /*span*/) {
    try {
        if (!self || !self->Device || !frame || !pts || numPts < 3) return;
        DeviceState& s = *self->Device;
        if (polyFlags & PF_Invisible) return;
        if (s.hit.active) {
            const FVector& p0 = pts[0]->Point;
            for (int i = 1; i + 1 < numPts; ++i) {
                s.hit.TestTriangle3D(*frame, p0, pts[i]->Point, pts[i + 1]->Point);
            }
            return;
        }
        if (!s.frameActive || !s.backend.Ready()) return;
        polyFlags = OneBlendMode(polyFlags);

        bool realtimeChanged = false;
        const std::uint64_t texKey =
            EnsureTexture(s, info, polyFlags, false, false, false, &realtimeChanged);
        if (!texKey) return;

        const float invU = SafeInvScale(info.UScale, info.USize);
        const float invV = SafeInvScale(info.VScale, info.VSize);
        const bool modulated = (polyFlags & PF_Modulated) != 0;
        const bool unlit = (polyFlags & PF_Unlit) != 0;
        const bool highlighted =
            ((polyFlags & PF_Highlighted) != 0) && !(polyFlags & (PF_Translucent | PF_Modulated));
        const bool alphaBlend =
            ((polyFlags & PF_AlphaBlend) != 0) &&
            !(polyFlags & (PF_Translucent | PF_Modulated | PF_Highlighted));
        // Allow VertexFog on PF_Modulated so applyLayeredFog fades modulated surfaces toward 0.5.
        // Stock leaves see-through polygons out of the fog.
        const bool hasFog = (polyFlags & PF_RenderFog) && !(polyFlags & PF_Translucent);

        const bool useOverbright = !modulated && !unlit && !s.backend.OneXBlending();
        const bool zWrite = WritesDepth(polyFlags);
        const std::int8_t zBias =
            (!zWrite && (polyFlags & (PF_Modulated | PF_Translucent | PF_AlphaBlend)) != 0) ? 1 : 0;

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
                const float r = pt->Light.X * scale;
                const float g = pt->Light.Y * scale;
                const float b = pt->Light.Z * scale;
                v.diffuse = PackBGRA(FloatToByte(b * a), FloatToByte(g * a),
                                     FloatToByte(r * a), FloatToByte(a));
            } else {
                const float alpha = alphaBlend ? pt->Light.W : 1.0f;
                // PF_Unlit and OneXBlending=True pack pt->Light at 1X (preserving ScaleGlow,
                // AmbientGlow, actor fadeouts, and tinted shells). Lit OneXBlending=False packs
                // pt->Light * 0.5 and doubles in shader (modulate2X) for [0..2.0] overbright.
                const float scale = useOverbright ? 0.5f : 1.0f;
                const FPlane scaled{pt->Light.X * scale, pt->Light.Y * scale,
                                    pt->Light.Z * scale, alpha};
                v.diffuse = PackPlaneBGRA(scaled, alpha);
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
            b.useOverbright == useOverbright && b.zBias == zBias &&
            b.frameXB == frame->XB && b.frameYB == frame->YB &&
            b.frameX == frame->X && b.frameY == frame->Y &&
            (b.verts.size() + addVerts <= DeviceState::kMaxBatchVerts);

        if (!canAppend) {
            FlushBatch(s);
            urgl::MaterialDesc mat{};
            mat.mode = urgl::MaterialMode::Simple;
            mat.useVertexColor = true;
            mat.modulateLighting2X = useOverbright;
            mat.useVertexFog = hasFog;
            mat.zTest = true;
            mat.zWrite = zWrite;
            ConfigureBlendFromPolyFlags(polyFlags, mat);
            mat.stages[0].texCacheId = texKey;
            mat.stages[0].isValid = true;
            mat.stages[0].coordSource = 0;
            ApplySidecar(s, info, texKey, polyFlags, mat, realtimeChanged);
            // UT99 Player Setup / Weapon Setup draw spinning menu MeshActors with PF_Unlit inside
            // a top-level sub-viewport during UI phase. Clear mat.unlit (leaving ue1BakedPbr=false
            // so vertex tints and black fades stay intact) so MenuPreviewPBR drives studio PBR.
            const bool subViewport = frame->XB > 0 || frame->YB > 0 ||
                                     frame->X < s.width || frame->Y < s.height;
            const float ncLenSq = frame->NearClip.X * frame->NearClip.X +
                                  frame->NearClip.Y * frame->NearClip.Y +
                                  frame->NearClip.Z * frame->NearClip.Z;
            const bool topLevelView = !frame->Parent && frame->Recursion == 0 &&
                                      !(ncLenSq > 1e-6f);
            const bool previewSurface = zWrite && !modulated && !highlighted &&
                                        ((polyFlags & PF_Translucent) == 0) &&
                                        (!alphaBlend || mat.alphaTest || mat.alphaCutout > 0.0f);
            if (unlit && subViewport && topLevelView && previewSurface &&
                (mat.hasNormalMap || mat.hasPbrOrm) && s.backend.InUiPhase() &&
                s.backend.MenuPreviewPbrEnabled() && s.backend.SidecarPbrEnabled()) {
                mat.unlit = false;
            }

            b.kind = DeviceState::BatchKind::Gouraud;
            b.texKey = texKey;
            b.polyFlags = polyFlags;
            b.zBias = zBias;
            b.hasFog = hasFog;
            b.useOverbright = useOverbright;
            b.frameXB = frame->XB;
            b.frameYB = frame->YB;
            b.frameX = frame->X;
            b.frameY = frame->Y;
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
    bool realtimeChanged = false;
    const std::uint64_t texKey =
        EnsureTexture(s, info, polyFlags, false, false, clampUV, &realtimeChanged);
    if (!texKey) return;

    const bool hud = Z <= 1.01f;
    const float z = (Z < 0.55f) ? 0.55f : Z;
    const float rprojZ = (frame->RProj.Z != 0.0f && std::isfinite(frame->RProj.Z))
                             ? frame->RProj.Z
                             : 1.0f;
    const float rz = z * rprojZ;
    const float invUSize = SafeInvScale(info.UScale, info.USize);
    const float invVSize = SafeInvScale(info.VScale, info.VSize);
    const bool hasFog = (polyFlags & PF_RenderFog) != 0;

    std::uint32_t diffuse = 0xffffffffu;
    if (polyFlags & PF_Modulated) {
        diffuse = 0xffffffffu;
    } else if ((polyFlags & PF_Highlighted) && !(polyFlags & (PF_Translucent | PF_Modulated))) {
        const float a = (color.W > 0.0f) ? Clamp01(color.W) : 1.0f;
        diffuse = PackBGRA(FloatToByte(color.Z * a), FloatToByte(color.Y * a),
                           FloatToByte(color.X * a), FloatToByte(a));
    } else if ((polyFlags & PF_AlphaBlend) &&
               !(polyFlags & (PF_Translucent | PF_Modulated | PF_Highlighted))) {
        diffuse = PackPlaneBGRA(color, Clamp01(color.W));
    } else {
        diffuse = PackPlaneBGRA(color, 1.0f);
    }
    const std::uint32_t spec = hasFog ? PackPlaneBGRA(fog) : 0u;

    const std::size_t addVerts = static_cast<std::size_t>(numTiles) * 6u;
    auto& b = s.batch;
    const bool canAppend =
        !realtimeChanged && !s.backend.TracingDraws() && b.kind == DeviceState::BatchKind::Tile &&
        b.texKey == texKey && b.polyFlags == polyFlags && b.hud == hud && b.clampUV == clampUV &&
        b.hasFog == hasFog && b.frameXB == frame->XB && b.frameYB == frame->YB &&
        b.frameX == frame->X && b.frameY == frame->Y &&
        (b.verts.size() + addVerts <= DeviceState::kMaxBatchVerts);

    if (!canAppend) {
        FlushBatch(s);
        urgl::MaterialDesc mat{};
        mat.mode = urgl::MaterialMode::Simple;
        mat.useVertexColor = true;
        mat.useVertexFog = hasFog;
        mat.zTest = (Z > 1.01f);
        // Stock ExecDraw_Quad_GLSL3 adds PF_Occlude unless translucent, modulated
        // or highlighted. Also leave depth untouched for straight-alpha fades.
        mat.zWrite = mat.zTest && !(polyFlags & kBlendMask);
        mat.softParticle = mat.zTest && !mat.zWrite;
        ConfigureBlendFromPolyFlags(polyFlags, mat);
        if (s.alphaHudTiles && (polyFlags & PF_Translucent)) {
            mat.blendMode = urgl::BlendMode::Premultiplied;
            mat.alphaHud = true;
        }
        mat.stages[0].texCacheId = texKey;
        mat.stages[0].isValid = true;
        mat.stages[0].coordSource = 0;

        b.kind = DeviceState::BatchKind::Tile;
        b.texKey = texKey;
        b.polyFlags = polyFlags;
        b.zBias = 0;
        b.hud = hud;
        b.clampUV = clampUV;
        b.hasFog = hasFog;
        b.frameXB = frame->XB;
        b.frameYB = frame->YB;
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
    if (!frame || !tiles || numTiles <= 0) return;
    if (polyFlags & PF_Invisible) return;
    if (s.hit.active) {
        const bool depthTested = (Z > 1.01f);
        const float xb = static_cast<float>(frame->XB);
        const float yb = static_cast<float>(frame->YB);
        for (INT i = 0; i < numTiles; ++i) {
            const FTileRect& t = tiles[i];
            s.hit.TestRect(*frame, xb + t.X, yb + t.Y, xb + t.X + t.XL, yb + t.Y + t.YL, Z,
                           depthTested);
        }
        return;
    }
    if (!s.frameActive || !s.backend.Ready()) return;
    polyFlags = OneBlendMode(polyFlags);
    // Fallback UI transition when EndFlash is missing or late; coronas use PF_Translucent and
    // world sprites use Z > 1.01f.
    if (Z <= 1.01f && !(polyFlags & PF_Translucent) && !s.backend.InUiPhase()) {
        if (s.batch.kind != DeviceState::BatchKind::None &&
            (s.batch.kind != DeviceState::BatchKind::Tile || !s.batch.hud)) {
            FlushBatch(s);
        }
        if (s.backend.HasPerspectiveDraw()) {
            FlushBatch(s);
            s.backend.BeginUiPhase();
        }
    }

    const float maxU = info.UScale * static_cast<float>(info.USize);
    const float maxV = info.VScale * static_cast<float>(info.VSize);
    const bool canClamp = maxU > 0 && maxV > 0 && std::isfinite(maxU) && std::isfinite(maxV);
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

void URGL_HOOK DeviceDrawTile(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame,
                              FTextureInfo& info, FLOAT X, FLOAT Y, FLOAT XL, FLOAT YL, FLOAT U,
                              FLOAT V, FLOAT UL, FLOAT VL, FSpanBuffer* /*span*/, FLOAT Z,
                              FPlaneParam color, FPlaneParam fog, DWORD polyFlags) {
    try {
        if (!self || !self->Device) return;
        const FTileRect rect{X, Y, XL, YL, U, V, UL, VL};
        EmitTileList(*self->Device, frame, info, &rect, 1, Z, ToPlane(color), ToPlane(fog),
                     polyFlags);
    } catch (...) {
    }
}

#if !defined(URGL_UT99_436)
void URGL_HOOK DeviceDrawTileList(UUrGLRenderDevice* self URGL_EDX_COMMA const FSceneNode* frame,
                                  const FTextureInfo& info, const FTileRect* tiles, INT numTiles,
                                  FSpanBuffer* /*span*/, FLOAT Z, FPlaneParam color,
                                  FPlaneParam fog, DWORD polyFlags) {
    try {
        if (!self || !self->Device) return;
        EmitTileList(*self->Device, frame, info, tiles, numTiles, Z, ToPlane(color), ToPlane(fog),
                     polyFlags);
    } catch (...) {
    }
}
#endif

void URGL_HOOK DeviceDraw2DLine(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame,
                                FPlaneParam color, DWORD lineFlags, FVectorParam p1,
                                FVectorParam p2) {
    try {
        if (!self || !self->Device || !frame) return;
        DeviceState& s = *self->Device;
        const bool depthCued = (lineFlags & LINE_DepthCued) != 0;
        const float z1 = s.line3D ? s.line3D->Depth(*frame, p1) : p1.Z;
        const float z2 = s.line3D ? s.line3D->Depth(*frame, p2) : p2.Z;
        const float center = s.line3D ? 0.0f : 0.5f; // 2D callers count whole pixels
        if (s.hit.active) {
            const float xb = static_cast<float>(frame->XB) + center;
            const float yb = static_cast<float>(frame->YB) + center;
            s.hit.TestSegment(*frame, xb + p1.X, yb + p1.Y, xb + p2.X, yb + p2.Y, z1, z2,
                              depthCued);
            return;
        }
        if (!s.frameActive || !s.backend.Ready()) return;
        FlushBatch(s);
        s.vertScratch.resize(2);
        auto& v0 = s.vertScratch[0] = {};
        v0.pos[0] = p1.X + center;
        v0.pos[1] = p1.Y + center;
        v0.pos[2] = depthCued ? DepthToNdcZ(z1) : 0.0f;
        v0.diffuse = 0xffffffffu;
        auto& v1 = s.vertScratch[1] = {};
        v1.pos[0] = p2.X + center;
        v1.pos[1] = p2.Y + center;
        v1.pos[2] = depthCued ? DepthToNdcZ(z2) : 0.0f;
        v1.diffuse = 0xffffffffu;

        urgl::MaterialDesc mat{};
        mat.mode = urgl::MaterialMode::Simple;
        mat.blendMode = urgl::BlendMode::Overwrite; // stock ignores LINE_Transparent
        mat.useConstantColor = true;
        mat.constantColor = {Clamp01(color.X), Clamp01(color.Y), Clamp01(color.Z), 1.0f};
        mat.useVertexColor = false;
        mat.zTest = depthCued;
        mat.zWrite = depthCued;
        mat.twoSided = true;

        ScopedDrawState saved(s.backend);
        SyncViewport(s.backend, frame->XB, frame->YB, frame->X, frame->Y);
        SetPixelProjection(s.backend, *frame);
        s.backend.SetLighting(false, false, false, 0, false);
        s.backend.SetMaterial(mat);
        EmitDynamicAndDraw(s, urgl::PrimitiveType::LineList, 1);
    } catch (...) {
    }
}

using Draw3DLineFn = void(URGL_CALL_THIS*)(UUrGLRenderDevice*, FSceneNode*, FPlaneParam, DWORD,
                                           FVectorParam, FVectorParam);
Draw3DLineFn gBaseDraw3DLine = nullptr;

void URGL_HOOK DeviceDraw3DLine(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame,
                                FPlaneParam color, DWORD lineFlags, FVectorParam p1,
                                FVectorParam p2) {
    if (!self || !self->Device || !frame || !gBaseDraw3DLine) return;
    const Line3D line(*frame, p1, p2);
    struct Restore {
        const Line3D*& slot;
        const Line3D* previous;
        ~Restore() { slot = previous; }
    } restore{self->Device->line3D, self->Device->line3D};
    restore.slot = &line;
    gBaseDraw3DLine(self, frame, color, lineFlags, p1, p2);
}

void URGL_HOOK DeviceDraw2DPoint(UUrGLRenderDevice* self URGL_EDX_COMMA FSceneNode* frame,
                                 FPlaneParam color, DWORD lineFlags, FLOAT x1, FLOAT y1,
                                 FLOAT x2, FLOAT y2, FLOAT Z) {
    try {
        if (!self || !self->Device || !frame) return;
        DeviceState& s = *self->Device;
        const bool depthCued = (lineFlags & LINE_DepthCued) != 0;
        const float left = std::min(x1, x2) - 0.5f;
        const float right = std::max(x1, x2) + 0.5f;
        const float top = std::min(y1, y2) - 0.5f;
        const float bottom = std::max(y1, y2) + 0.5f;
        if (s.hit.active) {
            const float xb = static_cast<float>(frame->XB);
            const float yb = static_cast<float>(frame->YB);
            s.hit.TestRect(*frame, xb + left, yb + top, xb + right, yb + bottom, Z, depthCued);
            return;
        }
        if (!s.frameActive || !s.backend.Ready()) return;
        FlushBatch(s);
        const float ndcZ = depthCued ? DepthToNdcZ(Z) : 0.0f;

        const auto corner = [ndcZ](float sx, float sy) -> UrGLVertex {
            UrGLVertex v{};
            v.pos[0] = sx;
            v.pos[1] = sy;
            v.pos[2] = ndcZ;
            v.diffuse = 0xffffffffu;
            return v;
        };
        const UrGLVertex tl = corner(left, top);
        const UrGLVertex tr = corner(right, top);
        const UrGLVertex br = corner(right, bottom);
        const UrGLVertex bl = corner(left, bottom);
        s.vertScratch = {tl, tr, br, tl, br, bl};

        urgl::MaterialDesc mat{};
        mat.mode = urgl::MaterialMode::Simple;
        mat.blendMode = urgl::BlendMode::Overwrite; // stock ignores LINE_Transparent
        mat.useConstantColor = true;
        mat.constantColor = {Clamp01(color.X), Clamp01(color.Y), Clamp01(color.Z), 1.0f};
        mat.useVertexColor = false;
        mat.zTest = depthCued;
        mat.zWrite = depthCued;
        mat.twoSided = true;

        ScopedDrawState saved(s.backend);
        SyncViewport(s.backend, frame->XB, frame->YB, frame->X, frame->Y);
        SetPixelProjection(s.backend, *frame);
        s.backend.SetLighting(false, false, false, 0, false);
        s.backend.SetMaterial(mat);
        EmitDynamicAndDraw(s, urgl::PrimitiveType::TriangleList, 2);
    } catch (...) {
    }
}

void URGL_HOOK DevicePushHit(UUrGLRenderDevice* self URGL_EDX_COMMA const BYTE* data, INT count) {
    try {
        if (!self || !self->Device) return;
        self->Device->hit.Push(data, count);
    } catch (...) {
    }
}

void URGL_HOOK DevicePopHit(UUrGLRenderDevice* self URGL_EDX_COMMA INT count, UBOOL bForce) {
    try {
        if (!self || !self->Device) return;
        self->Device->hit.Pop(count, bForce);
    } catch (...) {
    }
}

void URGL_HOOK DeviceGetStats(UUrGLRenderDevice* URGL_EDX_COMMA TCHAR* result) {
    if (result) result[0] = 0;
}

void URGL_HOOK DeviceReadPixels(UUrGLRenderDevice* self URGL_EDX_COMMA FColor* pixels) {
    try {
        if (!self || !self->Device || !self->Viewport || !pixels) return;
        if (DeviceCall::Active(self)) return;
        DeviceCall call(self, &DeleteDetachedDevice);
        DeviceState& s = *self->Device;
        if (!s.backend.Ready()) return;
        void* hwnd = ViewportWindow(self->Viewport);
        if (call.Cancelled() || !hwnd) return;
        if (!s.gl.MakeCurrent(hwnd) && (call.Cancelled() || !s.gl.Rebind(hwnd))) return;
        if (call.Cancelled()) return;
        FlushBatch(s);

        const int w = ViewportInt(self->Viewport, kViewportSizeXOffset);
        const int h = ViewportInt(self->Viewport, kViewportSizeYOffset);
        const int bw = s.backend.Width();
        const int bh = s.backend.Height();
        if (w <= 0 || h <= 0 || bw <= 0 || bh <= 0 || w > bw || h > bh) return;

        const std::size_t count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
        auto* bytes = reinterpret_cast<std::uint8_t*>(pixels);
        s.backend.ReadPixels(w, h, bytes, false);
        for (std::size_t i = 0; i < count; ++i) {
            bytes[i * 4u + 3u] = 255u;
        }
    } catch (...) {
    }
}

void URGL_HOOK DevicePrecacheTexture(UUrGLRenderDevice* self URGL_EDX_COMMA FTextureInfo& info,
                                     DWORD polyFlags) {
    try {
        if (!self || !self->Device || !self->Device->backend.Ready() ||
            !self->Device->gl.MakeCurrent()) {
            return;
        }
        DeviceState& s = *self->Device;
        const auto key = EnsureTexture(s, info, polyFlags, false, false);
        if (key) ResolveSidecar(s, info, key, false);
    } catch (...) {
    }
}

#if !defined(URGL_UT99_436)
UBOOL URGL_HOOK DeviceSupportsTextureFormat(UUrGLRenderDevice* self URGL_EDX_COMMA
                                            ETextureFormat format) {
    const bool hasS3tc =
        (self && self->Device) ? self->Device->backend.SupportsS3tc() : false;
    switch (format) {
    case TEXF_P8:
    case TEXF_BGRA8_LM:
    case TEXF_BGRA8:
    case TEXF_RGBA8_:
    case TEXF_RGB8:
    case TEXF_R5G6B5:
    case TEXF_R8:
    case TEXF_RG8:
    case TEXF_BC4:
    case TEXF_BC5:
    case TEXF_BC7:
        return 1;
    case TEXF_BC1:
    case TEXF_BC1_PA:
    case TEXF_BC2:
    case TEXF_BC3:
        return hasS3tc ? 1 : 0;
    default:
        return 0;
    }
}

bool UpdateOneTextureKey(DeviceState& s, const FTextureInfo& info, std::uint64_t glKey,
                         const TexMeta& meta, INT u, INT v, INT ul, INT vl) {
    if (info.NumMips <= 0 || info.NumMips > 1) return false;
    if (info.Format == TEXF_P8 && meta.masked) return false;
    const FMipmapBase* mip = info.Mips[0];
    if (!mip || !mip->DataPtr || mip->USize <= 0 || mip->VSize <= 0) return false;
    if (meta.width <= 0 || meta.height <= 0 || meta.format != info.Format) return false;
    if (u < 0 || v < 0 || ul <= 0 || vl <= 0 || u > mip->USize || v > mip->VSize ||
        ul > mip->USize - u || vl > mip->VSize - v || u > meta.width || v > meta.height ||
        ul > meta.width - u || vl > meta.height - v) {
        return false;
    }

    const std::size_t rowPixels = static_cast<std::size_t>(ul);
    const std::size_t numRows = static_cast<std::size_t>(vl);
    if (info.Format == TEXF_R8 || info.Format == TEXF_RG8) {
        const std::size_t bpp = (info.Format == TEXF_RG8) ? 2u : 1u;
        if (rowPixels > (std::numeric_limits<std::size_t>::max() / bpp) / numRows) return false;
        s.rectScratch.resize(rowPixels * numRows * bpp);
        for (INT y = 0; y < vl; ++y) {
            const std::size_t srcRowOffset =
                static_cast<std::size_t>(v + y) * static_cast<std::size_t>(mip->USize) +
                static_cast<std::size_t>(u);
            std::uint8_t* dstRow =
                s.rectScratch.data() + static_cast<std::size_t>(y) * rowPixels * bpp;
            std::memcpy(dstRow, mip->DataPtr + srcRowOffset * bpp, rowPixels * bpp);
        }
        return s.backend.UpdateTextureRect(glKey, u, v, ul, vl, s.rectScratch.data());
    }

    if (rowPixels > (std::numeric_limits<std::size_t>::max() / 4u) / numRows) return false;
    s.rectScratch.resize(rowPixels * numRows * 4u);
    const P8Palette palette(info.Format == TEXF_P8 ? info.Palette : nullptr, meta.masked,
                            meta.preserveAlpha, meta.blackKey);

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
        } else if (info.Format == TEXF_RGBA8_) {
            const std::uint8_t* src = mip->DataPtr + srcRowOffset * 4u;
            for (INT x = 0; x < ul; ++x) {
                dstRow[x * 4 + 0] = src[x * 4 + 2];
                dstRow[x * 4 + 1] = src[x * 4 + 1];
                dstRow[x * 4 + 2] = src[x * 4 + 0];
                dstRow[x * 4 + 3] = src[x * 4 + 3];
            }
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

void URGL_HOOK DeviceUpdateTextureRect(UUrGLRenderDevice* self URGL_EDX_COMMA FTextureInfo& info,
                                       INT u, INT v, INT ul, INT vl) {
    try {
        if (!self || !self->Device || !info.CacheID || !info.Mips[0]) return;
        if (info.NumMips <= 0) return;
        bool fullUpload = info.NumMips > 1;
        switch (info.Format) {
        case TEXF_BGRA8_LM:
        case TEXF_BGRA8:
        case TEXF_RGBA8_:
        case TEXF_RGB8:
        case TEXF_R5G6B5:
        case TEXF_R8:
        case TEXF_RG8:
        case TEXF_P8:
            break;
        default:
            fullUpload = true;
            break;
        }
        const FMipmapBase* mip0 = info.Mips[0];
        if (!mip0 || mip0->USize <= 0 || mip0->VSize <= 0) return;
        if (u < 0 || v < 0 || ul <= 0 || vl <= 0 || u > mip0->USize || v > mip0->VSize ||
            ul > mip0->USize - u || vl > mip0->VSize - v) {
            return;
        }

        DeviceState& s = *self->Device;
        const bool current = s.backend.Ready() && s.gl.MakeCurrent();
        if (current) FlushBatch(s);

        std::uint64_t keys[8];
        const int numKeys = CollectSiblingKeys(info, keys);
        bool wasStale[8]{};
        bool anyFound = false;
        for (int i = 0; i < numKeys; ++i) {
            const auto it = s.texMeta.find(keys[i]);
            if (it == s.texMeta.end()) continue;
            anyFound = true;
            // A missing or interrupted update must force a refresh on the next bind.
            wasStale[i] = it->second.stale;
            it->second.stale = true;
        }
        // Remember dynamic textures across frames and later clamp/alpha variants.
        s.realtimeChangedKeys.insert(keys, keys + numKeys);
        if (!anyFound || fullUpload || !current) return;

        TextureLoadGuard guard(info);
        if (!info.Mips[0] || !info.Mips[0]->DataPtr) return;

        INT currentRealtime = 0;
        const bool hasRealtime = ReadRealtimeChangeCount(info, currentRealtime);
        bool allSucceeded = true;
        for (int i = 0; i < numKeys; ++i) {
            const auto it = s.texMeta.find(keys[i]);
            if (it != s.texMeta.end()) {
                if (UpdateOneTextureKey(s, info, keys[i], it->second, u, v, ul, vl)) {
                    // A later patch cannot repair an earlier missed rectangle.
                    it->second.stale = wasStale[i];
                    if (hasRealtime) {
                        it->second.realtimeChangeRecord = currentRealtime;
                        it->second.hasRealtimeRecord = true;
                    }
                } else {
                    allSucceeded = false;
                }
            }
        }
        if (allSucceeded) info.bRealtimeChanged = 0;
    } catch (...) {
    }
}
#endif // !defined(URGL_UT99_436)

// --- vtable and class registration ------------------------------------------
alignas(16) UClass gClassStorage;
#if defined(URGL_UT99_436)
constexpr int kVTableSlots = SLOT_V436_Count;
constexpr const char* kMadeFor = "UT99 v436 (32-bit)";
#else
constexpr int kVTableSlots = SLOT_Count;
constexpr const char* kMadeFor =
    sizeof(void*) == 8 ? "UT99 v469f (64-bit)" : "UT99 v469f (32-bit)";
#endif
// Slot 0 holds MSVC's RTTI CompleteObjectLocator pointer (primary[-1]); slots 1..kVTableSlots hold virtual methods.
void* gVTable[kVTableSlots + 1];

void BuildVTables() {
    std::memcpy(gVTable, gImports.renderDeviceVTable - 1, sizeof(gVTable));

    const auto set = [](int slot, auto* fn) {
        gVTable[1 + slot] = reinterpret_cast<void*>(fn);
    };
    gBaseDestroy = reinterpret_cast<VoidMethodFn>(gVTable[1 + SLOT_Destroy]);
    gBaseShutdownAfterError =
        reinterpret_cast<VoidMethodFn>(gVTable[1 + SLOT_ShutdownAfterError]);
    gBaseDraw3DLine = reinterpret_cast<Draw3DLineFn>(gVTable[1 + SLOT_Draw3DLine]);

    set(SLOT_ScalarDeletingDtor, &DeviceScalarDeletingDtor);
    set(SLOT_Destroy, &DeviceDestroy);
    set(SLOT_ShutdownAfterError, &DeviceShutdownAfterError);
    set(SLOT_Init, &DeviceInit);
    set(SLOT_SetRes, &DeviceSetRes);
    set(SLOT_Exit, &DeviceExit);
    set(SLOT_Flush, &DeviceFlush);
    set(SLOT_Lock, &DeviceLock);
    set(SLOT_Unlock, &DeviceUnlock);
    set(SLOT_DrawComplexSurface, &DeviceDrawComplexSurface);
    set(SLOT_DrawGouraudPolygon, &DeviceDrawGouraudPolygon);
    set(SLOT_DrawTile, &DeviceDrawTile);
    // Keep the engine's Draw2DClippedLine: it only calls Draw2DLine.
    set(SLOT_Draw3DLine, &DeviceDraw3DLine);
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
#if !defined(URGL_UT99_436)
    // Keep SLOT_DrawGouraudTriangles inherited so Engine.dll handles clipping/envmap/culling.
    set(SLOT_SupportsTextureFormat, &DeviceSupportsTextureFormat);
    set(SLOT_UpdateTextureRect, &DeviceUpdateTextureRect);
    set(SLOT_DrawTileList, &DeviceDrawTileList);
#endif
}

void URGL_CDECL InternalConstructor(void* X) {
    try {
        if (!X) return;
        gImports.renderDeviceCtor(X);
        auto* self = static_cast<UUrGLRenderDevice*>(X);
        void** primary = gVTable + 1;
        std::memcpy(X, &primary, sizeof(primary));
        self->ExecBase.VTable = gImports.renderDeviceExecVTable;
        self->Device = nullptr;
    } catch (...) {
    }
}

// UClass::Register calls this on the class default object before LoadConfig.
void URGL_HOOK StaticConstructor(UUrGLRenderDevice* self URGL_EDX) {
    self->VolumetricLighting = 1;
    self->ShinySurfaces = 1;
    self->Coronas = 1;
    self->HighDetailActors = 1;
    self->DetailTextures = 1;
}

template <typename T>
bool Resolve(T& out, const wchar_t* module, const char* name) {
    out = reinterpret_cast<T>(urgl_win32::FindExport(module, name));
    if (!out) urgl_win32::ReportMissingExport(name);
    return out != nullptr;
}

bool ResolveImports() {
    constexpr const wchar_t* core = L"Core.dll";
    constexpr const wchar_t* engine = L"Engine.dll";
    Imports& i = gImports;
    bool ok = true;
#if defined(_WIN64)
    ok &= Resolve(i.uclassConstructor, core,
                  "??0UClass@@QEAA@W4ENativeConstructor@@KKPEAV0@1VFGuid@@PEB_W33KP6AXPEAX@Z"
                  "P8UObject@@EAAXXZ@Z");
    ok &= Resolve(i.objectStaticClass, core, "?PrivateStaticClass@UObject@@0VUClass@@A");
    ok &= Resolve(i.log, core, "?GLog@@3PEAVFOutputDevice@@EA");
    ok &= Resolve(i.logf, core, "?Logf@FOutputDevice@@QEAAXPEB_WZZ");
    ok &= Resolve(i.getFullName, core, "?GetFullName@UObject@@QEBAPEB_WPEA_W@Z");
    ok &= Resolve(i.uobjectDelete, core, "??3UObject@@SAXPEAX_K@Z");

    ok &= Resolve(i.renderDeviceStaticClass, engine,
                  "?PrivateStaticClass@URenderDeviceOldUnreal469@@0VUClass@@A");
    ok &= Resolve(i.renderDeviceCtor, engine, "??0URenderDeviceOldUnreal469@@QEAA@XZ");
    ok &= Resolve(i.renderDeviceDtor, engine, "??1URenderDeviceOldUnreal469@@UEAA@XZ");
    ok &= Resolve(i.renderDeviceVTable, engine, "??_7URenderDeviceOldUnreal469@@6BUObject@@@");
    ok &= Resolve(i.renderDeviceExecVTable, engine, "??_7URenderDeviceOldUnreal469@@6BFExec@@@");
    ok &= Resolve(i.texLoad, engine, "?Load@FTextureInfo@@QEAAXXZ");
    ok &= Resolve(i.texUnload, engine, "?Unload@FTextureInfo@@QEAAXXZ");
#else
    ok &= Resolve(i.uclassConstructor, core,
                  "??0UClass@@QAE@W4ENativeConstructor@@KKPAV0@1VFGuid@@PBG33KP6AXPAX@Z"
                  "P8UObject@@AEXXZ@Z");
    ok &= Resolve(i.objectStaticClass, core, "?PrivateStaticClass@UObject@@0VUClass@@A");
    ok &= Resolve(i.log, core, "?GLog@@3PAVFOutputDevice@@A");
    ok &= Resolve(i.logf, core, "?Logf@FOutputDevice@@QAAXPBGZZ");
    ok &= Resolve(i.getFullName, core, "?GetFullName@UObject@@QBEPBGPAG@Z");
    ok &= Resolve(i.uobjectDelete, core, "??3UObject@@SAXPAXI@Z");

#if defined(URGL_UT99_436)
    ok &= Resolve(i.renderDeviceStaticClass, engine, "?PrivateStaticClass@URenderDevice@@0VUClass@@A");
    ok &= Resolve(i.renderDeviceCtor, engine, "??0URenderDevice@@QAE@XZ");
    ok &= Resolve(i.renderDeviceDtor, engine, "??1URenderDevice@@UAE@XZ");
    ok &= Resolve(i.renderDeviceVTable, engine, "??_7URenderDevice@@6BUObject@@@");
    ok &= Resolve(i.renderDeviceExecVTable, engine, "??_7URenderDevice@@6BFExec@@@");
    // v469 still has the retail class, but crashes at exit with a device made from it.
    ok &= !urgl_win32::FindExport(engine, "??0URenderDeviceOldUnreal469@@QAE@XZ");
#else
    ok &= Resolve(i.renderDeviceStaticClass, engine,
                  "?PrivateStaticClass@URenderDeviceOldUnreal469@@0VUClass@@A");
    ok &= Resolve(i.renderDeviceCtor, engine, "??0URenderDeviceOldUnreal469@@QAE@XZ");
    ok &= Resolve(i.renderDeviceDtor, engine, "??1URenderDeviceOldUnreal469@@UAE@XZ");
    ok &= Resolve(i.renderDeviceVTable, engine, "??_7URenderDeviceOldUnreal469@@6BUObject@@@");
    ok &= Resolve(i.renderDeviceExecVTable, engine, "??_7URenderDeviceOldUnreal469@@6BFExec@@@");
#endif
    ok &= Resolve(i.texLoad, engine, "?Load@FTextureInfo@@QAEXXZ");
    ok &= Resolve(i.texUnload, engine, "?Unload@FTextureInfo@@QAEXXZ");
#endif
    i.isEditor = reinterpret_cast<const UBOOL*>(urgl_win32::FindExport(core, "?GIsEditor@@3HA"));
    return ok;
}

void RegisterClassWithCore() {
    using UClassCtor = void*(URGL_CALL_THIS*)(
        void*, INT, DWORD, DWORD, UClass*, UClass*, FGuid, const TCHAR*, const TCHAR*,
        const TCHAR*, DWORD, void(URGL_CDECL*)(void*), void*);
    reinterpret_cast<UClassCtor>(gImports.uclassConstructor)(
        &gClassStorage, 0 /* EC_NativeConstructor */,
        static_cast<DWORD>(sizeof(UUrGLRenderDevice)), 0x4u /* CLASS_Config */,
        gImports.renderDeviceStaticClass, gImports.objectStaticClass, FGuid{0, 0, 0, 0},
        L"UrGLRenderDevice", GPackage, L"System" /* the game's own INI, like stock */,
        0x04084004u /* Public | Standalone | Transient | Native | Marked */,
        &InternalConstructor, reinterpret_cast<void*>(&StaticConstructor));
}

} // namespace

void UrGLDrvProcessAttach() {
    // On any failure the class stays unregistered and the engine reports the load error.
    if (!ResolveImports()) {
        urgl_win32::ReportWrongGame(kMadeFor, &Log);
        return;
    }
    BuildVTables();
    RegisterClassWithCore();
    autoclassUUrGLRenderDevice = &gClassStorage;
}
