// Optional, no disc. Run with GT3R_TEST_GPU=1 (or debug for SDL's GPU checks).
#include "render/gamma_pass.h"
#include "render/screen_batch.h"
#include "render/test_models.h"
#include "render/view3d.h"
#include "render/warm_keys.h"
#include "test_framework.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

using namespace gt3r;
using namespace gt3r::render;

TEST(render_gpu_cinema_spray) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.vsync = false;

    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->cinema_supported());
    if (!ctx || !ctx->cinema_supported()) return;
    ctx->prepare_cinema();
    const Uint64 start = SDL_GetTicks();
    while (!ctx->cinema_ready() && SDL_GetTicks() - start < 120000) SDL_Delay(5);
    CHECK(ctx->cinema_ready());
    if (!ctx->cinema_ready()) return;

    const auto scene = make_test_model(0);
    GpuModel model(*ctx, scene);
    CHECK(model.valid());
    if (!model.valid()) return;
    OrbitCamera camera;
    camera.frame(scene.bounds_min, scene.bounds_max);
    std::vector<DrawItem> items(1);
    items[0].model = &model;
    items[0].transform = Mat4::identity();

    // A wheel must actually throw spray to run the grid's compute shaders.
    CinemaFluidFrame spray;
    spray.car_count = spray.wheel_count = 1;
    spray.wheels[0].intensity = 1.0f;
    spray.wheels[0].spin_speed = 25.0f;
    spray.sim_dt = 1.0f / 60.0f;
    spray.has_focus = true;
    std::vector<CinemaLight> lights(1);
    lights[0].pos = {0, 1, 0};
    DrawOptions options;
    auto& c = options.cinema;
    c.tier1 = c.tier2 = c.tier3 = c.tier4 = true;
    c.lights = &lights;
    // Keep the reference frame and the later frames identical except for the spray.
    c.auto_exposure = c.motion_blur = false;

    // Same internal size, with both cycled and reused targets. Leave several frames in flight.
    SDL_Renderer* renderer = ctx->renderer2d();
    for (float scale : {1.0f, 2.0f}) {
        ctx->set_render_ceiling(scale);
        ctx->set_render_scale(scale);
        View3D view(*ctx);
        std::vector<u32> dry, wet;
        int w = 0, h = 0;
        for (int i = 0; i < 5; ++i) {
            c.fluid = i == 0 ? nullptr : &spray;
            SDL_PumpEvents();
            CHECK(SDL_RenderClear(renderer));
            view.draw(renderer, {0, 0, 320 / scale, 180 / scale}, camera, items, options);
            CHECK(SDL_RenderPresent(renderer));
            ctx->frame_presented();
            if (i == 0) CHECK(view.read_picture(dry, w, h));
        }
        CHECK(view.read_picture(wet, w, h));
        CHECK(w == 320 && h == 180 && wet.size() == 320 * 180);
        CHECK(std::any_of(wet.begin(), wet.end(), [&](u32 p) { return p != wet.front(); }));
        CHECK(dry.size() == wet.size() && dry != wet);
    }
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}

