#include "render/video_settings.h"

#include "platform/aspect.h"
#include "platform/render_scale.h"
#include "render/gamma_pass.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gt3r::render {

CarDetail car_detail_setting(const IniDocument& config, bool mobile) {
    if (const auto w = config.get("video", "car_detail"))
        if (const auto d = parse_car_detail(*w)) return *d;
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

bool texture_compression_setting(const IniDocument& config) {
    return to_lower(config.get("video", "texture_compression").value_or("off")) == "on";
}

bool generate_mod_lods_setting(const IniDocument& config) {
    return to_lower(config.get("video", "generate_mod_lods").value_or("off")) == "on";
}

std::string describe_video_settings(const IniDocument& config, bool mobile) {
    const auto raw = [&](const char* key, const char* fallback) { return config.get("video", key).value_or(fallback); };
    const auto low = [&](const char* key, const char* fallback) { return to_lower(raw(key, fallback)); };
    const auto on = [](bool b) { return b ? "on" : "off"; };
    const auto number = [&](const char* key, int fallback) {
        const std::optional<std::string> v = config.get("video", key);
        return v ? std::atoi(v->c_str()) : fallback;
    };
    // (Each as App and RaceScreen read it.)
    const std::optional<float> scale = platform::parse_render_scale(raw("render_scale", "auto"));
    char scale_text[16] = "auto", gamma_text[16];
    if (scale) std::snprintf(scale_text, sizeof scale_text, "%.2f", double(*scale));
    std::snprintf(gamma_text, sizeof gamma_text, "%.2f", double(parse_gamma(raw("gamma", ""))));
    const std::string dof = low("depth_of_field", mobile ? "off" : "high");
    const std::string gpu = low("gpu", "auto");
    char b[768];
    std::snprintf(b, sizeof b,
                  "fullscreen %s, vsync %s, limit_60fps %s, msaa %d, anisotropy %d, texture_compression %s, render_scale %s, dynamic_resolution %s, "
                  "aspect %s, gamma %s, car_detail %s, generate_mod_lods %s, showroom_wheels %s, sharp_menu_models %s, car_reflections %s, car_reflection_method %s, scenery_sort %s, "
                  "car_shadows %s, heat_haze %s, replay_vignette %s, replay_trail %s, depth_of_field %s, super_sampled_ps2 %s, "
                  "original_res %s, original_filter %s, gpu %s, gpu_debug %s",
                  on(mobile || low("fullscreen", "off") == "on"), on(raw("vsync", "1") != "0"), on(low("limit_60fps", "off") == "on"),
                  number("msaa", platform::default_msaa(mobile)), number("anisotropy", 4),
                  on(texture_compression_setting(config)), scale_text,
                  on(low("dynamic_resolution", mobile ? "on" : "off") == "on"),
                  platform::aspect_value(platform::parse_aspect(low("aspect", "16:9"))), gamma_text,
                  car_detail_word(car_detail_setting(config, mobile)), on(generate_mod_lods_setting(config)), on(low("showroom_wheels", mobile ? "off" : "on") == "on"),
                  on(low("sharp_menu_models", "on") == "on"), on(raw("car_reflections", "on") != "off"),
                  car_reflections_word(car_reflections_setting(config)), scenery_sort_word(scenery_sort_setting(config)),
                  on(raw("car_shadows", "on") != "off"), on(low("heat_haze", "off") == "on"), on(low("replay_vignette", "on") != "off"),
                  on(low("replay_trail", "on") != "off"),
                  dof == "off" || dof == "standard" ? dof.c_str() : "high", low("super_sampled_ps2", "off").c_str(),
                  on(raw("original_res", "off") == "on"), raw("original_filter", "nearest") != "bilinear" ? "nearest" : "bilinear",
                  gpu == "off" ? "0" : gpu.c_str(), on(raw("gpu_debug", "0") == "1"));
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
