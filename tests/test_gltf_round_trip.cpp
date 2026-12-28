// glTF export and import: every field of a model comes back as it was (load_glb_model), the draw state load_glb
// reads from exported materials, whole courses as layered files, and the road reflection of glTF courses.
// Synthetic data, plus every course on the disc.

#include "test_framework.h"
#include "model_diff.h"

#include "formats/clut_animation.h"
#include "formats/course/course_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_model.h"
#include "formats/course/road_glb.h"
#include "formats/json.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "formats/model/gltf_state.h"
#include "formats/model/gtm1.h"

#include <cmath>
#include <functional>
#include <cstdlib>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <set>
#include <string>

using namespace gt3r;
using test::model_diff;
using test::same;

namespace {

scene::Vertex vertex(float x, float y, float z, u32 color) {
    scene::Vertex v;
    v.pos[0] = x, v.pos[1] = y, v.pos[2] = z;
    v.uv[0] = x * 0.25f, v.uv[1] = z * 0.25f;
    v.color = color;
    return v;
}

scene::Texture texture(const char* name, u32 w, u32 h, u32 max) {
    scene::Texture t;
    t.name = name;
    t.width = w, t.height = h;
    std::vector<u32> px(size_t(w) * h);
    for (size_t i = 0; i < px.size(); ++i) {
        const u32 r = u32(i * 37) % (max + 1), g = u32(i * 91 + 5) % (max + 1), b = u32(i * 13 + 9) % (max + 1);
        px[i] = r | g << 8 | b << 16 | u32((i * 53) & 0xFF) << 24;
    }
    t.rgba = std::move(px);
    return t;
}

// A model with every primitive field set somewhere.
scene::Model every_field() {
    scene::Model m;
    m.name = "every";
    m.textures.push_back(texture("dim", 4, 4, 0x80)); // fits the as-seen copy
    m.textures.push_back(texture("bright", 2, 4, 0xFF));
    m.textures.back().clamp_u = true, m.textures.back().nearest = true;
    m.textures.push_back(texture("unused", 1, 2, 0x40));
    m.textures.back().no_mips = true, m.textures.back().clamp_v = true;
    scene::Mesh mesh;
    mesh.name = "scenery/node7";
    mesh.node = 7;
    mesh.transform[12] = 3.5f, mesh.transform[13] = -1.25f, mesh.transform[0] = 0.5f;
    for (int k = 0; k < 6; ++k) {
        mesh.vertices.push_back(vertex(float(k), 0.5f * float(k % 2), float(k * k), 0x40C08010u + u32(k)));
        mesh.vertices.back().normal[0] = 0.6f, mesh.vertices.back().normal[1] = 0.8f;
    }
    mesh.vertices[5].normal[0] = mesh.vertices[5].normal[1] = 0; // (a vertex without a normal)
    auto prim = [&](u32 first, int tex, u32 flags) {
        scene::Primitive p;
        p.first_index = first;
        p.index_count = 3;
        p.texture = tex;
        p.flags = flags;
        return p;
    };
    mesh.indices = {0, 1, 2, 1, 3, 2, 2, 3, 4, 3, 5, 4, 0, 2, 4, 1, 5, 3, 0, 1, 2, 2, 3, 4};
    // Blended cut-out with fog; the shared texture drawn 2x (as-seen copy) and plain.
    scene::Primitive a = prim(0, 0, scene::kAlphaBlend | scene::kAlphaTest | scene::kUnlit | scene::kVertexColor2x | scene::kClampU);
    a.alpha_ref = 0.25390625f, a.fog_own = true, a.fog_rgb[1] = 0.5f;
    mesh.primitives.push_back(a);
    scene::Primitive b = prim(3, 0, scene::kAlphaTest | scene::kAlphaFailBlend | scene::kDoubleSided);
    b.alpha_ref = -1;
    b.uv_region[0] = 0.125f, b.uv_region[2] = 0.75f, b.uv_region[3] = 1;
    mesh.primitives.push_back(b);
    // The road sheen: lit, local viewer, added by the frame alpha.
    scene::Primitive c = prim(6, 0, scene::kAdditive | scene::kDestAlphaAdd | scene::kNoDepthWrite);
    c.material.valid = true, c.material.specular_local = true, c.material.shininess = 4;
    c.material.specular[0] = 0.6f, c.material.specular[1] = 0.584f, c.material.specular[2] = 0.536f;
    c.material.scale = 255.0f / 128.0f, c.material.lamp_emission[0] = 1.5f, c.material.emission[2] = 0.75f;
    mesh.primitives.push_back(c);
    // An environment pass (panoramic, with its point) on a bright 2x texture: no as-seen copy.
    scene::Primitive d = prim(9, 1, scene::kEnvironmentMap | scene::kAdditive | scene::kVertexColor2x | scene::kDestAlphaTest);
    d.env_kind = 3, d.env_rows = true, d.env_point = true;
    d.env_c0[0] = 0.75f, d.env_c1[2] = -0.5f, d.env_alpha[0] = 0.5f, d.env_alpha[1] = 0.25f;
    d.env_point_pos[0] = 10, d.env_point_pos[1] = 2, d.env_point_pos[2] = -30;
    d.under_ref = 0.125f, d.under_alpha = 0.5f;
    mesh.primitives.push_back(d);
    mesh.primitives.push_back(prim(12, -1, scene::kAlphaOnly | scene::kUnlit | scene::kNoDepthWrite));
    mesh.primitives.push_back(prim(15, -1, scene::kDepthOnly | scene::kKeepAlpha | scene::kGlass | scene::kCoplanarOverlay));
    mesh.primitives.push_back(prim(18, 1, scene::kMultiplyDest | scene::kTintable | scene::kClampV));
    mesh.primitives.push_back(prim(21, -1, scene::kVertexColor2x | scene::kUnlit)); // untextured 2x
    m.meshes.push_back(mesh);
    scene::Mesh lod1 = mesh;
    lod1.name = "lod1";
    lod1.lod = 1;
    lod1.node = -1;
    lod1.transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    m.meshes.push_back(lod1);
    return m;
}

GlbExportOptions everything() {
    GlbExportOptions o;
    o.lod = -1;
    o.passes = true;
    return o;
}

// Two sets of moving parts: their animators, nodes and draws, and what they draw over a while.
std::string moving_diff(gtm1::MovingParts a, gtm1::MovingParts b) {
    if (a.animators != b.animators) return "moving parts: animators";
    if (a.nodes.size() != b.nodes.size()) return "moving parts: node count";
    for (size_t i = 0; i < a.nodes.size(); ++i) {
        const gtm1::MovingParts::Node &x = a.nodes[i], &y = b.nodes[i];
        if (x.node != y.node || x.lod != y.lod || x.draws.size() != y.draws.size()) return "moving node " + std::to_string(x.node);
        for (size_t k = 0; k < x.draws.size(); ++k) {
            const gtm1::MovingParts::Draw &p = x.draws[k], &q = y.draws[k];
            if (p.animator != q.animator || p.has_matrix != q.has_matrix || std::memcmp(&p.morph, &q.morph, 4) ||
                p.base != q.base || p.pieces.size() != q.pieces.size() ||
                (p.has_matrix && std::memcmp(p.matrix.data(), q.matrix.data(), 64)))
                return "moving node " + std::to_string(x.node) + " draw " + std::to_string(k);
            for (size_t j = 0; j < p.pieces.size(); ++j) {
                if (p.pieces[j].key0.empty() && q.pieces[j].key0.empty() && p.pieces[j].primitives.empty() &&
                    q.pieces[j].primitives.empty())
                    continue; // (a chunk number the draw has no part for, on both sides)
                scene::Model ma, mb;
                ma.meshes.resize(2), mb.meshes.resize(2);
                ma.meshes[0].vertices = p.pieces[j].key0, ma.meshes[1].vertices = p.pieces[j].key1;
                for (scene::Mesh& m : ma.meshes) m.indices = p.pieces[j].indices, m.primitives = p.pieces[j].primitives;
                mb.meshes[0].vertices = q.pieces[j].key0, mb.meshes[1].vertices = q.pieces[j].key1;
                for (scene::Mesh& m : mb.meshes) m.indices = q.pieces[j].indices, m.primitives = q.pieces[j].primitives;
                if (std::string d = model_diff(ma, mb); !d.empty())
                    return "moving node " + std::to_string(x.node) + " draw " + std::to_string(k) + " piece " + std::to_string(j) + ": " + d;
            }
        }
    }
    a.reset(), b.reset();
    for (float dt : {0.0f, 1 / 60.0f, 2.3f, 47.0f}) {
        a.update(dt), b.update(dt);
        scene::Model x, y;
        x.meshes = a.meshes(), y.meshes = b.meshes();
        if (std::string d = model_diff(x, y); !d.empty()) return "moving parts drawn: " + d;
    }
    return {};
}

// Two lists of color animation sets: their animations, the textures they recolor, and the colors over a while.
std::string clut_diff(std::vector<gtm1::ClutSet>& a, std::vector<gtm1::ClutSet>& b) {
    if (a.size() != b.size()) return "color sets: " + std::to_string(a.size()) + " vs " + std::to_string(b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        const std::string at = "color set " + std::to_string(i);
        if (a[i].first != b[i].first) return at + ": first texture";
        const auto &x = a[i].textures.player().animations(), &y = b[i].textures.player().animations();
        if (x.size() != y.size()) return at + ": animation count";
        for (size_t k = 0; k < x.size(); ++k) {
            if (x[k].group != y[k].group || x[k].mode != y[k].mode || x[k].words != y[k].words || x[k].target != y[k].target ||
                x[k].colours != y[k].colours || x[k].frames.size() != y[k].frames.size())
                return at + ": animation " + std::to_string(k);
            for (size_t f = 0; f < x[k].frames.size(); ++f)
                if (std::memcmp(&x[k].frames[f].seconds, &y[k].frames[f].seconds, 4) || x[k].frames[f].source != y[k].frames[f].source)
                    return at + ": animation " + std::to_string(k) + " frame " + std::to_string(f);
        }
        const auto &rx = a[i].textures.record_list(), &ry = b[i].textures.record_list();
        if (rx.size() != ry.size()) return at + ": record count";
        for (size_t k = 0; k < rx.size(); ++k)
            if (rx[k].index != ry[k].index || rx[k].width != ry[k].width || rx[k].height != ry[k].height || rx[k].tcc != ry[k].tcc ||
                rx[k].cpsm != ry[k].cpsm || rx[k].texels != ry[k].texels || std::memcmp(rx[k].palette, ry[k].palette, sizeof rx[k].palette) ||
                std::memcmp(rx[k].source, ry[k].source, sizeof rx[k].source) || rx[k].rgba != ry[k].rgba)
                return at + ": record " + std::to_string(k);
        a[i].textures.player().start_signal(3.0f), b[i].textures.player().start_signal(3.0f);
        for (float dt : {0.5f, 1.7f, 9.0f}) {
            a[i].textures.player().update(dt), b[i].textures.player().update(dt);
            a[i].textures.refresh(), b[i].textures.refresh();
            for (u32 r : a[i].textures.records())
                if (!a[i].textures.rgba(r) || !b[i].textures.rgba(r) || *a[i].textures.rgba(r) != *b[i].textures.rgba(r))
                    return at + ": colors played";
        }
    }
    return {};
}

std::string json_of(const Bytes& glb) { return std::string(glb.begin() + 20, glb.begin() + 20 + rd32(glb, 12)); }

} // namespace

