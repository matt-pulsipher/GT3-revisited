// A course's layout as a layer of its .glb (formats/course/road_layout.h): the walls, start grid, checkpoints and AI lines
// read back unchanged give their sections byte for byte; made again by the rules alone they give the disc's data back at
// the rates printed; edits land where they are made; and a course of our own (a ring road with its walls, grid,
// checkpoints and AI line, on another course's scenery) is raced and lapped by CPU cars.

#include "test_framework.h"

#include "disc/core_image.h"
#include "formats/course/ai_lines.h"
#include "formats/course/course_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/road.h"
#include "formats/course/road_build.h"
#include "formats/course/road_glb.h"
#include "formats/course/road_layout.h"
#include "formats/course/course_model.h"
#include "formats/course/course_recipe.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "game/data/car_database.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "sim/course_collision.h"
#include "sim/exact/course_query.h"
#include "sim/exact/race.h"
#include "vfs/vfs.h"
#include "base/file.h"
#include "scene/model.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <numbers>
#include <set>

using namespace gt3r;
using namespace gt3r::course;
using gt3r::sim::exact::CourseQuery;
using gt3r::sim::exact::F;
using gt3r::sim::exact::Ground;

namespace {

constexpr double kPi = std::numbers::pi;

u32 bits(float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    return v;
}
void put32(Bytes& d, size_t o, u32 v) {
    for (int k = 0; k < 4; ++k) d[o + size_t(k)] = u8(v >> (8 * k));
}

Bytes glb_of(const std::vector<GlbPlainLayer>& plain) { return export_glb_layers({}, {}, {}, plain); }

GlbPlainMesh* mesh(GlbPlainLayer& l, const std::string& name) {
    for (GlbPlainMesh& m : l.meshes)
        if (m.name == name) return &m;
    return nullptr;
}

// The race progress (track distance) at (x, z), the segment found by the ground query.
float progress(const CourseQuery& q, float x, float z) {
    Ground g{};
    g.x = F(x), g.z = F(z), g.h = F(1e6f), g.seg = -1;
    q.ground(g);
    return q.progress(F(x), F(0.0f), F(z), g.miss ? -1 : g.seg).host();
}

// The wall points the collision step looks at for a 1 m box at (x, z) on segment `hint`, as positions.
std::set<std::array<u32, 3>> wall_candidates(const sim::CourseCollision& c, float x, float z, int hint) {
    std::vector<int> ids;
    c.wall_candidates(F(x - 0.5f), F(z - 0.5f), F(x + 0.5f), F(z + 0.5f), hint, ids);
    std::set<std::array<u32, 3>> out;
    for (int i : ids) {
        const auto& w = c.walls()[i];
        out.insert({bits(w.x.host()), bits(w.h.host()), bits(w.z.host())});
    }
    return out;
}

// --- a ring course of our own ---------------------------------------------------------------------------------------

// A ring road around (cx, cz) at height y: `pieces` segments counterclockwise seen from above (the lap turning left),
// tarmac `half` metres either side of radius r, grass 3 m beyond each edge; the layer's meshes "segment <n>".
GlbPlainLayer ring_road(float cx, float y, float cz, float r, float half, int pieces) {
    GlbPlainLayer l;
    l.name = "road";
    l.materials = {{"surface tarmac", {0.3f, 0.3f, 0.3f}, ""}, {"surface grass", {0.2f, 0.6f, 0.2f}, ""}};
    const float radii[4] = {r - half - 3, r - half, r + half, r + half + 3};
    const int steps = 4; // per piece
    for (int s = 0; s < pieces; ++s) {
        GlbPlainMesh m;
        m.name = "segment " + std::to_string(s);
        for (int k = 0; k <= steps; ++k) {
            // (the lap runs with the road on its left: angle decreasing in GT3's frame turns left seen from above)
            const double a = -2 * kPi * (double(s) + double(k) / steps) / pieces;
            for (float rr : radii) m.positions.insert(m.positions.end(), {cx + rr * float(std::cos(a)), y, cz + rr * float(std::sin(a))});
        }
        GlbPlainPrimitive tarmac{0, {}, false}, grass{1, {}, false};
        for (u32 k = 0; k < u32(steps); ++k)
            for (u32 b = 0; b < 3; ++b) {
                const u32 i0 = 4 * k + b, i1 = i0 + 1, j0 = i0 + 4, j1 = i1 + 4;
                GlbPlainPrimitive& p = b == 1 ? tarmac : grass;
                p.indices.insert(p.indices.end(), {i0, j0, i1, i1, j0, j1});
            }
        m.primitives = {tarmac, grass};
        l.meshes.push_back(std::move(m));
    }
    return l;
}

// Its layout: walls along both outer edges (a loop each), `places` grid places behind the start line on the racing
// line, a checkpoint every ~15 m (the first at the start line, angle 0), and AI lines 0, 1, 2 and 5: eight arcs round
// the ring's middle.
GlbPlainLayer ring_layout(float cx, float y, float cz, float r, float half, int places, bool ai = true) {
    GlbPlainLayer l;
    l.name = "layout";
    l.materials = {{"wall", {1, 0, 0}, ""}, {"checkpoint", {0, 0, 1}, ""}, {"ai", {0, 1, 0}, ""}};
    auto at = [&](double a, float rr) { return std::array<float, 3>{cx + rr * float(std::cos(a)), y, cz + rr * float(std::sin(a))}; };
    for (int w = 0; w < 2; ++w) {
        GlbPlainMesh m;
        m.name = "wall " + std::to_string(w);
        const int n = 72;
        GlbPlainPrimitive p{0, {}, true};
        for (int k = 0; k < n; ++k) {
            const auto q = at(2 * kPi * k / n, w ? r + half + 4 : r - half - 4);
            m.positions.insert(m.positions.end(), q.begin(), q.end());
            p.indices.insert(p.indices.end(), {u32(k), u32((k + 1) % n)});
        }
        m.primitives = {p};
        l.meshes.push_back(std::move(m));
    }
    const double lap = 2 * kPi * r;
    for (int g = 0; g < places; ++g) {
        GlbPlainEmpty e;
        e.name = "grid " + std::to_string(g + 1);
        const double a = (8.0 + 8.0 * g) / r; // (behind the line: the lap runs to decreasing angles)
        const float lat = (g % 2) ? 3.0f : -3.0f;
        const auto q = at(a, r + lat);
        e.position = q;
        // (facing along the lap: the tangent toward decreasing angle, (sin a, -cos a))
        e.yaw = float(std::atan2(std::sin(a), -std::cos(a)));
        l.empties.push_back(e);
    }
    {
        GlbPlainMesh m;
        m.name = "checkpoints";
        GlbPlainPrimitive p{1, {}, true};
        const int n = int(std::lround(lap / 15));
        for (int k = 0; k < n; ++k) {
            const double a = -2 * kPi * k / n;
            const auto in = at(a, r - half - 4), out = at(a, r + half + 4);
            m.positions.insert(m.positions.end(), {in[0], in[1], in[2], out[0], out[1], out[2]});
            p.indices.insert(p.indices.end(), {u32(2 * k), u32(2 * k + 1)});
        }
        m.primitives = {p};
        l.meshes.push_back(std::move(m));
    }
    if (ai)
        for (int li : {0, 1, 2, 5}) {
            GlbPlainMesh m;
            m.name = "ai line " + std::to_string(li);
            GlbPlainAttribute rad{"_GT3R_AI_RADIUS", 1, {}};
            GlbPlainPrimitive p{2, {}, true};
            const int n = 8;
            for (int k = 0; k < n; ++k) {
                // (half a step past the start line: a point on the line itself would have its race distance at the
                // lap's end, out of the line's order)
                const auto q = at(-2 * kPi * (k + 0.5) / n, r);
                m.positions.insert(m.positions.end(), q.begin(), q.end());
                rad.values.push_back(r); // (turning left: a positive radius)
                if (k + 1 < n) p.indices.insert(p.indices.end(), {u32(k), u32(k + 1)});
            }
            m.attributes = {rad};
            m.primitives = {p};
            l.meshes.push_back(std::move(m));
        }
    return l;
}

// A road block of nothing (header only, a lap course), to make a ring on.
Bytes empty_gtrw() {
    Bytes d(0x80, 0);
    std::memcpy(d.data(), "GTRW", 4);
    put32(d, 0x20, 1);
    for (size_t o : {0x24, 0x2C, 0x34, 0x3C, 0x44, 0x54, 0x5C}) put32(d, o, 0x60);
    put32(d, 0x0C, 0x70);
    return d;
}

// An AI section with seven absent lines.
Bytes empty_ai() {
    AiSection s;
    return write_ai_section(s);
}

// The road block and AI lines a course .glb of the ring makes over `gtrw` and `ai`.
std::pair<Bytes, Bytes> ring_sections(ByteSpan gtrw, ByteSpan ai, const Bytes& glb) {
    const Bytes road = gtrw_from_glb(glb, gtrw);
    LayoutFromGlb l = layout_from_glb(glb, road, ai);
    return {l.gtrw, l.ai};
}

Bytes bytes_of(std::string_view s) { return Bytes(s.begin(), s.end()); }

// A course model of the ring as a 3D program makes one (no native data): the road layer's triangles in its colors
// (tarmac grey, grass green), a grass field around it, and a wall 1 m high along each wall loop, red and white.
scene::Model ring_scenery(const GlbPlainLayer& road, float cx, float y, float cz, float r, float half) {
    scene::Model m;
    m.name = "ring";
    auto rgba = [](float cr, float cg, float cb) { return u32(cr * 255) | u32(cg * 255) << 8 | u32(cb * 255) << 16 | 0xFFu << 24; };
    for (const GlbPlainMesh& g : road.meshes) {
        scene::Mesh mesh;
        mesh.name = g.name;
        for (const GlbPlainPrimitive& p : g.primitives) {
            const std::array<float, 3>& c = road.materials[p.material].color;
            const u32 base = u32(mesh.vertices.size());
            for (u32 i : p.indices) {
                scene::Vertex v;
                std::copy(g.positions.begin() + 3 * i, g.positions.begin() + 3 * i + 3, v.pos);
                v.color = rgba(c[0], c[1], c[2]);
                mesh.vertices.push_back(v);
            }
            scene::Primitive prim;
            prim.flags = scene::kDoubleSided; // (a 3D program's default material: no backface culling)
            prim.first_index = u32(mesh.indices.size());
            for (u32 k = 0; k < u32(p.indices.size()); ++k) mesh.indices.push_back(base + k);
            prim.index_count = u32(p.indices.size());
            mesh.primitives.push_back(prim);
        }
        m.meshes.push_back(std::move(mesh));
    }
    auto ring_band = [&](const std::string& name, float r0, float r1, float h0, float h1, int n, bool stripes, u32 color) {
        scene::Mesh mesh;
        mesh.name = name;
        for (int k = 0; k < n; ++k) {
            const double a0 = 2 * kPi * k / n, a1 = 2 * kPi * (k + 1) / n;
            const u32 c = stripes && (k & 1) ? rgba(0.9f, 0.9f, 0.9f) : color;
            const std::array<std::array<float, 3>, 4> q = {{{cx + r0 * float(std::cos(a0)), y + h0, cz + r0 * float(std::sin(a0))},
                                                            {cx + r1 * float(std::cos(a0)), y + h1, cz + r1 * float(std::sin(a0))},
                                                            {cx + r0 * float(std::cos(a1)), y + h0, cz + r0 * float(std::sin(a1))},
                                                            {cx + r1 * float(std::cos(a1)), y + h1, cz + r1 * float(std::sin(a1))}}};
            const u32 base = u32(mesh.vertices.size());
            for (const auto& p : q) {
                scene::Vertex v;
                std::copy(p.begin(), p.end(), v.pos);
                v.color = c;
                mesh.vertices.push_back(v);
            }
            for (u32 t : {0u, 1u, 2u, 2u, 1u, 3u}) mesh.indices.push_back(base + t);
        }
        mesh.primitives.push_back({});
        mesh.primitives.back().index_count = u32(mesh.indices.size());
        mesh.primitives.back().flags = scene::kDoubleSided;
        m.meshes.push_back(std::move(mesh));
    };
    const float in = r - half - 3, out = r + half + 3;
    ring_band("field inside", 0, in, -0.02f, -0.02f, 72, false, rgba(0.25f, 0.5f, 0.2f));
    ring_band("field outside", out, out + 300, -0.02f, -0.02f, 72, false, rgba(0.25f, 0.5f, 0.2f));
    ring_band("wall inside", r - half - 4, r - half - 4, 0, 1, 72, true, rgba(0.8f, 0.1f, 0.1f));
    ring_band("wall outside", r + half + 4, r + half + 4, 0, 1, 72, true, rgba(0.8f, 0.1f, 0.1f));
    m.compute_bounds();
    return m;
}

} // namespace

