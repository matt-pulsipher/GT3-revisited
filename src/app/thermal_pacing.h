#pragma once

// GT3's frame rate setting, the thermal governor and the actual display. Android may take time to switch modes
// or stay at its current refresh. The game must be able to pace either one.

#include "base/config.h"
#include "platform/windowless.h"
#include "render/frame_rate.h"
#include "render/thermal_governor.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace gt3r {

inline bool thermal_control_setting(const IniDocument& config) {
    return to_lower(config.get("video", "thermal").value_or("auto")) != "off";
}

// Phones always show a window. As on the desktop, --visible lets a scripted race run as a player would see it.
// Screenshots and benchmarks keep their own timing even then. The Settings benchmark is a separate, visible game.
inline bool thermal_control_allowed(const std::vector<std::string>& args, const platform::Getenv& env, bool device_test) {
    return !device_test && !platform::scripted_run(args, {}) && !platform::windowless_run(args, env);
}

inline std::vector<render::ThermalStep> thermal_steps(std::vector<float> rates, float hz, render::FrameRateTarget target) {
    if (!(hz > 1)) hz = 60;
    std::erase_if(rates, [hz](float r) { return r > hz + 0.5f; });
    rates.push_back(hz); // the active mode can be absent from the list
    const float cap = float(render::frame_limit_hz(target, hz));
    const float top = cap > 0 ? std::min(hz, cap) : hz;
    auto steps = render::thermal_ladder(std::move(rates), top);
    // A fixed target can fall between whole-refresh divisors (60 on 144 Hz).
    if (steps.front().fps < top - 0.5f) steps.insert(steps.begin(), {top, hz});
    return steps;
}

// Film replays fill a fixed frame slot with several renders. Video export builds frames without pacing.
// Discard any partial sample and allow normal playback to settle when it resumes.
inline bool hold_thermal_control(render::ThermalGovernor& governor, double now, double frame_cap, bool unpaced) {
    if (frame_cap <= 0 && !unpaced) return false;
    governor.hold(now, governor.tuning().grace_s);
    return true;
}

struct ThermalPacing {
    std::optional<float> preferred_hz; // none: player's request, 0: system's choice, positive: a slower mode
    float limit;                       // 0 leaves the pacing to VSync
};

inline ThermalPacing thermal_pacing(const render::ThermalGovernor& governor, float top_hz, float hz, bool limit_60, bool vsync) {
    const auto& step = governor.current();
    // Never replace a pending 60 Hz request. With the fastest mode selected, let Android choose if a slower
    // step has no suitable lower mode (e.g. 90 -> 60 fps on a 120 Hz phone). Restore fastest only at the top.
    std::optional<float> preferred;
    if (!limit_60 && governor.step() > 0)
        preferred = step.display_hz < top_hz - 0.5f && step.display_hz <= hz + 0.5f ? step.display_hz : 0;
    const float rate = render::thermal_paced_rate(step.fps, hz);
    return {preferred, vsync && hz > 1 && std::abs(rate - hz) < 0.5f ? 0 : rate};
}

} // namespace gt3r
