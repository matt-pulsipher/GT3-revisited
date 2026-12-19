// A course's road block made again around a road of another shape (formats/course/road_build.h): every course on the
// disc rebuilt from its own road through its .glb is its own block byte for byte, and with every segment taken as
// reshaped it queries the same; a stretch of road raised by a metre and a triangle added past the road's edge are where
// the queries find them; a small road of our own.

#include "test_framework.h"

#include "formats/course/course_file.h"
#include "formats/course/road.h"
#include "formats/course/road_build.h"
#include "formats/course/road_glb.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "sim/course_collision.h"
#include "sim/exact/course_query.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

using namespace gt3r;
using namespace gt3r::course;
using gt3r::sim::exact::CourseQuery;
using gt3r::sim::exact::F;
using gt3r::sim::exact::Ground;

namespace {

void put16(Bytes& d, size_t o, u16 v) { d[o] = u8(v), d[o + 1] = u8(v >> 8); }
void put32(Bytes& d, size_t o, u32 v) {
    for (int k = 0; k < 4; ++k) d[o + size_t(k)] = u8(v >> (8 * k));
}
void putf(Bytes& d, size_t o, float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    put32(d, o, v);
}

Bytes road_glb(const GlbPlainLayer& layer) { return export_glb_layers({}, {}, {}, {layer}); }

// What the ground query finds at (x, z) with a segment hint (-1: every segment).
struct Hit {
    bool miss = true;
    float height = 0;
    s32 seg = -1;
    u8 material = 0, flags = 0;
    float a = 0, b = 0;
};
Hit ground(const CourseQuery& q, float x, float z, s32 hint) {
    Ground g{};
    g.x = F(x), g.z = F(z), g.h = F(0.0f), g.seg = hint;
    q.ground(g);
    Hit h;
    h.miss = g.miss != 0;
    if (!h.miss) h.height = g.height.host(), h.seg = g.seg, h.material = g.material, h.flags = g.flags, h.a = g.attr_a.host(), h.b = g.attr_b.host();
    return h;
}
bool same(const Hit& a, const Hit& b, float dy = 0) {
    if (a.miss || b.miss) return a.miss == b.miss;
    return std::fabs(a.height + dy - b.height) <= 0.001f && a.seg == b.seg && a.material == b.material && a.flags == b.flags;
}

// Points on the road: each triangle's centre, and a point near each corner of every `corners`-th triangle.
std::vector<std::array<float, 2>> samples(const Road& road, size_t corners = 1) {
    std::vector<std::array<float, 2>> out;
    size_t n = 0;
    for (const RoadSegment& s : road.segments)
        for (const RoadTriangle& t : s.triangles) {
            const Vec3 &a = s.vertices[t.a], &b = s.vertices[t.b], &c = s.vertices[t.c];
            const float cx = (a.x + b.x + c.x) / 3, cz = (a.z + b.z + c.z) / 3;
            out.push_back({cx, cz});
            if (n++ % corners == 0)
                for (const Vec3* v : {&a, &b, &c}) out.push_back({v->x + (cx - v->x) * 0.1f, v->z + (cz - v->z) * 0.1f});
        }
    for (const GridSlot& g : road.grid) out.push_back({g.pos.x, g.pos.z});
    return out;
}

// Two segments of a strip along +x (4 m wide, 10 m pieces), two checkpoints across it, every lookup grid absent.
Bytes small_gtrw() {
    const u32 seg = 0x60, nv = 6, nt = 4;
    Bytes d(seg + 2 * 0x40, 0);
    std::memcpy(d.data(), "GTRW", 4);
    putf(d, 0x18, 40.0f);
    put32(d, 0x30, 2), put32(d, 0x34, seg);
    for (u32 s = 0; s < 2; ++s) {
        const size_t r = seg + 0x40 * s;
        put16(d, r, u16(nv)), put16(d, r + 2, u16(nt)), put32(d, r + 4, u32(d.size()));
        for (u32 i = 0; i < nv; ++i) {
            const size_t o = d.size();
            d.resize(o + 16, 0);
            putf(d, o, float(s * 20 + (i / 2) * 10)), putf(d, o + 4, 1.0f), putf(d, o + 8, (i % 2) ? 4.0f : 0.0f);
            put16(d, o + 12, u16(100 * s + i)), put16(d, o + 14, 0xFFFF);
        }
        put32(d, r + 8, u32(d.size()));
        const u16 tris[4][3] = {{0, 1, 2}, {1, 3, 2}, {2, 3, 4}, {3, 5, 4}};
        for (u32 k = 0; k < nt; ++k) {
            const size_t o = d.size();
            d.resize(o + 16, 0);
            for (u32 c = 0; c < 3; ++c) put16(d, o + 2 * c, tris[k][c]);
            put16(d, o + 8, u16(k == 3 ? 2 : 0));
        }
        put32(d, r + 0x10, u32(d.size()));
        put16(d, r + 0x14, 1), d.push_back(u8(s)), d.push_back(0), d.resize((d.size() + 15) / 16 * 16, 0);
        put16(d, r + 0x16, 1), put16(d, r + 0x18, u16(1 - s));
    }
    put32(d, 0x3C, u32(d.size()));
    put32(d, 0x40, 2), put32(d, 0x44, u32(d.size()));
    for (u32 k = 0; k < 2; ++k) {
        const size_t o = d.size();
        d.resize(o + 32, 0);
        const float x = 1.0f + 30.0f * float(k);
        putf(d, o, x), putf(d, o + 4, 0), putf(d, o + 8, x), putf(d, o + 12, 4), putf(d, o + 16, x - 1), putf(d, o + 20, -1);
    }
    put32(d, 0x54, u32(d.size())), put32(d, 0x5C, u32(d.size()));
    d.resize((d.size() + 63) / 64 * 64, 0);
    put32(d, 0x0C, u32(d.size() - 16));
    return d;
}

} // namespace