TEST(course_layout_ai_section) {
    AiSection s;
    s.present[0] = s.present[3] = true;
    s.lines[0].push_back({1, -4096, 8192, 0, 3, 0, 40960, 0, 0, -1024});
    const Bytes b = write_ai_section(s);
    CHECK(b.size() % 64 == 0 && rd32(b, 0) == 0x48 + 4 + 40 + 4 && rd32(b, 4) == 8);
    const AiSection t = ai_section(b);
    CHECK(t.present[0] && t.present[3] && !t.present[1] && t.lines[0].size() == 1 && t.lines[0][0] == s.lines[0][0]);
    CHECK(write_ai_section(t) == b);
    const AiLines parsed = AiLines::parse(b);
    CHECK(parsed.lines[0].points.size() == 1 && parsed.lines[0].points[0].segment == 3 && parsed.lines[3].points.empty());
    // Headings: 4096 a turn, atan2(dx, dz) in GT3's frame.
    CHECK(ai_heading(0, 1) == 0 && ai_heading(1, 0) == 1024 && ai_heading(-1, 0) == -1024 && ai_heading(0, -1) == -2048);
    CHECK((wall_tags({0, 1, 0}) == std::vector<u32>{3, 0x10000, 0xFFFD}));
    const Checkpoint c = checkpoint_record(0, 0, 10, 0, 5);
    CHECK(c.dir_x == 0 && c.dir_z == 1 && c.unknown == 0 && c.distance == 5);
}

