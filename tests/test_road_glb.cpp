// The road as a layer of a course .glb (formats/course/road_glb.h): its surfaces' names, a small road of our own
// written and read back as a 3D program lays it out again, and every course on the disc: the road section back
// byte for byte, and a retyped triangle changing only its own bytes.

#include "test_framework.h"

#include "formats/course/course_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/road_glb.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

using namespace gt3r;
using namespace gt3r::course;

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

// Two segments: a strip of four triangles on six vertices, and one triangle on three; the materials, flags and light
// values of our own choosing, the zero halves set to tell them apart.
Bytes small_gtrw() {
    const u32 seg = 0x60, v0 = seg + 0x80, t0 = v0 + 6 * 16, v1 = t0 + 4 * 16, t1 = v1 + 3 * 16, end = t1 + 16;
    Bytes d(end, 0);
    std::memcpy(d.data(), "GTRW", 4);
    put32(d, 0x30, 2), put32(d, 0x34, seg);
    put16(d, seg, 6), put16(d, seg + 2, 4), put32(d, seg + 4, v0), put32(d, seg + 8, t0);
    put16(d, seg + 0x40, 3), put16(d, seg + 0x42, 1), put32(d, seg + 0x44, v1), put32(d, seg + 0x48, t1);
    for (u32 i = 0; i < 6; ++i) {
        putf(d, v0 + 16 * i, float(i / 2) * 10), putf(d, v0 + 16 * i + 4, 1.5f), putf(d, v0 + 16 * i + 8, float(i % 2) * 8);
        put16(d, v0 + 16 * i + 12, u16(0xFFFF - i)), put16(d, v0 + 16 * i + 14, u16(i * 7));
    }
    const u16 tris[4][3] = {{0, 1, 2}, {1, 3, 2}, {2, 3, 4}, {3, 5, 4}};
    const u16 mats[4][2] = {{0, 0}, {1, 0x10}, {2, 0x02}, {8, 0x24}};
    for (u32 k = 0; k < 4; ++k) {
        for (u32 c = 0; c < 3; ++c) put16(d, t0 + 16 * k + 2 * c, tris[k][c]);
        put16(d, t0 + 16 * k + 8, mats[k][0]), put16(d, t0 + 16 * k + 0xA, u16(0x100 + k));
        put16(d, t0 + 16 * k + 12, mats[k][1]), put16(d, t0 + 16 * k + 0xE, u16(0x200 + k));
    }
    for (u32 i = 0; i < 3; ++i)
        putf(d, v1 + 16 * i, 30 + float(i)), putf(d, v1 + 16 * i + 8, float(i == 2) * 5), put32(d, v1 + 16 * i + 12, 0xFFFFFFFFu);
    put16(d, t1, 0), put16(d, t1 + 2, 1), put16(d, t1 + 4, 2), put16(d, t1 + 8, 5);
    return d;
}

Bytes road_glb(const GlbPlainLayer& layer) { return export_glb_layers({}, {}, {}, {layer}); }

// The bytes where two blocks differ.
std::vector<size_t> differences(const Bytes& a, const Bytes& b) {
    std::vector<size_t> out;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        if (a[i] != b[i]) out.push_back(i);
    return out;
}

} // namespace

TEST(road_glb_surface_names) {
    const RoadSurfaceNames& n = gt3_road_surfaces();
    CHECK(road_surface_name(0, 0, n) == "surface tarmac");
    CHECK(road_surface_name(2, 0x02, n) == "surface grass wet");
    CHECK(road_surface_name(0, 0x11, n) == "surface tarmac pit stripes");
    CHECK(road_surface_name(8, 0x24, n) == "surface 8 0x4 0x20");
    for (u32 m : {0u, 1u, 5u, 6u, 9u, 300u})
        for (u32 f : {0u, 1u, 2u, 4u, 0x18u, 0x8001u, 0xFFFFu}) {
            const auto p = parse_road_surface_name(road_surface_name(u16(m), u16(f), n), n);
            CHECK(p && p->first == m && p->second == f);
        }
    // As a person or a 3D program writes them.
    CHECK((parse_road_surface_name("Surface_Grass_Wet.001", n) == std::pair<u16, u16>{2, 2}));
    CHECK((parse_road_surface_name("surface kerb pit", n) == std::pair<u16, u16>{1, 1}));
    CHECK(!parse_road_surface_name("surface", n));
    CHECK(!parse_road_surface_name("surface grass soggy", n));
    CHECK(!parse_road_surface_name("road_tex4", n));
}

