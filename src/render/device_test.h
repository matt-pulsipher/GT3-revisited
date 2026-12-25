#pragma once

// The device test (docs/dev/RENDERING.md "Device test"): a short run on one section of a heavy race, in a process of its
// own, that measures this device and picks what each Automatic graphics setting means on it. The engine owns the search,
// the timing and the result file; each game owns its scene and its list of settings (a Plan). The target is 60 frames a
// second, the only frame rate the games run at.
//
// The search (Search) measures each comparison at one 3D resolution. A frame's cost is the larger
// of its CPU and GPU times plus a fixed allowance for handing it to the display.
//   1. Every setting at its best. Within the target: the trials (ray tracing), the most demanding first, each measured
//      against the target; the first that holds is kept.
//   2. Over it: the levers, one at a time in the game's order (most expensive for the least visible difference first).
//      While the CPU misses the target, those that save CPU time come first. The race moves, so a lever is judged by
//      alternating short blocks of the mix so far and of the mix with the lever: each block with it is compared with the
//      blocks around it, so what changes along the course cancels out. A clear difference is decided after one
//      comparison, a close one takes more (judge). A lever that helps joins the mix; the search ends once the mix holds
//      the target or no lever is left.
// Then the same section plays until two passes agree (Passes). Recommendations let dynamic resolution settle, down to
// the lowest scale once the ordinary levers are exhausted. Only a miss there opens the last-resort levers, measured at
// the settled resolution. A current-settings run goes straight to the passes and never changes its mix.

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

enum class Mode { Recommend, Current };
struct RunSettings {
    Mode mode = Mode::Recommend;
    int width = 0, height = 0; // window pixels, zero for results from before the benchmark calibrated Automatic
    bool dynamic = false;
};

// One step down of one setting: `key` set to `value`. `cpu`: it saves CPU time too (fewer or simpler draws), so it
// helps where the CPU is the limit; GPU-only levers (anti-aliasing) do not.
struct Lever {
    std::string key, value;
    bool cpu = false;
    bool last_resort = false; // only after dynamic resolution, and only for a measured saving in frame time
};

// A mix tried on top of the best one when that holds the target (ray tracing's tiers): `values` replace or join the best
// mix's.
struct Trial {
    std::string what; // for the log, the progress and the results: "ray tracing full"
    Values values;
};

struct Plan {
    Values best;               // every setting at its best, the game's order
    std::vector<Lever> levers; // in the order they are pulled
    std::vector<Trial> trials; // tried in this order (the most demanding first) when the best mix holds the target
    float scale = 1.0f;        // the starting 3D scale, held fixed during the initial comparisons
    double target_ms = 13.0;   // 60 frames a second with room for a phone growing warm
    double allowance_ms = 0.5; // handing a frame to the display, which the measured time leaves out
    double saving = 0.03;      // a lever helps when it makes the CPU's or the GPU's time at least this share shorter
    RunSettings run;
    // The longest frame of 60 frames a second, for the final passes (a target set for checks moves it along).
    double frame_ms() const { return 1000.0 / 60.0 * target_ms / 13.0; }
};

// One block's CPU and GPU times (Sampler::sample), the CPU's with one race step a frame, as at 60 frames a second.
struct Sample {
    double cpu_ms = 0, gpu_ms = 0;
};

// What to measure next.
struct Step {
    Values values;
    std::string what;   // for the log and the progress: "best", "msaa 2", "the mix without it"
    bool trial = false; // one of the plan's trials (the scene may need a moment before it draws it: Runner::Drawn)
    bool absolute = false; // judged against the target, not against its neighbors: a longer block
};

// A run of frames' times (ms): the average and the 99th percentile of each, a frame's cost being max(CPU, GPU) plus
// the allowance (the CPU's work and the GPU's overlap in the game).
struct FrameStats {
    int frames = 0;
    double frame_avg = 0, frame_p99 = 0, cpu_avg = 0, cpu_p99 = 0, gpu_avg = 0, gpu_p99 = 0;
    double late = 0; // the share of frames over a tenth more than 60 frames a second's time
};

// A trial's sample, and whether its frame held the target.
struct TrialResult {
    std::string what;
    Sample sample;
    bool held = false;
    bool drawn = true; // false: the scene never drew it (not measured; not held)
};

