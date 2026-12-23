#pragma once

#include <SDL3/SDL_gpu.h>

namespace gt3r::render {

// GpuContext opens the device without depth clamping. A zeroed SDL rasterizer state
// requests clamping, even for a screen-sized triangle with no depth attachment.
inline SDL_GPUGraphicsPipelineCreateInfo triangle_pipeline_info(SDL_GPUShader* vs, SDL_GPUShader* fs,
                                                               SDL_GPUCullMode cull = SDL_GPU_CULLMODE_NONE) {
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = vs;
    info.fragment_shader = fs;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = cull;
    info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    info.rasterizer_state.enable_depth_clip = true;
    return info;
}

} // namespace gt3r::render
