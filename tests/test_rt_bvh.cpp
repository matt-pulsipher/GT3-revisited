// Unit tests for compute-shader BVH ray tracing structures (BLAS, TLAS, CPU reference tracer).

#include "render/math3d.h"
#include "render/rt_bvh.h"
#include "scene/model.h"
#include "test_framework.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>

using namespace gt3r;
using namespace gt3r::render;

namespace {

scene::Model make_box_model(float hx, float hy, float hz, u32 flags = 0, int node = -1) {
    scene::Model model;
    scene::Mesh m;
    m.lod = 0;
    m.node = node;
    const float x0 = -hx, x1 = hx, y0 = -hy, y1 = hy, z0 = -hz, z1 = hz;
    auto push_quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 n) {
        const u32 base = u32(m.vertices.size());
        auto mk = [&](Vec3 p, float u, float v) {
            scene::Vertex vx;
            vx.pos[0] = p.x; vx.pos[1] = p.y; vx.pos[2] = p.z;
            vx.normal[0] = n.x; vx.normal[1] = n.y; vx.normal[2] = n.z;
            vx.uv[0] = u; vx.uv[1] = v;
            vx.color = 0xFFFFFFFFu;
            return vx;
        };
        m.vertices.push_back(mk(a, 0, 0));
        m.vertices.push_back(mk(b, 1, 0));
        m.vertices.push_back(mk(c, 1, 1));
        m.vertices.push_back(mk(d, 0, 1));
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    };
    push_quad({x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {0, 0, 1});
    push_quad({x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {0, 0, -1});
    push_quad({x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}, {0, 1, 0});
    push_quad({x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {0, -1, 0});
    push_quad({x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {1, 0, 0});
    push_quad({x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {-1, 0, 0});

    scene::Primitive p;
    p.first_index = 0;
    p.index_count = u32(m.indices.size());
    p.flags = flags;
    m.primitives.push_back(p);
    model.meshes.push_back(std::move(m));
    return model;
}

RtGpuInstance make_instance(const RtSubBlas& sub, const Mat4& xf, uint32_t flags, uint32_t node_base = 0,
                            uint32_t tri_base = 0) {
    RtGpuInstance inst{};
    const Mat4 inv = affine_inverse(xf);
    std::memcpy(inst.inv_model, inv.m.data(), sizeof(inst.inv_model));
    std::memcpy(inst.model, xf.m.data(), sizeof(inst.model));
    inst.blas_node_offset = node_base + sub.node_offset;
    inst.blas_tri_offset = tri_base + sub.tri_offset;
    inst.flags = flags;
    inst.tint_lamp[0] = inst.tint_lamp[1] = inst.tint_lamp[2] = 1.0f;
    return inst;
}

} // namespace

TEST(rt_bvh_pack_unpack_normal) {
    const Vec3 dirs[] = {
        {1, 0, 0}, {0, 1, 0}, {0, 0, -1}, normalize(Vec3{0.3f, 0.8f, -0.5f}), normalize(Vec3{-0.7f, -0.2f, 0.6f}),
    };
    for (const Vec3& d : dirs) {
        const Vec3 u = rt_unpack_snorm8x3(rt_pack_snorm8x3(d));
        CHECK(dot(d, u) > 0.995f);
    }
}

TEST(rt_bvh_source_filters_and_flags) {
    scene::Model model = make_box_model(1.0f, 1.0f, 1.0f, scene::kTintable);
    // Add an LOD 1 mesh that must be ignored.
    scene::Mesh lod1 = model.meshes[0];
    lod1.lod = 1;
    model.meshes.push_back(lod1);

    // Add a glass primitive and a brake-lamp primitive.
    scene::Mesh extra = make_box_model(0.5f, 0.5f, 0.5f, scene::kGlass).meshes[0];
    extra.primitives[0].material.valid = true;
    extra.primitives[0].material.lamp_emission[0] = 1.5f;
    model.meshes.push_back(extra);

    // Attach a red texture to mesh 0.
    scene::Texture tex;
    tex.width = 2;
    tex.height = 2;
    tex.rgba = scene::Texels(std::vector<u32>(4, 0xFF0000FFu)); // R=255, G=0, B=0, A=255
    model.textures.push_back(tex);
    model.meshes[0].primitives[0].texture = 0;

    auto src = build_rt_source(model);
    CHECK(src != nullptr);
    // 12 tris from mesh 0 + 12 tris from extra (LOD 1 skipped).
    CHECK(src->tris.size() == 24);
    CHECK((src->tris[0].flags & kRtTriTintable) != 0);
    CHECK((src->tris[0].albedo_rough & 0xFFu) > 200u);       // red channel high
    CHECK(((src->tris[0].albedo_rough >> 8) & 0xFFu) < 20u); // green channel low
    CHECK((src->tris[12].flags & kRtTriGlass) != 0);
    CHECK((src->tris[12].flags & kRtTriBrakeLamp) != 0);
}

TEST(rt_bvh_tlas_and_instance_transforms) {
    scene::Model car_m = make_box_model(1.0f, 0.5f, 2.0f, scene::kTintable);
    scene::Model glass_m = make_box_model(0.5f, 0.5f, 0.5f, scene::kGlass);
    auto car_src = build_rt_source(car_m);
    auto glass_src = build_rt_source(glass_m);
    auto car_blas = build_rt_blas(*car_src);
    auto glass_blas = build_rt_blas(*glass_src);
    CHECK(car_blas && glass_blas);

    // Concatenate BLAS pools as RtScene does.
    std::vector<RtGpuNode> blas_nodes = car_blas->nodes;
    std::vector<RtGpuTri> blas_tris = car_blas->tris;
    const uint32_t glass_node_base = uint32_t(blas_nodes.size());
    const uint32_t glass_tri_base = uint32_t(blas_tris.size());
    blas_nodes.insert(blas_nodes.end(), glass_blas->nodes.begin(), glass_blas->nodes.end());
    blas_tris.insert(blas_tris.end(), glass_blas->tris.begin(), glass_blas->tris.end());

    // Place car 1 at (0, 0.5, -10) rotated 90 deg about Y, and glass box at (0, 0.5, -5).
    const Mat4 xf_car = translate({0.0f, 0.5f, -10.0f}) * rotate_y(1.5707963f);
    const Mat4 xf_glass = translate({0.0f, 0.5f, -5.0f});

    std::vector<RtGpuInstance> insts;
    std::vector<RtAabb> bounds;
    insts.push_back(make_instance(car_blas->whole, xf_car, kRtInstIsCar | kRtInstShadowSun | kRtInstShadowLight | kRtInstReflect));
    bounds.push_back(transform_rt_aabb(car_blas->whole.bounds, xf_car));

    insts.push_back(make_instance(glass_blas->whole, xf_glass, kRtInstShadowLight | kRtInstReflect | kRtInstHideGlass,
                                  glass_node_base, glass_tri_base));
    bounds.push_back(transform_rt_aabb(glass_blas->whole.bounds, xf_glass));

    std::vector<RtGpuNode> tlas_nodes;
    build_rt_tlas(insts, bounds, tlas_nodes);
    CHECK(!tlas_nodes.empty());

    // Ray along -Z from origin: glass has kRtInstHideGlass so ray passes through it and hits the car at z = -9.0
    // (car had hx=1, hz=2, rotated 90 deg so half-extent along Z is 1.0 -> front face at z = -9.0).
    const RtCpuHit hit = rt_trace_cpu_closest({0.0f, 0.5f, 0.0f}, {0.0f, 0.0f, -1.0f}, 0.01f, 100.0f,
                                              kRtInstReflect, tlas_nodes, insts, blas_nodes, blas_tris);
    CHECK(hit.hit);
    CHECK(std::fabs(hit.t - 9.0f) < 1e-3f);
    CHECK(dot(hit.normal_world, Vec3{0.0f, 0.0f, 1.0f}) > 0.98f);

    // Shadow-sun ray from above the car hits; off to the side misses.
    CHECK(rt_trace_cpu_any({0.0f, 0.0f, -10.0f}, {0.0f, 1.0f, 0.0f}, 0.01f, 50.0f, kRtInstShadowSun,
                           tlas_nodes, insts, blas_nodes, blas_tris));
    CHECK(!rt_trace_cpu_any({10.0f, 0.0f, -10.0f}, {0.0f, 1.0f, 0.0f}, 0.01f, 50.0f, kRtInstShadowSun,
                            tlas_nodes, insts, blas_nodes, blas_tris));
}

TEST(rt_bvh_node_buckets_and_grid_stress) {
    // 32x32 quad grid (2048 tris) split across 4 course nodes.
    scene::Model model;
    for (int node = 0; node < 4; ++node) {
        scene::Mesh m;
        m.lod = 0;
        m.node = node;
        const float x_off = float(node) * 8.0f;
        for (int gz = 0; gz < 16; ++gz) {
            for (int gx = 0; gx < 8; ++gx) {
                const u32 b = u32(m.vertices.size());
                const float x0 = x_off + float(gx), z0 = float(gz);
                auto mk = [](float x, float z) {
                    scene::Vertex v;
                    v.pos[0] = x; v.pos[1] = 0.0f; v.pos[2] = z;
                    v.normal[1] = 1.0f;
                    return v;
                };
                m.vertices.push_back(mk(x0, z0));
                m.vertices.push_back(mk(x0 + 1.0f, z0));
                m.vertices.push_back(mk(x0 + 1.0f, z0 + 1.0f));
                m.vertices.push_back(mk(x0, z0 + 1.0f));
                m.indices.insert(m.indices.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
            }
        }
        scene::Primitive p;
        p.first_index = 0;
        p.index_count = u32(m.indices.size());
        p.flags = scene::kUnlit;
        m.primitives.push_back(p);
        model.meshes.push_back(std::move(m));
    }

    auto src = build_rt_source(model);
    CHECK(src && src->has_nodes && src->node_ranges.size() == 4);
    auto blas = build_rt_blas(*src);
    CHECK(blas && blas->by_node.size() == 4);

    // Submit only nodes 0 and 2 into TLAS: ray over node 2 hits, ray over node 1 misses.
    std::vector<RtGpuInstance> insts;
    std::vector<RtAabb> bounds;
    for (int n : {0, 2}) {
        insts.push_back(make_instance(blas->by_node[size_t(n)], Mat4::identity(), kRtInstShadowLight | kRtInstReflect));
        bounds.push_back(blas->by_node[size_t(n)].bounds);
    }
    std::vector<RtGpuNode> tlas_nodes;
    build_rt_tlas(insts, bounds, tlas_nodes);

    // Hit over node 2 (x = 19.3, z = 7.4).
    const RtCpuHit h_hit = rt_trace_cpu_closest({19.3f, 5.0f, 7.4f}, {0.0f, -1.0f, 0.0f}, 0.01f, 20.0f,
                                                kRtInstReflect, tlas_nodes, insts, blas->nodes, blas->tris);
    CHECK(h_hit.hit);
    CHECK(std::fabs(h_hit.t - 5.0f) < 1e-3f);

    // Miss over excluded node 1 (x = 11.3, z = 7.4).
    const RtCpuHit h_miss = rt_trace_cpu_closest({11.3f, 5.0f, 7.4f}, {0.0f, -1.0f, 0.0f}, 0.01f, 20.0f,
                                                 kRtInstReflect, tlas_nodes, insts, blas->nodes, blas->tris);
    CHECK(!h_miss.hit);
}

// A tree built on the worker matches one built in place; a build whose model let go before the worker reached it is
// skipped (its triangles freed, no tree).
TEST(rt_bvh_async_build) {
    const scene::Model model = make_box_model(1.0f, 2.0f, 3.0f);
    const std::unique_ptr<RtModelSource> src = build_rt_source(model);
    CHECK(src != nullptr);
    const std::unique_ptr<RtModelBlas> direct = build_rt_blas(*src);

    auto build = std::make_shared<RtBlasBuild>();
    build->source = build_rt_source(model);
    auto dropped = std::make_shared<RtBlasBuild>();
    dropped->source = build_rt_source(model);
    std::weak_ptr<RtBlasBuild> dropped_seen = dropped;
    build_rt_blas_async(build);
    build_rt_blas_async(dropped);
    dropped.reset();
    for (int i = 0; i < 2000 && !build->done.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(build->done.load(std::memory_order_acquire));
    CHECK(build->source == nullptr);
    CHECK(build->blas != nullptr);
    if (build->blas && direct) {
        CHECK(build->blas->nodes.size() == direct->nodes.size());
        CHECK(build->blas->tris.size() == direct->tris.size());
        CHECK(std::memcmp(build->blas->tris.data(), direct->tris.data(), direct->tris.size() * sizeof(RtGpuTri)) == 0);
    }
    for (int i = 0; i < 2000 && !dropped_seen.expired(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(dropped_seen.expired());
}
