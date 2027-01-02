#pragma once

#include "render/math3d.h"

#include <algorithm>
#include <cmath>

namespace gt3r::render {

// The course tree excludes moving vehicles. Allow 6 m for the near plane
// and another 6 m for the vehicle's body.
inline bool replay_vehicle_near(Vec3 eye, Vec3 position) {
    const Vec3 delta = position - eye;
    return dot(delta, delta) < 12 * 12;
}

// Legacy GLES loses reversed-Z precision in the [-w,w] conversion. Only
// trackside shots use this. Keep the game's existing lens and guard planes
// separate: this changes projection depth, never framing or guard clipping.
template <class Clear>
float replay_near(float original, float guard, float focus, const Frustum& frustum, const Vec3& eye,
                  const Mat4& view, Clear&& clear) {
    if (focus <= 25.0f) return original;
    const float desired = original + (focus - 25.0f) * 0.01f;
    const float conservative = std::max(original, std::min({desired, guard, 2.0f}));

    // For a fixed depth step, world-space error grows as distance squared
    // divided by the near distance. Aim for a millimetre at the subject
    // (about 1e-7 depth resolution). Only extend through clear foreground.
    const float target = original + (focus * focus - 25.0f * 25.0f) * 1e-4f;
    const float limit = std::min({target, 4 * guard, 6.0f});
    if (limit <= conservative) return conservative;
    const float radius = limit * std::sqrt(frustum.right * frustum.right + frustum.up * frustum.up);
    const Vec3 forward{-view.at(2, 0), -view.at(2, 1), -view.at(2, 2)};
    return clear(eye, forward, limit, radius) ? limit : conservative;
}

} // namespace gt3r::render