TEST(road_build_small_road) {
    const Bytes gtrw = small_gtrw();
    const RoadMesh own = gtrw_road_mesh(gtrw);
    // Its own shape: a triangle grid made (8 m breakpoints over the road), the rest as it was.
    RoadBuildReport report;
    const Bytes built = gtrw_build(gtrw, own, &report);
    CHECK(report.segments == 2 && report.reshaped_segments == 0 && report.new_segments == 0);
    const Road a = Road::parse(built);
    CHECK(a.segments.size() == 2 && a.triangle_count() == 8 && a.checkpoints.size() == 2 && a.wall_grid.empty());
    CHECK(a.grid_index.xs.front() == 0 && a.grid_index.xs.back() == 40 && a.grid_index.zs.front() == 0 && a.grid_index.zs.back() == 8);
    CHECK((a.segments[0].neighbours == std::vector<u16>{1}) && (a.segments[1].checkpoint_ids == std::vector<u16>{1}));
    // Built again from what it made: the same bytes.
    CHECK(gtrw_build(built, gtrw_road_mesh(built)) == built);
    const CourseQuery q(a);
    CHECK(std::fabs(ground(q, 5, 2, -1).height - 1.0f) < 1e-6f && ground(q, 25, 2, -1).seg == 1 && ground(q, 35, 3, -1).material == 2);
    CHECK(ground(q, 5, 6, -1).miss);

    // Through the .glb: segment 1 raised 2 m, a triangle added to segment 0 past its side (z -4..0), and a new segment
    // ("segment 7") of one triangle on segment 1's far corners.
    GlbPlainLayer layer = road_glb_layer(own, gt3_road_surfaces());
    CHECK(layer.meshes.size() == 2 && layer.meshes[1].name == "segment 1");
    for (size_t i = 1; i < layer.meshes[1].positions.size(); i += 3) layer.meshes[1].positions[i] += 2.0f;
    {
        GlbPlainMesh& m = layer.meshes[0];
        const u32 base = u32(m.positions.size() / 3);
        for (float p : {0.0f, 1.0f, -4.0f, 10.0f, 1.0f, -4.0f}) m.positions.push_back(p);
        for (GlbPlainAttribute& at : m.attributes) at.values.insert(at.values.end(), size_t(2 * at.components), NAN); // (no index, no light values)
        // (corners: vertex 0 (0, 1, 0), 2 (10, 1, 0) and the two new ones)
        m.primitives[0].indices.insert(m.primitives[0].indices.end(), {0, base + 1, base, 0, 2, base + 1});
        GlbPlainMesh n;
        n.name = "segment 7";
        for (float p : {40.0f, 3.0f, 0.0f, 40.0f, 3.0f, 4.0f, 48.0f, 3.0f, 2.0f}) n.positions.push_back(p);
        n.primitives.push_back({m.primitives[0].material, {0, 1, 2}});
        layer.meshes.push_back(n);
    }
    const RoadFromGlb read = road_from_glb(road_glb(layer), own, gt3_road_surfaces());
    CHECK(read.reshaped);
    CHECK(read.road.triangles.size() == 11 && read.road.vertices.size() == 12 + 2 + 3);
    const Bytes out = gtrw_from_glb(road_glb(layer), gtrw);
    const Road b = Road::parse(out);
    CHECK(b.segments.size() == 3 && b.segments[2].triangles.size() == 1 && b.segments[0].triangles.size() == 6);
    const CourseQuery qb(b);
    CHECK(std::fabs(ground(qb, 25, 2, -1).height - 3.0f) < 1e-5f && ground(qb, 25, 2, -1).seg == 1);
    CHECK(std::fabs(ground(qb, 5, 2, -1).height - 1.0f) < 1e-5f);
    const Hit side = ground(qb, 3, -3, -1);
    CHECK(!side.miss && side.seg == 0 && std::fabs(side.height - 1.0f) < 1e-5f);
    // The new vertices' light values: the nearest original vertex's (vertex 0's or 2's: A 0 or 2).
    CHECK(read.road.vertices[12].light[0] == 0 && read.road.vertices[13].light[0] == 2);
    const Hit fresh = ground(qb, 42, 2, -1);
    CHECK(!fresh.miss && fresh.seg == 2 && std::fabs(fresh.height - 3.0f) < 1e-5f);
    // Segment 1 and the new one share the corners at x 40: neighbors both ways (segment 0 and 1 kept theirs).
    CHECK((b.segments[2].neighbours == std::vector<u16>{1}) && (b.segments[1].neighbours == std::vector<u16>{0, 2}));
    // Checkpoints: segment 1 (raised, kept its own) and the new segment past the last checkpoint (none to give).
    CHECK((b.segments[1].checkpoint_ids == std::vector<u16>{0, 1}) && b.segments[2].checkpoint_ids.empty());
    CHECK(b.grid_index.xs.back() == 48);
    // The collision step's road walk finds the added triangle too.
    const sim::CourseCollision col(b);
    CHECK(col.road_segment(sim::CourseCollision::F(3.0f), sim::CourseCollision::F(-3.0f), -1) == 0);

    // A road read without `_GT3R_VERTEX` (by position) and a mesh of another name: its triangles go to the segment
    // nearest them.
    {
        GlbPlainLayer l = road_glb_layer(own, gt3_road_surfaces());
        for (GlbPlainMesh& m : l.meshes) m.attributes.clear();
        GlbPlainMesh n;
        n.name = "Plane";
        for (float p : {36.0f, 1.0f, 6.0f, 39.0f, 1.0f, 6.0f, 39.0f, 1.0f, 9.0f}) n.positions.push_back(p);
        n.primitives.push_back({0, {0, 1, 2}});
        l.meshes.push_back(n);
        const RoadFromGlb r = road_from_glb(road_glb(l), own, gt3_road_surfaces());
        CHECK(r.reshaped && r.road.triangles.size() == 9 && r.road.triangles.back().segment == 1);
        CHECK(r.road.vertices.size() == 15 && r.road.vertices[14].light[0] == 105);
    }
    // A piece of the road copied and raised as a bridge, before the original in the file: the original stays.
    {
        GlbPlainLayer l = road_glb_layer(own, gt3_road_surfaces());
        GlbPlainMesh bridge = l.meshes[1];
        bridge.name = "bridge";
        for (size_t i = 1; i < bridge.positions.size(); i += 3) bridge.positions[i] += 10.0f;
        l.meshes.insert(l.meshes.begin(), bridge);
        const RoadFromGlb r = road_from_glb(road_glb(l), own, gt3_road_surfaces());
        CHECK(r.reshaped && r.road.triangles.size() == 12);
        for (size_t v = 0; v < own.vertices.size(); ++v) CHECK(r.road.vertices[v].pos == own.vertices[v].pos);
        size_t high = 0;
        for (const RoadMesh::Triangle& t : r.road.triangles) high += r.road.vertices[t.v[0]].pos[1] > 9 && r.road.vertices[t.v[1]].pos[1] > 9;
        CHECK(high == 4);
    }
    // A point at no number, or far past any course: refused.
    for (float far : {1e6f, INFINITY, NAN}) {
        GlbPlainLayer l = road_glb_layer(own, gt3_road_surfaces());
        l.meshes[1].positions[0] = far;
        bool threw = false;
        try {
            gtrw_from_glb(road_glb(l), gtrw);
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }
    // Removed triangles: gone from their segment.
    {
        GlbPlainLayer l = road_glb_layer(own, gt3_road_surfaces());
        l.meshes[1].primitives.erase(l.meshes[1].primitives.begin() + 1, l.meshes[1].primitives.end());
        const Road r = Road::parse(gtrw_from_glb(road_glb(l), gtrw));
        CHECK(r.segments.size() == 2 && r.segments[1].triangles.size() == 3 && r.segments[0].triangles.size() == 4);
    }
    // The old reader still refuses a reshaped road (other road formats use it).
    bool refused = false;
    try {
        road_mesh_from_glb(road_glb(layer), own, gt3_road_surfaces());
    } catch (const FormatError&) {
        refused = true;
    }
    CHECK(refused);
}

// Every course on the disc: its road read back from its own .glb through the reshaping reader and rebuilt is its
// road block byte for byte; rebuilt with every segment taken as reshaped (the rules in road_build.h on the disc's own
// shapes), the ground query at points all over the road finds the same height, surface and segment; and how close
// the rules alone (shared vertex positions, overlapping checkpoint stretches) come to the disc's lists.
TEST(road_build_disc_own_road) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto start = std::chrono::steady_clock::now();
    size_t courses = 0, identical = 0, segments = 0, nb_exact = 0, cp_within = 0, cp_exact = 0, points = 0, agree = 0,
           agree_hint = 0, widened = 0;
    std::set<std::string> differ;
    std::string region; // (the folder of the first course: the queries are checked on its files)
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        if (!CourseFile::looks_like_course(data)) continue;
        const CourseFile file = CourseFile::parse(data);
        const ByteSpan road = file.section(data, kSlotRoad);
        if (!has_magic(road, "GTRW")) continue;
        ++courses;
        const RoadMesh own = gtrw_road_mesh(road);
        const RoadFromGlb read = road_from_glb(road_glb(road_glb_layer(own, gt3_road_surfaces())), own, gt3_road_surfaces(), "road", true);
        CHECK(read.reshaped);
        if (gtrw_build(road, read.road) == Bytes(road.begin(), road.end())) ++identical;
        else std::printf("  %s: rebuilt from its own road, differs\n", e.path.c_str());

        // The rules on their own against the disc's lists.
        const Road orig = Road::parse(road);
        const auto sharing = road_segments_sharing_vertices(own);
        const auto over = road_checkpoints_over(road, own, false);
        for (size_t s = 0; s < orig.segments.size(); ++s) {
            ++segments;
            std::vector<u16> n = orig.segments[s].neighbours;
            std::sort(n.begin(), n.end());
            nb_exact += s < sharing.size() && n == sharing[s];
            const std::vector<u16>& c = orig.segments[s].checkpoint_ids;
            const std::vector<u16> geo = s < over.size() ? over[s] : std::vector<u16>{};
            cp_within += std::includes(c.begin(), c.end(), geo.begin(), geo.end());
            cp_exact += c == geo;
        }

        // Every segment reshaped: the same answers (one region's files; the others' are mostly the same files).
        const std::string folder = e.path.substr(0, e.path.rfind('/'));
        if (region.empty()) region = folder;
        if (folder != region) continue;
        RoadBuildReport report;
        const Road all = Road::parse(gtrw_build(road, own, &report, {true}));
        widened += report.grid_widened;
        const CourseQuery qa(orig), qb(all);
        for (const auto& p : samples(orig, 8)) {
            ++points;
            const Hit h0 = ground(qa, p[0], p[1], -1), h1 = ground(qb, p[0], p[1], -1);
            const bool ok = same(h0, h1) || (h0.miss && !h1.miss); // (a triangle the disc's grid leaves out: found)
            agree += ok;
            if (!ok) differ.insert(e.path);
            // With the segment it found as the hint (the next query's), as a car's wheel asks.
            if (!h0.miss) agree_hint += same(ground(qa, p[0], p[1], h0.seg), ground(qb, p[0], p[1], h0.seg));
            else ++agree_hint;
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("  %zu courses, %zu rebuilt identical; %zu segments: neighbours = shared vertices %zu (%.1f%%), checkpoint "
                "lists holding the overlapping stretches %zu (%.1f%%), equal %zu; every segment reshaped: %zu points, %zu "
                "(%.4f%%) agree, %zu (%.4f%%) with the hint, %zu grids widened; %.1f s\n",
                courses, identical, segments, nb_exact, 100.0 * double(nb_exact) / double(segments), cp_within,
                100.0 * double(cp_within) / double(segments), cp_exact, points, agree, 100.0 * double(agree) / double(points),
                agree_hint, 100.0 * double(agree_hint) / double(points), widened, seconds);
    for (const std::string& p : differ) std::printf("  differs: %s\n", p.c_str());
    CHECK(courses >= 80);
    CHECK(identical == courses);
    CHECK(agree == points);
}

// A stretch of a disc course's road raised by a metre through its .glb: the queries there find it a metre higher,
// everywhere else the same; a triangle added past the road's edge is found; the rest of the block is as it was.
TEST(road_build_disc_reshape) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* entry = nullptr; // (the first region's)
    for (const Volume::Entry& e : disc->volume().entries())
        if (!entry && e.path.rfind("courses/", 0) == 0 && e.path.size() > 8 && e.path.compare(e.path.size() - 8, 8, "/trialmt") == 0)
            entry = &e;
    if (!entry) SKIP("no Trial Mountain");
    const Bytes data = disc->volume().read(*entry);
    const CourseFile file = CourseFile::parse(data);
    const ByteSpan road = file.section(data, kSlotRoad);
    const RoadMesh own = gtrw_road_mesh(road);
    const Road orig = Road::parse(road);

    GlbPlainLayer layer = road_glb_layer(own, gt3_road_surfaces());
    const std::set<std::string> raised{"segment 10", "segment 11", "segment 12"};
    for (GlbPlainMesh& m : layer.meshes)
        if (raised.count(m.name))
            for (size_t i = 1; i < m.positions.size(); i += 3) m.positions[i] += 1.0f;
    // A triangle past the right-hand edge of segment 40: off the road before.
    const RoadSegment& s40 = orig.segments[40];
    size_t far = 0;
    for (size_t v = 0; v < s40.vertices.size(); ++v)
        if (s40.vertices[v].x > s40.vertices[far].x) far = v;
    const Vec3 edge = s40.vertices[far];
    const float px = edge.x + 4.0f, pz = edge.z;
    {
        const CourseQuery q(orig);
        CHECK(ground(q, px, pz, -1).miss);
    }
    for (GlbPlainMesh& m : layer.meshes) {
        if (m.name != "segment 40") continue;
        const u32 base = u32(m.positions.size() / 3);
        for (float p : {edge.x + 2.0f, edge.y, edge.z - 3.0f, edge.x + 7.0f, edge.y, edge.z, edge.x + 2.0f, edge.y, edge.z + 3.0f})
            m.positions.push_back(p);
        for (GlbPlainAttribute& a : m.attributes) a.values.insert(a.values.end(), size_t(3 * a.components), NAN);
        m.primitives[0].indices.insert(m.primitives[0].indices.end(), {base, base + 1, base + 2});
    }
    const Bytes glb = road_glb(layer);
    RoadBuildReport report;
    const RoadFromGlb read = road_from_glb(glb, own, gt3_road_surfaces());
    CHECK(read.reshaped);
    const Bytes out = gtrw_build(road, read.road, &report);
    CHECK(gtrw_from_glb(glb, road) == out);
    CHECK(report.reshaped_segments == 4 && report.new_segments == 0 && report.segments == orig.segments.size());
    const Road b = Road::parse(out);
    // The rest of the block: markers, grid, walls, checkpoints, wall grid as they were.
    CHECK(b.wall_points.size() == orig.wall_points.size() && b.checkpoints.size() == orig.checkpoints.size());
    CHECK(b.wall_grid.refs.size() == orig.wall_grid.refs.size() && b.wall_grid.xs == orig.wall_grid.xs);
    CHECK(b.markers.size() == orig.markers.size() && b.grid.size() == orig.grid.size() && b.length == orig.length);
    for (size_t s = 0; s < b.segments.size(); ++s)
        if (s < 10 || (s > 12 && s != 40)) {
            CHECK(b.segments[s].neighbours == orig.segments[s].neighbours);
            CHECK(b.segments[s].checkpoint_ids == orig.segments[s].checkpoint_ids);
        }

    const CourseQuery qa(orig), qb(b);
    size_t up = 0, up_ok = 0, rest = 0, rest_ok = 0;
    for (const auto& p : samples(orig)) {
        const Hit h0 = ground(qa, p[0], p[1], -1), h1 = ground(qb, p[0], p[1], -1);
        if (!h0.miss && h0.seg >= 10 && h0.seg <= 12) ++up, up_ok += same(h0, h1, 1.0f);
        else if (h0.miss || h1.miss || h1.seg < 10 || h1.seg > 12) ++rest, rest_ok += same(h0, h1);
    }
    std::printf("  raised: %zu points, %zu a metre up; elsewhere %zu points, %zu the same\n", up, up_ok, rest, rest_ok);
    CHECK(up > 100 && up_ok == up);
    CHECK(rest > 10000 && rest_ok == rest);
    const Hit added = ground(qb, px, pz, -1);
    CHECK(!added.miss && added.seg == 40 && std::fabs(added.height - edge.y) < 0.001f);
    CHECK(ground(qb, px, pz, 40).seg == 40 && ground(qb, px, pz, 41).seg == 40); // (41: a neighbor of 40)
    const sim::CourseCollision col(b);
    CHECK(col.road_segment(sim::CourseCollision::F(px), sim::CourseCollision::F(pz), 40) == 40);
}
