#pragma once

// GT3's performance benchmark. Only the recommendation run owns any settings.

#include "base/config.h"
#include "render/device_test.h"
#include "render/video_settings.h"

namespace gt3r {

// GT3's settings, best first, and the order they come down in: anti-aliasing costs the GPU most for the least
// difference, then car detail (the game's own LODs: CPU and GPU), then no anti-aliasing, then dynamic resolution.
// Only give up the cars' reflection map if the measured frame still benefits after that.
// `ray_tracing`: the device runs the optional passes (Vulkan, Metal): the best mix has the default lighting and no ray
// tracing, and when it holds 60 frames a second, Full lighting with each ray tracing tier is tried, the highest first.
inline render::device_test::Plan gt3_plan(float scale, bool ray_tracing) {
    render::device_test::Plan p;
    p.best = {{"msaa", "4"}, {"car_detail", "full"}, {"car_reflections", "on"}};
    p.levers = {{"msaa", "2", false}, {"car_detail", "high", true}, {"msaa", "1", false},
                {"car_reflections", "off", true, true}};
    if (ray_tracing) {
        p.best.emplace_back("lighting_shading", "original");
        p.best.emplace_back("ray_tracing", "off");
        for (const char* tier : {"full", "standard", "shadows"})
            p.trials.push_back({std::string("ray tracing ") + tier, {{"lighting_shading", "full"}, {"ray_tracing", tier}}});
    }
    p.scale = scale;
    return p;
}

// In the tuner's private copy, even the scene load and shader warmup should be independent of the previous choices.
// Start on the platform defaults. The search supplies the first safe mix once the GPU and driver are known.
inline void prepare_recommendations(IniDocument& config, bool dynamic) {
    for (const auto& [key, value] : gt3_plan(1, true).best) config.remove("video", key);
    config.remove("video", "full_car_detail");
    config.remove("video", "render_scale");
    config.remove("video", "dynamic_start");
    config.set("video", "dynamic_resolution", dynamic ? "on" : "off");
}

// These values describe what the race actually drew. The measurement has no alternatives to try.
inline render::device_test::Plan current_plan(float scale, const render::VideoSettings& s, int rt_mode) {
    render::device_test::Plan p;
    p.run.mode = render::device_test::Mode::Current;
    p.scale = scale;
    p.best = {{"msaa", std::to_string(s.msaa)}, {"car_detail", s.car_detail}, {"car_reflections", s.car_reflections ? "on" : "off"},
              {"lighting_shading", s.lighting_shading},
              {"ray_tracing", rt_mode == 3 ? "full" : rt_mode == 2 ? "standard" : rt_mode == 1 ? "shadows" : "off"}};
    return p;
}

inline int device_override_count(const IniDocument& config, const render::device_test::Result& r) {
    if (!r.calibrated()) return 0;
    const bool old_detail = !config.get("video", "car_detail") && config.get("video", "full_car_detail");
    int n = render::device_test::hand_set_count(config, r) + (old_detail ? 1 : 0);
    if (render::device_test::set_by_hand(config, "render_scale")) ++n;
    if (to_lower(config.get("video", "dynamic_resolution").value_or("on")) == "off") ++n;
    return n;
}

inline void apply_recommendation(IniDocument& config, const render::device_test::Result& r) {
    if (!r.calibrated()) return;
    render::device_test::clear_hand_set(config, r);
    config.remove("video", "full_car_detail");
    config.remove("video", "render_scale");
    config.set("video", "dynamic_resolution", "on");
}

} // namespace gt3r
