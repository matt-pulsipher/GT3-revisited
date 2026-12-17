#pragma once

// Frame-time samples and summaries for deterministic benchmark runs. This is
// deliberately independent of SDL and the app so the statistics are testable.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gt3r::benchmark {

struct FrameTimingSample {
    double frame_ms = 0;
    double update_ms = 0;
    double render_ms = 0;
    double present_ms = 0;
    int sim_ticks = 0;
    // Monotonic app-frame timestamps; used only for measured wall-clock span.
    std::uint64_t frame_start_ns = 0, frame_end_ns = 0;
};

struct TimingStats {
    size_t samples = 0;
    double mean_ms = 0, min_ms = 0, max_ms = 0;
    double p50_ms = 0, p95_ms = 0, p99_ms = 0;
    // Mean of the slowest one percent of frames (at least one frame).
    double one_percent_low_ms = 0;
    size_t over_16_7ms = 0, over_33_3ms = 0;
};

struct FrameTimingSummary {
    size_t playback_frames = 0;  // samples after playback start, before warmup
    size_t warmup_frames = 0;    // of those, left out of the statistics
    size_t measured_frames = 0;
    size_t sim_ticks = 0;
    // First measured frame's start to the final measured frame's end. Inter-frame
    // pacing sleep is included here; the TimingStats distributions are in-frame work.
    double elapsed_wall_ms = 0;
    double mean_fps = 0;
    TimingStats frame, update, render, present;
};

// Percentiles are nearest-rank (ceil(p * n / 100) - 1 in the sorted samples).
FrameTimingSummary summarize_frame_times(const std::vector<FrameTimingSample>& samples, size_t warmup_frames);

} // namespace gt3r::benchmark
