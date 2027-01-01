#pragma once

// The ray-cast occlusion tests' sample cycle (the lamp glows' box_visibility, the sun's
// SunParams::visibility). The original depth-tests a box of pixels around each light; here a 3 x 3
// grid of rays through that box, which alone moves in steps of a ninth as an edge crosses a ray.
// With a history the grid is shifted each frame to one of kCycle places inside its cells (the
// 3 x 3 cells tile the box), and each light's open fraction is the mean over the last kCycle
// frames: 72 points across the box, steady while nothing moves. One history per view (each
// draws its own grid); a camera cut starts every light over.

#include "render/math3d.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <utility>

namespace gt3r::race {

class OcclusionHistory {
public:
    static constexpr int kCycle = 8;
    static constexpr int kAhead = 8;
    // Starts a frame of the view with eye `eye` and world -> eye `view`: the next grid place. A
    // jump of the eye over 10 m or a turn over 30 degrees since the last frame is a cut: every
    // light starts over.
    void begin(const render::Vec3& eye, const render::Mat4& view);
    // This frame's grid shift, in grid cells (-0.5..0.5 each way), or that of the frame `ahead` frames on.
    std::array<float, 2> shift(int ahead = 0) const;
    // Adds this frame's open fraction (0..1) for the light `key` (stable while it exists; of car `car`: cars of one
    // model and paint share their lamps' records) and returns the mean over its last kCycle frames (fewer since it
    // came into the test).
    float add(const void* key, float open, int car = 0);
    // As add(), with `grid(shift)` the open fraction of a grid shifted so. A grid all covered (or all open) that the
    // mean does not show yet: something has just come in front of the light, or gone. When the cycle's other grids
    // agree, the light starts over with this frame, so nothing shines on through a passing car. A light at rest never
    // starts over: its mean is the cycle's. At most kAhead lights a frame look at the other grids, so that many cars
    // crossing at once cost no more: the next ones keep their mean and look the frame after. `all(shift, open)` tells
    // whether a grid shifted so is all `open` (0 or 1): its first ray that is not answers.
    template <class Grid, class All> float test(const void* key, int car, const Grid& grid, const All& all) {
        const float open = grid(shift());
        const float mean = add(key, open, car);
        if (mean == open || (open != 0 && open != 1) || ahead_ >= kAhead * (kCycle - 1)) return mean;
        for (int i = 1; i < kCycle; ++i) {
            ++ahead_;
            if (!all(shift(i), open)) return mean;
        }
        lights_[{key, car}].count = 0;
        return add(key, open, car);
    }
    template <class Grid> float test(const void* key, int car, const Grid& grid) {
        return test(key, car, grid, [&](const std::array<float, 2>& s, float open) { return grid(s) == open; });
    }

private:
    struct Entry {
        float open[kCycle] = {};
        int count = 0;
        uint32_t seen = 0; // the frame it was last added in
    };
    using Key = std::pair<const void*, int>;
    struct KeyHash {
        size_t operator()(const Key& k) const {
            return std::hash<const void*>()(k.first) ^ (size_t(k.second) * size_t(0x9E3779B1u));
        }
    };
    std::unordered_map<Key, Entry, KeyHash> lights_;
    uint32_t frame_ = 0;
    int ahead_ = 0; // the grids of other frames looked at in this one (test)
    bool started_ = false;
    render::Vec3 eye_{};
    render::Vec3 forward_{};
};

} // namespace gt3r::race
