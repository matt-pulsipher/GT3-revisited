#pragma once

// The thermal governor ([video] thermal = auto): a phone or tablet held to a frame rate it can keep once warm, instead of
// one that collapses when the system throttles. Measured on a OnePlus 10T (Adreno 730, 120 Hz): 74 fps cold, the GPU at
// 94 C in 80 s, then Android's own limits took it to 60, 50, and 46 fps from 14 minutes on (thermal status 3, severe).
//
// It walks a ladder of steps, the costliest first: the frame rates the display offers above its lowest (120, 90 on that
// phone), then the lowest (60) with the dynamic resolution's top lowered in turn (100%, 85%, 72%, 60% of it). Two things
// move it:
//  - the system's forecast of its thermal headroom (Android 12+: 1.0 is where it throttles hard) and its thermal status
//    (Android 11+: 0 none, 1 light, 2 moderate, 3 severe ...), read every couple of seconds. Warm (a forecast at or over
//    `warm`, or moderate): one step down, then 20 s for the temperature to answer before another. Hot (the forecast at or
//    over `hot`, or severe): two steps down at once. Cool (the forecast under `cool`, no more than light): one step back
//    up after `up_wait` seconds of it (60 s at first). A step up followed within 90 s by warm or hot was one too many:
//    the wait before the next doubles (up to 8 minutes), and comes back down after 5 minutes held without trouble.
//  - the frame rate itself: a step whose rate the game does not keep (under 92% of it over 3 s of a race's frames) gives
//    way at once to the highest rate it does keep, and is not tried again for 2 minutes (doubled each time, up to 10).
// The gap between cool and warm and the waits keep it from pumping: a step changes every 20 s at the most going down,
// every minute at the most going up. Without any thermal reading (a computer, Android 10 and older) only the frame rate
// moves it, and every minute it may try a step up.
//
// Pure: the app reads the system (platform/thermal.h) and applies the step (the frame limit, the display's refresh, the
// dynamic resolution's limit, DynamicScale::set_limit). Times in seconds of a steady clock.

#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace gt3r::render {

struct ThermalStep {
    float fps = 60;        // the frame rate to hold the frames to
    float display_hz = 60; // the display refresh to ask for (0: the display's own)
    float scale = 0;       // the dynamic resolution's limit (0: none)
    bool operator==(const ThermalStep&) const = default;
};

// The ladder for a display offering `refresh_rates` (Hz, any order; empty: `current_hz` alone): every rate of 55 Hz and
// over, and every whole fraction of one (120 / 2 = 60) of 55 and over, the costliest first; each rate on the display
// refresh of the same rate where there is one (vsync paces the frames evenly, and a slower panel uses less power), else
// on the fastest it divides. `limit_60fps`: no rate above the 60-ish one ([video] limit_60fps). Then the lowest rate with
// each of `scales` (the dynamic resolution's limits, highest first; empty: none). Never empty.
std::vector<ThermalStep> thermal_ladder(std::vector<float> refresh_rates, float current_hz, bool limit_60fps, const std::vector<float>& scales);
// The dynamic resolution's limits for a top of `max_scale`: 100%, 85%, 72% and 60% of it, those that stay over the
// dynamic resolution's least (`min_scale`) and differ by a step; the first is 0 (none). Empty without dynamic resolution.
std::vector<float> thermal_scales(float max_scale, float min_scale, bool dynamic);

// The thermal governor's thresholds and times (ThermalGovernor::Tuning).
struct ThermalTuning {
    float warm = 0.80f, hot = 0.95f, cool = 0.65f; // the forecast headroom's thresholds
    double warm_hold_s = 20, hot_hold_s = 4;       // after a step down, before the next
    double up_wait_s = 60, up_wait_max_s = 480;    // cool before a step up; its longest
    double probe_s = 90;                           // a step up warm within this was one too many
    double calm_s = 300;                           // held without trouble: the wait halves
    double perf_window_s = 3;                      // a race's frames judged together
    float keep_share = 0.92f;                      // a rate kept: this share of it on average
    float floor_keep_share = 0.95f;                // the lowest rate kept: this share of it, else a resolution step down
    int floor_windows = 2;                         // ...after this many windows in a row under it
    double blocked_s = 120, blocked_max_s = 600;   // a rate not kept: not tried for this long
};

