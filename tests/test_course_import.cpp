// Courses back from glTF: a course exported to a .glb (course::export_course_glb), each layer read back
// (load_glb_model) and made a GTM1 block again from its native data (course::native_source), builds the same
// scene: per node, the same draw states over the same triangles in the same order, the same GS colour bytes.

#include "test_framework.h"
#include "model_diff.h"

#include "formats/course/course_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_model.h"
#include "formats/course/course_native.h"
#include "formats/model/gltf.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

using namespace gt3r;

namespace {

using Corner = std::array<u32, 9>; // position, normal, uv (bits), colour
using Triangle = std::array<Corner, 3>;

// A colour byte as the GS byte it decodes from: as it is in a kVertexColor2x primitive (and an untextured one, pre-lit:
// the VU passes those through), else 0x80 = 255 (gtm1 expand_color). The decoder flags a packet kVertexColor2x when
// some byte of it passes 0x80, so the same bytes in other packets show either way.
u32 gs_byte(u32 c, bool as_is) {
    if (as_is) return c;
    for (u32 v = 0; v <= 0x80; ++v)
        if (std::min<u32>(255, (v * 255 + 64) / 128) == c) return v;
    return 0x100 + c; // (none decodes to it)
}

Corner corner(const scene::Vertex& v, const scene::Primitive& p) {
    Corner c{};
    std::memcpy(c.data(), v.pos, 12), std::memcpy(c.data() + 3, v.normal, 12), std::memcpy(c.data() + 6, v.uv, 8);
    const bool as_is = (p.flags & scene::kVertexColor2x) || p.texture < 0;
    c[8] = gs_byte(v.color & 0xFF, as_is) | gs_byte(v.color >> 8 & 0xFF, as_is) << 9 | gs_byte(v.color >> 16 & 0xFF, as_is) << 18;
    c[8] ^= gs_byte(v.color >> 24, false) * 0x9E3779B1u; // (alpha: always 0x80 = 255)
    return c;
}

scene::Primitive state_of(const scene::Primitive& p) {
    scene::Primitive q = p;
    q.flags &= ~u32(scene::kVertexColor2x);
    return q;
}

// A mesh as runs of one draw state: the state and the triangles, each from its smallest corner (the order kept).
struct Run {
    scene::Primitive state;
    std::vector<Triangle> tris;
};
std::vector<Run> runs_of(const scene::Mesh& m) {
    std::vector<Run> out;
    for (const scene::Primitive& p : m.primitives) {
        if (p.index_count < 3) continue;
        const scene::Primitive st = state_of(p);
        if (out.empty() || !test::state_diff(out.back().state, st).empty() || out.back().state.texture != p.texture)
            out.push_back({st, {}});
        for (u32 i = 0; i + 2 < p.index_count; i += 3) {
            Triangle t;
            for (u32 k = 0; k < 3; ++k) t[k] = corner(m.vertices[m.indices[p.first_index + i + k]], p);
            std::rotate(t.begin(), std::min_element(t.begin(), t.end()), t.end());
            out.back().tris.push_back(t);
        }
    }
    return out;
}

std::string scene_diff(const scene::Model& a, const scene::Model& b) {
    if (a.textures.size() != b.textures.size()) return "texture count";
    for (size_t i = 0; i < a.textures.size(); ++i)
        if (a.textures[i].name != b.textures[i].name || !(a.textures[i].rgba == b.textures[i].rgba)) return "texture " + a.textures[i].name;
    std::map<int, const scene::Mesh*> mb;
    for (const scene::Mesh& m : b.meshes)
        if (!runs_of(m).empty()) mb[m.node] = &m;
    size_t meshes = 0;
    for (const scene::Mesh& m : a.meshes) {
        const std::vector<Run> x = runs_of(m);
        if (x.empty()) continue;
        ++meshes;
        auto it = mb.find(m.node);
        if (it == mb.end()) return "node " + std::to_string(m.node) + " missing";
        const std::vector<Run> y = runs_of(*it->second);
        for (size_t k = 0; k < x.size() || k < y.size(); ++k) {
            if (k >= x.size() || k >= y.size())
                return "node " + std::to_string(m.node) + ": " + std::to_string(x.size()) + " / " + std::to_string(y.size()) + " runs";
            if (std::string d = test::state_diff(x[k].state, y[k].state); !d.empty())
                return "node " + std::to_string(m.node) + " run " + std::to_string(k) + ":" + d + " (flags " +
                       std::to_string(x[k].state.flags) + " / " + std::to_string(y[k].state.flags) + ", " +
                       std::to_string(x[k].tris.size()) + " / " + std::to_string(y[k].tris.size()) + " triangles)";
            if (x[k].state.texture != y[k].state.texture) return "node " + std::to_string(m.node) + " run " + std::to_string(k) + ": texture";
            if (x[k].tris.size() != y[k].tris.size() && k + 1 < y.size())
                return "node " + std::to_string(m.node) + " run " + std::to_string(k) + ": " + std::to_string(x[k].tris.size()) + " / " +
                       std::to_string(y[k].tris.size()) + " triangles, then" + test::state_diff(y[k].state, y[k + 1].state) +
                       " flags " + std::to_string(y[k].state.flags) + " / " + std::to_string(y[k + 1].state.flags);
            if (x[k].tris.size() != y[k].tris.size())
                return "node " + std::to_string(m.node) + " run " + std::to_string(k) + ": " + std::to_string(x[k].tris.size()) + " / " +
                       std::to_string(y[k].tris.size()) + " triangles";
            for (size_t t = 0; t < x[k].tris.size(); ++t)
                if (x[k].tris[t] != y[k].tris[t]) {
                    for (int c = 0; c < 3; ++c)
                        for (int f = 0; f < 9; ++f)
                            if (x[k].tris[t][c][f] != y[k].tris[t][c][f])
                                return "node " + std::to_string(m.node) + " run " + std::to_string(k) + " triangle " + std::to_string(t) +
                                       " corner field " + std::to_string(f);
                }
        }
    }
    if (meshes != mb.size()) return "more meshes";
    return {};
}

// The layer of `slot` alone, as build_course_model builds it with every pass (moving parts apart: `moving`).
scene::Model layer_model(ByteSpan course, int slot, gtm1::MovingParts* moving = nullptr) {
    course::CourseModelOptions o;
    o.scenery = slot == course::kSlotScenery, o.scenery2 = slot == course::kSlotScenery2;
    o.course_line = slot == course::kSlotCourseLine, o.backdrop = slot == course::kSlotBackdrop;
    o.sky = slot == course::kSlotSky, o.sky_low = slot == course::kSlotSky2, o.sky_object = slot == course::kSlotSkyObject;
    o.road_reflection = slot == 9, o.road_reflection_mask = slot == 13;
    o.reflections = o.frame_alpha = true;
    std::vector<gtm1::AnimatedNodes> animated;
    scene::Model m = course::build_course_model(course, o, "c", nullptr, &animated);
    if (moving) *moving = animated.empty() ? gtm1::MovingParts{} : animated[0].moving_parts();
    return m;
}

// What differs between two layers' moving parts as they play (empty: nothing).
std::string moving_diff(gtm1::MovingParts& a, gtm1::MovingParts& b) {
    if (a.animators.size() != b.animators.size() || a.nodes.size() != b.nodes.size()) return "moving parts";
    a.reset(), b.reset();
    for (float t : {0.0f, 0.37f, 2.9f, 11.0f}) {
        a.update(t), b.update(t);
        scene::Model x, y;
        x.meshes = a.meshes(), y.meshes = b.meshes();
        if (std::string d = scene_diff(x, y); !d.empty()) return "moving parts at " + std::to_string(t) + " s: " + d;
    }
    return {};
}

} // namespace

