// Courses back from glTF: a course exported to a .glb (course::export_course_glb), each layer read back
// (load_glb_model) and made a GTM1 block again from its native data (course::native_source), builds the same
// scene: per node, the same draw states over the same triangles in the same order, the same GS colour bytes.

#include "test_framework.h"
#include "model_diff.h"

#include "formats/course/course_file.h"
#include "formats/course/course_fit.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_model.h"
#include "formats/course/course_native.h"
#include "formats/model/gltf.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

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

TEST(course_textures_resample_quantize) {
    // 2 x 2 to 1 x 1: the mean, color weighted by alpha.
    const std::vector<u32> four = {0xFF0000FFu, 0xFF0000FFu, 0x00FF0000u, 0x00FF0000u};
    const std::vector<u32> one = course::resample(four, 2, 2, 1, 1);
    CHECK(one.size() == 1);
    CHECK((one[0] & 0xFFFFFF) == 0x0000FFu); // the transparent texels give no color
    CHECK((one[0] >> 24) == 0x80);
    // Growing: the nearest.
    const std::vector<u32> grown = course::resample({1, 2}, 2, 1, 4, 2);
    CHECK(grown == (std::vector<u32>{1, 1, 2, 2, 1, 1, 2, 2}));
    // As many colors as fit: each as it is.
    std::vector<u32> few = course::quantize({5, 7, 5, 9}, 16);
    std::sort(few.begin(), few.end());
    CHECK(few == (std::vector<u32>{5, 7, 9}));
    // More: n colors, each near its texels.
    std::vector<u32> ramp;
    for (u32 i = 0; i < 256; ++i) ramp.push_back(0xFF000000u | i | i << 8 | i << 16);
    const std::vector<u32> sixteen = course::quantize(ramp, 16);
    CHECK(sixteen.size() == 16);
    for (u32 c : ramp) {
        u32 best = 255;
        for (u32 p : sixteen) best = std::min<u32>(best, u32(std::abs(int(c & 0xFF) - int(p & 0xFF))));
        CHECK(best <= 12);
    }
}

namespace {

// The disc's limits, from its US courses.
course::Ps2Limits disc_limits(Disc* disc) {
    course::Ps2Limits limits;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/US/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        if (course::CourseFile::looks_like_course(data)) limits.add(data);
    }
    return limits;
}

// Whether `course` keeps within `limits` (what passes them, or empty).
std::string over_limits(ByteSpan course, const course::Ps2Limits& limits) {
    course::Ps2Limits mine;
    mine.add(course);
    if (mine.set_blocks > limits.set_blocks) return "set " + std::to_string(mine.set_blocks);
    for (size_t k = 0; k < course::kSlotCount; ++k)
        if (mine.slot_blocks[k] > limits.slot_blocks[k]) return "slot " + std::to_string(k);
    if (mine.course_blocks > limits.course_blocks) return "course " + std::to_string(mine.course_blocks);
    if (mine.file_size > limits.file_size) return "file " + std::to_string(mine.file_size);
    return {};
}

// Every picture a texture of `b` (the course's layer as built) under its key, and one for each texture of `b` smaller
// than its picture in `pictures_from` (by name).
void check_pictures(const course::Fit& fit, const scene::Model& b, const std::string& layer,
                    const std::map<std::string, std::pair<u32, u32>>& picture_size) {
    std::map<u64, const course::Picture*> by_key;
    for (const course::Picture& p : fit.pictures) by_key[p.key] = &p;
    CHECK(by_key.size() == fit.pictures.size());
    size_t expected = 0;
    std::set<u64> seen;
    for (const scene::Texture& y : b.textures) {
        auto it = picture_size.find(y.name);
        if (it == picture_size.end() || (it->second.first <= y.width && it->second.second <= y.height)) continue;
        const u64 key = texture_pack::key_of(y.width, y.height, y.rgba.data());
        if (!seen.insert(key).second) continue;
        ++expected;
        auto p = by_key.find(key);
        CHECK(p != by_key.end());
        if (p == by_key.end()) continue;
        CHECK(p->second->texture == layer + " " + y.name);
        CHECK(p->second->width == it->second.first && p->second->height == it->second.second);
    }
    CHECK(expected == fit.pictures.size());
}

} // namespace

