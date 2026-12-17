#pragma once

// The display settings in the log (App::log_display), so a performance report shows what the
// game drew with: a "Display:" line of describe_display and describe_video_settings, written
// at the start, after a display setting changes and as a race starts, when it differs from the
// last one.

#include "base/config.h"
#include "render/car_reflections.h"
#include "render/detail_budget.h"

#include <string>

namespace gt3r::render {

// Every [video] setting that changes the 3D picture or what it costs to draw, in config.ini's
// words ("fullscreen off, vsync on, limit_60fps off, msaa 4, ..."), each as the game reads it:
// a missing or unknown value as its default (`mobile`: a phone's or tablet's defaults). Not the
// ones that change neither (show_fps, dynamic_start).
std::string describe_video_settings(const IniDocument& config, bool mobile);

// [video] car_detail as the game reads it: the value, else the earlier key full_car_detail (on: full, off: original), else
// default_car_detail.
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
// [video] texture_compression = on | off (default off): GPU block-compress large (>= 512x512) model textures.
bool texture_compression_setting(const IniDocument& config);
// [video] generate_mod_lods = on | off (default off): auto-generate LOD 1/2 for single-LOD high-poly .glb mod cars.
bool generate_mod_lods_setting(const IniDocument& config);

// The window and the 3D views' share of it: "window 2560x1440 pixels (full screen), 120 Hz, 3D
// at 100% of it (dynamic)". `hz` 0: the refresh rate is unknown; `render_scale` 0: no 3D
// renderer ("3D none").
std::string describe_display(int pixel_w, int pixel_h, bool fullscreen, double hz, float render_scale, bool dynamic);

} // namespace gt3r::render
