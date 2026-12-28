#include "render/rt_bvh.h"

#include "base/log.h"
#include "render/gpu_context.h"
#include "render/gpu_model.h"
#include "render/view3d.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace gt3r::render {

namespace {

std::atomic<uint64_t> g_next_blas_id{1};

constexpr uint32_t kSahBins = 12;
constexpr uint32_t kMaxLeafTris = 4;
constexpr uint32_t kMaxLeafInsts = 1;
// The deepest a tree is built: the shaders' traversal stacks hold one entry a level (cinema_rt_*.comp: 20 for a model's
// tree, the smallest of theirs, 12 for the scene's), so no node past them is ever dropped; deeper, a leaf takes the rest.
constexpr int kMaxBlasDepth = 20;
constexpr int kMaxTlasDepth = 12;

inline uint8_t to_u8(float x) {
    return uint8_t(std::clamp(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f), 0l, 255l));
}

inline int8_t to_s8(float x) {
    return int8_t(std::clamp(std::lround(std::clamp(x, -1.0f, 1.0f) * 127.0f), -127l, 127l));
}

inline float axis_of(const Vec3& v, int axis) {
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

inline void sample_tex_rgba(const scene::Texture& t, float u, float v, const float uv_region[4], float out[4]) {
    if (t.width == 0 || t.height == 0 || t.rgba.size() < size_t(t.width) * t.height) {
        out[0] = out[1] = out[2] = out[3] = 1.0f;
        return;
    }
    if (uv_region[2] > uv_region[0]) u = std::clamp(u, uv_region[0], uv_region[2]);
    if (uv_region[3] > uv_region[1]) v = std::clamp(v, uv_region[1], uv_region[3]);
    if (t.clamp_u) {
        u = std::clamp(u, 0.0f, 0.9999f);
    } else {
        u = u - std::floor(u);
    }
    if (t.clamp_v) {
        v = std::clamp(v, 0.0f, 0.9999f);
    } else {
        v = v - std::floor(v);
    }
    const u32 x = std::min<u32>(u32(u * float(t.width)), t.width - 1);
    const u32 y = std::min<u32>(u32(v * float(t.height)), t.height - 1);
    const u32 px = t.rgba[size_t(y) * t.width + x];
    out[0] = float(px & 0xFFu) * (1.0f / 255.0f);
    out[1] = float((px >> 8) & 0xFFu) * (1.0f / 255.0f);
    out[2] = float((px >> 16) & 0xFFu) * (1.0f / 255.0f);
    out[3] = float((px >> 24) & 0xFFu) * (1.0f / 255.0f);
}

struct BuildPrim {
    RtAabb bounds;
    Vec3 centroid;
    uint32_t index = 0;
};

struct SahBin {
    RtAabb bounds;
    uint32_t count = 0;
};

void build_bvh_recursive(std::vector<RtGpuNode>& nodes, uint32_t base_node, uint32_t node_rel,
                         std::vector<BuildPrim>& prims, uint32_t start, uint32_t end, uint32_t base_prim,
                         uint32_t max_leaf, float trav_cost, int depth, int max_depth) {
    RtAabb box;
    RtAabb cbox;
    for (uint32_t i = start; i < end; ++i) {
        box.expand(prims[i].bounds);
        cbox.expand(prims[i].centroid);
    }

    const uint32_t count = end - start;
    RtGpuNode& node = nodes[base_node + node_rel];
    node.bmin[0] = box.lo.x;
    node.bmin[1] = box.lo.y;
    node.bmin[2] = box.lo.z;
    node.bmax[0] = box.hi.x;
    node.bmax[1] = box.hi.y;
    node.bmax[2] = box.hi.z;

    if (count <= max_leaf || depth >= max_depth) {
        node.left_or_first = start - base_prim;
        node.count = count;
        return;
    }

    const Vec3 cext = cbox.hi - cbox.lo;
    if (std::max({cext.x, cext.y, cext.z}) < 1e-6f) {
        node.left_or_first = start - base_prim;
        node.count = count;
        return;
    }

    // Binned SAH across all 3 axes.
    const float parent_area = std::max(box.surface_area(), 1e-12f);
    float best_cost = float(count); // leaf cost = count * 1.0
    int best_axis = -1;
    uint32_t best_split_bin = 0;

    for (int axis = 0; axis < 3; ++axis) {
        const float lo = axis_of(cbox.lo, axis);
        const float hi = axis_of(cbox.hi, axis);
        const float span = hi - lo;
        if (span < 1e-6f) continue;

        SahBin bins[kSahBins]{};
        const float scale = float(kSahBins) / span;
        for (uint32_t i = start; i < end; ++i) {
            const float c = axis_of(prims[i].centroid, axis);
            uint32_t b = uint32_t((c - lo) * scale);
            if (b >= kSahBins) b = kSahBins - 1;
            bins[b].count++;
            bins[b].bounds.expand(prims[i].bounds);
        }

        float left_area[kSahBins - 1]{};
        uint32_t left_count[kSahBins - 1]{};
        RtAabb lbox;
        uint32_t lcnt = 0;
        for (uint32_t b = 0; b < kSahBins - 1; ++b) {
            lcnt += bins[b].count;
            if (bins[b].count > 0) lbox.expand(bins[b].bounds);
            left_count[b] = lcnt;
            left_area[b] = lcnt > 0 ? lbox.surface_area() : 0.0f;
        }

        RtAabb rbox;
        uint32_t rcnt = 0;
        for (int b = int(kSahBins) - 1; b > 0; --b) {
            rcnt += bins[b].count;
            if (bins[b].count > 0) rbox.expand(bins[b].bounds);
            const uint32_t lc = left_count[b - 1];
            if (lc == 0 || rcnt == 0) continue;
            const float cost = trav_cost + (float(lc) * left_area[b - 1] + float(rcnt) * rbox.surface_area()) / parent_area;
            if (cost < best_cost) {
                best_cost = cost;
                best_axis = axis;
                best_split_bin = uint32_t(b);
            }
        }
    }

    uint32_t mid = start;
    if (best_axis >= 0) {
        const float lo = axis_of(cbox.lo, best_axis);
        const float span = axis_of(cbox.hi, best_axis) - lo;
        const float scale = float(kSahBins) / span;
        auto it = std::partition(prims.begin() + std::ptrdiff_t(start), prims.begin() + std::ptrdiff_t(end),
                                 [&](const BuildPrim& p) {
                                     uint32_t b = uint32_t((axis_of(p.centroid, best_axis) - lo) * scale);
                                     if (b >= kSahBins) b = kSahBins - 1;
                                     return b < best_split_bin;
                                 });
        mid = uint32_t(it - prims.begin());
    }

    // Fallback to median split if SAH didn't beat leaf cost (when leaf is still large) or partition degenerated.
    if (mid == start || mid == end) {
        if (best_axis < 0 && count <= max_leaf * 2) {
            node.left_or_first = start - base_prim;
            node.count = count;
            return;
        }
        int axis = 0;
        if (cext.y > cext.x && cext.y >= cext.z) axis = 1;
        else if (cext.z > cext.x && cext.z >= cext.y) axis = 2;
        mid = start + count / 2;
        std::nth_element(prims.begin() + std::ptrdiff_t(start), prims.begin() + std::ptrdiff_t(mid),
                         prims.begin() + std::ptrdiff_t(end),
                         [axis](const BuildPrim& a, const BuildPrim& b) {
                             return axis_of(a.centroid, axis) < axis_of(b.centroid, axis);
                         });
    }

    const uint32_t left_abs = uint32_t(nodes.size());
    const uint32_t left_rel = left_abs - base_node;
    nodes[base_node + node_rel].left_or_first = left_rel;
    nodes[base_node + node_rel].count = 0;
    nodes.resize(left_abs + 2);

    build_bvh_recursive(nodes, base_node, left_rel, prims, start, mid, base_prim, max_leaf, trav_cost, depth + 1, max_depth);
    build_bvh_recursive(nodes, base_node, left_rel + 1, prims, mid, end, base_prim, max_leaf, trav_cost, depth + 1, max_depth);
}

RtSubBlas build_sub_blas(const std::vector<RtGpuTri>& src_tris, uint32_t first, uint32_t count,
                         std::vector<RtGpuNode>& out_nodes, std::vector<RtGpuTri>& out_tris) {
    RtSubBlas sub;
    if (count == 0) return sub;

    std::vector<BuildPrim> prims(count);
    for (uint32_t i = 0; i < count; ++i) {
        const RtGpuTri& t = src_tris[first + i];
        const Vec3 v0{t.v0[0], t.v0[1], t.v0[2]};
        const Vec3 v1 = v0 + Vec3{t.e1[0], t.e1[1], t.e1[2]};
        const Vec3 v2 = v0 + Vec3{t.e2[0], t.e2[1], t.e2[2]};
        RtAabb b;
        b.expand(v0);
        b.expand(v1);
        b.expand(v2);
        prims[i].bounds = b;
        prims[i].centroid = (v0 + v1 + v2) * (1.0f / 3.0f);
        prims[i].index = first + i;
    }

    sub.node_offset = uint32_t(out_nodes.size());
    sub.tri_offset = uint32_t(out_tris.size());
    out_nodes.emplace_back();

    build_bvh_recursive(out_nodes, sub.node_offset, 0, prims, 0, count, 0, kMaxLeafTris, 0.5f, 0, kMaxBlasDepth);

    sub.node_count = uint32_t(out_nodes.size()) - sub.node_offset;
    sub.tri_count = count;
    const RtGpuNode& root = out_nodes[sub.node_offset];
    sub.bounds.lo = {root.bmin[0], root.bmin[1], root.bmin[2]};
    sub.bounds.hi = {root.bmax[0], root.bmax[1], root.bmax[2]};

    out_tris.reserve(out_tris.size() + count);
    for (uint32_t i = 0; i < count; ++i) {
        out_tris.push_back(src_tris[prims[i].index]);
    }
    return sub;
}

inline bool intersect_aabb(const Vec3& orig, const Vec3& inv_dir, const float bmin[3], const float bmax[3],
                           float t_min, float t_max, float& out_t) {
    const float tx0 = (bmin[0] - orig.x) * inv_dir.x;
    const float tx1 = (bmax[0] - orig.x) * inv_dir.x;
    const float ty0 = (bmin[1] - orig.y) * inv_dir.y;
    const float ty1 = (bmax[1] - orig.y) * inv_dir.y;
    const float tz0 = (bmin[2] - orig.z) * inv_dir.z;
    const float tz1 = (bmax[2] - orig.z) * inv_dir.z;
    const float tmin = std::max({t_min, std::min(tx0, tx1), std::min(ty0, ty1), std::min(tz0, tz1)});
    const float tmax = std::min({t_max, std::max(tx0, tx1), std::max(ty0, ty1), std::max(tz0, tz1)});
    out_t = tmin;
    return tmax >= tmin;
}

inline bool intersect_tri_mt(const Vec3& orig, const Vec3& dir, float t_min, float t_max, const RtGpuTri& tri,
                             float& out_t, float& out_u, float& out_v) {
    const Vec3 v0{tri.v0[0], tri.v0[1], tri.v0[2]};
    const Vec3 e1{tri.e1[0], tri.e1[1], tri.e1[2]};
    const Vec3 e2{tri.e2[0], tri.e2[1], tri.e2[2]};
    const Vec3 h = cross(dir, e2);
    const float a = dot(e1, h);
    if (std::abs(a) < 1e-8f) return false;
    const float f = 1.0f / a;
    const Vec3 s = orig - v0;
    const float u = f * dot(s, h);
    if (u < 0.0f || u > 1.0f) return false;
    const Vec3 q = cross(s, e1);
    const float v = f * dot(dir, q);
    if (v < 0.0f || u + v > 1.0f) return false;
    const float t = f * dot(e2, q);
    if (t < t_min || t > t_max) return false;
    out_t = t;
    out_u = u;
    out_v = v;
    return true;
}

inline Vec3 safe_inv_dir(const Vec3& d) {
    auto inv = [](float c) { return std::abs(c) > 1e-9f ? (1.0f / c) : (c >= 0.0f ? 1e9f : -1e9f); };
    return {inv(d.x), inv(d.y), inv(d.z)};
}

inline Vec3 transform_point_col(const float m[16], const Vec3& p) {
    return {
        m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
        m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
        m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14],
    };
}

