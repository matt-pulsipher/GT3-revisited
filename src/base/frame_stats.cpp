#include "base/frame_stats.h"

#include <algorithm>
#include <cmath>

namespace gt3r::benchmark {
namespace {

TimingStats stage_stats(std::vector<double> v) {
    TimingStats s;
    s.samples = v.size();
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (double x : v) sum += x;
    s.mean_ms = sum / double(v.size());
    s.min_ms = v.front(), s.max_ms = v.back();
    auto pct = [&](double p) {
        const size_t i = std::clamp<size_t>(size_t(std::ceil(p * double(v.size()) / 100.0)), 1, v.size()) - 1;
        return v[i];
    };
    s.p50_ms = pct(50), s.p95_ms = pct(95), s.p99_ms = pct(99);
    const size_t nlow = std::max<size_t>(1, size_t(std::ceil(double(v.size()) / 100.0)));
    double low = 0;
    for (size_t i = v.size() - nlow; i < v.size(); ++i) low += v[i];
    s.one_percent_low_ms = low / double(nlow);
    for (double x : v) {
        if (x > 16.7) ++s.over_16_7ms;
        if (x > 33.3) ++s.over_33_3ms;
    }
    return s;
}

} // namespace

FrameTimingSummary summarize_frame_times(const std::vector<FrameTimingSample>& samples, size_t warmup_frames) {
    FrameTimingSummary out;
    out.playback_frames = samples.size();
    out.warmup_frames = std::min(warmup_frames, samples.size());
    const size_t n = samples.size() - out.warmup_frames;
    out.measured_frames = n;
    std::vector<double> frame, update, render, present;
    frame.reserve(n), update.reserve(n), render.reserve(n), present.reserve(n);
    for (size_t i = out.warmup_frames; i < samples.size(); ++i) {
        const FrameTimingSample& x = samples[i];
        frame.push_back(x.frame_ms), update.push_back(x.update_ms);
        render.push_back(x.render_ms), present.push_back(x.present_ms);
        out.sim_ticks += size_t(std::max(0, x.sim_ticks));
    }
    if (n > 0) {
        const FrameTimingSample& first = samples[out.warmup_frames];
        const FrameTimingSample& last = samples.back();
        if (first.frame_start_ns != 0 && last.frame_end_ns > first.frame_start_ns) {
            out.elapsed_wall_ms = double(last.frame_end_ns - first.frame_start_ns) / 1e6;
            out.mean_fps = double(n) * 1000.0 / out.elapsed_wall_ms;
        }
    }
    out.frame = stage_stats(std::move(frame));
    out.update = stage_stats(std::move(update));
    out.render = stage_stats(std::move(render));
    out.present = stage_stats(std::move(present));
    return out;
}

} // namespace gt3r::benchmark
