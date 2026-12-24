#pragma once

// The device test's own process (render/device_test.h): fed every frame of the race. The race runs all the time, never
// held: first its lead-in, while every variant the search may switch to is built and the GPU's clocks come up, then one
// section of it (kSectionSteps), where everything is measured. The search changes the settings live (`apply`) between
// short blocks of frames; at the section's end the race goes back to its start (`rewind`) and the search goes on. Then
// the final passes play the section at the chosen settings as the game runs them, until they agree (Passes). Frames are
// shown as the game shows them, the CPU working on the next while the GPU draws the ones before
// (GpuContext::time_frames): a frame's CPU time is known as it ends, its GPU time a frame or two later.

#include "render/device_test.h"

#include "platform/device_test_process.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace gt3r::render::device_test {

// What a frame ran of the race: its place after the frame (steps since the lead-in's start), the steps it took and their
// time, which is part of the frame's CPU time.
struct RaceTime {
    int place = 0, steps = 0;
    double ms = 0;
};

class Runner {
public:
    // The search freezes the scale across each comparison. The passes start there and can move it down to the usual
    // floor or, with low_floor, to platform::kMinRenderScale.
    using Apply = std::function<void(const Values& values, float scale, bool as_game, bool low_floor)>;
    // The frame just drawn drew what the step tries (a trial: ray tracing traced, its trees built), for trial steps.
    using Drawn = std::function<bool()>;
    Runner(Search search, std::string file, std::string device, std::string version, Values unsafe, Apply apply);

    // A frame (`serial`: GpuContext::frame_serial, rising by one a frame) and its CPU time: its work, less any wait for
    // the GPU or the display. True once the test is over and its result written.
    bool frame(uint64_t serial, double cpu_ms, const RaceTime& race);
    // A frame's GPU time, once the GPU has finished it (GpuContext::gpu_frame_times).
    void gpu_time(uint64_t serial, double gpu_ms);
    void set_drawn(Drawn d) { drawn_ = std::move(d); }
    // Puts the race back to the section's start (its place kLeadSteps), as it was there the first time.
    void set_rewind(std::function<void()> f) { rewind_ = std::move(f); }
    // The 3D scale a frame is drawn at, when dynamic resolution moves it in the final passes: they wait until it settles.
    void set_dynamic_scale(std::function<float()> f) { dynamic_ = std::move(f); }
    void set_clock(std::function<double()> ms) { clock_ = std::move(ms); } // (tests: milliseconds; SDL's otherwise)
    // The final passes have begun: the game runs its dynamic resolution.
    bool as_game() const { return phase_ == Phase::Settle || phase_ == Phase::Pass; }
    bool done() const { return phase_ == Phase::Done; }
    // The player stopped the test before its end: the file says so and names no values (none is unsafe).
    void stop();
    const Search& search() const { return search_; }
    const Result& result() const { return result_; }

    // The race's lead-in and the section measured, in its steps (60 a second): 2 s, then 5 s.
    static constexpr int kLeadSteps = 120, kSectionSteps = 300;
    // Frames of each variant while they are built, and how long the clocks get before the first block.
    static constexpr int kWarmFrames = 3;
    static constexpr double kClockMs = 300;
    // A trial waits up to this long for the scene to draw it (its pipelines and ray tracing trees), else is not measured.
    static constexpr double kTrialWaitMs = 8000;
    // A block compared with its neighbors, and one judged against the target: frames dropped after the change, frames
    // kept, and the time they cover at least and at most.
    static constexpr int kDiscard = 1, kFrames = 5;
    static constexpr double kMinMs = 80, kMaxMs = 600;
    static constexpr int kLongDiscard = 4, kLongFrames = 20;
    static constexpr double kLongMinMs = 400, kLongMaxMs = 800;
    // Wait until the scale stays put for longer than a one-second probe, up to kSettleMostMs.
    static constexpr double kSettledMs = 2200, kSettleMostMs = 10000;
    // Without vsync a frame a little over 1/60 s is only that much late, where the display would show it a refresh late:
    // dynamic resolution is given frames this much longer, so it settles where it does with vsync.
    static constexpr double kNoVsyncShare = 1.1;

private:
    enum class Phase { Warm, Clock, Sample, Settle, Pass, Done } phase_ = Phase::Warm;
    struct Frame {
        uint64_t serial = 0;
        double cpu_ms = 0, pass_cpu_ms = 0; // with one race step; with the steps it took, at least one
        double elapsed_ms = 0;
        float scale = 1;
        int place = 0;
    };
    double now_ms() const;
    void start_step();
    void start_block();
    void switch_ahead();
    void start_final();
    void start_pass();
    void back_to_start();
    void frame_done(const Frame& f, double gpu_ms); // a frame of the block's, both times known
    void end_pass();
    void finish();
    void write(FileState::Status status);

