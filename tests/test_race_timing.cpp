#include "test_framework.h"

#include "render/race_timing.h"
#include "base/log_file.h"
#include "platform/thermal.h"

using namespace gt3r;
using render::RaceTiming;

TEST(race_timing_bounds_fences_even_if_a_window_runs_long) {
    RaceTiming t;
    int count = 0;
    for (u64 i = 0; i < 600; ++i) {
        const bool sampled = t.sample(i * 10'000'000);
        CHECK(sampled == (i < 300 && i % 100 < 4));
        count += sampled;
    }
    CHECK(count == 12);
    t.reset(600);
    CHECK(t.sample(6'000'000'000));
}

TEST(race_timing_excludes_old_fences_and_the_first_after_each_gap) {
    RaceTiming t;
    CHECK(t.summary().empty());
    t.present(10);
    t.present(14);
    t.fence(3, 99);
    t.fence(4, 12);
    t.fence(5, 16);
    t.fence(10, 500);
    t.fence(11, 20);
    CHECK(t.summary() == "; present 12.0 ms, GPU fence 16.0 ms (3)");
    t.reset(15);
    t.present(5);
    t.fence(14, 85);
    t.fence(15, 85);
    t.fence(16, 85);
    CHECK(t.summary() == "; present 5.0 ms");
}

TEST(race_timing_log_budget) {
    RaceTiming t;
    t.present(100);
    for (int i = 1; i <= 10; ++i) t.fence(i, 100);
    const auto extra = t.summary() + ", thermal moderate headroom 0.85, CPU7 2500 MHz, GPU 900 MHz";
    CHECK(extra.size() * 1200 < LogLimiter::kSoftLimit / 16);
}

TEST(race_timing_summary_without_gpu_or_thermal_service) {
    render::RaceDiagnostics diag;
    platform::ThermalMonitor monitor;
    diag.present(nullptr, 12);
    CHECK(diag.finish(nullptr, monitor, nullptr) == "; present 12.0 ms, thermal unknown");
    CHECK(diag.finish(nullptr, monitor, nullptr).empty());
    // A standalone log line rolls the same window only after three seconds.
    for (int i = 0; i < 150; ++i) diag.frame(nullptr, 20, 12, 8, monitor, nullptr);
    CHECK(diag.finish(nullptr, monitor, nullptr).empty());
    diag.frame(nullptr, 20, 12, 8, monitor, nullptr);
    CHECK(diag.finish(nullptr, monitor, nullptr) == "; present 8.0 ms, thermal unknown");
}
