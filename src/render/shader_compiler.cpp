#include "render/shader_compiler.h"

#include "render/gpu_context.h"

#include <algorithm>
#include <utility>

#if GT3R_SHADER_MODS
#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <spirv_glsl.hpp>
#include <spirv_msl.hpp>

#include <mutex>
#endif

namespace gt3r::render {

ShaderCode CompiledShader::code() const {
    return ShaderCode{reinterpret_cast<const unsigned char*>(spv.data()), spv.size() * sizeof(u32), msl.c_str(),
                      gles.c_str(),  gles_blocks.c_str(), gles_samplers.c_str()};
}

#if GT3R_SHADER_MODS

bool shader_compiler_available() { return true; }

namespace {

// The resources of a set, in binding order: (binding, id).
std::vector<std::pair<u32, spirv_cross::ID>> by_binding(const spirv_cross::Compiler& c,
                                                         const spirv_cross::SmallVector<spirv_cross::Resource>& list) {
    std::vector<std::pair<u32, spirv_cross::ID>> out;
    for (const spirv_cross::Resource& r : list) out.push_back({c.get_decoration(r.id, spv::DecorationBinding), r.id});
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

// glslang's log without its closing summary ("N compilation errors.  No code generated.").
std::string tidy_log(std::string log) {
    std::string out;
    size_t at = 0;
    while (at < log.size()) {
        size_t end = log.find('\n', at);
        if (end == std::string::npos) end = log.size();
        std::string line = log.substr(at, end - at);
        at = end + 1;
        if (line.empty() || line.find("compilation errors.") != std::string::npos ||
            line.find("No code generated") != std::string::npos)
            continue;
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

} // namespace

CompiledShader compile_glsl(std::string_view prelude, std::string_view body, ShaderStage stage, std::string_view name) {
    static std::once_flag init;
    std::call_once(init, [] { glslang::InitializeProcess(); });
    CompiledShader out;
    const EShLanguage lang = stage == ShaderStage::Vertex ? EShLangVertex : EShLangFragment;
    // (#line 1: the body's lines as the file numbers them)
    const std::string source = std::string(prelude) + "\n#line 1\n" + std::string(body);
    const std::string label(name);
    const char* text = source.c_str();
    const int length = int(source.size());
    const char* names = label.c_str();
    glslang::TShader shader(lang);
    shader.setStringsWithLengthsAndNames(&text, &length, &names, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    const EShMessages messages = EShMessages(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), 450, false, messages)) {
        out.error = tidy_log(shader.getInfoLog());
        if (out.error.empty()) out.error = "does not compile";
        return out;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        out.error = tidy_log(program.getInfoLog());
        if (out.error.empty()) out.error = "does not link";
        return out;
    }
    glslang::SpvOptions opts;
    opts.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(lang), out.spv, &opts);
    if (out.spv.empty()) {
        out.error = "no SPIR-V";
        return out;
    }
    try {
        // SDL_GPU's sets: a vertex shader's textures in set 0 and uniform buffers in set 1, a fragment shader's in 2 and 3.
        const u32 res_set = stage == ShaderStage::Vertex ? 0 : 2, ubo_set = stage == ShaderStage::Vertex ? 1 : 3;
        {
            spirv_cross::Compiler reflect(out.spv);
            const spirv_cross::ShaderResources res = reflect.get_shader_resources();
            for (const auto& r : res.sampled_images)
                if (reflect.get_decoration(r.id, spv::DecorationDescriptorSet) != res_set)
                    return out.error = "sampler " + r.name + ": set must be " + std::to_string(res_set), out;
            for (const auto& r : res.uniform_buffers)
                if (reflect.get_decoration(r.id, spv::DecorationDescriptorSet) != ubo_set)
                    return out.error = "uniform block " + r.name + ": set must be " + std::to_string(ubo_set), out;
            if (!res.storage_buffers.empty() || !res.storage_images.empty() || !res.separate_images.empty() ||
                !res.separate_samplers.empty() || !res.push_constant_buffers.empty())
                return out.error = "only combined samplers (sampler2D) and uniform blocks are bound", out;
            // glslang retains unused declarations from the prelude. Only bind through the last
            // sampler reachable from main, keeping holes (e.g. a depth-only effect still uses slot 2).
            const auto active = reflect.get_active_interface_variables();
            for (const auto& r : res.sampled_images)
                if (active.count(r.id)) {
                    const u32 slot = reflect.get_decoration(r.id, spv::DecorationBinding);
                    if (slot >= 32) return out.error = "sampler binding out of range", out;
                    out.active_samplers |= 1u << slot;
                    out.samplers = std::max(out.samplers, 1u + slot);
                }
            for (const auto& r : res.uniform_buffers) {
                if (!active.count(r.id)) continue;
                const u32 slot = reflect.get_decoration(r.id, spv::DecorationBinding);
                if (slot > 1) return out.error = "only built-in uniform blocks can be used", out;
                out.uniform_buffers = std::max(out.uniform_buffers, slot + 1);
                if (slot == 1)
                    for (const auto& range : reflect.get_active_buffer_ranges(r.id))
                        if (range.index < 32) out.view_members |= 1u << range.index;
            }
        }
        {
            // Metal: [[texture]]/[[sampler]] numbered as the sampled textures and [[buffer]] as the uniform buffers, each
            // in binding order (render/shaders/compile_shaders.py's metal_bindings).
            spirv_cross::CompilerMSL msl(out.spv);
            const spirv_cross::ShaderResources res = msl.get_shader_resources();
            u32 slot = 0;
            for (const auto& [binding, id] : by_binding(msl, res.sampled_images)) msl.set_decoration(id, spv::DecorationBinding, slot++);
            slot = 0;
            for (const auto& [binding, id] : by_binding(msl, res.uniform_buffers)) msl.set_decoration(id, spv::DecorationBinding, slot++);
            spirv_cross::CompilerMSL::Options mo = msl.get_msl_options();
            mo.set_msl_version(2, 0);
            mo.enable_decoration_binding = true;
            msl.set_msl_options(mo);
            out.msl = msl.compile();
        }
        {
            spirv_cross::CompilerGLSL es(out.spv);
            spirv_cross::CompilerGLSL::Options eo = es.get_common_options();
            eo.es = true;
            eo.version = 300;
            if (stage == ShaderStage::Vertex) {
                eo.vertex.flip_vert_y = true;
                eo.vertex.fixup_clipspace = true;
            }
            es.set_common_options(eo);
            const spirv_cross::ShaderResources res = es.get_shader_resources();
            std::string blocks, samplers;
            for (const auto& [binding, id] : by_binding(es, res.uniform_buffers)) {
                if (binding >= out.uniform_buffers) break;
                if (!blocks.empty()) blocks += ',';
                blocks += es.get_name(es.get_type_from_variable(id).self);
            }
            for (const auto& [binding, id] : by_binding(es, res.sampled_images)) {
                if (binding >= out.samplers) break;
                if (!samplers.empty()) samplers += ',';
                samplers += es.get_name(id);
            }
            out.gles = es.compile();
            if (size_t p = out.gles.find("precision mediump float;"); p != std::string::npos)
                out.gles.replace(p, 24, "precision highp float;");
            out.gles_blocks = std::move(blocks);
            out.gles_samplers = std::move(samplers);
        }
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}

#else

bool shader_compiler_available() { return false; }

CompiledShader compile_glsl(std::string_view, std::string_view, ShaderStage, std::string_view) {
    CompiledShader out;
    out.error = "this build has no shader compiler";
    return out;
}

#endif

} // namespace gt3r::render