// #946: Full lighting used to put the car's lighting and shadow back over GT3's dust.
// Use a flat puff so its contribution to the final picture is known exactly.
TEST(render_gpu_cinema_smoke) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Smoke test", 160, 90, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->cinema_supported());
    if (!ctx || !ctx->cinema_supported()) return;
    ctx->prepare_cinema();
    const Uint64 start = SDL_GetTicks();
    while (!ctx->cinema_ready() && SDL_GetTicks() - start < 120000) SDL_Delay(5);
    CHECK(ctx->cinema_ready());
    if (!ctx->cinema_ready()) return;

    auto panel = [](u32 color, u32 flags) {
        scene::Model scene;
        auto& mesh = scene.meshes.emplace_back();
        for (int i = 0; i < 4; ++i) {
            auto& v = mesh.vertices.emplace_back();
            v.pos[0] = (i & 1) ? 1.0f : -1.0f;
            v.pos[1] = (i & 2) ? 1.0f : -1.0f;
            v.normal[2] = 1;
            v.color = color;
        }
        mesh.indices = {0, 1, 2, 2, 1, 3};
        auto& prim = mesh.primitives.emplace_back();
        prim.index_count = 6;
        prim.flags = scene::kUnlit | scene::kDoubleSided | flags;
        scene.compute_bounds();
        return scene;
    };
    GpuModel car(*ctx, panel(0xff808080, 0));
    GpuModel dust(*ctx, panel(0xff383838, scene::kAlphaBlend | scene::kNoDepthWrite));
    GpuModel mist(*ctx, panel(0x80383838, scene::kAlphaBlend | scene::kNoDepthWrite));
    GpuModel spray(*ctx, panel(0x80383838, scene::kAdditive | scene::kNoDepthWrite));
    View3D view(*ctx);
    DrawOptions options;
    auto& c = options.cinema;
    c.tier1 = c.tier2 = c.tier3 = true;
    c.auto_exposure = c.motion_blur = false;
    const Vec3 eye{0, 0, 5};
    const Mat4 camera = look_at(eye, {0, 0, 0}, {0, 1, 0});
    const Mat4 projection = perspective(0.8f, 160.0f / 90, 0.1f, 6000.0f);
    auto draw = [&](GpuModel* puff, float z) {
        std::vector<DrawItem> items(1);
        items[0].model = &car;
        items[0].cinema_class = 3;
        if (puff) {
            auto& item = items.emplace_back();
            item.model = puff;
            item.late = item.helper = true;
            item.cinema_class = 4;
            item.transform = translate({0, 0, z});
        }
        auto* renderer = ctx->renderer2d();
        SDL_PumpEvents();
        CHECK(SDL_RenderClear(renderer));
        view.draw(renderer, {0, 0, 160, 90}, camera, projection, eye, items, options);
        CHECK(SDL_RenderPresent(renderer));
        ctx->frame_presented();
        std::vector<u32> pixels;
        int w = 0, h = 0;
        CHECK(view.read_picture(pixels, w, h));
        return pixels.empty() ? -1 : int(pixels[size_t(h / 2 * w + w / 2)] & 255);
    };
    const int clear = draw(nullptr, 0);
    CHECK(clear > 60);
    CHECK(draw(&dust, -1) == clear); // behind the car
    CHECK(draw(&dust, 1) == 56);
    CHECK(std::abs(draw(&mist, 1) - (clear + 56) / 2) <= 1);
    CHECK(std::abs(draw(&spray, 1) - std::min(255, clear + 28)) <= 1); // Route 5
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}

