// glTF export and import: every field of a model comes back as it was (load_glb_model), the draw state load_glb
// reads from exported materials, whole courses as layered files, and the road reflection of glTF courses.
// Synthetic data, plus every course on the disc.

#include "test_framework.h"

#include "formats/course/course_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_model.h"
#include "formats/json.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "formats/model/gltf_state.h"
#include "formats/model/gtm1.h"

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>

using namespace gt3r;

namespace {

bool same(const float* a, const float* b, int n) { return std::memcmp(a, b, sizeof(float) * size_t(n)) == 0; }

// What differs between two primitives' draw state (empty: nothing).
std::string state_diff(const scene::Primitive& a, const scene::Primitive& b) {
    std::string d;
    if (a.flags != b.flags) d += " flags";
    if (a.alpha_ref != b.alpha_ref) d += " alpha_ref";
    const scene::Material &x = a.material, &y = b.material;
    if (x.valid != y.valid) d += " material.valid";
    if (x.valid && y.valid &&
        (!same(x.ambient, y.ambient, 3) || !same(x.diffuse, y.diffuse, 3) || !same(x.specular, y.specular, 3) ||
         !same(x.emission, y.emission, 3) || !same(x.lamp_emission, y.lamp_emission, 3) || x.shininess != y.shininess ||
         x.scale != y.scale || x.specular_local != y.specular_local))
        d += " material";
    if (a.env_rows != b.env_rows || !same(a.env_c0, b.env_c0, 3) || !same(a.env_c1, b.env_c1, 3) || a.env_kind != b.env_kind ||
        a.env_point != b.env_point || !same(a.env_point_pos, b.env_point_pos, 3) || !same(a.env_alpha, b.env_alpha, 2))
        d += " environment";
    if (a.under_ref != b.under_ref || a.under_alpha != b.under_alpha) d += " under";
    if (!same(a.uv_region, b.uv_region, 4)) d += " uv_region";
    if (a.fog_own != b.fog_own || (a.fog_own && !same(a.fog_rgb, b.fog_rgb, 3))) d += " fog";
    return d;
}

// What differs between a model and the one read back from its export (empty: nothing). The meshes compared are
// those export_glb writes (a primitive of a triangle or more); with `all_prims`, every such primitive.
std::string model_diff(const scene::Model& a, const scene::Model& b) {
    char buf[256];
    if (a.textures.size() != b.textures.size()) {
        std::snprintf(buf, sizeof buf, "textures %zu / %zu", a.textures.size(), b.textures.size());
        return buf;
    }
    for (size_t i = 0; i < a.textures.size(); ++i) {
        const scene::Texture &x = a.textures[i], &y = b.textures[i];
        const bool empty = x.width == 0 || x.height == 0 || x.rgba.size() < size_t(x.width) * x.height;
        if (x.name != y.name || x.clamp_u != y.clamp_u || x.clamp_v != y.clamp_v || x.nearest != y.nearest || x.no_mips != y.no_mips ||
            (!empty && (x.width != y.width || x.height != y.height || !(x.rgba == y.rgba)))) {
            std::snprintf(buf, sizeof buf, "texture %zu (%s)", i, x.name.c_str());
            return buf;
        }
    }
    std::vector<const scene::Mesh*> meshes;
    for (const scene::Mesh& m : a.meshes) {
        bool any = false;
        for (const scene::Primitive& p : m.primitives) any |= p.index_count >= 3;
        if (any && !m.vertices.empty()) meshes.push_back(&m);
    }
    if (meshes.size() != b.meshes.size()) {
        std::snprintf(buf, sizeof buf, "meshes %zu / %zu", meshes.size(), b.meshes.size());
        return buf;
    }
    for (size_t i = 0; i < meshes.size(); ++i) {
        const scene::Mesh &x = *meshes[i], &y = b.meshes[i];
        std::string where = "mesh " + std::to_string(i) + " (" + x.name + ")";
        if (x.name != y.name || x.lod != y.lod || x.node != y.node || x.transform != y.transform) return where + " header";
        if (x.vertices.size() != y.vertices.size()) return where + " vertex count";
        for (size_t k = 0; k < x.vertices.size(); ++k) {
            const scene::Vertex &u = x.vertices[k], &v = y.vertices[k];
            if (!same(u.pos, v.pos, 3) || !same(u.uv, v.uv, 2) || u.color != v.color) return where + " vertex " + std::to_string(k);
            if (!same(u.normal, v.normal, 3)) return where + " normal " + std::to_string(k);
        }
        std::vector<const scene::Primitive*> prims;
        for (const scene::Primitive& p : x.primitives)
            if (p.index_count >= 3) prims.push_back(&p);
        if (prims.size() != y.primitives.size()) return where + " primitive count";
        for (size_t k = 0; k < prims.size(); ++k) {
            const scene::Primitive &p = *prims[k], &q = y.primitives[k];
            const std::string pw = where + " primitive " + std::to_string(k);
            if (p.index_count != q.index_count || p.texture != q.texture) return pw + " texture / count";
            if (!std::equal(x.indices.begin() + p.first_index, x.indices.begin() + p.first_index + p.index_count,
                            y.indices.begin() + q.first_index))
                return pw + " indices";
            if (const std::string d = state_diff(p, q); !d.empty()) return pw + ":" + d;
        }
    }
    return {};
}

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
    road.primitives.push_back({0, 3, -1, scene::kUnlit}); // (rough: neither mask nor... mirrored)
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

// Every course on the disc, exported whole and read back: each layer's model as the course file decodes it, every
// other section byte for byte, and the road reflection's layers and settings.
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
        for (const course::CourseLayer& l : course::kCourseLayers) {
            const ByteSpan s = file.section(data, l.slot);
            if (s.empty() || !gtm1::Gtm1::is_gtm1(s)) continue;
            course::CourseModelOptions o;
            o.scenery = l.slot == course::kSlotScenery, o.scenery2 = l.slot == course::kSlotScenery2;
            o.course_line = l.slot == course::kSlotCourseLine, o.backdrop = l.slot == course::kSlotBackdrop;
            o.sky = l.slot == course::kSlotSky, o.sky_low = l.slot == course::kSlotSky2, o.sky_object = l.slot == course::kSlotSkyObject;
            o.road_reflection = l.slot == 9, o.road_reflection_mask = l.slot == 13;
            o.reflections = o.frame_alpha = true;
            const scene::Model want = course::build_course_model(data, o, name);
            const std::string d = model_diff(want, load_glb_model(glb, l.name));
            ++layers;
            if (!d.empty()) {
                std::printf("  %s %s: %s\n", e.path.c_str(), l.name, d.c_str());
                ++failed;
            }
        }
        size_t sections = 0;
        for (const auto& [blob, bytes] : glb_blobs(glb)) {
            const int slot = std::atoi(blob.c_str() + 5);
            const ByteSpan s = file.section(data, slot);
            if (!(bytes == Bytes(s.begin(), s.end()))) std::printf("  %s %s differs\n", e.path.c_str(), blob.c_str()), ++failed;
            ++sections;
        }
        CHECK(sections > 0);
        // The road reflection: the file's own layers, and its settings as Env0 holds them.
        if (!ini.empty()) {
            const course::RoadReflectionModels r = course::glb_road_reflection(glb);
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