// A small road of our own, written and read back: as it is, retyped, and laid out again as a 3D program does it.
TEST(road_glb_small_road) {
    const Bytes gtrw = small_gtrw();
    const RoadSurfaceNames& names = gt3_road_surfaces();
    const RoadMesh road = gtrw_road_mesh(gtrw);
    CHECK(road.vertices.size() == 9 && road.triangles.size() == 5);
    const GlbPlainLayer layer = road_glb_layer(road, names);
    CHECK(layer.meshes.size() == 2 && layer.materials.size() == 5);
    // As it is.
    CHECK(gtrw_from_glb(road_glb(layer), gtrw) == gtrw);
    // A file without the layer: the road as it is.
    CHECK(gtrw_from_glb(export_glb_layers({}, {}, {}, {}), gtrw) == gtrw);

    // Retyped: triangle 1 (curb, stripes) to gravel wet through a material of a new name, no extras; the light of
    // vertex 4 changed.
    {
        GlbPlainLayer l = layer;
        l.materials.push_back({"surface gravel wet.001", {1, 1, 1}, ""});
        for (GlbPlainPrimitive& p : l.meshes[0].primitives)
            if (l.materials[size_t(p.material)].name == "surface curb stripes") p.material = int(l.materials.size() - 1);
        for (GlbPlainAttribute& a : l.meshes[0].attributes)
            if (a.name == "_GT3R_LIGHT") a.values[4 * 2 + 1] = 1234;
        const Bytes out = gtrw_from_glb(road_glb(l), gtrw);
        const u32 t1 = 0x60 + 0x80 + 6 * 16 + 16, v4 = 0x60 + 0x80 + 4 * 16;
        CHECK((differences(out, gtrw) == std::vector<size_t>{v4 + 14, v4 + 15, t1 + 8, t1 + 12}));
        CHECK(rd16(out, t1 + 8) == 3 && rd16(out, t1 + 12) == 2 && rd16(out, t1 + 0xA) == 0x101 && rd16(out, t1 + 0xE) == 0x201);
        CHECK(rd16(out, v4 + 14) == 1234);
    }
    // A material renamed keeps its extras but goes by its name.
    {
        GlbPlainLayer l = layer;
        for (GlbPlainMaterial& m : l.materials)
            if (m.name == "surface tarmac") m.name = "surface sand";
        const RoadMesh back = road_mesh_from_glb(road_glb(l), road, names);
        CHECK(back.triangles[0].material == 4 && back.triangles[4].material == 5 && back.triangles[1].material == 1);
    }
    // A material of another name reads its extras; one with neither is refused.
    {
        GlbPlainLayer l = layer;
        l.materials[0].name = "Material";
        CHECK(gtrw_from_glb(road_glb(l), gtrw) == gtrw);
        l.materials[0].extras.clear();
        bool refused = false;
        try {
            gtrw_from_glb(road_glb(l), gtrw);
        } catch (const FormatError& e) {
            refused = std::strstr(e.what(), "\"Material\"") != nullptr;
        }
        CHECK(refused);
    }
    // Laid out again: a mesh of every triangle, its vertices apart per primitive, triangles turned to start at another
    // corner and in another order, materials without extras.
    {
        GlbPlainLayer l;
        l.name = "road";
        GlbPlainMesh m;
        m.name = "Road.001";
        GlbPlainAttribute id{"_GT3R_VERTEX", 1, {}}, light{"_GT3R_LIGHT", 2, {}};
        std::map<std::pair<u16, u16>, int> mat;
        std::vector<std::pair<int, std::vector<u32>>> prims;
        for (size_t t = road.triangles.size(); t-- > 0;) {
            const RoadMesh::Triangle& tri = road.triangles[t];
            auto [it, fresh] = mat.emplace(std::pair<u16, u16>{tri.material, tri.flags}, int(l.materials.size()));
            if (fresh) l.materials.push_back({road_surface_name(tri.material, tri.flags, names), {1, 1, 1}, ""});
            GlbPlainPrimitive* p = nullptr;
            for (GlbPlainPrimitive& q : m.primitives)
                if (q.material == it->second) p = &q;
            if (!p) m.primitives.push_back({it->second, {}}), p = &m.primitives.back();
            for (int c : {1, 2, 0}) {
                const RoadMesh::Vertex& v = road.vertices[tri.v[size_t(c)]];
                p->indices.push_back(u32(m.positions.size() / 3));
                m.positions.insert(m.positions.end(), v.pos.begin(), v.pos.end());
                id.values.push_back(float(tri.v[size_t(c)]));
                light.values.push_back(v.light[0]), light.values.push_back(v.light[1]);
            }
        }
        m.attributes = {id, light};
        l.meshes.push_back(m);
        CHECK(gtrw_from_glb(road_glb(l), gtrw) == gtrw);
        // Without the vertices' indices: by position.
        GlbPlainLayer np = l;
        np.meshes[0].attributes.clear();
        CHECK(gtrw_from_glb(road_glb(np), gtrw) == gtrw);
        // A triangle moved, added or left out: refused by road_mesh_from_glb (other road formats read the layer with
        // it), the road made again by gtrw_from_glb (tests/test_road_build.cpp).
        for (int edit = 0; edit < 3; ++edit) {
            GlbPlainLayer e = l;
            GlbPlainMesh& em = e.meshes[0];
            if (edit == 0) em.positions[1] += 0.5f;
            if (edit == 1) { // (a triangle on three new corners past the road)
                const u32 n = u32(em.positions.size() / 3);
                for (float p : {60.0f, 0.0f, 0.0f, 70.0f, 0.0f, 0.0f, 60.0f, 0.0f, 10.0f}) em.positions.push_back(p);
                for (GlbPlainAttribute& a : em.attributes) a.values.insert(a.values.end(), size_t(3 * a.components), NAN);
                em.primitives[0].indices.insert(em.primitives[0].indices.end(), {n, n + 1, n + 2});
            }
            if (edit == 2) em.primitives.back().indices.resize(em.primitives.back().indices.size() - 3);
            bool refused = false;
            try {
                road_mesh_from_glb(road_glb(e), road, names);
            } catch (const FormatError& x) {
                refused = std::strstr(x.what(), "reshaping the road is not supported") != nullptr;
            }
            CHECK(refused);
            const RoadFromGlb r = road_from_glb(road_glb(e), road, names);
            CHECK(r.reshaped && r.road.triangles.size() == size_t(edit == 1 ? 6 : edit == 2 ? 4 : 5));
            CHECK(gtrw_from_glb(road_glb(e), gtrw) != gtrw);
        }
    }
}

