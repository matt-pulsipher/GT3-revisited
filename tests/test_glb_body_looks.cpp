// A car body made in a 3D program (a plain glTF: no "gt3r" draw state, materials known by their names) is lit and
// reflects like the disc's own cars. GlbRoleLooks' defaults are the states the disc's cars most often have for each
// kind of surface, measured here over every car model and each of its paints' material sets; and a disc car exported,
// stripped to a plain glTF with its materials named by role, loads back lit as the disc draws most of it, in its
// colours (glTF's linear colours shown sRGB-encoded).

#include "test_framework.h"

#include "disc/disc.h"
#include "formats/json.h"
#include "formats/model/car_model.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "formats/model/wheel_spec.h"
#include "game/data/car_database.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <tuple>

using namespace gt3r;

namespace {

// A material's lighting as the VU draws it: ambient, diffuse and specular (hundredths) and the highlight's exponent.
using Lit = std::tuple<int, int, int, int>;

int exponent(float shininess) { return shininess < 6 ? 4 : shininess < 12 ? 8 : 16; } // (view3d.cpp)

Lit lit_of(const scene::Material& m) {
    return {int(std::lround(m.ambient[0] * 100)), int(std::lround(m.diffuse[0] * 100)), int(std::lround(m.specular[0] * 100)),
            exponent(m.shininess)};
}

Lit lit_of(const GlbRoleLook& l) {
    return {int(std::lround(l.ambient * 100)), int(std::lround(l.diffuse * 100)), int(std::lround(l.specular * 100)),
            exponent(l.shininess)};
}

std::string describe(const Lit& l) {
    char b[80];
    std::snprintf(b, sizeof b, "ambient %.2f diffuse %.2f specular %.2f exponent %d", std::get<0>(l) / 100.0,
                  std::get<1>(l) / 100.0, std::get<2>(l) / 100.0, std::get<3>(l));
    return b;
}

// A triangle by its corners after its mesh's transform (millimetres).
using Tri = std::array<long, 9>;

Tri tri_at(const scene::Mesh& mesh, size_t, u32 i) {
    Tri t{};
    const auto& T = mesh.transform;
    for (u32 j = 0; j < 3; ++j) {
        const float* v = mesh.vertices[mesh.indices[i + j]].pos;
        for (size_t a = 0; a < 3; ++a) t[3 * j + a] = std::lround((T[a] * v[0] + T[4 + a] * v[1] + T[8 + a] * v[2] + T[12 + a]) * 1000);
    }
    return t;
}

bool lit_surface(const scene::Primitive& p) {
    return p.index_count && p.material.valid &&
           !(p.flags & (scene::kEnvironmentMap | scene::kDepthOnly | scene::kAlphaOnly | scene::kUnlit | scene::kAdditive));
}

// The disc's surfaces of one model: each lit LOD-0 triangle with its kind and lighting, and the weight of the
// reflection pass over it (vertex colour red; -1: none).
struct Surface {
    enum Kind { Paint, Glass, Rim, Other } kind;
    Lit lit;
    int reflection;
    std::array<float, 3> emission, lamp_emission;
    u32 color; // the first corner's vertex colour
};

std::map<Tri, Surface> surfaces(const scene::Model& m) {
    std::map<Tri, int> env; // non-glass and glass passes alike: by the triangle they cover
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const scene::Mesh& mesh = m.meshes[mi];
        if (mesh.lod > 0) continue;
        for (const scene::Primitive& p : mesh.primitives)
            if ((p.flags & scene::kEnvironmentMap) && p.index_count)
                for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3)
                    env[tri_at(mesh, mi, i)] = int(mesh.vertices[mesh.indices[i]].color & 0xFF);
    }
    std::map<Tri, Surface> out;
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const scene::Mesh& mesh = m.meshes[mi];
        if (mesh.lod > 0 || mesh.name.find("tyre") != std::string::npos || mesh.name.find("band") != std::string::npos)
            continue;
        const bool rim = mesh.name.rfind("wheel_", 0) == 0;
        for (const scene::Primitive& p : mesh.primitives) {
            if (!lit_surface(p)) continue;
            for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3) {
                const Tri t = tri_at(mesh, mi, i);
                const auto e = env.find(t);
                const int w = e == env.end() ? -1 : e->second;
                const Surface::Kind kind = rim                        ? Surface::Rim
                                           : (p.flags & scene::kGlass) ? Surface::Glass
                                           : w >= 0                    ? Surface::Paint
                                                                       : Surface::Other;
                const scene::Material& mt = p.material;
                out[t] = {kind, lit_of(mt), w, {mt.emission[0], mt.emission[1], mt.emission[2]},
                          {mt.lamp_emission[0], mt.lamp_emission[1], mt.lamp_emission[2]},
                          mesh.vertices[mesh.indices[i]].color};
            }
        }
    }
    return out;
}

