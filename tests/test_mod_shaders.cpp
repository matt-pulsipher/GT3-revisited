// Shader mods (render/mod_shaders.h, render/shader_compiler.h): a pass's GLSL compiled to SPIR-V, MSL and GLSL ES, the
// compiler's messages numbered as the file is, and the mods' scan reading [shader] and [shader.parameters].
// No disc needed. GT3R_TEST_GPU=1 also checks depth values on a GPU.

#include "test_framework.h"
#include "text_file.h"

#include "base/file.h"
#include "render/gpu_context.h"
#include "render/mod_shader_source.h"
#include "render/test_models.h"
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

using test::write_text;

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

#if GT3R_SHADER_MODS
TEST(mod_shader_gles_clip_control) {
    auto v = compile_glsl("#version 450\nvoid main() { gl_Position = vec4(0,0,0,1); }", "", ShaderStage::Vertex, "test");
    CHECK_NOTE(v.ok(), v.error);
    CHECK(gles::remove_depth_fixup(v.gles));
    std::string log;
    CHECK_NOTE(gles_compiles(v.gles, true, &log), log);
}
#endif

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

TEST(mod_shader_depth_reflects_only_active_samples) {
    if (!shader_compiler_available()) SKIP("built without GT3R_SHADER_MODS");
    auto compile = [](const char* body) {
        auto c = compile_glsl(mod_shader_prelude({}), body, ShaderStage::Fragment, "depth.glsl");
        CHECK_NOTE(c.ok(), c.error.c_str());
#if GT3R_SHADER_MODS
        std::string log;
        CHECK_NOTE(gles_compiles(c.gles, false, &log), log.c_str());
#endif
        return c;
    };
    const auto unused = compile(R"(
        float unused() { return gt_depth(gt_uv); }
        void main() { gt_out = gt_input(gt_uv); } // gt_depth_raw(gt_uv)
    )");
    // The menu mask wrapper always reads the original scene in slot 1.
    CHECK(unused.samplers == 2);
    CHECK(unused.view_members == 0);
    const auto inputs = compile(R"(
        mat4 unused_inverse() { return gt_inverse_view_projection; }
        void main() { gt_out = vec4(gt_speed_kmh, gt_brake, gt_motion_vector(gt_uv)); }
    )");
    CHECK(inputs.view_members == (ModShaders::Speed | ModShaders::Brake));
    CHECK(inputs.uniform_buffers == 2);
    CHECK(compile("void main() { gt_out = vec4(float(gt_is_menu)); }").view_members == ModShaders::Mode);
    CHECK(compile("void main() { gt_out = gt_inverse_view_projection[0]; }").view_members == ModShaders::Inverse);
    CHECK(inputs.samplers == 8);
    CHECK(inputs.active_samplers == ((1u << 1) | (1u << 7)));
    CHECK(compile("void main() { gt_out = vec4(float(gt_has_masks || gt_has_history)); }").samplers == 2);
    CHECK(compile("void main() { gt_out = vec4(float(gt_has_depth)); }").samplers == 2);
    const auto depth = compile(R"(
        #define READ_Z(uv) gt_depth(uv)
        float distance_at(vec2 uv) { return READ_Z(uv); }
        void main() { gt_out = vec4(distance_at(gt_uv)); }
    )");
    CHECK(depth.samplers == 3);
    CHECK(depth.gles_samplers == "gt_input_tex,gt_scene_tex,gt_depth_tex");
    CHECK(depth.gles.find("highp sampler2D gt_depth_tex") != std::string::npos);
    CHECK(depth.msl.find("[[texture(2)]]") != std::string::npos);
    CHECK(compile("void main() { gt_out = vec4(gt_depth_raw(gt_uv)); }").samplers == 3);
}