TEST(gltf_round_trip_every_field) {
    const scene::Model m = every_field();
    const Bytes glb = export_glb(m, everything());
    const scene::Model back = load_glb_model(glb);
    const std::string d = model_diff(m, back);
    if (!d.empty()) std::printf("  differs: %s\n", d.c_str());
    CHECK(d.empty());
    CHECK(back.name == "every");
    // Exported twice, the file is the same.
    CHECK(export_glb(back, everything()) == glb);
}

// A layer's textures as a 3D program needs them: image names unique and without dots (it would take what follows
// a dot for a file extension), and the picture of a texture no material draws in the layer's list (it drops those
// images). Read back, each texture is the model's.
TEST(gltf_layer_textures) {
    scene::Model m = every_field();
    m.textures[0].name = "dim.0";
    m.textures.push_back(texture("unused.1", 2, 2, 0xFF));
    m.textures.push_back(texture("unused.1", 2, 2, 0x20)); // (a second of the same name)
    m.textures.back().clamp_u = true;
    const Bytes glb = export_glb_layers({{&m, "scenery"}}, everything());
    const json::Value doc = json::Value::parse(json_of(glb));
    std::set<std::string> names;
    for (const json::Value& im : doc["images"].items()) {
        CHECK(im["name"].string().find('.') == std::string::npos);
        CHECK(names.insert(im["name"].string()).second);
    }
    const json::Value& list = doc["nodes"][size_t(doc["scenes"][0]["nodes"][0].integer())]["extras"]["gt3r"]["textures"];
    CHECK(list.size() == m.textures.size());
    CHECK(list[0]["name"].string() == "dim.0" && list[0]["image"].string() == "dim_0" && list[0]["seen"].string() == "dim_0 seen");
    CHECK(!list[0].has("png"));
    CHECK(list[list.size() - 1]["png"].string().size() > 0 && list[list.size() - 1]["clampU"].boolean());
    const std::string d = model_diff(m, load_glb_model(glb, "scenery"));
    if (!d.empty()) std::printf("  differs: %s\n", d.c_str());
    CHECK(d.empty());
}

