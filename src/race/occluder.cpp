#include "race/occluder.h"

#include "render/view3d.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gt3r::race {

using render::Vec3;

namespace {

// A triangle's box and centre, for the build.
struct Ref {
    float lo[3], hi[3], c[3];
    u32 tri;
};

constexpr u32 kLeafTris = 4;
constexpr int kBins = 16;
// Below this depth the lists are halved instead (a balanced tree under it), so that no ray's
// stack of deferred nodes passes kStack.
constexpr u32 kSahDepth = 48;
constexpr int kStack = 128;

struct Box {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    void grow(const float l[3], const float h[3]) {
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], l[k]), hi[k] = std::max(hi[k], h[k]);
    }
    float area() const {
        if (lo[0] > hi[0]) return 0;
        const float x = hi[0] - lo[0], y = hi[1] - lo[1], z = hi[2] - lo[2];
        return x * y + y * z + z * x;
    }
};

} // namespace

void Occluder::add(const std::vector<scene::Mesh>& meshes, int lod, const std::vector<scene::Texture>* textures, bool panes) {
    // A texture's alpha map, made once for each set of texels.
    auto alpha_map = [&](const scene::Texture& tex) -> const AlphaMap* {
        if (tex.width == 0 || tex.height == 0 || tex.rgba.size() < size_t(tex.width) * tex.height) return nullptr;
        const void* key = tex.rgba.data();
        for (const auto& [k, map] : map_of_)
            if (k == key) return map;
        auto map = std::make_unique<AlphaMap>();
        map->w = tex.width, map->h = tex.height, map->clamp_u = tex.clamp_u, map->clamp_v = tex.clamp_v;
        map->a.resize(size_t(tex.width) * tex.height);
        const u32* px = tex.rgba.data();
        for (size_t i = 0; i < map->a.size(); ++i) map->a[i] = u8(px[i] >> 24); // RGBA8, memory order R, G, B, A
        map_of_.emplace_back(key, map.get());
        maps_.push_back(std::move(map));
        return maps_.back().get();
    };
    for (const scene::Mesh& m : meshes) {
        if (m.lod != lod) continue;
        const auto& t = m.transform; // column-major
        auto xf = [&](const scene::Vertex& v) {
            const float* p = v.pos;
            return Vec3{t[0] * p[0] + t[4] * p[1] + t[8] * p[2] + t[12], t[1] * p[0] + t[5] * p[1] + t[9] * p[2] + t[13],
                        t[2] * p[0] + t[6] * p[1] + t[10] * p[2] + t[14]};
        };
        for (const scene::Primitive& pr : m.primitives) {
            // Without an alpha test: a cut-out blended at its edges hides where its texels pass. The passes that draw no
            // colour of their own are clear panes.
            constexpr u32 kClear = scene::kAlphaOnly | scene::kDepthOnly | scene::kMultiplyDest;
            const bool pane = panes && !(pr.flags & (scene::kAdditive | scene::kAlphaTest)) &&
                              (pr.flags & (scene::kAlphaBlend | kClear));
            if ((pr.flags & (scene::kAdditive | scene::kNoDepthWrite)) && !pane) continue; // glows, sheen passes
            // A cut-out: the renderer's alpha test (View3D: the primitive's threshold, else DrawOptions'
            // blend_alpha_ref blended, alpha_ref opaque) on the texel alpha x the vertex alpha.
            const AlphaMap* map = nullptr;
            if (((pr.flags & scene::kAlphaTest) || (pane && !(pr.flags & kClear))) && textures && pr.texture >= 0 &&
                size_t(pr.texture) < textures->size())
                map = alpha_map((*textures)[size_t(pr.texture)]);
            static const render::DrawOptions kDefaults;
            const float ref = pr.alpha_ref >= 0 ? pr.alpha_ref
                              : (pr.flags & scene::kAlphaBlend) ? kDefaults.blend_alpha_ref
                                                                : kDefaults.alpha_ref;
            for (u32 i = pr.first_index; i + 2 < pr.first_index + pr.index_count && i + 2 < m.indices.size(); i += 3) {
                u32 a = m.indices[i], b = m.indices[i + 1], c = m.indices[i + 2];
                if (a >= m.vertices.size() || b >= m.vertices.size() || c >= m.vertices.size()) continue;
                const scene::Vertex &va = m.vertices[a], &vb = m.vertices[b], &vc = m.vertices[c];
                Vec3 pa = xf(va), pb = xf(vb), pc = xf(vc);
                u32 cut = kSolid;
                if (map || pane) {
                    auto alpha = [&](const scene::Vertex& v) { return pr.flags & kClear ? 0.0f : float(v.color >> 24) / 255.0f; };
                    Cut k;
                    k.uv[0] = va.uv[0], k.uv[1] = va.uv[1];
                    k.du1[0] = vb.uv[0] - va.uv[0], k.du1[1] = vb.uv[1] - va.uv[1];
                    k.du2[0] = vc.uv[0] - va.uv[0], k.du2[1] = vc.uv[1] - va.uv[1];
                    k.va = alpha(va), k.dva1 = alpha(vb) - k.va, k.dva2 = alpha(vc) - k.va;
                    k.ref = ref, k.map = map;
                    k.pane = pane, k.depth = !(pr.flags & scene::kNoDepthWrite), k.two_sided = (pr.flags & scene::kDoubleSided) != 0;
                    cut = u32(cuts_.size());
                    cuts_.push_back(k);
                }
                tris_.push_back({pa, pb - pa, pc - pa, cut});
            }
        }
    }
}

