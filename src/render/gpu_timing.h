#pragma once

// The GPU's time in each pass of a frame (GT3R_GPU_TIMING=1): Vulkan timestamps written between the passes, read a few
// frames later, and their means logged every GT3R_GPU_TIMING_FRAMES frames (300 by default). For measuring which pass
// costs what, on desktops and on phones and tablets alike; it changes nothing in the picture.
//
// Built where SDL is built from source with cmake/patches/sdl-gt3r-vulkan-interop.patch (GT3R_VULKAN_EXT, GT3R_DLSS and
// the Android builds): elsewhere, and on Metal or Direct3D, on() is false and the calls do nothing. A timestamp between
// two render passes on a tile GPU (Adreno, Mali) waits for the first pass's tiles to be written out, so a pass's time
// there is its binning, its tiles and its stores; the stamps themselves cost a little (compare the frame's time with
// and without them).

#include <SDL3/SDL_gpu.h>

namespace gt3r::render::gpu_timing {

// Whether the timing is on (the variable set, the build and the device able to): checked once.
bool on(SDL_GPUDevice* device);

// The start of a frame's timed work, outside any pass, in the frame's first command buffer: the stamps of the frame
// kSlots frames ago are read, and this frame's are begun. Later marks before the next begin_frame belong to this frame.
void begin_frame(SDL_GPUDevice* device, SDL_GPUCommandBuffer* cmd);

// A stamp after the work recorded so far (outside any pass): the GPU's time since the frame's previous mark is counted
// under `label` (a string that outlives the program, e.g. a literal). Several marks of the same label in a frame add up.
void mark(SDL_GPUCommandBuffer* cmd, const char* label);

// The pool released (the device going away).
void shutdown();

} // namespace gt3r::render::gpu_timing