// The dim texture drawn by a kVertexColor2x primitive is written as seen (x 255/128), and the vertex colours as
// they are: the picture in a 3D program and the colours load_glb draws match the game's.
TEST(gltf_texel_scale) {
    const scene::Model m = every_field();
    const Bytes glb = export_glb(m, everything());
    const json::Value doc = json::Value::parse(json_of(glb));
    int scaled = 0;
    for (const json::Value& t : doc["textures"].items())
        if (t["extras"]["gt3r"]["texelScale"].number() > 1.99) {
            ++scaled;
            CHECK(t["extras"]["gt3r"]["texture"].integer(-1) == 0);
        }
    CHECK(scaled == 1); // (the bright texture's texels pass 0x80: kept as they are)
    // load_glb gives the texture back as the model holds it, with kVertexColor2x.
    GlbOptions o;
    o.reflections = false;
    const scene::Model back = load_glb(glb, o);
    bool found = false;
    for (const scene::Primitive& p : back.meshes[0].primitives)
        if ((p.flags & scene::kVertexColor2x) && (p.flags & scene::kAlphaBlend) && p.texture > 0)
        {
            found = true;
            CHECK(back.textures[size_t(p.texture)].rgba == m.textures[0].rgba);
        }
    CHECK(found);
    for (u32 t = 0; t <= 0x80; ++t) { // the as-seen value reads back exactly
        const u32 seen = u32(std::lround(float(t) * gltf_state::kTexelScale));
        CHECK(seen <= 255 && u32(std::lround(float(seen) / gltf_state::kTexelScale)) == t);
    }
}

// A cut-out that is also blended stays a cut-out that writes depth (route5's trees and fences).
TEST(gltf_blended_cutout) {
    scene::Model m = every_field();
    const Bytes glb = export_glb(m, everything());
    const json::Value doc = json::Value::parse(json_of(glb));
    const json::Value& mat = doc["materials"][size_t(doc["meshes"][0]["primitives"][0]["material"].integer())];
    CHECK(mat["alphaMode"].string() == "BLEND");
    CHECK(mat["extras"]["gt3r"]["alphaRef"].number() == 0.25390625);
    GlbOptions o;
    o.reflections = false;
    const scene::Model back = load_glb(glb, o);
    const scene::Primitive& p = back.meshes[0].primitives[0];
    CHECK((p.flags & scene::kAlphaTest) && (p.flags & scene::kAlphaBlend) && !(p.flags & scene::kNoDepthWrite));
    CHECK(p.alpha_ref == 0.25390625f);
}

// load_glb reads KHR_materials_unlit; a material without it is lit as before.
TEST(gltf_unlit_extension) {
    scene::Model m = every_field();
    m.meshes.resize(1);
    m.meshes[0].primitives = {m.meshes[0].primitives[0], m.meshes[0].primitives[1]};
    m.meshes[0].primitives[1].flags = 0;
    json::Value doc = json::Value::parse(json_of(export_glb(m, everything())));
    // Without the exported state: glTF's own fields only.
    for (size_t i = 0; i < doc["materials"].size(); ++i) doc.member("materials")->item(i)->erase("extras");
    const Bytes glb = export_glb(m, everything());
    std::string text = doc.dump();
    while (text.size() % 4) text += ' ';
    Bytes plain(glb.begin(), glb.begin() + 12);
    const u32 len = u32(text.size());
    for (int k = 0; k < 4; ++k) plain.push_back(u8(len >> (8 * k)));
    for (char c : std::string("JSON")) plain.push_back(u8(c));
    plain.insert(plain.end(), text.begin(), text.end());
    const size_t bin = 20 + rd32(glb, 12);
    plain.insert(plain.end(), glb.begin() + std::ptrdiff_t(bin), glb.end());
    const u32 total = u32(plain.size());
    std::memcpy(&plain[8], &total, 4);
    GlbOptions o;
    o.reflections = false;
    const scene::Model back = load_glb(plain, o);
    CHECK(back.meshes[0].primitives.size() == 2);
    CHECK((back.meshes[0].primitives[0].flags & scene::kUnlit) != 0);
    CHECK((back.meshes[0].primitives[1].flags & scene::kUnlit) == 0);
}

TEST(gltf_roughness_mapping) {
    CHECK(gltf_state::roughness_of_shininess(0) == 1.0f);
    for (float s : {1.0f, 4.0f, 8.0f, 16.0f, 24.0f, 48.0f, 128.0f}) {
        const float r = gltf_state::roughness_of_shininess(s);
        CHECK(r > 0 && r < 1);
        CHECK(std::fabs(gltf_state::shininess_of_roughness(r) - s) < 1e-3f * s);
    }
    CHECK(gltf_state::roughness_of_shininess(4) > gltf_state::roughness_of_shininess(16)); // sharper: smoother
    CHECK(course::road_reflectivity(0) == 1 && course::road_reflectivity(0.5f) == 0 && course::road_reflectivity(1) == 0);
    CHECK(course::road_reflectivity(0.25f) == 0.5f);
}

