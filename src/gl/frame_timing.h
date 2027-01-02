#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace urgl {

// Per-context diagnostics for URGL_FPS_LOG. Measure successive EndFrame calls, including swaps.
struct FrameTiming {
    using Clock = std::chrono::steady_clock;
    static constexpr unsigned kWarmup = 60;
    static constexpr unsigned kDetailLimit = 8;
    enum class Event { None, Slow, Gap };

    unsigned warmup = 0;
    std::uint64_t frames = 0, slow = 0, worstFrame = 0;
    Clock::time_point first{}, last{}, worst{};
    double seconds = 0.0, minMs = 0.0, maxMs = 0.0, lastMs = 0.0;

    Event Record(Clock::time_point now, std::uint64_t frame) {
        if (!warmup) first = now;
        const auto previous = last;
        last = now;
        if (warmup < kWarmup) {
            ++warmup;
            return Event::None;
        }
        if (now <= previous) return Event::None;
        const auto elapsed = now - previous;
        const double dt = std::chrono::duration<double>(elapsed).count();
        lastMs = dt * 1000.0;
        // Keep map loads and alt-tabs out of the average, but report long gaps separately.
        if (elapsed >= std::chrono::seconds(1)) return Event::Gap;
        minMs = frames ? std::min(minMs, lastMs) : lastMs;
        if (lastMs > maxMs) {
            maxMs = lastMs;
            worstFrame = frame;
            worst = now;
        }
        seconds += dt;
        ++frames;
        if (elapsed >= std::chrono::milliseconds(100) && ++slow <= kDetailLimit)
            return Event::Slow;
        return Event::None;
    }
};

} // namespace urgl
