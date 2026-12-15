#include "race/replay_scrub.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gt3r::race {

void ReplayTransport::reset() {
    paused_ = false;
    dragging_ = false;
    paused_before_drag_ = false;
    speed_index_ = kNormalSpeedIndex;
    bar_timer_ = 0.0;
}

std::string ReplayTransport::speed_label() const {
    const double s = speed();
    if (s == 0.25) return "1/4x";
    if (s == 0.5) return "1/2x";
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%gx", s);
    return buf;
}

void ReplayTransport::reveal(double seconds) { bar_timer_ = std::max(bar_timer_, seconds); }

void ReplayTransport::toggle_pause() { paused_ = !paused_; }

void ReplayTransport::set_paused(bool paused) { paused_ = paused; }

void ReplayTransport::cycle_speed() {
    speed_index_ = (speed_index_ + 1) % kSpeeds.size();
    reveal();
}

void ReplayTransport::step_speed(int delta) {
    const int n = int(kSpeeds.size());
    speed_index_ = size_t(std::clamp(int(speed_index_) + delta, 0, n - 1));
    reveal();
}

void ReplayTransport::begin_drag() {
    if (dragging_) return;
    dragging_ = true;
    paused_before_drag_ = paused_;
    paused_ = true;
}

void ReplayTransport::end_drag() {
    if (!dragging_) return;
    dragging_ = false;
    paused_ = paused_before_drag_;
    reveal();
}

void ReplayTransport::tick_ui(double dt) {
    if (bar_timer_ > 0.0) bar_timer_ = std::max(0.0, bar_timer_ - std::max(0.0, dt));
}

u32 ReplayTransport::clamp_target(s64 target, u32 total_ticks) {
    if (target <= 0) return 0;
    if (target >= s64(total_ticks)) return total_ticks;
    return u32(target);
}

u32 ReplayTransport::relative_target(u32 current, s64 delta, u32 total_ticks) {
    return clamp_target(s64(current) + delta, total_ticks);
}

u32 ReplayTransport::fraction_to_tick(float fraction, u32 total_ticks) {
    if (total_ticks == 0) return 0;
    const float clamped = std::clamp(fraction, 0.0f, 1.0f);
    const double scaled = std::round(double(clamped) * double(total_ticks));
    return clamp_target(s64(scaled), total_ticks);
}

std::string ReplayTransport::format_time(u32 tick, double hz) {
    const double sec = hz > 0.0 ? double(tick) / hz : 0.0;
    const long long tenths = std::llround(std::max(0.0, sec) * 10.0);
    const long long total_s = tenths / 10;
    const long long mins = total_s / 60;
    const long long s = total_s % 60;
    const long long d = tenths % 10;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld:%02lld.%lld", mins, s, d);
    return buf;
}

ReplayScrubAction ReplayScrubControls::update(const ReplayScrubPad& pad, bool paused, double dt) {
    ReplayScrubAction a;
    a.toggle_pause = pad.pause;
    a.cycle_speed = pad.speed;
    const int pressed = pad.fwd_pressed ? 1 : pad.back_pressed ? -1 : 0;
    const int held = pad.fwd ? 1 : pad.back ? -1 : 0;
    int dir = 0;
    if (pressed != 0) {
        dir = pressed;
        hold_dir_ = pressed;
        hold_t_ = kRepeatDelay;
    } else if (held != 0 && held == hold_dir_) {
        hold_t_ -= dt;
        if (hold_t_ <= 0.0) {
            dir = held;
            hold_t_ = paused ? kRepeatPaused : kRepeatPlaying;
        }
    } else {
        reset();
    }
    if (dir != 0) a.seek = paused ? s64(dir) : dir > 0 ? s64(ReplayTransport::kFwdJumpTicks) : -s64(ReplayTransport::kBackJumpTicks);
    else if (paused && (pad.jump_fwd || pad.jump_back))
        a.seek = pad.jump_fwd ? s64(ReplayTransport::kFwdJumpTicks) : -s64(ReplayTransport::kBackJumpTicks);
    return a;
}

} // namespace gt3r::race
