#include "render/thermal_governor.h"

#include <algorithm>
#include <cstdio>
#include <functional>

namespace gt3r::render {

namespace {

constexpr float kLowestRate = 55; // (a display rate or a fraction of one under this: not a step)

bool same_rate(float a, float b) { return std::abs(a - b) < 0.5f; }

std::string rate_text(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3g", double(v));
    return b;
}

} // namespace

std::vector<ThermalStep> thermal_ladder(std::vector<float> rates, float current_hz, bool limit_60fps, const std::vector<float>& scales) {
    std::erase_if(rates, [](float r) { return !(r > 1); });
    if (rates.empty()) rates.push_back(current_hz > 1 ? current_hz : 60.0f);
    std::sort(rates.begin(), rates.end(), std::greater<>());
    rates.erase(std::unique(rates.begin(), rates.end(), same_rate), rates.end());
    const float fastest = rates.front();
    std::vector<ThermalStep> c;
    for (float r : rates)
        for (int k = 1; r / float(k) >= kLowestRate; ++k) c.push_back({r / float(k), r, 0});
    if (c.empty()) c.push_back({fastest, fastest, 0}); // (a display under 55 Hz)
    if (limit_60fps) {
        // ([video] limit_60fps: every second, third ... refresh of the fastest, as near 60 as that comes from above)
        const int every = std::max(1, int(std::floor(fastest / 60.0f + 0.25f)));
        const float cap = fastest / float(every) + 0.5f;
        std::vector<ThermalStep> kept;
        for (const ThermalStep& s : c)
            if (s.fps <= cap) kept.push_back(s);
        if (!kept.empty()) c = std::move(kept);
    }
    // The costliest first; of the same rate, the one on a display refresh of its own, else on the fastest refresh.
    std::stable_sort(c.begin(), c.end(), [](const ThermalStep& a, const ThermalStep& b) {
        if (!same_rate(a.fps, b.fps)) return a.fps > b.fps;
        const bool ao = same_rate(a.fps, a.display_hz), bo = same_rate(b.fps, b.display_hz);
        if (ao != bo) return ao;
        return a.display_hz > b.display_hz;
    });
    c.erase(std::unique(c.begin(), c.end(), [](const ThermalStep& a, const ThermalStep& b) { return same_rate(a.fps, b.fps); }), c.end());
    std::vector<ThermalStep> out(c.begin(), c.end() - 1);
    const ThermalStep lowest = c.back();
    if (scales.empty()) out.push_back(lowest);
    for (float s : scales) out.push_back({lowest.fps, lowest.display_hz, s});
    return out;
}

std::vector<float> thermal_scales(float max_scale, float min_scale, bool dynamic) {
    if (!dynamic) return {};
    std::vector<float> out{0};
    float last = max_scale;
    for (float share : {0.85f, 0.72f, 0.60f}) {
        const float s = std::max(max_scale * share, min_scale);
        if (last - s < 0.04f) continue; // (less than a step of the dynamic resolution's)
        out.push_back(s);
        last = s;
    }
    return out;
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
    if (s.scale > 0) out += ", resolution up to " + std::to_string(int(std::lround(s.scale * 100))) + "%";
    return out;
}

void ThermalGovernor::reset(std::vector<ThermalStep> ladder, size_t start, const Tuning& tuning) {
    if (ladder.empty()) ladder.push_back(ThermalStep{});
    ladder_ = std::move(ladder);
    tune_ = tuning;
    step_ = std::min(start, ladder_.size() - 1);
    up_wait_s_ = tune_.up_wait_s;
    blocked_for_s_ = tune_.blocked_s;
    blocked_until_s_.assign(ladder_.size(), -1e9);
    last_down_s_ = last_up_s_ = last_trouble_s_ = -1e9;
    cool_since_s_ = -1;
    probing_ = false;
    win_start_s_ = -1, win_time_ms_ = 0, win_frames_ = 0, slow_windows_ = 0;
    changed_ = false;
}

void ThermalGovernor::relabel(std::vector<ThermalStep> ladder) {
    if (ladder.empty()) ladder.push_back(ThermalStep{});
    const size_t best = nearest(ladder, current());
    std::vector<double> blocked(ladder.size(), -1e9);
    for (size_t i = 0; i < ladder.size(); ++i)
        for (size_t j = 0; j < ladder_.size(); ++j)
            if (same_rate(ladder[i].fps, ladder_[j].fps) && std::abs(ladder[i].scale - ladder_[j].scale) < 0.01f) blocked[i] = std::max(blocked[i], blocked_until_s_[j]);
    ladder_ = std::move(ladder);
    blocked_until_s_ = std::move(blocked);
    step_ = best;
}

size_t ThermalGovernor::nearest(const std::vector<ThermalStep>& ladder, const ThermalStep& like) {
    size_t best = 0;
    float best_d = 1e9f;
    for (size_t i = 0; i < ladder.size(); ++i) {
        const float d = std::abs(ladder[i].fps - like.fps) * 10 + std::abs((ladder[i].scale > 0 ? ladder[i].scale : 4) - (like.scale > 0 ? like.scale : 4));
        if (d < best_d) best_d = d, best = i;
    }
    return best;
}

bool ThermalGovernor::blocked(double now_s, size_t step) const { return step < blocked_until_s_.size() && blocked_until_s_[step] > now_s; }

void ThermalGovernor::account(double now_s) {
    if (stats_at_s_ < 0) return;
    const double dt = std::max(0.0, now_s - stats_at_s_);
    stats_at_s_ = now_s;
    for (auto& [step, s] : stats_steps_)
        if (step == current()) {
            s += dt;
            return;
        }
    stats_steps_.push_back({current(), dt});
}

void ThermalGovernor::move_to(double now_s, size_t to, const char* why, double fps) {
    to = std::min(to, ladder_.size() - 1);
    if (to == step_) return;
    account(now_s);
    if (to > step_) {
        last_down_s_ = now_s, probing_ = false;
        headroom_at_down_ = headroom_;
    } else {
        last_up_s_ = now_s, probing_ = true;
    }
    change_ = {step_, to, why, fps};
    changed_ = true;
    step_ = to;
    ++stats_changes_;
    win_start_s_ = -1, win_time_ms_ = 0, win_frames_ = 0, slow_windows_ = 0; // (the frame rate judged again at the new step)
}

void ThermalGovernor::thermal(double now_s, float headroom, int status) {
    account(now_s);
    if (!std::isnan(headroom)) headroom_ = headroom, headroom_at_s_ = now_s;
    else if (now_s - headroom_at_s_ > 6) headroom_ = std::nanf(""); // (none given for a while: unknown)
    status_ = status;
    const bool hr = !std::isnan(headroom_);
    if (stats_start_s_ >= 0) {
        if (hr) stats_hr_min_ = std::min(stats_hr_min_, headroom_), stats_hr_max_ = std::max(stats_hr_max_, headroom_);
        stats_status_max_ = std::max(stats_status_max_, status_);
    }
    Heat heat = Heat::Mild;
    if (!hr && status_ < 0) heat = Heat::Unknown;
    else if ((hr && headroom_ >= tune_.hot) || status_ >= 3) heat = Heat::Hot;
    else if ((hr && headroom_ >= tune_.warm) || status_ >= 2) heat = Heat::Warm;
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
        // Warm: a step down, then time for the temperature to answer; and none while the forecast already falls since the
        // last one (the step is working).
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
        move_to(now_s, step_ - 1, heat == Heat::Unknown ? "try" : "cool", 0);
}

void ThermalGovernor::frame(double now_s, double frame_ms, bool race) {
    account(now_s);
    if (race && stats_start_s_ >= 0 && frame_ms > 0) {
        ++stats_frames_, stats_time_ms_ += frame_ms;
        if (frame_ms > 1.5 * 1000.0 / std::max(1.0f, current().fps)) ++stats_late_;
    }
    if (!race || !(frame_ms > 0) || frame_ms > 250) { // (a load, a pause: judged again from the next frame)
        win_start_s_ = -1, win_time_ms_ = 0, win_frames_ = 0;
        return;
    }
    if (win_start_s_ < 0) { // (the window's first frame: its time may go back over what came before)
        win_start_s_ = now_s, win_time_ms_ = 0, win_frames_ = 0;
        return;
    }
    win_time_ms_ += frame_ms, ++win_frames_;
    if (win_time_ms_ < tune_.perf_window_s * 1000) return;
    const double fps = win_frames_ * 1000.0 / win_time_ms_;
    win_start_s_ = now_s, win_time_ms_ = 0, win_frames_ = 0;
    const float lowest = ladder_.back().fps;
    if (same_rate(current().fps, lowest)) {
        // The lowest rate not kept for a few windows in a row (the dynamic resolution holds frames up to 10% over its
        // target: 55 fps under a 60 limit for minutes on a warm OnePlus 10T): the resolution's next limit, and this step not
        // tried again for a while.
        if (fps >= tune_.floor_keep_share * current().fps) {
            slow_windows_ = 0;
            return;
        }
        if (++slow_windows_ < tune_.floor_windows || step_ + 1 >= ladder_.size()) return;
        slow_windows_ = 0;
        blocked_until_s_[step_] = std::max(blocked_until_s_[step_], now_s + blocked_for_s_);
        blocked_for_s_ = std::min(blocked_for_s_ * 2, tune_.blocked_max_s);
        move_to(now_s, step_ + 1, "slow", fps);
        probing_ = false;
        return;
    }
    slow_windows_ = 0;
    if (fps >= tune_.keep_share * current().fps) return;
    // The highest rate the game keeps (the lowest at the least); the rates over it not tried for a while.
    size_t to = step_;
    while (to + 1 < ladder_.size() && !same_rate(ladder_[to].fps, lowest) && ladder_[to].fps * tune_.keep_share > fps) ++to;
    for (size_t i = 0; i < to; ++i)
        if (ladder_[i].fps > ladder_[to].fps + 0.5f) blocked_until_s_[i] = std::max(blocked_until_s_[i], now_s + blocked_for_s_);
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

void ThermalGovernor::begin_stats(double now_s) {
    stats_start_s_ = stats_at_s_ = now_s;
    stats_steps_.clear();
    stats_frames_ = stats_late_ = stats_changes_ = 0;
    stats_time_ms_ = 0;
    stats_hr_min_ = 1e9f, stats_hr_max_ = -1e9f;
    stats_status_max_ = -1;
}

std::string ThermalGovernor::stats(double now_s) const {
    if (stats_start_s_ < 0) return "none";
    const double total = std::max(0.0, now_s - stats_start_s_);
    char b[256];
    std::snprintf(b, sizeof b, "%.0f s, %zu frames, %.1f fps on average, %.1f%% late (over 1.5 frames)", total, stats_frames_,
                  stats_time_ms_ > 0 ? stats_frames_ * 1000.0 / stats_time_ms_ : 0.0, stats_frames_ ? 100.0 * double(stats_late_) / double(stats_frames_) : 0.0);
    std::string out = b;
    std::vector<std::pair<ThermalStep, double>> steps = stats_steps_;
    bool found = false;
    for (auto& [step, s] : steps)
        if (step == current()) s += std::max(0.0, now_s - stats_at_s_), found = true;
    if (!found) steps.push_back({current(), std::max(0.0, now_s - stats_at_s_)});
    std::stable_sort(steps.begin(), steps.end(), [](const auto& a, const auto& b) { return a.first.fps != b.first.fps ? a.first.fps > b.first.fps : (a.first.scale > 0 ? a.first.scale : 9) > (b.first.scale > 0 ? b.first.scale : 9); });
    for (const auto& [step, s] : steps) {
        std::snprintf(b, sizeof b, "; %s: %.0f s (%.0f%%)", describe(step).c_str(), s, total > 0 ? 100.0 * s / total : 0.0);
        out += b;
    }
    std::snprintf(b, sizeof b, "; %zu changes", stats_changes_);
    out += b;
    if (stats_hr_max_ >= stats_hr_min_) {
        std::snprintf(b, sizeof b, "; headroom %.2f to %.2f", double(stats_hr_min_), double(stats_hr_max_));
        out += b;
    }
    if (stats_status_max_ >= 0) out += "; status up to " + std::to_string(stats_status_max_);
    return out;
}

} // namespace gt3r::render
