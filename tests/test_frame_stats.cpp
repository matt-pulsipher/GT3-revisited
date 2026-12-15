#include "base/frame_stats.h"
#include "test_framework.h"

#include <cmath>

using gt3r::benchmark::FrameTimingSample;
using gt3r::benchmark::FrameTimingSummary;
using gt3r::benchmark::summarize_frame_times;

TEST(frame_stats_empty_and_one) {
    FrameTimingSummary e = summarize_frame_times({}, 3);
    CHECK(e.measured_frames == 0 && e.frame.samples == 0);
    FrameTimingSummary one = summarize_frame_times({{10, 2, 3, 4, 1}}, 0);
    CHECK(one.measured_frames == 1 && one.frame.mean_ms == 10 && one.frame.p99_ms == 10);
    CHECK(one.frame.one_percent_low_ms == 10 && one.sim_ticks == 1);
}

TEST(frame_stats_wall_span_and_fps) {
    std::vector<FrameTimingSample> v;
    v.push_back({10, 1, 1, 1, 1, 0, 10'000'000});       // warmup
    v.push_back({10, 1, 1, 1, 1, 20'000'000, 30'000'000});
    v.push_back({10, 1, 1, 1, 1, 40'000'000, 50'000'000});
    const FrameTimingSummary s = summarize_frame_times(v, 1);
    CHECK(s.measured_frames == 2);
    CHECK(s.elapsed_wall_ms == 30.0);
    CHECK(std::fabs(s.mean_fps - 2000.0 / 30.0) < 1e-9);
}

TEST(frame_stats_warmup_percentiles_lows_budgets) {
    std::vector<FrameTimingSample> v;
    v.push_back({100, 90, 80, 70, 1}); // warmup
    for (int i = 1; i <= 100; ++i) v.push_back({double(i), double(i) / 2, double(i) / 3, double(i) / 4, 1});
    FrameTimingSummary s = summarize_frame_times(v, 1);
    CHECK(s.playback_frames == 101 && s.warmup_frames == 1 && s.measured_frames == 100);
    CHECK(std::fabs(s.frame.mean_ms - 50.5) < 1e-9);
    CHECK(s.frame.p50_ms == 50 && s.frame.p95_ms == 95 && s.frame.p99_ms == 99);
    CHECK(s.frame.one_percent_low_ms == 100);
    CHECK(s.frame.min_ms == 1 && s.frame.max_ms == 100);
    CHECK(s.sim_ticks == 100);
    CHECK(s.frame.over_16_7ms == 84); // 17..100
    CHECK(s.frame.over_33_3ms == 67); // 34..100
    CHECK(s.update.samples == 100 && s.render.samples == 100 && s.present.samples == 100);
}