// A binned surface-area split per node (16 bins on the axis where the centres spread most),
// down to leaves of up to four triangles.
void Occluder::build() {
    nodes_.clear();
    if (tris_.empty()) return;
    std::vector<Ref> refs(tris_.size());
    for (u32 i = 0; i < tris_.size(); ++i) {
        const Tri& t = tris_[i];
        const Vec3 b = t.a + t.e1, c = t.a + t.e2;
        const float p[3][3] = {{t.a.x, t.a.y, t.a.z}, {b.x, b.y, b.z}, {c.x, c.y, c.z}};
        Ref& r = refs[i];
        r.tri = i;
        for (int k = 0; k < 3; ++k) {
            const float v0 = p[0][k], v1 = p[1][k], v2 = p[2][k];
            r.lo[k] = std::min({v0, v1, v2}), r.hi[k] = std::max({v0, v1, v2});
            r.c[k] = 0.5f * (r.lo[k] + r.hi[k]);
        }
    }
    nodes_.reserve(2 * refs.size() / kLeafTris + 1);
    struct Task {
        u32 node, first, count, depth;
    };
    std::vector<Task> todo;
    nodes_.emplace_back();
    todo.push_back({0, 0, u32(refs.size()), 0});
    while (!todo.empty()) {
        const Task t = todo.back();
        todo.pop_back();
        Box box, cbox;
        for (u32 i = t.first; i < t.first + t.count; ++i) box.grow(refs[i].lo, refs[i].hi), cbox.grow(refs[i].c, refs[i].c);
        // Padded a little: a flat triangle's box has no thickness, which the ray's slab test could
        // miss in rounding.
        for (int k = 0; k < 3; ++k) nodes_[t.node].lo[k] = box.lo[k] - 1e-3f, nodes_[t.node].hi[k] = box.hi[k] + 1e-3f;
        int axis = 0;
        for (int k = 1; k < 3; ++k)
            if (cbox.hi[k] - cbox.lo[k] > cbox.hi[axis] - cbox.lo[axis]) axis = k;
        const float span = cbox.hi[axis] - cbox.lo[axis];
        u32 split = 0; // the first ref of the right half; 0: a leaf
        if (t.count > kLeafTris && span > 0 && t.depth < kSahDepth) {
            Box bins[kBins];
            u32 counts[kBins] = {};
            const float scale = float(kBins) / span;
            auto bin_of = [&](const Ref& r) { return std::min(kBins - 1, int((r.c[axis] - cbox.lo[axis]) * scale)); };
            for (u32 i = t.first; i < t.first + t.count; ++i) {
                const int b = bin_of(refs[i]);
                bins[b].grow(refs[i].lo, refs[i].hi), ++counts[b];
            }
            float right_cost[kBins] = {};
            Box acc;
            u32 n = 0;
            for (int b = kBins - 1; b > 0; --b) {
                acc.grow(bins[b].lo, bins[b].hi), n += counts[b];
                right_cost[b] = acc.area() * float(n);
            }
            Box left;
            u32 nl = 0;
            float best = 1e30f;
            int best_b = 0;
            for (int b = 1; b < kBins; ++b) {
                left.grow(bins[b - 1].lo, bins[b - 1].hi), nl += counts[b - 1];
                const float cost = left.area() * float(nl) + right_cost[b];
                if (nl > 0 && nl < t.count && cost < best) best = cost, best_b = b;
            }
            if (best_b > 0) {
                Ref* mid = std::partition(refs.data() + t.first, refs.data() + t.first + t.count,
                                          [&](const Ref& r) { return bin_of(r) < best_b; });
                split = u32(mid - refs.data());
            }
        }
        if (split == 0 && t.count > kLeafTris) { // deep in the tree, or no split found: halve it
            std::nth_element(refs.data() + t.first, refs.data() + t.first + t.count / 2, refs.data() + t.first + t.count,
                             [&](const Ref& a, const Ref& b) { return a.c[axis] < b.c[axis]; });
            split = t.first + t.count / 2;
        }
        if (split == 0) {
            nodes_[t.node].first = t.first, nodes_[t.node].count = t.count;
            continue;
        }
        // Children: a pair, the left one at `first`.
        const u32 left_node = u32(nodes_.size()), right_node = left_node + 1;
        nodes_.emplace_back(), nodes_.emplace_back();
        nodes_[t.node].first = left_node, nodes_[t.node].count = 0;
        todo.push_back({right_node, split, t.first + t.count - split, t.depth + 1});
        todo.push_back({left_node, t.first, split - t.first, t.depth + 1});
    }
    std::vector<Tri> sorted(tris_.size());
    for (size_t i = 0; i < refs.size(); ++i) sorted[i] = tris_[refs[i].tri];
    tris_ = std::move(sorted);
}

