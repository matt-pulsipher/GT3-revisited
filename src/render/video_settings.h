#pragma once

// The display settings in the log (App::log_display), so a performance report shows what the
// game drew with: a "Display:" line of describe_display and describe_video_settings, written
// at the start, after a display setting changes and as a race starts, when it differs from the
// last one. VideoSettings is the same snapshot in typed form, for benchmark result metadata.

#include "base/config.h"
#include "render/car_reflections.h"
#include "render/detail_budget.h"
#include "render/frame_rate.h"

#include <string>

namespace gt3r::render {

// Every [video] setting that changes the 3D picture or what it costs to draw, each as the game
// reads it: a missing or unknown value as its default (`mobile`: a phone's or tablet's defaults).
// Not the ones that change neither cost nor picture (show_fps, dynamic_start).
struct VideoSettings {
    bool fullscreen = false;
    bool vsync = true;
    FrameRateTarget frame_rate_target = FrameRateTarget::Unlimited;
    int msaa = 0;
    int anisotropy = 4;
    bool texture_compression = false;
    float render_scale = 0;        // 0 when automatic
    bool render_scale_auto = true;
    bool dynamic_resolution = false;
    std::string aspect;
    float gamma = 1.0f;
    std::string car_detail;
    bool generate_mod_lods = false;
    bool showroom_wheels = false;
    bool sharp_menu_models = true;
    bool car_reflections = true;
    std::string car_reflection_method;
    std::string scenery_sort;
    bool car_shadows = true;
    bool heat_haze = false;
    bool replay_vignette = true;
    bool replay_trail = true;
    std::string depth_of_field;
    std::string super_sampled_ps2;
    bool original_res = false;
    std::string original_filter;
    std::string gpu;
    bool gpu_debug = false;
    std::string lighting_shading;
    std::string tire_spray;
    std::string weather_effects;
};

VideoSettings video_settings_snapshot(const IniDocument& config, bool mobile);

// [video] frame_rate_target: 60 on Android phones and tablets, unlimited elsewhere. Reads the earlier limit_60fps too.
FrameRateTarget frame_rate_target_setting(const IniDocument& config, bool mobile);

// [video] msaa as the game reads it: 1 | 2 | 4 | 8; auto, or missing: platform::default_msaa (App::msaa has the benchmark's).
int msaa_setting(const IniDocument& config, bool mobile);
// [video] car_detail as the game reads it: the value (auto: default_car_detail), else the earlier key full_car_detail
// (on: full, off: original), else default_car_detail.
CarDetail car_detail_setting(const IniDocument& config, bool mobile);
// [video] car_reflection_method = auto | pixel | triangle (default auto; an unknown word: auto): how the cars' reflections
// are weighted (render/car_reflections.h).
CarReflections car_reflections_setting(const IniDocument& config);
// [video] scenery_sort = auto | on | off (default auto; an unknown word: auto): whether the color pass draws runs of
// solid scenery grouped (GpuContext::scenery_sort). Automatic: on for phones and tablets.
enum class ScenerySort { Automatic, On, Off };
ScenerySort scenery_sort_setting(const IniDocument& config);
const char* scenery_sort_word(ScenerySort s);
// The setting as the renderer takes it on this kind of device.
bool scenery_sort_on(ScenerySort s, bool mobile);
// [video] weather_effects = auto | full | reduced | off (default auto; an unknown word: auto): how much of a course's
// weather (race/weather.h) is drawn and played. Automatic: full on computers, reduced on phones and tablets.
enum class WeatherEffects { Automatic, Full, Reduced, Off };
WeatherEffects weather_effects_setting(const IniDocument& config);
const char* weather_effects_word(WeatherEffects w);
// The level the race uses on this kind of device: Full, Reduced or Off.
WeatherEffects weather_effects_level(WeatherEffects w, bool mobile);
// [video] texture_compression = on | off (default off): GPU block-compress large (>= 512x512) model textures.
bool texture_compression_setting(const IniDocument& config);
// [video] generate_mod_lods = on | off (default off): auto-generate LOD 1/2 for single-LOD high-poly .glb mod cars.
bool generate_mod_lods_setting(const IniDocument& config);

// The snapshot in config.ini's words ("fullscreen off, vsync on, frame_rate_target unlimited, msaa 4, ...").
std::string describe_video_settings(const VideoSettings& settings);
inline std::string describe_video_settings(const IniDocument& config, bool mobile) {
    return describe_video_settings(video_settings_snapshot(config, mobile));
}

// The window and the 3D views' share of it: "window 2560x1440 pixels (full screen), 120 Hz, 3D
// at 100% of it (dynamic)". `hz` 0: the refresh rate is unknown; `render_scale` 0: no 3D
// renderer ("3D none").
std::string describe_display(int pixel_w, int pixel_h, bool fullscreen, double hz, float render_scale, bool dynamic);

} // namespace gt3r::render
