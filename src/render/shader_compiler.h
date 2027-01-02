#pragma once

// GLSL compiled while the game runs (shader mods, render/mod_shaders.h): the formats the device
// takes, as src/render/shaders/compile_shaders.py makes them for the engine's own shaders ahead of
// time. glslang turns the GLSL (Vulkan's dialect, #version 450) into SPIR-V for Vulkan; SPIRV-Cross
// turns that into MSL 2.0 for Metal (entry point main0, the bindings as SDL_GPU's Metal slots) and
// GLSL ES 3.00 for OpenGL ES (vertex shaders flip y and remap z, as gpu_gles.cpp expects), with its
// uniform block and sampler names in slot order. Builds without GT3R_SHADER_MODS compile nothing.

#include "base/bytes.h"

#include <string>
#include <string_view>
#include <vector>

namespace gt3r::render {

struct ShaderCode; // render/gpu_context.h

enum class ShaderStage : u8 { Vertex, Fragment };

struct CompiledShader {
    std::vector<u32> spv;    // SPIR-V words
    std::string msl;         // Metal Shading Language
    std::string gles;        // GLSL ES 3.00
    std::string gles_blocks;   // uniform block names in binding order, comma separated
    std::string gles_samplers; // sampler names in binding order, comma separated
    u32 view_members = 0; // reachable members of the optional view block at binding 1
    u32 active_samplers = 0; // bit per reachable binding, independent of gaps
    u32 samplers = 0, uniform_buffers = 0;
    // Why it did not compile: the compiler's messages, with the lines of `body` (compile_glsl)
    // numbered from 1. Empty when it compiled.
    std::string error;
    bool ok() const { return error.empty() && !spv.empty(); }
    ShaderCode code() const; // for GpuContext::create_shader (valid while this lives)
};

// The runtime compiler is built in (GT3R_SHADER_MODS).
bool shader_compiler_available();

// `prelude` (its #version first) and then `body`, the file named `name` in messages, whose lines
// they number as the file does.
CompiledShader compile_glsl(std::string_view prelude, std::string_view body, ShaderStage stage, std::string_view name);

} // namespace gt3r::render
