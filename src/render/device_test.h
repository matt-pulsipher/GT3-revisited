#pragma once

// The device test (docs/dev/RENDERING.md "Device test"): a short run on one heavy race scene, in a process of its own,
// that measures this device and picks what each Automatic graphics setting means on it. The engine owns the search, the
// timing of the samples and the result file; each game owns its scene and its list of settings (a Plan). The target is
// 60 frames a second, the only frame rate the games run at.
//
// The search (Search), with a frame's cost taken as the larger of its CPU and GPU times plus a fixed allowance for
// handing it to the display (each frame's time is taken before it is shown):
//   1. every setting at its best, at the top 3D scale: within the target, that is the answer;
//   2. the same at a lower scale (about half the pixels): how much of the GPU's time follows the pixels;
//   3. the levers, one at a time in the game's order (most expensive for the least visible difference first), each
//      measured once on top of the ones before, until the 3D scale the model predicts for the target reaches the
//      preferred scale. While the CPU alone misses the target, levers that cost CPU time are pulled first, then the
//      others;
//   4. the chosen mix at the predicted scale, measured again, and the scale lowered once or twice if it misses.
// When 60 frames a second is out of reach (the CPU alone misses it, or every lever at the lowest scale does), the result
// keeps the levers whose sample measured a saving (misses_60) and leaves the 3D scale to Automatic: it starts where
// Automatic starts on the device (auto_scale) and dynamic resolution may go down to the lowest scale (floor_scale). The
// scale dynamic resolution settles at for 60 frames a second (lands: the largest of its 5% steps where the GPU's time
// fits, else the lowest) is found with samples at the chosen mix: each guess from the GPU's time as a + b s^2 through the
// samples nearest the answer, inside the bracket of the largest scale that fits and the smallest that misses, until the
// bracket is one step wide (kMaxLands samples at most); it is reported with the frame rate there.
//
// Trials (ray tracing): when every setting at its best holds the target at the top scale, the plan's trials are measured
// there one after another on top of that mix, the most demanding first; the first whose frame still costs at most the
// target is kept and its values join the result. None holding, the result is the best mix alone. A device that misses the
// target at its best never tries them.

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {
class IniDocument;
}