// #850: a road in shade loses its sun highlight. A bridge at the same XZ keeps it.
TEST(render_gpu_cinema_road_sun) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Road sun test", 160, 90, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->cinema_supported());
    if (!ctx || !ctx->cinema_supported()) return;
    ctx->prepare_cinema();
    const Uint64 start = SDL_GetTicks();
    while (!ctx->cinema_ready() && SDL_GetTicks() - start < 120000) SDL_Delay(5);
    CHECK(ctx->cinema_ready());
    if (!ctx->cinema_ready()) return;

    scene::Model scene;
    auto& mesh = scene.meshes.emplace_back();
    for (int i = 0; i < 4; ++i) {
        auto& v = mesh.vertices.emplace_back();
        v.pos[0] = (i & 1) ? 8.0f : -8.0f;
        v.pos[2] = (i & 2) ? -8.0f : 8.0f;
        v.normal[1] = 1;
        v.color = 0xff303030;
    }
    mesh.indices = {0, 1, 2, 2, 1, 3};
    auto& prim = mesh.primitives.emplace_back();
    prim.index_count = 6;
    prim.flags = scene::kUnlit | scene::kDoubleSided;
    scene.compute_bounds();
    GpuModel road(*ctx, scene);
    std::vector<DrawItem> items(1);
    items[0].model = &road;
    DrawOptions options;
    options.light_dir = normalize(Vec3{0, 1, -5});
    auto& c = options.cinema;
    c.tier1 = c.tier2 = c.tier3 = true;
    c.auto_exposure = c.motion_blur = c.bloom = false;
    c.road_sun_x = c.road_sun_z = -8;
    SpriteTexture shade;
    const std::vector<u32> map(16 * 16, 0xff8000ff); // full coverage, height 0, no sun
    CHECK(shade.create(nullptr, ctx.get(), 16, 16, map.data()));
    View3D view(*ctx);
    auto draw = [&](float height, SDL_GPUTexture* mask) {
        const Vec3 eye{0, height + 1, 5};
        const Mat4 camera = look_at(eye, {0, height, 0}, {0, 1, 0});
        const Mat4 projection = perspective(0.8f, 160.0f / 90, 0.1f, 6000.0f);
        items[0].transform = translate({0, height, 0});
        c.road_sun = mask;
        auto* renderer = ctx->renderer2d();
        SDL_PumpEvents();
        CHECK(SDL_RenderClear(renderer));
        view.draw(renderer, {0, 0, 160, 90}, camera, projection, eye, items, options);
        CHECK(SDL_RenderPresent(renderer));
        ctx->frame_presented();
        std::vector<u32> pixels;
        int w = 0, h = 0;
        CHECK(view.read_picture(pixels, w, h));
        return pixels.empty() ? -1 : int(pixels[size_t(h / 2 * w + w / 2)] & 255);
    };
    const int lit = draw(0, nullptr);
    CHECK(draw(0, shade.gpu()) < lit - 5);
    const int deck = draw(5, nullptr);
    CHECK(std::abs(draw(5, shade.gpu()) - deck) <= 1);
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}

// Motion blur and the spray switched on in the middle of a view, whose targets are made with their first frame.
TEST(render_gpu_cinema_switched_on) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->cinema_supported());
    if (!ctx || !ctx->cinema_supported()) return;
    ctx->prepare_cinema();
    const Uint64 start = SDL_GetTicks();
    while (!ctx->cinema_ready() && SDL_GetTicks() - start < 300000) SDL_Delay(5);
    CHECK(ctx->cinema_ready());
    if (!ctx->cinema_ready()) return;

    const auto scene = make_test_model(0);
    GpuModel model(*ctx, scene);
    std::vector<DrawItem> items(1);
    items[0].model = &model;
    items[0].transform = Mat4::identity();
    CinemaFluidFrame spray;
    spray.car_count = spray.wheel_count = 1;
    spray.wheels[0].intensity = 1.0f;
    spray.wheels[0].spin_speed = 25.0f;
    spray.sim_dt = 1.0f / 60.0f;
    spray.has_focus = true;
    std::vector<CinemaLight> lights(1);
    lights[0].pos = {0, 1, 0};

    // Six frames of a turning camera; the option comes on with the fourth, or not at all.
    enum class On { Nothing, Blur, Spray };
    auto last_frame = [&](On on) {
        View3D view(*ctx);
        OrbitCamera camera;
        camera.frame(scene.bounds_min, scene.bounds_max);
        DrawOptions options;
        auto& c = options.cinema;
        c.tier1 = c.tier3 = true;
        c.auto_exposure = false;
        c.lights = &lights;
        c.fluid = &spray;
        for (int i = 0; i < 6; ++i) {
            camera.yaw += 0.05f;
            c.tier2 = on == On::Blur && i >= 3;
            c.gtao = c.bokeh_dof = false;
            c.tier4 = on == On::Spray && i >= 3;
            SDL_PumpEvents();
            CHECK(SDL_RenderClear(ctx->renderer2d()));
            view.draw(ctx->renderer2d(), {0, 0, 320, 180}, camera, items, options);
            CHECK(SDL_RenderPresent(ctx->renderer2d()));
            ctx->frame_presented();
        }
        std::vector<u32> out;
        int w = 0, h = 0;
        CHECK(view.read_picture(out, w, h));
        return out;
    };
    const auto plain = last_frame(On::Nothing);
    CHECK(plain.size() == 320 * 180 && plain == last_frame(On::Nothing));
    CHECK(last_frame(On::Blur) != plain);
    CHECK(last_frame(On::Spray) != plain);
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}