TEST(course_layout_ring) {
    // A ring of our own made from nothing, through the road and layout layers of a .glb.
    const float R = 60, H = 6;
    const Bytes glb = glb_of({ring_road(0, 2, 0, R, H, 16), ring_layout(0, 2, 0, R, H, 6)});
    const auto [gtrw, ai] = ring_sections(empty_gtrw(), empty_ai(), glb);
    const Road road = Road::parse(gtrw);
    CHECK(road.segments.size() == 16 && road.grid.size() == 6 && road.walls.size() == 2 && road.wall_points.size() == 144);
    CHECK(!road.grid_index.empty() && !road.wall_grid.empty() && road.wall_grid.refs.size() == 144);
    const size_t ncp = road.checkpoints.size();
    CHECK(ncp == 25);
    CHECK(std::fabs(road.length - float(2 * kPi * R)) < 2.0f && road.checkpoints[0].distance == 0);
    for (size_t k = 1; k < ncp; ++k) CHECK(road.checkpoints[k].distance > road.checkpoints[k - 1].distance);
    // Every segment's checkpoint list holds the stretches over it.
    for (const RoadSegment& s : road.segments) CHECK(s.checkpoint_ids.size() >= 2 && s.neighbours.size() == 2);
    // The race progress runs along the lap (left turn: decreasing angle) from 0 at the line.
    const CourseQuery q(road);
    float last = -1;
    size_t rising = 0;
    for (int k = 1; k < 36; ++k) {
        const double a = -2 * kPi * k / 36;
        const float d = progress(q, R * float(std::cos(a)), R * float(std::sin(a)));
        rising += d > last;
        last = d;
    }
    CHECK(rising == 35 && last > road.length * 0.9f);
    // Grid places on the road behind the line, facing along the lap; the walls with the road on their left.
    for (const GridSlot& g : road.grid) {
        CHECK(road.height_at(g.pos.x, g.pos.z).has_value());
        const float ahead = progress(q, g.pos.x + 4 * std::sin(g.yaw), g.pos.z + 4 * std::cos(g.yaw));
        CHECK(std::fabs(std::remainder(ahead - progress(q, g.pos.x, g.pos.z), road.length) - 4) < 0.5f);
    }
    for (const auto& w : road.walls) {
        const Vec3 &a = w[0], &b = w[1];
        const float dx = b.x - a.x, dz = b.z - a.z, l = std::hypot(dx, dz);
        CHECK(road.height_at((a.x + b.x) / 2 + 3 * dz / l, (a.z + b.z) / 2 - 3 * dx / l).has_value());
    }
    // The AI lines: eight arcs of the ring's radius, each point on segment under it, headings along the lap.
    const AiLines lines = AiLines::parse(ai);
    for (int li : {0, 1, 2, 5}) {
        const AiLine& l = lines.lines[size_t(li)];
        CHECK(l.points.size() == 8);
        for (const AiPoint& p : l.points) CHECK((p.flags & 1) && std::fabs(p.radius() - R) < 0.01f && p.segment < 16);
        const std::vector<Vec3> arc = l.sample_arcs(2.0f, true);
        size_t on = 0;
        for (const Vec3& v : arc) on += std::fabs(std::hypot(v.x, v.z) - R) < 0.05f;
        CHECK(arc.size() > 150 && on == arc.size()); // (the ring, 2 pi R = 377 m, a point every 2 m)
    }
    CHECK(lines.lines[3].points.empty() && rd32(ai, 0x0C + 12) == 0);

    // Exported and read back untouched: the same bytes.
    const Bytes again = glb_of({road_glb_layer(gtrw_road_mesh(gtrw), gt3_road_surfaces()), layout_glb_layer(gtrw, ai)});
    LayoutFromGlb same = layout_from_glb(again, gtrw, ai);
    CHECK(same.gtrw == gtrw && same.ai == ai && !same.walls && !same.grid && !same.checkpoints);
    CHECK(gtrw_from_glb(again, gtrw) == gtrw);

    // Edits: a wall point moved 1 m outward, grid place 1 moved, a checkpoint taken away.
    GlbPlainLayer l = layout_glb_layer(gtrw, ai);
    GlbPlainMesh* w1 = mesh(l, "wall 1");
    CHECK(w1 != nullptr);
    w1->positions[0] += 1.0f;
    l.empties[0].position[1] += 0.5f;
    GlbPlainMesh* cp = mesh(l, "checkpoints");
    cp->primitives[0].indices.erase(cp->primitives[0].indices.begin() + 2 * 5, cp->primitives[0].indices.begin() + 2 * 6);
    const LayoutFromGlb e = layout_from_glb(glb_of({l}), gtrw, ai);
    CHECK(e.walls && e.grid && e.checkpoints && e.ai == ai);
    const Road er = Road::parse(e.gtrw);
    CHECK(er.wall_points.size() == road.wall_points.size() && er.checkpoints.size() == ncp - 1 && er.grid.size() == 6);
    size_t wall_diff = 0;
    for (size_t i = 0; i < road.wall_points.size(); ++i)
        wall_diff += std::memcmp(&road.wall_points[i], &er.wall_points[i], sizeof(WallPoint)) != 0;
    CHECK(wall_diff == 1);
    CHECK(er.grid[0].pos.y == road.grid[0].pos.y + 0.5f && std::memcmp(&er.grid[1], &road.grid[1], sizeof(GridSlot)) == 0);
    // (checkpoints before the one taken keep their records; the ring is as long)
    for (size_t k = 0; k < 5; ++k) CHECK(std::memcmp(&er.checkpoints[k], &road.checkpoints[k], sizeof(Checkpoint)) == 0);
    CHECK(std::fabs(er.length - road.length) < 0.5f);
    // The moved wall point is where the collision step finds it.
    const sim::CourseCollision c0(road), c1(er);
    const Vec3 moved = er.wall_points[size_t(std::find_if(er.wall_points.begin(), er.wall_points.end(), [&](const WallPoint& p) {
                                                  return std::memcmp(&p, &road.wall_points[size_t(&p - er.wall_points.data())], sizeof p) != 0;
                                              }) - er.wall_points.begin())]
                           .pos;
    const auto near1 = wall_candidates(c1, moved.x, moved.z, -1);
    CHECK(near1.count({bits(moved.x), bits(moved.y), bits(moved.z)}) == 1);
    CHECK(wall_candidates(c0, moved.x, moved.z, -1).count({bits(moved.x), bits(moved.y), bits(moved.z)}) == 0);

    // Refusals: a wall that branches.
    GlbPlainLayer bad = layout_glb_layer(gtrw, ai);
    mesh(bad, "wall 0")->primitives[0].indices.insert(mesh(bad, "wall 0")->primitives[0].indices.end(), {0, 10});
    bool refused = false;
    try {
        layout_from_glb(glb_of({bad}), gtrw, ai);
    } catch (const FormatError& err) {
        refused = std::string(err.what()).find("wall 0") != std::string::npos;
    }
    CHECK(refused);
    // The checkpoints deleted: a race has no lap to measure.
    GlbPlainLayer none = layout_glb_layer(gtrw, ai);
    std::erase_if(none.meshes, [](const GlbPlainMesh& m) { return m.name == "checkpoints"; });
    refused = false;
    try {
        layout_from_glb(glb_of({none}), gtrw, ai);
    } catch (const FormatError& err) {
        refused = std::string(err.what()).find("checkpoint") != std::string::npos;
    }
    CHECK(refused);
}

