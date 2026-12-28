#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace gt3r::render {

// The simulation always runs at its own fixed rate.
enum class FrameRateTarget { Fps30, Fps60, Unlimited, Fps90, Fps120 };

inline const char* frame_rate_word(FrameRateTarget target) {
    using enum FrameRateTarget;
    switch (target) {
    case Fps30: return "30";
    case Fps60: return "60";
    case Fps90: return "90";
    case Fps120: return "120";
    case Unlimited: return "unlimited";
    }
    return "unlimited";
}

// Only the high targets need an explicit request on phones that default games to 60 Hz.
inline float high_refresh_hz(FrameRateTarget target) {
    return target == FrameRateTarget::Fps90 ? 90 : target == FrameRateTarget::Fps120 ? 120 : 0;
}

// Match fractional refresh rates (59.94, 119.88). On a 90 or 144 Hz display a 60 fps
// target still limits the loop to 60, including with VSync off. Film replays have their
// own cap and need equal slots, so they take the nearest whole number of refreshes.
inline double frame_limit_hz(FrameRateTarget target, double refresh_hz, double replay_cap = 0) {
    double rate = target == FrameRateTarget::Fps30 ? 30 : target == FrameRateTarget::Fps60 ? 60 : high_refresh_hz(target);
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

// What decides whether pictures nobody can see may be drawn less often.
struct UnseenRun {
    bool minimized = false, hidden = false; // the window's flags; one only covered by others is still seen (captured, in an overview)
    bool shown_again = true;                // the window's last event of the kind brought it back
    bool focused = false;                   // it has the keyboard: it is on the screen, whatever the flags say
    bool mobile = false;                    // the system stops an app that is away
    bool windowless = false, scripted = false, fixed_clock = false, benchmark = false; // a run without a player: every picture counts
    bool unpaced = false;                   // a video export
    bool device_test = false, headset = false;
    bool film = false;                      // a replay in film frames: each picture is made over its own time
    bool loading = false;                   // shaders being built, or a load that goes on once its picture is up
};

inline bool unseen(const UnseenRun& r) {
    if (!(r.minimized || r.hidden) || r.shown_again || r.focused) return false;
    return !(r.mobile || r.windowless || r.scripted || r.fixed_clock || r.benchmark || r.unpaced || r.device_test || r.headset || r.film || r.loading);
}

// Ten pictures a second while unseen (a tenth of a second is the longest step the game takes in one go). The updates
// keep their rate: where the display held them, its refresh rate.
inline FrameRates unseen_rates(FrameRates seen, double refresh_hz) {
    constexpr double kDraw = 10;
    return {seen.draw > 0 ? std::min(seen.draw, kDraw) : kDraw, seen.update > 0 ? seen.update : refresh_hz > 0 ? refresh_hz : 60};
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