struct Result {
    Values values;          // each setting's chosen level (with a kept trial's values)
    RunSettings run;
    bool misses_60 = false; // the final passes missed 60 frames a second
    bool low_floor = false; // the normal settings were exhausted, so dynamic resolution may go down to platform::kMinRenderScale
    float ran_scale = 1;    // the 3D scale the final passes ran at (dynamic resolution's, on average)
    bool gpu_bound = true;  // the GPU's time was the larger in the final passes
    double frame_ms = 0;    // the final passes' average frame
    int samples = 0;        // the search's blocks
    int passes = 0;         // the final passes
    bool varied = false;    // they never agreed: the frame rate kept varying
    FrameStats stats;       // the final passes' frame times
    Sample top;             // every setting at its best
    float top_scale = 1;    // ... at this 3D scale
    std::vector<TrialResult> trials; // the trials measured, in order (none when the best mix missed the target)
    int trial = -1;                  // the one kept (an index into trials), -1 none

    // Only a recommendation measured with dynamic resolution at a known size can set Automatic's starting size.
    bool calibrated() const {
        return run.mode == Mode::Recommend && run.dynamic && run.width > 0 && run.height > 0 && stats.frames > 0 &&
               ran_scale > 0 && ran_scale <= 1;
    }
};

// A lever's comparisons so far: for each, its share of the CPU's and the GPU's time saved against the blocks around it.
enum class Verdict { Helps, Not, Close };
inline constexpr int kMaxPairs = 12;
// Helps or not once the savings' mean (without the highest and lowest fifth) is clear of `cutoff` by a margin that narrows
// with every comparison: 6% of the time over the square root of their number, twice what one comparison differs from the
// next on a Galaxy A15 (3%). Close while neither; after kMaxPairs, the side of the cutoff it is on. `cpu`: the lever saves
// CPU time too, and either saving is enough.
Verdict judge(const std::vector<Sample>& savings, bool cpu, double cutoff);

// The search over a plan. Values in `unsafe` (key, value) are never used: a lever to one is skipped, and a setting
// whose best value is unsafe starts at its first safe lever.
class Search {
public:
    explicit Search(Plan plan, Values unsafe = {});
    // The next block to measure; nullopt when the search is over (then result()).
    std::optional<Step> next() const;
    // The block after it while a lever is judged, as long as its blocks do not settle it: the other mix of the two.
    std::optional<Step> ahead() const;
    void measured(const Sample& s);
    // The race went back to its section's start: the next block has no neighbor before it.
    void interrupted();
    // The trial being measured could not be drawn (the scene never got ready for it): not held, the next one is next.
    void not_drawn();
    // The final passes missed 60 frames a second at the choice: the next lower ray tracing tier, else the next lever, else
    // dynamic resolution's lowest floor is next. False when nothing is left to lower.
    bool final_missed();
    Result result() const;
    const Plan& plan() const { return plan_; }

    // A frame's cost from a sample: max(CPU, GPU) + the allowance.
    double cost(const Sample& s) const;

private:
    enum class Phase { Top, Trial, Levers, Done };
    Step lever_step(bool with) const;
    Values values_for(const std::vector<bool>& applied) const;
    bool next_lever(); // picks lever_, the next to try; false when none is left
    void next_trial(); // the next safe trial from trial_, or Done
    void levers();     // on to the next lever, or Done with the target missed
    bool is_unsafe(const std::string& key, const std::string& value) const;

    Plan plan_;
    Values unsafe_;
    Phase phase_ = Phase::Top;
    Sample top_, mix_;                 // the best mix's; the mix's so far (its latest block)
    std::vector<bool> applied_, tried_; // the levers in the mix; those judged or passed over
    size_t lever_ = 0;
    std::optional<Sample> before_, with_; // the block of the mix before; the one with the lever, waiting for the mix's after it
    std::vector<Sample> savings_;
    bool low_floor_ = false;
    size_t trial_ = 0; // the trial being measured
    int kept_ = -1;    // the trial kept
    Values trial_values_;
    std::vector<TrialResult> trials_;
    int samples_ = 0;
};