TEST(course_import_round_trip_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const char* only = std::getenv("GT3R_COURSE");
    size_t layers = 0, failed = 0;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/US/", 0) != 0) continue;
        if (only && e.path.find(only) == std::string::npos) continue;
        const Bytes data = disc->volume().read(e);
        if (!course::CourseFile::looks_like_course(data)) continue;
        const Bytes glb = course::export_course_glb(data, "c");
        std::array<Bytes, course::kSlotCount> sections = course::sections_of(data);
        for (const course::CourseLayer& l : course::kCourseLayers) {
            if (!gtm1::Gtm1::is_gtm1(sections[size_t(l.slot)])) continue;
            ++layers;
            std::string d;
            try {
                GlbNative native;
                gtm1::MovingParts moving;
                const scene::Model m = load_glb_model(glb, l.name, 8192, nullptr, &moving, nullptr, &native);
                std::array<Bytes, course::kSlotCount> s = sections;
                s[size_t(l.slot)] = gtm1::write_gtm1(course::native_source(m, native.recipes, native.layer, &moving));
                const Bytes rebuilt = course::write_course_file(s);
                gtm1::MovingParts ma, mb;
                d = scene_diff(layer_model(data, l.slot, &ma), layer_model(rebuilt, l.slot, &mb));
                if (d.empty()) d = moving_diff(ma, mb);
            } catch (const std::exception& x) {
                d = x.what();
            }
            if (!d.empty() && ++failed <= 30) std::printf("  %s %s: %s\n", e.path.c_str(), l.name, d.c_str());
        }
    }
    std::printf("  %zu layers, %zu differ\n", layers, failed);
    CHECK(layers > 0);
    CHECK(failed == 0);
}