TEST(course_layout_disc_round_trip) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto start = std::chrono::steady_clock::now();
    size_t files = 0, same_road = 0, same_ai = 0, ai_rewritten = 0;
    // (made again from the objects alone)
    size_t f_road = 0, f_walls = 0, f_grid_b = 0, w_points = 0, w_seg = 0, g_places = 0, g_exact = 0, cps = 0, cp_dir = 0,
           cp_off = 0, ai_points = 0, ai_seg = 0, ai_head = 0, ai_head2 = 0, ai_rad = 0, ai_lines_same = 0, ai_lines = 0, probes = 0,
           probe_walls = 0, prog_probes = 0, prog_close = 0, prog_exact = 0;
    double grid_err = 0, dist_err = 0, len_err = 0, prog_err = 0;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        if (!CourseFile::looks_like_course(data)) continue;
        const CourseFile file = CourseFile::parse(data);
        const ByteSpan gtrw = file.section(data, kSlotRoad), ai = file.section(data, kSlotAiLines);
        if (!has_magic(gtrw, "GTRW")) continue;
        ++files;
        if (!ai.empty() && write_ai_section(ai_section(ai)) == Bytes(ai.begin(), ai.end())) ++ai_rewritten;
        const GlbPlainLayer layer = layout_glb_layer(gtrw, ai);
        const Bytes glb = glb_of({layer});
        const LayoutFromGlb back = layout_from_glb(glb, gtrw, ai);
        same_road += back.gtrw == Bytes(gtrw.begin(), gtrw.end());
        same_ai += back.ai == Bytes(ai.begin(), ai.end());
        if (back.gtrw != Bytes(gtrw.begin(), gtrw.end()) || back.ai != Bytes(ai.begin(), ai.end()))
            std::printf("  %s: read back unchanged, differs (road %d ai %d)\n", e.path.c_str(), back.gtrw != Bytes(gtrw.begin(), gtrw.end()),
                        back.ai != Bytes(ai.begin(), ai.end()));

        // Every object made again by the rules.
        const LayoutFromGlb made = layout_from_glb(glb, gtrw, ai, {true});
        f_road += made.gtrw == Bytes(gtrw.begin(), gtrw.end());
        const Road a = Road::parse(gtrw), b = Road::parse(made.gtrw);
        bool walls_same = a.wall_points.size() == b.wall_points.size();
        for (size_t i = 0; walls_same && i < a.wall_points.size(); ++i)
            walls_same = std::memcmp(&a.wall_points[i], &b.wall_points[i], sizeof(WallPoint)) == 0;
        f_walls += walls_same;
        {
            std::map<u16, u16> sa, sb;
            for (const RoadGridRef& r : a.wall_grid.refs) sa[r.triangle] = r.segment;
            for (const RoadGridRef& r : b.wall_grid.refs) sb[r.triangle] = r.segment;
            for (auto& [k, v] : sa) ++w_points, w_seg += walls_same && sb.count(k) && sb[k] == v;
            f_grid_b += walls_same && a.wall_grid.refs.size() == b.wall_grid.refs.size() &&
                        std::equal(a.wall_grid.refs.begin(), a.wall_grid.refs.end(), b.wall_grid.refs.begin(),
                                   [](const RoadGridRef& x, const RoadGridRef& y) { return x.segment == y.segment && x.triangle == y.triangle; });
        }
        for (size_t i = 0; i < a.grid.size() && i < b.grid.size(); ++i) {
            ++g_places;
            g_exact += std::memcmp(&a.grid[i], &b.grid[i], sizeof(GridSlot)) == 0;
            grid_err = std::max(grid_err, std::fabs(std::remainder(double(a.grid[i].yaw) - b.grid[i].yaw, 2 * kPi)));
        }
        // Checkpoints: the made ring may start elsewhere; matched by their ends.
        std::map<std::array<u32, 4>, const Checkpoint*> by_ends;
        for (const Checkpoint& c : a.checkpoints) by_ends[{bits(c.x0), bits(c.z0), bits(c.x1), bits(c.z1)}] = &c;
        for (const Checkpoint& c : b.checkpoints) {
            auto it = by_ends.find({bits(c.x0), bits(c.z0), bits(c.x1), bits(c.z1)});
            ++cps;
            if (it == by_ends.end()) continue;
            const Checkpoint& o = *it->second;
            cp_dir += bits(o.dir_x) == bits(c.dir_x) && bits(o.dir_z) == bits(c.dir_z);
            cp_off += std::fabs(o.unknown - c.unknown) <= 1e-3f * std::max(1.0f, std::fabs(o.unknown));
            dist_err = std::max(dist_err, std::fabs(std::remainder(double(o.distance) - c.distance, double(a.length))));
        }
        len_err = std::max(len_err, std::fabs(double(a.length) - b.length));
        // Queries: the walls the collision step looks at, and the race progress, at every wall point and every 7th
        // triangle centre.
        {
            const sim::CourseCollision ca(a), cb(b);
            const CourseQuery qa(a), qb(b);
            auto probe = [&](float x, float z, int hint) {
                ++probes;
                probe_walls += wall_candidates(ca, x, z, hint) == wall_candidates(cb, x, z, hint);
            };
            for (const WallPoint& w : a.wall_points) probe(w.pos.x, w.pos.z, ca.road_segment(F(w.pos.x), F(w.pos.z), -1));
            size_t n = 0;
            for (size_t s = 0; s < a.segments.size(); ++s)
                for (const RoadTriangle& t : a.segments[s].triangles) {
                    if (n++ % 7) continue;
                    const RoadSegment& g = a.segments[s];
                    const float x = (g.vertices[t.a].x + g.vertices[t.b].x + g.vertices[t.c].x) / 3;
                    const float z = (g.vertices[t.a].z + g.vertices[t.b].z + g.vertices[t.c].z) / 3;
                    probe(x, z, int(s));
                    const float pa = progress(qa, x, z), pb = progress(qb, x, z);
                    ++prog_probes;
                    prog_exact += bits(pa) == bits(pb);
                    const double d = a.length > 0 ? std::fabs(std::remainder(double(pa) - pb, double(a.length))) : std::fabs(pa - pb);
                    prog_close += d < 1.0;
                    prog_err += d;
                }
        }
        // AI lines.
        if (!ai.empty()) {
            const AiSection sa = ai_section(ai), sb = ai_section(made.ai);
            for (size_t li = 0; li < 7; ++li) {
                const auto &la = sa.lines[li], &lb = sb.lines[li];
                if (la.empty()) continue;
                ++ai_lines;
                ai_lines_same += la == lb;
                for (size_t k = 0; k < la.size() && k < lb.size(); ++k) {
                    ++ai_points;
                    ai_seg += la[k][4] == lb[k][4];
                    const int dh = ((int(s16(u16(la[k][9]))) - int(s16(u16(lb[k][9])))) % 4096 + 4096 + 2048) % 4096 - 2048;
                    ai_head += la[k][9] == lb[k][9], ai_head2 += std::abs(dh) <= 2;
                    ai_rad += la[k][6] == lb[k][6] && la[k][0] == lb[k][0];
                }
            }
        }
    }
    auto pct = [](size_t a, size_t b) { return b ? 100.0 * double(a) / double(b) : 0.0; };
    std::printf("  %zu files: read back unchanged identical: road %zu, AI %zu (AI sections rewritten identical: %zu)\n", files, same_road,
                same_ai, ai_rewritten);
    std::printf("  made by the rules: road block identical %zu; walls identical %zu, wall grid identical %zu, wall point segments "
                "%zu/%zu (%.1f%%); grid places %zu/%zu bitwise (yaw within %.2g rad)\n",
                f_road, f_walls, f_grid_b, w_seg, w_points, pct(w_seg, w_points), g_exact, g_places, grid_err);
    std::printf("  checkpoints %zu: direction bitwise %.1f%%, plane offset (1e-3) %.1f%%, distance within %.3f m, length within %.3f m\n",
                cps, pct(cp_dir, cps), pct(cp_off, cps), dist_err, len_err);
    std::printf("  queries: walls looked at the same %zu/%zu (%.2f%%); progress bitwise %.1f%%, within 1 m %.2f%% (mean %.3f m) of %zu\n",
                probe_walls, probes, pct(probe_walls, probes), pct(prog_exact, prog_probes), pct(prog_close, prog_probes),
                prog_probes ? prog_err / double(prog_probes) : 0.0, prog_probes);
    std::printf("  AI: lines identical %zu/%zu; points %zu: segment %.1f%%, heading %.1f%% (within 2: %.1f%%), arc %.1f%%; %.1f s\n",
                ai_lines_same, ai_lines, ai_points, pct(ai_seg, ai_points), pct(ai_head, ai_points), pct(ai_head2, ai_points),
                pct(ai_rad, ai_points), std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    CHECK(files >= 80);
    CHECK(same_road == files && same_ai == files && ai_rewritten == files);
}


