#include "race/road_shade.h"

#include <algorithm>
#include <cmath>

namespace gt3r::race {

namespace {

// One RGBA8 texture per course. The Nürburgring needs 6103 x 4865 at one metre per texel.
constexpr int kSunMapSide = 8192;
constexpr int kSunMapTexels = 128 * 1024 * 1024 / sizeof(u32);

// Tests one triangle; updates `best` when it contains (x, z) below y_max and is higher.
void test(const course::RoadSegment& s, const course::RoadTriangle& t, float x, float z, float y_max, float& best_y,
          RoadShade& out) {
    if (t.a >= s.vertices.size() || t.b >= s.vertices.size() || t.c >= s.vertices.size()) return;
    const course::Vec3 &a = s.vertices[t.a], &b = s.vertices[t.b], &c = s.vertices[t.c];
    float d = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
    if (std::fabs(d) < 1e-12f) return;
    float l0 = ((b.z - c.z) * (x - c.x) + (c.x - b.x) * (z - c.z)) / d;
    float l1 = ((c.z - a.z) * (x - c.x) + (a.x - c.x) * (z - c.z)) / d;
    float l2 = 1 - l0 - l1;
    const float eps = -1e-5f;
    if (l0 < eps || l1 < eps || l2 < eps) return;
    float y = l0 * a.y + l1 * b.y + l2 * c.y;
    if (y > y_max || (out.hit && y <= best_y)) return;
    best_y = y;
    auto attr = [&](u16 i, int hi) -> float {
        if (i >= s.vertex_attrs.size()) return 1.0f;
        return float((s.vertex_attrs[i] >> (hi ? 16 : 0)) & 0xFFFF) / 65535.0f;
    };
    out.hit = true;
    out.a = l0 * attr(t.a, 0) + l1 * attr(t.b, 0) + l2 * attr(t.c, 0);
    out.b = l0 * attr(t.a, 1) + l1 * attr(t.b, 1) + l2 * attr(t.c, 1);
    out.raw_a = t.a < s.vertex_attrs.size() ? u16(s.vertex_attrs[t.a] & 0xFFFF) : 0;
}

} // namespace

RoadShade road_shade(const course::Road& road, float x, float z, float y_max, bool use_grid) {
    RoadShade out;
    float best_y = 0;
    const course::RoadGrid& g = road.grid_index;
    if (use_grid && !g.empty()) {
        auto cell = [](const std::vector<float>& v, float p) -> int {
            auto it = std::upper_bound(v.begin(), v.end(), p);
            return int(it - v.begin()) - 1;
        };
        int cx = cell(g.xs, x), cz = cell(g.zs, z);
        int nx = int(g.xs.size()) - 1, nz = int(g.zs.size()) - 1;
        if (cx < 0 || cz < 0 || cx >= nx || cz >= nz) return out;
        size_t ci = size_t(cz) * size_t(nx) + size_t(cx);
        if (ci + 1 >= g.cell_begin.size()) return out;
        for (u32 k = g.cell_begin[ci]; k < g.cell_begin[ci + 1] && k < g.refs.size(); ++k) {
            const course::RoadGridRef& r = g.refs[k];
            if (r.segment >= road.segments.size()) continue;
            const course::RoadSegment& s = road.segments[r.segment];
            if (r.triangle < s.triangles.size()) test(s, s.triangles[r.triangle], x, z, y_max, best_y, out);
        }
        return out;
    }
    for (const course::RoadSegment& s : road.segments) {
        if (x < s.bounds_min.x || x > s.bounds_max.x || z < s.bounds_min.z || z > s.bounds_max.z) continue;
        for (const course::RoadTriangle& t : s.triangles) test(s, t, x, z, y_max, best_y, out);
    }
    return out;
}

RoadSunMap road_sun_map(const course::Road& road, int max_metres_per_texel) {
    // On point-light courses A indexes a lamp. Skip incomplete triangles and
    // those in full sun: they have no shade to cast onto the road highlight.
    if ((road.header_flag >> 8) != 0) return {};
    auto shaded = [](const course::RoadSegment& s, const course::RoadTriangle& t) {
        const auto last = std::max({t.a, t.b, t.c});
        if (last >= s.vertices.size() || last >= s.vertex_attrs.size()) return false;
        auto lit = [&](u16 i) { return (s.vertex_attrs[i] & 0xffff) == 0xffff; };
        return !lit(t.a) || !lit(t.b) || !lit(t.c);
    };
    // Bound world coordinates before converting to texels and signed centimetres.
    constexpr float limit = 100000;
    float x0 = limit, z0 = limit, x1 = -limit, z1 = -limit;
    for (const auto& s : road.segments)
        for (const auto& t : s.triangles) {
            if (!shaded(s, t)) continue;
            for (auto i : {t.a, t.b, t.c}) {
                const auto& v = s.vertices[i];
                if (!(std::fabs(v.x) < limit && std::fabs(v.z) < limit && std::fabs(v.y) < 327.0f)) return {};
                x0 = std::min(x0, v.x), z0 = std::min(z0, v.z);
                x1 = std::max(x1, v.x), z1 = std::max(z1, v.z);
            }
        }
    if (x1 <= x0 || z1 <= z0) return {};
    RoadSunMap map;
    // Use the finest spacing that fits. Bound memory and work on custom courses.
    float step = 1;
    for (;; ++map.metres_per_texel) {
        step = float(map.metres_per_texel);
        map.x = std::floor(x0) - step;
        map.z = std::floor(z0) - step;
        map.width = int(std::ceil((x1 - map.x) / step)) + 1;
        map.height = int(std::ceil((z1 - map.z) / step)) + 1;
        if (map.width <= kSunMapSide && map.height <= kSunMapSide && map.width * map.height <= kSunMapTexels)
            break;
        if (map.metres_per_texel >= max_metres_per_texel) return {};
    }
    map.rgba.resize(size_t(map.width) * size_t(map.height));
    int budget = 16 * 1024 * 1024;
    for (const auto& s : road.segments)
        for (const auto& t : s.triangles) {
            if (!shaded(s, t)) continue;
            const auto &a = s.vertices[t.a], &b = s.vertices[t.b], &c = s.vertices[t.c];
            const int left = int((std::min({a.x, b.x, c.x}) - map.x) / step);
            const int right = int((std::max({a.x, b.x, c.x}) - map.x) / step);
            const int top = int((std::min({a.z, b.z, c.z}) - map.z) / step);
            const int bottom = int((std::max({a.z, b.z, c.z}) - map.z) / step);
            budget -= (right - left + 1) * (bottom - top + 1);
            if (budget < 0) return {};
            for (int z = top; z <= bottom; ++z)
                for (int x = left; x <= right; ++x) {
                    float y = 0;
                    RoadShade sample;
                    test(s, t, map.x + (float(x) + 0.5f) * step, map.z + (float(z) + 0.5f) * step,
                         328.0f, y, sample);
                    if (!sample.hit) continue;
                    const u32 shade = u32(std::round(255 * std::clamp(1 - sample.a, 0.0f, 1.0f)));
                    if (!shade) continue;
                    const u32 h = u32(std::round(y * 100) + 32768);
                    u32& pixel = map.rgba[size_t(z * map.width + x)];
                    if (pixel) {
                        // Overlapping strips of the same road use the top surface,
                        // like road_shade. Between decks keep the lower road.
                        // Within one centimetre keep the stronger shade.
                        const int delta_cm = int(h) - int((pixel >> 8) & 0xffff);
                        if (delta_cm >= 100 || (delta_cm < 0 && delta_cm > -100)) continue;
                        if (delta_cm == 0 && shade <= (pixel & 255)) continue;
                    }
                    pixel = shade | (h << 8) | 0xff000000u;
                }
        }
    return map;
}

} // namespace gt3r::race