inline Vec3 transform_dir_col(const float m[16], const Vec3& d) {
    return {
        m[0] * d.x + m[4] * d.y + m[8] * d.z,
        m[1] * d.x + m[5] * d.y + m[9] * d.z,
        m[2] * d.x + m[6] * d.y + m[10] * d.z,
    };
}

inline uint32_t align16(uint32_t n) { return (n + 15u) & ~15u; }

inline bool is_identity_mat4(const Mat4& m) {
    return m.m[0] == 1.0f && m.m[1] == 0.0f && m.m[2] == 0.0f && m.m[3] == 0.0f &&
           m.m[4] == 0.0f && m.m[5] == 1.0f && m.m[6] == 0.0f && m.m[7] == 0.0f &&
           m.m[8] == 0.0f && m.m[9] == 0.0f && m.m[10] == 1.0f && m.m[11] == 0.0f &&
           m.m[12] == 0.0f && m.m[13] == 0.0f && m.m[14] == 0.0f && m.m[15] == 1.0f;
}

// Appends a compact SAH BVH2 over `sub_insts`/`sub_bounds` into `out_nodes`/`out_insts`,
// returning the root node index in `out_nodes` (or ~0u if empty).
uint32_t append_sub_tlas(const std::vector<RtGpuInstance>& sub_insts, const std::vector<RtAabb>& sub_bounds,
                         std::vector<RtGpuInstance>& out_insts, std::vector<RtGpuNode>& out_nodes) {
    const uint32_t n = uint32_t(sub_insts.size());
    if (n == 0 || sub_bounds.size() != n) return ~0u;

    std::vector<BuildPrim> prims(n);
    for (uint32_t i = 0; i < n; ++i) {
        prims[i].bounds = sub_bounds[i];
        prims[i].centroid = sub_bounds[i].centroid();
        prims[i].index = i;
    }

    const uint32_t root_idx = uint32_t(out_nodes.size());
    const uint32_t inst_base = uint32_t(out_insts.size());
    out_nodes.emplace_back();
    build_bvh_recursive(out_nodes, root_idx, 0, prims, 0, n, 0, kMaxLeafInsts, 0.12f, 0, kMaxTlasDepth);

    // Offset leaf primitive indices by `inst_base` so shaders index `tlas_insts[tfirst + ii]` directly.
    for (uint32_t ni = root_idx; ni < uint32_t(out_nodes.size()); ++ni) {
        if (out_nodes[ni].count > 0u) {
            out_nodes[ni].left_or_first += inst_base;
        }
    }
    out_insts.reserve(out_insts.size() + n);
    for (uint32_t i = 0; i < n; ++i) {
        out_insts.push_back(sub_insts[prims[i].index]);
    }
    return root_idx;
}

} // namespace

void RtAabb::expand(const Vec3& p) {
    lo.x = std::min(lo.x, p.x);
    lo.y = std::min(lo.y, p.y);
    lo.z = std::min(lo.z, p.z);
    hi.x = std::max(hi.x, p.x);
    hi.y = std::max(hi.y, p.y);
    hi.z = std::max(hi.z, p.z);
}

void RtAabb::expand(const RtAabb& o) {
    if (!o.valid()) return;
    expand(o.lo);
    expand(o.hi);
}

float RtAabb::surface_area() const {
    if (!valid()) return 0.0f;
    const Vec3 d = hi - lo;
    return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
}

uint32_t rt_pack_snorm8x3(const Vec3& n) {
    const float len = length(n);
    const Vec3 u = len > 1e-6f ? (n * (1.0f / len)) : Vec3{0.0f, 1.0f, 0.0f};
    const uint32_t x = uint32_t(uint8_t(to_s8(u.x)));
    const uint32_t y = uint32_t(uint8_t(to_s8(u.y)));
    const uint32_t z = uint32_t(uint8_t(to_s8(u.z)));
    return x | (y << 8) | (z << 16);
}

Vec3 rt_unpack_snorm8x3(uint32_t p) {
    const int8_t sx = int8_t(p & 0xFFu);
    const int8_t sy = int8_t((p >> 8) & 0xFFu);
    const int8_t sz = int8_t((p >> 16) & 0xFFu);
    Vec3 v{float(sx) * (1.0f / 127.0f), float(sy) * (1.0f / 127.0f), float(sz) * (1.0f / 127.0f)};
    const float len = length(v);
    return len > 1e-5f ? (v * (1.0f / len)) : Vec3{0.0f, 1.0f, 0.0f};
}

