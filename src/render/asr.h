#pragma once

// Arm Accuracy Super Resolution (Arm ASR, GT3R_ASR builds, any platform with Vulkan), from Arm's generic library 25.06
// (MIT; github.com/arm/accuracy-super-resolution-generic-library): AMD's FSR 2.2.2 reworked by Arm for mobile GPUs
// (fragment passes in the place of most compute ones, 16-bit arithmetic, shader presets that drop some of its work). The
// scene drawn smaller (or at the picture's size, native AA) and jittered, its depth and motion, rebuilt at the picture's
// size from it and the frames before.
//
// Unlike DLSS and FSR 3.1 (render/dlss.h, render/fsr.h), no library comes with the game: Arm's sources and its SPIR-V
// shaders, built from its HLSL by Arm and kept in its repository, are compiled into the game (cmake/Dependencies.cmake).
// It records into SDL's command buffer through cmake/patches/sdl-gt3r-vulkan-interop.patch, as they do; its shaders
// need 16-bit floats and integers on the GPU (shaderFloat16, shaderInt16), asked for when the device is made.
//
// Other builds, another renderer or a GPU without 16-bit arithmetic: available() is false, with a reason for the
// settings, and the renderer keeps its own temporal anti-aliasing and upscaling.

#include "render/math3d.h"

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_properties.h>
#include <string_view>

namespace gt3r::render::asr {

// The scene's size ([video] upscaling: Setting); NativeAa: the picture at its own size.
enum class Mode { NativeAa, Quality, Balanced, Performance, UltraPerformance };
// Arm's shader presets ([video] asr_preset), independent of the size: Quality is FSR 2's work, Balanced and Performance
// leave parts of it out (Arm's numbers: 20-30% faster at some cost in detail).
enum class Preset { Quality, Balanced, Performance };

// The settings: [video] upscaler = asr (beside temporal, dlss and fsr), upscaling = off | quality | balanced |
// performance | ultra_performance (off, with ASR: native AA) and asr_preset = quality | balanced | performance
// (default balanced), as the words come (any case).
struct Setting {
    bool on = false;
    Mode mode = Mode::NativeAa;
    Preset preset = Preset::Balanced;
    bool operator==(const Setting&) const = default;
};
Setting setting_from_words(std::string_view upscaler, std::string_view upscaling, std::string_view preset = "balanced");
// upscaling's word for `mode` ("off" for native AA); asr_preset's for `preset`.
const char* mode_word(Mode mode);
const char* preset_word(Preset preset);

// Whether the build has Arm ASR at all (GT3R_ASR).
bool built();

// Before the device is made (GpuContext::open_sdl_gpu): the 16-bit arithmetic its shaders use asked for in the device's
// Vulkan options (added to those already set, or set). True when something was added; device_failed takes it out again
// when the device could not be made with it.
bool prepare_device(SDL_PropertiesID props);
void device_failed(SDL_PropertiesID props);
// After the device is made; the context itself is made at the first evaluation (it needs the sizes).
void device_created(SDL_GPUDevice* device);
// Before the device is destroyed: the context and its Vulkan objects.
void shutdown();

// Arm ASR can run on this device.
bool available();
// Why it cannot, for the settings' greyed rows ("" when it can).
const char* unavailable_reason();

// The share of the picture's width and height the scene is drawn at for `mode` (1, 1/1.5, 1/1.7, 1/2, 1/3: Arm's
// ratios, and FSR's Ultra Performance).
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
    Preset preset = Preset::Balanced;
};

// Records Arm ASR into `cmd`, outside any pass: the picture into `out` (out_w x out_h, a texture with
// SDL_GPU_TEXTUREUSAGE_COLOR_TARGET and SAMPLER: its last pass draws into it). False, nothing recorded: it cannot run
// (the caller draws its own).
bool evaluate(SDL_GPUCommandBuffer* cmd, const Input& in, SDL_GPUTexture* out);

} // namespace gt3r::render::asr