// A model made with prepare() gets its ray tracing tree as one made directly does (without it, it casts no traced shadow).
TEST(render_gpu_prepared_model_rt_tree) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->cinema_supported());
    if (!ctx || !ctx->cinema_supported()) return;

    const auto scene = make_test_model(0);
    for (bool on : {false, true}) {
        ctx->set_ray_tracing(on);
        const GpuModel direct(*ctx, scene);
        const GpuModel prepared(*ctx, GpuModel::prepare(*ctx, scene));
        for (const GpuModel* m : {&direct, &prepared}) {
            const Uint64 start = SDL_GetTicks();
            while (m->rt_blas_pending() && SDL_GetTicks() - start < 10000) SDL_Delay(1);
            CHECK((m->rt_blas() != nullptr) == on);
        }
    }
}

// The warm-up makes its whole list, however many threads share it: every key is there afterwards, and asking for it makes none.
// A context that goes while its list is being built stops it.
TEST(render_gpu_warm_up_makes_its_whole_list) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.vsync = false;
    for (bool finish : {false, true}) {
        auto ctx = GpuContext::create(window.get(), gpu);
        CHECK(ctx);
        if (!ctx) return;
        ctx->warm_pipelines();
        const WarmDevice device{.multisampled = ctx->msaa() > 1, .stencil = ctx->stencil(), .spin_copies = ctx->spin_copies(),
                                .half_samples = ctx->half_samples()};
        const std::vector<PipelineKey> keys = warm_keys(device);
        CHECK(ctx->warm_progress().total == int(keys.size()));
        if (!finish) continue; // (gone with most of the list left)
        const Uint64 start = SDL_GetTicks();
        while (!ctx->warm_progress().ready() && SDL_GetTicks() - start < 300000) SDL_Delay(1);
        CHECK(ctx->warm_progress().ready());
        const size_t made = ctx->pipeline_count();
        CHECK(made == keys.size());
        for (const PipelineKey& k : keys) CHECK(ctx->pipeline(k) != nullptr);
        CHECK(ctx->pipeline_count() == made);
        CHECK(ctx->warm_misses() == 0);
        PipelineKey wire;
        wire.lines = true; // debug wireframe is outside the list
        CHECK(ctx->pipeline(wire) != nullptr);
        CHECK(ctx->pipeline(wire) != nullptr);
        CHECK(ctx->warm_misses() == 1);
    }
}