class ThermalGovernor {
public:
    using Tuning = ThermalTuning;
    enum class Heat { Unknown, Cool, Mild, Warm, Hot };

    // Starts over on `ladder` (costliest first; not empty) at step `start` (clamped). The statistics stay.
    void reset(std::vector<ThermalStep> ladder, size_t start = 0, const Tuning& tuning = {});
    // A new ladder for the same display (another dynamic resolution top, the limit changed): the same frame rate and
    // limit share kept where it is on it, the rest as it was.
    void relabel(std::vector<ThermalStep> ladder);
    // The step of `ladder` nearest `like`: the same rate with the nearest resolution limit, else the nearest rate.
    static size_t nearest(const std::vector<ThermalStep>& ladder, const ThermalStep& like);

    // A thermal reading at `now_s`: the forecast headroom (NaN: none) and the status (-1: unknown).
    void thermal(double now_s, float headroom, int status);
    // A frame of `frame_ms` that ended at `now_s`; `race`: a race's frame, judged for the frame rate (not a load's: over
    // 250 ms starts the window again).
    void frame(double now_s, double frame_ms, bool race);

    size_t step() const { return step_; }
    const ThermalStep& current() const { return ladder_[step_]; }
    const std::vector<ThermalStep>& ladder() const { return ladder_; }
    Heat heat() const { return heat_; }
    float headroom() const { return headroom_; }
    int status() const { return status_; }

    // The last change, once: why ("warm", "hot", "cool", "slow", "start"), the step before. False when none since.
    struct Change {
        size_t from = 0, to = 0;
        std::string why;
        double fps = 0; // the frame rate measured then (0: none)
    };
    bool take_change(Change& out);

    // A session's statistics (a race's), from begin_stats() to now.
    void begin_stats(double now_s);
    std::string stats(double now_s) const;
    // The frames so far in the session (for tests).
    size_t stats_frames() const { return stats_frames_; }

private:
    void move_to(double now_s, size_t to, const char* why, double fps);
    void account(double now_s);
    bool blocked(double now_s, size_t step) const;

    std::vector<ThermalStep> ladder_{ThermalStep{}};
    Tuning tune_;
    size_t step_ = 0;
    Heat heat_ = Heat::Unknown;
    float headroom_ = std::nanf("");
    int status_ = -1;
    double headroom_at_s_ = -1e9;
    double last_down_s_ = -1e9, last_up_s_ = -1e9, last_trouble_s_ = -1e9;
    double cool_since_s_ = -1;
    float headroom_at_down_ = std::nanf(""); // the forecast at the last step down
    double up_wait_s_ = 60;
    bool probing_ = false; // the last change was a step up, not yet held for probe_s
    // The frame rate: a window of a race's frames.
    double win_start_s_ = -1, win_time_ms_ = 0;
    int win_frames_ = 0;
    int slow_windows_ = 0; // windows in a row under the lowest rate
    // A rate not kept: steps at or above it blocked until a time.
    std::vector<double> blocked_until_s_;
    double blocked_for_s_ = 120;
    bool changed_ = false;
    Change change_;
    // Statistics.
    double stats_start_s_ = -1, stats_at_s_ = -1;
    std::vector<std::pair<ThermalStep, double>> stats_steps_; // the seconds at each step
    size_t stats_frames_ = 0, stats_late_ = 0, stats_changes_ = 0;
    double stats_time_ms_ = 0;
    float stats_hr_min_ = 1e9f, stats_hr_max_ = -1e9f;
    int stats_status_max_ = -1;
};

const char* heat_word(ThermalGovernor::Heat h);
// "60 fps on 60 Hz, resolution up to 85%" for a step (the resolution: the 3D views' scale, as the dynamic resolution's log says it).
std::string describe(const ThermalStep& s);

} // namespace gt3r::render
