#include "render/video_settings.h"

#include "platform/aspect.h"
#include "platform/render_scale.h"
#include "render/device_test.h"
#include "render/gamma_pass.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gt3r::render {

int msaa_setting(const IniDocument& config, bool mobile) {
    return device_test::set_by_hand(config, "msaa") ? std::atoi(config.get("video", "msaa")->c_str()) : platform::default_msaa(mobile);
}

CarDetail car_detail_setting(const IniDocument& config, bool mobile) {
    if (const auto w = config.get("video", "car_detail")) {
        if (const auto d = parse_car_detail(*w)) return *d;
        if (!device_test::set_by_hand(config, "car_detail")) return default_car_detail(mobile); // ("auto": not the old key's)
    }
    if (const auto old = config.get("video", "full_car_detail")) return to_lower(*old) == "on" ? CarDetail::Full : CarDetail::Original;
    return default_car_detail(mobile);
}

CarReflections car_reflections_setting(const IniDocument& config) {
    return parse_car_reflections(config.get("video", "car_reflection_method").value_or("auto")).value_or(CarReflections::Automatic);
}

ScenerySort scenery_sort_setting(const IniDocument& config) {
    const std::string w = to_lower(config.get("video", "scenery_sort").value_or("auto"));
    return w == "on" ? ScenerySort::On : w == "off" ? ScenerySort::Off : ScenerySort::Automatic;
}

const char* scenery_sort_word(ScenerySort s) {
    return s == ScenerySort::On ? "on" : s == ScenerySort::Off ? "off" : "auto";
}

bool scenery_sort_on(ScenerySort s, bool mobile) { return s == ScenerySort::Automatic ? mobile : s == ScenerySort::On; }

FrameRateTarget frame_rate_target_setting(const IniDocument& config, bool mobile) {
    if (const auto value = config.get("video", "frame_rate_target")) {
        if (*value == "30") return FrameRateTarget::Fps30;
        if (*value == "60") return FrameRateTarget::Fps60;
        if (*value == "90") return FrameRateTarget::Fps90;
        if (*value == "120") return FrameRateTarget::Fps120;
        if (to_lower(*value) == "unlimited") return FrameRateTarget::Unlimited;
    } else if (const auto legacy = config.get("video", "limit_60fps")) {
        const auto flag = to_lower(trim(*legacy));
        return flag == "on" || flag == "1" || flag == "true" || flag == "yes" ? FrameRateTarget::Fps60 : FrameRateTarget::Unlimited;
    }
#if defined(SDL_PLATFORM_IOS)
    mobile = false; // (iPhones and iPads: off by default, as on a computer)
#endif
    return mobile ? FrameRateTarget::Fps60 : FrameRateTarget::Unlimited;
}

WeatherEffects weather_effects_setting(const IniDocument& config) {
    const std::string w = to_lower(config.get("video", "weather_effects").value_or("auto"));
    return w == "full" ? WeatherEffects::Full : w == "reduced" ? WeatherEffects::Reduced : w == "off" ? WeatherEffects::Off
                                                                                                         : WeatherEffects::Automatic;
}

const char* weather_effects_word(WeatherEffects w) {
    return w == WeatherEffects::Full ? "full" : w == WeatherEffects::Reduced ? "reduced" : w == WeatherEffects::Off ? "off" : "auto";
}

WeatherEffects weather_effects_level(WeatherEffects w, bool mobile) {
    if (w != WeatherEffects::Automatic) return w;
    return mobile ? WeatherEffects::Reduced : WeatherEffects::Full;
}

bool texture_compression_setting(const IniDocument& config) {
    return to_lower(config.get("video", "texture_compression").value_or("off")) == "on";
}

bool generate_mod_lods_setting(const IniDocument& config) {
    return to_lower(config.get("video", "generate_mod_lods").value_or("off")) == "on";
}

