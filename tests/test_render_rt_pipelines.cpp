// The ray tracing pipelines (GpuContext::prepare_cinema): one set for the device, built on its thread only when asked for.
// Run with GT3R_TEST_GPU=1 (or debug for SDL's GPU checks).
#include "render/test_models.h"
#include "render/view3d.h"
#include "test_framework.h"

#include <atomic>
#include <memory>
#include <vector>

using namespace gt3r;
using namespace gt3r::render;

namespace {

struct RtTest {
    // What the build's thread does: how many it made, which one fails (-1: none), and whether each waits for `open`.
    static inline std::atomic<int> made{0}, fail{-1};
    static inline std::atomic<bool> open{true};
    static SDL_GPUComputePipeline* make(SDL_GPUDevice* dev, int index) {
        ++made;
        while (!open) SDL_Delay(1);
        return index == fail ? nullptr : CinemaRtPipelines::make(dev, index);
    }

    bool video = false;
    SDL_Window* window = nullptr;
    std::unique_ptr<GpuContext> ctx;

    RtTest() {
        made = 0, fail = -1, open = true;
        video = SDL_InitSubSystem(SDL_INIT_VIDEO);
        if (video) window = SDL_CreateWindow("Render test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE);
        GpuOptions gpu;
        gpu.debug = SDL_strcmp(SDL_getenv("GT3R_TEST_GPU"), "debug") == 0;
        gpu.msaa = 1;
        gpu.vsync = false;
        if (window) ctx = GpuContext::create(window, gpu);
        if (ctx && !ctx->cinema_supported()) ctx.reset();
        if (!ctx) return;
        ctx->set_rt_pipeline_maker(make);
        ctx->wait_for_ray_tracing(false);
        ctx->set_ray_tracing(true);
    }
    ~RtTest() {
        open = true;
        ctx.reset();
        if (window) SDL_DestroyWindow(window);
        if (video) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }

    template <class F> static bool wait(F done) {
        for (const Uint64 start = SDL_GetTicks(); !done();) {
            if (SDL_GetTicks() - start > 300000) return false;
            SDL_Delay(2);
        }
        return true;
    }
};

bool rt_test_wanted() {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    return mode && (SDL_strcmp(mode, "1") == 0 || SDL_strcmp(mode, "debug") == 0);
}

// A scene drawn by one view, with or without ray tracing.
struct RtView {
    GpuContext& ctx;
    View3D view;
    std::vector<DrawItem> items{1};
    std::vector<CinemaLight> lights;
    OrbitCamera camera;
    DrawOptions options;

