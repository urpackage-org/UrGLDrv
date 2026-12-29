// Portable display-mode, context recovery, and device lifecycle helpers.
// Kept free of <windows.h> so both Linux and Windows unit tests exercise the exact same logic.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace urgl_win32 {

inline unsigned PreferredRefreshHz(unsigned registryHz, unsigned currentHz,
                                   std::optional<unsigned> rollbackHz = std::nullopt) noexcept {
    if (rollbackHz) return *rollbackHz; // Zero preserves the driver's default.
    // The current mode may be a slower fullscreen mode we applied ourselves.
    return registryHz > 1 ? registryHz : currentHz;
}

struct ViewportRollback {
    int width = 0;
    int height = 0;
    bool hasMode = false;
    bool fullscreen = false;
    int saveSize = 0;
    bool resized = false;

    // Sets nowFullscreen to what the viewport went back to.
    template <typename Resize>
    bool Restore(bool displayRestored, Resize resize, bool& nowFullscreen) const {
        if (!resized || width <= 0 || height <= 0) return true;
        // Without a prior working mode, restore windowed without saving a fallback size.
        const bool restoreMode = hasMode && displayRestored;
        const bool full = restoreMode && fullscreen;
        if (!resize(full, width, height, restoreMode ? saveSize : 0)) return false;
        nowFullscreen = full;
        return true;
    }
};

// Calls change(withPosition, withRefresh) until it returns 0. Virtual and RDP displays can refuse
// an explicit position, and some drivers an explicit refresh rate. The rate is given up last, since
// Windows may then pick a slower one, and never when exactRefresh is set.
template <typename Change>
auto ChangeDisplayMode(bool hasRefresh, bool exactRefresh, Change change) {
    auto rc = change(true, hasRefresh);
    if (rc != 0) rc = change(false, hasRefresh);
    if (rc != 0 && hasRefresh && !exactRefresh) {
        rc = change(true, false);
        if (rc != 0) rc = change(false, false);
    }
    return rc;
}

class ContextRecovery {
public:
    using Clock = std::chrono::steady_clock;

    template <typename Ensure, typename SetCaps>
    bool TryLock(bool hasMode, bool hasContext, Clock::time_point now, Ensure ensure,
                 SetCaps setCaps) {
        if (!hasMode || (failed_ && now < retryAt_)) return false;
        if (!ensure()) {
            // Retry a transient failure next frame, then at most once per second.
            retryAt_ = failed_ ? now + std::chrono::seconds(1) : now;
            failed_ = true;
            setCaps(false);
            return false;
        }
        if (failed_ || !hasContext) setCaps(true);
        failed_ = false;
        return true;
    }

private:
    Clock::time_point retryAt_{};
    bool failed_ = false;
};

template <typename Device, typename Cleanup, typename Destroy>
void* DeleteRenderDevice(Device* self, unsigned flags, Cleanup cleanup, Destroy destroy) {
    // WinDrv's TryRenderDevice deletes a failed device without calling Exit.
    cleanup(self);
    return destroy(self, flags);
}

struct DisplayModeInfo {
    int width = 0;
    int height = 0;
    int bpp = 0;
    unsigned refreshHz = 0;
};

inline DisplayModeInfo SelectDesktopMode(DisplayModeInfo current, DisplayModeInfo registry,
                                         DisplayModeInfo metrics, DisplayModeInfo owned) noexcept {
    const bool ourMode = current.width == owned.width && current.height == owned.height;
    if (!ourMode && current.width > 0 && current.height > 0) return current;
    if (registry.width > 0 && registry.height > 0) return registry;
    if (current.width > 0 && current.height > 0) return current;
    return metrics;
}

struct SelectedDisplayMode {
    bool found = false;
    int width = 0;
    int height = 0;
    int bpp = 0;
    unsigned refreshHz = 0;
    bool exactSize = false;
};

// Matches OldUnreal UT99 v469f OpenGL.cpp mode snapping: choose the enumerated mode with
// bpp >= minBpp minimizing squared pixel distance (dx^2 + dy^2), breaking ties by closest
// refresh rate to preferredHz (or highest refresh rate when preferredHz <= 1).
// Streaming selector performs zero heap allocations so Win32 ABI paths remain noexcept.
class DisplayModeSelector {
public:
    DisplayModeSelector(int reqWidth, int reqHeight, int minBpp, unsigned preferredHz) noexcept
        : reqWidth_(reqWidth),
          reqHeight_(reqHeight),
          targetBpp_((minBpp < 32) ? 32 : minBpp),
          preferredHz_(preferredHz) {}