template <class Hit> void Occluder::walk(const Vec3& o, const Vec3& d, float max_dist, const Hit& hit) const {
    if (nodes_.empty()) return;
    // 1 / d with no infinities (a zero component would give 0 x inf = NaN on a box face).
    const float id[3] = {1.0f / (d.x != 0 ? d.x : 1e-30f), 1.0f / (d.y != 0 ? d.y : 1e-30f), 1.0f / (d.z != 0 ? d.z : 1e-30f)};
    const float org[3] = {o.x, o.y, o.z};
    auto enters = [&](const Node& n) {
        float t0 = 0, t1 = max_dist;
        for (int k = 0; k < 3; ++k) {
            float a = (n.lo[k] - org[k]) * id[k], b = (n.hi[k] - org[k]) * id[k];
            if (a > b) std::swap(a, b);
            t0 = std::max(t0, a), t1 = std::min(t1, b);
        }
        return t0 <= t1;
    };
    u32 stack[kStack];
    int top = 0;
    u32 at = 0;
    if (!enters(nodes_[0])) return;
    for (;;) {
        const Node& n = nodes_[at];
        if (n.count == 0) {
            const u32 l = n.first, r = n.first + 1;
            const bool hl = enters(nodes_[l]), hr = enters(nodes_[r]);
            if (hl && hr) {
                stack[top++] = r;
                at = l;
                continue;
            }
            if (hl || hr) {
                at = hl ? l : r;
                continue;
            }
        } else {
            for (u32 i = n.first; i < n.first + n.count; ++i) {
                const Tri& t = tris_[i];
                // Moller-Trumbore.
                Vec3 pv = cross(d, t.e2);
                float det = dot(t.e1, pv);
                if (std::fabs(det) < 1e-8f) continue;
                float inv = 1.0f / det;
                Vec3 tv = o - t.a;
                float u = dot(tv, pv) * inv;
                if (u < 0 || u > 1) continue;
                Vec3 qv = cross(tv, t.e1);
                float v = dot(d, qv) * inv;
                if (v < 0 || u + v > 1) continue;
                float dist = dot(t.e2, qv) * inv;
                if (dist > 0.05f && dist < max_dist && hit(t, u, v, det > 0)) return;
            }
        }
        if (top == 0) return;
        at = stack[--top];
    }
}

