#include "../src/gl/frame_timing.h"

#include <cmath>
#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (false)

int main() {
    using namespace std::chrono_literals;
    using Timing = urgl::FrameTiming;
    using Event = Timing::Event;
    Timing t;
    Timing::Clock::time_point now{};
    std::uint64_t frame = 1ull << 33;
    auto tick = [&](Timing::Clock::duration step) {
        now += step;
        return t.Record(now, ++frame);
    };
    for (int i = 0; i < 60; ++i) CHECK(tick(2s) == Event::None);
    CHECK(t.frames == 0 && t.slow == 0 && t.first.time_since_epoch() == 2s);
    CHECK(tick(0ms) == Event::None);
    CHECK(tick(99999us) == Event::None);
    CHECK(tick(100ms) == Event::Slow);
    CHECK(tick(585600us) == Event::Slow);
    CHECK(t.worstFrame == frame && t.worst == now && t.frames == 3 && t.slow == 2);
    CHECK(tick(1s) == Event::Gap);
    CHECK(tick(3s) == Event::Gap);
    CHECK(tick(10ms) == Event::None);
    CHECK(t.frames == 4 && t.slow == 2 && t.minMs == 10.0);
    CHECK(std::abs(t.maxMs - 585.6) < 1e-6 && std::abs(t.seconds - 0.795599) < 1e-6);
    for (int i = 2; i < 8; ++i) CHECK(tick(110ms) == Event::Slow);
    CHECK(tick(999999us) == Event::None);
    CHECK(t.frames == 11 && t.slow == 9 && t.worstFrame == frame && t.worst == now);
    t = {};
    CHECK(t.warmup == 0 && t.slow == 0 && t.frames == 0 && t.worstFrame == 0);
    CHECK(tick(1s) == Event::None && t.first == now);
    std::puts("PASS: frame timing");
    return 0;
}
