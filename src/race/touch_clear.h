#pragma once

// Touch screens: how far a block of the race display moves sideways to keep clear of the on-screen controls.

#include <SDL3/SDL_rect.h>

#include <algorithm>
#include <vector>

namespace gt3r::race {

// How far a block drawn as `parts` (UI units) must move sideways (dir -1 left, +1 right) for every part to keep
// kControlGap from every touch control in `controls`; 0 when none covers it. A control that only comes up under the
// block's bottom line (its top within kUnderlap of the block's bottom, about a line of the times) does not count: the
// block underlaps it. A move counts only when it takes the block further than before: a part moved to a control's edge
// can still touch it by a rounding hair, and moving it there again changes nothing. `s` only grows and takes at most one
// value per part and control, so the passes end.
constexpr float kControlGap = 4, kUnderlap = 24;
inline float clear_sideways(const std::vector<SDL_FRect>& parts, const std::vector<SDL_FRect>& controls, float dir) {
    float bottom = 0;
    for (const SDL_FRect& m : parts) bottom = std::max(bottom, m.y + m.h);
    float s = 0;
    for (bool moved = true; moved;) {
        moved = false;
        for (const SDL_FRect& c : controls) {
            if (c.y >= bottom - kUnderlap) continue;
            for (const SDL_FRect& m : parts) {
                const float x0 = m.x + dir * s - kControlGap, x1 = m.x + m.w + dir * s + kControlGap;
                if (!(x0 < c.x + c.w && c.x < x1 && m.y - kControlGap < c.y + c.h && c.y < m.y + m.h + kControlGap))
                    continue;
                const float past = dir < 0 ? m.x + m.w + kControlGap - c.x : c.x + c.w + kControlGap - m.x;
                if (past > s) s = past, moved = true;
            }
        }
    }
    return s;
}

} // namespace gt3r::race
