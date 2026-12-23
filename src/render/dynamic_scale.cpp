#include "render/dynamic_scale.h"

#include "platform/render_scale.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gt3r::render {

void DynamicScale::reset(float max_scale, float refresh_hz, float start_scale, float min_scale) {
    *this = DynamicScale{};
    min_ = std::clamp(min_scale, platform::kMinRenderScale, kMin);
    max_ = std::clamp(max_scale, min_, platform::kMaxRenderScale);
    scale_ = start_scale > 0 ? std::clamp(start_scale, min_, max_) : max_;
    set_refresh(refresh_hz);
}

void DynamicScale::set_refresh(float refresh_hz, float cap_fps) {
    const double previous = target_ms_;
    if (refresh_hz > 1) refresh_ms_ = 1000.0 / refresh_hz;
    target_ms_ = std::ceil(1000.0 / 60.0 / refresh_ms_ - 0.05) * refresh_ms_;
    if (cap_fps > 1) target_ms_ = std::max(target_ms_, 1000.0 / cap_fps);
    if (target_ms_ != previous) { // Count only frames drawn at this pace.
        window_ms_ = present_ms_ = late_ms_ = 0;
        frames_ = missed_ = 0;
    }
}

float DynamicScale::frame(double frame_ms, double present_ms) {
    if (frame_ms <= 0) return scale_;
    if (frame_ms > 250) { // a load or a pause: the next ~5 s settle (first draws, pipelines warming)
        window_ms_ = present_ms_ = late_ms_ = 0, frames_ = missed_ = 0;
        settle_ = 5;
        quick_ = true, probed_ = false;
        if (std::exchange(trial_, false)) scale_ = before_trial_; // (not judged: put back)
        return scale_;
    }
    window_ms_ += frame_ms, present_ms_ += present_ms, ++frames_;
    // A late frame and the next together over two targets by most of a refresh: shown a refresh
    // late, a judder (on the Pixel's capped 120 Hz screen the wobble came to 33-39 ms, a real miss
    // to 42 ms or more).
    if (late_ms_ > 0 && late_ms_ + frame_ms > 2 * target_ms_ + 0.75 * refresh_ms_) ++missed_;
    late_ms_ = frame_ms > target_ms_ * 1.25 ? frame_ms : 0;
    if (window_ms_ < 1000) return scale_;
    const double avg = window_ms_ / frames_;
    bool gpu_bound = present_ms_ >= 0.25 * window_ms_;
    const int missed = missed_;
    window_ms_ = present_ms_ = 0, frames_ = missed_ = 0;
    const bool settling = settle_ > 0;
    if (settling) --settle_;
    if (settling && !quick_) return scale_;
    if (ceiling_windows_ > 0 && --ceiling_windows_ == 0) ceiling_ = kNoCeiling;
    if (cpu_windows_ > 0) --cpu_windows_;
    if (gpu_windows_ > 0) --gpu_windows_;
    if (std::exchange(trial_, false)) {
        // The trial step down: frames faster by at least a third of what the fewer pixels would
        // save had the GPU been all of the frame were the GPU's. Then the slow frames that follow
        // count as the GPU's for a while; else the step is undone, and not tried for a while.
        const double pixels = double(scale_) * scale_ / (double(before_trial_) * before_trial_);
        if (trial_avg_ - avg >= trial_avg_ * (1 - pixels) / 3) {
            gpu_windows_ = kTrialWindows;
            quick_ = false;
        } else {
            scale_ = before_trial_;
            cpu_windows_ = kTrialWindows;
            return scale_;
        }
    }
    gpu_bound = gpu_bound || gpu_windows_ > 0;
    const bool probed = std::exchange(probed_, false);
    if (probed && (missed > 1 || avg > target_ms_ * 1.05)) {
        // The step up was one too many: back down, and not again for a minute (two, then three
        // after more misses).
        good_windows_ = 0;
        probe_after_ = std::min(probe_after_ * 2, 30);
        ceiling_ = scale_, ceiling_windows_ = 6 * probe_after_;
        scale_ = before_probe_;
        settle_ = 1;
        quick_ = false;
        return scale_;
    }
    if (avg > target_ms_ * 1.1 || missed >= 3) {
        good_windows_ = 0;
        if (settling) return scale_; // slow seconds after a load are not judged
        // Frames that do not wait in present: the CPU's, where a smaller picture would not help,
        // or the GPU's with a driver that holds the CPU before present (an Adreno 650 under the
        // reflection cube's faces: 3% of the second in present, 35 fps at 100% and 60 at 50%).
        // A second at the size that would keep the target were the GPU all of the frame tells them
        // apart (a smaller step can stay within the same whole refreshes), once in kTrialWindows
        // seconds.
        if (!gpu_bound) {
            if (cpu_windows_ > 0 || scale_ <= min_ + 1e-4f) return scale_;
            trial_ = true, trial_avg_ = avg, before_trial_ = scale_;
            const float to = std::floor(scale_ * float(std::sqrt(target_ms_ / avg)) / kStep + 1e-3f) * kStep;
            scale_ = std::clamp(std::min(to, scale_ - 2 * kStep), min_, max_);
            return scale_;
        }
        // Fill time goes with the pixel count, the scale squared.
        float to = std::floor(scale_ * float(std::sqrt(target_ms_ / avg)) / kStep + 1e-3f) * kStep;
        const float before = scale_;
        scale_ = std::clamp(std::min(to, scale_ - kStep), min_, max_);
        if (scale_ != before) settle_ = 1, quick_ = false; // the next second shows the new size
        return scale_;
    }
    if (missed > 0) { // the odd miss: hold
        good_windows_ = 0;
        return scale_;
    }
    const float up = std::min(max_, scale_ + kStep);
    if (++good_windows_ >= (quick_ ? 1 : probe_after_) && up > scale_ + 1e-4f && up < ceiling_ - 1e-4f) {
        before_probe_ = scale_;
        scale_ = up;
        good_windows_ = 0;
        probed_ = true;
    }
    return scale_;
}

} // namespace gt3r::render
