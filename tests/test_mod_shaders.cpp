// Shader mods (render/mod_shaders.h, render/shader_compiler.h): a pass's GLSL compiled to SPIR-V, MSL and GLSL ES, the
// compiler's messages numbered as the file is, and the mods' scan reading [shader] and [shader.parameters]. No GPU and no
// disc needed.

#include "test_framework.h"

#include "base/file.h"
#include "render/gpu_context.h"
#include "render/mod_shader_source.h"
#include "render/view3d.h"
#include "vfs/vfs.h"

#include <cstdio>
#include <filesystem>
#include <string>

#if GT3R_SHADER_MODS
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#endif

using namespace gt3r;
using namespace gt3r::render;
using namespace gt3r::test;

#define CHECK_NOTE(cond, message) CHECK(note((cond), (message)))

namespace {

// The test's condition, its message printed when it fails.
bool note(bool ok, const std::string& message) {
    if (!ok) std::printf("    %s\n", message.c_str());
    return ok;
}

bool write_text(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    return write_host_file(p.generic_string(), ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

constexpr const char* kPass = R"(// a pass
void main() {
    vec3 c = gt_input(gt_uv).rgb;
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = mix(vec3(l), c, saturation) + 0.01 * sin(gt_time) * float(gt_frame & 1);
    c += 0.001 * (gt_scene_texel(ivec2(gt_uv * gt_resolution)).rgb + gt_scene(gt_uv).rgb) * gt_texel_size.x;
    gt_out = vec4(c, 1.0);
}
)";

#if GT3R_SHADER_MODS
// The GLSL ES as OpenGL ES 3.0 would take it: compiled by glslang as #version 300 es (no Vulkan rules).
bool gles_compiles(const std::string& source, bool vertex, std::string* log) {
    const EShLanguage lang = vertex ? EShLangVertex : EShLangFragment;
    glslang::TShader shader(lang);
    const char* text = source.c_str();
    shader.setStrings(&text, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientNone, 0);
    const bool ok = shader.parse(GetDefaultResources(), 300, EEsProfile, false, false, EShMsgDefault);
    if (!ok && log) *log = shader.getInfoLog();
    return ok;
}
#endif

} // namespace

TEST(mod_shader_menu_cars_keep_their_mask) {
    DrawOptions o;
    CHECK(o.allows_mod_shaders());
    o.clear[3] = 0;
    CHECK(!o.allows_mod_shaders());
    o.mod_shaders = DrawOptions::ShaderMods::MenuCar;
    o.composite_alpha = 0.5f;
    CHECK(o.allows_mod_shaders()); // fading over a page
    o.clear[3] = o.composite_alpha = 1;
    o.transmission = o.repeated = true;
    CHECK(o.allows_mod_shaders()); // a showroom's jittered passes
    o.mod_shaders = DrawOptions::ShaderMods::Opaque;
    CHECK(!o.allows_mod_shaders());
    o.transmission = o.repeated = false;
    o.mod_shaders = DrawOptions::ShaderMods::Off;
    CHECK(!o.allows_mod_shaders()); // additive floor mirror

    // A mod can ignore the scene and return early with opaque alpha. The final
    // pass must still read the original picture for the car's mask.
    if (!shader_compiler_available()) return;
    const CompiledShader c = compile_glsl(mod_shader_prelude({}),
        "void main() { gt_out = vec4(1.0); if (gt_uv.x < 0.5) return; gt_out.rgb = gt_input(gt_uv).rgb; }",
        ShaderStage::Fragment, "overlay.glsl");
    CHECK_NOTE(c.ok(), c.error);
    CHECK(c.msl.find("[[texture(1)]]") != std::string::npos);
#if GT3R_SHADER_MODS
    std::string log;
    CHECK_NOTE(gles_compiles(c.gles, false, &log), log);
#endif
}

TEST(mod_shader_compiles_for_every_backend) {
    if (!shader_compiler_available()) SKIP("built without GT3R_SHADER_MODS");
    const CompiledShader c = compile_glsl(mod_shader_prelude({{"saturation", 1.2f}}), mod_shader_body(kPass),
                                          ShaderStage::Fragment, "pass.glsl");
    CHECK(note(c.ok(), c.error.c_str()));
    if (!(c.ok())) return;
    CHECK(c.spv[0] == 0x07230203u); // (SPIR-V's magic number)
    CHECK(c.samplers == 2u);
    CHECK(c.uniform_buffers == 1u);
    // Metal: SDL_GPU's entry point and slots.
    CHECK(c.msl.find("main0") != std::string::npos);
    CHECK(c.msl.find("[[texture(0)]]") != std::string::npos);
    CHECK(c.msl.find("[[texture(1)]]") != std::string::npos);
    CHECK(c.msl.find("[[buffer(0)]]") != std::string::npos);
    // OpenGL ES: its block and samplers by name in slot order, high precision.
    CHECK(c.gles_blocks == std::string("GtModUniforms"));
    CHECK(c.gles_samplers == std::string("gt_input_tex,gt_scene_tex"));
    CHECK(c.gles.find("#version 300 es") == 0);
    CHECK(c.gles.find("precision highp float;") != std::string::npos);
    CHECK(c.gles.find("mediump float;") == std::string::npos);
#if GT3R_SHADER_MODS
    std::string log;
    CHECK_NOTE(gles_compiles(c.gles, false, &log), log.c_str());
#endif
    // The code() view hands create_shader the same bytes.
    const ShaderCode code = c.code();
    CHECK(code.spv_size == c.spv.size() * 4);
    CHECK(std::string(code.gles_samplers) == c.gles_samplers);
}

TEST(mod_shader_messages_number_the_files_lines) {
    if (!shader_compiler_available()) SKIP("built without GT3R_SHADER_MODS");
    // (the missing semicolon is found on line 3)
    const CompiledShader c = compile_glsl(mod_shader_prelude({}), mod_shader_body("void main() {\n    vec3 c = vec3(1.0)\n    gt_out = vec4(c, 1.0);\n}\n"),
                                          ShaderStage::Fragment, "bad.glsl");
    CHECK(!c.ok());
    CHECK_NOTE(c.error.find("bad.glsl:3:") != std::string::npos, c.error.c_str());
    CHECK(c.error.find("compilation errors") == std::string::npos);
    // A parameter the mod does not give is an unknown name.
    const CompiledShader d = compile_glsl(mod_shader_prelude({}), mod_shader_body(kPass), ShaderStage::Fragment, "p.glsl");
    CHECK(!d.ok());
    CHECK(d.error.find("saturation") != std::string::npos);
    // Storage buffers are not bound.
    const CompiledShader e = compile_glsl(mod_shader_prelude({}),
                                          "layout(set = 2, binding = 2) buffer B { vec4 v[]; };\nvoid main() { gt_out = v[0]; }\n",
                                          ShaderStage::Fragment, "ssbo.glsl");
    CHECK(!e.ok());
}

TEST(mod_shader_body_keeps_its_line_numbers) {
    const std::string body = mod_shader_body("\xEF\xBB\xBF#version 450\nvoid main() {}\n");
    CHECK(body.find("#version") == std::string::npos);
    CHECK(body.substr(body.find('\n') + 1) == std::string("void main() {}\n"));
    CHECK(mod_shader_body("// a comment\n  # version 330\n") == std::string("// a comment\n               \n"));
    // Only first: a #version further down stays (and does not compile).
    CHECK(mod_shader_body("void main() {}\n#version 450\n").find("#version") != std::string::npos);
    if (!shader_compiler_available()) return;
    const CompiledShader c = compile_glsl(mod_shader_prelude({}), mod_shader_body("#version 450\nvoid main() { gt_out = vec4(1.0); }\n"),
                                          ShaderStage::Fragment, "v.glsl");
    CHECK_NOTE(c.ok(), c.error.c_str());
}

TEST(mod_shader_parameter_names) {
    CHECK(mod_shader_param_name_ok("strength"));
    CHECK(mod_shader_param_name_ok("_x2"));
    CHECK(!mod_shader_param_name_ok(""));
    CHECK(!mod_shader_param_name_ok("2x"));
    CHECK(!mod_shader_param_name_ok("a-b"));
    CHECK(!mod_shader_param_name_ok("gt_time"));
    CHECK(!mod_shader_param_name_ok("GL_x"));
    CHECK(!mod_shader_param_name_ok(std::string(65, 'a')));
    // Each one names its uniform: the 6th the second vec4's y.
    ModShaderParams p;
    for (int i = 0; i < 6; ++i) p.push_back({"p" + std::to_string(i), float(i)});
    CHECK(mod_shader_prelude(p).find("#define p5 (gt_params_[1].y)") != std::string::npos);
}

TEST(mod_shader_scan_reads_shader_sections) {
    const std::filesystem::path mods = temp_dir("mod_shader_scan");
    // Its passes in the order it lists them (a comment after the list), its parameters; bad ones left out.
    write_text(mods / "look" / "mod.ini",
               "[mod]\nname = Look\npriority = 5\n[shader]\npasses = b.glsl, a.glsl, missing.glsl, ../x.glsl ; two\n"
               "[shader.parameters]\nstrength = 0.5 ; half\ngt_time = 1\nbad name = 2\nnot_a_number = x\n");
    write_text(mods / "look" / "shaders" / "a.glsl", "void main() { gt_out = vec4(strength); }\n");
    write_text(mods / "look" / "shaders" / "b.glsl", "void main() { gt_out = gt_input(gt_uv); }\n");
    write_text(mods / "look" / "shaders" / "unused.glsl", "void main() {}\n");
    // No list: every shaders/*.glsl by name. Without a mod.ini too.
    write_text(mods / "early" / "mod.ini", "[mod]\nname = Early\n");
    write_text(mods / "early" / "shaders" / "z.glsl", "void main() { gt_out = vec4(0.0); }\n");
    write_text(mods / "early" / "shaders" / "m.GLSL", "void main() { gt_out = vec4(0.0); }\n");
    write_text(mods / "early" / "shaders" / "notes.txt", "not a pass\n");
    write_text(mods / "bare" / "shaders" / "only.glsl", "void main() { gt_out = vec4(0.0); }\n");
    // An empty list: none drawn.
    write_text(mods / "none" / "mod.ini", "[mod]\nname = None\n[shader]\npasses =\n");
    write_text(mods / "none" / "shaders" / "x.glsl", "void main() {}\n");

    Vfs vfs(nullptr);
    vfs.scan_mods(mods.generic_string(), nullptr);
    const ModInfo* look = nullptr;
    for (const ModInfo& m : vfs.mods())
        if (m.id == "look") look = &m;
    CHECK(look != nullptr);
    if (!(look != nullptr)) return;
    CHECK(look->shaders.size() == size_t(2));
    if (!(look->shaders.size() == size_t(2))) return;
    CHECK(look->shaders[0].ends_with("/shaders/b.glsl"));
    CHECK(look->shaders[1].ends_with("/shaders/a.glsl"));
    CHECK(look->shader_params.size() == size_t(1));
    if (!(look->shader_params.size() == size_t(1))) return;
    CHECK(look->shader_params[0].first == std::string("strength"));
    CHECK(look->shader_params[0].second == 0.5f);

    // Lowest priority first, each mod's own order.
    std::vector<ModShaderPass> passes = vfs.shader_passes();
    CHECK(passes.size() == size_t(5));
    if (!(passes.size() == size_t(5))) return;
    CHECK(passes[0].path.ends_with("bare/shaders/only.glsl"));
    CHECK(passes[1].path.ends_with("early/shaders/m.GLSL"));
    CHECK(passes[2].path.ends_with("early/shaders/z.glsl"));
    CHECK(passes[3].mod == std::string("Look"));
    CHECK(passes[3].path.ends_with("look/shaders/b.glsl"));
    CHECK(passes[4].params.size() == size_t(1));

    // A mod turned off draws none.
    vfs.set_mod_enabled("early", false);
    CHECK(vfs.shader_passes().size() == size_t(3));

    if (!shader_compiler_available()) return;
    for (const ModShaderPass& p : vfs.shader_passes()) {
        const CompiledShader c = compile_mod_pass(p);
        CHECK_NOTE(c.ok(), (p.path + ": " + c.error).c_str());
    }
    CHECK(!compile_mod_pass({"x", (mods / "nowhere.glsl").generic_string(), {}}).ok());
}

#ifdef GT3R_SOURCE_DIR
TEST(mod_shader_examples_compile) {
    if (!shader_compiler_available()) SKIP("built without GT3R_SHADER_MODS");
    const std::string examples = std::string(GT3R_SOURCE_DIR) + "/examples/mods";
    Vfs vfs(nullptr);
    vfs.scan_mods(examples, nullptr);
    const std::vector<ModShaderPass> passes = vfs.shader_passes();
    CHECK(passes.size() >= 3);
    for (const ModShaderPass& p : passes) {
        const CompiledShader c = compile_mod_pass(p);
        CHECK_NOTE(c.ok(), (p.path + ": " + c.error).c_str());
#if GT3R_SHADER_MODS
        std::string log;
        CHECK_NOTE(c.ok() && gles_compiles(c.gles, false, &log), (p.path + ": " + log).c_str());
#endif
    }
}
#endif