uint32_t rt_pack_rgba8(float r, float g, float b, float a) {
    return uint32_t(to_u8(r)) | (uint32_t(to_u8(g)) << 8) | (uint32_t(to_u8(b)) << 16) | (uint32_t(to_u8(a)) << 24);
}

RtAabb transform_rt_aabb(const RtAabb& box, const Mat4& m) {
    RtAabb out;
    if (!box.valid()) return out;
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const Vec3 c{ix ? box.hi.x : box.lo.x, iy ? box.hi.y : box.lo.y, iz ? box.hi.z : box.lo.z};
                out.expand(m.transform_point(c));
            }
        }
    }
    return out;
}

std::unique_ptr<RtModelSource> build_rt_source(const scene::Model& model) {
    auto src = std::make_unique<RtModelSource>();

    int max_node = -1;
    size_t est_tris = 0;
    for (const scene::Mesh& mesh : model.meshes) {
        if (mesh.lod != 0) continue;
        if (mesh.node > max_node) max_node = mesh.node;
        for (const scene::Primitive& p : mesh.primitives) est_tris += p.index_count / 3;
    }
    if (est_tris == 0) return nullptr;

    const bool bucket_by_node = max_node >= 0;
    std::vector<std::vector<RtGpuTri>> buckets;
    if (bucket_by_node) {
        buckets.resize(size_t(max_node) + 1);
    } else {
        src->tris.reserve(est_tris);
    }

    for (const scene::Mesh& mesh : model.meshes) {
        if (mesh.lod != 0 || mesh.vertices.empty() || mesh.indices.empty()) continue;
        const Mat4 xf = Mat4::from(mesh.transform);
        const size_t nv = mesh.vertices.size();

        auto& dst = bucket_by_node ? buckets[size_t(std::max(mesh.node, 0))] : src->tris;

        for (const scene::Primitive& prim : mesh.primitives) {
            const u32 pf = prim.flags;
            // Skip depth-only, alpha-mask, multiply, and coplanar overlay passes.
            if (pf & (scene::kDepthOnly | scene::kAlphaOnly | scene::kMultiplyDest | scene::kCoplanarOverlay)) continue;

            const float lamp_max = prim.material.valid
                ? std::max({prim.material.lamp_emission[0], prim.material.lamp_emission[1], prim.material.lamp_emission[2]})
                : 0.0f;
            const float emit_max = prim.material.valid
                ? std::max({prim.material.emission[0], prim.material.emission[1], prim.material.emission[2]})
                : 0.0f;
            const bool has_lamp = lamp_max > 0.05f;
            const bool has_emit = emit_max > 0.05f;

            // Skip additive reflection/sheen overlays unless they are actual emissive lamps.
            if ((pf & scene::kAdditive) && !has_lamp && !has_emit) continue;
            // Skip pure reflection overlay passes (car kEnvironmentMap overlays duplicate the base body).
            if ((pf & scene::kEnvironmentMap) && (pf & (scene::kAlphaBlend | scene::kDestAlphaAdd | scene::kDestAlphaTest)))
                continue;
            // Skip translucent non-depth-writing decals (skidmarks, light shafts) unless glass or lamp.
            const bool is_glass = (pf & scene::kGlass) != 0;
            if ((pf & scene::kAlphaBlend) && (pf & scene::kNoDepthWrite) && !is_glass && !has_lamp && !has_emit) continue;

            const scene::Texture* tex = (prim.texture >= 0 && size_t(prim.texture) < model.textures.size())
                                            ? &model.textures[size_t(prim.texture)]
                                            : nullptr;
            const float alpha_thresh = prim.alpha_ref >= 0.0f ? prim.alpha_ref : 0.35f;
            const bool alpha_test = (pf & scene::kAlphaTest) != 0;
            const float vc_scale = (pf & scene::kVertexColor2x) ? (255.0f / 128.0f) : 1.0f;

            const u32 end = std::min<u32>(prim.first_index + prim.index_count, u32(mesh.indices.size()));
            const u32 tri_end = prim.first_index + (end > prim.first_index ? ((end - prim.first_index) / 3) * 3 : 0);

            for (u32 i = prim.first_index; i < tri_end; i += 3) {
                const u32 ia = mesh.indices[i];
                const u32 ib = mesh.indices[i + 1];
                const u32 ic = mesh.indices[i + 2];
                if (ia >= nv || ib >= nv || ic >= nv) continue;

                const scene::Vertex& va = mesh.vertices[ia];
                const scene::Vertex& vb = mesh.vertices[ib];
                const scene::Vertex& vc = mesh.vertices[ic];

                const Vec3 p0 = xf.transform_point({va.pos[0], va.pos[1], va.pos[2]});
                const Vec3 p1 = xf.transform_point({vb.pos[0], vb.pos[1], vb.pos[2]});
                const Vec3 p2 = xf.transform_point({vc.pos[0], vc.pos[1], vc.pos[2]});
                const Vec3 e1 = p1 - p0;
                const Vec3 e2 = p2 - p0;
                const Vec3 gnorm = cross(e1, e2);
                const float garea2 = dot(gnorm, gnorm);
                if (garea2 < 1e-12f) continue;
                const Vec3 face_n = gnorm * (1.0f / std::sqrt(garea2));

                auto xform_n = [&](const float n[3]) {
                    const Vec3 d = transform_dir_col(xf.m.data(), {n[0], n[1], n[2]});
                    const float l = length(d);
                    return l > 1e-4f ? (d * (1.0f / l)) : face_n;
                };
                const Vec3 n0 = xform_n(va.normal);
                const Vec3 n1 = xform_n(vb.normal);
                const Vec3 n2 = xform_n(vc.normal);

                // Average vertex color across the 3 corners.
                auto vcol_avg = [&](int shift) {
                    const float c0 = float((va.color >> shift) & 0xFFu);
                    const float c1 = float((vb.color >> shift) & 0xFFu);
                    const float c2 = float((vc.color >> shift) & 0xFFu);
                    return (c0 + c1 + c2) * (1.0f / (3.0f * 255.0f));
                };
                float vr = vcol_avg(0) * vc_scale;
                float vg = vcol_avg(8) * vc_scale;
                float vb_c = vcol_avg(16) * vc_scale;
                const float va_c = vcol_avg(24);

                // Sample texture at 3 corners + centroid so BVH triangles carry real surface colors,
                // and track the peak texel so striped night signs (chevrons, neon, windows) stay emissive.
                float tr = 1.0f, tg = 1.0f, tb = 1.0f, ta = 1.0f;
                float peak_r = 0.0f, peak_g = 0.0f, peak_b = 0.0f, peak_mx = 0.0f;
                if (tex && tex->width > 0 && tex->height > 0 && !tex->rgba.empty()) {
                    float s0[4], s1[4], s2[4], sc[4];
                    const float cu = (va.uv[0] + vb.uv[0] + vc.uv[0]) * (1.0f / 3.0f);
                    const float cv = (va.uv[1] + vb.uv[1] + vc.uv[1]) * (1.0f / 3.0f);
                    sample_tex_rgba(*tex, va.uv[0], va.uv[1], prim.uv_region, s0);
                    sample_tex_rgba(*tex, vb.uv[0], vb.uv[1], prim.uv_region, s1);
                    sample_tex_rgba(*tex, vc.uv[0], vc.uv[1], prim.uv_region, s2);
                    sample_tex_rgba(*tex, cu, cv, prim.uv_region, sc);
                    tr = (s0[0] + s1[0] + s2[0] + sc[0] * 2.0f) * 0.2f;
                    tg = (s0[1] + s1[1] + s2[1] + sc[1] * 2.0f) * 0.2f;
                    tb = (s0[2] + s1[2] + s2[2] + sc[2] * 2.0f) * 0.2f;
                    ta = (s0[3] + s1[3] + s2[3] + sc[3] * 2.0f) * 0.2f;
                    const float* samps[4] = {s0, s1, s2, sc};
                    for (const float* sp : samps) {
                        const float pm = std::max({sp[0], sp[1], sp[2]});
                        if (pm > peak_mx) {
                            peak_mx = pm;
                            peak_r = sp[0];
                            peak_g = sp[1];
                            peak_b = sp[2];
                        }
                    }
                }

                // Skip empty alpha-tested cards (fence/tree transparent margins).
                if (alpha_test && (ta * va_c) <= alpha_thresh * 0.65f) continue;

                float r = tr * vr;
                float g = tg * vg;
                float b = tb * vb_c;
                if (prim.material.valid && !(pf & scene::kUnlit)) {
                    r *= prim.material.diffuse[0];
                    g *= prim.material.diffuse[1];
                    b *= prim.material.diffuse[2];
                }
                r = std::clamp(r, 0.0f, 1.0f);
                g = std::clamp(g, 0.0f, 1.0f);
                b = std::clamp(b, 0.0f, 1.0f);

                uint32_t tflags = 0;
                if (pf & scene::kDoubleSided) tflags |= kRtTriDoubleSided;
                if (pf & scene::kTintable) tflags |= kRtTriTintable;
                if (is_glass) tflags |= kRtTriGlass;
                if (alpha_test) tflags |= kRtTriAlphaCutout;
                if (pf & scene::kUnlit) tflags |= kRtTriUnlitCourse;

                float rough = 0.85f;
                if (is_glass) {
                    rough = 0.08f;
                } else if (pf & (scene::kFrameAlpha | scene::kTintable | scene::kEnvironmentMap)) {
                    tflags |= kRtTriCarPaint;
                    rough = 0.22f;
                } else if ((pf & scene::kUnlit) && face_n.y > 0.90f) {
                    const float mx = std::max({r, g, b});
                    const float mn = std::min({r, g, b});
                    const float sat = mx - mn;
                    const bool green_dom = (g - std::max(r, b)) > 0.08f;
                    if (!green_dom && sat < 0.26f) {
                        tflags |= kRtTriRoad;
                        rough = 0.55f;
                    }
                }

                float er = 0.0f, eg = 0.0f, eb = 0.0f, eboost = 0.0f;
                if (has_lamp) {
                    tflags |= kRtTriBrakeLamp;
                    const float m = std::max(lamp_max, 1e-4f);
                    er = prim.material.lamp_emission[0] / m;
                    eg = prim.material.lamp_emission[1] / m;
                    eb = prim.material.lamp_emission[2] / m;
                    eboost = std::clamp(m * 0.5f, 0.0f, 1.0f); // scaled at trace time by inst.lamp
                } else if (has_emit) {
                    const float m = std::max(emit_max, 1e-4f);
                    er = (prim.material.emission[0] / m) * tr;
                    eg = (prim.material.emission[1] / m) * tg;
                    eb = (prim.material.emission[2] / m) * tb;
                    eboost = std::clamp(m / 8.0f, 0.0f, 1.0f);
                } else if (pf & scene::kUnlit) {
                    // Tag bright course texels (night neon, glowing chevron boards, lit storefronts, tunnel lamps).
                    // Use the peak sampled texel modulated by vertex color so striped signs (e.g. orange+grey
                    // chevrons) don't average below the threshold and still bounce colored area light!
                    const float pr = std::clamp(peak_r * vr, r, 1.0f);
                    const float pg = std::clamp(peak_g * vg, g, 1.0f);
                    const float pb = std::clamp(peak_b * vb_c, b, 1.0f);
                    const float mx = std::max({pr, pg, pb});
                    const float mn = std::min({pr, pg, pb});
                    const float sat = mx - mn;
                    // Luminous signs/storefronts (high peak) OR saturated glowing signage (amber/red/cyan neon).
                    if (mx > 0.62f || (mx > 0.50f && sat > 0.32f)) {
                        const float k = std::clamp((mx - 0.52f) / 0.42f, 0.0f, 1.0f);
                        er = pr;
                        eg = pg;
                        eb = pb;
                        eboost = std::clamp((0.28f + 0.68f * k * k) * (1.0f + sat * 0.5f), 0.0f, 1.0f);
                    }
                }

                RtGpuTri tri{};
                tri.v0[0] = p0.x;
                tri.v0[1] = p0.y;
                tri.v0[2] = p0.z;
                tri.albedo_rough = rt_pack_rgba8(r, g, b, rough);
                tri.e1[0] = e1.x;
                tri.e1[1] = e1.y;
                tri.e1[2] = e1.z;
                tri.emit_boost = rt_pack_rgba8(er, eg, eb, eboost);
                tri.e2[0] = e2.x;
                tri.e2[1] = e2.y;
                tri.e2[2] = e2.z;
                tri.n0_pack = rt_pack_snorm8x3(n0);
                tri.n1_pack = rt_pack_snorm8x3(n1);
                tri.n2_pack = rt_pack_snorm8x3(n2);
                tri.flags = tflags;
                tri.reserved = 0;
                dst.push_back(tri);
            }
        }
    }

    if (bucket_by_node) {
        src->has_nodes = true;
        src->node_ranges.resize(buckets.size());
        size_t total = 0;
        for (const auto& b : buckets) total += b.size();
        if (total == 0) return nullptr;
        src->tris.reserve(total);
        for (size_t n = 0; n < buckets.size(); ++n) {
            src->node_ranges[n].first = uint32_t(src->tris.size());
            src->node_ranges[n].count = uint32_t(buckets[n].size());
            src->tris.insert(src->tris.end(), buckets[n].begin(), buckets[n].end());
        }
    }

    if (src->tris.empty()) return nullptr;
    return src;
}

