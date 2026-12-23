#pragma once

// The thermal governor: a phone or tablet held to a frame rate it can keep once warm, instead of one that collapses when the
// system throttles. Measured on a OnePlus 10T (120 Hz): 120 fps for about 11 minutes, then the vendor held the game to 55 fps
// under a 90 limit (judder: frames of 2 and 3 refreshes in turn) at a forecast headroom of 0.80, status moderate.
//
// It walks a ladder of frame rates, the costliest first (thermal_ladder: 120, 90, 60, 45 on a 120/90/60 Hz phone), each on a
// display refresh that is a whole multiple of it. Two things move it:
//  - Android's forecast of its thermal headroom (Android 12+: 1.0 is where it throttles hard) and its thermal status (Android
//    11+: 0 none, 1 light, 2 moderate, 3 severe ...), read every couple of seconds; no temperatures, nothing per phone. Warm
//    (the forecast at or over `warm`; without a forecast, moderate): one step down, then `warm_hold_s` for the temperature to
//    answer before another, and none while the forecast falls since the last one. Warm alone never goes under the lowest
//    rate of 55 and over (60). Hot (the forecast at or over `hot`, or severe and over): two steps down at once. Cool (the
//    forecast under `cool`, the status light or none): one step back up after `up_wait_s` of it.
//  - the frame rate itself: a step whose rate a race's frames do not keep (under `keep_share` of it over `perf_window_s`)
//    gives way to the highest rate they keep (at once at a new step, after `upper_windows` such windows at one kept until
//    then: a passage of a few seconds is not its pace); the rates over it are not tried for `blocked_s` (doubled each time,
//    up to `blocked_max_s`).
// No see-saw: a step up followed within `probe_s` by warm or hot was one too many, and the wait before the next doubles (up
// to `up_wait_max_s`; back down after `calm_s` without trouble); a rate tried by a step up and not kept is not tried again
// for `failed_try_s` (a OnePlus Pad 4 that draws 121 at the most would try 144 every few minutes and fall back each time).
// The gap between cool and warm and the waits keep it from pumping: a step changes every 20 s at the most either way.
//
// Pure: the app reads the system (platform/thermal.h), feeds the race's frames, and applies the step (its frame limit, its
// display refresh). Times in seconds of a steady clock.

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace gt3r::render {

struct ThermalStep {
    float fps = 60;        // the frame rate to hold the frames to
    float display_hz = 0;  // the display refresh to ask for (0: none known)
    bool operator==(const ThermalStep&) const = default;
};

// The display refresh for frames at `fps` among `refresh_rates` (Hz; modes under 55 Hz left out): always a whole multiple of
// the rate (60 fps never on 144 Hz, where frames of 2 and 3 refreshes in turn judder), the slowest that gives each frame at
// least two refreshes (60 on 120 Hz rather than the 60 Hz mode: with vsync a frame a little late waits a 120th more, not a
// 60th), else one refresh a frame (120 on 120 Hz). 0: no mode is a multiple of it.
float display_for_rate(const std::vector<float>& refresh_rates, float fps);
// The ladder for a display offering `refresh_rates` (Hz, any order; empty: `top_fps` alone), the costliest first, each on
// display_for_rate's refresh: every mode of 55 Hz and over and every whole fraction of one of 55 and over (120 / 2 = 60);
// then under those, for each mode, the rate the dynamic resolution already aims at on it (the first whole number of its
// refreshes at or over 1/60 s: 45 on 90 Hz, 48 on 144 Hz; render/dynamic_scale.h), so a step under 60 is not taken for
// slowness by it. Nothing over `top_fps` (0: no cap): the rate the game would draw without the governor. Never empty.
std::vector<ThermalStep> thermal_ladder(std::vector<float> refresh_rates, float top_fps);

// The highest rate up to the step's that gives each frame a whole number of refreshes on the current display.
// Android can delay or decline a mode change. A 45 fps step on a display still at 120 Hz gives 40, for example.
float thermal_paced_rate(float fps, float refresh_hz);

// The thermal governor's thresholds and times (ThermalGovernor::Tuning).
struct ThermalTuning {
    float warm = 0.80f, hot = 0.95f, cool = 0.65f; // the forecast headroom's thresholds
    double warm_hold_s = 20, hot_hold_s = 4;       // after a step down, before the next
    double up_wait_s = 20, up_wait_max_s = 120;    // cool before a step up; its longest
    double probe_s = 90;                           // a step up followed by warm within this was one too many
    double calm_s = 300;                           // held without trouble: the wait halves
    double perf_window_s = 3;                      // a race's frames judged together
    float keep_share = 0.92f;                      // a rate kept: this share of it on average
    int upper_windows = 3;                         // a rate kept until then: given up after this many slow windows
    double grace_s = 3;                            // frames not judged this long after a load, a step change, hold()
    double blocked_s = 60, blocked_max_s = 300;    // a rate not kept: not tried for this long
    double failed_try_s = 1200;                    // a step up whose rate was not kept: that rate not tried for this long
};

class ThermalGovernor {
public:
    using Tuning = ThermalTuning;
    enum class Heat { Unknown, Cool, Mild, Warm, Hot };

    // Starts over on `ladder` (costliest first; not empty) at its first step.
    void reset(std::vector<ThermalStep> ladder, const Tuning& tuning = {});
    // A thermal reading at `now_s`: the forecast headroom (NaN: none) and the status (-1: unknown).
    void thermal(double now_s, float headroom, int status);
    // A frame of `frame_ms` that ended at `now_s`; `race`: a race's frame, judged for the frame rate (one over 250 ms is a
    // load: the next grace_s not judged).
    // When the display has not taken the requested mode, judge against the rate it can actually show.
    void frame(double now_s, double frame_ms, bool race, float refresh_hz = 0);
    // Frames not judged for the frame rate until `grace_s` after `now_s`.
    void hold(double now_s, double grace_s);

    size_t step() const { return step_; }
    const ThermalStep& current() const { return ladder_[step_]; }
    const std::vector<ThermalStep>& ladder() const { return ladder_; }
    const Tuning& tuning() const { return tune_; }
    Heat heat() const { return heat_; }
    float headroom() const { return headroom_; }
    int status() const { return status_; }

    // The last change, once: why ("warm", "hot", "cool", "slow"), the step before. False when none since.
    struct Change {
        size_t from = 0, to = 0;
        std::string why;
        double fps = 0; // the frame rate measured then (0: none)
    };
    bool take_change(Change& out);

private:
    void move_to(double now_s, size_t to, const char* why, double fps);
    bool blocked(double now_s, size_t step) const;
    float floor_rate() const; // the lowest rate of 55 and over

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
    double up_wait_s_ = 20;
    bool probing_ = false; // the last change was a step up, not yet held for probe_s
    double grace_until_s_ = -1;
    // The frame rate: a window of a race's frames.
    float win_rate_ = 0; // the pace these frames were meant to keep (0 starts a new window)
    double win_time_ms_ = 0;
    int win_frames_ = 0;
    int slow_windows_ = 0, kept_windows_ = 0;
    std::vector<double> blocked_until_s_; // a rate not kept: not tried until then
    std::vector<double> failed_until_s_;  // a rate tried by a step up and not kept: longer
    double blocked_for_s_ = 60;
    bool changed_ = false;
    Change change_;
};

const char* heat_word(ThermalGovernor::Heat h);
// "90 fps on 90 Hz" for a step.
std::string describe(const ThermalStep& s);

} // namespace gt3r::render