namespace gt3r::render::device_test {

using Values = std::vector<std::pair<std::string, std::string>>; // [video] key = value, in the plan's order

// One step down of one setting: `key` set to `value`. `cpu`: it saves CPU time too (fewer or simpler draws), so it
// helps where the CPU is the limit; GPU-only levers (anti-aliasing) do not.
struct Lever {
    std::string key, value;
    bool cpu = false;
};

// A mix tried on top of the best one when that holds the target (ray tracing's tiers): `values` replace or join the best
// mix's.
struct Trial {
    std::string what; // for the log, the progress and the results: "ray tracing full"
    Values values;
};

struct Plan {
    Values best;                // every setting at its best, the game's order
    std::vector<Lever> levers;  // in the order they are pulled
    std::vector<Trial> trials;  // tried in this order (the most demanding first) when the best mix holds the target
    float top_scale = 1.0f;     // the 3D scale of a full-resolution picture (the dynamic ceiling)
    float floor_scale = 0.35f;  // the lowest 3D scale the test and dynamic resolution go to
    float preferred_scale = 0.7f; // levers are pulled until the predicted scale reaches this (or none is left)
    float auto_scale = 1.0f;      // where Automatic 3D resolution starts on the device without a result
    double target_ms = 13.0;      // 60 frames a second with room for a phone growing warm
    double allowance_ms = 0.5;    // handing a frame to the display, which the measured time leaves out
    double saving = 0.03;         // a lever helps when its sample is at least this share faster (CPU or GPU)
};

// One sample: the median CPU and GPU times of its frames (the CPU's including any per-frame cost the scene leaves out,
// such as a held race's simulation step).
struct Sample {
    double cpu_ms = 0, gpu_ms = 0;
};

// What to measure next.
struct Step {
    Values values;
    float scale = 1;
    std::string what; // for the log and the progress: "best at 100%", "msaa 2", "check at 85%"
    bool trial = false; // one of the plan's trials (the scene may need a moment before it draws it: Runner::Drawn)
};

// A run of frames' times (ms): the average and the 99th percentile of each, a frame's cost being max(CPU, GPU) plus
// the allowance (the CPU's work and the GPU's overlap in the game).
struct FrameStats {
    int frames = 0;
    double frame_avg = 0, frame_p99 = 0, cpu_avg = 0, cpu_p99 = 0, gpu_avg = 0, gpu_p99 = 0;
};

// A trial's sample at the top scale, and whether its frame held the target.
struct TrialResult {
    std::string what;
    Sample sample;
    bool held = false;
    bool drawn = true; // false: the scene never drew it (not measured; not held)
};

struct Result {
    Values values;          // each setting's chosen level (with a kept trial's values)
    float scale = 1;        // the 3D scale to start at
    float floor = 0.5f;     // dynamic resolution's lowest scale
    bool misses_60 = false; // 60 frames a second is out of reach on this device (read from older files' below_60 too)
    float lands = 1;        // where dynamic resolution settles for 60 frames a second (the final run's scale)
    bool gpu_bound = true;  // the GPU's time was the larger at the chosen mix
    double frame_ms = 0;    // the last measured frame cost (with the allowance)
    int samples = 0;
    FrameStats stats;       // a longer run at the chosen settings and scale, after the search
    Sample top;             // every setting at its best at the top scale
    float top_scale = 1;
    std::vector<TrialResult> trials; // the trials measured, in order (none when the best mix missed the target)
    int trial = -1;                  // the one kept (an index into trials), -1 none
};

// The search over a plan. Values in `unsafe` (key, value) are never used: a lever to one is skipped, and a setting
// whose best value is unsafe starts at its first safe lever.
class Search {
public:
    explicit Search(Plan plan, Values unsafe = {});
    static constexpr int kMaxLands = 5;
    // The next sample to take; nullopt when the search is over (then result()).
    std::optional<Step> next() const;
    void measured(const Sample& s);
    // The trial being measured could not be drawn (the scene never got ready for it): not held, the next one is next.
    void not_drawn();
    Result result() const;
    const Plan& plan() const { return plan_; }

    // A frame's cost from a sample: max(CPU, GPU) + the allowance.
    double cost(const Sample& s) const;

private:
    enum class Phase { Top, Trial, Low, Levers, Verify, Land, Done };
    struct Measured {
        std::vector<bool> applied; // levers in effect
        Sample low;                // at low_scale_
        int lever = -1;            // the lever this sample added (-1: the best mix)
    };
    Values values_for(const std::vector<bool>& applied) const;
    // The largest scale in [floor, top] at which `m` is predicted to cost at most `target`; negative when none.
    // `gpu_only`: the GPU's time alone (dynamic resolution's view: a smaller picture does not help the CPU).
    double predict_scale(const Measured& m, double target, bool gpu_only = false) const;
    void choose(); // after the levers: the mix and the scale to check
    // 60 frames a second is out of reach: the levers that measured a saving, the 3D scale left to Automatic.
    void settle_below_60();
    bool helped(size_t k) const; // measured_[k]'s lever saved time against measured_[k - 1]
    int next_lever(const Measured& m) const;
    // The levers so far reach the preferred scale.
    bool enough(const Measured& m) const;
    bool is_unsafe(const std::string& key, const std::string& value) const;