std::unique_ptr<RtModelBlas> build_rt_blas(const RtModelSource& src) {
    if (src.tris.empty()) return nullptr;
    auto blas = std::make_unique<RtModelBlas>();
    blas->id = g_next_blas_id.fetch_add(1, std::memory_order_relaxed);

    if (src.has_nodes && !src.node_ranges.empty()) {
        // Build one compact BLAS per GTM1 node so course DrawItems with visibility lists submit
        // only active PVS nodes, plus a whole-model BLAS if drawn without a node list.
        blas->nodes.reserve(src.tris.size() * 2 + 16);
        blas->tris.reserve(src.tris.size() * 2);
        blas->by_node.resize(src.node_ranges.size());
        for (size_t n = 0; n < src.node_ranges.size(); ++n) {
            const auto& r = src.node_ranges[n];
            if (r.count > 0) {
                blas->by_node[n] = build_sub_blas(src.tris, r.first, r.count, blas->nodes, blas->tris);
            }
        }
        // Only build `whole` separately if the model isn't gigantic (course models always use node lists).
        if (src.tris.size() <= 16384) {
            blas->whole = build_sub_blas(src.tris, 0, uint32_t(src.tris.size()), blas->nodes, blas->tris);
        }
    } else {
        blas->nodes.reserve(src.tris.size() * 2);
        blas->tris.reserve(src.tris.size());
        blas->whole = build_sub_blas(src.tris, 0, uint32_t(src.tris.size()), blas->nodes, blas->tris);
    }
    return blas;
}

namespace {

// The thread that builds the models' trees (build_rt_blas_async), started with the first build.
class RtBlasWorker {
public:
    ~RtBlasWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    void add(const std::shared_ptr<RtBlasBuild>& build) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push_back(build);
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        }
        wake_.notify_one();
    }

private:
    void run() {
        for (;;) {
            std::shared_ptr<RtBlasBuild> build;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
                if (stop_) return;
                build = queue_.front().lock();
                queue_.pop_front();
            }
            if (!build) continue; // (its model is gone)
            if (build->source) build->blas = build_rt_blas(*build->source);
            build->source.reset();
            build->done.store(true, std::memory_order_release);
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::weak_ptr<RtBlasBuild>> queue_;
    std::thread thread_;
    bool stop_ = false;
};

} // namespace

void build_rt_blas_async(const std::shared_ptr<RtBlasBuild>& build) {
    static RtBlasWorker worker;
    worker.add(build);
}

