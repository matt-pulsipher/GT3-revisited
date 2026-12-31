// Optional, no disc. Run with GT3R_TEST_GPU=1 (or debug for SDL's GPU checks, gles for OpenGL ES).
#include "render/view3d.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

using namespace gt3r;
using namespace gt3r::render;

// Partial vertex uploads (update_vertex_ranges / update_vertex_range) and dynamic primitive index
// ranges (set_primitive_range / set_primitive_index_count): render identically to full-buffer
// update_vertices across growing, shrinking and sparse active sets, preserve untouched vertices
// when discard_rest is false, keep CPU geometry() in sync, and preserve scene_still() reuse.
TEST(render_gpu_partial_vertex_uploads) {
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
        SDL_CreateWindow("Partial upload test", 320, 180, SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE), SDL_DestroyWindow);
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

    constexpr size_t kShapes = 8;
    constexpr size_t kPool = 128;
    auto make_textures = [&]() {
        std::vector<scene::Texture> out;
        out.reserve(kShapes);
        for (size_t k = 0; k < kShapes; ++k) {
            scene::Texture st;
            st.name = "shape" + std::to_string(k);
            st.width = 16, st.height = 16;
            st.rgba = scene::Texels(16 * 16, 0xFF000000u | u32((k + 1) * 29) | u32(((k * 53 + 40) & 0xFF) << 8) |
                                                 u32(((255 - k * 27) & 0xFF) << 16));
            st.clamp_u = st.clamp_v = true;
            out.push_back(std::move(st));
        }
        return out;
    };
    const std::vector<scene::Texture> textures = make_textures();

    auto build_slot_model = [&]() {
        scene::Model m;
        m.name = "slots";
        m.textures = textures;
        scene::Mesh mesh;
        mesh.name = "slots";
        mesh.vertices.assign(kShapes * kPool * 4, scene::Vertex{});
        for (size_t i = 0; i < mesh.vertices.size(); ++i) mesh.vertices[i].pos[0] = (i & 1) ? 5000.0f : -5000.0f;
        for (size_t k = 0; k < kShapes; ++k) {
            scene::Primitive p;
            p.first_index = u32(mesh.indices.size());
            for (u32 q = 0; q < u32(kPool); ++q)
                for (u32 c : {0u, 1u, 2u, 2u, 1u, 3u}) mesh.indices.push_back(u32((k * kPool + q) * 4) + c);
            p.index_count = u32(mesh.indices.size()) - p.first_index;
            p.texture = int(k);
            p.flags = scene::kAlphaTest | scene::kUnlit | scene::kDoubleSided;
            mesh.primitives.push_back(p);
        }
        m.meshes.push_back(std::move(mesh));
        m.compute_bounds();
        return m;
    };
    auto build_packed_model = [&]() {
        scene::Model m;
        m.name = "packed";
        m.textures = textures;
        scene::Mesh mesh;
        mesh.name = "packed";
        mesh.vertices.assign(kPool * 4, scene::Vertex{});
        for (size_t i = 0; i < mesh.vertices.size(); ++i) mesh.vertices[i].pos[0] = (i & 1) ? 5000.0f : -5000.0f;
        for (u32 q = 0; q < u32(kPool); ++q)
            for (u32 c : {0u, 1u, 2u, 2u, 1u, 3u}) mesh.indices.push_back(q * 4 + c);
        for (size_t k = 0; k < kShapes; ++k) {
            scene::Primitive p;
            p.first_index = 0;
            p.index_count = k == 0 ? u32(kPool * 6) : 6u;
            p.texture = int(k);
            p.flags = scene::kAlphaTest | scene::kUnlit | scene::kDoubleSided;
            mesh.primitives.push_back(p);
        }
        m.meshes.push_back(std::move(mesh));
        m.compute_bounds();
        return m;
    };

    const scene::Model slot_scene = build_slot_model();
    const scene::Model packed_scene = build_packed_model();
    GpuModel base_m(*ctx, slot_scene);
    GpuModel batch_m(*ctx, slot_scene, /*keep_geometry=*/true);
    GpuModel pack_m(*ctx, packed_scene);
    CHECK(base_m.valid() && batch_m.valid() && pack_m.valid());
    if (!base_m.valid() || !batch_m.valid() || !pack_m.valid()) return;

    // Input validation: empty range list succeeds; invalid ranges are rejected.
    CHECK(pack_m.update_vertex_ranges(nullptr, 0, true));
    std::vector<scene::Vertex> packed_verts(kPool * 4);
    CHECK(!pack_m.update_vertex_range(nullptr, 0, 4, true));
    CHECK(!pack_m.update_vertex_range(packed_verts.data(), 0, 0, true));
    CHECK(!pack_m.update_vertex_range(packed_verts.data(), u32(kPool * 4), 1, true));
    CHECK(!pack_m.update_vertex_range(packed_verts.data(), u32(kPool * 4 - 2), 4, true));

    std::vector<scene::Vertex> slot_verts(kShapes * kPool * 4);
    auto write_quad = [](scene::Vertex* dst, size_t k, size_t q, int frame) {
        const float dx = float(frame % 20 - 10) * 0.04f;
        const float x = -3.0f + float(k) * 0.85f + dx + float(q & 7) * 0.09f;
        const float y = -1.6f + float(q / 8) * 0.45f;
        const float z = -float(q % 5) * 0.05f;
        const float s = 0.16f;
        const float cx[4] = {-s, s, -s, s}, cy[4] = {-s, -s, s, s};
        const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        const u32 col = 0xFF000000u | u32(((frame * 7 + int(k) * 31 + int(q) * 13) & 0xFF)) |
                        u32(((frame * 5 + int(k) * 19 + 80) & 0xFF) << 8) |
                        u32(((200 - int(k) * 17) & 0xFF) << 16);
        for (size_t j = 0; j < 4; ++j) {
            scene::Vertex& v = dst[j];
            v.pos[0] = x + cx[j], v.pos[1] = y + cy[j], v.pos[2] = z;
            v.normal[0] = 0, v.normal[1] = 0, v.normal[2] = 1;
            v.uv[0] = uv[j][0], v.uv[1] = uv[j][1];
            v.color = col;
        }
    };
    auto update_base = [&](GpuModel& m, const std::array<size_t, kShapes>& used, int frame) {
        for (size_t k = 0; k < kShapes; ++k) {
            for (size_t q = 0; q < used[k]; ++q) write_quad(&slot_verts[(k * kPool + q) * 4], k, q, frame);
            for (size_t i = (k * kPool + used[k]) * 4; i < (k + 1) * kPool * 4; ++i) {
                slot_verts[i] = {};
                slot_verts[i].pos[1] = -1000.0f;
            }
        }
        return m.update_vertices(slot_verts);
    };
    auto update_batched = [&](GpuModel& m, const std::array<size_t, kShapes>& used, int frame) {
        GpuModel::VertexRange ranges[kShapes];
        size_t rc = 0;
        for (size_t k = 0; k < kShapes; ++k) {
            for (size_t q = 0; q < used[k]; ++q) write_quad(&slot_verts[(k * kPool + q) * 4], k, q, frame);
            m.set_primitive_index_count(0, k, u32(used[k] * 6));
            if (used[k] > 0) {
                const u32 first = u32(k * kPool * 4);
                ranges[rc++] = {slot_verts.data() + first, first, u32(used[k] * 4)};
            }
        }
        return rc > 0 ? m.update_vertex_ranges(ranges, rc, true) : true;
    };
    auto update_packed = [&](GpuModel& m, const std::array<size_t, kShapes>& used, int frame) {
        size_t total = 0;
        for (size_t k = 0; k < kShapes; ++k) {
            const size_t start = total;
            for (size_t q = 0; q < used[k]; ++q) write_quad(&packed_verts[(total++) * 4], k, q, frame);
            m.set_primitive_range(0, k, used[k] ? u32(start * 6) : 0u, u32(used[k] * 6));
        }
        return total > 0 ? m.update_vertex_range(packed_verts.data(), 0, u32(total * 4), true) : true;
    };

    View3D view(*ctx);
    SDL_Renderer* renderer = ctx->renderer2d();
    const Vec3 eye{0, 0, 8.0f}, at{0, 0, 0};
    const Mat4 vm = look_at(eye, at, {0, 1, 0});
    const Mat4 pm = perspective(0.7f, 16.0f / 9.0f, 0.1f, 100.0f);
    auto picture = [&](const GpuModel& m) {
        DrawItem it{&m, Mat4::identity(), 0};
        it.helper = true;
        std::vector<DrawItem> items{it};
        DrawOptions opt;
        SDL_PumpEvents();
        CHECK(SDL_RenderClear(renderer));
        view.draw(renderer, {0, 0, 320, 180}, vm, pm, eye, items, opt);
        CHECK(SDL_RenderPresent(renderer));
        ctx->frame_presented();
        std::vector<u32> px;
        int w = 0, h = 0;
        CHECK(view.read_picture(px, w, h));
        return px;
    };

    // 1. Growing, shrinking, sparse, and shape-0-empty patterns render pixel-identically.
    const std::array<std::array<size_t, kShapes>, 6> patterns = {{
        {8, 8, 8, 8, 8, 8, 8, 8},
        {32, 24, 16, 8, 4, 2, 1, 41},
        {0, 0, 0, 5, 0, 0, 0, 12},
        {0, 0, 0, 0, 0, 0, 0, 18},
        {40, 0, 30, 0, 20, 0, 10, 0},
        {2, 2, 2, 2, 2, 2, 2, 2},
    }};
    for (size_t pi = 0; pi < patterns.size(); ++pi) {
        CHECK(update_base(base_m, patterns[pi], int(pi + 1)));
        CHECK(update_batched(batch_m, patterns[pi], int(pi + 1)));
        CHECK(update_packed(pack_m, patterns[pi], int(pi + 1)));
        const std::vector<u32> pb = picture(base_m);
        const std::vector<u32> pn = picture(batch_m);
        const std::vector<u32> pp = picture(pack_m);
        CHECK(pb == pn);
        CHECK(pb == pp);
        CHECK(std::any_of(pp.begin(), pp.end(), [&](u32 c) { return c != pp.front(); }));
    }

    // Check keep_geometry() CPU mirror stayed synchronized on batch_m.
    const GpuModel::Geometry* geom = batch_m.geometry();
    CHECK(geom != nullptr && geom->vertices.size() == kShapes * kPool * 4 && geom->positions.size() == 3 * kShapes * kPool * 4);
    if (geom) {
        const size_t n = geom->vertices.size();
        for (size_t k = 0; k < kShapes; ++k) {
            const size_t idx = k * kPool * 4;
            CHECK(geom->vertices[idx].pos[0] == slot_verts[idx].pos[0]);
            CHECK(geom->positions[idx] == slot_verts[idx].pos[0]);
            CHECK(geom->positions[n + idx] == slot_verts[idx].pos[1]);
            CHECK(geom->positions[2 * n + idx] == slot_verts[idx].pos[2]);
        }
    }

    // 2. Partial upload with discard_rest = false preserves untouched vertices in the same buffer.
    {
        const std::array<size_t, kShapes> both = {6, 0, 0, 0, 0, 0, 0, 6};
        CHECK(update_base(base_m, both, 20));
        CHECK(update_batched(batch_m, both, 20));
        CHECK(picture(batch_m) == picture(base_m));

        // Update only shape 7 in place while keeping shape 0's frame-20 vertices untouched.
        for (size_t q = 0; q < 6; ++q) write_quad(&slot_verts[(7 * kPool + q) * 4], 7, q, 25);
        CHECK(base_m.update_vertices(slot_verts));
        const u32 first7 = u32(7 * kPool * 4);
        CHECK(batch_m.update_vertex_range(slot_verts.data() + first7, first7, 6 * 4, /*discard_rest=*/false));
        CHECK(picture(batch_m) == picture(base_m));
    }

    // 3. Paused scene_still(): identical partial updates do not mark GPU changes and allow View3D reuse;
    //    changing vertices or active primitive counts does mark a change and redraws.
    if (!ctx->gles()) {
        const std::array<size_t, kShapes> u8 = {8, 8, 8, 8, 8, 8, 8, 8};
        ctx->set_scene_still(1000);
        ctx->frame_presented();
        ctx->set_scene_still(2000);
        CHECK(ctx->scene_still());

        // Seed both models with frame 77 while paused.
        CHECK(update_batched(batch_m, u8, 77));
        CHECK(update_packed(pack_m, u8, 77));
        const u64 b0 = gpu_changes();
        for (int i = 0; i < 60; ++i) CHECK(update_batched(batch_m, u8, 77));
        CHECK(gpu_changes() == b0);
        const u64 p0 = gpu_changes();
        for (int i = 0; i < 60; ++i) CHECK(update_packed(pack_m, u8, 77));
        CHECK(gpu_changes() == p0);

        // View3D draws pack_m once, then reuses the cached frame on an identical paused update.
        const std::vector<u32> first_px = picture(pack_m);
        ctx->set_scene_still(3000);
        CHECK(update_packed(pack_m, u8, 77));
        const std::vector<u32> reused_px = picture(pack_m);
        CHECK(ctx->shown_again());
        CHECK(reused_px == first_px);

        // Changing vertex data while paused triggers a change and redraws.
        ctx->set_scene_still(4000);
        const u64 c0 = gpu_changes();
        CHECK(update_packed(pack_m, u8, 78));
        CHECK(gpu_changes() > c0);
        const std::vector<u32> changed_px = picture(pack_m);
        CHECK(!ctx->shown_again());
        CHECK(changed_px != first_px);

        // Changing active counts while paused also triggers a change.
        const std::array<size_t, kShapes> u4 = {4, 4, 4, 4, 4, 4, 4, 4};
        ctx->set_scene_still(5000);
        const u64 c1 = gpu_changes();
        CHECK(update_packed(pack_m, u4, 78));
        CHECK(gpu_changes() > c1);
        const std::vector<u32> shrunk_px = picture(pack_m);
        CHECK(!ctx->shown_again());
        CHECK(shrunk_px != changed_px);
    }

    CHECK(SDL_WaitForGPUIdle(ctx->device()));
}