TEST(gltf_layers) {
    const scene::Model a = every_field();
    scene::Model b = every_field();
    b.name = "other";
    b.textures.resize(1);
    for (scene::Mesh& mesh : b.meshes)
        for (scene::Primitive& p : mesh.primitives) p.texture = p.texture > 0 ? 0 : p.texture;
    const Bytes blob = {1, 2, 3, 4, 5};
    const Bytes glb = export_glb_layers({{&a, "scenery"}, {&b, "road_reflection"}}, everything(), {{"slot 32", blob}});
    CHECK((glb_layers(glb) == std::vector<std::string>{"scenery", "road_reflection"}));
    CHECK(model_diff(a, load_glb_model(glb, "scenery")).empty());
    CHECK(model_diff(b, load_glb_model(glb, "road_reflection")).empty());
    const auto blobs = glb_blobs(glb);
    CHECK(blobs.size() == 1 && blobs[0].first == "slot 32" && blobs[0].second == blob);
    // Read in a different order. One failed request must leave the other layers usable.
    const GlbDocument parsed(glb);
    CHECK(parsed.layers() == glb_layers(glb));
    CHECK(model_diff(b, parsed.model("road_reflection")).empty());
    bool missing = false;
    try {
        parsed.model("absent");
    } catch (const FormatError&) {
        missing = true;
    }
    CHECK(missing);
    CHECK(parsed.blobs() == blobs);
    CHECK(model_diff(a, parsed.model("scenery")).empty());
    CHECK(model_diff(b, parsed.model("road_reflection")).empty());
    // load_glb: the scenery layer only, by default.
    GlbOptions o;
    o.reflections = false;
    size_t tris = 0;
    for (const scene::Mesh& m : load_glb(glb, o).meshes) tris += m.indices.size() / 3;
    CHECK(tris == 2 * 8);
    o.layer = "road_reflection";
    CHECK(!load_glb(glb, o).meshes.empty());
}

TEST(gltf_road_reflection_settings_ini) {
    course::RoadReflectionSettings s;
    s.mode = 0x58, s.width = 32, s.height = 48, s.blur = 4, s.tint = {0.5f, 0.25f, 1}, s.gain = 0.9f;
    s.fog_rgb = {0.1f, 0.2f, 0.3f}, s.fog_a = 12.5f, s.fog_b = 0.7f, s.cars = true, s.streaks = true;
    s.streak_rgb = {1, 0.5f, 0.25f}, s.streak_gain = 0.999997437f, s.width_head_on = 0.3f, s.width_side = 0.29f, s.cap = 1, s.length = 1.8f;
    const IniDocument ini = IniDocument::parse(s.to_ini(true));
    const course::RoadReflectionSettings r = course::RoadReflectionSettings::from_ini(*ini.find("road_reflection"));
    CHECK(r.mode == s.mode && r.width == s.width && r.height == s.height && r.blur == s.blur && r.tint == s.tint && r.gain == s.gain);
    CHECK(r.fog_rgb == s.fog_rgb && r.fog_a == s.fog_a && r.fog_b == s.fog_b && r.cars && r.streaks);
    CHECK(r.streak_rgb == s.streak_rgb && r.streak_gain == s.streak_gain && r.width_head_on == s.width_head_on &&
          r.width_side == s.width_side && r.cap == s.cap && r.length == s.length);
    const IniDocument hand = IniDocument::parse("[road_reflection]\nblend = add\nsize = 5000\nblur = 4\ngain = 0.5\n");
    const course::RoadReflectionSettings h = course::RoadReflectionSettings::from_ini(*hand.find("road_reflection"));
    CHECK(h.mode == 0x58 && h.width == 1024 && h.height == 1024 && h.blur == 4 && h.gain == 0.5f);
}

// A smooth road (roughness 0) and a post standing on it: the mask is the road, the mirror the post below it.
TEST(gltf_road_reflection_from_roughness) {
    scene::Model m;
    m.name = "made";
    scene::Mesh road;
    road.name = "road";
    for (auto [x, z] : {std::pair{-10.0f, -10.0f}, {10.0f, -10.0f}, {10.0f, 10.0f}, {-10.0f, 10.0f}})
        road.vertices.push_back(vertex(x, 2, z, 0xFF808080u));
    road.indices = {0, 2, 1, 0, 3, 2};
    road.primitives.push_back({0, 6, -1, scene::kUnlit});
    // (rough: not in the mask, so mirrored; here a corner is a hair above the height field)
    road.primitives.push_back({0, 3, -1, scene::kUnlit});
    m.meshes.push_back(road);
    scene::Mesh post;
    post.name = "post";
    for (auto [x, y, z] : {std::array{0.0f, 2.0f, 0.0f}, {1.0f, 2.0f, 0.0f}, {0.0f, 5.0f, 0.0f}, {0.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}, {0.0f, 0.5f, 1.0f}})
        post.vertices.push_back(vertex(x, y, z, 0xFFFFFFFFu));
    post.indices = {0, 1, 2, 3, 4, 5};
    post.primitives.push_back({0, 6, -1, scene::kUnlit});
    m.meshes.push_back(post);
    std::vector<std::vector<GlbSurface>> rough(2);
    rough[0] = {GlbSurface{0.0f, nullptr}, GlbSurface{0.75f, nullptr}};
    rough[1] = {GlbSurface{1.0f, nullptr}};
    const course::RoadReflectionModels r = course::make_road_reflection(m, rough);
    CHECK(r.mask.meshes.size() == 1);
    CHECK(r.mask.meshes[0].primitives[0].flags & scene::kAlphaOnly);
    CHECK((r.mask.meshes[0].vertices[0].color >> 24) == 255);
    // The mirror: the rough road triangle and the post's first triangle; the second lies below the road.
    size_t tris = 0;
    bool post_mirrored = false;
    for (const scene::Mesh& mesh : r.mirror.meshes) {
        tris += mesh.indices.size() / 3;
        for (const scene::Vertex& v : mesh.vertices) post_mirrored |= v.pos[1] == -1.0f; // (5 m mirrored about 2 m)
    }
    CHECK(tris == 2);
    CHECK(post_mirrored);
    // A roughness texture: each texel's reflectivity in the alpha of the mask's texture.
    auto map = std::make_shared<scene::Texture>(texture("rough", 2, 1, 0));
    map->rgba = std::vector<u32>{0xFF000000u, 0xFF00FF00u}; // green 0: smooth; 255: rough
    rough[0][0] = GlbSurface{1.0f, map};
    const course::RoadReflectionModels t = course::make_road_reflection(m, rough);
    CHECK(t.mask.textures.size() == 1 && (t.mask.textures[0].rgba[0] >> 24) == 255 && (t.mask.textures[0].rgba[1] >> 24) == 0);
    // Nothing smooth: no reflection.
    rough[0][0] = GlbSurface{0.5f, nullptr};
    CHECK(course::make_road_reflection(m, rough).empty());
}