void build_rt_tlas(std::vector<RtGpuInstance>& instances, const std::vector<RtAabb>& inst_bounds,
                   std::vector<RtGpuNode>& out_nodes) {
    out_nodes.clear();
    const uint32_t n = uint32_t(instances.size());
    if (n == 0 || inst_bounds.size() != n) return;

    std::vector<BuildPrim> prims(n);
    for (uint32_t i = 0; i < n; ++i) {
        prims[i].bounds = inst_bounds[i];
        prims[i].centroid = inst_bounds[i].centroid();
        prims[i].index = i;
    }

    out_nodes.reserve(n * 2);
    out_nodes.emplace_back();
    build_bvh_recursive(out_nodes, 0, 0, prims, 0, n, 0, kMaxLeafInsts, 0.12f, 0, kMaxTlasDepth);

    std::vector<RtGpuInstance> reordered(n);
    for (uint32_t i = 0; i < n; ++i) {
        reordered[i] = instances[prims[i].index];
    }
    instances.swap(reordered);
}

bool rt_trace_cpu_any(const Vec3& orig, const Vec3& dir, float t_min, float t_max, uint32_t inst_mask,
                      std::span<const RtGpuNode> tlas_nodes, std::span<const RtGpuInstance> instances,
                      std::span<const RtGpuNode> blas_nodes, std::span<const RtGpuTri> blas_tris) {
    if (tlas_nodes.empty() || instances.empty()) return false;
    const Vec3 inv_d = safe_inv_dir(dir);

    uint32_t tstack[64];
    int tsp = 0;
    float root_t = 0.0f;
    if (!intersect_aabb(orig, inv_d, tlas_nodes[0].bmin, tlas_nodes[0].bmax, t_min, t_max, root_t)) return false;
    tstack[tsp++] = 0;

    while (tsp > 0) {
        const RtGpuNode& tnode = tlas_nodes[tstack[--tsp]];
        if (tnode.count > 0) {
            for (uint32_t ii = 0; ii < tnode.count; ++ii) {
                const RtGpuInstance& inst = instances[tnode.left_or_first + ii];
                if ((inst.flags & inst_mask) == 0) continue;

                const Vec3 lo = transform_point_col(inst.inv_model, orig);
                const Vec3 ld = transform_dir_col(inst.inv_model, dir);
                const Vec3 linv = safe_inv_dir(ld);
                const uint32_t nb = inst.blas_node_offset;
                const uint32_t tb = inst.blas_tri_offset;

                float bt = 0.0f;
                if (!intersect_aabb(lo, linv, blas_nodes[nb].bmin, blas_nodes[nb].bmax, t_min, t_max, bt)) continue;

                uint32_t bstack[64];
                int bsp = 0;
                bstack[bsp++] = 0;
                while (bsp > 0) {
                    const RtGpuNode& bnode = blas_nodes[nb + bstack[--bsp]];
                    if (bnode.count > 0) {
                        for (uint32_t ti = 0; ti < bnode.count; ++ti) {
                            const RtGpuTri& tri = blas_tris[tb + bnode.left_or_first + ti];
                            if ((inst.flags & kRtInstHideGlass) && (tri.flags & kRtTriGlass)) continue;
                            float ht, hu, hv;
                            if (intersect_tri_mt(lo, ld, t_min, t_max, tri, ht, hu, hv)) return true;
                        }
                    } else if (bsp + 2 <= 64) {
                        const uint32_t c0 = bnode.left_or_first;
                        const uint32_t c1 = c0 + 1;
                        float t0 = 0.0f, t1 = 0.0f;
                        const bool h0 = intersect_aabb(lo, linv, blas_nodes[nb + c0].bmin, blas_nodes[nb + c0].bmax, t_min, t_max, t0);
                        const bool h1 = intersect_aabb(lo, linv, blas_nodes[nb + c1].bmin, blas_nodes[nb + c1].bmax, t_min, t_max, t1);
                        if (h0 && h1) {
                            if (t0 < t1) { bstack[bsp++] = c1; bstack[bsp++] = c0; }
                            else         { bstack[bsp++] = c0; bstack[bsp++] = c1; }
                        } else if (h0) bstack[bsp++] = c0;
                        else if (h1) bstack[bsp++] = c1;
                    }
                }
            }
        } else if (tsp + 2 <= 64) {
            const uint32_t c0 = tnode.left_or_first;
            const uint32_t c1 = c0 + 1;
            float t0 = 0.0f, t1 = 0.0f;
            const bool h0 = intersect_aabb(orig, inv_d, tlas_nodes[c0].bmin, tlas_nodes[c0].bmax, t_min, t_max, t0);
            const bool h1 = intersect_aabb(orig, inv_d, tlas_nodes[c1].bmin, tlas_nodes[c1].bmax, t_min, t_max, t1);
            if (h0 && h1) {
                if (t0 < t1) { tstack[tsp++] = c1; tstack[tsp++] = c0; }
                else         { tstack[tsp++] = c0; tstack[tsp++] = c1; }
            } else if (h0) tstack[tsp++] = c0;
            else if (h1) tstack[tsp++] = c1;
        }
    }
    return false;
}

RtCpuHit rt_trace_cpu_closest(const Vec3& orig, const Vec3& dir, float t_min, float t_max, uint32_t inst_mask,
                              std::span<const RtGpuNode> tlas_nodes, std::span<const RtGpuInstance> instances,
                              std::span<const RtGpuNode> blas_nodes, std::span<const RtGpuTri> blas_tris) {
    RtCpuHit best;
    best.t = t_max;
    if (tlas_nodes.empty() || instances.empty()) return best;
    const Vec3 inv_d = safe_inv_dir(dir);

    uint32_t tstack[64];
    int tsp = 0;
    float root_t = 0.0f;
    if (!intersect_aabb(orig, inv_d, tlas_nodes[0].bmin, tlas_nodes[0].bmax, t_min, best.t, root_t)) return best;
    tstack[tsp++] = 0;

    while (tsp > 0) {
        const RtGpuNode& tnode = tlas_nodes[tstack[--tsp]];
        float check_t = 0.0f;
        if (!intersect_aabb(orig, inv_d, tnode.bmin, tnode.bmax, t_min, best.t, check_t)) continue;

        if (tnode.count > 0) {
            for (uint32_t ii = 0; ii < tnode.count; ++ii) {
                const uint32_t inst_idx = tnode.left_or_first + ii;
                const RtGpuInstance& inst = instances[inst_idx];
                if ((inst.flags & inst_mask) == 0) continue;

                const Vec3 lo = transform_point_col(inst.inv_model, orig);
                const Vec3 ld = transform_dir_col(inst.inv_model, dir);
                const Vec3 linv = safe_inv_dir(ld);
                const uint32_t nb = inst.blas_node_offset;
                const uint32_t tb = inst.blas_tri_offset;

                float bt = 0.0f;
                if (!intersect_aabb(lo, linv, blas_nodes[nb].bmin, blas_nodes[nb].bmax, t_min, best.t, bt)) continue;

                uint32_t bstack[64];
                int bsp = 0;
                bstack[bsp++] = 0;
                while (bsp > 0) {
                    const RtGpuNode& bnode = blas_nodes[nb + bstack[--bsp]];
                    if (!intersect_aabb(lo, linv, bnode.bmin, bnode.bmax, t_min, best.t, bt)) continue;
                    if (bnode.count > 0) {
                        for (uint32_t ti = 0; ti < bnode.count; ++ti) {
                            const uint32_t tri_abs = tb + bnode.left_or_first + ti;
                            const RtGpuTri& tri = blas_tris[tri_abs];
                            if ((inst.flags & kRtInstHideGlass) && (tri.flags & kRtTriGlass)) continue;
                            float ht, hu, hv;
                            if (intersect_tri_mt(lo, ld, t_min, best.t, tri, ht, hu, hv)) {
                                best.hit = true;
                                best.t = ht;
                                best.u = hu;
                                best.v = hv;
                                best.inst_index = inst_idx;
                                best.tri_index = tri_abs;
                            }
                        }
                    } else if (bsp + 2 <= 64) {
                        const uint32_t c0 = bnode.left_or_first;
                        const uint32_t c1 = c0 + 1;
                        float t0 = 0.0f, t1 = 0.0f;
                        const bool h0 = intersect_aabb(lo, linv, blas_nodes[nb + c0].bmin, blas_nodes[nb + c0].bmax, t_min, best.t, t0);
                        const bool h1 = intersect_aabb(lo, linv, blas_nodes[nb + c1].bmin, blas_nodes[nb + c1].bmax, t_min, best.t, t1);
                        if (h0 && h1) {
                            if (t0 < t1) { bstack[bsp++] = c1; bstack[bsp++] = c0; }
                            else         { bstack[bsp++] = c0; bstack[bsp++] = c1; }
                        } else if (h0) bstack[bsp++] = c0;
                        else if (h1) bstack[bsp++] = c1;
                    }
                }
            }
        } else if (tsp + 2 <= 64) {
            const uint32_t c0 = tnode.left_or_first;
            const uint32_t c1 = c0 + 1;
            float t0 = 0.0f, t1 = 0.0f;
            const bool h0 = intersect_aabb(orig, inv_d, tlas_nodes[c0].bmin, tlas_nodes[c0].bmax, t_min, best.t, t0);
            const bool h1 = intersect_aabb(orig, inv_d, tlas_nodes[c1].bmin, tlas_nodes[c1].bmax, t_min, best.t, t1);
            if (h0 && h1) {
                if (t0 < t1) { tstack[tsp++] = c1; tstack[tsp++] = c0; }
                else         { tstack[tsp++] = c0; tstack[tsp++] = c1; }
            } else if (h0) tstack[tsp++] = c0;
            else if (h1) tstack[tsp++] = c1;
        }
    }

    if (best.hit) {
        const RtGpuTri& tri = blas_tris[best.tri_index];
        const RtGpuInstance& inst = instances[best.inst_index];
        const float w = 1.0f - best.u - best.v;
        const Vec3 nl = rt_unpack_snorm8x3(tri.n0_pack) * w + rt_unpack_snorm8x3(tri.n1_pack) * best.u +
                        rt_unpack_snorm8x3(tri.n2_pack) * best.v;
        const Vec3 nw = transform_dir_col(inst.model, nl);
        const float len = length(nw);
        best.normal_world = len > 1e-5f ? (nw * (1.0f / len)) : Vec3{0.0f, 1.0f, 0.0f};
    }
    return best;
}

