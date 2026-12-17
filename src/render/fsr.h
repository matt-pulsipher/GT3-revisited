#pragma once

// AMD FidelityFX Super Resolution 3.1 upscaling (GT3R_FSR builds, Windows on Vulkan), from AMD's FidelityFX SDK 1.1.4
// (MIT): the scene drawn smaller (or at the picture's size, native AA) and jittered, its depth and motion, rebuilt at the
// picture's size from it and the frames before, by AMD's own compute passes. They come in AMD's signed
// amd_fidelityfx_vk.dll, next to the game (cmake/Dependencies.cmake), which records into SDL's command buffer through
// cmake/patches/sdl-gt3r-vulkan-interop.patch, as NVIDIA DLSS does (render/dlss.h). FSR runs on any GPU with Vulkan.
//
// Other builds or a missing DLL: available() is false, with a reason for the settings, and the renderer keeps its own
// temporal anti-aliasing and upscaling.

#include "render/math3d.h"

#include <SDL3/SDL_gpu.h>
#include <string_view>

namespace gt3r::render::fsr {

// FSR's quality modes ([video] upscaling: Setting); NativeAa: the picture at its own size.
enum class Mode { NativeAa, Quality, Balanced, Performance, UltraPerformance };

// The settings: [video] upscaler = fsr (beside temporal, dlss and dlaa) and upscaling = off | quality | balanced |
// performance | ultra_performance (off, with FSR: native AA), as the words come (any case).
struct Setting {
    bool on = false;
    Mode mode = Mode::NativeAa;
    bool operator==(const Setting&) const = default;
};
Setting setting_from_words(std::string_view upscaler, std::string_view upscaling);
// upscaling's word for `mode` ("off" for native AA).
const char* mode_word(Mode mode);

// Whether the build has FSR at all (GT3R_FSR).
bool built();

// After the device is made (GpuContext::open_sdl_gpu): AMD's DLL opened from the game's folder; FSR's context itself is
// made at the first evaluation (it needs the sizes).
void device_created(SDL_GPUDevice* device);
// Before the device is destroyed: FSR's context and the library.
void shutdown();

// FSR can run on this device.
bool available();
// Why it cannot, for the settings' greyed rows ("" when it can).
const char* unavailable_reason();
// "FSR 3.1.4" once a context is made, "" before.
const char* version();

// The share of the picture's width and height FSR draws the scene at for `mode` (AMD's ratios: 1, 1/1.5, 1/1.7, 1/2, 1/3).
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
    Mat4 proj;               // this frame's projection, without the jitter (its near and far planes)
    float frame_dt = 1.0f / 60.0f; // seconds
};

// Records FSR into `cmd`, outside any pass: the picture into `out` (out_w x out_h, a texture with
// SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE). False, nothing recorded: FSR cannot run (the caller draws its own).
bool evaluate(SDL_GPUCommandBuffer* cmd, const Input& in, SDL_GPUTexture* out);

} // namespace gt3r::render::fsr