bool Occluder::blocked(const Vec3& o, const Vec3& d, float max_dist) const {
    bool hidden = false;
    walk(o, d, max_dist, [&](const Tri& t, float u, float v, bool) { return hidden = solid_at(t, u, v); }); // (a gap: on to the next)
    return hidden;
}

float Occluder::segment_through(const Vec3& a, const Vec3& b) const {
    const Vec3 d = b - a;
    const float len = std::sqrt(dot(d, d));
    if (len <= 1e-3f) return 1;
    float light = 1;
    walk(a, d * (1.0f / len), len, [&](const Tri& t, float u, float v, bool front) {
        const Cut* k = t.cut == kSolid ? nullptr : &cuts_[t.cut];
        if (!k || !k->pane) {
            if (solid_at(t, u, v)) light = 0;
        } else if (front || k->two_sided) {
            light *= 1 - std::clamp(alpha_at(*k, u, v), 0.0f, 1.0f);
        }
        return light <= 0;
    });
    return light;
}

bool Occluder::solid_at(const Tri& t, float u, float v) const {
    if (t.cut == kSolid) return true;
    const Cut& k = cuts_[t.cut];
    return k.pane ? k.depth : alpha_at(k, u, v) > k.ref;
}

float Occluder::alpha_at(const Cut& k, float u, float v) {
    const float vertex = k.va + k.dva1 * u + k.dva2 * v;
    if (!k.map) return vertex;
    const AlphaMap& m = *k.map;
    // The texel the GS would sample there, nearest (the map's own size: no mip level).
    auto texel = [](float s, u32 n, bool clamp) {
        const float x = std::floor(s * float(n));
        const long long i = (long long)x, nn = (long long)n;
        return u32(clamp ? std::clamp(i, 0ll, nn - 1) : ((i % nn) + nn) % nn);
    };
    const float s = k.uv[0] + k.du1[0] * u + k.du2[0] * v, r = k.uv[1] + k.du1[1] * u + k.du2[1] * v;
    return float(m.a[size_t(texel(r, m.h, m.clamp_v)) * m.w + texel(s, m.w, m.clamp_u)]) / 255.0f * vertex;
}

float Occluder::nearest(const Vec3& o, const Vec3& d, float max_dist) const {
    if (nodes_.empty()) return max_dist;
    float best = max_dist;
    const float id[3] = {1.0f / (d.x != 0 ? d.x : 1e-30f), 1.0f / (d.y != 0 ? d.y : 1e-30f), 1.0f / (d.z != 0 ? d.z : 1e-30f)};
    const float org[3] = {o.x, o.y, o.z};
    auto enters = [&](const Node& n) { // (within the nearest hit so far)
        float t0 = 0, t1 = best;
        for (int k = 0; k < 3; ++k) {
            float a = (n.lo[k] - org[k]) * id[k], b = (n.hi[k] - org[k]) * id[k];
            if (a > b) std::swap(a, b);
            t0 = std::max(t0, a), t1 = std::min(t1, b);
        }
        return t0 <= t1;
    };
    u32 stack[kStack];
    int top = 0;
    if (!enters(nodes_[0])) return max_dist;
    stack[top++] = 0;
    while (top > 0) {
        const Node& n = nodes_[stack[--top]];
        if (!enters(n)) continue;
        if (n.count == 0) {
            if (top + 2 <= kStack) stack[top++] = n.first + 1, stack[top++] = n.first;
            continue;
        }
        for (u32 i = n.first; i < n.first + n.count; ++i) {
            const Tri& t = tris_[i];
            if (t.cut != kSolid && cuts_[t.cut].pane && !cuts_[t.cut].depth) continue;
            Vec3 pv = cross(d, t.e2);
            float det = dot(t.e1, pv);
            if (std::fabs(det) < 1e-8f) continue;
            float inv = 1.0f / det;
            Vec3 tv = o - t.a;
            float u = dot(tv, pv) * inv;
            if (u < 0 || u > 1) continue;
            Vec3 qv = cross(tv, t.e1);
            float v = dot(d, qv) * inv;
            if (v < 0 || u + v > 1) continue;
            float dist = dot(t.e2, qv) * inv;
            if (dist > 0.05f && dist < best) best = dist;
        }
    }
    return best;
}