RtScene::RtScene(GpuContext& ctx) : ctx_(ctx) {}

RtScene::~RtScene() { release(); }

void RtScene::release() {
    SDL_GPUDevice* dev = ctx_.device();
    if (dev) {
        if (blas_nodes_buf_) SDL_ReleaseGPUBuffer(dev, blas_nodes_buf_);
        if (blas_tris_buf_) SDL_ReleaseGPUBuffer(dev, blas_tris_buf_);
        if (blas_tb_) SDL_ReleaseGPUTransferBuffer(dev, blas_tb_);
        if (tlas_nodes_buf_) SDL_ReleaseGPUBuffer(dev, tlas_nodes_buf_);
        if (tlas_insts_buf_) SDL_ReleaseGPUBuffer(dev, tlas_insts_buf_);
        if (tlas_tb_) SDL_ReleaseGPUTransferBuffer(dev, tlas_tb_);
    }
    blas_nodes_buf_ = blas_tris_buf_ = tlas_nodes_buf_ = tlas_insts_buf_ = nullptr;
    blas_tb_ = tlas_tb_ = nullptr;
    blas_nodes_cap_ = blas_tris_cap_ = blas_tb_cap_ = 0;
    tlas_nodes_cap_ = tlas_insts_cap_ = tlas_tb_cap_ = 0;
    tlas_node_count_ = tlas_inst_count_ = 0;
    slots_.clear();
    active_models_.clear();
    new_models_.clear();
    cpu_blas_nodes_ = {};
    cpu_blas_tris_ = {};
}

bool RtScene::ensure_storage_buf(SDL_GPUBuffer*& buf, uint32_t& cap, uint32_t needed_bytes) {
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev) return false;
    const uint32_t req = std::max(needed_bytes, 256u);
    if (buf && cap >= req) return true;
    if (buf) SDL_ReleaseGPUBuffer(dev, buf);
    SDL_GPUBufferCreateInfo bi{};
    bi.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ;
    bi.size = std::max(req, cap * 2u);
    buf = SDL_CreateGPUBuffer(dev, &bi);
    cap = buf ? bi.size : 0;
    return buf != nullptr;
}

bool RtScene::upload_blas(SDL_GPUCommandBuffer* cmd, size_t node_first, size_t tri_first) {
    SDL_GPUDevice* dev = ctx_.device();
    const uint32_t nodes_bytes = uint32_t((cpu_blas_nodes_.size() - node_first) * sizeof(RtGpuNode));
    const uint32_t tris_bytes = uint32_t((cpu_blas_tris_.size() - tri_first) * sizeof(RtGpuTri));
    if (nodes_bytes == 0 && tris_bytes == 0) return true;
    const uint32_t tris_off = align16(nodes_bytes);
    const uint32_t total_bytes = tris_off + align16(tris_bytes);
    if (!blas_tb_ || blas_tb_cap_ < total_bytes) {
        if (blas_tb_) SDL_ReleaseGPUTransferBuffer(dev, blas_tb_);
        SDL_GPUTransferBufferCreateInfo tbi{};
        tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tbi.size = total_bytes;
        blas_tb_ = SDL_CreateGPUTransferBuffer(dev, &tbi);
        blas_tb_cap_ = blas_tb_ ? tbi.size : 0;
        if (!blas_tb_) return false;
    }
    auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(dev, blas_tb_, true));
    if (!mapped) return false;
    std::memcpy(mapped, cpu_blas_nodes_.data() + node_first, nodes_bytes);
    std::memcpy(mapped + tris_off, cpu_blas_tris_.data() + tri_first, tris_bytes);
    SDL_UnmapGPUTransferBuffer(dev, blas_tb_);

    // Not cycled: the rest of the pool stays as it is (the frames before this one read only that part).
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    if (nodes_bytes > 0) {
        SDL_GPUTransferBufferLocation src_n{blas_tb_, 0};
        SDL_GPUBufferRegion dst_n{blas_nodes_buf_, uint32_t(node_first * sizeof(RtGpuNode)), nodes_bytes};
        SDL_UploadToGPUBuffer(cp, &src_n, &dst_n, false);
    }
    if (tris_bytes > 0) {
        SDL_GPUTransferBufferLocation src_t{blas_tb_, tris_off};
        SDL_GPUBufferRegion dst_t{blas_tris_buf_, uint32_t(tri_first * sizeof(RtGpuTri)), tris_bytes};
        SDL_UploadToGPUBuffer(cp, &src_t, &dst_t, false);
    }
    SDL_EndGPUCopyPass(cp);
    return true;
}