namespace {

// A course's .glb read back: each layer's model as the course file decodes it (its moving parts and color
// animations too), and every other section byte for byte. Prints and counts what differs.
size_t course_glb_failures(const Bytes& data, const GlbDocument& glb, const std::string& path, size_t& layers) {
    const course::CourseFile file = course::CourseFile::parse(data);
    const std::string name = path.substr(path.find_last_of('/') + 1);
    size_t failed = 0;
    for (const course::CourseLayer& l : course::kCourseLayers) {
        const ByteSpan s = file.section(data, l.slot);
        if (s.empty() || !gtm1::Gtm1::is_gtm1(s)) continue;
        course::CourseModelOptions o;
        o.scenery = l.slot == course::kSlotScenery, o.scenery2 = l.slot == course::kSlotScenery2;
        o.course_line = l.slot == course::kSlotCourseLine, o.backdrop = l.slot == course::kSlotBackdrop;
        o.sky = l.slot == course::kSlotSky, o.sky_low = l.slot == course::kSlotSky2, o.sky_object = l.slot == course::kSlotSkyObject;
        o.road_reflection = l.slot == 9, o.road_reflection_mask = l.slot == 13;
        o.reflections = o.frame_alpha = true;
        std::vector<gtm1::ClutSet> cluts, cluts_back;
        std::vector<gtm1::AnimatedNodes> animated;
        const scene::Model want = course::build_course_model(data, o, name, &cluts, &animated);
        gtm1::MovingParts moving_back;
        std::string d = model_diff(want, glb.model(l.name, 8192, nullptr, &moving_back, &cluts_back));
        if (d.empty()) d = moving_diff(animated.empty() ? gtm1::MovingParts{} : animated[0].moving_parts(), moving_back);
        if (d.empty() && !animated.empty()) { // (and as the game's node runs draw them)
            gtm1::AnimatedNodes& a = animated[0];
            a.reset(), moving_back.reset();
            for (float dt : {0.37f, 4.9f}) {
                a.update(dt), moving_back.update(dt);
                scene::Model x, y;
                x.meshes = a.meshes(), y.meshes = moving_back.meshes();
                if (d.empty()) d = model_diff(x, y);
            }
        }
        if (d.empty()) d = clut_diff(cluts, cluts_back);
        ++layers;
        if (!d.empty()) {
            std::printf("  %s %s: %s\n", path.c_str(), l.name, d.c_str());
            ++failed;
        }
    }
    size_t sections = 0;
    for (const auto& [blob, bytes] : glb.blobs()) {
        const int slot = std::atoi(blob.c_str() + 5);
        const ByteSpan s = file.section(data, slot);
        if (!(bytes == Bytes(s.begin(), s.end()))) std::printf("  %s %s differs\n", path.c_str(), blob.c_str()), ++failed;
        ++sections;
    }
    if (sections == 0) std::printf("  %s: no other sections\n", path.c_str()), ++failed;
    return failed;
}

} // namespace

// Every course on the disc, exported whole and read back: each layer's model as the course file decodes it, every
// other section byte for byte, the road layer, and the road reflection's layers and settings.
TEST(gltf_course_round_trip_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t courses = 0, layers = 0, failed = 0;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        course::CourseFile file;
        try {
            file = course::CourseFile::parse(data);
        } catch (const std::exception&) {
            continue;
        }
        if (!gtm1::Gtm1::is_gtm1(file.section(data, course::kSlotScenery))) continue;
        const std::string name = e.path.substr(e.path.find_last_of('/') + 1);
        std::string ini;
        const Bytes glb = course::export_course_glb(data, name, &ini);
        ++courses;
        // Every custom property one a 3D program keeps (Blender: docs/formats/gltf.md "Through Blender").
        for (const std::string& p : glb_extras_problems(glb)) std::printf("  %s: %s\n", e.path.c_str(), p.c_str()), ++failed;
        const GlbDocument parsed(glb);
        failed += course_glb_failures(data, parsed, e.path, layers);
        // The road layer read back into the road section: the section as it is.
        const ByteSpan road = file.section(data, course::kSlotRoad);
        if (has_magic(road, "GTRW") && course::gtrw_from_glb(parsed, road) != Bytes(road.begin(), road.end()))
            std::printf("  %s: the road layer reads back different\n", e.path.c_str()), ++failed;
        // The road reflection: the file's own layers, and its settings as Env0 holds them.
        if (!ini.empty()) {
            const course::RoadReflectionModels r = course::glb_road_reflection(parsed);
            CHECK(!r.empty());
            const IniDocument doc = IniDocument::parse(ini);
            const course::RoadReflectionSettings a = course::RoadReflectionSettings::from_ini(*doc.find("road_reflection"));
            const course::RoadReflectionSettings b = course::RoadReflectionSettings::from_env0(file.section(data, course::kSlotEnv));
            CHECK(a.mode == b.mode && a.width == b.width && a.height == b.height && a.blur == b.blur && a.fog_rgb == b.fog_rgb &&
                  a.fog_a == b.fog_a && a.fog_b == b.fog_b && a.cars == b.cars && a.streaks == b.streaks &&
                  a.streak_rgb == b.streak_rgb && a.streak_gain == b.streak_gain && a.width_head_on == b.width_head_on &&
                  a.width_side == b.width_side && a.cap == b.cap && a.length == b.length);
        }
    }
    std::printf("  %zu courses, %zu layers\n", courses, layers);
    CHECK(courses > 20);
    CHECK(failed == 0);
}

namespace {

// A spin, a flip-book, a wave and a fixed draw, one node.
gtm1::MovingParts test_moving_parts() {
    gtm1::MovingParts mp;
    mp.animators = {{3, 90.0f, 30.0f, 0, 0}, {5, 10.0f, 3.0f, 2, 6}, {7, 0.5f, 0.1f, 0, 0}};
    auto piece = [](float x, float lift) {
        gtm1::MovingParts::Piece p;
        for (int k = 0; k < 3; ++k) {
            scene::Vertex v;
            v.pos[0] = x + float(k), v.pos[1] = float(k == 1), v.pos[2] = 0.5f * float(k);
            v.normal[1] = 1;
            v.uv[0] = 0.25f * float(k);
            v.color = 0xFF404040u + u32(k);
            p.key0.push_back(v);
            v.pos[1] += lift;
            v.color += 0x10;
            p.key1.push_back(v);
        }
        p.indices = {0, 1, 2};
        p.primitives.push_back({0, 3, -1, scene::kUnlit | scene::kDoubleSided});
        return p;
    };
    gtm1::MovingParts::Node n;
    n.node = 4;
    gtm1::MovingParts::Draw spin;
    spin.animator = 0, spin.has_matrix = true;
    spin.matrix[12] = 5, spin.matrix[13] = 1;
    spin.pieces.push_back(piece(0, 0));
    gtm1::MovingParts::Draw flip;
    flip.animator = 1, flip.base = 2;
    for (int c = 0; c < 4; ++c) flip.pieces.push_back(piece(10 + float(c), 0));
    gtm1::MovingParts::Draw wave;
    wave.animator = 2, wave.has_matrix = true;
    wave.matrix[14] = -3;
    for (int c = 0; c < 3; ++c) wave.pieces.push_back(piece(20 + float(c), 1.0f + float(c)));
    gtm1::MovingParts::Draw fixed;
    fixed.morph = 0.25f;
    fixed.pieces.push_back(piece(30, 2));
    n.draws = {spin, flip, wave, fixed};
    mp.nodes.push_back(n);
    mp.reset();
    return mp;
}

Bytes export_moving(const gtm1::MovingParts& mp) {
    scene::Model m;
    m.name = "test";
    GlbExportOptions eo;
    eo.lod = -1, eo.passes = true;
    return export_glb_layers({{&m, "scenery", &mp, nullptr}}, eo);
}

} // namespace

