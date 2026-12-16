#pragma once

// NVIDIA DLSS Super Resolution and DLAA (GT3R_DLSS builds, Windows on Vulkan), through NVIDIA Streamline: the scene
// drawn smaller (or at the picture's size, DLAA) and jittered, its depth and motion, rebuilt at the picture's size from
// it and the frames before. Streamline's DLLs and NVIDIA's nvngx_dlss.dll lie next to the game (cmake/Dependencies.cmake);
// SDL hands over its Vulkan objects through cmake/patches/sdl-gt3r-vulkan-interop.patch.
//
// Other builds, a missing DLL or a GPU without DLSS (anything but an NVIDIA RTX): available() is false, with a reason
// for the settings, and the renderer keeps its own temporal anti-aliasing.

#include "render/math3d.h"

#include <SDL3/SDL_gpu.h>
#include <string_view>

namespace gt3r::render::dlss {

// The DLSS modes ([video] upscaling: Setting).
enum class Mode { Dlaa, Quality, Balanced, Performance, UltraPerformance };

// The settings: [video] upscaler = temporal | dlss | dlaa (default temporal, the game's own; dlaa: DLSS at the picture's
// size) and upscaling = off | quality | balanced | performance | ultra_performance (default off), the size both upscalers
// draw the scene at (off, with DLSS: DLAA), as the words come (any case).
struct Setting {
    bool on = false;
    Mode mode = Mode::Dlaa;
    bool operator==(const Setting&) const = default;
};
Setting setting_from_words(std::string_view upscaler, std::string_view upscaling);
// upscaling's word for `mode` ("off" for DLAA).
const char* mode_word(Mode mode);

// Whether the build has DLSS at all (GT3R_DLSS).
bool built();

// Device creation (GpuContext::open_sdl_gpu). Before SDL_CreateGPUDeviceWithProperties: starts Streamline from the
// game's folder and has SDL load Vulkan through its interposer (SDL_HINT_VULKAN_LIBRARY), which adds what DLSS needs to
// the instance and the device and sees every presentation. False: no DLSS (a reason is kept). After: the device made
// that way, or null when it failed: SDL's Vulkan library is then the driver's again, for the caller's next try.
bool prepare_device(SDL_PropertiesID props);
void device_created(SDL_GPUDevice* device);
// Before the device is destroyed: Streamline's own resources and the library.
void shutdown();

// DLSS can run on this device.
bool available();
// Why it cannot, for the settings' greyed rows ("" when it can).
const char* unavailable_reason();
// The same in a few words, beside a setting's value ("needs an NVIDIA RTX card").
const char* unavailable_tag();
// "DLSS 310.x.y" once Streamline has loaded NVIDIA's DLL, "" before.
const char* version();

// The size DLSS draws the scene at for `mode` and a picture of out_w x out_h (DLSS's own choice; DLAA: the picture's).
void render_size(Mode mode, int out_w, int out_h, int& in_w, int& in_h);
// The share of the picture's width and height for `mode` (1 for DLAA), as CinemaOptions::upscale holds it.
float render_share(Mode mode);

// One frame's input. The textures are the scene's size (in_w x in_h) and read only; SDL keeps them in their layouts.
struct Input {
    SDL_GPUTexture* color = nullptr;  // linear HDR, the scene drawn jittered (the exposure applied after)
    SDL_GPUTexture* depth = nullptr;  // D32F, reversed Z (1 near, 0 far)
    SDL_GPUTexture* motion = nullptr; // xy: a pixel's position this frame minus the last frame's, in UV units, both
                                      // without the jitter (+y down); filled where nothing was drawn (the sky) too
    int in_w = 0, in_h = 0;
    int out_w = 0, out_h = 0;
    float jitter_px[2] = {}; // the jitter in the scene's pixels: a point at p in the still picture lies at p + jitter_px
    bool reset = false;      // a camera cut (or the first frame): no history
    Mode mode = Mode::Dlaa;
    Mat4 view, proj;          // this frame's, the projection without the jitter
    Mat4 clip_to_prev_clip;   // this frame's clip space -> the last one's (both without the jitter)
    Vec3 eye;
    float near_z = 0.1f, far_z = 10000.0f, fov_y = 1.0f; // (radians)
};

// Records DLSS into `cmd`, outside any pass: the picture into `out` (out_w x out_h, a texture with
// SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE). False, nothing recorded: DLSS cannot run (the caller draws its own).
bool evaluate(SDL_GPUCommandBuffer* cmd, const Input& in, SDL_GPUTexture* out);

} // namespace gt3r::render::dlss
