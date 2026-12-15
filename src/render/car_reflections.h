#pragma once

// How the cars' reflections are weighted, a setting of each game ([video] car_reflection_method). The reflection passes add
// the environment weighted by the frame alpha the passes under them wrote (ALPHA 0x58, Cs * Ad + Cd):
//   - per pixel: the renderer keeps that alpha as the frame buffer does (gtm1::Options::frame_alpha_reflection), the full
//     0x80 in a stencil bit. It needs a depth buffer with a stencil (GpuOptions::stencil, render::GpuContext::stencil());
//   - per triangle: the decoder estimates it as the car loads (gtm1::Options::weighted_reflection alone), which costs the
//     GPU nothing more and needs no stencil.
// Automatic: per pixel on computers, per triangle on phones and tablets. Without a stencil (OpenGL ES) it is always per
// triangle. The GPU context's stencil is chosen as it is created, so a change to per pixel from a start without one takes
// effect at the next start; the cars take the setting as they load.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r::render {

enum class CarReflections { Automatic, PerPixel, PerTriangle };

// Its config.ini words: auto, pixel, triangle.
const char* car_reflections_word(CarReflections r);
std::optional<CarReflections> parse_car_reflections(std::string_view word); // (any case, spaces round it)

// The setting asks for per pixel: PerPixel, or Automatic on a computer. The GPU context is created with a stencil then.
bool wants_per_pixel(CarReflections r, bool mobile);
// The cars are built per pixel: wanted, and the GPU context has a stencil.
inline bool per_pixel_reflections(CarReflections r, bool mobile, bool stencil) { return stencil && wants_per_pixel(r, mobile); }

// What a choice draws on this device: per pixel, per triangle, or per pixel from the next start (`stencil`: the GPU context
// has one now; `stencil_supported`: the device could have one, GpuContext::stencil_supported()).
enum class ReflectionsNow { PerPixel, PerTriangle, PerPixelAfterRestart };
ReflectionsNow reflections_now(CarReflections r, bool mobile, bool stencil, bool stencil_supported);

// The settings row's choices, in CarReflections' order: "Automatic (per pixel)" (or "(per triangle)", "(per pixel after a
// restart)"), "Per pixel", "Per triangle".
std::vector<std::string> car_reflections_choices(bool mobile, bool stencil, bool stencil_supported);
// A note for the row on what the chosen one draws when that differs from its name: "drawn per triangle: this GPU has no
// stencil", "takes effect after a restart"; empty otherwise.
std::string car_reflections_note(CarReflections r, bool mobile, bool stencil, bool stencil_supported);

} // namespace gt3r::render
