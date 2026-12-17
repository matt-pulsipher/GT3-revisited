#pragma once

// The device test's own process (render/device_test.h): fed every frame of the held scene, it builds every variant the
// search may switch to, lets the GPU's clocks come up, then takes the search's samples one after another, changing the
// settings live between them (`apply`), and writes the result file as it goes and at the end. Its frames are shown as the
// game shows them, the CPU working on the next while the GPU draws the ones before (GpuContext::time_frames): a frame's
// CPU time is known as it ends, its GPU time a frame or two later.

#include "render/device_test.h"

#include "platform/device_test_process.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>

namespace gt3r::render::device_test {

class Runner {
public:
    // Applies a mix of values and a 3D scale to the scene, from the next frame on.
    using Apply = std::function<void(const Values& values, float scale)>;
    // The frame just drawn drew what the step tries (a trial: ray tracing traced, its trees built), for trial steps.
    using Drawn = std::function<bool()>;
    // `area_lines`: the 16:9 game area's height in the test's window (FileState::area_lines).
    Runner(Search search, std::string file, std::string device, std::string version, Values unsafe, int area_lines,
           Apply apply);

    // A frame (`serial`: GpuContext::frame_serial, rising by one a frame) and its CPU time: its work, less any wait for
    // the GPU or the display. True once the test is over and its result written.
    bool frame(uint64_t serial, double cpu_ms);
    // A frame's GPU time, once the GPU has finished it (GpuContext::gpu_frame_times).
    void gpu_time(uint64_t serial, double gpu_ms);
    void set_drawn(Drawn d) { drawn_ = std::move(d); }
    // A per-frame CPU cost the held scene leaves out (the race's simulation step at 60 a second).
    void set_extra_cpu_ms(double ms) { extra_cpu_ms_ = ms; }
    bool done() const { return phase_ == Phase::Done; }
    // The player stopped the test before its end: the file says it failed and names no values (none is unsafe).
    void stop();
    const Search& search() const { return search_; }

    // Frames of each variant while they are built, and how long the clocks get before the first sample.
    static constexpr int kWarmFrames = 3;
    static constexpr double kClockMs = 500;
    // A trial waits up to this long for the scene to draw it (its pipelines and ray tracing trees), else is not measured.
    static constexpr double kTrialWaitMs = 8000;
    // A sample: frames dropped after a change, then frames kept (fewer when it takes longer than kSampleMs).
    static constexpr int kDiscard = 4, kFrames = 30, kMinFrames = 12;
    static constexpr double kSampleMs = 600;
    // After the search, a longer run at the chosen settings for the result's frame times (its average and 99th
    // percentile): up to kFinalFrames, at least kFinalMinFrames, until kFinalMs.
    static constexpr int kFinalFrames = 120, kFinalMinFrames = 30;
    static constexpr double kFinalMs = 1500;

private:
    enum class Phase { Warm, Clock, Sample, Final, Done } phase_ = Phase::Warm;
    void start_step();
    void sample_frame(double cpu_ms, double gpu_ms); // a frame of the step's, both times known
    void finish();
    void write(FileState::Status status);

    Search search_;
    std::string file_, device_, version_;
    Values unsafe_;
    int area_lines_ = 0;
    Apply apply_;
    std::vector<std::pair<Values, float>> warm_; // the variants still to build
    int warm_left_ = 0;
    double extra_cpu_ms_ = 0;
    uint64_t clock_start_ns_ = 0, step_start_ns_ = 0;
    Drawn drawn_;
    uint64_t serial_ = 0;        // the last frame's
    uint64_t first_ = UINT64_MAX; // the step's first frame (a trial's: after the first it drew)
    bool waiting_ = false;        // a trial before the scene draws it
    int traced_ = 0, frames_ = 0; // a trial's frames that drew it, of its sampled ones
    std::deque<std::pair<uint64_t, double>> cpu_; // the step's frames' CPU times, waiting for their GPU times
    Sampler sampler_;
    Step step_;
    Values done_values_; // the last finished sample's mix
    int step_no_ = 0;
    Result result_; // the search's, with the final run's frame times
};

// The game's side: starts the copy that runs the test and follows it through its result file. A copy that ends
// without a result (a crash, a lost GPU) or names no new step for kStallMs (a hang: it is ended) had the values of
// the step it was on marked unsafe, and starts again from there, up to kMaxRestarts times.
class Launcher {
public:
    enum class State { Idle, Running, Done, Failed };
    // `args`: the copy's arguments (the disc and the game's own); --device-test <file> is added.
    void start(std::vector<std::string> args, std::string file);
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
    std::string path_;
    FileState file_;
    State state_ = State::Idle;
    unsigned long long changed_ms_ = 0, read_ms_ = 0;
    int step_ = -1, restarts_ = 0;
    std::string step_what_;
};

} // namespace gt3r::render::device_test