namespace {

// A disc course's file by name ("trialmt"), from the US folder (or the first region's).
Bytes disc_course(Disc* disc, const std::string& name) {
    for (const Volume::Entry& e : disc->volume().entries())
        if (e.path.rfind("courses/", 0) == 0 && e.path.size() > name.size() + 1 &&
            e.path.compare(e.path.size() - name.size() - 1, name.size() + 1, "/" + name) == 0)
            return disc->volume().read(e);
    return {};
}

data::CarDatabase* database() {
    static data::CarDatabase db;
    static bool tried = false, ok = false;
    if (!tried) {
        tried = true;
        if (Disc* d = test::test_disc()) ok = db.load(d->volume());
    }
    return ok ? &db : nullptr;
}
std::shared_ptr<const sim::exact::ProgramData> program() {
    static std::shared_ptr<const sim::exact::ProgramData> d;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (Disc* disc = test::test_disc())
            if (std::optional<Bytes> core = disc->volume().read_program())
                d = std::make_shared<const sim::exact::ProgramData>(sim::exact::ProgramData::load(CoreImage::decode(*core)));
    }
    return d;
}

} // namespace

TEST(course_layout_disc_edits) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Bytes data = disc_course(disc, "trialmt");
    CHECK(!data.empty());
    if (data.empty()) return;
    const CourseFile file = CourseFile::parse(data);
    const ByteSpan gtrw = file.section(data, kSlotRoad), ai = file.section(data, kSlotAiLines);
    const Road road = Road::parse(gtrw);
    GlbPlainLayer l = layout_glb_layer(gtrw, ai);

    // A wall point moved 1 m along x; grid place 1 moved 2 m ahead; AI line 0's fourth point moved 1 m along z.
    GlbPlainMesh* w0 = mesh(l, "wall 0");
    CHECK(w0 != nullptr && w0->positions.size() > 30);
    const size_t wi = 10;
    w0->positions[3 * wi] += 1.0f;
    const GridSlot g0 = road.grid[0];
    l.empties[0].position[0] += 2 * std::sin(g0.yaw), l.empties[0].position[2] += 2 * std::cos(g0.yaw);
    GlbPlainMesh* a0 = mesh(l, "ai line 0");
    CHECK(a0 != nullptr);
    a0->positions[3 * 3 + 2] += 1.0f;
    const LayoutFromGlb e = layout_from_glb(glb_of({l}), gtrw, ai);
    CHECK(e.walls && e.grid && !e.checkpoints && e.ai_lines[0] && !e.ai_lines[1]);
    const Road r = Road::parse(e.gtrw);

    // The wall point: only it moved; the collision step finds it there and no longer where it was.
    size_t diff = 0;
    for (size_t i = 0; i < road.wall_points.size(); ++i) diff += std::memcmp(&road.wall_points[i], &r.wall_points[i], sizeof(WallPoint)) != 0;
    CHECK(diff == 1 && r.wall_points[wi].pos.x == road.wall_points[wi].pos.x + 1.0f);
    const Vec3 was = road.wall_points[wi].pos, now = r.wall_points[wi].pos;
    const sim::CourseCollision c0(road), c1(r);
    const int hint = c0.road_segment(F(was.x), F(was.z), -1);
    CHECK(wall_candidates(c1, now.x, now.z, hint).count({bits(now.x), bits(now.y), bits(now.z)}) == 1);
    CHECK(wall_candidates(c1, was.x, was.z, hint).count({bits(was.x), bits(was.y), bits(was.z)}) == 0);
    // (everything else the collision step reads is the same: walls elsewhere, the triangles, the segments)
    size_t probes = 0, same = 0;
    for (const WallPoint& w : road.wall_points) {
        if (std::hypot(w.pos.x - was.x, w.pos.z - was.z) < 30) continue;
        ++probes;
        same += wall_candidates(c0, w.pos.x, w.pos.z, -1) == wall_candidates(c1, w.pos.x, w.pos.z, -1);
    }
    CHECK(same == probes);

    // Grid place 1: the race start reads it there (2 m ahead), the others as they were.
    const CourseQuery q0(road), q1(r);
    const auto s1 = q1.slot(0, 0), s0 = q0.slot(0, 0);
    CHECK(std::fabs(s1.x.host() - (s0.x.host() + 2 * std::sin(g0.yaw))) < 1e-3f && std::fabs(s1.z.host() - (s0.z.host() + 2 * std::cos(g0.yaw))) < 1e-3f);
    CHECK(s1.yaw.host() == s0.yaw.host());
    CHECK(q1.grid().size() == q0.grid().size());
    for (int i = 1; i < int(std::min<size_t>(q0.grid().size(), 8)); ++i) {
        const auto a = q0.slot(i, 0), b = q1.slot(i, 0);
        CHECK(bits(b.x.host()) == bits(a.x.host()) && bits(b.y.host()) == bits(a.y.host()) && bits(b.z.host()) == bits(a.z.host()) &&
              bits(b.yaw.host()) == bits(a.yaw.host()));
    }
    // (2 m further along the lap)
    const float d0 = progress(q0, s0.x.host(), s0.z.host()), d1 = progress(q1, s1.x.host(), s1.z.host());
    CHECK(std::fabs(std::remainder(d1 - d0, r.length) - 2) < 0.3f);

    // AI line 0: the moved point and the heading of the point after it made again; every other word as it was.
    const AiSection sa = ai_section(ai), sb = ai_section(e.ai);
    CHECK(sa.lines[0].size() == sb.lines[0].size());
    size_t words = 0;
    for (size_t k = 0; k < sa.lines[0].size(); ++k)
        for (size_t w = 0; w < 10; ++w)
            if (sa.lines[0][k][w] != sb.lines[0][k][w]) {
                ++words;
                CHECK((k == 3 && (w == 2 || w == 4 || w == 9 || w == 6)) || (k == 4 && w == 9) || (k == 2 && w == 6));
            }
    CHECK(words >= 1 && sb.lines[0][3][2] == sa.lines[0][3][2] + 4096);
    for (size_t li = 1; li < 7; ++li) CHECK(sa.lines[li] == sb.lines[li]);

    // A checkpoint taken away: the ring one shorter, the race progress along the lap as before within the rule's reach.
    GlbPlainLayer l2 = layout_glb_layer(gtrw, ai);
    GlbPlainMesh* cp = mesh(l2, "checkpoints");
    cp->primitives[0].indices.erase(cp->primitives[0].indices.begin() + 2 * 40, cp->primitives[0].indices.begin() + 2 * 41);
    const LayoutFromGlb c = layout_from_glb(glb_of({l2}), gtrw, ai);
    const Road rc = Road::parse(c.gtrw);
    CHECK(c.checkpoints && rc.checkpoints.size() == road.checkpoints.size() - 1);
    const CourseQuery qc(rc);
    size_t n = 0, close = 0;
    for (size_t k = 0; k + 1 < road.checkpoints.size(); k += 3) {
        const Checkpoint& p = road.checkpoints[k];
        const float x = (p.x0 + p.x1) / 2 + p.dir_x * -2, z = (p.z0 + p.z1) / 2 + p.dir_z * -2;
        ++n;
        close += std::fabs(std::remainder(progress(qc, x, z) - progress(q0, x, z), road.length)) < 12.0f;
    }
    std::printf("  a checkpoint taken away: progress within 12 m at %zu of %zu points; lap %.2f m -> %.2f m\n", close, n, road.length, rc.length);
    CHECK(close * 100 >= n * 95);
}