    void Consider(const DisplayModeInfo& m) noexcept {
        if (reqWidth_ <= 0 || reqHeight_ <= 0) return;
        if (m.width <= 0 || m.height <= 0 || m.bpp < targetBpp_) return;
        const std::int64_t dx =
            static_cast<std::int64_t>(m.width) - static_cast<std::int64_t>(reqWidth_);
        const std::int64_t dy =
            static_cast<std::int64_t>(m.height) - static_cast<std::int64_t>(reqHeight_);
        // Clamp large deltas to avoid signed overflow on untrusted inputs.
        if (dx > 1000000 || dx < -1000000 || dy > 1000000 || dy < -1000000) return;
        const std::int64_t err = dx * dx + dy * dy;
        const unsigned hz = (m.refreshHz > 1u) ? m.refreshHz : 0u;
        const std::uint64_t hzDist =
            (preferredHz_ > 1u && hz > 1u)
                ? static_cast<std::uint64_t>(hz > preferredHz_ ? hz - preferredHz_
                                                               : preferredHz_ - hz)
                : (hz > 1u ? 0u : 0xFFFFFFFFu);

        bool better = false;
        if (!best_.found || err < bestErr_) {
            better = true;
        } else if (err == bestErr_) {
            if (preferredHz_ > 1u) {
                if (hzDist < bestHzDist_ || (hzDist == bestHzDist_ && hz > best_.refreshHz)) {
                    better = true;
                }
            } else if (hz > best_.refreshHz) {
                better = true;
            }
        }
        if (better) {
            best_.found = true;
            best_.width = m.width;
            best_.height = m.height;
            best_.bpp = m.bpp;
            best_.refreshHz = hz;
            best_.exactSize = (m.width == reqWidth_ && m.height == reqHeight_);
            bestErr_ = err;
            bestHzDist_ = hzDist;
        }
    }

    const SelectedDisplayMode& Best() const noexcept { return best_; }

private:
    int reqWidth_ = 0;
    int reqHeight_ = 0;
    int targetBpp_ = 32;
    unsigned preferredHz_ = 0;
    SelectedDisplayMode best_{};
    std::int64_t bestErr_ = -1;
    std::uint64_t bestHzDist_ = 0;
};

inline SelectedDisplayMode SelectClosestDisplayMode(const DisplayModeInfo* modes,
                                                    std::size_t count, int reqWidth, int reqHeight,
                                                    int minBpp, unsigned preferredHz) noexcept {
    DisplayModeSelector selector(reqWidth, reqHeight, minBpp, preferredHz);
    if (!modes || count == 0) return selector.Best();
    for (std::size_t i = 0; i < count; ++i) {
        selector.Consider(modes[i]);
    }
    return selector.Best();
}

struct PixelFormatSummary {
    bool drawToWindow = false;
    bool supportOpenGL = false;
    bool doubleBuffer = false;
    bool rgba = false;
    int colorBits = 0;
    int depthBits = 0;
    int stencilBits = 0;
};

// Validates a WGL pixel format descriptor. UT2004 needs default-FB stencil (requireStencil=true);
// UT99 does not use default-FB stencil, so accepting existing stencil=0 formats (such as a window
// previously configured by stock OpenGLDrv) avoids rejecting valid hardware OpenGL windows.
inline bool IsUsablePixelFormatSummary(const PixelFormatSummary& pf, bool requireStencil) {
    return pf.drawToWindow && pf.supportOpenGL && pf.doubleBuffer && pf.rgba &&
           pf.colorBits >= 24 && pf.depthBits >= 16 && (!requireStencil || pf.stencilBits >= 8);
}

// UT2004's GIsOpenGL and GIsPixomatic during SetRes. WinDrv reads GIsOpenGL inside ResizeViewport
// to decide whether a fullscreen window has to cover the screen, so it must be right before the
// first one; the stock driver sets it when it is created. Put back unless SetRes worked, for the
// driver the game tries next.
template <typename Flag>
class OpenGLFlags {
public:
    OpenGLFlags(Flag* isOpenGL, Flag* isPixomatic) : openGL_(isOpenGL), pixomatic_(isPixomatic) {
        if (openGL_) oldOpenGL_ = std::exchange(*openGL_, Flag{1});
        if (pixomatic_) oldPixomatic_ = std::exchange(*pixomatic_, Flag{0});
    }
    ~OpenGLFlags() {
        if (kept_) return;
        if (openGL_) *openGL_ = oldOpenGL_;
        if (pixomatic_) *pixomatic_ = oldPixomatic_;
    }
    OpenGLFlags(const OpenGLFlags&) = delete;
    OpenGLFlags& operator=(const OpenGLFlags&) = delete;
    void Keep() { kept_ = true; }

private:
    Flag* openGL_;
    Flag* pixomatic_;
    Flag oldOpenGL_{};
    Flag oldPixomatic_{};
    bool kept_ = false;
};

// Matches OldUnreal UT99 v469f OpenGL.cpp:608, 696:
// Fullscreen sets BLIT_Fullscreen | BLIT_OpenGL (never BLIT_HardwarePaint, which triggers
// re-entrant WM_PAINT Repaint(1) in WinViewport.cpp). Windowed sets BLIT_HardwarePaint | BLIT_OpenGL.
inline std::uint32_t MakeUt99BlitFlags(bool fullscreen, std::uint32_t blitFullscreen,
                                       std::uint32_t blitOpenGL,
                                       std::uint32_t blitHardwarePaint) {
    return (fullscreen ? blitFullscreen : blitHardwarePaint) | blitOpenGL;
}

} // namespace urgl_win32