template <class K> K mode(const std::map<K, int>& votes) {
    K best{};
    int n = -1;
    for (const auto& [k, v] : votes)
        if (v > n) best = k, n = v;
    return best;
}

} // namespace

TEST(glb_body_role_looks_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase db;
    CHECK(db.load(vfs));
    // Per kind: each (car model, distinct material set)'s most common state votes once.
    std::map<std::pair<Lit, int>, int> painted, glass, rim;
    std::map<Lit, int> other;
    std::map<int, int> glass_reflection;
    std::map<float, int> lamp, brake;
    std::set<std::string> seen;
    int models = 0;
    for (const data::Car& c : db.cars()) {
        const std::string model = db.model_of(c);
        if (!seen.insert(model).second) continue;
        std::optional<Bytes> file = vfs.read("cars/day/" + model);
        if (!file || file->empty() || !CarFile::is_car(*file)) continue;
        ++models;
        std::set<std::map<Tri, int>> sets; // (the paints' material sets told apart by their lighting)
        for (int paint = 0; paint < 12; ++paint) {
            CarModelOptions opt;
            opt.lod = 0;
            opt.paint = paint;
            opt.resolve_paint = false;
            opt.wheel_spec = wheel_spec_from_database(db, model).value_or(WheelSpec{});
            const std::map<Tri, Surface> s = surfaces(load_car_model(*file, opt, model));
            std::array<std::map<std::pair<Lit, int>, int>, 3> kinds;
            std::map<Lit, int> here_other;
            std::map<int, int> here_glass;
            std::map<float, int> here_lamp, here_brake;
            std::map<Tri, int> sig;
            for (const auto& [t, x] : s) {
                sig[t] = std::get<0>(x.lit) * 1000000 + std::get<1>(x.lit) * 1000 + std::get<2>(x.lit) + std::get<3>(x.lit);
                const float e = std::max({x.emission[0], x.emission[1], x.emission[2]});
                const float le = std::max({x.lamp_emission[0], x.lamp_emission[1], x.lamp_emission[2]});
                if (le > 0) ++here_brake[le];
                else if (e > 0) ++here_lamp[e];
                else if (x.kind == Surface::Paint) ++kinds[0][{x.lit, x.reflection}];
                else if (x.kind == Surface::Glass) ++kinds[1][{x.lit, 0}], ++here_glass[x.reflection];
                else if (x.kind == Surface::Rim && x.reflection >= 0) ++kinds[2][{x.lit, x.reflection}];
                else if (x.kind == Surface::Other) ++here_other[x.lit];
            }
            if (!sets.insert(sig).second) continue;
            if (!kinds[0].empty()) ++painted[mode(kinds[0])];
            if (!kinds[1].empty()) ++glass[mode(kinds[1])], ++glass_reflection[mode(here_glass)];
            if (!kinds[2].empty()) ++rim[mode(kinds[2])];
            if (!here_other.empty()) ++other[mode(here_other)];
            if (!here_lamp.empty()) ++lamp[mode(here_lamp)];
            if (!here_brake.empty()) ++brake[mode(here_brake)];
        }
    }
    const GlbRoleLooks looks;
    auto weight = [](float w) { return int(std::lround(w * 255)); };
    const auto p = mode(painted), g = mode(glass), r = mode(rim);
    const Lit o = mode(other);
    const int gw = mode(glass_reflection);
    const float l = mode(lamp), b = mode(brake);
    std::printf("  %d car models\n  paint: %s, reflection %d / 255\n  glass: %s, reflection %d / 255\n"
                "  reflective rims: %s, reflection %d / 255\n  the rest: %s\n  lamps: emission %.2f; brake lamps %.2f\n",
                models, describe(p.first).c_str(), p.second, describe(g.first).c_str(), gw, describe(r.first).c_str(), r.second,
                describe(o).c_str(), l, b);
    CHECK(models > 200);
    CHECK(p.first == lit_of(looks.paint) && p.second == weight(looks.paint.reflection));
    CHECK(g.first == lit_of(looks.glass) && gw == weight(looks.glass.reflection));
    CHECK(r.first == lit_of(looks.metal) && r.second == weight(looks.metal.reflection));
    CHECK(o == lit_of(looks.plain) && looks.plain.reflection == 0);
    CHECK(l == looks.lamp.emission && b == looks.brake_lamp.emission);
    CHECK(lit_of(looks.lamp) == o && lit_of(looks.brake_lamp) == o);
}

