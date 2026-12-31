#pragma once

// Tyre smoke and dirt dust (GT3's race smoke system; facts in docs/dev/RACE.md "Tyre smoke").
// A pool of 256 puffs shared by every car: each tick every wheel with smoke-emission intensity
// (VehicleTelemetry::smoke_emit, physics §8.3b; not the slip intensity) > 0.001
// on a surface class the course enables emits one puff at its contact point (no horizontal
// velocity); puffs grow, rise, spin and fade linearly and are drawn as camera-facing,
// back-to-front sorted, alpha-blended quads with the course's smoke texture (slot 26, four
// 32x64 frames). Per class (Env0 +0x4D0, 6 x 0x44 bytes): RGB, opacity (0 = off), size, growth,
// rise, spin, fade, gravity, alphamix, fade spread n. Env0 +0x910: shade floor for the colour.

#include "base/bytes.h"
#include "render/gpu_model.h"
#include "render/view3d.h"
#include "scene/model.h"

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace gt3r::race {

// The view tyre smoke is drawn for (GT3's per-puff cull): `forward` = camera view direction,
// `proj_x` = the projection's x scale (1 / tan(horizontal half-FOV); 0 = no size test).
// The default (zero forward) culls nothing.
struct SmokeView {
    render::Vec3 forward{0, 0, 0};
    float proj_x = 0;
    float near_m = 0.1f, far_m = 1e9f;
    // A course whose fog thins the puffs: its fog's A and b (DrawOptions::fog_gt3); b = 1 leaves them as they are.
    float fog_a = 0, fog_b = 1;
};

class TyreSmoke {
public:
    struct LoadOptions {
        // The course's puff blend (Env0 +0x918), for a game that draws the puffs straight into every view without the
        // reduced buffer of +0x914 / +0x91C: 0x48 adds them weighted by their alpha (ALPHA 0x48: Cs x As + Cd); any other
        // value blends them normally (ALPHA 0x44). Either way through the ground-line split, in the mirror too. Unset: GT3's
        // way, the divisors' buffer added to the frame where they are over 1, else the normal blend.
        std::optional<s32> blend;
    };
    // `env0` = course slot 32, `tex` = course slot 26 (Tex1). False when the course has none.
    bool load(render::GpuContext& ctx, ByteSpan env0, ByteSpan tex, const LoadOptions& options = {});
    bool loaded() const { return gpu_ != nullptr; }
    void clear();
    // One wheel, one 1/60 s tick: `surface_index` = sim::surface_index of the wheel,
    // `intensity` = VehicleTelemetry::smoke_emit, `sun` = road shade A under the wheel, `right_side`
    // = wheels 1 / 3.
    void emit(const render::Vec3& contact, int surface_index, float intensity, float sun, bool right_side);
    void update(double dt);
    using View = SmokeView;
    // GT3 drops a puff when its centre depth d is not inside (near, far) or when it would be
    // more than two screen widths across (proj_x * size / d >= 2): the camera never sees a
    // puff it is inside of or right next to (no near clipping exists for them).
    static bool visible(const View& v, float depth, float size) {
        if (v.forward.x == 0 && v.forward.y == 0 && v.forward.z == 0) return true;
        return depth > v.near_m && depth < v.far_m && !(v.proj_x > 0 && v.proj_x * size >= 2.0f * depth);
    }
    // A puff's share of its alpha at depth d: the visibility of the view's fog there, b + (1 - b) min(1, A / d).
    static float fog_share(const View& v, float depth) {
        if (v.fog_b >= 1.0f || depth <= v.fog_a) return 1.0f;
        const float b = v.fog_b > 0 ? v.fog_b : 0.0f, a = v.fog_a > 0 ? v.fog_a : 0.0f;
        return b + (1 - b) * (a / depth);
    }
    // Writes the quads facing the camera, sorted back to front, and appends the item.
    // `mirror`: the rear-view mirror's pass (GT3 draws every puff whole there, without the
    // ground-line split, alpha-blended on every course: presentation §H2).
    void add_items(std::vector<render::DrawItem>& items, const render::Vec3& eye, const render::Vec3& cam_right,
                   const render::Vec3& cam_up, const View& view = {}, bool mirror = false);
    size_t live() const;
    // Every puff and the random numbers' place, put back by set_state: the smoke goes on as it did from there (the device
    // test's section starting over).
    struct State;
    std::shared_ptr<const State> state() const;
    void set_state(const State& s);
    // The farthest any live puff reaches from `eye` (its quad's corners lie size x sqrt 2 from its middle); 0 with none
    // (DrawOptions::offscreen_far).
    float farthest(const render::Vec3& eye) const;
    // How many times over the puffs add_items would draw cover the picture, on average over it: what drawing them at its
    // size costs the GPU (each puff's square on the screen, the part within it; what hides them left out of account).
    static float share_of_picture(const render::Mat4& view, const render::Mat4& proj, const render::Vec3& pos, float size); // one puff's
    float layers(const render::Mat4& view, const render::Mat4& proj, const render::Vec3& eye, const View& v = {}) const;

private:
    struct Class {
        float rgb[3] = {1, 1, 1};
        float opacity = 0, size = 0.3f, growth = 2.4f, vy = 0.9f, spin = 114, fade = 0.6f, gravity = 0, alphamix = 1;
        u32 n = 0;
    };
    struct Puff {
        bool live = false;
        int k = 0, cls = 0;
        bool right = false;
        float rgb[3] = {1, 1, 1};
        float size = 0, strength = 0, weight = 1, rot = 0, vy = 0, fade_m = 1, grow_m = 1;
        render::Vec3 pos, ground;
    };
    float rand01();
    std::array<Class, 6> classes_{};
    float shade_floor_ = 0.42f;
    bool additive_ = false; // added to the frame: GT3's reduced smoke buffer (Env0 +0x914 / +0x91C), or LoadOptions::blend 0x48
    bool whole_ = false;    // every puff whole, without the ground-line split: GT3's reduced smoke buffer
    std::vector<Puff> puffs_ = std::vector<Puff>(256);
    static constexpr size_t kVerts = 10; // per puff: two polygon fans of 5 (above / below the ground line)
    std::vector<std::pair<float, u32>> order_; // persistent (dist2, puff index) sort scratch
    std::vector<scene::Vertex> verts_;
    std::unique_ptr<render::GpuModel> gpu_;
    std::unique_ptr<render::GpuModel> gpu_blend_; // additive courses: the mirror's alpha-blended copy
    u32 rng_ = 0x12345678u;
};

} // namespace gt3r::race
