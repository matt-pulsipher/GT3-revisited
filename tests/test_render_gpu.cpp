// Optional, no disc. Run with GT3R_TEST_GPU=1 (or debug for SDL's GPU checks).
#include "render/test_models.h"
#include "render/view3d.h"
#include "render/warm_keys.h"
#include "test_framework.h"

#include <algorithm>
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
    }
}
