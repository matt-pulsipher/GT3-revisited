// Optional, no disc. Run with GT3R_TEST_GPU=1 (or debug for SDL's GPU checks, gles for OpenGL ES).
#include "render/view3d.h"
#include "test_framework.h"

#include <algorithm>
#include <memory>
#include <vector>

using namespace gt3r;
using namespace gt3r::render;

// Textures recolored by palette (GpuModel::update_palettes): drawn, they look as the same colors given to update_textures,
// from the first frame that shows them; out of sight they are not uploaded.
TEST(render_gpu_palette_textures) {
    const char* mode = SDL_getenv("GT3R_TEST_GPU");
    const bool debug = mode && SDL_strcmp(mode, "debug") == 0;
    const bool gles = mode && SDL_strcmp(mode, "gles") == 0;
    if (!debug && !gles && (!mode || SDL_strcmp(mode, "1") != 0))
        SKIP("needs GT3R_TEST_GPU and a Vulkan, Metal or OpenGL ES device");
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
    gpu.gles = gles;
    gpu.msaa = 1;
    gpu.vsync = false;
    auto ctx = GpuContext::create(window.get(), gpu);
    CHECK(ctx);
    if (!ctx) return;
    CHECK(ctx->gles() == gles);

    // Two alpha-tested quads, 20 apart, each with a 64x64 texture of 16 palette entries.
    constexpr u32 kSize = 64;
    std::vector<u8> texels(kSize * kSize);
    for (u32 i = 0; i < texels.size(); ++i) texels[i] = u8((i / 5 + i / kSize / 3) % 16);
    auto colors = [](u32 step, u32 entry) { // (each step a different smallest alpha)
        return ((entry % 5 == 0 ? step * 40 % 256 : 255u) << 24) | (step * 37 + entry * 11) % 256 << 16 | (step * 91 + entry * 5) % 256 << 8 | (entry * 16);
    };
    auto rgba = [&](u32 step) {
        std::vector<u32> out(texels.size());
        for (size_t i = 0; i < out.size(); ++i) out[i] = colors(step, texels[i]);
        return out;
    };
    scene::Model scene;
    for (int k = 0; k < 2; ++k) {
        scene::Texture t;
        t.width = t.height = kSize, t.rgba = rgba(0);
        scene.textures.push_back(std::move(t));
        scene::Mesh m;
        for (int v = 0; v < 4; ++v) {
            scene::Vertex q{};
            const float x = v & 1 ? 1.0f : 0.0f, y = v & 2 ? 1.0f : 0.0f;
            q.pos[0] = 20.0f * float(k) + 2 * x - 1, q.pos[1] = 2 * y - 1;
            q.normal[2] = 1, q.uv[0] = x, q.uv[1] = y;
            m.vertices.push_back(q);
        }
        m.indices = {0, 1, 3, 0, 3, 2};
        scene::Primitive p;
        p.index_count = 6, p.texture = k;
        p.flags = scene::kUnlit | scene::kDoubleSided | scene::kAlphaTest;
        m.primitives.push_back(p);
        scene.meshes.push_back(std::move(m));
    }
    GpuModel by_palette(*ctx, scene), whole(*ctx, scene);
    CHECK(by_palette.valid() && whole.valid());
    if (!by_palette.valid() || !whole.valid()) return;
    for (size_t k = 0; k < 2; ++k) by_palette.index_texture(k, texels);

    auto step_to = [&](u32 step) {
        std::vector<GpuModel::PaletteUpdate> palettes(2);
        for (size_t k = 0; k < 2; ++k) {
            palettes[k].index = k;
            for (u32 i = 0; i < 256; ++i) palettes[k].colors[i] = colors(step, i); // (entries no texel has, too)
        }
        CHECK(by_palette.update_palettes(palettes));
        const std::vector<u32> px = rgba(step);
        CHECK(whole.update_textures({{0, &px}, {1, &px}}));
        for (size_t k = 0; k < 2; ++k) CHECK(by_palette.textures()[k].min_alpha == whole.textures()[k].min_alpha);
    };
    // A model with geometry of its own and the first one's textures (the course's moving nodes).
    GpuModel sharing(*ctx, by_palette);
    CHECK(sharing.update_geometry(scene.meshes));
    View3D view(*ctx);
    SDL_Renderer* renderer = ctx->renderer2d();
    auto picture = [&](const GpuModel& m, float quad, float distance) {
        const Vec3 at{20.0f * quad, 0, 0}, eye{at.x + 0.2f, 0.1f, distance};
        std::vector<DrawItem> items(1);
        items[0].model = &m, items[0].transform = Mat4::identity();
        DrawOptions options;
        options.frustum_cull = true;
        SDL_PumpEvents();
        CHECK(SDL_RenderClear(renderer));
        view.draw(renderer, {0, 0, 320, 180}, look_at(eye, at, {0, 1, 0}), perspective(0.7f, 16.0f / 9.0f, 0.1f, 100.0f), eye, items,
                  options);
        CHECK(SDL_RenderPresent(renderer));
        ctx->frame_presented();
        std::vector<u32> px;
        int w = 0, h = 0;
        CHECK(view.read_picture(px, w, h));
        CHECK(std::any_of(px.begin(), px.end(), [&](u32 p) { return p != px.front(); }));
        return px;
    };
    // The first change uploads both; after it, the quad nobody sees is left alone.
    step_to(1);
    CHECK(by_palette.texture_current(0) && by_palette.texture_current(1));
    std::vector<u32> before;
    for (u32 step = 2; step < 8; ++step) {
        step_to(step);
        CHECK(by_palette.texture_current(0) == (step > 2)); // (seen in the step before: uploaded with the change)
        CHECK(!by_palette.texture_current(1));
        const std::vector<u32> seen = picture(by_palette, 0, 3.0f);
        CHECK(seen == picture(whole, 0, 3.0f) && seen != before);
        CHECK(by_palette.texture_current(0) && !by_palette.texture_current(1));
        before = seen;
    }
    // It comes into view with its latest colors, its smaller levels too, also through the other model.
    CHECK(picture(by_palette, 1, 3.0f) == picture(whole, 1, 3.0f));
    CHECK(by_palette.texture_current(1));
    step_to(8), step_to(9);
    CHECK(!by_palette.texture_current(1)); // (not seen between the two)
    CHECK(picture(sharing, 1, 30.0f) == picture(whole, 1, 30.0f));
    CHECK(by_palette.texture_current(1));
    // Both in one pass, the second one's upload in the middle of it: the first is drawn already.
    step_to(10), picture(by_palette, 0, 3.0f), step_to(11);
    CHECK(by_palette.texture_current(0) && !by_palette.texture_current(1));
    CHECK(picture(by_palette, 0.5f, 25.0f) == picture(whole, 0.5f, 25.0f));
    CHECK(by_palette.texture_current(1));
    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}