// Collects one block's frames: the first `discard` after a change are dropped (new targets, a pipeline's first use), then
// frames are kept until there are `frames` of them over `min_ms`, or kFewest once `max_ms` has passed.
class Sampler {
public:
    static constexpr int kFewest = 3;
    void begin(int discard, int frames, double min_ms, double max_ms);
    // Whether `n` frames kept over `elapsed` ms make a block.
    bool enough(int n, double elapsed) const { return (n >= frames_ && elapsed >= min_ms_) || (n >= kFewest && elapsed >= max_ms_); }
    int discards() const { return discards_; }
    // One frame's CPU and GPU times and the time since the frame before; true when the block is complete.
    bool frame(double cpu_ms, double gpu_ms, double elapsed_ms);
    // The mean of the frames' middle three fifths (a hitch counts nothing, the rest all count).
    Sample sample() const;
    FrameStats stats(double allowance_ms, double frame_ms = 1000.0 / 60.0) const;

private:
    int discard_ = 0, discards_ = 0, frames_ = 0;
    double min_ms_ = 0, max_ms_ = 0, elapsed_ = 0;
    std::vector<double> cpu_, gpu_;
};

// The final passes: the section played at the chosen settings until two in a row agree on the average frame time (within
// kAvgShare, or kAvgMs) and on the 99th percentile (within kP99Share, or kP99Ms), at most kMost times.
class Passes {
public:
    static constexpr double kAvgShare = 0.04, kP99Share = 0.10; // (a Galaxy A15's passes differ by 1 to 3%, 5%)
    static constexpr double kAvgMs = 0.2, kP99Ms = 1.0; // (a fast device's few milliseconds)
    static constexpr int kMost = 6;
    enum class State { More, Stable, Varied };
    State add(const FrameStats& s, float scale);
    int count() const { return int(passes_.size()); }
    // The last two passes together; the last alone when it was the slower by more than 1% (a device getting warm).
    std::pair<FrameStats, float> result() const;
    // The frames hold 60 a second: on average, and all but a tenth of them.
    static bool holds(const FrameStats& s, double frame_ms);

private:
    std::vector<std::pair<FrameStats, float>> passes_;
};

// The copy writes its progress (including values being tried in case it fails) and its result to a pending file.
// The game publishes a complete run as device_test.ini or device_test_current.ini.
struct FileState {
    enum class Status { None, Running, Done, Failed, Stopped } status = Status::None;
    // (Stopped: the player ended the test before its result)
    std::string device;      // the GPU and driver the result is for
    std::string version;     // the game's version that ran it
    int step = 0;            // the sample being taken (running) or taken (done)
    std::string step_what;   // its description
    Values step_values;      // the values it changed from the last sample that finished (running)
    Values unsafe;           // values that crashed or hung a test
    std::optional<Result> result;
    double seconds = 0;      // how long the test took (done)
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
// Whether the player chose [video] `key` by hand ("auto" is no choice): it then wins over the test's result.
bool set_by_hand(const IniDocument& config, const std::string& key);
// How many of the result's settings the player chose by hand, and taking those choices out of [video], so the result's
// values count. The game handles 3D resolution separately.
int hand_set_count(const IniDocument& config, const Result& r);
void clear_hand_set(IniDocument& config, const Result& r);
// Whether dynamic resolution may go down to platform::kMinRenderScale on this device: its test missed 60 frames a second
// with every setting lowered.
bool result_low_floor(const FileState& s, const std::string& device);

// Automatic 3D resolution on this GPU. Use the pixel budget of the recommendation's final passes when available.
float automatic_scale(const Result* recommendation, int width, int height, bool mobile);

// The measured part of a results page, as rows (a heading has no value): the target (60 fps), the frame rate of the final
// passes and the 3D resolution they ran at, whether 60 was missed with every setting lowered and whether the frame rate
// kept varying, the frame times (average and 99th percentile, the CPU's and the GPU's, which of them limits), every
// setting at its best, and each trial's frame time (`trials_heading` names them: "Ray tracing").
// The game adds its own rows for the settings chosen.
struct ResultRow {
    std::string label, value;
    bool heading = false;
};
// "51 fps at 35% 3D resolution": the final passes.
std::string tested_rate(const Result& r);
std::vector<ResultRow> measured_rows(const FileState& s, const std::string& trials_heading = "Trials");

} // namespace gt3r::render::device_test