// A still scene (GpuContext::set_scene_still) shows its last picture again only while everything it is drawn from is the
// same: each change alone draws it again, and what is shown is always the picture a new view draws of the same scene.
TEST(render_gpu_still_scene) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx);
    if (!ctx) return;

    const auto scene = make_test_model(0);
    GpuModel model(*ctx, scene), moving(*ctx, model);
    CHECK(moving.update_geometry(scene.meshes));
    CHECK(model.valid() && moving.valid());
    if (!model.valid() || !moving.valid()) return;
    OrbitCamera camera;
    camera.frame(scene.bounds_min, scene.bounds_max);

    SDL_Renderer* renderer = ctx->renderer2d();
    View3D view(*ctx);
    std::vector<DrawItem> items(2), cube_items(1);
    items[0].model = &model, items[1].model = &moving;
    items[1].transform = translate({0.5f, 0, 0});
    cube_items[0].model = &model;
    ItemLights lights;
    lights.count = 1;
    items[0].lights = &lights;
    std::vector<u16> nodes;
    ScreenBatch overlay;
    overlay.rect = {0, 0, 320, 180};
    const float faint[4] = {0.2f, 0.2f, 0.2f, 1};
    overlay.add_rect(nullptr, {10, 10, 50, 50}, faint);
    DrawOptions options, cube_options;
    options.gt3_lighting = true;
    options.overlay = &overlay;
    SDL_FRect rect{0, 0, 320, 180};
    std::vector<scene::Mesh> meshes = scene.meshes; // (written again each frame, as a course's moving nodes)
    bool still = true;
    u64 now = 1; // (set_scene_still's clock)
    auto draw = [&](View3D& v) {
        moving.update_geometry(meshes);
        v.begin_batch();
        options.env_cube = v.render_env_cube({0, 0, 0}, cube_items, cube_options, 32);
        items[1].texture = v.render_offscreen(0, 32, 32, camera.view(), camera.projection(1), camera.eye(), cube_items, cube_options);
        v.draw(renderer, rect, camera, items, options);
    };
    // One frame; true when it showed the last picture again.
    auto frame = [&] {
        SDL_PumpEvents();
        SDL_RenderClear(renderer);
        if (still) ctx->set_scene_still(now);
        draw(view);
        SDL_RenderPresent(renderer);
        ctx->frame_presented();
        return ctx->shown_again();
    };
    auto right = [&] { // the picture is the one a new view draws
        std::vector<u32> shown, fresh;
        int w = 0, h = 0, fw = 0, fh = 0;
        CHECK(view.read_picture(shown, w, h));
        const DrawOptions o = options;
        const std::vector<DrawItem> i = items;
        View3D other(*ctx);
        draw(other);
        CHECK(other.read_picture(fresh, fw, fh));
        options = o, items = i;
        SDL_RenderPresent(renderer);
        ctx->frame_presented();
        CHECK(w == fw && h == fh && shown == fresh);
    };
    auto settle = [&] {
        int drawn = 0;
        while (drawn < 5 && !frame()) ++drawn;
        CHECK(drawn < 5); // (the models' last contents are known from the second still frame, so a few are drawn first)
        for (int k = 0; k < 3; ++k) CHECK(frame());
        right();
    };
    // `change` alone: drawn, right, and still again after it.
    auto redrawn = [&](const char* what, auto&& change) {
        settle();
        while (!frame()) {}
        change();
        const bool again = frame();
        if (again) printf("  still after: %s\n", what);
        CHECK(!again);
        right();
    };
    settle();
    redrawn("camera", [&] { camera.yaw += 0.1f; });
    redrawn("transform", [&] { items[0].transform = translate({0, 0.1f, 0}); });
    redrawn("item", [&] { items[0].tint = 0.5f; });
    redrawn("items", [&] { items.push_back(items[0]), items.back().transform = translate({-1, 0, 0}); });
    redrawn("lights", [&] { lights.diffuse[0][1] = 1; });
    redrawn("node list", [&] { items[0].nodes = &nodes; });
    redrawn("nodes", [&] { nodes.push_back(0); });
    redrawn("no nodes", [&] { items[0].nodes = nullptr; });
    redrawn("overlay", [&] { overlay.verts[0].rgba[0] = 1; });
    redrawn("options", [&] { options.ambient = 0.9f; });
    redrawn("grade", [&] { options.post_grade.on = true, options.post_grade.saturation = 0.5f; });
    redrawn("geometry", [&] { meshes[0].vertices[0].pos[1] += 0.5f; });
    redrawn("mesh", [&] { meshes[0].transform[12] += 0.25f; });
    redrawn("mutable mesh", [&] { model.mutable_mesh(0)->transform.at(1, 3) += 0.25f; });
    redrawn("reflection", [&] { cube_items[0].tint = 0.2f; });
    if (const auto& t = model.textures(); !t.empty() && t[0].has_texture()) {
        const std::vector<u32> red(size_t(t[0].width) * t[0].height, 0xFF0000FFu);
        redrawn("texels", [&] { CHECK(model.update_textures({{0, &red}})); });
    }
    redrawn("view size", [&] { rect.w = 200; });
    redrawn("3D resolution", [&] { ctx->set_render_scale(0.5f); });
    redrawn("anisotropy", [&] { ctx->set_anisotropy(ctx->anisotropy() == 1 ? 4 : 1); });
    redrawn("MSAA", [&] { ctx->set_msaa(ctx->msaa() == 1 ? 4 : 1); });
    redrawn("GPU contents in doubt", [&] { note_gpu_change(); });
    redrawn("a frame without the view", [&] { ctx->frame_presented(); });
    redrawn("not still", [&] { still = false; });
    for (int k = 0; k < 3; ++k) CHECK(!frame()); // (never unless the game asks)
    still = true;
    // Pictures that move by themselves.
    options.keep_last = true;
    options.trail = 0.5f;
    for (int k = 0; k < 5; ++k) CHECK(!frame());
    options.trail = 0, options.dissolve = 0.5f;
    for (int k = 0; k < 5; ++k) CHECK(!frame());
    options.dissolve = 0;
    settle();
    // A change that nothing counts (a picture written behind the context's back): right again within kStillNs.
    {
        while (!frame()) {}
        SDL_GPUTexture* written = items[1].texture;
        CHECK(written != nullptr);
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(ctx->device());
        SDL_GPUColorTargetInfo clear{};
        clear.texture = written, clear.clear_color = {1, 0, 1, 1};
        clear.load_op = SDL_GPU_LOADOP_CLEAR, clear.store_op = SDL_GPU_STOREOP_STORE;
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &clear, 1, nullptr));
        CHECK(SDL_SubmitGPUCommandBuffer(cmd));
        now += GpuContext::kStillNs - 1;
        CHECK(frame()); // (not seen)
        CHECK(ctx->holding_scene());
        now += 1;
        CHECK(!frame());
        CHECK(ctx->holding_scene()); // (its time is still not judged)
        right();
        while (!frame()) {}
        still = false;
        frame();
        CHECK(ctx->holding_scene()); // (the frame before's time)
        frame();
        CHECK(!ctx->holding_scene());
        still = true;
        settle();
    }
    // The last picture kept for a dissolve is there after frames that only showed it.
    options.snapshot = true, options.dissolve = 1;
    std::vector<u32> before, after;
    int w = 0, h = 0;
    while (options.snapshot = false, options.dissolve = 0, !frame()) {}
    CHECK(view.read_picture(before, w, h));
    options.snapshot = true, options.dissolve = 1, items[0].tint = 0;
    CHECK(!frame());
    CHECK(view.read_picture(after, w, h));
    CHECK(before == after);
    // With shader mods every frame is drawn, whatever they do.
    options.snapshot = false, options.dissolve = 0;
    settle();
    ctx->set_mod_shaders({ModShaderPass{}});
    for (int k = 0; k < 5; ++k) CHECK(!frame());
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}