    RtView(GpuContext& c, const GpuModel& model, const float* lo, const float* hi) : ctx(c), view(c) {
        items[0].model = &model;
        items[0].transform = Mat4::identity();
        camera.frame(lo, hi);
        options.cinema.tier1 = options.cinema.tier3 = true;
        options.cinema.auto_exposure = false;
        options.cinema.has_shadow_dir = true;
        options.cinema.lights = &lights;
    }
    std::vector<u32> draw(int rt_mode) {
        options.cinema.rt_mode = rt_mode;
        SDL_PumpEvents();
        SDL_RenderClear(ctx.renderer2d());
        view.draw(ctx.renderer2d(), {0, 0, 320, 180}, camera, items, options);
        SDL_RenderPresent(ctx.renderer2d());
        ctx.frame_presented();
        std::vector<u32> out;
        int w = 0, h = 0;
        view.read_picture(out, w, h);
        return out;
    }
};

} // namespace

TEST(render_gpu_rt_pipelines_shared) {
    if (!rt_test_wanted()) SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    RtTest t;
    CHECK(t.ctx);
    if (!t.ctx) return;
    GpuContext& ctx = *t.ctx;
    ctx.prepare_cinema();
    CHECK(RtTest::wait([&] { return ctx.cinema_ready(); }));
    const auto* passes = ctx.cinema_pipelines();
    CHECK(passes && !ctx.cinema_rt_pipelines());
    CHECK(RtTest::wait([&] { return ctx.warm_progress().ready(); }));
    CHECK(ctx.warm_progress().total == 1);

    const auto scene = make_test_model(0);
    const GpuModel model(ctx, scene);
    CHECK(model.valid() && RtTest::wait([&] { return !model.rt_blas_pending(); }) && model.rt_blas());
    RtView one(ctx, model, scene.bounds_min, scene.bounds_max), two(ctx, model, scene.bounds_min, scene.bounds_max);
    std::vector<u32> plain;
    for (int i = 0; i < 4; ++i) plain = one.draw(0);
    CHECK(RtTest::made == 0); // Full lighting alone compiles none of them

    // Switched on after the passes' own are built: only these are, once, while the views go on without them.
    RtTest::open = false;
    std::vector<u32> waiting;
    for (int i = 0; i < 4; ++i) waiting = one.draw(1), two.draw(1);
    CHECK(!plain.empty() && waiting == plain && ctx.ray_traced_frames() == 0);
    CHECK(!ctx.cinema_rt_pipelines() && RtTest::made <= 1 && ctx.cinema_pipelines() == passes);
    CHECK(!ctx.warm_progress().ready());
    RtTest::open = true;
    CHECK(RtTest::wait([&] { return ctx.warm_progress().ready(); }));
    CHECK(ctx.cinema_rt_pipelines() != nullptr);
    for (int i = 1; i <= 4; ++i) {
        one.draw(1), two.draw(1);
        CHECK(ctx.ray_traced_frames() == u64(2 * i)); // both, from the next frame on
    }
    {
        RtView three(ctx, model, scene.bounds_min, scene.bounds_max); // the next race's
        three.draw(3);
    }
    one.draw(3);
    CHECK(RtTest::made == 4);
    CHECK(SDL_WaitForGPUIdle(ctx.device()));
}

TEST(render_gpu_rt_pipelines_failure) {
    if (!rt_test_wanted()) SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    RtTest t;
    CHECK(t.ctx);
    if (!t.ctx) return;
    GpuContext& ctx = *t.ctx;
    RtTest::fail = 2;
    ctx.prepare_cinema();     // asked for while the passes' own are built: made after them
    ctx.prepare_cinema(true);
    CHECK(RtTest::wait([&] { return ctx.warm_progress().ready(); }));
    CHECK(ctx.cinema_rt_failed());
    CHECK(ctx.cinema_ready() && !ctx.cinema_rt_pipelines() && RtTest::made == 3);

    const auto scene = make_test_model(0);
    const GpuModel model(ctx, scene);
    RtView one(ctx, model, scene.bounds_min, scene.bounds_max), two(ctx, model, scene.bounds_min, scene.bounds_max);
    std::vector<u32> plain, asked;
    for (int i = 0; i < 4; ++i) plain = one.draw(0), asked = two.draw(1);
    CHECK(!plain.empty() && asked == plain && ctx.ray_traced_frames() == 0);
    CHECK(RtTest::made == 3); // not tried again
    CHECK(SDL_WaitForGPUIdle(ctx.device()));
}

TEST(render_gpu_rt_pipelines_stop) {
    if (!rt_test_wanted()) SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");
    RtTest t;
    CHECK(t.ctx);
    if (!t.ctx) return;
    // Stopped while the second is made: the third is not started and nothing is kept.
    static std::atomic<bool> stop;
    stop = false;
    CinemaRtPipelines pipes;
    CHECK(!pipes.build(t.ctx->device(), stop, [](SDL_GPUDevice* dev, int index) {
        if (index == 1) stop = true;
        return RtTest::make(dev, index);
    }));
    CHECK(RtTest::made == 2 && !pipes.pipe_rt_shadow_ && !pipes.pipe_rt_reflect_);

    // The context closed in the middle of the build.
    RtTest::made = 0;
    t.ctx->prepare_cinema(true);
    CHECK(RtTest::wait([] { return RtTest::made > 0; }));
    t.ctx.reset();
    CHECK(RtTest::made >= 1 && RtTest::made <= 4);
}
