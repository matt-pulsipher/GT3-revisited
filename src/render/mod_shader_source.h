#pragma once

// A shader mod's passes as the mod gives them (render/mod_shaders.h draws them): what the mods' scan reads from mod.ini
// and shaders/, and how a pass's file becomes the GLSL compiled.

#include "render/shader_compiler.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gt3r::render {

// The parameters a mod gives its passes ([shader.parameters] in mod.ini): name and value.
using ModShaderParams = std::vector<std::pair<std::string, float>>;
inline constexpr int kModShaderMaxParams = 16;

struct ModShaderPass {
    std::string mod;  // the mod's name, for messages
    std::string path; // the GLSL file (host path)
    ModShaderParams params;
    int divisor = 1;
    std::string id{}; // package identity, independent of display name
    bool state = false; // one-pixel side pass preceding this package
    bool operator==(const ModShaderPass&) const = default;
};

// The prelude a pass's body is compiled after (#version 450 first). The parameters become names for their uniforms.
std::string mod_shader_prelude(const ModShaderParams& params);
// The body as compiled: a #version line of its own is blanked (the prelude has it), the numbering of the rest kept.
std::string mod_shader_body(std::string_view text);
// A parameter's name is usable: a GLSL identifier, not gl_ or gt_ (the prelude's), at most 64 characters.
bool mod_shader_param_name_ok(std::string_view name);
// Compiles one pass as set() does (any thread): the source of `pass.path` read and compiled.
CompiledShader compile_mod_pass(const ModShaderPass& pass);

} // namespace gt3r::render