void Occluder::bounds(Vec3& lo, Vec3& hi) const {
    lo = hi = {};
    if (nodes_.empty()) return;
    const Node& n = nodes_[0];
    lo = {n.lo[0], n.lo[1], n.lo[2]}, hi = {n.hi[0], n.hi[1], n.hi[2]};
}

namespace {

// Whether the segment from `a` to `b` meets the closed cylinder of radius `r` about the x axis, |x| <= `h`.
bool crosses_cylinder(const Vec3& a, const Vec3& b, float r, float h) {
    const Vec3 d = b - a;
    float t0 = 0, t1 = 1;
    // Between the faces.
    if (std::fabs(d.x) < 1e-9f) {
        if (std::fabs(a.x) > h) return false;
    } else {
        const float u = (-h - a.x) / d.x, v = (h - a.x) / d.x;
        t0 = std::max(t0, std::min(u, v)), t1 = std::min(t1, std::max(u, v));
        if (t0 > t1) return false;
    }
    // Inside the round: from its point nearest the axis, exact for a car far down the course too.
    const float q = d.y * d.y + d.z * d.z, t = q > 1e-12f ? -(a.y * d.y + a.z * d.z) / q : 0.0f;
    const float y = a.y + d.y * t, z = a.z + d.z * t, in = r * r - y * y - z * z;
    if (in < 0) return false;
    if (q <= 1e-12f) return true;
    const float s = std::sqrt(in / q);
    return std::max(t0, t - s) <= std::min(t1, t + s);
}

} // namespace

CarOccluder::CarOccluder(const Occluder& body, const render::Mat4& model)
    : body_(&body), to_body_(render::affine_inverse(model)) {
    if (body.empty()) return;
    Vec3 lo, hi;
    body.bounds(lo, hi);
    const Vec3 half = (hi - lo) * 0.5f;
    grow(model.transform_point((lo + hi) * 0.5f), std::sqrt(dot(half, half)));
}

void CarOccluder::add_wheel(const render::Mat4& hub, float radius, float width) {
    if (wheel_count_ == wheels_.size()) return;
    wheels_[wheel_count_++] = {render::affine_inverse(hub), radius, 0.5f * width};
    grow(hub.transform_point({0, 0, 0}), std::sqrt(radius * radius + 0.25f * width * width));
}

// The sphere around it and another one.
void CarOccluder::grow(const Vec3& center, float radius) {
    if (radius_ < 0) {
        center_ = center, radius_ = radius;
        return;
    }
    const Vec3 d = center - center_;
    const float dist = std::sqrt(dot(d, d));
    if (dist + radius <= radius_) return;
    if (dist + radius_ <= radius) {
        center_ = center, radius_ = radius;
        return;
    }
    const float r = 0.5f * (dist + radius + radius_);
    center_ = center_ + d * ((r - radius_) / dist), radius_ = r;
}

bool CarOccluder::misses(const Vec3& a, const Vec3& b) const {
    const Vec3 d = b - a, c = center_ - a;
    const float len2 = dot(d, d), t = len2 > 0 ? std::clamp(dot(c, d) / len2, 0.0f, 1.0f) : 0.0f;
    const Vec3 off = c - d * t;
    return radius_ < 0 || dot(off, off) > radius_ * radius_;
}

bool CarOccluder::wheels_block(const Vec3& a, const Vec3& b) const {
    for (size_t i = 0; i < wheel_count_; ++i) {
        const Wheel& w = wheels_[i];
        if (crosses_cylinder(w.to_hub.transform_point(a), w.to_hub.transform_point(b), w.radius, w.half_width)) return true;
    }
    return false;
}

bool CarOccluder::segment_blocked(const Vec3& a, const Vec3& b) const {
    return !misses(a, b) && (wheels_block(a, b) || body_->segment_blocked(to_body_.transform_point(a), to_body_.transform_point(b)));
}

float CarOccluder::segment_through(const Vec3& a, const Vec3& b) const {
    if (misses(a, b)) return 1;
    return wheels_block(a, b) ? 0.0f : body_->segment_through(to_body_.transform_point(a), to_body_.transform_point(b));
}

} // namespace gt3r::race