#if GT3R_GLES
// GT3R_TEST_GPU=gles. A bad shader must fail before the frame is redirected. A good one
// must brighten the two halves without flipping the picture on the way to the window.
TEST(render_gpu_gles_gamma) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    if (!mode || SDL_strcmp(mode, "gles") != 0) SKIP("needs GT3R_TEST_GPU=gles and OpenGL ES 3");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Gamma", 160, 90, SDL_WINDOW_HIDDEN | gt3r_gl_window_flags()), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.gles = true;
    gpu.msaa = 1;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->gles());
    if (!ctx || !ctx->gles()) return;
    SDL_Renderer* r = ctx->renderer2d();

    // Compiles in isolation, but v_uv from the presentation vertex shader is a vec2.
    ShaderCode bad{};
    bad.gles = "#version 300 es\nin highp vec3 v_uv; out highp vec4 color;\n"
               "void main() { color = vec4(v_uv, 1.0); }\n";
    bad.gles_blocks = bad.gles_samplers = "";
    SDL_GPUShader* fs = ctx->create_shader(bad, false, 0, 0);
    CHECK(fs);
    if (!fs) return;
    CHECK(!gles::prepare_present_shader(ctx->device(), fs));
    CHECK(!SDL_GetRenderTarget(r));
    SDL_ReleaseGPUShader(ctx->device(), fs);

    GammaPass gamma(*ctx);
    int w = 0, h = 0;
    CHECK(SDL_GetRenderOutputSize(r, &w, &h));
    const bool active = gamma.begin(w, h);
    CHECK(active);
    if (!active) return;
    CHECK(SDL_SetRenderDrawColor(r, 64, 0, 0, 255));
    CHECK(SDL_RenderClear(r));
    CHECK(SDL_SetRenderDrawColor(r, 0, 0, 64, 255));
    const SDL_FRect bottom{0, float(h / 2), float(w), float(h - h / 2)};
    CHECK(SDL_RenderFillRect(r, &bottom));
    gamma.end(2.0f);
    CHECK(!SDL_GetRenderTarget(r));
    CHECK(!SDL_RenderClipEnabled(r));
    SDL_Surface* pixels = SDL_RenderReadPixels(r, nullptr);
    CHECK(pixels);
    if (!pixels) return;
    Uint8 red = 0, green = 0, blue = 0, alpha = 0;
    CHECK(SDL_ReadSurfacePixel(pixels, w / 2, h / 4, &red, &green, &blue, &alpha));
    CHECK(red >= 127 && red <= 129 && blue == 0);
    CHECK(SDL_ReadSurfacePixel(pixels, w / 2, 3 * h / 4, &red, &green, &blue, &alpha));
    CHECK(blue >= 127 && blue <= 129 && red == 0);
    SDL_DestroySurface(pixels);
}
#endif