namespace {

// `glb` with its JSON changed by `edit` (the binary chunk as it is).
Bytes glb_with_json(const Bytes& glb, const std::function<void(json::Value&)>& edit) {
    json::Value doc = json::Value::parse(json_of(glb));
    edit(doc);
    const size_t bin_at = 20 + rd32(glb, 12);
    std::string js = doc.dump();
    while (js.size() % 4) js += ' ';
    Bytes out;
    auto u32le = [&](u32 v) {
        for (int k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
    };
    const Bytes bin(glb.begin() + long(bin_at), glb.end());
    u32le(0x46546C67), u32le(2), u32le(u32(12 + 8 + js.size() + bin.size()));
    u32le(u32(js.size())), u32le(0x4E4F534A);
    out.insert(out.end(), js.begin(), js.end());
    out.insert(out.end(), bin.begin(), bin.end());
    return out;
}

} // namespace

// What a 3D program's custom properties cannot hold: none in what the exporter writes, each kind found when there.
TEST(gltf_extras_blender_safe) {
    const Bytes glb = export_moving(test_moving_parts());
    for (const std::string& p : glb_extras_problems(glb)) std::printf("  %s\n", p.c_str());
    CHECK(glb_extras_problems(glb).empty());
    const scene::Model a = every_field();
    CHECK(glb_extras_problems(export_glb(a, everything())).empty());
    const Bytes bad = glb_with_json(glb, [](json::Value& doc) {
        json::Value* x = doc.member("nodes")->item(0)->member("extras")->member("gt3r");
        json::Value mixed, nulls;
        mixed.push(json::Value::of_number(10)), mixed.push(json::Value::of_string("AA==")), mixed.push(json::Value::of_number(2));
        nulls.push(json::Value::of_number(1)), nulls.push(json::Value());
        x->set("mixed", mixed);
        x->set("nulls", nulls);
        x->set("big", json::Value::of_number(4294967295.0));
        x->set(std::string(64, 'k'), json::Value::of_number(1));
        json::Value lists, inner;
        inner.push(json::Value::of_number(1)), inner.push(json::Value::of_number(2.5)); // (numbers of both kinds: fine)
        lists.push(inner), lists.push(inner);
        x->set("lists", lists);
    });
    const std::vector<std::string> found = glb_extras_problems(bad);
    for (const std::string& p : found) std::printf("  %s\n", p.c_str());
    CHECK(found.size() == 4);
}

// A "gt3r" a 3D program wrote back as text (it could not keep it as data): refused, naming the object.
TEST(gltf_extras_as_text_refused) {
    const Bytes glb = export_moving(test_moving_parts());
    const Bytes text = glb_with_json(glb, [](json::Value& doc) {
        json::Value* n = doc.member("nodes")->item(0);
        const std::string was = (*n)["extras"]["gt3r"].dump();
        n->member("extras")->set("gt3r", json::Value::of_string(was));
    });
    bool refused = false;
    try {
        (void)glb_layers(text);
    } catch (const FormatError& e) {
        refused = std::string(e.what()).find("custom property") != std::string::npos;
        std::printf("  %s\n", e.what());
    }
    CHECK(refused);
}

// What a 3D program can lose of a course .glb, on Trial Mountain: refused when it is lost, not a course without it.
// And the forms of older files read as the new ones.
TEST(course_glb_losses_refused_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = nullptr;
    for (const Volume::Entry& x : disc->volume().entries())
        if (x.path.size() > 8 && x.path.compare(x.path.size() - 8, 8, "/trialmt") == 0 && x.path.rfind("courses/", 0) == 0) e = &x;
    CHECK(e != nullptr);
    if (!e) return;
    const Bytes data = disc->volume().read(*e);
    const Bytes glb = course::export_course_glb(data, "trialmt");
    const std::array<Bytes, course::kSlotCount> want = course::course_sections_from_glb(glb);
    auto refusal = [](const Bytes& file) -> std::string {
        try {
            (void)course::course_sections_from_glb(file);
        } catch (const FormatError& x) {
            return x.what();
        }
        return {};
    };
    auto node_named = [](json::Value& doc, const std::string& name) -> json::Value* {
        for (size_t i = 0; i < doc["nodes"].size(); ++i)
            if (doc["nodes"][i]["name"].string() == name) return doc.member("nodes")->item(i);
        return nullptr;
    };
    // The scenery's root custom properties as text: refused, naming it.
    std::string why = refusal(glb_with_json(glb, [&](json::Value& doc) {
        json::Value* n = node_named(doc, "scenery");
        n->member("extras")->set("gt3r", json::Value::of_string((*n)["extras"]["gt3r"].dump()));
    }));
    std::printf("  text: %s\n", why.c_str());
    CHECK(why.find("node \"scenery\"") != std::string::npos);
    // The scenery layer gone (its root no longer one): refused, for its visibility lists.
    why = refusal(glb_with_json(glb, [&](json::Value& doc) { node_named(doc, "scenery")->member("extras")->member("gt3r")->erase("layer"); }));
    std::printf("  no scenery: %s\n", why.c_str());
    CHECK(why.find("no layer \"scenery\"") != std::string::npos);
    // Every line of the layout gone (exported without loose edges): refused, naming the setting; one wall gone: an edit.
    auto without_lines = [&](const std::function<bool(const std::string&)>& which) {
        return glb_with_json(glb, [&](json::Value& doc) {
            for (size_t i = 0; i < doc["nodes"].size(); ++i) {
                json::Value* n = doc.member("nodes")->item(i);
                if (!n->has("mesh") || !which((*n)["name"].string())) continue;
                const json::Value& mesh = doc["meshes"][size_t((*n)["mesh"].integer())];
                if (mesh["primitives"].size() && mesh["primitives"][0]["mode"].integer(4) == 1) n->erase("mesh");
            }
        });
    };
    why = refusal(without_lines([](const std::string&) { return true; }));
    std::printf("  no lines: %s\n", why.c_str());
    CHECK(why.find("Loose Edges") != std::string::npos);
    CHECK(refusal(without_lines([](const std::string& n) { return n == "wall 0"; })).empty());
    // Older files: the moving parts' program ops as [code, operands, skip], the frame buffer masks as numbers.
    const Bytes old = glb_with_json(glb, [&](json::Value& doc) {
        for (size_t i = 0; i < doc["nodes"].size(); ++i) {
            json::Value* mv = doc.member("nodes")->item(i)->member("extras");
            mv = mv ? mv->member("gt3r") : nullptr;
            mv = mv ? mv->member("native") : nullptr;
            mv = mv ? mv->member("moving") : nullptr;
            if (!mv) continue;
            for (size_t k = 0; k < (*mv)["nodes"].size(); ++k) {
                json::Value* prog = mv->member("nodes")->item(k)->member("program");
                for (size_t j = 0; j < prog->size(); ++j) {
                    json::Value* op = prog->item(j);
                    json::Value a;
                    a.push((*op)["code"]), a.push((*op)["operands"]), a.push((*op)["skipTo"]);
                    *op = a;
                }
            }
        }
        for (size_t i = 0; i < doc["materials"].size(); ++i) {
            json::Value* x = doc.member("materials")->item(i)->member("extras");
            x = x ? x->member("gt3r") : nullptr;
            x = x ? x->member("native") : nullptr;
            if (x && x->has("fbMask")) x->set("fbMask", json::Value::of_number(double(std::strtoul((*x)["fbMask"].string().c_str(), nullptr, 16))));
        }
    });
    CHECK(old != glb);
    CHECK(course::course_sections_from_glb(old) == want);
}

TEST(gltf_moving_parts_round_trip) {
    const gtm1::MovingParts mp = test_moving_parts();
    const Bytes glb = export_moving(mp);
    gtm1::MovingParts back;
    const scene::Model m = load_glb_model(glb, "scenery", 8192, nullptr, &back);
    CHECK(m.meshes.empty());
    const std::string d = moving_diff(mp, back);
    if (!d.empty()) std::printf("  %s\n", d.c_str());
    CHECK(d.empty());
    // Exported twice, the file is the same.
    CHECK(export_moving(back) == glb);
    // Without asking for them: the parts as they stand at the start.
    const scene::Model with = load_glb_model(glb, "scenery");
    CHECK(with.meshes.size() == 1 && with.meshes[0].node == 4);
}

// The glTF animations a 3D program plays: each part where the player has it.
TEST(gltf_moving_parts_playback) {
    gtm1::MovingParts mp = test_moving_parts();
    const Bytes glb = export_moving(mp);
    const json::Value doc = json::Value::parse(json_of(glb));
    const u32 json_len = rd32(glb, 12);
    const u8* bin = glb.data() + 20 + json_len + 8;
    auto floats = [&](int accessor) {
        const json::Value& a = doc["accessors"][size_t(accessor)];
        const json::Value& v = doc["bufferViews"][size_t(a["bufferView"].integer())];
        const size_t comps = a["type"].string() == "VEC4" ? 4 : a["type"].string() == "VEC3" ? 3 : a["type"].string() == "VEC2" ? 2 : 1;
        std::vector<float> out(size_t(a["count"].integer()) * comps);
        std::memcpy(out.data(), bin + v["byteOffset"].integer(), out.size() * 4);
        return out;
    };
    // A channel's value at `t` (STEP, or LINEAR: quaternions by slerp).
    auto sample = [&](int node, const std::string& path, float t, std::vector<float> fallback) {
        for (const json::Value& an : doc["animations"].items())
            for (const json::Value& ch : an["channels"].items()) {
                if (ch["target"]["node"].integer() != node || ch["target"]["path"].string() != path) continue;
                const json::Value& sm = an["samplers"][size_t(ch["sampler"].integer())];
                const std::vector<float> in = floats(sm["input"].integer()), out = floats(sm["output"].integer());
                const size_t comps = out.size() / in.size();
                size_t k = 0;
                while (k + 1 < in.size() && in[k + 1] <= t) ++k;
                std::vector<float> v(out.begin() + std::ptrdiff_t(k * comps), out.begin() + std::ptrdiff_t((k + 1) * comps));
                if (sm["interpolation"].string() == "LINEAR" && k + 1 < in.size()) {
                    const float u = (t - in[k]) / (in[k + 1] - in[k]);
                    const float* b = &out[(k + 1) * comps];
                    if (comps == 4) {
                        float dot = 0;
                        for (int c = 0; c < 4; ++c) dot += v[size_t(c)] * b[c];
                        const float th = std::acos(std::clamp(dot, -1.0f, 1.0f));
                        const float wa = th > 1e-5f ? std::sin((1 - u) * th) / std::sin(th) : 1 - u;
                        const float wb = th > 1e-5f ? std::sin(u * th) / std::sin(th) : u;
                        for (int c = 0; c < 4; ++c) v[size_t(c)] = wa * v[size_t(c)] + wb * b[c];
                    } else {
                        for (size_t c = 0; c < comps; ++c) v[c] += (b[c] - v[c]) * u;
                    }
                }
                return v;
            }
        return fallback;
    };
    auto node_named = [&](const std::string& name) {
        for (size_t i = 0; i < doc["nodes"].size(); ++i)
            if (doc["nodes"][i]["name"].string() == name) return int(i);
        return -1;
    };
    const int turn = node_named("node4 draw 0 turn");
    CHECK(turn >= 0);
    CHECK(doc["animations"].size() == 1); // (one: a 3D program plays one at a time)
    mp.reset();
    float now = 0;
    for (float t : {0.13f, 0.91f, 1.72f, 3.33f}) {
        while (now + 1 / 120.0f < t) mp.update(1 / 60.0f), now += 1 / 60.0f;
        const std::vector<scene::Mesh> drawn = mp.meshes();
        CHECK(drawn.size() == 1);
        // The spin: the piece's first vertex turned and placed (glTF's axes).
        const std::vector<float> q = sample(turn, "rotation", now, {0, 0, 0, 1});
        const float x = q[0], y = q[1], z = q[2], w = q[3];
        const float p[3] = {-0.0f, 0.0f, -0.0f}; // (the piece's vertex 0 in glTF's axes)
        const float r[3] = {(1 - 2 * (y * y + z * z)) * p[0] + 2 * (x * y - z * w) * p[1] + 2 * (x * z + y * w) * p[2],
                            2 * (x * y + z * w) * p[0] + (1 - 2 * (x * x + z * z)) * p[1] + 2 * (y * z - x * w) * p[2],
                            2 * (x * z - y * w) * p[0] + 2 * (y * z + x * w) * p[1] + (1 - 2 * (x * x + y * y)) * p[2]};
        const scene::Vertex& v0 = drawn[0].vertices[0];
        CHECK(std::fabs(r[0] - 5 - -v0.pos[0]) < 1e-3f && std::fabs(r[1] + 1 - v0.pos[1]) < 1e-3f && std::fabs(r[2] - -v0.pos[2]) < 1e-3f);
        // ...and a vertex off the axis.
        const scene::Vertex& v2 = drawn[0].vertices[2];
        const float p2[3] = {-2.0f, 0.0f, -1.0f};
        const float r2[3] = {(1 - 2 * (y * y + z * z)) * p2[0] + 2 * (x * y - z * w) * p2[1] + 2 * (x * z + y * w) * p2[2],
                             2 * (x * y + z * w) * p2[0] + (1 - 2 * (x * x + z * z)) * p2[1] + 2 * (y * z - x * w) * p2[2],
                             2 * (x * z - y * w) * p2[0] + 2 * (y * z + x * w) * p2[1] + (1 - 2 * (x * x + y * y)) * p2[2]};
        CHECK(std::fabs(r2[0] - 5 - -v2.pos[0]) < 1e-2f && std::fabs(r2[2] - -v2.pos[2]) < 1e-2f);
        // The flip-book: the chunk shown.
        const u32 chunk = mp.state().outputs[1];
        int shown = -1, count = 0;
        for (int c = 0; c < 4; ++c) {
            const int n = node_named("node4 draw 1 chunk " + std::to_string(c));
            const json::Value& sc = doc["nodes"][size_t(n)]["scale"];
            const std::vector<float> s = sample(n, "scale", now, {float(sc[0].number(1)), 1, 1});
            if (s[0] != 0) shown = c, ++count;
        }
        CHECK(count == 1 && shown == int(chunk) - 2);
        // The wave: the chunk shown and its weight.
        const float phase = [&] { float f; std::memcpy(&f, &mp.state().outputs[2], 4); return f; }();
        const int k = std::min(int(phase * 3), 2);
        const float weight = phase * 3 - float(k);
        int wshown = -1;
        float wweight = -1;
        for (int c = 0; c < 3; ++c) {
            const int n = node_named("node4 draw 2 chunk " + std::to_string(c));
            const json::Value& sc = doc["nodes"][size_t(n)]["scale"];
            if (sample(n, "scale", now, {float(sc[0].number(1)), 1, 1})[0] != 0)
                wshown = c, wweight = sample(n, "weights", now, {float(doc["nodes"][size_t(n)]["weights"][0].number(0))})[0];
        }
        CHECK(wshown == k);
        CHECK(std::fabs(wweight - weight) < 1e-3f);
    }
}

// The animation made twice as long in a 3D program: every animator at half its speed.
TEST(gltf_moving_parts_speed_edit) {
    const gtm1::MovingParts mp = test_moving_parts();
    Bytes glb = export_moving(mp);
    const u32 json_len = rd32(glb, 12);
    std::string js(glb.begin() + 20, glb.begin() + 20 + json_len);
    const std::string from = "\"max\":[4]", to = "\"max\":[8]"; // (every key time's end: the longest cycle, 4 s)
    size_t edits = 0;
    for (size_t at = js.find(from); at != std::string::npos; at = js.find(from, at + 1), ++edits)
        std::memcpy(glb.data() + 20 + at, to.data(), to.size());
    CHECK(edits > 3);
    gtm1::MovingParts back;
    load_glb_model(glb, "scenery", 8192, nullptr, &back);
    CHECK(back.animators.size() == 3 && back.animators[0].speed == 45.0f && back.animators[1].speed == 5.0f &&
          back.animators[2].speed == 0.25f);
    // As written: the speeds as they are.
    gtm1::MovingParts same;
    load_glb_model(export_moving(mp), "scenery", 8192, nullptr, &same);
    CHECK(same.animators == mp.animators);
}

// A texture whose palette entries 1 and 2 an animation fades between two pairs of colors.
TEST(gltf_color_animations_round_trip) {
    Tex1::ClutAnimation a;
    a.group = 1, a.mode = 1, a.words = 2, a.target = 0x40;
    a.frames = {{0.5f, 0}, {-0.25f, 1}, {1.0f, 2}};
    a.colours = {0x80102030u, 0x40506070u, 0x00FF0000u, 0x8000FF00u, 0x11223344u, 0x55667788u};
    ClutTextures::Record r;
    r.index = 1, r.width = 4, r.height = 2, r.tcc = true, r.cpsm = 0;
    r.texels = {0, 1, 2, 1, 0, 0, 2, 2};
    for (u32 i = 0; i < 256; ++i) r.palette[i] = 0xFF000000u | i, r.source[i] = -1;
    r.source[1] = 0, r.source[2] = 1;
    std::vector<gtm1::ClutSet> sets;
    sets.push_back({3, ClutTextures({a}, {r})});
    scene::Model m;
    m.name = "test";
    m.textures.resize(5);
    for (scene::Texture& t : m.textures) t.width = 4, t.height = 2, t.rgba = std::vector<u32>(8, 0xFF808080u);
    GlbExportOptions eo;
    eo.lod = -1, eo.passes = true;
    const Bytes glb = export_glb_layers({{&m, "scenery", nullptr, &sets}}, eo);
    std::vector<gtm1::ClutSet> back;
    const scene::Model mb = load_glb_model(glb, "scenery", 8192, nullptr, nullptr, &back);
    CHECK(mb.textures.size() == 5); // (the pictures are not the model's)
    const std::string d = clut_diff(sets, back);
    if (!d.empty()) std::printf("  %s\n", d.c_str());
    CHECK(d.empty());
    // The picture: a row per frame, as stored.
    CHECK(json_of(glb).find("\"colorSets\"") != std::string::npos);
    // load_glb (a mod's scenery) leaves the pictures out.
    GlbOptions go;
    go.layer = "scenery";
    bool threw = false;
    try {
        load_glb(glb, go);
    } catch (const FormatError&) {
        threw = true; // (no triangles: the pictures are not loaded as surfaces)
    }
    CHECK(threw);
}