    Search search_;
    std::string file_, device_, version_;
    Values unsafe_;
    Apply apply_;
    float scale_; // the search's scale, or the scale reached before a last-resort comparison
    Drawn drawn_;
    std::function<void()> rewind_;
    std::function<float()> dynamic_;
    std::function<double()> clock_;
    std::vector<Values> warm_; // the variants still to build
    int warm_left_ = 0;
    double clock_start_ = 0, step_start_ = 0, last_frame_ = -1;
    double race_ms_ = 0; // the race's steps so far: their time and number
    long long race_steps_ = 0;
    // The block's frames handed to the GPU so far: with enough of them the next block starts at once (Search::ahead), its
    // settings applied while the GPU finishes the last ones.
    int sent_ = 0;
    double sent_ms_ = 0;
    std::optional<Step> ahead_;
    uint64_t ahead_first_ = 0;    // its first frame
    uint64_t serial_ = 0;         // the last frame's
    uint64_t first_ = UINT64_MAX; // the block's first frame (a trial's: after the first it drew)
    bool waiting_ = false;        // a trial before the scene draws it
    int traced_ = 0, frames_ = 0; // a trial's frames that drew it, of its measured ones
    std::deque<Frame> pending_;   // the block's frames waiting for their GPU times
    Sampler sampler_;
    Step step_;
    Values done_values_; // the last finished block's mix
    int step_no_ = 0, search_passes_ = 1;
    double search_start_ = 0, search_ms_ = 0;
    // The final passes.
    Passes passes_;
    float settle_scale_ = 0;
    double settle_start_ = 0, settled_since_ = 0, scale_sum_ = 0;
    int scale_frames_ = 0;
    std::vector<std::pair<double, int>> halves_; // a pass's frame times by half second: the sum and the frames
    Result result_; // the search's, with the final passes' frame times
    std::optional<Result> before_last_resort_; // keep the better picture unless the whole section confirms a saving
};

// The game's side: starts the copy that runs the test and follows it through its result file. A copy that ends
// without a result (a crash, a lost GPU) or names no new step for kStallMs (a hang: it is ended) had the values of
// the step it was on marked unsafe, and starts again from there, up to kMaxRestarts times.
class Launcher {
public:
    enum class State { Idle, Running, Done, Failed, Stopped }; // Stopped: by the player, in the copy
    // `args`: the copy's arguments (the disc and the game's own); --device-test <file> is added.
    void start(std::vector<std::string> args, std::string file, Mode mode = Mode::Recommend);
    State poll(); // each frame
    State state() const { return state_; }
    const FileState& file_state() const { return file_; } // as last read
    int restarts() const { return restarts_; }
    void stop();

    static constexpr unsigned kStallMs = 20000;
    static constexpr int kMaxRestarts = 2;

private:
    bool launch();
    platform::DeviceTestProcess process_;
    std::vector<std::string> args_;
    std::string path_, result_path_; // in-progress file and the last completed result
    FileState file_;
    State state_ = State::Idle;
    Mode mode_ = Mode::Recommend;
    unsigned long long changed_ms_ = 0, read_ms_ = 0;
    int step_ = -1, restarts_ = 0;
    std::string step_what_;
};

} // namespace gt3r::render::device_test
