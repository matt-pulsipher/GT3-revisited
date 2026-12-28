#include "formats/course/road_layout.h"

#include "formats/json.h"
#include "formats/course/road_build.h"
#include "formats/course/road_glb.h"
#include "formats/course/layout_glb.h"
#include "formats/model/gltf.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <numbers>
#include <optional>
#include <set>

namespace gt3r::course {

namespace {

u32 bits(float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    return v;
}
float rdf(ByteSpan d, size_t o) {
    const u32 v = rd32(d, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
void put32(Bytes& d, size_t o, u32 v) {
    for (int k = 0; k < 4; ++k) d[o + size_t(k)] = u8(v >> (8 * k));
}

constexpr double kTau = 2 * std::numbers::pi;

// The road's height under (x, z), else the fallback.
float road_y(const Road& road, float x, float z, float fallback = 0) {
    const std::optional<float> y = road.height_at(x, z);
    return y ? *y : fallback;
}

// The segment of the highest road triangle under (x, z) (-1: none).
int segment_under(const Road& road, float x, float z) {
    int best = -1;
    float best_y = -1e30f;
    for (size_t si = 0; si < road.segments.size(); ++si) {
        const RoadSegment& s = road.segments[si];
        if (x < s.bounds_min.x || x > s.bounds_max.x || z < s.bounds_min.z || z > s.bounds_max.z) continue;
        for (const RoadTriangle& t : s.triangles) {
            const Vec3 &a = s.vertices[t.a], &b = s.vertices[t.b], &c = s.vertices[t.c];
            const float d = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
            if (std::fabs(d) < 1e-12f) continue;
            const float l0 = ((b.z - c.z) * (x - c.x) + (c.x - b.x) * (z - c.z)) / d;
            const float l1 = ((c.z - a.z) * (x - c.x) + (a.x - c.x) * (z - c.z)) / d;
            const float l2 = 1 - l0 - l1;
            if (l0 < 0 || l1 < 0 || l2 < 0) continue;
            const float y = l0 * a.y + l1 * b.y + l2 * c.y;
            if (y > best_y) best_y = y, best = int(si);
        }
    }
    return best;
}

// The block's wall points, each one's road segment as the wall grid lists it (nearest_road_segment where it lists none).
struct OwnWalls {
    std::vector<WallPoint> points;
    std::vector<u16> segments;
    std::vector<std::pair<size_t, size_t>> loops; // [first, end)
};
OwnWalls own_walls(const Road& road) {
    OwnWalls w;
    w.points = road.wall_points;
    w.segments.assign(w.points.size(), 0xFFFF);
    for (const RoadGridRef& r : road.wall_grid.refs)
        if (r.triangle < w.segments.size()) w.segments[r.triangle] = r.segment;
    for (size_t i = 0; i < w.points.size(); ++i)
        if (w.segments[i] == 0xFFFF) w.segments[i] = nearest_road_segment(road, w.points[i].pos);
    for (size_t i = 0; i < w.points.size();) {
        size_t n = w.points[i].tag & 0xFFFF;
        if (n == 0 || i + n > w.points.size()) n = w.points.size() - i;
        w.loops.push_back({i, i + n});
        i += n;
    }
    return w;
}

// --- the AI lines section --------------------------------------------------------------------------------------------

double heading_angle(s32 h) { return double(s16(u16(h))) * kTau / 4096.0; }

// A heading word for direction (dx, dz), the one of its values (4096 apart) nearest `near` (none: -2048..2047).
s32 heading_near(double dx, double dz, std::optional<s32> near) {
    s32 h = ai_heading(dx, dz);
    if (near) {
        const s32 o = s32(s16(u16(*near)));
        while (h - o > 2048) h -= 4096;
        while (o - h > 2048) h += 4096;
        if (h < -32768 || h > 32767) h = ai_heading(dx, dz);
    }
    return h;
}

} // namespace

std::vector<u32> wall_tags(const std::vector<u16>& flags) {
    const size_t n = flags.size();
    std::vector<u32> out(n);
    for (size_t i = 0; i < n; ++i) out[i] = u32(flags[i]) << 16;
    if (n) out[0] |= u32(n) & 0xFFFF, out[n - 1] |= u32(0x10000 - n) & 0xFFFF;
    if (n == 1) out[0] = (u32(flags[0]) << 16) | 1; // (a lone point: its own loop)
    return out;
}

u16 nearest_road_segment(const Road& road, const Vec3& p) {
    double best = INFINITY;
    u16 seg = 0;
    const std::array<float, 3> q{p.x, p.y, p.z};
    for (size_t s = 0; s < road.segments.size(); ++s) {
        const RoadSegment& g = road.segments[s];
        // (a segment whose bounds lie further than the nearest so far: none of its triangles is nearer)
        const double bx = std::max({0.0, double(g.bounds_min.x) - p.x, double(p.x) - g.bounds_max.x});
        const double by = std::max({0.0, double(g.bounds_min.y) - p.y, double(p.y) - g.bounds_max.y});
        const double bz = std::max({0.0, double(g.bounds_min.z) - p.z, double(p.z) - g.bounds_max.z});
        if (bx * bx + by * by + bz * bz > best) continue;
        for (const RoadTriangle& t : g.triangles) {
            const Vec3 &a = g.vertices[t.a], &b = g.vertices[t.b], &c = g.vertices[t.c];
            const double d = point_triangle_distance2(q, {a.x, a.y, a.z}, {b.x, b.y, b.z}, {c.x, c.y, c.z});
            if (d < best) best = d, seg = u16(s);
        }
    }
    return seg;
}

Checkpoint checkpoint_record(float x0, float z0, float x1, float z1, float distance) {
    Checkpoint c{x0, z0, x1, z1, distance, 0, 0, 0};
    const float ex = x1 - x0, ez = z1 - z0, l = std::sqrt(ex * ex + ez * ez);
    if (l > 0) c.dir_x = -ez / l, c.dir_z = ex / l;
    c.unknown = -(c.dir_x * x0 + c.dir_z * z0);
    return c;
}

std::vector<float> checkpoint_distances(const std::vector<Checkpoint>& cps, bool ring, size_t anchor, float at, float* length) {
    const size_t n = cps.size();
    std::vector<float> out(n, 0);
    if (!n) {
        if (length) *length = 0;
        return out;
    }
    auto step = [&](size_t a, size_t b) {
        const double ax = (double(cps[a].x0) + cps[a].x1) / 2, az = (double(cps[a].z0) + cps[a].z1) / 2;
        const double bx = (double(cps[b].x0) + cps[b].x1) / 2, bz = (double(cps[b].z0) + cps[b].z1) / 2;
        return std::hypot(bx - ax, bz - az);
    };
    double total = 0;
    std::vector<double> along(n, 0); // from checkpoint 0
    for (size_t k = 1; k < n; ++k) along[k] = along[k - 1] + step(k - 1, k);
    total = along[n - 1] + (ring && n > 1 ? step(n - 1, 0) : 0);
    anchor = std::min(anchor, n - 1);
    for (size_t k = 0; k < n; ++k) {
        double d = double(at) + along[k] - along[anchor];
        if (ring && total > 0) d = std::fmod(std::fmod(d, total) + total, total);
        out[k] = float(d);
    }
    if (length) *length = float(total);
    return out;
}

s32 ai_heading(double dx, double dz) {
    s32 h = s32(std::lround(std::atan2(dx, dz) / kTau * 4096.0));
    if (h >= 2048) h -= 4096;
    return h;
}

AiSection ai_section(ByteSpan d) {
    if (d.size() < 0x28) throw FormatError("AI lines: section too small");
    AiSection s;
    const u32 size = rd32(d, 0);
    s.version = rd32(d, 4);
    if ((s.version != 7 && s.version != 8) || size > d.size() || size < 0x28) throw FormatError("AI lines: bad header");
    if (s.version == 8) {
        if (size < 0x48) throw FormatError("AI lines: section too small");
        std::memcpy(s.stamp.data(), d.data() + 0x28, 0x20);
    }
    for (int li = 0; li < 7; ++li) {
        const u32 off = rd32(d, 0x0C + 4 * size_t(li));
        if (!off) continue;
        if (u64(off) + 4 > size) throw FormatError("AI lines: line offset out of range");
        const u32 n = rd32(d, off);
        if (u64(n) * 40 > size - off - 4) throw FormatError("AI lines: line too long");
        s.present[size_t(li)] = true;
        for (u32 k = 0; k < n; ++k) {
            std::array<s32, 10> r{};
            for (size_t w = 0; w < 10; ++w) r[w] = s32(rd32(d, off + 4 + 40 * size_t(k) + 4 * w));
            s.lines[size_t(li)].push_back(r);
        }
    }
    return s;
}

Bytes write_ai_section(const AiSection& s) {
    Bytes out(s.version == 8 ? 0x48 : 0x28, 0);
    put32(out, 4, s.version);
    if (s.version == 8) std::memcpy(out.data() + 0x28, s.stamp.data(), 0x20);
    for (int li = 0; li < 7; ++li) {
        if (!s.present[size_t(li)]) continue;
        put32(out, 0x0C + 4 * size_t(li), u32(out.size()));
        const auto& line = s.lines[size_t(li)];
        size_t o = out.size();
        out.resize(o + 4 + 40 * line.size(), 0);
        put32(out, o, u32(line.size()));
        o += 4;
        for (const auto& r : line)
            for (size_t w = 0; w < 10; ++w, o += 4) put32(out, o, u32(r[w]));
    }
    put32(out, 0, u32(out.size()));
    out.resize((out.size() + 63) / 64 * 64, 0);
    return out;
}

GlbPlainLayer layout_glb_layer(ByteSpan gtrw, ByteSpan ai, const std::string& name) {
    const Road road = Road::parse(gtrw);
    GlbPlainLayer l;
    l.name = name;
    l.materials = {{"wall", {0.85f, 0.25f, 0.1f}, ""},
                   {"checkpoint", {0.1f, 0.5f, 0.95f}, ""},
                   {"ai line", {0.1f, 0.9f, 0.2f}, ""}};

    // Walls: a loop of lines each.
    const OwnWalls w = own_walls(road);
    for (size_t k = 0; k < w.loops.size(); ++k) {
        const auto [a, b] = w.loops[k];
        GlbPlainMesh m;
        m.name = "wall " + std::to_string(k);
        GlbPlainAttribute idx{"_GT3R_WALL_POINT", 1, {}}, fl{"_GT3R_WALL_FLAGS", 1, {}};
        GlbPlainPrimitive p{2, {}, true};
        p.material = 0;
        for (size_t i = a; i < b; ++i) {
            const Vec3& v = w.points[i].pos;
            m.positions.insert(m.positions.end(), {v.x, v.y, v.z});
            idx.values.push_back(float(i)), fl.values.push_back(float(w.points[i].tag >> 16));
            const u32 j = u32(i - a), next = i + 1 < b ? j + 1 : 0;
            if (b - a > 1 && !(b - a == 2 && next == 0)) p.indices.insert(p.indices.end(), {j, next});
        }
        if (p.indices.empty() && b - a == 2) p.indices = {0, 1};
        m.attributes = {std::move(idx), std::move(fl)};
        m.primitives.push_back(std::move(p));
        l.meshes.push_back(std::move(m));
    }

    // The start grid.
    for (size_t i = 0; i < road.grid.size(); ++i) {
        const GridSlot& g = road.grid[i];
        GlbPlainEmpty e;
        e.name = "grid " + std::to_string(i + 1);
        e.position = {g.pos.x, g.pos.y, g.pos.z};
        e.yaw = g.yaw;
        char b[160];
        std::snprintf(b, sizeof b, "{\"x\":%.9g,\"y\":%.9g,\"z\":%.9g,\"yaw\":%.9g}", double(g.pos.x), double(g.pos.y), double(g.pos.z),
                      double(g.yaw));
        e.extras = b;
        l.empties.push_back(std::move(e));
    }

    // Checkpoints: a line each, its ends at the road's height.
    if (!road.checkpoints.empty()) {
        GlbPlainMesh m;
        m.name = "checkpoints";
        GlbPlainAttribute idx{"_GT3R_CHECKPOINT", 1, {}}, end{"_GT3R_END", 1, {}}, dist{"_GT3R_DISTANCE", 1, {}};
        GlbPlainPrimitive p{1, {}, true};
        for (size_t k = 0; k < road.checkpoints.size(); ++k) {
            const Checkpoint& c = road.checkpoints[k];
            const float mid = road_y(road, (c.x0 + c.x1) / 2, (c.z0 + c.z1) / 2);
            m.positions.insert(m.positions.end(), {c.x0, road_y(road, c.x0, c.z0, mid), c.z0, c.x1, road_y(road, c.x1, c.z1, mid), c.z1});
            for (int e = 0; e < 2; ++e) idx.values.push_back(float(k)), end.values.push_back(float(e)), dist.values.push_back(c.distance);
            p.indices.insert(p.indices.end(), {u32(2 * k), u32(2 * k + 1)});
        }
        m.attributes = {std::move(idx), std::move(end), std::move(dist)};
        m.primitives.push_back(std::move(p));
        l.meshes.push_back(std::move(m));
    }

    // AI lines: each line's control points joined in order.
    if (!ai.empty()) {
        const AiSection s = ai_section(ai);
        for (int li = 0; li < 7; ++li) {
            const auto& line = s.lines[size_t(li)];
            if (line.empty()) continue;
            GlbPlainMesh m;
            m.name = "ai line " + std::to_string(li);
            GlbPlainAttribute idx{"_GT3R_AI_POINT", 1, {}}, rad{"_GT3R_AI_RADIUS", 1, {}};
            GlbPlainPrimitive p{2, {}, true};
            for (size_t k = 0; k < line.size(); ++k) {
                const float x = -float(line[k][1]) / 4096.0f, z = float(line[k][2]) / 4096.0f;
                m.positions.insert(m.positions.end(), {x, road_y(road, x, z), z});
                idx.values.push_back(float(k)), rad.values.push_back((line[k][0] & 1) ? float(line[k][6]) / 4096.0f : 0.0f);
                if (k + 1 < line.size()) p.indices.insert(p.indices.end(), {u32(k), u32(k + 1)});
            }
            m.attributes = {std::move(idx), std::move(rad)};
            if (p.indices.empty()) p.indices = {0, 0}; // (a line of one point: kept as a point of its own)
            m.primitives.push_back(std::move(p));
            l.meshes.push_back(std::move(m));
        }
    }
    return l;
}

LayoutFromGlb layout_from_glb(ByteSpan glb, ByteSpan gtrw, ByteSpan ai_bytes, const LayoutFromGlbOptions& opt) {
    return layout_from_glb(GlbDocument(glb), gtrw, ai_bytes, opt);
}

LayoutFromGlb layout_from_glb(const GlbDocument& glb, ByteSpan gtrw, ByteSpan ai_bytes, const LayoutFromGlbOptions& opt) {
    LayoutFromGlb out;
    out.gtrw.assign(gtrw.begin(), gtrw.end());
    out.ai.assign(ai_bytes.begin(), ai_bytes.end());
    const std::vector<std::string> layers = glb.layers();
    if (std::find(layers.begin(), layers.end(), "layout") == layers.end()) return out;
    const GlbPlainLayer layer = glb.plain_layer("layout");
    layout_require_lines(layer, layout_glb_layer(gtrw, ai_bytes));
    const Road road = Road::parse(gtrw);
    const bool fresh = opt.always_rebuilt;
    RoadLayoutEdit edit;

    // --- walls ---
    {
        const OwnWalls own = own_walls(road);
        std::vector<WallPoint> points;
        std::vector<u16> segs;
        const std::vector<LayoutWall> walls =
            layout_walls(layer, fresh, [&](float x, float z) { return road.height_at(x, z).has_value(); });
        for (const LayoutWall& w : walls) {
            const size_t first = points.size();
            for (size_t i = 0; i < w.pos.size(); ++i) {
                WallPoint wp;
                wp.pos = {w.pos[i][0], w.pos[i][1], w.pos[i][2]};
                points.push_back(wp);
                // (a point where it was keeps its segment)
                const long k = w.number[i];
                if (k >= 0 && size_t(k) < own.points.size() && own.points[size_t(k)].pos.x == wp.pos.x &&
                    own.points[size_t(k)].pos.y == wp.pos.y && own.points[size_t(k)].pos.z == wp.pos.z) {
                    points.back().pos = own.points[size_t(k)].pos; // (its own bits: -0 kept)
                    segs.push_back(own.segments[size_t(k)]);
                } else
                    segs.push_back(nearest_road_segment(road, wp.pos));
            }
            const std::vector<u32> tags = wall_tags(w.flags);
            for (size_t i = 0; i < tags.size(); ++i) points[first + i].tag = tags[i];
        }
        bool same = points.size() == own.points.size() && segs == own.segments;
        for (size_t i = 0; same && i < points.size(); ++i)
            same = bits(points[i].pos.x) == bits(own.points[i].pos.x) && bits(points[i].pos.y) == bits(own.points[i].pos.y) &&
                   bits(points[i].pos.z) == bits(own.points[i].pos.z) && points[i].tag == own.points[i].tag;
        if (!same || fresh) {
            if (points.size() > 0xFFFF) throw FormatError("walls: more than 65,535 points");
            edit.walls = std::move(points), edit.wall_segments = std::move(segs);
            out.walls = true;
        }
    }

    // --- start grid ---
    std::vector<GridSlot> grid;
    {
        for (LayoutPlace& e : layout_places(layer, "grid")) {
            layout_place_exact(e, fresh);
            GridSlot g;
            g.pos = {e.pos[0], e.pos[1], e.pos[2]};
            g.yaw = e.yaw;
            grid.push_back(g);
        }
        bool same = grid.size() == road.grid.size();
        for (size_t i = 0; same && i < grid.size(); ++i)
            same = bits(grid[i].pos.x) == bits(road.grid[i].pos.x) && bits(grid[i].pos.y) == bits(road.grid[i].pos.y) &&
                   bits(grid[i].pos.z) == bits(road.grid[i].pos.z) && bits(grid[i].yaw) == bits(road.grid[i].yaw);
        if (!same || fresh) edit.grid = grid, out.grid = true;
    }

    // --- checkpoints ---
    {
        struct Line {
            std::array<float, 2> a{}, b{};
            long index = -1;
            bool ends_known = false;
            float distance = NAN;
        };
        const bool ring = u8(rd16(gtrw, 0x20)) != 0;
        const std::vector<LayoutCheckpointLine> lines = layout_checkpoint_lines(layer, fresh);
        if (lines.empty() && !road.checkpoints.empty())
            throw FormatError("layer \"layout\" has no checkpoint lines (the mesh \"checkpoints\"): a race measures its laps by them");
        if (lines.size() > 0xFFFF) throw FormatError("layer \"layout\": more than 65,535 checkpoints");
        auto mid = [](const Line& c) { return std::array<float, 2>{(c.a[0] + c.b[0]) / 2, (c.a[1] + c.b[1]) / 2}; };
        std::array<float, 2> from{0, 0}, heading{0, 1};
        {
            const std::vector<GridSlot>& g = edit.grid ? *edit.grid : road.grid;
            if (!g.empty()) from = {g[0].pos.x, g[0].pos.z}, heading = {std::sin(g[0].yaw), std::cos(g[0].yaw)};
        }
        std::vector<Line> order;
        for (const LayoutCheckpointLine& c : layout_checkpoint_order(lines, ring, from, heading))
            order.push_back({{c.a[0], c.a[2]}, {c.b[0], c.b[2]}, c.index, c.ends_known, c.distance});
        // Records: a line where it was keeps its record; the others' by the rule, their ends turned so the normal
        // points against the direction of travel.
        const std::vector<Checkpoint>& was = road.checkpoints;
        std::vector<Checkpoint> cps;
        std::vector<bool> kept(order.size());
        const size_t n = order.size();
        for (size_t k = 0; k < n; ++k) {
            Line c = order[k];
            if (c.index >= 0 && size_t(c.index) < was.size() && c.ends_known) {
                const Checkpoint& o = was[size_t(c.index)];
                if (o.x0 == c.a[0] && o.z0 == c.a[1] && o.x1 == c.b[0] && o.z1 == c.b[1]) {
                    cps.push_back(o);
                    if (std::isfinite(c.distance) && c.distance != o.distance) cps.back().distance = c.distance;
                    kept[k] = true;
                    continue;
                }
            }
            if (!c.ends_known && n > 1) {
                const auto here = mid(c);
                const auto there = k + 1 < n ? mid(order[k + 1]) : ring ? mid(order[0]) : here;
                std::array<float, 2> travel{there[0] - here[0], there[1] - here[1]};
                if (k + 1 == n && !ring) {
                    const auto before = mid(order[k - 1]);
                    travel = {here[0] - before[0], here[1] - before[1]};
                }
                const Checkpoint r = checkpoint_record(c.a[0], c.a[1], c.b[0], c.b[1], 0);
                if (r.dir_x * travel[0] + r.dir_z * travel[1] > 0) std::swap(c.a, c.b);
            }
            cps.push_back(checkpoint_record(c.a[0], c.a[1], c.b[0], c.b[1], std::isfinite(c.distance) ? c.distance : 0));
        }
        bool same = cps.size() == was.size();
        for (size_t k = 0; same && k < cps.size(); ++k)
            same = kept[k] && std::memcmp(&cps[k], &was[k], sizeof(Checkpoint)) == 0;
        if (!same || fresh) {
            // Distances: measured along the line middles from the first checkpoint that is where it was and keeps its
            // distance (else the first with a distance; else the first, at 0).
            size_t anchor = n;
            for (size_t k = 0; k < n && anchor == n; ++k)
                if (kept[k] && std::isfinite(order[k].distance)) anchor = k;
            for (size_t k = 0; k < n && anchor == n; ++k)
                if (std::isfinite(order[k].distance)) anchor = k;
            const float at = anchor < n ? order[anchor].distance : 0;
            float length = 0;
            const std::vector<float> d = checkpoint_distances(cps, ring, anchor < n ? anchor : 0, at, &length);
            for (size_t k = 0; k < n; ++k) cps[k].distance = d[k];
            if (!ring) length = rdf(gtrw, 0x18);
            edit.checkpoints = std::move(cps), edit.length = length;
            out.checkpoints = true;
        }
    }

    if (edit.walls || edit.grid || edit.checkpoints) out.gtrw = gtrw_build(gtrw, gtrw_road_mesh(gtrw), nullptr, {false, &edit});

    // --- AI lines ---
    if (!ai_bytes.empty()) {
        const Road after = edit.walls || edit.grid || edit.checkpoints ? Road::parse(out.gtrw) : road;
        const AiSection was = ai_section(ai_bytes);
        AiSection s = was;
        std::array<const GlbPlainMesh*, 7> mesh{};
        for (const GlbPlainMesh* m : layout_meshes_named(layer, "ai line")) {
            const long n = layout_name_number(m->name, "ai line");
            if (n >= 0 && n < 7 && !mesh[size_t(n)]) mesh[size_t(n)] = m;
        }
        bool any = false;
        for (int li = 0; li < 7; ++li) {
            const auto& old = was.lines[size_t(li)];
            std::vector<std::array<s32, 10>> line;
            std::vector<bool> keep_heading;
            if (const GlbPlainMesh* m = mesh[size_t(li)]) {
                const LayoutAiLine p = layout_ai_line(*m, fresh);
                // Each point: its record where it was (its words), else made: the place, the arc's radius, the segment
                // under it; the headings made again where the line arriving at a point changed.
                std::vector<bool> moved, radius_given;
                for (size_t i = 0; i < p.pos.size(); ++i) {
                    const long k = p.number[i];
                    std::array<s32, 10> r{};
                    bool has = k >= 0 && size_t(k) < old.size();
                    if (has) r = old[size_t(k)];
                    const float x = p.pos[i][0], z = p.pos[i][2];
                    bool mv = !has;
                    if (!has || -float(r[1]) / 4096.0f != x || float(r[2]) / 4096.0f != z) { // (== : a 3D program keeps no -0)
                        r[1] = s32(std::lround(-double(x) * 4096.0)), r[2] = s32(std::lround(double(z) * 4096.0));
                        mv = true;
                    }
                    const float rad = p.radius[i];
                    const float had = (r[0] & 1) ? float(r[6]) / 4096.0f : 0.0f;
                    bool given = false;
                    if (std::isfinite(rad) && (!has || rad != had)) {
                        r[6] = s32(std::lround(double(rad) * 4096.0));
                        r[0] = (r[0] & ~1) | (r[6] != 0 ? 1 : 0);
                        given = true;
                        mv = true;
                    }
                    radius_given.push_back(given);
                    if (!has || mv) {
                        int seg = segment_under(after, x, z);
                        if (seg < 0) seg = nearest_road_segment(after, {x, road_y(after, x, z), z});
                        if (has && !mv) seg = r[4];
                        r[4] = seg;
                    }
                    line.push_back(r);
                    moved.push_back(mv);
                }
                // Headings (and the radius of an arc whose ends moved: the arc from the heading there to the next point).
                const size_t n = line.size();
                bool closed = false;
                if (n >= 4) {
                    const double ax = line.front()[1], az = line.front()[2], bx = line.back()[1], bz = line.back()[2];
                    closed = std::hypot(ax - bx, az - bz) / 4096.0 < 250.0;
                }
                std::vector<bool> changed(n);
                for (size_t i = 0; i < n; ++i) {
                    const size_t pi = i ? i - 1 : n - 1;
                    changed[i] = moved[i] || (n > 1 && (i || closed) && moved[pi]);
                }
                auto world = [&](size_t i) { return std::array<double, 2>{-double(line[i][1]) / 4096.0, double(line[i][2]) / 4096.0}; };
                for (size_t pass = 0; pass < 2; ++pass)
                    for (size_t i = 0; i < n; ++i) {
                        if (!changed[i] || n < 2) continue;
                        std::optional<s32> near;
                        if (p.number[i] >= 0) near = line[i][9];
                        const bool first_open = i == 0 && !closed;
                        const size_t pi = i ? i - 1 : n - 1;
                        if (first_open) {
                            const auto a = world(0), b = world(1);
                            line[i][9] = heading_near(b[0] - a[0], b[1] - a[1], near);
                            continue;
                        }
                        const auto a = world(pi), b = world(i);
                        const double cx = b[0] - a[0], cz = b[1] - a[1], cl = std::hypot(cx, cz);
                        if ((line[pi][0] & 1) && cl > 0 && radius_given[pi]) {
                            // (an arc of the radius the file gives: its end tangent is the chord turned by half the arc
                            // toward its side, the shorter of the two arcs)
                            const double ux = cx / cl, uz = cz / cl, lx = uz, lz = -ux; // (left of the chord)
                            const double r = double(line[pi][6]) / 4096.0;
                            const double half = std::asin(std::min(1.0, cl / (2 * std::fabs(r)))) * (r > 0 ? 1 : -1);
                            line[i][9] = heading_near(std::cos(half) * ux + std::sin(half) * lx, std::cos(half) * uz + std::sin(half) * lz, near);
                            continue;
                        }
                        if ((line[pi][0] & 1) && cl > 0) {
                            // (the arc from the point before: its end tangent is its start tangent mirrored about the chord)
                            const double h0 = heading_angle(line[pi][9]);
                            const double tx = std::sin(h0), tz = std::cos(h0), ux = cx / cl, uz = cz / cl;
                            const double dot = tx * ux + tz * uz;
                            if (moved[pi] || moved[i]) {
                                const double sn = ux * tz - uz * tx; // (> 0: turning left)
                                if (std::fabs(sn) < 1e-6) line[pi][0] &= ~1, line[pi][6] = 0;
                                else line[pi][6] = s32(std::lround(cl / (2 * sn) * 4096.0));
                            }
                            if (line[pi][0] & 1) {
                                line[i][9] = heading_near(2 * dot * ux - tx, 2 * dot * uz - tz, near);
                                continue;
                            }
                        }
                        line[i][9] = heading_near(cx, cz, near);
                    }
                for (size_t i = 0; i < n; ++i)
                    if (changed[i] || moved[i]) line[i][9] = s32(s16(u16(line[i][9]))); // (the word holds the heading sign-extended)
            }
            bool same = line.size() == old.size();
            for (size_t k = 0; same && k < line.size(); ++k) same = line[k] == old[k];
            if (!same || fresh) {
                s.lines[size_t(li)] = std::move(line);
                s.present[size_t(li)] = s.present[size_t(li)] || !s.lines[size_t(li)].empty();
                out.ai_lines[size_t(li)] = true;
                any = true;
            }
            (void)keep_heading;
        }
        if (any) out.ai = write_ai_section(s);
    }
    return out;
}

} // namespace gt3r::course
