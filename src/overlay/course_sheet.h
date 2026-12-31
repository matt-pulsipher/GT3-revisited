#pragma once

// The course for Lua HUD mods (Hud::course): the parts both games fill the same way.

#include "overlay/overlay.h"

#include <algorithm>
#include <cmath>

namespace gt3r::overlay {

constexpr int kMaxCoursePoints = 1000; // a script keeps them in its 2 MiB
constexpr float kCourseStep = 10;      // metres, more on a road too long for that

// A distance the game keeps past the line (the pit lane's), on the lap: 0 up to its length.
inline float on_lap(float d, float length) {
    if (!(length > 0)) return d;
    d = std::fmod(d, length);
    return d < 0 ? d + length : d;
}

// The road's middle at even steps, the whole lap or from `from` to `to`. `at(distance, point)` answers false where it finds
// no road. A lap with a hole in it has no line.
template <class At>
void course_line(CourseSheet& s, float from, float to, At at) {
    s.line.clear(), s.line_step = 0, s.line_start = from;
    const float length = to - from;
    if (!(length > 1)) return;
    const int spans = std::clamp(int(std::ceil(length / kCourseStep)), 2, kMaxCoursePoints - 1);
    s.line_step = length / float(spans);
    const int points = spans + (s.loop ? 0 : 1); // (a lap's last span ends at its first point)
    s.line.reserve(size_t(points));
    for (int i = 0; i < points; ++i) {
        CourseSheet::Point p{};
        if (!at(from + float(i) * s.line_step, p)) {
            if (s.loop || i < 2) s.line.clear(), s.line_step = 0; // (an open road's line stops there)
            return;
        }
        s.line.push_back(p);
    }
}

} // namespace gt3r::overlay