// #848: with nothing above a flat road, no tap in the ambient occlusion pass should darken it.
// Look along the surface so even the shallowest slopes sample several different depths.
TEST(render_gpu_flat_road_occlusion) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.vsync = false;

    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && ctx->cinema_supported());
    if (!ctx || !ctx->cinema_supported()) return;
    ctx->prepare_cinema();
    const Uint64 start = SDL_GetTicks();
    while (!ctx->cinema_ready() && SDL_GetTicks() - start < 120000) SDL_Delay(5);
    CHECK(ctx->cinema_ready());
    if (!ctx->cinema_ready()) return;

    scene::Model road;
    auto& mesh = road.meshes.emplace_back();
    for (int i = 0; i < 4; ++i) {
        auto& v = mesh.vertices.emplace_back();
        v.pos[0] = (i & 1) ? 100.0f : -100.0f;
        v.pos[2] = (i & 2) ? -160.0f : -0.5f;
        v.normal[1] = 1;
        v.color = 0xff808080;
    }
    mesh.indices = {0, 1, 2, 2, 1, 3};
    auto& prim = mesh.primitives.emplace_back();
    prim.index_count = 6;
    prim.flags = scene::kUnlit | scene::kDoubleSided;
    road.compute_bounds();
    GpuModel model(*ctx, road);
    std::vector<DrawItem> items(1);
    items[0].model = &model;
    View3D view(*ctx);
    DrawOptions opts;
    opts.cinema.tier2 = true;
    opts.cinema.bokeh_dof = opts.cinema.motion_blur = false;
    const Vec3 eye{0, 1.8f, 0};
    const Mat4 camera = look_at(eye, {0, 1.8f, -1}, {0, 1, 0});
    auto* renderer = ctx->renderer2d();
    for (int extra : {0, 1}) {
        const SDL_FRect rect{0, 0, float(318 + extra), float(178 + extra)};
        const Mat4 projection = perspective(0.8f, rect.w / rect.h, 0.1f, 6000.0f);
        std::vector<u32> plain, shaded;
        int w = 0, h = 0;
        for (bool ao : {false, true}) {
            opts.cinema.gtao = ao;
            SDL_PumpEvents();
            CHECK(SDL_RenderClear(renderer));
            view.draw(renderer, rect, camera, projection, eye, items, opts);
            CHECK(SDL_RenderPresent(renderer));
            ctx->frame_presented();
            CHECK(view.read_picture(ao ? shaded : plain, w, h));
        }
        CHECK(w > 0 && h > 0 && plain.size() == shaded.size());
        if (plain.empty() || plain.size() != shaded.size()) return;
        int worst = 0;
        for (int y = h / 2 + 6; y < h * 3 / 4; ++y) {
            for (int x = w / 4; x < w * 3 / 4; ++x) {
                const size_t i = size_t(y * w + x);
                worst = std::max(worst, int(plain[i] & 255) - int(shaded[i] & 255));
            }
        }
        CHECK((plain[size_t(h * 2 / 3 * w + w / 2)] & 255) > 100);
        CHECK(worst <= 1);
    }
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}