TEST(course_import_texture_edit_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const course::Ps2Limits limits = disc_limits(disc);
    const Volume::Entry* e = disc->volume().find("courses/US/trialmt");
    CHECK(e);
    if (!e) return;
    const Bytes data = disc->volume().read(*e);
    CHECK(over_limits(data, limits).empty());
    const Bytes glb = course::export_course_glb(data, "c");
    GlbNative native;
    gtm1::MovingParts moving;
    scene::Model m = load_glb_model(glb, "scenery", 8192, nullptr, &moving, nullptr, &native);
    // A picture of four colors (as CT16 keeps them), opaque.
    auto quarters = [](u32 w, u32 h) {
        std::vector<u32> v(size_t(w) * h);
        const u32 c[4] = {0xFF0000F8u, 0xFF00F800u, 0xFFF80000u, 0xFFF8F8F8u};
        for (u32 y = 0; y < h; ++y)
            for (u32 x = 0; x < w; ++x) v[size_t(y) * w + x] = c[(y * 2 / h) * 2 + x * 2 / w];
        return v;
    };
    // Every texture edited: those of even records at their own size, the odd ones at four times it (the file then
    // holds them as large as the PS2 can).
    std::map<std::string, std::pair<u32, u32>> picture_size;
    for (scene::Texture& t : m.textures) {
        if (t.name.rfind("set", 0) != 0 || t.name.find("_cut") != std::string::npos || t.name.find("_mask") != std::string::npos)
            continue;
        const int record = std::stoi(t.name.substr(t.name.find('_') + 1));
        if (record % 2 && t.width >= 4 && t.height >= 4) t.width *= 4, t.height *= 4;
        t.rgba = quarters(t.width, t.height);
        picture_size[t.name] = {t.width, t.height};
    }
    CHECK(!picture_size.empty());
    std::array<Bytes, course::kSlotCount> s = course::sections_of(data);
    s[size_t(course::kSlotScenery)] = gtm1::write_gtm1(course::native_source(m, native.recipes, native.layer, &moving));
    std::array<const scene::Model*, course::kSlotCount> sources{};
    sources[size_t(course::kSlotScenery)] = &m;
    const course::Fit fit = course::fit_to_ps2(s, limits, sources);
    for (const std::string& w : fit.warnings) std::printf("  warning: %s\n", w.c_str());
    CHECK(fit.warnings.empty());
    const Bytes rebuilt = course::write_course_file(s);
    CHECK(over_limits(rebuilt, limits).empty());
    const scene::Model a = layer_model(data, course::kSlotScenery), b = layer_model(rebuilt, course::kSlotScenery);
    CHECK(a.textures.size() == b.textures.size());
    size_t edited = 0, bigger = 0;
    for (size_t i = 0; i < a.textures.size() && i < b.textures.size(); ++i) {
        const scene::Texture& x = a.textures[i];
        const scene::Texture& y = b.textures[i];
        CHECK(x.name == y.name);
        auto it = picture_size.find(y.name);
        if (it == picture_size.end()) {
            if (y.name.find("_cut") == std::string::npos && y.name.find("_mask") == std::string::npos) CHECK(x.rgba == y.rgba);
            continue;
        }
        ++edited;
        bigger += y.width * y.height > x.width * x.height;
        CHECK(y.width <= it->second.first && y.height <= it->second.second);
        const std::vector<u32> want = quarters(y.width, y.height);
        u32 worst = 0;
        for (size_t k = 0; k < y.rgba.size(); ++k)
            for (int c = 0; c < 3; ++c)
                worst = std::max<u32>(worst, u32(std::abs(int(y.rgba[k] >> (8 * c) & 0xFF) - int(want[k] >> (8 * c) & 0xFF))));
        if (worst > 8) std::printf("  %s: off by %u\n", y.name.c_str(), worst);
        CHECK(worst <= 8);
    }
    std::printf("  %zu edited, %zu larger in the file, %zu shrunk to fit, %zu pictures\n", edited, bigger, fit.shrunk, fit.pictures.size());
    CHECK(edited == picture_size.size());
    CHECK(bigger > 0);
    check_pictures(fit, b, "scenery", picture_size);
}

TEST(course_fit_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const course::Ps2Limits limits = disc_limits(disc);
    const Volume::Entry* e = disc->volume().find("courses/US/trialmt");
    CHECK(e);
    if (!e) return;
    const Bytes data = disc->volume().read(*e);
    // A disc course fits as it is.
    {
        std::array<Bytes, course::kSlotCount> s = course::sections_of(data);
        const course::Fit fit = course::fit_to_ps2(s, limits, {});
        CHECK(fit.shrunk == 0 && fit.warnings.empty() && fit.pictures.empty());
        CHECK(course::write_course_file(s) == course::write_course_file(course::sections_of(data)));
    }
    // Under tighter limits its textures shrink, the largest first, each keeping its picture.
    course::Ps2Limits tight = limits;
    tight.set_blocks = 400;
    tight.course_blocks = 6000;
    std::array<Bytes, course::kSlotCount> s = course::sections_of(data);
    const course::Fit fit = course::fit_to_ps2(s, tight, {});
    for (const std::string& w : fit.warnings) std::printf("  warning: %s\n", w.c_str());
    CHECK(fit.warnings.empty());
    CHECK(fit.shrunk > 0);
    const Bytes rebuilt = course::write_course_file(s);
    CHECK(over_limits(rebuilt, tight).empty());
    const scene::Model a = layer_model(data, course::kSlotScenery), b = layer_model(rebuilt, course::kSlotScenery);
    std::map<std::string, std::pair<u32, u32>> sizes;
    for (const scene::Texture& t : a.textures) sizes[t.name] = {t.width, t.height};
    std::printf("  %zu shrunk, %zu pictures\n", fit.shrunk, fit.pictures.size());
    // (pictures of the other layers' textures too: the scenery's checked)
    course::Fit scenery = fit;
    std::erase_if(scenery.pictures, [](const course::Picture& p) { return p.texture.rfind("scenery ", 0) != 0; });
    check_pictures(scenery, b, "scenery", sizes);
}