bool RtScene::update(SDL_GPUCommandBuffer* cmd, std::span<const DrawItem> items, const Vec3& eye,
                     float course_max_dist, bool do_sun_shadows, std::span<const RtShadowLightCone> headlights,
                     bool need_full_tlas) {
    tlas_node_count_ = 0;
    tlas_inst_count_ = 0;
    car_tlas_root_ = ~0u;
    shadow_tlas_root_ = ~0u;
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev || !cmd) return false;

    // 1. The models traced this frame. A model's tree goes into the pool (the BLAS buffers) the first frame it is
    //    traced and stays there: models that come and go (the cockpit and outside views, detail levels, replay
    //    cameras) upload nothing when they come back.
    ++update_count_;
    active_models_.clear();
    new_models_.clear();
    bool pending = false;  // a model's tree still being built
    bool any_known = false; // a model traced before this frame

    auto consider_item = [](const DrawItem& item) -> bool {
        if (!item.model || !item.model->valid()) return false;
        if (item.background || item.depth_reset || item.late || item.spin_mask_shape) return false;
        // Skip CSM-only duplicate casters (class 2) and smoke/spray (class 4).
        if (item.cinema_class == 2 || item.cinema_class == 4) return false;
        if (item.alpha < 0.99f || item.fade < 0.5f) return false;
        if (item.modelview_scale < 0.5f || item.depth_scale < 0.5f) return false;
        return true;
    };

    for (const DrawItem& item : items) {
        if (!consider_item(item)) continue;
        if (item.model->rt_blas_pending()) {
            pending = true;
            continue;
        }
        const RtModelBlas* blas = item.model->rt_blas();
        if (!blas || blas->empty()) continue;
        if (std::find(active_models_.begin(), active_models_.end(), item.model) != active_models_.end()) continue;
        active_models_.push_back(item.model);
        auto it = slots_.find(item.model);
        if (it != slots_.end() && it->second.blas_id == blas->id) {
            it->second.last_used = update_count_;
            any_known = true;
        } else {
            if (it != slots_.end()) slots_.erase(it); // (another model where a gone one was)
            new_models_.push_back(item.model);
        }
    }
    if (active_models_.empty()) return false;
    // A scene whose trees are still being built (the race's first frames) is not traced until they all are; a model
    // that appears later is left out until its tree is ready.
    if (pending && !any_known) return false;

    if (!new_models_.empty() || !blas_nodes_buf_ || !blas_tris_buf_) {
        size_t add_nodes = 0, add_tris = 0;
        for (const GpuModel* m : new_models_) {
            add_nodes += m->rt_blas()->nodes.size();
            add_tris += m->rt_blas()->tris.size();
        }
        const bool fits = blas_nodes_buf_ && blas_tris_buf_ &&
                          (cpu_blas_nodes_.size() + add_nodes) * sizeof(RtGpuNode) <= blas_nodes_cap_ &&
                          (cpu_blas_tris_.size() + add_tris) * sizeof(RtGpuTri) <= blas_tris_cap_;
        if (!fits) {
            // The pool is written again, larger, without the trees not traced for a while (a past race's).
            std::vector<RtGpuNode> nodes;
            std::vector<RtGpuTri> tris;
            for (auto it = slots_.begin(); it != slots_.end();) {
                BlasSlot& slot = it->second;
                if (update_count_ - slot.last_used > kKeepUnusedUpdates) {
                    it = slots_.erase(it);
                    continue;
                }
                const uint32_t node_offset = uint32_t(nodes.size()), tri_offset = uint32_t(tris.size());
                nodes.insert(nodes.end(), cpu_blas_nodes_.begin() + slot.node_offset,
                             cpu_blas_nodes_.begin() + slot.node_offset + slot.node_count);
                tris.insert(tris.end(), cpu_blas_tris_.begin() + slot.tri_offset,
                            cpu_blas_tris_.begin() + slot.tri_offset + slot.tri_count);
                slot.node_offset = node_offset, slot.tri_offset = tri_offset;
                ++it;
            }
            cpu_blas_nodes_ = std::move(nodes);
            cpu_blas_tris_ = std::move(tris);
        }
        const size_t node_first = fits ? cpu_blas_nodes_.size() : 0, tri_first = fits ? cpu_blas_tris_.size() : 0;
        for (const GpuModel* m : new_models_) {
            const RtModelBlas* blas = m->rt_blas();
            BlasSlot slot;
            slot.blas_id = blas->id;
            slot.node_offset = uint32_t(cpu_blas_nodes_.size());
            slot.tri_offset = uint32_t(cpu_blas_tris_.size());
            slot.node_count = uint32_t(blas->nodes.size());
            slot.tri_count = uint32_t(blas->tris.size());
            slot.last_used = update_count_;
            slots_[m] = slot;
            cpu_blas_nodes_.insert(cpu_blas_nodes_.end(), blas->nodes.begin(), blas->nodes.end());
            cpu_blas_tris_.insert(cpu_blas_tris_.end(), blas->tris.begin(), blas->tris.end());
        }
        if (cpu_blas_nodes_.empty() || cpu_blas_tris_.empty()) return false;
        if (!fits) {
            // Room for half as much again, so the models that appear later go in without writing the pool again.
            const size_t nodes_bytes = cpu_blas_nodes_.size() * sizeof(RtGpuNode);
            const size_t tris_bytes = cpu_blas_tris_.size() * sizeof(RtGpuTri);
            if (blas_nodes_buf_) SDL_ReleaseGPUBuffer(dev, blas_nodes_buf_), blas_nodes_buf_ = nullptr;
            if (blas_tris_buf_) SDL_ReleaseGPUBuffer(dev, blas_tris_buf_), blas_tris_buf_ = nullptr;
            blas_nodes_cap_ = blas_tris_cap_ = 0;
            if (!ensure_storage_buf(blas_nodes_buf_, blas_nodes_cap_, uint32_t(nodes_bytes + nodes_bytes / 2)) ||
                !ensure_storage_buf(blas_tris_buf_, blas_tris_cap_, uint32_t(tris_bytes + tris_bytes / 2))) {
                LOG_WARN("RtScene: BLAS buffer creation failed: %s", SDL_GetError());
                slots_.clear();
                cpu_blas_nodes_.clear();
                cpu_blas_tris_.clear();
                return false;
            }
        }
        if (!upload_blas(cmd, node_first, tri_first)) {
            // (the pool is made again next frame)
            if (blas_nodes_buf_) SDL_ReleaseGPUBuffer(dev, blas_nodes_buf_), blas_nodes_buf_ = nullptr;
            if (blas_tris_buf_) SDL_ReleaseGPUBuffer(dev, blas_tris_buf_), blas_tris_buf_ = nullptr;
            blas_nodes_cap_ = blas_tris_cap_ = 0;
            slots_.clear();
            cpu_blas_nodes_.clear();
            cpu_blas_tris_.clear();
            return false;
        }
    }

    // 2. Build per-frame TLAS instances from active DrawItems.
    //    Collect active car centers so daytime scenery within car sun-ray reach (112 m) and nighttime
    //    scenery intersecting any active headlight sphere + forward half-space keep shadow-caster flags,
    //    while distant/behind-headlight buildings only keep kRtInstReflect (they cannot shade anything lit).
    Vec3 car_centers[16];
    int car_center_count = 0;
    for (const DrawItem& item : items) {
        if ((item.cinema_class == 1) && item.model && item.model->valid() && car_center_count < 16) {
            car_centers[car_center_count++] = item.transform.transform_point(Vec3{0.0f, 0.7f, 0.0f});
        }
    }
    const float sun_car_max_d2 = 112.0f * 112.0f;

    cpu_insts_.clear();
    cpu_inst_bounds_.clear();
    cpu_car_insts_.clear();
    cpu_car_bounds_.clear();
    cpu_shadow_insts_.clear();
    cpu_shadow_bounds_.clear();

    const float max_dist2 = course_max_dist * course_max_dist;
    uint32_t next_car_id = 1;

    for (const DrawItem& item : items) {
        if (!consider_item(item)) continue;
        const auto slot_it = slots_.find(item.model);
        if (slot_it == slots_.end()) continue;
        const RtModelBlas* blas = item.model->rt_blas();
        if (!blas || blas->empty()) continue;

        const bool is_car = (item.cinema_class == 1 || item.cinema_class == 3);
        const bool is_ident = is_identity_mat4(item.transform);
        const uint32_t base_iflags = (is_car ? (kRtInstIsCar | kRtInstShadowSun | kRtInstShadowLight | kRtInstReflect)
                                             : kRtInstReflect) |
                                     (item.hide_glass ? kRtInstHideGlass : 0u);

        const Mat4 inv_m = is_ident ? Mat4::identity() : affine_inverse(item.transform);
        const uint32_t cid = is_car ? next_car_id++ : 0u;

        auto push_sub = [&](const RtSubBlas& sub) {
            if (!sub.valid()) return;
            const RtAabb wb = is_ident ? sub.bounds : transform_rt_aabb(sub.bounds, item.transform);
            uint32_t iflags = base_iflags;
            bool casts_shadow = is_car;
            if (!is_car) {
                if (course_max_dist > 0.0f) {
                    const Vec3 clamped{std::clamp(eye.x, wb.lo.x, wb.hi.x), std::clamp(eye.y, wb.lo.y, wb.hi.y),
                                       std::clamp(eye.z, wb.lo.z, wb.hi.z)};
                    const Vec3 d = clamped - eye;
                    if (dot(d, d) > max_dist2) return;
                }
                if (do_sun_shadows) {
                    if (car_center_count == 0) {
                        casts_shadow = true;
                    } else {
                        for (int ci = 0; ci < car_center_count; ++ci) {
                            const Vec3& cp = car_centers[ci];
                            const Vec3 cl{std::clamp(cp.x, wb.lo.x, wb.hi.x), std::clamp(cp.y, wb.lo.y, wb.hi.y),
                                          std::clamp(cp.z, wb.lo.z, wb.hi.z)};
                            const Vec3 dc = cl - cp;
                            if (dot(dc, dc) <= sun_car_max_d2) {
                                casts_shadow = true;
                                break;
                            }
                        }
                    }
                }
                if (!casts_shadow && !headlights.empty()) {
                    const Vec3 bc = wb.centroid();
                    const float br = length(wb.hi - bc);
                    for (const RtShadowLightCone& hl : headlights) {
                        const Vec3 cl{std::clamp(hl.pos.x, wb.lo.x, wb.hi.x),
                                      std::clamp(hl.pos.y, wb.lo.y, wb.hi.y),
                                      std::clamp(hl.pos.z, wb.lo.z, wb.hi.z)};
                        const Vec3 d = cl - hl.pos;
                        if (dot(d, d) > hl.range * hl.range) continue;
                        // Conservative forward half-space test against the headlight aim direction.
                        const Vec3 far_c{hl.dir.x >= 0.0f ? wb.hi.x : wb.lo.x,
                                         hl.dir.y >= 0.0f ? wb.hi.y : wb.lo.y,
                                         hl.dir.z >= 0.0f ? wb.hi.z : wb.lo.z};
                        if (dot(far_c - hl.pos, hl.dir) < -1.0f) continue;
                        // Conservative bounding-sphere vs widened spotlight cone test (prunes side/overhead city blocks).
                        const Vec3 to_c = bc - hl.pos;
                        const float dist = length(to_c);
                        if (dist > br + 1.0f && hl.cos_outer > 0.1f) {
                            const float cos_t = std::clamp(hl.cos_outer - 0.12f, -1.0f, 1.0f);
                            const float sin_a = std::clamp(br / dist, 0.0f, 1.0f);
                            const float cos_a = std::sqrt(std::max(1.0f - sin_a * sin_a, 0.0f));
                            if (cos_t > -cos_a) {
                                const float sin_t = std::sqrt(std::max(1.0f - cos_t * cos_t, 0.0f));
                                if (dot(to_c * (1.0f / dist), hl.dir) < cos_t * cos_a - sin_t * sin_a) continue;
                            }
                        }
                        casts_shadow = true;
                        break;
                    }
                }
                if (!need_full_tlas && !casts_shadow) return;
                if (casts_shadow) {
                    iflags |= kRtInstShadowLight;
                }
            }
            RtGpuInstance inst{};
            std::memcpy(inst.inv_model, inv_m.m.data(), sizeof(inst.inv_model));
            std::memcpy(inst.model, item.transform.m.data(), sizeof(inst.model));
            inst.blas_node_offset = slot_it->second.node_offset + sub.node_offset;
            inst.blas_tri_offset = slot_it->second.tri_offset + sub.tri_offset;
            inst.flags = iflags;
            inst.car_id = cid;
            inst.tint_lamp[0] = item.tint * item.light_scale[0];
            inst.tint_lamp[1] = item.tint * item.light_scale[1];
            inst.tint_lamp[2] = item.tint * item.light_scale[2];
            inst.tint_lamp[3] = std::clamp(item.lamp, 0.0f, 1.0f);
            if (need_full_tlas) {
                cpu_insts_.push_back(inst);
                cpu_inst_bounds_.push_back(wb);
            }
            if (is_car) {
                cpu_car_insts_.push_back(inst);
                cpu_car_bounds_.push_back(wb);
            }
            if (casts_shadow) {
                cpu_shadow_insts_.push_back(inst);
                cpu_shadow_bounds_.push_back(wb);
            }
        };

        if (item.nodes && !blas->by_node.empty()) {
            for (u16 node : *item.nodes) {
                if (size_t(node) < blas->by_node.size()) {
                    push_sub(blas->by_node[node]);
                }
            }
        } else if (blas->whole.valid()) {
            push_sub(blas->whole);
        } else if (!blas->by_node.empty()) {
            for (const RtSubBlas& sub : blas->by_node) push_sub(sub);
        }
    }

    cpu_tlas_nodes_.clear();
    if (need_full_tlas) {
        if (cpu_insts_.empty()) return false;
        const uint32_t full_inst_count = uint32_t(cpu_insts_.size());
        build_rt_tlas(cpu_insts_, cpu_inst_bounds_, cpu_tlas_nodes_);
        if (cpu_tlas_nodes_.empty()) return false;

        // Build dedicated compact SAH BVH2 sub-TLASes inside the same GPU buffers:
        //   1. car_tlas_root_:    car bodies/wheels/accessories only (road sun, brake-lamp, streetlamp rays).
        //   2. shadow_tlas_root_: the car tree when the casters are as many as the cars; else built separately
        //                         when shadow pruning dropped over 25% of all instances (over 10% without sun
        //                         shadows; night city tracks); otherwise reuse full_tlas (root 0), no extra CPU cost.
        car_tlas_root_ = append_sub_tlas(cpu_car_insts_, cpu_car_bounds_, cpu_insts_, cpu_tlas_nodes_);
        const bool worth_shadow_tlas = do_sun_shadows
            ? (cpu_shadow_insts_.size() * 4u < full_inst_count * 3u)
            : (cpu_shadow_insts_.size() * 10u < full_inst_count * 9u);
        if (cpu_shadow_insts_.size() == cpu_car_insts_.size()) {
            shadow_tlas_root_ = car_tlas_root_;
        } else if (worth_shadow_tlas) {
            shadow_tlas_root_ = append_sub_tlas(cpu_shadow_insts_, cpu_shadow_bounds_, cpu_insts_, cpu_tlas_nodes_);
        } else {
            shadow_tlas_root_ = 0u;
        }
    } else {
        // Shadows-only tier: skip building the 135 m reflection/GI TLAS completely.
        if (cpu_shadow_insts_.empty() && cpu_car_insts_.empty()) return false;
        car_tlas_root_ = append_sub_tlas(cpu_car_insts_, cpu_car_bounds_, cpu_insts_, cpu_tlas_nodes_);
        if (cpu_shadow_insts_.size() == cpu_car_insts_.size()) {
            shadow_tlas_root_ = car_tlas_root_;
        } else {
            shadow_tlas_root_ = append_sub_tlas(cpu_shadow_insts_, cpu_shadow_bounds_, cpu_insts_, cpu_tlas_nodes_);
        }
        if (cpu_tlas_nodes_.empty() || cpu_insts_.empty()) return false;
    }

    // 3. Upload TLAS nodes + instances via one cycled transfer buffer copy pass.
    const uint32_t tn_bytes = uint32_t(cpu_tlas_nodes_.size() * sizeof(RtGpuNode));
    const uint32_t ti_bytes = uint32_t(cpu_insts_.size() * sizeof(RtGpuInstance));
    if (!ensure_storage_buf(tlas_nodes_buf_, tlas_nodes_cap_, tn_bytes) ||
        !ensure_storage_buf(tlas_insts_buf_, tlas_insts_cap_, ti_bytes)) {
        return false;
    }
    const uint32_t ti_off = align16(tn_bytes);
    const uint32_t total_tlas = ti_off + align16(ti_bytes);
    if (!tlas_tb_ || tlas_tb_cap_ < total_tlas) {
        if (tlas_tb_) SDL_ReleaseGPUTransferBuffer(dev, tlas_tb_);
        SDL_GPUTransferBufferCreateInfo tbi{};
        tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tbi.size = std::max(total_tlas, tlas_tb_cap_ * 2u);
        tlas_tb_ = SDL_CreateGPUTransferBuffer(dev, &tbi);
        tlas_tb_cap_ = tlas_tb_ ? tbi.size : 0;
        if (!tlas_tb_) return false;
    }
    auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(dev, tlas_tb_, true));
    if (!mapped) return false;
    std::memcpy(mapped, cpu_tlas_nodes_.data(), tn_bytes);
    std::memcpy(mapped + ti_off, cpu_insts_.data(), ti_bytes);
    SDL_UnmapGPUTransferBuffer(dev, tlas_tb_);

    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src_tn{tlas_tb_, 0};
    SDL_GPUBufferRegion dst_tn{tlas_nodes_buf_, 0, tn_bytes};
    SDL_UploadToGPUBuffer(cp, &src_tn, &dst_tn, true);
    SDL_GPUTransferBufferLocation src_ti{tlas_tb_, ti_off};
    SDL_GPUBufferRegion dst_ti{tlas_insts_buf_, 0, ti_bytes};
    SDL_UploadToGPUBuffer(cp, &src_ti, &dst_ti, true);
    SDL_EndGPUCopyPass(cp);

    tlas_node_count_ = uint32_t(cpu_tlas_nodes_.size());
    tlas_inst_count_ = uint32_t(cpu_insts_.size());
    return true;
}

} // namespace gt3r::render
