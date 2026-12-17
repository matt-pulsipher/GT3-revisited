#pragma once

// What a race hands the optional rendering passes (render/cinema_pass.h) besides its draw items: the player's
// settings for them, whether the course counts as a night one, the sun's direction for the car shadow maps, the
// lights tier3 shades with, and the cars' items marked as cars, with where they were the frame before.

#include "race/lamp_glows.h"
#include "render/cinema_pass.h"
#include "render/math3d.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace gt3r {
class IniDocument;
}

namespace gt3r::render {
struct DrawItem;
}

namespace gt3r::race {

// [video] lighting_shading = original | hdr | full, ray_tracing = off | shadows | standard | full, and
// tire_spray = original | volumetric (all default off/original).
// HDR & bloom: tier1. Full: tiers 1 to 3 (with the motion blur). Ray tracing: compute BVH passes on top of Full.
// Volumetric: tier4.
// With Full, motion_blur = off | light | full (default light) and temporal_aa = on | off (default on); with the temporal
// anti-aliasing, upscaling = off | quality | balanced | performance | ultra_performance (default off: upscale_share) and
// upscaler = temporal | dlss | dlaa | fsr (default temporal): the game's own upscaler, or NVIDIA DLSS (render/dlss.h's
// Setting; with upscaling off, DLAA) or AMD FSR 3.1 (render/fsr.h's; with upscaling off, native AA) in its place where
// it runs, or Arm ASR (render/asr.h's, upscaler = asr, with asr_preset = quality | balanced | performance), which need no
// temporal_aa.
struct RenderingPasses {
    enum class Lighting { Original, Hdr, Full } lighting = Lighting::Original;
    enum class RayTracing { Off, Shadows, Standard, Full } ray_tracing = RayTracing::Off;
    bool volumetric_spray = false;
    float motion_blur = 0.4f; // CinemaOptions::motion_blur_amount; 0: none
    bool temporal_aa = true;
    render::dlss::Setting dlss;
    render::fsr::Setting fsr;
    render::asr::Setting asr;
    float upscale = 1.0f; // CinemaOptions::upscale

    static RenderingPasses load(const IniDocument& config);
    bool hdr() const { return lighting != Lighting::Original; }
    bool full() const { return lighting == Lighting::Full; }
    int rt_mode() const { return full() ? int(ray_tracing) : 0; }
    bool any() const { return hdr() || volumetric_spray; }
    // The tiers (and the motion blur) on `c`; its other fields are left as they are.
    void apply(render::CinemaOptions& c) const;
};

// [video] motion_blur's word as CinemaOptions::motion_blur_amount.
float motion_blur_amount(const IniDocument& config);
// [video] upscaling's word as CinemaOptions::upscale: the share of the picture the scene is drawn at, each way (off 1,
// quality 0.67, balanced 0.58, performance 0.5).
float upscale_share(const IniDocument& config);

// A night course for the passes: more than 20 lamps, or the night flag with the sun off or a dim light (the
// luminance of the light's diffuse and ambient colors under 0.35). A course with the night flag that is lit by day
// is not one.
bool night_course(size_t lamp_count, bool night_flag, bool sun_enabled, const float diffuse[3], const float ambient[3]);

// The direction toward the sun from a cast shadow's shear: a point at height h lands h x shear away.
render::Vec3 sun_from_shadow_shear(const render::Vec3& shear);

// One car, for its lights: its lamps (the model frame), its body's frame, its axes, its model's bounds (the beams'
// place when it has fewer than two headlamps), and its state.
struct CarLights {
    const CarLampSet* lamps = nullptr;
    render::Mat4 body;
    render::Vec3 forward, up;
    render::Vec3 bounds_min, bounds_max;
    bool lamps_on = false;    // its lamps lit (at night, or the race's lit cars by day)
    bool braking = false;     // the brake lamps lit
    bool body_hidden = false; // the in-car view's own car: its headlamps' beams, nothing behind it
};

// tier3's lights for a car, while `out` has fewer than `max`: the headlamps' beams (the outermost left and right
// headlamps) at night, or softer on a wet road by day with the car's lamps on; the red light behind the car while
// braking (at night or on a wet road), and at night a quarter of it from the tail lamps.
void add_car_lights(std::vector<render::CinemaLight>& out, const CarLights& car, bool night, bool wet_road,
                    size_t max = 48);

// The course's lamps (LampGlows::collect_world_lamps) nearest `point` and within 120 m of it, as point lights in
// their own colors, until `out` has `max`. `scratch` is kept by the caller between frames.
void add_course_lights(std::vector<render::CinemaLight>& out, const std::vector<LampGlows::WorldLamp>& lamps,
                       const render::Vec3& point, std::vector<std::pair<float, size_t>>& scratch, size_t max = 48);

// A car's items [first, end) for the passes: a car's part that casts its own shadow (DrawItem::cinema_class 3), and
// with `prev_body` (the body's frame the frame before) each item's transform then (DrawItem::prev_transform: the
// motion blur).
void mark_car_items(std::vector<render::DrawItem>& items, size_t first, size_t end, const render::Mat4& body,
                    const render::Mat4* prev_body);

} // namespace gt3r::race
