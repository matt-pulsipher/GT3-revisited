// GT3R_TEST_GPU=1 build/gt3r_tests render_gpu_opaque_prepass
// The depth pre-pass must not leave holes in the item's own color pass (#808).
#include "render/test_models.h"
#include "render/view3d.h"
#include "test_framework.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using namespace gt3r;
using namespace gt3r::render;

TEST(render_gpu_opaque_prepass) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    if (!debug && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan or Metal device");

    constexpr int width = 640, height = 360;
    const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
    CHECK(video);
    if (!video) return;
    struct QuitVideo {
        ~QuitVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Opaque pre-pass test", width, height, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE),
        SDL_DestroyWindow);
    CHECK(window);
    if (!window) return;
    GpuOptions gpu;
    gpu.debug = debug;
    gpu.msaa = 1;
    gpu.vsync = false;
    gpu.stencil = true;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx && !ctx->gles());
    if (!ctx || ctx->gles()) return;

    // A solid white ellipsoid, including triangles at grazing angles. The clear color is black.
    scene::Model geometry;
    auto& mesh = geometry.meshes.emplace_back();
    append_sphere(mesh, 0, 0, 0, 1, 32, 16, 0xFFFFFFFFu);
    auto& p = mesh.primitives.emplace_back();
    p.index_count = u32(mesh.indices.size());
    p.flags = scene::kUnlit;
    geometry.compute_bounds();
    GpuModel model(*ctx, geometry);
    CHECK(model.valid());
    if (!model.valid()) return;
    std::vector<DrawItem> items(1);
    items[0].model = &model;
    items[0].model_order = true;
    DrawOptions options;
    options.prepass_first = true;
    options.clear[0] = options.clear[1] = options.clear[2] = 0;
    const Vec3 eye{0, 0, 5.012f};
    const Mat4 camera = look_at(eye, {0, 0, 0}, {0, 1, 0});
    const Mat4 projection = perspective(0.8f, float(width) / height, 0.1f, 6000.0f);
    SDL_Renderer* renderer = ctx->renderer2d();
    View3D view(*ctx);
    auto draw = [&](bool prepass, std::vector<u32>& pixels) {
        items[0].depth_prepass = prepass;
        SDL_PumpEvents();
        if (!SDL_RenderClear(renderer)) return false;
        view.draw(renderer, {0, 0, float(width), float(height)}, camera, projection, eye, items, options);
        if (!SDL_RenderPresent(renderer)) return false;
        ctx->frame_presented();
        int w = 0, h = 0;
        return view.stats().draw_calls == (prepass ? 2 : 1) && view.read_picture(pixels, w, h) &&
               w == width && h == height && pixels.size() == width * height;
    };
    // Rounding depends on the angle. Compare each pose with itself, changing only the pre-pass.
    std::vector<u32> reference, actual;
    for (int i = 0; i < 120; ++i) {
        const float a = 0.031274f * i;
        items[0].transform = translate({0.13f * std::sin(a), 0.1f * std::cos(a), 0.17f * std::sin(2 * a)}) *
                             rotate_y(a + 0.321f) * rotate_x(0.11f + std::cos(a) * 0.3f) * scale({1.45f, 0.78f, 1.93f});
        const bool ok = draw(false, reference) && draw(true, actual);
        CHECK(ok);
        if (!ok) return;
        // At one sample the coverage is binary. Include the silhouette, where even a
        // single pixel can be covered by the depth pass alone.
        int covered = 0, missing = 0;
        for (size_t j = 0; j < reference.size(); ++j) {
            if ((reference[j] & 255u) < 128) continue;
            ++covered;
            if ((actual[j] & 255u) < 128) ++missing;
        }
        CHECK(covered > width * height / 20);
        if (missing) std::printf("  Pose %d lost %d pixels\n", i, missing);
        CHECK(missing == 0);
    }
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}