VideoSettings video_settings_snapshot(const IniDocument& config, bool mobile) {
    const auto raw = [&](const char* key, const char* fallback) { return config.get("video", key).value_or(fallback); };
    const auto low = [&](const char* key, const char* fallback) { return to_lower(raw(key, fallback)); };
    const auto number = [&](const char* key, int fallback) {
        const std::optional<std::string> v = config.get("video", key);
        return v ? std::atoi(v->c_str()) : fallback;
    };
    VideoSettings s;
    s.fullscreen = mobile || low("fullscreen", "off") == "on";
    s.vsync = raw("vsync", "1") != "0";
    s.frame_rate_target = frame_rate_target_setting(config, mobile);
    s.msaa = msaa_setting(config, mobile);
    s.anisotropy = number("anisotropy", 4);
    s.texture_compression = texture_compression_setting(config);
    if (const std::optional<float> scale = platform::parse_render_scale(raw("render_scale", "auto"))) {
        s.render_scale = *scale;
        s.render_scale_auto = false;
    }
    s.dynamic_resolution = low("dynamic_resolution", mobile ? "on" : "off") == "on";
    s.aspect = platform::aspect_value(platform::parse_aspect(low("aspect", "16:9")));
    s.gamma = parse_gamma(raw("gamma", ""));
    s.car_detail = car_detail_word(car_detail_setting(config, mobile));
    s.generate_mod_lods = generate_mod_lods_setting(config);
    s.showroom_wheels = low("showroom_wheels", mobile ? "off" : "on") == "on";
    s.sharp_menu_models = low("sharp_menu_models", "on") == "on";
    s.car_reflections = raw("car_reflections", "on") != "off";
    s.car_reflection_method = car_reflections_word(car_reflections_setting(config));
    s.scenery_sort = scenery_sort_word(scenery_sort_setting(config));
    s.car_shadows = raw("car_shadows", "on") != "off";
    s.heat_haze = low("heat_haze", "off") == "on";
    s.replay_vignette = low("replay_vignette", "on") != "off";
    s.replay_trail = low("replay_trail", "on") != "off";
    const std::string dof = low("depth_of_field", mobile ? "off" : "high");
    s.depth_of_field = dof == "off" || dof == "standard" ? dof : "high";
    s.super_sampled_ps2 = low("super_sampled_ps2", "off");
    s.original_res = raw("original_res", "off") == "on";
    s.original_filter = raw("original_filter", "nearest") != "bilinear" ? "nearest" : "bilinear";
    const std::string gpu = low("gpu", "auto");
    s.gpu = gpu == "off" ? "0" : gpu;
    s.gpu_debug = raw("gpu_debug", "0") == "1";
    const std::string lighting = low("lighting_shading", "original");
    s.lighting_shading = lighting == "hdr" || lighting == "full" ? lighting : "original";
    s.tire_spray = low("tire_spray", "original") == "volumetric" ? "volumetric" : "original";
    s.weather_effects = weather_effects_word(weather_effects_setting(config));
    return s;
}

std::string describe_video_settings(const VideoSettings& s) {
    const auto on = [](bool b) { return b ? "on" : "off"; };
    char scale_text[16] = "auto", gamma_text[16];
    if (!s.render_scale_auto) std::snprintf(scale_text, sizeof scale_text, "%.2f", double(s.render_scale));
    std::snprintf(gamma_text, sizeof gamma_text, "%.2f", double(s.gamma));
    char b[896];
    std::snprintf(b, sizeof b,
                  "fullscreen %s, vsync %s, frame_rate_target %s, msaa %d, anisotropy %d, texture_compression %s, render_scale %s, dynamic_resolution %s, "
                  "aspect %s, gamma %s, car_detail %s, generate_mod_lods %s, showroom_wheels %s, sharp_menu_models %s, car_reflections %s, car_reflection_method %s, scenery_sort %s, "
                  "car_shadows %s, heat_haze %s, replay_vignette %s, replay_trail %s, depth_of_field %s, super_sampled_ps2 %s, "
                  "original_res %s, original_filter %s, gpu %s, gpu_debug %s, lighting_shading %s, tire_spray %s, weather_effects %s",
                  on(s.fullscreen), on(s.vsync), frame_rate_word(s.frame_rate_target), s.msaa, s.anisotropy,
                  on(s.texture_compression), scale_text, on(s.dynamic_resolution),
                  s.aspect.c_str(), gamma_text, s.car_detail.c_str(), on(s.generate_mod_lods), on(s.showroom_wheels),
                  on(s.sharp_menu_models), on(s.car_reflections), s.car_reflection_method.c_str(), s.scenery_sort.c_str(), on(s.car_shadows), on(s.heat_haze), on(s.replay_vignette),
                  on(s.replay_trail), s.depth_of_field.c_str(), s.super_sampled_ps2.c_str(), on(s.original_res),
                  s.original_filter.c_str(), s.gpu.c_str(), on(s.gpu_debug), s.lighting_shading.c_str(), s.tire_spray.c_str(),
                  s.weather_effects.c_str());
    return b;
}

std::string describe_display(int pixel_w, int pixel_h, bool fullscreen, double hz, float render_scale, bool dynamic) {
    char rate[24] = "refresh rate unknown", view[48] = "3D none";
    if (hz > 0) std::snprintf(rate, sizeof rate, "%.0f Hz", hz);
    if (render_scale > 0)
        std::snprintf(view, sizeof view, "3D at %d%% of it%s", int(std::lround(render_scale * 100)), dynamic ? " (dynamic)" : "");
    char b[160];
    std::snprintf(b, sizeof b, "window %dx%d pixels%s, %s, %s", pixel_w, pixel_h, fullscreen ? " (full screen)" : "", rate, view);
    return b;
}

} // namespace gt3r::render
