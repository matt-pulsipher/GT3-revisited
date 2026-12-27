#pragma once

#include "render/frame_rate.h"
#include "render/thermal_governor.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gt3r::render {

// Android can start games at 60 Hz even on faster displays. Use the same request
// with thermal control off, at startup, and after cooling back to the top step.
inline float preferred_refresh_hz(const std::vector<float>& rates, FrameRateTarget target) {
    if (target == FrameRateTarget::Unlimited)
        return rates.empty() ? 0 : *std::max_element(rates.begin(), rates.end());
    const float wanted = std::max(60.0f, high_refresh_hz(target));
    for (float hz : rates)
        if (std::abs(hz - wanted) < 0.5f) return hz;
    return 0;
}

// A slow scene on a cool device is not evidence of heat. Use frame times only
// to refine a thermal step while Android is reporting pressure.
inline bool judge_thermal_frames(const ThermalGovernor& governor) {
    using enum ThermalGovernor::Heat;
    return governor.heat() == Warm || governor.heat() == Hot;
}

// Start at the selected rate or, for Unlimited, the fastest advertised mode.
inline std::vector<ThermalStep> thermal_steps(std::vector<float> rates, float top_hz, FrameRateTarget target) {
    if (const float high = high_refresh_hz(target); high > 0) top_hz = high;
    else if (target != FrameRateTarget::Unlimited) return {{float(frame_limit_hz(target, top_hz)), top_hz}};

    if (!(top_hz > 1)) top_hz = 60;
    std::erase_if(rates, [top_hz](float hz) { return hz > top_hz + 0.5f; });
    rates.push_back(top_hz); // Android can omit the active mode.
    auto steps = thermal_ladder(rates, top_hz);
    // A 90 Hz mode contributes a 45 fps step, which would become 30 on a 60 Hz display.
    // End at 60 even when no mode is an exact multiple of it.
    std::erase_if(steps, [](const ThermalStep& s) { return s.fps <= 60.5f; });
    const float floor = float(frame_limit_hz(FrameRateTarget::Fps60, top_hz));
    steps.push_back({floor, display_for_rate(rates, floor)});
    return steps;
}

struct ThermalPacing {
    float preferred_hz; // 0 leaves the refresh rate to Android
    float limit;        // 0 leaves pacing to the player's target and VSync
};

inline ThermalPacing thermal_pacing(const ThermalGovernor& governor, float top_hz, float hz, bool vsync) {
    // With VSync off, cap at what the panel can show, even before any heat.
    // Use the advertised maximum, never a transient 60 Hz startup mode.
    if (governor.step() == 0) {
        const bool paced = vsync && hz > 1 && std::abs(top_hz - hz) < 0.5f;
        return {top_hz, paced ? 0 : top_hz};
    }
    const auto& step = governor.current();
    const bool lower = step.display_hz < top_hz - 0.5f && step.display_hz <= hz + 0.5f;
    // A delayed or refused mode change can round even a 60 fps step down to 45 on 90 Hz.
    const float floor = float(frame_limit_hz(FrameRateTarget::Fps60, hz));
    const float fps = std::max(floor, thermal_paced_rate(step.fps, hz));
    // A display preference does not limit how fast the game can draw with Lowest input delay.
    const bool paced = vsync && hz > 1 && std::abs(fps - hz) < 0.5f;
    return {lower ? step.display_hz : 0, paced ? 0 : fps};
}

} // namespace gt3r::render