// update_geometry with only the meshes that changed leaves what the whole list leaves, whatever their sizes become, and
// a frame's gathered uploads (GpuContext::gather_uploads) draw the picture that uploads submitted one by one draw.
TEST(render_gpu_moving_meshes) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx);
    if (!ctx) return;

    const auto scene = make_test_model(0);
    GpuModel textures(*ctx, scene), whole(*ctx, textures), parts(*ctx, textures);
    whole.keep_geometry(), parts.keep_geometry();
    std::vector<scene::Mesh> meshes; // three nodes, each of the model's meshes or fewer of their triangles
    for (int n = 0; n < 3; ++n) {
        meshes.push_back(scene.meshes[size_t(n) % scene.meshes.size()]);
        meshes.back().node = n;
    }
    const std::vector<scene::Mesh> start = meshes;
    auto change = [&](size_t n, int f) {
        meshes[n] = start[n];
        for (scene::Vertex& v : meshes[n].vertices) v.pos[1] += 0.1f * float(f % 5), v.pos[0] += float(n);
        scene::Primitive& p = meshes[n].primitives[0];
        p.index_count = std::max<u32>(3, p.index_count / u32(1 + f % 3) / 3 * 3);
        if (f % 4 == 0) meshes[n].vertices.push_back(meshes[n].vertices[0]); // (another size of the vertices too)
    };
    OrbitCamera camera;
    camera.frame(scene.bounds_min, scene.bounds_max);
    View3D view(*ctx);
    std::vector<DrawItem> items(1);
    const SDL_FRect rect{0, 0, 320, 180};
    auto picture = [&](GpuModel& m, bool gather, auto&& update) {
        if (gather) ctx->gather_uploads();
        update();
        items[0].model = &m;
        view.draw(ctx->renderer2d(), rect, camera, items, {});
        std::vector<u32> out;
        int w = 0, h = 0;
        CHECK(view.read_picture(out, w, h));
        SDL_RenderPresent(ctx->renderer2d());
        ctx->frame_presented();
        return out;
    };
    for (int f = 0; f < 24; ++f) {
        std::vector<GpuModel::MeshUpdate> updates;
        const size_t n = size_t(f) % 4; // (3: none of them)
        if (n < meshes.size()) change(n, f);
        const size_t count = f % 9 == 8 ? 2 : 3; // (the last node gone, then back)
        for (size_t i = 0; i < count; ++i) updates.push_back({&meshes[i], i == n});
        const std::vector<scene::Mesh> list(meshes.begin(), meshes.begin() + std::ptrdiff_t(count));
        const std::vector<u32> want = picture(whole, false, [&] { CHECK(whole.update_geometry(list)); });
        const std::vector<u32> got = picture(parts, true, [&] { CHECK(parts.update_geometry(updates)); });
        CHECK(!want.empty() && want == got);
        CHECK(whole.meshes() == parts.meshes());
        const GpuModel::Geometry &a = *whole.geometry(), &b = *parts.geometry();
        CHECK(a.indices == b.indices && a.positions == b.positions && a.vertices.size() == b.vertices.size() &&
              !std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(scene::Vertex)));
    }
}