// Every course on the disc: its road exported as the layer and read back is its road section byte for byte, and the
// course file made again from its sections with that road is the file itself; a triangle retyped in the file changes
// that triangle's material and flag bytes alone.
TEST(road_glb_disc_round_trip) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto start = std::chrono::steady_clock::now();
    size_t courses = 0, triangles = 0, failed = 0, repeated = 0, shared = 0; // (a corner twice; three corners of another)
    bool edited = false;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        if (!CourseFile::looks_like_course(data)) continue;
        const CourseFile file = CourseFile::parse(data);
        const ByteSpan road = file.section(data, kSlotRoad);
        if (!has_magic(road, "GTRW")) continue;
        const RoadMesh mesh = gtrw_road_mesh(road);
        const GlbPlainLayer layer = road_glb_layer(mesh, gt3_road_surfaces());
        const Bytes glb = road_glb(layer);
        std::array<Bytes, kSlotCount> sections;
        for (int s = 0; s < int(kSlotCount); ++s) {
            const ByteSpan b = file.section(data, s);
            sections[size_t(s)].assign(b.begin(), b.end());
        }
        sections[kSlotRoad] = gtrw_from_glb(glb, road);
        if (write_course_file(sections) != data) std::printf("  %s differs\n", e.path.c_str()), ++failed;
        ++courses, triangles += mesh.triangles.size();
        std::set<std::array<u32, 3>> seen;
        for (const RoadMesh::Triangle& t : mesh.triangles) {
            std::array<u32, 3> k = t.v;
            std::sort(k.begin(), k.end());
            repeated += k[0] == k[1] || k[1] == k[2];
            shared += !seen.insert(k).second;
        }
        // Retyped: the first primitive of segment 0's mesh to a surface its triangles do not have.
        if (!edited && !layer.meshes.empty() && !layer.meshes[0].primitives.empty()) {
            edited = true;
            GlbPlainLayer l = layer;
            GlbPlainPrimitive& p = l.meshes[0].primitives[0];
            const auto was = parse_road_surface_name(l.materials[size_t(p.material)].name, gt3_road_surfaces());
            const u16 to = was->first == 4 ? 3 : 4;
            l.materials.push_back({road_surface_name(to, was->second, gt3_road_surfaces()), {1, 1, 1}, ""});
            p.material = int(l.materials.size() - 1);
            const Bytes out = gtrw_from_glb(road_glb(l), road);
            // The bytes that may change: the material's low byte of each of the primitive's triangles.
            std::set<size_t> allowed;
            const u32 seg_off = rd32(road, 0x34), toff = rd32(road, seg_off + 8);
            for (u32 t = 0; t < rd16(road, seg_off + 2); ++t)
                if (mesh.triangles[t].material == was->first && mesh.triangles[t].flags == was->second)
                    allowed.insert(toff + 16 * t + 8);
            const std::vector<size_t> diff = differences(out, Bytes(road.begin(), road.end()));
            CHECK(out.size() == road.size() && !diff.empty());
            CHECK(diff.size() == allowed.size());
            for (size_t o : diff) CHECK(allowed.count(o) && out[o] == to);
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("  %zu courses, %zu road triangles (%zu with a corner twice, %zu on another's corners), %.1f s\n", courses,
                triangles, repeated, shared, seconds);
    CHECK(courses >= 80);
    CHECK(edited);
    CHECK(failed == 0);
}
