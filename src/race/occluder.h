#pragma once

// CPU ray test against a model's opaque triangles: the course's scenery and backdrop, for the
// sun glare's and the lamp glows' visibility, and each car's body (in its own frame), for the
// lamp glows' (GT3 depth-tests a box of pixels around the point against the finished
// frame; we cast rays through the same box). The triangles sit in a bounding volume tree, so a
// ray tests only the few whose boxes it crosses: dense city blocks (Seattle's downtown packs
// over 1,500 triangles into some 16 m squares) cost no more than open country. Cut-outs (alpha-
// tested primitives: tree cards, fences) hide only where their texel passes the alpha test, as
// on the GS, where a failing texel writes no depth: a ray through a gap goes on.

#include "render/math3d.h"
#include "scene/model.h"

#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace gt3r::race {

class Occluder {
public:
    // Adds a model's opaque, non-additive triangles at `lod` (default LOD 0, mesh transforms applied),
    // its cut-outs with their texels' alpha (the model's textures; without them, solid).
    void add(const scene::Model& model, int lod = 0) { add(model.meshes, lod, &model.textures); }
    void add(const std::vector<scene::Mesh>& meshes, int lod = 0, const std::vector<scene::Texture>* textures = nullptr);
    // Builds the tree over the triangles added so far.
    void build();
    bool empty() const { return tris_.empty(); }
    // True if the ray from `o` along unit `d` hits a triangle within `max_dist`.
    // `last` (the caller's, kNone at first): the triangle that hid the ray before, tested ahead of the tree, as a light's
    // rays lie close together; the answer is the same.
    static constexpr u32 kNone = ~0u;
    bool blocked(const render::Vec3& o, const render::Vec3& d, float max_dist, u32* last = nullptr) const;
    // Conservative clearance for the camera's near plane. Even a cut-out or a
    // triangle beside the centre ray can cover a corner of the picture.
    bool clear_foreground(const render::Vec3& eye, const render::Vec3& forward, float distance, float radius) const;
    // The nearest hit along the ray from `o` along unit `d` within `max_dist` (its distance), or
    // `max_dist` when none (photo mode's crosshair).
    float nearest(const render::Vec3& o, const render::Vec3& d, float max_dist) const;
    bool segment_blocked(const render::Vec3& a, const render::Vec3& b, u32* last = nullptr) const {
        render::Vec3 d = b - a;
        float len = std::sqrt(dot(d, d));
        return len > 1e-3f && blocked(a, d * (1.0f / len), len, last);
    }
    size_t triangles() const { return tris_.size(); }
    // The box around the triangles (build() first; both zero when empty).
    void bounds(render::Vec3& lo, render::Vec3& hi) const;

private:
    struct Tri {
        render::Vec3 a, e1, e2;
        u32 cut = kSolid; // cuts_ index: a cut-out's (kSolid: hides wherever hit)
    };
    static constexpr u32 kSolid = ~0u;
    // A texture's alpha (one byte a texel), for the cut-outs.
    struct AlphaMap {
        u32 w = 0, h = 0;
        bool clamp_u = false, clamp_v = false;
        std::vector<u8> a;
    };
    // A cut-out triangle: its UVs and vertex alpha at its corner a and their steps along e1 and e2,
    // its texture's alpha and the test's threshold (hides where texel x vertex alpha > `ref`).
    struct Cut {
        float uv[2], du1[2], du2[2];
        float va, dva1, dva2;
        float ref;
        const AlphaMap* map;
    };
    // Whether the ray from `o` along `d` meets triangle `t` within `max_dist`, where it hides.
    bool hides(const Tri& t, const render::Vec3& o, const render::Vec3& d, float max_dist) const;
    // Whether triangle `t` hides at barycentric (u, v).
    bool solid_at(const Tri& t, float u, float v) const;
    std::vector<Cut> cuts_;
    std::vector<std::unique_ptr<AlphaMap>> maps_;
    std::vector<std::pair<const void*, const AlphaMap*>> map_of_; // by texels, shared between models
    // A tree node: its box; a leaf holds tris_[first, first + count), an inner node (count 0)
    // has its children at `first` and `first` + 1.
    struct Node {
        float lo[3], hi[3];
        u32 first = 0, count = 0;
    };
    std::vector<Tri> tris_;
    std::vector<Node> nodes_;
};

// A drawn car for the same test: its body's triangles and its wheels where they stand, each a closed cylinder
// (GT3's depth test sees the whole car). One sphere around it all turns most rays away.
class CarOccluder {
public:
    // `body` (kept by the caller) in the model frame, placed by `model` (model frame -> world).
    CarOccluder(const Occluder& body, const render::Mat4& model);
    // A wheel `radius` by `width` about the x axis of `hub` (the hub's frame -> world).
    void add_wheel(const render::Mat4& hub, float radius, float width);
    bool empty() const { return radius_ < 0; }
    bool segment_blocked(const render::Vec3& a, const render::Vec3& b) const;

private:
    struct Wheel {
        render::Mat4 to_hub;
        float radius = 0, half_width = 0;
    };
    void grow(const render::Vec3& center, float radius);
    const Occluder* body_;
    render::Mat4 to_body_;
    std::array<Wheel, 4> wheels_;
    size_t wheel_count_ = 0;
    render::Vec3 center_{};
    float radius_ = -1; // the sphere's (< 0: nothing in it)
};

} // namespace gt3r::race