TEST(mod_shader_gpu_depth) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0)) SKIP("needs GT3R_TEST_GPU");
    if (!shader_compiler_available()) SKIP("built without GT3R_SHADER_MODS");
    const auto dir = temp_dir("shader_depth");
    CHECK(write_text(dir / "depth.glsl", R"(
        void main() {
            gt_out = vec4(gt_depth(gt_uv) / 8.0, gt_depth_raw(gt_uv), float(gt_has_depth), 1.0);
        }
    )"));
    CHECK(write_text(dir / "check.glsl", R"(
        void main() {
            gt_out = gt_input(gt_uv);
            if (abs(gt_out.g - gt_depth_raw(gt_uv)) > 0.005) gt_out = vec4(0.0);
        }
    )"));
    CHECK(write_text(dir / "copy.glsl", "void main() { gt_out = gt_input(gt_uv); }"));
    const ModShaderPass depth{"test", (dir / "depth.glsl").string(), {}};
    const ModShaderPass verify{"test", (dir / "check.glsl").string(), {}};
    const ModShaderPass copy{"test", (dir / "copy.glsl").string(), {}};
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    constexpr int width = 160, height = 120;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Shader depth test", width, height, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE),
        SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.stencil = true;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx);
    if (!ctx) return;
    auto load = [&](std::vector<ModShaderPass> passes) {
        ctx->set_mod_shaders(std::move(passes));
        auto& mods = *ctx->mod_shaders();
        const auto end = SDL_GetTicks() + 10000;
        while (!mods.ready() && mods.errors().empty() && SDL_GetTicks() < end) SDL_Delay(1);
        CHECK(mods.ready());
        CHECK(mods.errors().empty());
        return mods.needs_depth();
    };
    CHECK(load({depth, copy, verify}));
    ctx->set_render_ceiling(1.0f);
    ctx->set_render_scale(0.75f);
    scene::Model geometry;
    auto& mesh = geometry.meshes.emplace_back();
    append_box(mesh, 0, 0, 0, 1, 1, 1, 0xffffffffu);
    auto& prim = mesh.primitives.emplace_back();
    prim.index_count = u32(mesh.indices.size());
    prim.flags = scene::kUnlit;
    geometry.compute_bounds();
    GpuModel model(*ctx, geometry);
    CHECK(model.valid());
    std::vector<DrawItem> items(1);
    items[0].model = &model;
    DrawOptions opt;
    opt.offscreen_far = 0; // particle depth culling must not affect the mod pass
    const Vec3 eye{0, 0, 5};
    const Mat4 camera = look_at(eye, {}, {0, 1, 0});
    const Mat4 projection = perspective(0.8f, float(width) / height, 1, 100);
    SDL_Renderer* renderer = ctx->renderer2d();
    View3D view(*ctx);
    auto draw = [&] {
        SDL_PumpEvents();
        CHECK(SDL_RenderClear(renderer));
        view.draw(renderer, {0, 0, width, height}, camera, projection, eye, items, opt);
        CHECK(SDL_RenderPresent(renderer));
        ctx->frame_presented();
        std::vector<u32> pixels;
        int w = 0, h = 0;
        const bool ok = view.read_picture(pixels, w, h) && w == 120 && h == 90;
        CHECK(ok);
        if (!ok) return;
        // Front face four units away. Linear 4/8, reversed Z = 24/99, depth available.
        const u32 center = pixels[(h / 2) * w + w / 2];
        CHECK(std::abs(int(center & 255) - 128) <= 2);
        CHECK(std::abs(int((center >> 8) & 255) - 62) <= 2);
        CHECK(((center >> 16) & 255) == 255);
        // At the far plane the effect writes magenta. On a menu car the final pass must
        // restore the black clear there so the page shows through.
        CHECK((pixels[0] & 0xffffff) == (opt.transmission ? 0u : 0xff00ffu));
    };
    draw();
    CHECK(write_text(dir / "context.glsl", R"(
        void main() {
            gt_out = gt_input(gt_uv);
            if (!gt_is_replay || !gt_has_car || gt_track_id != 0xfedcba98u ||
                gt_speed_kmh != 120.0 || gt_brake != 0.5 || gt_camera_position.z != 5.0 ||
                gt_car_position.x != 3.0 || abs((gt_view_matrix * vec4(gt_camera_position, 1)).z) > 0.001)
                gt_out = vec4(0);
        }
    )"));
    opt.shader_game.emplace();
    opt.shader_game->mode = 2;
    opt.shader_game->has_car = 1;
    opt.shader_game->track = 0xfedcba98u;
    opt.shader_game->speed = 120;
    opt.shader_game->brake = 0.5f;
    opt.shader_game->car = translate({3, 0, 0});
    CHECK(load({depth, {"test", (dir / "context.glsl").string(), {}}}));
    draw();
    opt.shader_game.emplace();
    CHECK(write_text(dir / "history.glsl", R"(
        void main() {
            gt_out = gt_input(gt_uv);
            if (gt_has_history != (gt_brake > 0.0) || gt_has_previous_scene != gt_has_history ||
                (gt_has_history && abs(gt_history(gt_uv).b - gt_input(gt_uv).b) > 0.01) ||
                (gt_has_previous_scene && abs(gt_previous_scene(gt_uv).r - gt_scene(gt_uv).r) > 0.01))
                gt_out = vec4(0);
        }
    )"));
    const ModShaderPass history{"test", (dir / "history.glsl").string(), {}};
    CHECK(!load({history})); // higher bindings do not request depth
    CHECK(load({depth, history}));
    draw();
    opt.shader_game->brake = 1;
    draw();
    ++opt.shader_cut;
    opt.shader_game->brake = 0;
    draw();
    CHECK(write_text(dir / "adapt.glsl", R"(
        void main() { gt_out = gt_state() + vec4(0.25); }
    )"));
    CHECK(write_text(dir / "read.glsl", R"(
        void main() {
            gt_out = gt_input(gt_uv);
            if (!gt_has_state || abs(gt_state().a - gt_brake) > 0.01) gt_out = vec4(0);
        }
    )"));
    ModShaderPass adapt{"test", (dir / "adapt.glsl").string(), {}};
    adapt.state = true;
    CHECK(!load({adapt, copy}));
    CHECK(!ctx->mod_shaders()->needs_continuity());
    CHECK(ctx->mod_shaders()->view_inputs() == 0);
    CHECK(load({adapt, depth, {"test", (dir / "read.glsl").string(), {}}}));
    for (float expected : {0.25f, 0.5f, 0.75f}) {
        opt.shader_game->brake = expected;
        draw();
    }
    ++opt.shader_cut;
    opt.shader_game->brake = 0.25f;
    draw();
    auto small = copy;
    small.divisor = 4;
    CHECK(load({depth, small, copy}));
    draw(); // 120x90 -> 30x23 -> 120x90, with a larger backing texture
    CHECK(load({depth, copy, verify}));
    // A depth effect that writes opaque alpha must leave the menu background transparent.
    opt.mod_shaders = DrawOptions::ShaderMods::MenuCar;
    opt.clear[0] = opt.clear[1] = opt.clear[2] = 0;
    opt.transmission = opt.repeated = true;
    draw();
    opt.mod_shaders = DrawOptions::ShaderMods::Opaque;
    opt.transmission = opt.repeated = false;
    opt.glow.on = true;
    opt.glow.gain = 0.5f;
    opt.glow.radius = 0.01f;
    draw();
    ctx->set_msaa(4);
    draw();
    if (ctx->cinema_supported()) {
        ctx->prepare_cinema();
        const auto end = SDL_GetTicks() + 120000;
        while (!ctx->cinema_ready() && SDL_GetTicks() < end) SDL_Delay(1);
        CHECK(ctx->cinema_ready());
        if (!ctx->cinema_ready()) return;
        CHECK(write_text(dir / "surface.glsl", R"(
            void main() {
                gt_out = gt_input(gt_uv);
                if (!gt_has_masks || !gt_has_normals || !gt_has_motion_vectors ||
                    (gt_depth_raw(gt_uv) > 0.0 && (gt_car_mask(gt_uv) != 1.0 ||
                     gt_road_mask(gt_uv) + gt_scenery_mask(gt_uv) != 0.0 ||
                     length(gt_normal(gt_uv)) < 0.95 || length(gt_motion_vector(gt_uv)) > 0.3)) ||
                    (gt_depth_raw(gt_uv) == 0.0 && gt_sky_mask(gt_uv) != 1.0)) gt_out = vec4(0);
            }
        )"));
        items[0].cinema_class = 3;
        CHECK(load({depth, {"test", (dir / "surface.glsl").string(), {}}}));
        CHECK(ctx->mod_shaders()->needs_surfaces());
        draw(); // standalone geometry pass, no Cinema colour effects
        opt.cinema.tier1 = true;
        draw(); // bloom without built-in geometry effects
        opt.cinema = {};
        opt.cinema.tier2 = true;
        draw();
    }
    CHECK(load({depth, copy, verify}));
    // Switching away from Cinema must use fresh scene depth, including for a redisplayed photo.
    opt.cinema = {};
    opt.accumulate = DrawOptions::Accumulate::Add;
    draw();
    opt.accumulate = DrawOptions::Accumulate::Show;
    draw();
    CHECK(!load({copy}));
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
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
               "[mod]\nname = Look\npriority = 5\n[shader]\nstate = adapt.glsl\npasses = b.glsl, a.glsl, missing.glsl, ../x.glsl ; two\n"
               "[shader.scale]\nb.glsl = 0.25\na.glsl = -1\n[shader.parameters]\nstrength = 0.5 ; half\ngt_time = 1\nbad name = 2\nnot_a_number = x\n");
    write_text(mods / "look" / "shaders" / "a.glsl", "void main() { gt_out = vec4(strength); }\n");
    write_text(mods / "look" / "shaders" / "b.glsl", "void main() { gt_out = gt_input(gt_uv); }\n");
    write_text(mods / "look" / "shaders" / "unused.glsl", "void main() {}\n");
    // No list: every shaders/*.glsl by name. Without a mod.ini too.
    write_text(mods / "early" / "mod.ini", "[mod]\nname = Early\n");
    write_text(mods / "early" / "shaders" / "z.glsl", "void main() { gt_out = vec4(0.0); }\n");
    write_text(mods / "early" / "shaders" / "m.GLSL", "void main() { gt_out = vec4(0.0); }\n");
    write_text(mods / "early" / "shaders" / "notes.txt", "not a pass\n");
    write_text(mods / "bare" / "shaders" / "only.glsl", "void main() { gt_out = vec4(0.0); }\n");
    write_text(mods / "look" / "shaders" / "adapt.glsl", "void main() { gt_out = gt_state(); }");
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
    CHECK(passes.size() == size_t(6));
    if (!(passes.size() == size_t(6))) return;
    CHECK(passes[0].path.ends_with("bare/shaders/only.glsl"));
    CHECK(passes[1].path.ends_with("early/shaders/m.GLSL"));
    CHECK(passes[2].path.ends_with("early/shaders/z.glsl"));
    CHECK(passes[3].state && passes[3].path.ends_with("look/shaders/adapt.glsl"));
    CHECK(passes[4].divisor == 4);
    CHECK(passes[5].divisor == 1);
    CHECK(passes[4].mod == std::string("Look"));
    CHECK(passes[4].path.ends_with("look/shaders/b.glsl"));
    CHECK(passes[5].params.size() == size_t(1));

    // A mod turned off draws none.
    vfs.set_mod_enabled("early", false);
    CHECK(vfs.shader_passes().size() == size_t(4));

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
