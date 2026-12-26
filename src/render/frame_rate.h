#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace gt3r::render {

// In Display's choice order. The simulation always runs at its own fixed rate.
enum class FrameRateTarget { Fps30, Fps60, Unlimited };

inline const char* frame_rate_word(FrameRateTarget target) {
    return target == FrameRateTarget::Fps30 ? "30" : target == FrameRateTarget::Fps60 ? "60" : "unlimited";
}

// Match fractional refresh rates (59.94, 119.88). On a 90 or 144 Hz display a 60 fps
// target still limits the loop to 60, including with VSync off. Film replays have their
// own cap and need equal slots, so they take the nearest whole number of refreshes.
inline double frame_limit_hz(FrameRateTarget target, double refresh_hz, double replay_cap = 0) {
    double rate = target == FrameRateTarget::Fps30 ? 30 : target == FrameRateTarget::Fps60 ? 60 : 0;
    const auto aligned = [refresh_hz](double fps) {
        return refresh_hz > 0 ? refresh_hz / std::max(1.0, std::round(refresh_hz / fps)) : fps;
    };
    if (rate > 0 && std::abs(aligned(rate) - rate) < 0.25) rate = aligned(rate);
    if (replay_cap > 0) rate = rate > 0 ? std::min(rate, aligned(replay_cap)) : aligned(replay_cap);
    return rate;
}

// SDL's main callback runs input and simulation. Only the drawing is halved at 30 fps.
// Film replays budget the entire slot for supersampling. Fixed-clock captures and
// benchmarks advance one update per picture. Zero leaves the callback rate alone.
struct FrameRates {
    double draw = 0, update = 0;
    bool operator==(const FrameRates&) const = default;
};

inline FrameRates frame_rates(FrameRateTarget target, double refresh_hz, double replay_cap, bool fixed_clock,
                              double thermal_cap = 0) {
    double draw = frame_limit_hz(target, refresh_hz, replay_cap);
    if (replay_cap <= 0 && thermal_cap > 0 && (draw <= 0 || thermal_cap < draw)) draw = thermal_cap;
    if (replay_cap > 0 || fixed_clock || draw <= 0) return {draw, draw};
    return {draw, std::max(draw, frame_limit_hz(FrameRateTarget::Fps60, refresh_hz))};
}

// Keep the deadline across callbacks so jitter doesn't cost a whole refresh.
// Drop missed slots after a stall. Also used to pace iOS display link callbacks.
class FrameDeadline {
public:
    bool due(std::uint64_t now_ns, double hz) {
        if (hz <= 0) return true;
        const auto period = std::uint64_t(1e9 / hz + 0.5);
        if (now_ns + period / 8 < next_) return false;
        if (!next_ || now_ns >= next_ + period) next_ = now_ns;
        next_ += period;
        return true;
    }

private:
    std::uint64_t next_ = 0;
};

// Wall time between drawings, including updates that only sampled input and ran
// the simulation. An overdue frame draws immediately, even on consecutive updates.
class DrawClock {
public:
    std::optional<double> advance(std::uint64_t now_ns, double update_s, FrameRates rates) {
        elapsed_ += update_s;
        if (rates.draw < rates.update && !deadline_.due(now_ns, rates.draw)) return std::nullopt;
        return std::exchange(elapsed_, 0.0);
    }

private:
    FrameDeadline deadline_;
    double elapsed_ = 0;
};

} // namespace gt3r::render
