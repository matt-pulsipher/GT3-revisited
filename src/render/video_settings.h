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
// [video] texture_compression = on | off (default off): GPU block-compress large (>= 512x512) model textures.
bool texture_compression_setting(const IniDocument& config);
// [video] generate_mod_lods = on | off (default off): auto-generate LOD 1/2 for single-LOD high-poly .glb mod cars.
bool generate_mod_lods_setting(const IniDocument& config);

// [video] hdr = off | auto | on (default off; an unknown word: off), the HDR output (GpuContext::hdr_output; taken at
// start), with hdr_peak_nits and hdr_ui_nits (the display's peak and the menus' white in nits; 0, missing or not a
// number: as the display reports them; else clamped to 80 .. 10000).
struct HdrSettings {
    int mode = 0; // 0 off, 1 auto, 2 on (GpuOptions::hdr_output)
    float peak_nits = 0, ui_nits = 0;
};
HdrSettings hdr_settings(const IniDocument& config);
// The word for an HdrSettings::mode ("off", "auto", "on").
const char* hdr_mode_word(int mode);

// The window and the 3D views' share of it: "window 2560x1440 pixels (full screen), 120 Hz, 3D
// at 100% of it (dynamic)". `hz` 0: the refresh rate is unknown; `render_scale` 0: no 3D
// renderer ("3D none").
std::string describe_display(int pixel_w, int pixel_h, bool fullscreen, double hz, float render_scale, bool dynamic);

} // namespace gt3r::render