    Plan plan_;
    Values unsafe_;
    Phase phase_ = Phase::Top;
    float low_scale_ = 0.7f;
    Sample top_;
    double fixed_ = 0, per_pixel_ = 0; // GPU ms at 3D scale s of the best mix at low_scale_: fixed + per_pixel s^2
    std::vector<Measured> measured_;
    std::vector<bool> applied_, skipped_;
    std::vector<bool> chosen_;
    float chosen_scale_ = 1;
    double target_ = 13.0;
    bool misses_60_ = false;
    int verifies_ = 0, lands_ = 0;
    std::vector<std::pair<float, double>> land_points_; // (scale, GPU ms) of the chosen mix, while finding `lands`
    void next_land(); // the next scale to sample, or Done
    void next_trial(); // the next safe trial from trial_, or Done
    size_t trial_ = 0; // the trial being measured
    std::vector<TrialResult> trials_;
    Result result_;
    int samples_ = 0;
};

// Collects one sample's frames: the first `discard` after a change are dropped (new targets, a pipeline's first use),
// then `frames` are kept, or fewer when `max_ms` of wall time has passed with at least `min_frames`.
class Sampler {
public:
    void begin(int discard, int frames, int min_frames, double max_ms);
    // One frame's CPU time and the part spent waiting for the GPU; true when the sample is complete.
    bool frame(double cpu_ms, double gpu_ms);
    Sample sample() const;
    FrameStats stats(double allowance_ms) const;

private:
    int discard_ = 0, frames_ = 0, min_frames_ = 0;
    double max_ms_ = 0, elapsed_ = 0;
    std::vector<double> cpu_, gpu_;
};

// The result file (<user data>/device_test.ini): written by the test process as it goes (the step it is on, so a test
// that dies names the values it was trying) and at its end; read by the game.
struct FileState {
    enum class Status { None, Running, Done, Failed } status = Status::None;
    std::string device;      // the GPU and driver the result is for
    std::string version;     // the game's version that ran it
    int step = 0;            // the sample being taken (running) or taken (done)
    std::string step_what;   // its description
    Values step_values;      // the values it changed from the last sample that finished (running)
    Values unsafe;           // values that crashed or hung a test
    std::optional<Result> result;
    double seconds = 0;      // how long the test took (done)
    int area_lines = 0;      // the 16:9 game area's height in the test's window: the result's scale is of that
};
FileState read_file(const IniDocument& doc);
void write_file(IniDocument& doc, const FileState& s);

// The values a step changed from another one (a failed step's suspects).
Values changed_values(const Values& from, const Values& to);
// `base` with `over`'s values in place of its own (keys it lacks added at the end).
Values with_values(Values base, const Values& over);

// The levers of `key` to a value the device does not offer are left out of the plan (a GPU without 2x MSAA draws 4x for
// it: a sample of it measures nothing new).
void keep_offered(Plan& plan, const std::string& key, const std::vector<std::string>& offered);

// The test's result for `key` when it applies to this device (same device text), else nullopt.
std::optional<std::string> result_value(const FileState& s, const std::string& device, const std::string& key);
// The result's start and floor scales in a window of pw x ph pixels (the same lines of the game area as in the test's
// window); nullopt when there is no result for this device.
std::optional<std::pair<float, float>> result_scales(const FileState& s, const std::string& device, int pw, int ph);

// The measured part of a results page, as rows (a heading has no value): the target (60 fps) and the frame rate tested
// with the chosen settings at the 3D resolution of the final run, the frame times there (average and 99th percentile, the
// CPU's and the GPU's, which of them limits), every setting at its best at the top scale, and each trial's frame time
// there (`trials_heading` names them: "Ray tracing").
// The game adds its own rows for the settings chosen.
struct ResultRow {
    std::string label, value;
    bool heading = false;
};
std::vector<ResultRow> measured_rows(const FileState& s, const std::string& trials_heading = "Trials");

// The 3D picture's lines for a scale of a window `pixel_h` tall, and back: results are kept in lines of the 16:9 game
// area, so a window of another size gets the same detail.
int scale_to_lines(float scale, int pixel_w, int pixel_h);
float lines_to_scale(int lines, int pixel_w, int pixel_h);

} // namespace gt3r::render::device_test