namespace {

float linear_of_shown(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// The file without its draw state: every material's and node's "gt3r" extras gone, the passes (reflections, depth and
// frame-alpha passes) left out, the materials named for their role ("paint" for the ones marked painted, "glass"),
// and the vertex colours turned into glTF's linear ones (as floats).
Bytes plain_gltf(const Bytes& glb) {
    u32 json_len = 0, bin_len = 0;
    std::memcpy(&json_len, glb.data() + 12, 4);
    json::Value doc = json::Value::parse(std::string_view(reinterpret_cast<const char*>(glb.data()) + 20, json_len));
    const size_t bin_at = 20 + json_len;
    std::memcpy(&bin_len, glb.data() + bin_at, 4);
    Bytes bin(glb.begin() + long(bin_at + 8), glb.begin() + long(bin_at + 8 + bin_len));

    std::set<int> passes;
    for (size_t i = 0; i < doc["materials"].size(); ++i) {
        json::Value& m = *doc.member("materials")->item(i);
        std::set<std::string> flags;
        for (const json::Value& f : m["extras"]["gt3r"]["flags"].items()) flags.insert(f.string());
        for (const char* pass : {"environmentMap", "depthOnly", "frameAlphaOnly", "add", "multiplyBehind", "unlit"})
            if (flags.count(pass)) passes.insert(int(i));
        m.erase("extras");
        const std::string role = flags.count("paint") ? "paint" : flags.count("glass") ? "glass" : "part";
        m.set("name", json::Value::of_string(role + "_" + std::to_string(i)));
    }
    for (size_t i = 0; i < doc["nodes"].size(); ++i) doc.member("nodes")->item(i)->erase("extras");
    doc.erase("extras");
    std::map<int, int> linear; // COLOR_0 accessor -> its linear copy
    for (size_t i = 0; i < doc["meshes"].size(); ++i) {
        json::Value& mesh = *doc.member("meshes")->item(i);
        mesh.erase("extras");
        json::Value kept;
        for (const json::Value& prim : mesh["primitives"].items()) {
            if (passes.count(prim["material"].integer(-1))) continue;
            json::Value p = prim;
            p.erase("extras");
            json::Value attrs = p["attributes"];
            for (const char* drop : {"_KEY1_POSITION", "_KEY1_NORMAL", "_KEY1_TEXCOORD_0", "_KEY1_RGB", "_KEY1_ALPHA"}) attrs.erase(drop);
            if (attrs.has("COLOR_0")) {
                const int a = attrs["COLOR_0"].integer();
                if (!linear.count(a)) {
                    const json::Value& acc = doc["accessors"][size_t(a)];
                    const json::Value& view = doc["bufferViews"][size_t(acc["bufferView"].integer())];
                    const size_t n = size_t(acc["count"].integer()), at = size_t(view["byteOffset"].integer() + acc["byteOffset"].integer());
                    std::vector<float> f(n * 4);
                    for (size_t v = 0; v < n * 4; ++v) {
                        const float c = float(bin[at + v]) / 255.0f;
                        f[v] = v % 4 == 3 ? c : linear_of_shown(c);
                    }
                    while (bin.size() % 4) bin.push_back(0);
                    json::Value bv = json::Value::empty_object();
                    bv.set("buffer", json::Value::of_number(0));
                    bv.set("byteOffset", json::Value::of_number(double(bin.size())));
                    bv.set("byteLength", json::Value::of_number(double(f.size() * 4)));
                    const size_t old = bin.size();
                    bin.resize(old + f.size() * 4);
                    std::memcpy(bin.data() + old, f.data(), f.size() * 4);
                    doc.member("bufferViews")->push(bv);
                    json::Value na = json::Value::empty_object();
                    na.set("bufferView", json::Value::of_number(double(doc["bufferViews"].size() - 1)));
                    na.set("componentType", json::Value::of_number(5126));
                    na.set("count", json::Value::of_number(double(n)));
                    na.set("type", json::Value::of_string("VEC4"));
                    doc.member("accessors")->push(na);
                    linear[a] = int(doc["accessors"].size() - 1);
                }
                attrs.set("COLOR_0", json::Value::of_number(linear[a]));
            }
            p.set("attributes", attrs);
            kept.push(p);
        }
        mesh.set("primitives", kept);
    }
    while (bin.size() % 4) bin.push_back(0);
    doc.member("buffers")->item(0)->set("byteLength", json::Value::of_number(double(bin.size())));
    std::string js = doc.dump();
    while (js.size() % 4) js += ' ';
    Bytes out;
    auto u32le = [&](u32 v) {
        for (int k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
    };
    u32le(0x46546C67), u32le(2), u32le(u32(12 + 8 + js.size() + 8 + bin.size()));
    u32le(u32(js.size())), u32le(0x4E4F534A);
    out.insert(out.end(), js.begin(), js.end());
    u32le(u32(bin.size())), u32le(0x004E4942);
    out.insert(out.end(), bin.begin(), bin.end());
    return out;
}

} // namespace

TEST(glb_plain_body_like_disc_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase db;
    CHECK(db.load(vfs));
    std::set<std::string> seen;
    size_t models = 0, checked = 0, body = 0, same_lit = 0, same_reflection = 0, found = 0, same_color = 0;
    for (const data::Car& c : db.cars()) {
        const std::string model = db.model_of(c);
        if (!seen.insert(model).second) continue;
        std::optional<Bytes> file = vfs.read("cars/day/" + model);
        if (!file || file->empty() || !CarFile::is_car(*file)) continue;
        if (models++ % 8 != 0) continue; // (a spread of the disc's cars)
        CarModelOptions opt;
        opt.lod = 0;
        opt.wheel_spec = wheel_spec_from_database(db, model).value_or(WheelSpec{});
        const scene::Model native = load_car_model(*file, opt, model);
        const std::map<Tri, Surface> want = surfaces(native);

        // The body alone, its painted primitives (most of their triangles under a reflection pass) marked, exported
        // standing on the ground and stripped to a plain glTF.
        scene::Model standing = native;
        std::vector<scene::Mesh> meshes;
        for (scene::Mesh& mesh : standing.meshes) {
            if (mesh.lod > 0 || mesh.name.rfind("wheel_", 0) == 0) continue;
            for (scene::Primitive& p : mesh.primitives) {
                if (!lit_surface(p) || (p.flags & scene::kGlass)) continue;
                size_t painted = 0;
                for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3) {
                    const auto it = want.find(tri_at(mesh, 0, i));
                    painted += it != want.end() && it->second.kind == Surface::Paint;
                }
                if (2 * painted > p.index_count / 3) p.flags |= scene::kTintable;
            }
            meshes.push_back(std::move(mesh));
        }
        standing.meshes = std::move(meshes);
        const float frame = body_frame_height(db, c.label);
        stand_on_ground(standing, frame);
        CarModelOptions mo = opt;
        mo.body_mod.glb = std::make_shared<const Bytes>(plain_gltf(export_glb(standing)));
        mo.body_mod.glb_ground = frame;
        const std::map<Tri, Surface> got = surfaces(load_car_model(*file, mo, model));
        ++checked;
        for (const auto& [t, w] : want) {
            if (w.kind == Surface::Rim || std::max({w.emission[0], w.lamp_emission[0]}) > 0) continue;
            ++body;
            const auto it = got.find(t);
            if (it == got.end()) continue;
            ++found;
            same_lit += it->second.lit == w.lit;
            same_reflection += (it->second.reflection >= 0) == (w.reflection >= 0);
            bool close = true;
            for (int k = 0; k < 4; ++k)
                close &= std::abs(int((it->second.color >> (8 * k)) & 0xFF) - int((w.color >> (8 * k)) & 0xFF)) <= 1;
            same_color += close;
        }
    }
    auto pct = [&](size_t n) { return body ? 100.0 * double(n) / double(body) : 0.0; };
    std::printf("  %zu cars: %zu body triangles, %.1f%% found, lit the same %.1f%%, reflecting the same %.1f%%, "
                "vertex colours within 1 / 255 %.1f%%\n",
                checked, body, pct(found), pct(same_lit), pct(same_reflection), pct(same_color));
    CHECK(checked > 20);
    CHECK(pct(found) > 99);      // the body as exported
    CHECK(pct(same_color) > 99); // its colours, through glTF's linear ones
    // Lit as the disc lights it, but for metallic paints' highlight, which a plain file has no way to say: their share
    // depends on the disc's cars (US 1.10 58 %, PAL 48.5 %).
    CHECK(pct(same_lit) > 40);
    CHECK(pct(same_reflection) > 90);
}
