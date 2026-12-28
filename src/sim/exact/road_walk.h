#pragma once

// The steps both course walks take on the road block (the collision step's, sim/course_collision.h, and the ground
// query's, course_ground.h): the breakpoint search 0x2273F0 and the segment group filter.

#include "base/ee_float.h"

#include <climits>
#include <vector>

namespace gt3r::sim::exact {

constexpr int kRoadBelow = INT_MIN + 1, kRoadAbove = INT_MAX - 1;

// 0x2273F0: the cell index of v along sorted breakpoints: the last i with bp[i] <= v; kRoadBelow / kRoadAbove off the ends.
inline int road_search(const std::vector<ee::F>& bp, ee::F v) {
    int hi = int(bp.size()) - 1;
    if (v < bp[0]) return kRoadBelow;
    if (bp[size_t(hi)] <= v) return kRoadAbove;
    int lo = 0;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (v < bp[size_t(mid)]) hi = mid;
        else lo = mid + 1;
    }
    return lo - 1;
}

// The group filter: the hint's segment, its neighbours (seg + 0x16: u16 count, ids), or everything without a hint.
inline bool road_group_passes(int seg, int hint, const std::vector<std::vector<u16>>& neighbours) {
    if (seg == hint || hint < 0) return true;
    if (size_t(hint) >= neighbours.size()) return false;
    for (u16 n : neighbours[size_t(hint)])
        if (n == seg) return true;
    return false;
}

} // namespace gt3r::sim::exact
