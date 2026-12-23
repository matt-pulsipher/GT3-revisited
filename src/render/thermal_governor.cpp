#include "render/thermal_governor.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>

namespace gt3r::render {

namespace {

constexpr float kLowestRate = 55;   // (a display mode or a fraction of one under this: not a step but for the rates below)
constexpr float kSteadyLowest = 30; // the rates under the floor: none under this

bool same_rate(float a, float b) { return std::abs(a - b) < 0.5f; }

std::string rate_text(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3g", double(v));
    return b;
}

} // namespace

float display_for_rate(const std::vector<float>& refresh_rates, float fps) {
    if (!(fps > 1)) return 0;
    float best = 0;
    int best_k = 0;
    for (float r : refresh_rates) {
        if (!(r >= kLowestRate - 0.5f)) continue;
        const int k = int(std::lround(r / fps));
        if (k < 1 || std::abs(r - float(k) * fps) > 0.01f * r) continue; // (not a whole multiple of the rate)
        // At least two refreshes a frame, then the slowest such mode; one refresh a frame only when there is no other.
        const bool better = best == 0 || ((k >= 2) != (best_k >= 2) ? k >= 2 : (k >= 2 ? r < best : r > best));
        if (better) best = r, best_k = k;
    }
    return best;
}

std::vector<ThermalStep> thermal_ladder(std::vector<float> rates, float top_fps) {
    std::erase_if(rates, [](float r) { return !(r > 1); });
    if (rates.empty()) rates.push_back(top_fps > 1 ? top_fps : 60.0f);
    std::sort(rates.begin(), rates.end(), std::greater<>());
    rates.erase(std::unique(rates.begin(), rates.end(), same_rate), rates.end());
    std::vector<float> fps;
    for (float r : rates) {
        for (int k = 1; r / float(k) >= kLowestRate; ++k) fps.push_back(r / float(k));
        // (under 60: the rate the dynamic resolution aims at on this mode, its first whole number of refreshes at or over
        // 1/60 s; 45 on 90 Hz)
        if (r >= kLowestRate - 0.5f)
            if (const float f = r / std::ceil(r / 60.5f); f < 59.5f && f >= kSteadyLowest - 0.01f) fps.push_back(f);
    }
    if (top_fps > 1) std::erase_if(fps, [&](float f) { return f > top_fps + 0.5f; });
    if (fps.empty()) fps.push_back(top_fps > 1 ? top_fps : rates.front());
    std::sort(fps.begin(), fps.end(), std::greater<>());
    fps.erase(std::unique(fps.begin(), fps.end(), same_rate), fps.end());
    std::vector<ThermalStep> out;
    for (float f : fps) {
        const float hz = display_for_rate(rates, f);
        out.push_back({f, hz > 0 ? hz : rates.front()});
    }
    return out;
}

float thermal_paced_rate(float fps, float refresh_hz) {
    if (!(fps > 1 && refresh_hz > 1)) return fps;
    // A nominal 60 Hz mode can be 59.94, and a 120 Hz mode a little over 120.
    const float every = std::max(1.0f, std::ceil(refresh_hz / (fps + 0.5f)));
    return refresh_hz / every;
}

const char* heat_word(ThermalGovernor::Heat h) {
    switch (h) {
    case ThermalGovernor::Heat::Cool: return "cool";
    case ThermalGovernor::Heat::Mild: return "mild";
    case ThermalGovernor::Heat::Warm: return "warm";
    case ThermalGovernor::Heat::Hot: return "hot";
    default: return "unknown";
    }
}

std::string describe(const ThermalStep& s) {
    std::string out = rate_text(s.fps) + " fps";
    if (s.display_hz > 0) out += " on " + rate_text(s.display_hz) + " Hz";
    return out;
}

void ThermalGovernor::reset(std::vector<ThermalStep> ladder, const Tuning& tuning) {
    if (ladder.empty()) ladder.push_back(ThermalStep{});
    ladder_ = std::move(ladder);
    tune_ = tuning;
    step_ = 0;
    heat_ = Heat::Unknown;
    status_ = -1;
    headroom_ = headroom_at_down_ = std::nanf("");
    headroom_at_s_ = -1e9;
    up_wait_s_ = tune_.up_wait_s;
    blocked_for_s_ = tune_.blocked_s;
    blocked_until_s_.assign(ladder_.size(), -1e9);
    failed_until_s_.assign(ladder_.size(), -1e9);
    last_down_s_ = last_up_s_ = last_trouble_s_ = -1e9;
    cool_since_s_ = -1;
    probing_ = false;
    win_rate_ = 0, win_time_ms_ = 0, win_frames_ = 0, slow_windows_ = 0, kept_windows_ = 0;
    grace_until_s_ = -1;
    changed_ = false;
}

void ThermalGovernor::hold(double now_s, double grace_s) {
    grace_until_s_ = std::max(grace_until_s_, now_s + grace_s);
    win_rate_ = 0;
}

float ThermalGovernor::floor_rate() const {
    float floor = 0;
    for (const ThermalStep& s : ladder_)
        if (s.fps >= kLowestRate - 0.5f && (floor == 0 || s.fps < floor)) floor = s.fps;
    return floor > 0 ? floor : ladder_.back().fps;
}

bool ThermalGovernor::blocked(double now_s, size_t step) const { return std::max(blocked_until_s_[step], failed_until_s_[step]) > now_s; }

void ThermalGovernor::move_to(double now_s, size_t to, const char* why, double fps) {
    to = std::min(to, ladder_.size() - 1);
    if (to == step_) return;
    if (to > step_) {
        last_down_s_ = now_s, probing_ = false;
        headroom_at_down_ = headroom_;
    } else {
        last_up_s_ = now_s, probing_ = true;
        headroom_at_down_ = std::nanf(""); // (a forecast falling since a step down before this one says nothing of it)
    }
    change_ = {step_, to, why, fps};
    changed_ = true;
    step_ = to;
    slow_windows_ = 0, kept_windows_ = 0;
    hold(now_s, tune_.grace_s); // (the frame rate judged again at the new step, once the display has switched)
}

void ThermalGovernor::thermal(double now_s, float headroom, int status) {
    if (!std::isnan(headroom)) headroom_ = headroom, headroom_at_s_ = now_s;
    else if (now_s - headroom_at_s_ > 6) headroom_ = std::nanf(""); // (none given for a while: unknown)
    status_ = status;
    const bool hr = !std::isnan(headroom_);
    Heat heat = Heat::Mild;
    if (!hr && status_ < 0) heat = Heat::Unknown;
    else if ((hr && headroom_ >= tune_.hot) || status_ >= 3) heat = Heat::Hot;
    else if (hr ? headroom_ >= tune_.warm : status_ >= 2) heat = Heat::Warm;
    else if (hr ? headroom_ < tune_.cool && status_ <= 1 : status_ <= 0) heat = Heat::Cool;
    heat_ = heat;

    if (probing_ && now_s - last_up_s_ >= tune_.probe_s) probing_ = false; // (the step up held)
    if (up_wait_s_ > tune_.up_wait_s && now_s - last_trouble_s_ >= tune_.calm_s) {
        up_wait_s_ = std::max(tune_.up_wait_s, up_wait_s_ / 2);
        last_trouble_s_ = now_s;
    }
    if (heat == Heat::Hot || heat == Heat::Warm) {
        cool_since_s_ = -1;
        if (std::exchange(probing_, false)) up_wait_s_ = std::min(up_wait_s_ * 2, tune_.up_wait_max_s); // (one step up too many)
        last_trouble_s_ = now_s;
        if (step_ + 1 >= ladder_.size()) return;
        if (heat == Heat::Hot) {
            if (now_s - last_down_s_ >= tune_.hot_hold_s) move_to(now_s, step_ + 2, "hot", 0);
            return;
        }
        // Warm: a step down, then time for the temperature to answer; none while the forecast falls since the last one (the
        // step is working), and none under the floor (60) for warm alone.
        if (ladder_[step_ + 1].fps < floor_rate() - 0.5f) return;
        const bool falling = hr && !std::isnan(headroom_at_down_) && headroom_ < headroom_at_down_ - 0.02f;
        if (now_s - last_down_s_ >= tune_.warm_hold_s && !falling) move_to(now_s, step_ + 1, "warm", 0);
        return;
    }
    if (heat == Heat::Cool || heat == Heat::Unknown) {
        if (cool_since_s_ < 0) cool_since_s_ = now_s;
    } else {
        cool_since_s_ = -1;
    }
    if (cool_since_s_ >= 0 && step_ > 0 && now_s - cool_since_s_ >= up_wait_s_ && now_s - std::max(last_down_s_, last_up_s_) >= up_wait_s_ &&
        !blocked(now_s, step_ - 1))
        move_to(now_s, step_ - 1, "cool", 0);
}

void ThermalGovernor::frame(double now_s, double frame_ms, bool race, float refresh_hz) {
    if (race && frame_ms > 250) hold(now_s, tune_.grace_s); // (a load, a pause: its first frames are not the pace either)
    if (!race || !(frame_ms > 0) || frame_ms > 250 || now_s < grace_until_s_) {
        win_rate_ = 0;
        return;
    }
    // A delayed mode change can arrive after the grace period. The old frames kept a different pace.
    const float rate = thermal_paced_rate(current().fps, refresh_hz);
    if (!same_rate(win_rate_, rate)) {
        win_rate_ = rate, win_time_ms_ = 0, win_frames_ = 0;
        return;
    }
    win_time_ms_ += frame_ms, ++win_frames_;
    if (win_time_ms_ < tune_.perf_window_s * 1000) return;
    const double fps = win_frames_ * 1000.0 / win_time_ms_;
    win_time_ms_ = 0, win_frames_ = 0;
    if (fps >= tune_.keep_share * win_rate_) {
        slow_windows_ = 0;
        ++kept_windows_;
        return;
    }
    // (a rate kept until now: a slow window or two are a passage, a change of view; three its pace)
    if (kept_windows_ > 0 && ++slow_windows_ < tune_.upper_windows) return;
    slow_windows_ = 0;
    // The highest rate the game keeps (the last step at the least); the rates over it not tried for a while.
    size_t to = step_;
    while (to + 1 < ladder_.size() && ladder_[to].fps * tune_.keep_share > fps) ++to;
    if (to == step_) return;
    const bool tried = probing_ && now_s - last_up_s_ < tune_.probe_s; // (tried by a step up and not kept)
    for (size_t i = 0; i < to; ++i) {
        if (!(ladder_[i].fps > ladder_[to].fps + 0.5f)) continue;
        blocked_until_s_[i] = std::max(blocked_until_s_[i], now_s + blocked_for_s_);
        if (tried) failed_until_s_[i] = std::max(failed_until_s_[i], now_s + tune_.failed_try_s);
    }
    blocked_for_s_ = std::min(blocked_for_s_ * 2, tune_.blocked_max_s);
    move_to(now_s, to, "slow", fps);
    probing_ = false; // (not the temperature's: the wait for a step up stays)
}

bool ThermalGovernor::take_change(Change& out) {
    if (!changed_) return false;
    out = change_;
    changed_ = false;
    return true;
}

} // namespace gt3r::render