TEST(course_layout_disc_new_course) {
    // A course of our own as a mod makes it: a ring road (walls, grid, checkpoints, AI lines) with a scenery model of its
    // own, in a .glb that a recipe names as its road and scenery on Trial Mountain's other data. Built as the game builds
    // it (the Vfs serving the mod's recipe), it loads, draws the ring where the cars drive it, and every car's laps are
    // counted from the start line as the race's lap counter shows them.
    Disc* disc = test::test_disc();
    if (!disc || !database() || !program()) SKIP("needs GT3R_DISC (US)");
    const Bytes base = disc_course(disc, "trialmt");
    const CourseFile file = CourseFile::parse(base);
    const Road trial = Road::parse(file.section(base, kSlotRoad));
    const Vec3 at = trial.grid[0].pos;
    const float R = 80, H = 7;
    std::vector<GlbBlob> blobs;
    const std::array<Bytes, kSlotCount> sections = sections_of(base);
    std::vector<std::string> names;
    for (size_t s = 0; s < kSlotCount; ++s)
        if (!sections[s].empty()) names.push_back("slot " + std::to_string(s));
    for (size_t s = 0, k = 0; s < kSlotCount; ++s)
        if (!sections[s].empty()) blobs.push_back({names[k++], sections[s]});
    const GlbPlainLayer road = ring_road(at.x, at.y, at.z, R, H, 24);
    // (its objects stand 300 m along x from their own points, as one moved in a 3D program, and its root is one made
    // there: none of the exported properties, the name alone)
    scene::Model scenery = ring_scenery(road, at.x, at.y, at.z, R, H);
    for (scene::Mesh& m : scenery.meshes) {
        for (scene::Vertex& v : m.vertices) v.pos[0] -= 300;
        m.transform[12] += 300;
    }
    Bytes glb = export_glb_layers({GlbLayer{&scenery, "scenery"}}, {}, blobs, {road, ring_layout(at.x, at.y, at.z, R, H, 6)});

    {
        const std::string_view key = "\"gt3r\":{\"layer\":\"scenery\"", other = "\"made\":{\"layer\":\"scenery\"";
        const auto it = std::search(glb.begin(), glb.end(), key.begin(), key.end());
        CHECK(it != glb.end());
        if (it != glb.end()) std::copy(other.begin(), other.end(), it);
    }

    // A model of its own is made on a course's scenery draw settings: refused without one; on any course's otherwise
    // (Route 5's has no untextured draw).
    auto made_on = [&](ByteSpan like) {
        try {
            return !course_sections_from_glb(glb, {kSlotScenery}, nullptr, like)[kSlotScenery].empty();
        } catch (const FormatError&) {
            return false;
        }
    };
    CHECK(!made_on({}));
    {
        const Bytes r5 = disc_course(disc, "r_route5");
        CHECK(made_on(CourseFile::parse(r5).section(r5, kSlotScenery)));
    }

    // The mod: courses/ring.ini and ring.glb, served by the Vfs as the game serves it.
    const std::filesystem::path mods = test::temp_dir("course_layout_disc_new_course") / "mods", mod = mods / "ring";
    std::filesystem::create_directories(mod / "courses");
    CHECK(write_host_file((mod / "ring.glb").generic_string(), glb));
    CHECK(write_host_file((mod / "courses/ring.ini").generic_string(),
                          bytes_of("[course]\nname = Ring\nbase = trialmt\n[parts]\nroad = ring.glb\nscenery = ring.glb\n")));
    auto vfs = std::make_shared<Vfs>(&disc->volume());
    vfs->scan_mods(mods.generic_string(), nullptr);
    const std::optional<Bytes> served = vfs->read(course_file_path(*vfs, "ring"));
    CHECK(served.has_value());
    if (!served) return;
    const Bytes& course = *served;
    const CourseFile made = CourseFile::parse(course);
    const Road ring = Road::parse(made.section(course, kSlotRoad));
    CHECK(ring.segments.size() == 24 && ring.grid.size() == 6 && ring.walls.size() == 2);
    CHECK(std::fabs(ring.length - float(2 * kPi * R)) < 2);
    // The rest of the course file as Trial Mountain's, the scenery's node lists left out (it is drawn whole).
    for (size_t s = 0; s < kSlotCount; ++s) {
        const std::vector<int> road_slots = course_part_role("road")->slots, scenery_slots = course_part_role("scenery")->slots;
        if (std::find(road_slots.begin(), road_slots.end(), int(s)) != road_slots.end()) continue;
        if (s == kSlotScenery) continue;
        const bool listed = std::find(scenery_slots.begin(), scenery_slots.end(), int(s)) != scenery_slots.end();
        const ByteSpan now = made.section(course, s), was = file.section(base, s);
        CHECK(listed ? now.empty() : std::equal(now.begin(), now.end(), was.begin(), was.end()));
    }
    // The markers (sector splits) at the same share of the ring's lap as of Trial Mountain's.
    CHECK(ring.markers.size() == trial.markers.size());
    for (size_t i = 0; i < ring.markers.size() && i < trial.markers.size(); ++i)
        CHECK(std::fabs(ring.markers[i].distance / ring.length - trial.markers[i].distance / trial.length) < 1e-5f);
    // The scenery: the road layer's triangles where the road is, every node drawn without lists.
    {
        CourseModelOptions mo;
        mo.backdrop = mo.sky = mo.course_line = false;
        const scene::Model drawn = build_course_model(course, mo, "ring");
        size_t tris = 0, road_tris = 0;
        for (const scene::Mesh& m : drawn.meshes) tris += m.indices.size() / 3;
        for (const GlbPlainMesh& m : road.meshes)
            for (const GlbPlainPrimitive& p : m.primitives) road_tris += p.indices.size() / 3;
        std::printf("  the ring's scenery: %zu meshes, %zu triangles (road %zu)\n", drawn.meshes.size(), tris, road_tris);
        CHECK(tris >= road_tris + 3 * 72 * 2); // (the inner field's triangles at its centre are a fan: one each)
        // A point on the road at each segment: the road's height there and a scenery triangle at that height under it.
        const CourseQuery q(ring);
        int lined = 0;
        for (int s = 0; s < 24; ++s) {
            const double a = -2 * kPi * (s + 0.5) / 24;
            const float x = at.x + R * float(std::cos(a)), z = at.z + R * float(std::sin(a));
            Ground g{};
            g.x = F(x), g.z = F(z), g.h = F(1e6f), g.seg = -1;
            q.ground(g);
            bool found = false;
            for (const scene::Mesh& m : drawn.meshes)
                for (size_t t = 0; t + 2 < m.indices.size() && !found; t += 3) {
                    const float* p[3] = {m.vertices[m.indices[t]].pos, m.vertices[m.indices[t + 1]].pos, m.vertices[m.indices[t + 2]].pos};
                    const float d = (p[1][0] - p[0][0]) * (p[2][2] - p[0][2]) - (p[2][0] - p[0][0]) * (p[1][2] - p[0][2]);
                    if (std::fabs(d) < 1e-9f) continue;
                    const float u = ((x - p[0][0]) * (p[2][2] - p[0][2]) - (p[2][0] - p[0][0]) * (z - p[0][2])) / d;
                    const float v = ((p[1][0] - p[0][0]) * (z - p[0][2]) - (x - p[0][0]) * (p[1][2] - p[0][2])) / d;
                    if (u < -1e-4f || v < -1e-4f || u + v > 1 + 1e-4f) continue;
                    const float h = p[0][1] + u * (p[1][1] - p[0][1]) + v * (p[2][1] - p[0][1]);
                    found = !g.miss && std::fabs(h - g.height.host()) < 1e-3f;
                }
            lined += found;
        }
        CHECK(lined == 24);
    }

    // The race as the app sets it up: the course file as served, its label, the event's laps (3), the race's AI
    // driving the player's car.
    auto track = race::make_track(*vfs, course, "ring");
    CHECK(track != nullptr);
    if (!track) return;
    const data::Event* ev = database()->event("Gsunday_e_0001");
    CHECK(ev != nullptr);
    if (!ev) return;
    race::FieldConfig cfg;
    cfg.event = "Gsunday_e_0001";
    for (int k = 0; k < 5; ++k) cfg.opponents.push_back(ev->entries[size_t(k) % ev->entries.size()]);
    cfg.max_opponents = 5;
    race::ExactFieldOptions o;
    o.data = program();
    o.course_file = std::make_shared<const Bytes>(course);
    o.course = "ring";
    o.laps = 30;
    o.player.car = {"r34_gtr_v_99"};
    o.config = 3; // (the race's AI drives the player's car too)
    cfg.exact = o;
    std::string err;
    auto field = race::RaceField::create(*track, *database(), cfg, &err);
    if (!field) std::printf("  %s\n", err.c_str());
    CHECK(field != nullptr);
    if (!field) return;
    track->set_lap_source(race::exact_lap_source(*field));
    // On the grid, behind the start line: no car has started a lap.
    CHECK(!track->lap_started() && track->laps_completed() == 0);
    for (int i = 0; i < 5; ++i) CHECK(field->opponent_lap_count(i) == 0);
    // Two minutes of racing: the HUD's counter (the track's lap source) goes up a lap at each line crossing after the
    // first, and each lap takes as long as a lap of the ring does.
    int laps[5] = {}, shown = 0;
    for (int f = 0; f < 120 * 60; ++f) {
        field->player().step(sim::ControlInputs{}, 1.0 / 60.0);
        for (int i = 0; i < 5; ++i) laps[i] = std::max(laps[i], field->opponent_lap_count(i));
        shown = std::max(shown, race::lap_counter(track->lap_started(), track->laps_completed()));
    }
    const double best = track->best_lap_time(), last = track->last_lap_time();
    std::printf("  ring of %.0f m: lap counters after two minutes: CPU cars %d %d %d %d %d, the player's car (driven by the AI) %d; "
                "its laps: best %.3f s, last %.3f s\n",
                double(ring.length), laps[0], laps[1], laps[2], laps[3], laps[4], shown, best, last);
    for (int i = 0; i < 5; ++i) CHECK(laps[i] >= 3);
    CHECK(shown >= 3);
    // (a lap of 502 m at the ring's speeds: over 15 s; none counted for the few metres from the grid to the line)
    CHECK(best > 15 && last > 15);
}
