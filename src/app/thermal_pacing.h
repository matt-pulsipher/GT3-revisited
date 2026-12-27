#pragma once

// GT3's frame rate setting, the thermal governor and the actual display. Android may take time to switch modes
// or stay at its current refresh. The game must be able to pace either one.

#include "base/config.h"
#include "platform/windowless.h"
#include "render/thermal_targets.h"

namespace gt3r {

inline bool thermal_control_setting(const IniDocument& config) {
    return to_lower(config.get("video", "thermal").value_or("auto")) != "off";
}

// Phones always show a window. As on the desktop, --visible lets a scripted race run as a player would see it.
// Screenshots and benchmarks keep their own timing even then. The Settings benchmark is a separate, visible game.
inline bool thermal_control_allowed(const std::vector<std::string>& args, const platform::Getenv& env, bool device_test) {
    return !device_test && !platform::scripted_run(args, {}) && !platform::windowless_run(args, env);
}

// Film replays fill a fixed frame slot with several renders. Video export builds frames without pacing.
// Discard any partial sample and allow normal playback to settle when it resumes.
inline bool hold_thermal_control(render::ThermalGovernor& governor, double now, double frame_cap, bool unpaced) {
    if (frame_cap <= 0 && !unpaced) return false;
    governor.hold(now, governor.tuning().grace_s);
    return true;
}

using render::thermal_steps;
using render::thermal_pacing;

} // namespace gt3r
