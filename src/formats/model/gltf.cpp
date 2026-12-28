#include "formats/model/gltf.h"

#include "formats/json.h"
#include "formats/model/gltf_state.h"
#include "formats/model/gtm1.h"
#include "formats/model/mesh_simplify.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <optional>
#include <array>
#include <cstdlib>

namespace gt3r {

namespace {

using json::Value;

struct Mat4 {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // column-major
    Mat4 operator*(const Mat4& b) const {
        Mat4 r;
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += m[k * 4 + rr] * b.m[c * 4 + k];
                r.m[c * 4 + rr] = s;
            }
        return r;
    }
    void point(const float* p, float* out) const {
        for (int r = 0; r < 3; ++r) out[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
    }
    void dir(const float* p, float* out) const {
        for (int r = 0; r < 3; ++r) out[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2];
    }
};

Mat4 node_matrix(const Value& n) {
    Mat4 out;
    if (n.has("matrix") && n["matrix"].size() == 16) {
        for (int i = 0; i < 16; ++i) out.m[i] = float(n["matrix"][size_t(i)].number());
        return out;
    }
    float t[3] = {0, 0, 0}, s[3] = {1, 1, 1}, q[4] = {0, 0, 0, 1};
    for (int i = 0; i < 3; ++i) {
        if (n["translation"].size() == 3) t[i] = float(n["translation"][size_t(i)].number());
        if (n["scale"].size() == 3) s[i] = float(n["scale"][size_t(i)].number());
    }
    if (n["rotation"].size() == 4)
        for (int i = 0; i < 4; ++i) q[i] = float(n["rotation"][size_t(i)].number());
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),
                  2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                  2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y)};
    for (int c = 0; c < 3; ++c)
        for (int rr = 0; rr < 3; ++rr) out.m[c * 4 + rr] = r[c * 3 + rr] * s[c];
    out.m[12] = t[0], out.m[13] = t[1], out.m[14] = t[2];
    return out;
}

struct Glb {
    Value doc;
    ByteSpan bin;

    // Element `i` component `c` of an accessor, as float (normalised integers scaled to 0..1).
    struct Accessor {
        const u8* base = nullptr;
        size_t count = 0, stride = 0, comps = 0;
        int ctype = 0;
        bool normalized = false;
        float get(size_t i, size_t c) const {
            if (c >= comps) return 0; // a component the accessor doesn't have (VEC2 positions): past its bytes
            const u8* p = base + i * stride;
            switch (ctype) {
            case 5126: { float f; std::memcpy(&f, p + c * 4, 4); return f; }
            case 5125: { u32 v; std::memcpy(&v, p + c * 4, 4); return float(v); }
            case 5123: { u16 v; std::memcpy(&v, p + c * 2, 2); return normalized ? v / 65535.0f : float(v); }
            case 5121: { u8 v = p[c]; return normalized ? v / 255.0f : float(v); }
            case 5122: { s16 v; std::memcpy(&v, p + c * 2, 2); return normalized ? std::max(v / 32767.0f, -1.0f) : float(v); }
            case 5120: { s8 v = s8(p[c]); return normalized ? std::max(v / 127.0f, -1.0f) : float(v); }
            }
            return 0;
        }
        u32 index(size_t i) const { return u32(get(i, 0)); }
        void read_float3(size_t i, float out[3]) const {
            if (ctype == 5126 && comps >= 3) {
                std::memcpy(out, base + i * stride, 12);
                return;
            }
            out[0] = get(i, 0), out[1] = get(i, 1), out[2] = get(i, 2);
        }
        void read_float2(size_t i, float out[2]) const {
            if (ctype == 5126 && comps >= 2) {
                std::memcpy(out, base + i * stride, 8);
                return;
            }
            out[0] = get(i, 0), out[1] = get(i, 1);
        }
        void read_indices(std::vector<u32>& out) const {
            out.resize(count);
            if (ctype == 5123 && stride == 2) {
                for (size_t i = 0; i < count; ++i) {
                    u16 v;
                    std::memcpy(&v, base + i * 2, 2);
                    out[i] = v;
                }
            } else if (ctype == 5125 && stride == 4) {
                std::memcpy(out.data(), base, count * 4);
            } else if (ctype == 5121 && stride == 1) {
                for (size_t i = 0; i < count; ++i) out[i] = base[i];
            } else {
                for (size_t i = 0; i < count; ++i) out[i] = index(i);
            }
        }
    };

    // A size or offset from the document: whole, non-negative and at most `max` (the file
    // is untrusted: a mod, or a car downloaded from another player).
    static size_t size_of(const Value& v, size_t max, const char* what) {
        double d = v.number();
        if (!std::isfinite(d) || d < 0 || d > double(max) || d != std::floor(d))
            throw FormatError(std::string("glTF: bad ") + what);
        return size_t(d);
    }

    ByteSpan view(int v) const {
        if (v < 0) throw FormatError("glTF: missing buffer view");
        const Value& bv = doc["bufferViews"][size_t(v)];
        if (!bv.is_object()) throw FormatError("glTF: missing buffer view");
        if (bv["buffer"].integer() != 0) throw FormatError("glTF: only the GLB binary buffer is supported");
        size_t off = size_of(bv["byteOffset"], bin.size(), "buffer view offset");
        size_t len = size_of(bv["byteLength"], bin.size() - off, "buffer view length");
        return bin.subspan(off, len);
    }

    Accessor accessor(int a) const {
        const Value& ac = doc["accessors"][size_t(a)];
        if (!ac.is_object()) throw FormatError("glTF: missing accessor");
        if (ac.has("sparse")) throw FormatError("glTF: sparse accessors are not supported");
        static const std::map<std::string, size_t> kComps = {{"SCALAR", 1}, {"VEC2", 2}, {"VEC3", 3}, {"VEC4", 4}};
        Accessor r;
        auto it = kComps.find(ac["type"].string());
        if (it == kComps.end()) throw FormatError("glTF: unsupported accessor type " + ac["type"].string());
        r.comps = it->second;
        r.ctype = ac["componentType"].integer();
        r.normalized = ac["normalized"].boolean();
        size_t csize = r.ctype == 5126 || r.ctype == 5125 ? 4 : r.ctype == 5123 || r.ctype == 5122 ? 2 : 1;
        ByteSpan v = view(ac["bufferView"].integer());
        // Each element takes at least a byte, so a count beyond the view's size is malformed (and
        // would overflow the range check below).
        r.count = size_of(ac["count"], v.size(), "accessor count");
        size_t stride = size_of(doc["bufferViews"][size_t(ac["bufferView"].integer())]["byteStride"], 252, "byte stride");
        r.stride = stride ? stride : csize * r.comps;
        size_t off = size_of(ac["byteOffset"], v.size(), "accessor offset");
        if (r.count && (u64(r.count) - 1) * r.stride + csize * r.comps > u64(v.size() - off))
            throw FormatError("glTF: accessor out of range");
        r.base = v.data() + off;
        return r;
    }
};

// Calls `f(what, extras)` for every `extras` of the file: the root's, each object's in a top-level list ("node
// \"scenery\"", "material 3"...) and each mesh primitive's.
void each_extras(const Value& doc, const std::function<void(const std::string&, const Value&)>& f) {
    if (doc.has("extras")) f("the file", doc["extras"]);
    for (const auto& [list, items] : doc.members()) {
        if (!items.is_array() || list.empty()) continue;
        const std::string kind = list.back() == 's' ? list.substr(0, list.size() - 1) : list; // ("nodes": node)
        for (size_t i = 0; i < items.size(); ++i) {
            const Value& x = items[i];
            const std::string what = kind + (x["name"].is_string() ? " \"" + x["name"].string() + "\"" : " " + std::to_string(i));
            if (x.has("extras")) f(what, x["extras"]);
            if (list == "meshes")
                for (size_t k = 0; k < x["primitives"].size(); ++k)
                    if (x["primitives"][k].has("extras")) f(what + " primitive " + std::to_string(k), x["primitives"][k]["extras"]);
        }
    }
}

Glb parse_glb(ByteSpan d) {
    if (d.size() < 20 || std::memcmp(d.data(), "glTF", 4) != 0) throw FormatError("not a binary glTF (.glb) file");
    if (rd32(d, 4) != 2) throw FormatError("glTF: only version 2 is supported");
    Glb g;
    size_t o = 12;
    while (o + 8 <= d.size()) {
        u32 len = rd32(d, o), type = rd32(d, o + 4);
        if (o + 8 + len > d.size()) throw FormatError("glTF: truncated chunk");
        ByteSpan body = d.subspan(o + 8, len);
        if (type == 0x4E4F534A) g.doc = json::Value::parse(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()));
        else if (type == 0x004E4942) g.bin = body;
        o += 8 + ((len + 3) & ~3u);
    }
    if (!g.doc.is_object()) throw FormatError("glTF: no JSON chunk");
    // The data in "gt3r" written back as text: a 3D program that could not keep it as a custom property (glb_extras_problems).
    each_extras(g.doc, [](const std::string& what, const Value& e) {
        if (e["gt3r"].is_string())
            throw FormatError("glTF: " + what + " has its custom property \"gt3r\" as text, not the data it was exported with "
                              "(the 3D program could not keep it): export the course or model again and redo the edit");
    });
    return g;
}

// A material's draw state as export_glb writes it (gltf_state.h, docs/formats/gltf.md): glTF's own fields win
// over the extras for what they hold (alphaMode, alphaCutoff, doubleSided, KHR_materials_unlit), so an edit in a
// 3D program takes effect. False (and `p` untouched) when the material has no "gt3r" extras.
bool read_state(const Value& mat, scene::Primitive& p, float* texel_scale = nullptr) {
    const Value& x = mat["extras"]["gt3r"];
    if (!x.is_object()) return false;
    u32 flags = 0;
    for (const Value& f : x["flags"].items())
        for (const gltf_state::FlagName& n : gltf_state::kFlagNames)
            if (f.string() == n.name) flags |= n.flag;
    const std::string mode = mat["alphaMode"].string();
    if (mode == "BLEND") {
        if (!(flags & gltf_state::kBlendFlags)) flags |= scene::kAlphaBlend;
    } else {
        flags &= ~gltf_state::kBlendFlags;
        if (mode == "MASK") flags |= scene::kAlphaTest;
        else flags &= ~u32(scene::kAlphaTest);
    }
    flags = mat["doubleSided"].boolean() ? flags | scene::kDoubleSided : flags & ~u32(scene::kDoubleSided);
    flags = mat["extensions"].has("KHR_materials_unlit") ? flags | scene::kUnlit : flags & ~u32(scene::kUnlit);
    p.flags = flags;
    p.alpha_ref = float(x["alphaRef"].number(-1));
    if (mode == "MASK" && mat.has("alphaCutoff")) p.alpha_ref = float(mat["alphaCutoff"].number(0.5));
    else if (mode == "MASK" && !x.has("alphaRef")) p.alpha_ref = 0.5f;
    auto vec = [](const Value& v, float* out, int n) {
        if (v.size() != size_t(n)) return;
        for (int i = 0; i < n; ++i) out[i] = float(v[size_t(i)].number(out[i]));
    };
    p.material = {};
    if (const Value& l = x["lighting"]; l.is_object()) {
        scene::Material& m = p.material;
        m.valid = true;
        vec(l["ambient"], m.ambient, 3), vec(l["diffuse"], m.diffuse, 3), vec(l["specular"], m.specular, 3);
        vec(l["emission"], m.emission, 3), vec(l["lampEmission"], m.lamp_emission, 3);
        m.shininess = float(l["shininess"].number(0));
        m.scale = float(l["scale"].number(1));
        m.specular_local = l["localViewer"].boolean();
    }
    if (const Value& e = x["environment"]; e.is_object()) {
        p.env_kind = u8(std::clamp(e["kind"].integer(0), 0, 255));
        p.env_rows = e["rows"].boolean();
        vec(e["c0"], p.env_c0, 3), vec(e["c1"], p.env_c1, 3), vec(e["alpha"], p.env_alpha, 2);
        if (e["point"].size() == 3) {
            vec(e["point"], p.env_point_pos, 3);
            p.env_point_pos[0] = -p.env_point_pos[0], p.env_point_pos[2] = -p.env_point_pos[2];
        }
        p.env_point = e["pointSet"].boolean();
    }
    if (const Value& u = x["under"]; u.is_object()) p.under_ref = float(u["ref"].number(-1)), p.under_alpha = float(u["alpha"].number(0));
    vec(x["uvRegion"], p.uv_region, 4);
    if (x["fog"].size() == 3) p.fog_own = true, vec(x["fog"], p.fog_rgb, 3);
    if (texel_scale) *texel_scale = float(x["texelScale"].number(1));
    return true;
}

// The texture flags a glTF sampler holds (export_glb writes them: wraps, NEAREST magnification, no mipmaps).
void read_sampler(const Value& s, scene::Texture& t) {
    if (!s.is_object()) return;
    t.clamp_u = s["wrapS"].integer(10497) == 33071;
    t.clamp_v = s["wrapT"].integer(10497) == 33071;
    t.nearest = s["magFilter"].integer(9729) == 9728;
    const int min = s["minFilter"].integer(9987);
    t.no_mips = min == 9728 || min == 9729;
}

// A texture written with its colours times `scale` (gltf_state::kTexelScale) as the model holds it.
void unscale(scene::Texture& t, float scale) {
    if (scale == 1) return;
    std::vector<u32> v(t.rgba.begin(), t.rgba.end());
    for (u32& c : v) {
        u32 o = c & 0xFF000000u;
        for (int k = 0; k < 3; ++k) o |= u32(std::min(255L, std::lround(float((c >> (8 * k)) & 0xFF) / scale))) << (8 * k);
        c = o;
    }
    t.rgba = std::move(v);
}

// The layer a root node holds (export_glb_layers), "" for none.
std::string layer_of(const Value& node) { return node["extras"]["gt3r"]["layer"].string(); }

// A node's name without the number a 3D program gives a second object of it (".001").
std::string plain_name(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot == 0 || name.size() - dot != 4) return name;
    for (size_t i = dot + 1; i < name.size(); ++i)
        if (name[i] < '0' || name[i] > '9') return name;
    return name.substr(0, dot);
}

// Whether a root node was made in a 3D program: no exported data of its own (an exported root that lost its layer is not
// one: taken as made by hand, what the file holds for it would be dropped).
bool made_by_hand(const Value& node) { return !node["extras"].has("gt3r"); }

// The root node of a layer, -1 for none: the one whose extras name it; in a file with such layers, else one made by hand
// whose own name is the layer's ("scenery", or "scenery.001" as a 3D program numbers a second one).
int layer_root_of(const Value& doc, const std::string& layer) {
    const Value &scenes = doc["scenes"], &nodes = doc["nodes"];
    if (!scenes.size() || layer.empty()) return -1;
    int named = -1;
    bool layered = false;
    for (const Value& n : scenes[size_t(doc["scene"].integer(0))]["nodes"].items()) {
        const Value& node = nodes[size_t(n.integer())];
        const std::string l = layer_of(node);
        if (l == layer) return n.integer();
        layered |= !l.empty();
        if (named < 0 && made_by_hand(node) && plain_name(node["name"].string()) == layer) named = n.integer();
    }
    return layered ? named : -1;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

enum class Role { Plain, Paint, Glass, Metal, BrakeLamp, Lamp };

Role role_of(const std::string& name) {
    std::string n = lower(name);
    auto has = [&](const char* k) { return n.find(k) != std::string::npos; };
    if (has("paint") || has("body")) return Role::Paint;
    if (has("glass") || has("window")) return Role::Glass;
    if (has("chrome") || has("metal")) return Role::Metal;
    if (has("brake") || has("tail")) return Role::BrakeLamp;
    if (has("head") || has("lamp") || has("light")) return Role::Lamp;
    return Role::Plain;
}

// glTF's colours (base colour factors, vertex colours, emissive factors) are linear; GT3's are the colours shown, as
// its textures are (and as a glTF's PNG textures are): the sRGB encoding of a linear value, so a colour picked in a 3D
// program shows as picked.
float shown_of_linear(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

u32 rgba8(float r, float g, float b, float a) {
    auto c = [](float v) { return u32(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return c(r) | c(g) << 8 | c(b) << 16 | c(a) << 24;
}

// What a livery needs of a body primitive (apply_livery, glb_livery_textures).
struct LiveryPart {
    size_t primitive = 0;       // in the body mesh
    u32 first = 0, count = 0;   // its vertices
    Role role = Role::Plain;
    std::string material;
    float own[3] = {1, 1, 1};  // the material's base colour without GlbOptions::paint
    float base[3] = {1, 1, 1}; // ... as drawn
    bool uv = false;
    std::vector<u32> plain; // its vertex colours without the base colour (with a livery)
};

u32 tinted(u32 c, const float* f) {
    u32 v = c & 0xFF000000u;
    for (int k = 0; k < 3; ++k)
        v |= u32(std::lround(std::clamp(float((c >> (8 * k)) & 0xFF) * f[k], 0.0f, 255.0f))) << (8 * k);
    return v;
}

// The body's primitives by the key of their texture, in file order: those a livery can cover.
std::vector<std::pair<u64, std::vector<const LiveryPart*>>> livery_groups(const scene::Model& m, const scene::Mesh& body,
                                                                          const std::vector<LiveryPart>& parts) {
    std::map<int, u64> keys; // by texture
    std::vector<std::pair<u64, std::vector<const LiveryPart*>>> out;
    for (const LiveryPart& p : parts) {
        const int tex = body.primitives[p.primitive].texture;
        // (untextured materials all share the white texture: a picture on it is the paint's)
        if (!p.uv || tex < 0 || (tex == 0 && p.role != Role::Paint)) continue;
        const scene::Texture& t = m.textures[size_t(tex)];
        auto it = keys.find(tex);
        if (it == keys.end()) it = keys.emplace(tex, texture_pack::key_of(t.width, t.height, t.rgba.data())).first;
        auto g = std::find_if(out.begin(), out.end(), [&](const auto& e) { return e.first == it->second; });
        if (g == out.end()) out.push_back({it->second, {}}), g = out.end() - 1;
        g->second.push_back(&p);
    }
    return out;
}

// The part whose base colour the group's template shows: the first paint material's, else the first.
const LiveryPart& shown_part(const std::vector<const LiveryPart*>& g) {
    for (const LiveryPart* p : g)
        if (p->role == Role::Paint) return *p;
    return *g.front();
}

void apply_livery(scene::Model& m, scene::Mesh& body, const std::vector<LiveryPart>& parts, const GlbOptions& opt) {
    for (const auto& [key, group] : livery_groups(m, body, parts)) {
        std::shared_ptr<const texture_pack::Image> pic = opt.livery->find(key);
        if (!pic) continue;
        // The picture's template: the texture in the paint it was painted over.
        const LiveryPart& shown = shown_part(group);
        const float* under = shown.role == Role::Paint && opt.livery_paint ? opt.livery_paint->data() : shown.own;
        const scene::Texture raw = m.textures[size_t(body.primitives[shown.primitive].texture)];
        std::vector<u32> templ(raw.rgba.size());
        for (size_t i = 0; i < templ.size(); ++i) templ[i] = tinted(raw.rgba[i], under);
        // One copy per base colour the texture is drawn in, the colour in its texels.
        std::map<std::array<float, 3>, int> copies; // -1: the picture covers nothing
        for (const LiveryPart* p : group) {
            const std::array<float, 3> base{p->base[0], p->base[1], p->base[2]};
            auto it = copies.find(base);
            if (it == copies.end()) {
                scene::Texture t = raw;
                for (u32& c : t.rgba) c = tinted(c, p->base);
                gtm1::overlay_livery(t, *pic, {templ.data(), raw.width, raw.height});
                it = copies.emplace(base, t.livery_cover ? int(m.textures.size()) : -1).first;
                if (t.livery_cover) m.textures.push_back(std::move(t));
            }
            if (it->second < 0) continue;
            body.primitives[p->primitive].texture = it->second;
            for (u32 i = 0; i < p->count; ++i) body.vertices[p->first + i].color = p->plain[i];
        }
    }
}

// Recognises modder-authored LOD parent/mesh node names: "LOD 0", "LOD0", "LOD_1", "lod 2", etc.
// Returns its number, or -1 if the name is not an LOD tag.
int parse_lod_node(const std::string& name) {
    const std::string n = lower(name);
    if (n.size() < 4 || n.compare(0, 3, "lod") != 0) return -1;
    size_t i = 3;
    while (i < n.size() && (n[i] == ' ' || n[i] == '_' || n[i] == '-')) ++i;
    if (i >= n.size() || n[i] < '0' || n[i] > '9') return -1;
    size_t j = i;
    while (j < n.size() && n[j] >= '0' && n[j] <= '9') ++j;
    // Allow trailing non-alphanumeric suffix (e.g. "LOD1_body") or exact end, reject e.g. "lod00x".
    if (j < n.size() && std::isalnum(static_cast<unsigned char>(n[j]))) return -1;
    return j - i > 3 ? -1 : std::atoi(n.c_str() + i);
}

scene::Model load(ByteSpan d, const GlbOptions& opt, const std::string& name, std::vector<LiveryPart>* parts) {
    const Glb g = parse_glb(d);

    scene::Model model;
    model.name = name;
    // Textures: index 0 = plain white (untextured materials), then the glTF images.
    scene::Texture white;
    white.name = "white";
    white.width = white.height = 1;
    white.rgba = {0xFFFFFFFFu};
    model.textures.push_back(std::move(white));
    // glTF image -> model texture; for a material with export_glb's state (`ours`), by the glTF texture: its sampler's
    // flags and its texel scale apply.
    std::map<std::pair<int, int>, int> image_tex;
    auto texture_for = [&](int gltf_texture, bool ours, float scale) -> int {
        const Value& t = g.doc["textures"][size_t(gltf_texture)];
        int img = t["source"].integer(-1);
        if (img < 0) return 0;
        const std::pair<int, int> key{img, ours ? gltf_texture : -1};
        if (auto it = image_tex.find(key); it != image_tex.end()) return it->second;
        const Value& im = g.doc["images"][size_t(img)];
        int idx = 0;
        if (im.has("bufferView") && (im["mimeType"].string() == "image/png" || im["mimeType"].string().empty())) {
            PngImage png = decode_png(g.view(im["bufferView"].integer()), opt.max_texture_dim);
            scene::Texture tex;
            tex.name = im["name"].string();
            tex.width = png.width, tex.height = png.height;
            tex.rgba = std::move(png.rgba);
            if (ours) {
                read_sampler(g.doc["samplers"][size_t(t["sampler"].integer(-1))], tex);
                unscale(tex, scale);
            }
            model.textures.push_back(std::move(tex));
            idx = int(model.textures.size()) - 1;
        } // JPEG and external images: white (the base colour factor still applies)
        image_tex[key] = idx;
        return idx;
    };

    // Reflection passes the file holds itself (export_glb with `passes`): none are made for it.
    bool explicit_env = false;
    for (const Value& m : g.doc["materials"].items())
        for (const Value& f : m["extras"]["gt3r"]["flags"].items()) explicit_env |= f.string() == "environmentMap";

    constexpr size_t kMaxLods = 3;
    std::array<scene::Mesh, kMaxLods> bodies, envs;
    for (size_t l = 0; l < kMaxLods; ++l) {
        bodies[l].lod = int(l);
        envs[l].lod = int(l);
        bodies[l].name = l == 0 ? "body" : ("body_lod" + std::to_string(l));
        envs[l].name = l == 0 ? "body_env" : ("body_env_lod" + std::to_string(l));
    }
    std::array<std::vector<LiveryPart>, kMaxLods> lod_parts;
    std::vector<u32> body0_env_col; // parallel to bodies[0].primitives (0 = non-reflective)
    std::vector<scene::Primitive> body0_env_pass; // ... its pass's draw state (flags, weight rows)
    bool any_gt3r_extras = false;

    // One primitive per (material) run; vertices transformed into GT3 axes.
    auto add_primitive = [&](const Value& prim, const Mat4& world, int lod) {
        scene::Mesh& body = bodies[size_t(lod)];
        scene::Mesh& env = envs[size_t(lod)];
        std::vector<LiveryPart>* lp = (lod == 0 && parts) ? parts : (opt.livery ? &lod_parts[size_t(lod)] : nullptr);
        int mode = prim.has("mode") ? prim["mode"].integer() : 4;
        if (mode != 4) return; // triangles only
        const Value& attrs = prim["attributes"];
        if (!attrs.has("POSITION")) return;
        Glb::Accessor pos = g.accessor(attrs["POSITION"].integer());
        std::optional<Glb::Accessor> nrm, uv, col;
        if (attrs.has("NORMAL")) nrm = g.accessor(attrs["NORMAL"].integer());
        if (attrs.has("TEXCOORD_0")) uv = g.accessor(attrs["TEXCOORD_0"].integer());
        if (attrs.has("COLOR_0")) col = g.accessor(attrs["COLOR_0"].integer());
        std::vector<u32> idx;
        if (prim.has("indices")) {
            g.accessor(prim["indices"].integer()).read_indices(idx);
        } else {
            idx.resize(pos.count);
            for (size_t i = 0; i < pos.count; ++i) idx[i] = u32(i);
        }
        for (u32 i : idx)
            if (i >= pos.count) throw FormatError("glTF: index out of range");

        const Value& mat = g.doc["materials"][size_t(prim["material"].integer(-1))];
        Role role = role_of(mat["name"].string());
        const Value& pbr = mat["pbrMetallicRoughness"];
        scene::Primitive state;
        float texel_scale = 1;
        const bool ours = read_state(mat, state, &texel_scale);
        any_gt3r_extras |= ours;
        // (a file the game exported holds the colours shown, as they were; any other file glTF's linear ones)
        auto shown = [&](float v) { return ours ? v : shown_of_linear(v); };
        float base[4] = {1, 1, 1, 1};
        for (int k = 0; k < 4; ++k)
            if (pbr["baseColorFactor"].size() == 4) base[k] = float(pbr["baseColorFactor"][size_t(k)].number());
        for (int k = 0; k < 3; ++k) base[k] = shown(base[k]);
        LiveryPart part;
        std::copy(base, base + 3, part.own);
        if (role == Role::Paint && opt.paint)
            for (int k = 0; k < 3; ++k) base[k] = (*opt.paint)[size_t(k)];
        // (an exported material without a texture draws none, as it was: GT3's reflection passes bind theirs when drawn)
        int tex = pbr["baseColorTexture"].is_object() ? texture_for(pbr["baseColorTexture"]["index"].integer(), ours, texel_scale)
                  : ours                              ? -1
                                                      : 0;
        float emissive[3] = {0, 0, 0};
        for (int k = 0; k < 3; ++k)
            if (mat["emissiveFactor"].size() == 3) emissive[k] = shown(float(mat["emissiveFactor"][size_t(k)].number()));
        bool blend = mat["alphaMode"].string() == "BLEND" || (role == Role::Glass && base[3] < 0.999f && !ours);
        // MASK: cut out where the alpha is under the cutoff (alpha-cut spokes, grilles).
        const bool mask = ours ? (state.flags & scene::kAlphaTest) != 0 : !blend && mat["alphaMode"].string() == "MASK";
        const float cutoff = float(mat["alphaCutoff"].number(0.5));

        // Normal matrix: inverse transpose of the upper 3x3 (uniform scale: the matrix itself).
        Mat4 nm = world;
        nm.m[12] = nm.m[13] = nm.m[14] = 0;
        u32 first = u32(body.vertices.size());
        body.vertices.resize(first + pos.count);
        const u32 const_color = rgba8(base[0], base[1], base[2], base[3]);
        const u32 const_plain = rgba8(1, 1, 1, base[3]);
        if (lp) part.plain.resize(pos.count);
        for (size_t i = 0; i < pos.count; ++i) {
            scene::Vertex& v = body.vertices[first + i];
            float p[3], q[3];
            pos.read_float3(i, p);
            world.point(p, q);
            v.pos[0] = -q[0], v.pos[1] = q[1], v.pos[2] = -q[2]; // glTF faces +Z; GT3 noses point to -Z
            if (nrm) {
                float n[3], m[3];
                nrm->read_float3(i, n);
                nm.dir(n, m);
                float l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                if (l > 0) v.normal[0] = -m[0] / l, v.normal[1] = m[1] / l, v.normal[2] = -m[2] / l;
            }
            if (uv) uv->read_float2(i, v.uv);
            if (col) {
                float c[4] = {base[0], base[1], base[2], base[3]};
                for (size_t k = 0; k < std::min<size_t>(col->comps, 4); ++k) c[k] *= k < 3 ? shown(col->get(i, k)) : col->get(i, k);
                v.color = rgba8(c[0], c[1], c[2], c[3]);
                if (lp) {
                    float w[3] = {1, 1, 1};
                    for (size_t k = 0; k < std::min<size_t>(col->comps, 3); ++k) w[k] = shown(col->get(i, k));
                    part.plain[i] = rgba8(w[0], w[1], w[2], c[3]);
                }
            } else {
                v.color = const_color;
                if (lp) part.plain[i] = const_plain;
            }
        }
        if (!nrm) { // smooth normals from the faces
            for (size_t t = 0; t + 2 < idx.size(); t += 3) {
                float* a = body.vertices[first + idx[t]].pos;
                float* b = body.vertices[first + idx[t + 1]].pos;
                float* c = body.vertices[first + idx[t + 2]].pos;
                float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                for (int k = 0; k < 3; ++k)
                    for (u32 j : {idx[t], idx[t + 1], idx[t + 2]}) body.vertices[first + j].normal[k] += n[k];
            }
            for (u32 i = first; i < body.vertices.size(); ++i) {
                float* n = body.vertices[i].normal;
                float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
            }
        }
        // The half turn about Y keeps the winding (determinant +1); a mirrored node flips it.
        float det = world.m[0] * (world.m[5] * world.m[10] - world.m[9] * world.m[6]) -
                    world.m[4] * (world.m[1] * world.m[10] - world.m[9] * world.m[2]) +
                    world.m[8] * (world.m[1] * world.m[6] - world.m[5] * world.m[2]);
        scene::Primitive p;
        p.first_index = u32(body.indices.size());
        const size_t tri_idx = (idx.size() / 3) * 3;
        body.indices.resize(p.first_index + tri_idx);
        u32* dst_idx = body.indices.data() + p.first_index;
        if (det < 0) {
            for (size_t t = 0; t < tri_idx; t += 3) {
                dst_idx[t + 0] = first + idx[t + 0];
                dst_idx[t + 1] = first + idx[t + 2];
                dst_idx[t + 2] = first + idx[t + 1];
            }
        } else {
            for (size_t t = 0; t < tri_idx; ++t) dst_idx[t] = first + idx[t];
        }
        p.index_count = u32(tri_idx);
        p.texture = tex;
        if (blend) p.flags |= scene::kAlphaBlend | scene::kNoDepthWrite;
        if (mask) p.flags |= scene::kAlphaTest, p.alpha_ref = std::clamp(cutoff, 0.0f, 1.0f);
        if (mat["doubleSided"].boolean()) p.flags |= scene::kDoubleSided;
        if (role == Role::Paint) p.flags |= scene::kTintable;
        if (role == Role::Glass) p.flags |= scene::kGlass;
        // GT3-style fixed-function material: the base colour is in the vertex colours, lit as the role's (GlbRoleLooks).
        const GlbRoleLook& look = role == Role::Paint       ? opt.looks.paint
                                  : role == Role::Glass     ? opt.looks.glass
                                  : role == Role::Metal     ? opt.looks.metal
                                  : role == Role::BrakeLamp ? opt.looks.brake_lamp
                                  : role == Role::Lamp      ? opt.looks.lamp
                                                            : opt.looks.plain;
        p.material.valid = true;
        for (int k = 0; k < 3; ++k) {
            p.material.ambient[k] = look.ambient;
            p.material.diffuse[k] = look.diffuse;
            p.material.specular[k] = look.specular;
            // (the glTF's own emissive factor on a material whose role has no glow)
            p.material.emission[k] = role == Role::BrakeLamp ? 0.0f : look.emission > 0 ? look.emission : emissive[k];
            p.material.lamp_emission[k] = role == Role::BrakeLamp ? look.emission : 0.0f;
        }
        p.material.shininess = look.shininess;
        if (mat["extensions"].has("KHR_materials_unlit")) p.flags |= scene::kUnlit; // (vertex colours only)
        if (ours) { // the draw state as exported, exactly (the texture and the geometry are this file's)
            const u32 first_index = p.first_index, count = p.index_count;
            p = state;
            p.first_index = first_index, p.index_count = count, p.texture = tex;
        }
        // The material's own settings (GlbOptions::materials), over the role's and the extras'.
        const GlbMaterialSettings* own = glb_material_settings(opt.materials, mat["name"].string());
        if (own) {
            scene::Material& m = p.material;
            const bool lit = own->ambient || own->diffuse || own->specular || own->emission || own->shininess;
            if (lit && !m.valid) m = {}, m.valid = true;
            for (int k = 0; k < 3; ++k) {
                if (own->ambient) m.ambient[k] = (*own->ambient)[size_t(k)];
                if (own->diffuse) m.diffuse[k] = (*own->diffuse)[size_t(k)];
                if (own->specular) m.specular[k] = (*own->specular)[size_t(k)];
                if (own->emission) m.emission[k] = (*own->emission)[size_t(k)];
            }
            if (own->shininess) m.shininess = *own->shininess;
            if (p.flags & scene::kEnvironmentMap) { // a reflection pass the file holds itself
                for (int k = 0; k < 3; ++k) {
                    if (own->reflection_c0) p.env_c0[k] = (*own->reflection_c0)[size_t(k)];
                    if (own->reflection_c1) p.env_c1[k] = (*own->reflection_c1)[size_t(k)];
                }
                if (own->reflection) {
                    const u32 w = rgba8(*own->reflection, *own->reflection, *own->reflection, 0);
                    for (u32 i = first; i < u32(body.vertices.size()); ++i)
                        body.vertices[i].color = (body.vertices[i].color & 0xFF000000u) | w;
                }
            }
        }
        const bool own_rows = own && (own->reflection_c0 || own->reflection_c1);
        if ((p.flags & scene::kEnvironmentMap) && opt.reflection_rows && !own_rows) {
            p.env_rows = true;
            for (int k = 0; k < 3; ++k) p.env_c0[k] = (*opt.reflection_rows)[0], p.env_c1[k] = (*opt.reflection_rows)[1];
        }
        // The reflection pass made for the material (paint, glass and metal, or any its settings give a weight), like
        // GT3's car env-map packets: its weight and weight rows. As GT3's pass, it reflects as much as the surface under
        // it is opaque (scene::Primitive::under_ref: the frame alpha the surface left, its texel alpha times vertex
        // alpha): it binds the material's texture and keeps its vertex alpha. Over a cut-out, none where the texels
        // fail the alpha test.
        const bool reflective = own && own->reflection ? *own->reflection > 0 : look.reflection > 0;
        const bool wants_env = opt.reflections && !explicit_env && reflective && p.index_count;
        const float env_weight = own && own->reflection ? *own->reflection : look.reflection;
        scene::Primitive env_pass;
        env_pass.flags = scene::kAdditive | scene::kEnvironmentMap | scene::kUnlit | scene::kNoDepthWrite |
                         (role == Role::Glass ? scene::kGlass : 0u);
        env_pass.env_rows = true;
        env_pass.texture = p.texture;
        if (p.flags & scene::kAlphaTest) env_pass.under_ref = p.alpha_ref, env_pass.under_alpha = 0;
        const std::array<float, 2> rows = !own_rows && opt.reflection_rows ? *opt.reflection_rows : std::array<float, 2>{1.0f, 0.8f};
        for (int k = 0; k < 3; ++k) { // 1 - 0.8 cos: Fresnel-like
            env_pass.env_c0[k] = own && own->reflection_c0 ? (*own->reflection_c0)[size_t(k)] : rows[0];
            env_pass.env_c1[k] = own && own->reflection_c1 ? (*own->reflection_c1)[size_t(k)] : rows[1];
        }
        if (p.index_count) {
            body.primitives.push_back(p);
            if (lod == 0) {
                body0_env_col.push_back(wants_env ? rgba8(env_weight, env_weight, env_weight, 1) : 0u);
                body0_env_pass.push_back(env_pass);
            }
        }
        if (lp && p.index_count) {
            part.primitive = body.primitives.size() - 1;
            part.first = first, part.count = u32(body.vertices.size()) - first;
            part.role = role;
            part.material = mat["name"].string();
            std::copy(base, base + 3, part.base);
            part.uv = uv.has_value();
            lp->push_back(std::move(part));
        }

        if (wants_env) {
            const u32 efirst = u32(env.vertices.size());
            const u32 vcount = u32(body.vertices.size()) - first;
            const u32 env_col = rgba8(env_weight, env_weight, env_weight, 0);
            env.vertices.resize(efirst + vcount);
            for (u32 i = 0; i < vcount; ++i) {
                scene::Vertex v = body.vertices[first + i];
                v.color = env_col | (v.color & 0xFF000000u);
                env.vertices[efirst + i] = v;
            }
            scene::Primitive e = env_pass;
            e.first_index = u32(env.indices.size());
            env.indices.resize(e.first_index + p.index_count);
            u32* edst = env.indices.data() + e.first_index;
            const u32* esrc = body.indices.data() + p.first_index;
            for (u32 k = 0; k < p.index_count; ++k) edst[k] = esrc[k] - first + efirst;
            e.index_count = p.index_count;
            env.primitives.push_back(e);
        }
    };

    // The file's levels by their own numbers: first those that hold a mesh (`levels`), then their primitives. The lowest is
    // LOD 0, the next two numbers LOD 1 and 2; coarser ones are left out.
    std::set<int> levels;
    bool counting = true;
    std::function<void(int, const Mat4&, int, int)> visit = [&](int n, const Mat4& parent, int lod, int depth) {
        if (depth > 64) throw FormatError("glTF: node hierarchy too deep");
        const Value& node = g.doc["nodes"][size_t(n)];
        // (a course's color animation pictures are no surfaces; a moving part's chunks not shown at the start, scaled
        // to nothing, are left out: the moving parts load as they stand at the start)
        if (node["extras"]["gt3r"]["colorAnimations"].boolean()) return;
        if (opt.car_body && node["extras"]["gt3r"]["carWheel"].boolean()) return; // (the car draws its own)
        if (node["scale"].size() == 3 && node["scale"][0].number(1) == 0 && node["scale"][1].number(1) == 0 &&
            node["scale"][2].number(1) == 0)
            return;
        const Value& nx = node["extras"]["gt3r"];
        int node_lod = lod;
        if (nx.has("lod")) node_lod = std::max(nx["lod"].integer(lod), 0);
        else if (const int parsed = parse_lod_node(node["name"].string()); parsed >= 0) node_lod = parsed;
        Mat4 world = parent * node_matrix(node);
        if (node.has("mesh")) {
            if (counting) levels.insert(node_lod);
            else if (const int at = node_lod - *levels.begin(); at < int(kMaxLods))
                for (const Value& prim : g.doc["meshes"][size_t(node["mesh"].integer())]["primitives"].items())
                    add_primitive(prim, world, at);
        }
        for (const Value& c : node["children"].items()) visit(c.integer(), world, node_lod, depth + 1);
    };
    // The roots of the layer asked for: by default those outside any layer and the "scenery" layer.
    auto wanted = [&](int n) {
        const std::string l = layer_of(g.doc["nodes"][size_t(n)]);
        return opt.layer.empty() ? l.empty() || l == "scenery" : l == opt.layer;
    };
    const Value& scenes = g.doc["scenes"];
    for (bool first : {true, false}) {
        counting = first;
        if (scenes.size()) {
            for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items())
                if (wanted(n.integer())) visit(n.integer(), Mat4{}, 0, 0);
        } else {
            for (size_t i = 0; i < g.doc["nodes"].size(); ++i)
                if (wanted(int(i))) visit(int(i), Mat4{}, 0, 0);
        }
    }
    if (bodies[0].indices.empty()) throw FormatError("glTF: no triangles");
    if (opt.livery && parts) {
        apply_livery(model, bodies[0], *parts, opt);
        for (size_t l = 1; l < kMaxLods; ++l)
            if (!bodies[l].indices.empty() && !lod_parts[l].empty()) apply_livery(model, bodies[l], lod_parts[l], opt);
    }
    // Automatic LOD 1 / LOD 2 generation for single-LOD high-poly external .glb models.
    // Modder-authored LOD 1 / LOD 2 nodes take precedence; LOD 0 is never modified.
    const bool has_authored_lods = !bodies[1].indices.empty() || !bodies[2].indices.empty();
    if (opt.generate_lods && !has_authored_lods && !any_gt3r_extras && (!parts || opt.livery != nullptr)) {
        const size_t body_tris = bodies[0].indices.size() / 3;
        constexpr size_t kAutoLodMinTris = 20000;
        if (body_tris > kAutoLodMinTris) {
            const size_t t1 = std::clamp(body_tris / 5, size_t(12000), size_t(24000));
            const size_t t2 = std::clamp(body_tris / 20, size_t(3000), size_t(6000));
            scene::SimplifyOptions s1, s2;
            s1.max_error = 4.0e-6f;        // <= 0.2% car-length RMS deviation (~9 mm on a 4.5 m car)
            s1.min_part_fraction = 0.015f; // drop tiny < ~7 cm bolts/switches at mid-distance
            s1.min_normal_dot = 0.92f;     // keep glossy curved bodywork smooth (< ~23 deg on visible panels)
            s2.max_error = 4.0e-5f;        // <= 0.63% car-length RMS deviation (~28 mm)
            s2.min_part_fraction = 0.045f; // drop small < ~20 cm trim/badges/calipers at far/mirror distance
            s2.min_normal_dot = 0.84f;     // keep far bodywork clean (< ~33 deg on visible panels)
            std::vector<u32> map1, map2;
            bodies[1] = scene::simplify_mesh(bodies[0], t1, &map1, s1);
            bodies[1].lod = 1, bodies[1].name = "body_lod1";
            bodies[2] = scene::simplify_mesh(bodies[1], t2, &map2, s2);
            bodies[2].lod = 2, bodies[2].name = "body_lod2";
            // A level earns its memory by being clearly smaller (a body of hard edges or loose triangles hardly simplifies).
            const auto smaller = [](const scene::Mesh& m, const scene::Mesh& than) {
                return !m.indices.empty() && m.indices.size() * 4 <= than.indices.size() * 3;
            };
            if (!smaller(bodies[1], bodies[0])) bodies[1] = {}, bodies[2] = {};
            else if (!smaller(bodies[2], bodies[1])) bodies[2] = {};
            // Rebuild LOD 1 / LOD 2 reflection passes directly from the simplified body triangles so
            // body and env share identical triangulation (zero z-fighting, zero extra simplification).
            if (!envs[0].indices.empty()) {
                auto build_env = [&](const scene::Mesh& src_body, const std::vector<u32>& src_map, int lod) {
                    scene::Mesh em;
                    em.lod = lod;
                    em.name = "body_env_lod" + std::to_string(lod);
                    std::vector<u32> vremap(src_body.vertices.size(), ~u32(0));
                    for (size_t pi = 0; pi < src_body.primitives.size(); ++pi) {
                        const u32 orig = src_map[pi];
                        if (orig >= body0_env_col.size() || body0_env_col[orig] == 0u) continue;
                        const u32 col = body0_env_col[orig];
                        const scene::Primitive& bp = src_body.primitives[pi];
                        scene::Primitive e = body0_env_pass[orig];
                        e.first_index = u32(em.indices.size());
                        for (u32 k = bp.first_index; k < bp.first_index + bp.index_count; ++k) {
                            const u32 sv = src_body.indices[k];
                            u32 ev = vremap[sv];
                            const u32 vcol = (col & 0x00FFFFFFu) | (src_body.vertices[sv].color & 0xFF000000u);
                            if (ev == ~u32(0) || em.vertices[ev].color != vcol) {
                                ev = u32(em.vertices.size());
                                scene::Vertex v = src_body.vertices[sv];
                                v.color = vcol;
                                em.vertices.push_back(v);
                                vremap[sv] = ev;
                            }
                            em.indices.push_back(ev);
                        }
                        e.index_count = u32(em.indices.size()) - e.first_index;
                        em.primitives.push_back(e);
                    }
                    return em;
                };
                std::vector<u32> map2_orig(map2.size());
                for (size_t i = 0; i < map2.size(); ++i) map2_orig[i] = map1[map2[i]];
                if (!bodies[1].indices.empty()) envs[1] = build_env(bodies[1], map1, 1);
                if (!bodies[2].indices.empty()) envs[2] = build_env(bodies[2], map2_orig, 2);
            }
        }
    }
    for (size_t l = 0; l < kMaxLods; ++l) {
        if (l == 0 || !bodies[l].indices.empty()) model.meshes.push_back(std::move(bodies[l]));
        if (!envs[l].indices.empty()) model.meshes.push_back(std::move(envs[l]));
    }
    model.compute_bounds();
    return model;
}

} // namespace

int parse_glb_material_key(GlbMaterialSettings& s, const std::string& key, const std::string& value, std::string* error) {
    // One number, or three (red, green, blue), apart by spaces or commas.
    std::vector<float> n;
    for (size_t i = 0; i < value.size();) {
        if (value[i] == ' ' || value[i] == '\t' || value[i] == ',') {
            ++i;
            continue;
        }
        const char* start = value.c_str() + i;
        char* end = nullptr;
        const float f = std::strtof(start, &end);
        if (end == start || !std::isfinite(f)) {
            n.clear();
            break;
        }
        n.push_back(f);
        i += size_t(end - start);
    }
    auto bad = [&](const char* want) {
        if (error) *error = key + ": want " + want + ", got '" + value + "'";
        return -1;
    };
    auto rgb = [&](std::optional<std::array<float, 3>>& o, bool signed_ok) {
        if (n.size() != 1 && n.size() != 3) return bad("a number or three (red green blue)");
        for (float f : n)
            if (!signed_ok && f < 0) return bad("numbers of 0 or more");
        o = n.size() == 1 ? std::array<float, 3>{n[0], n[0], n[0]} : std::array<float, 3>{n[0], n[1], n[2]};
        return 1;
    };
    auto one = [&](std::optional<float>& o, float hi) {
        if (n.size() != 1 || n[0] < 0 || n[0] > hi) return bad(hi > 1 ? "a number of 0 or more" : "a number from 0 to 1");
        o = n[0];
        return 1;
    };
    if (key == "ambient") return rgb(s.ambient, false);
    if (key == "diffuse") return rgb(s.diffuse, false);
    if (key == "specular") return rgb(s.specular, false);
    if (key == "emission") return rgb(s.emission, false);
    if (key == "shininess") return one(s.shininess, 1e6f);
    if (key == "reflection") return one(s.reflection, 1);
    if (key == "reflection_c0") return rgb(s.reflection_c0, true);
    if (key == "reflection_c1") return rgb(s.reflection_c1, true);
    return 0;
}

const GlbMaterialSettings* glb_material_settings(const std::vector<GlbMaterialSettings>& all, const std::string& material) {
    const GlbMaterialSettings* best = nullptr;
    const std::string name = lower(material);
    for (const GlbMaterialSettings& s : all)
        if (!s.name.empty() && name.find(lower(s.name)) != std::string::npos && (!best || s.name.size() > best->name.size()))
            best = &s;
    return best;
}

scene::Model load_glb(ByteSpan d, const GlbOptions& opt, const std::string& name) {
    std::vector<LiveryPart> parts;
    return load(d, opt, name, opt.livery ? &parts : nullptr);
}

std::vector<GlbLiveryTexture> glb_livery_textures(ByteSpan d, const std::optional<std::array<float, 3>>& paint, u32 max_texture_dim) {
    GlbOptions opt;
    opt.paint = paint;
    opt.reflections = false;
    opt.max_texture_dim = max_texture_dim;
    std::vector<LiveryPart> parts;
    const scene::Model m = load(d, opt, {}, &parts);
    const scene::Mesh& body = m.meshes.front();
    std::vector<GlbLiveryTexture> out;
    for (const auto& [key, group] : livery_groups(m, body, parts)) {
        const LiveryPart& shown = shown_part(group);
        const int tex = body.primitives[shown.primitive].texture;
        const scene::Texture& t = m.textures[size_t(tex)];
        GlbLiveryTexture& g = out.emplace_back();
        g.key = key;
        g.paint = shown.role == Role::Paint;
        g.blank = tex == 0;
        g.name = g.blank || t.name.empty() ? shown.material : t.name;
        g.width = t.width, g.height = t.height;
        for (u32 c : t.rgba) g.rgba.push_back(tinted(c, shown.base));
        float area = 0; // (a textureless paint whose UVs are all one point has no layout to paint on)
        for (const LiveryPart* p : group) {
            const scene::Primitive& pr = body.primitives[p->primitive];
            for (u32 i = pr.first_index; i + 2 < pr.first_index + pr.index_count; i += 3) {
                GlbLiveryTexture::Triangle tri{};
                for (u32 k = 0; k < 3; ++k) {
                    const scene::Vertex& v = body.vertices[body.indices[i + k]];
                    tri.uv[k][0] = v.uv[0], tri.uv[k][1] = v.uv[1];
                    for (int a = 0; a < 3; ++a) tri.normal[a] += v.normal[a];
                }
                area += std::fabs((tri.uv[1][0] - tri.uv[0][0]) * (tri.uv[2][1] - tri.uv[0][1]) -
                                  (tri.uv[1][1] - tri.uv[0][1]) * (tri.uv[2][0] - tri.uv[0][0]));
                g.triangles.push_back(tri);
            }
        }
        if (g.blank && !(area > 1e-4f)) out.pop_back();
    }
    return out;
}

struct GlbDocument::Data {
    explicit Data(ByteSpan d) : file(parse_glb(d)) {}
    Glb file;
};

GlbDocument::GlbDocument(ByteSpan file) : data_(std::make_unique<Data>(file)) {}
GlbDocument::~GlbDocument() = default;

scene::Model load_glb_model(ByteSpan d, const std::string& layer, u32 max_texture_dim,
                            std::vector<std::vector<GlbSurface>>* surfaces, gtm1::MovingParts* moving,
                            std::vector<gtm1::ClutSet>* clut_sets, GlbNative* native) {
    return GlbDocument(d).model(layer, max_texture_dim, surfaces, moving, clut_sets, native);
}

scene::Model GlbDocument::model(const std::string& layer, u32 max_texture_dim,
                                std::vector<std::vector<GlbSurface>>* surfaces, gtm1::MovingParts* moving,
                                std::vector<gtm1::ClutSet>* clut_sets, GlbNative* native) const {
    const Glb& g = data_->file;
    const Value& nodes = g.doc["nodes"];
    // The layer's roots, and the root node's record of its textures.
    std::vector<int> roots;
    const Value* layer_root = nullptr;
    Mat4 layer_matrix; // (the root's own place: an object moved as a whole in a 3D program)
    if (!layer.empty()) {
        const int n = layer_root_of(g.doc, layer);
        if (n < 0) throw FormatError("glTF: no layer \"" + layer + "\"");
        layer_root = &nodes[size_t(n)];
        if (layer_of(*layer_root).empty()) roots.push_back(n); // (made by hand: it may be a mesh itself)
        else {
            layer_matrix = node_matrix(*layer_root);
            for (const Value& c : (*layer_root)["children"].items()) roots.push_back(c.integer());
        }
    } else {
        std::vector<int> top;
        const Value& scenes = g.doc["scenes"];
        if (scenes.size())
            for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items()) top.push_back(n.integer());
        for (int n : top)
            if (layer_of(nodes[size_t(n)]).empty()) roots.push_back(n);
    }
    scene::Model model;
    model.name = layer_root ? (*layer_root)["extras"]["gt3r"]["model"].string() : g.doc["scenes"][size_t(g.doc["scene"].integer(0))]["name"].string();

    // Textures. A layer's list (root extras "textures") names each texture's image (and the copy written as seen),
    // and holds its flags and, for one no material draws, its picture. Otherwise the glTF textures are the
    // model's, in order, and the copies written as seen (texelScale) give back their texture.
    const Value& tlist = g.doc["textures"];
    std::map<int, int> texture_of; // glTF texture -> model texture
    auto decode_image = [&](const Value& im, scene::Texture& out, float scale) {
        if (im["extras"]["gt3r"]["empty"].boolean() || !im.has("bufferView")) return;
        const ByteSpan file = g.view(im["bufferView"].integer());
        if (file.size() >= 3 && file[0] == 0xFF && file[1] == 0xD8 && file[2] == 0xFF)
            throw FormatError("glTF: picture \"" + im["name"].string() + "\" is a JPEG: export with PNG pictures (Blender: Material > Images: PNG)");
        PngImage png;
        try {
            png = decode_png(file, max_texture_dim);
        } catch (const std::exception& e) {
            throw FormatError("glTF: picture \"" + im["name"].string() + "\": " + e.what());
        }
        out.width = png.width, out.height = png.height;
        out.rgba = std::move(png.rgba);
        unscale(out, scale);
    };
    auto decode = [&](int t, scene::Texture& out) {
        const Value& tv = tlist[size_t(t)];
        const Value& im = g.doc["images"][size_t(tv["source"].integer(-1))];
        out.name = im["name"].string();
        read_sampler(g.doc["samplers"][size_t(tv["sampler"].integer(-1))], out);
        decode_image(im, out, float(tv["extras"]["gt3r"]["texelScale"].number(1)));
    };
    const Value empty;
    const Value& layer_textures = layer_root ? (*layer_root)["extras"]["gt3r"]["textures"] : empty;
    std::map<std::string, std::pair<int, float>> image_texture; // image name -> (model texture, its texel scale)
    if (layer_textures.is_array()) {
        std::map<std::string, int> image_of;
        for (size_t i = 0; i < g.doc["images"].size(); ++i) image_of.emplace(g.doc["images"][i]["name"].string(), int(i));
        for (size_t i = 0; i < layer_textures.size(); ++i) {
            const Value& e = layer_textures[i];
            scene::Texture tx;
            tx.name = e["name"].string();
            tx.clamp_u = e["clampU"].boolean(), tx.clamp_v = e["clampV"].boolean();
            tx.nearest = e["nearest"].boolean(), tx.no_mips = e["noMips"].boolean();
            const float scale = float(e["texelScale"].number(1));
            image_texture[e["image"].string()] = {int(i), 1.0f};
            if (e.has("seen")) image_texture[e["seen"].string()] = {int(i), scale};
            std::vector<u8> png;
            if (e["empty"].boolean()) {
            } else if (auto it = image_of.find(e["image"].string()); it != image_of.end()) {
                decode_image(g.doc["images"][size_t(it->second)], tx, 1);
            } else if (auto is = e.has("seen") ? image_of.find(e["seen"].string()) : image_of.end(); is != image_of.end()) {
                decode_image(g.doc["images"][size_t(is->second)], tx, scale);
            } else if (gltf_state::from_base64(e["png"].string(), png) && !png.empty()) {
                PngImage im = decode_png(ByteSpan(png.data(), png.size()), max_texture_dim);
                tx.width = im.width, tx.height = im.height;
                tx.rgba = std::move(im.rgba);
            }
            model.textures.push_back(std::move(tx));
        }
    } else {
        int first = 0, count = 0;
        if (layer_root) {
            first = (*layer_root)["extras"]["gt3r"]["firstTexture"].integer(0);
            count = layer_textures.integer(0);
        } else {
            for (const Value& t : tlist.items()) count += t["extras"]["gt3r"].has("texelScale") ? 0 : 1;
        }
        model.textures.resize(size_t(std::max(count, 0)));
        for (int i = 0; i < count; ++i) {
            decode(first + i, model.textures[size_t(i)]);
            texture_of[first + i] = i;
        }
    }
    auto texture_index = [&](int t) -> int {
        if (auto it = texture_of.find(t); it != texture_of.end()) return it->second;
        if (!image_texture.empty()) { // (by its image's name)
            const auto it = image_texture.find(g.doc["images"][size_t(tlist[size_t(t)]["source"].integer(-1))]["name"].string());
            if (it != image_texture.end()) return texture_of[t] = it->second.first;
        }
        const Value& x = tlist[size_t(t)]["extras"]["gt3r"];
        int idx = x.has("texture") ? x["texture"].integer(-1) : -1;
        if (idx < 0 || idx >= int(model.textures.size())) { // (a texture of the file's own: added)
            model.textures.emplace_back();
            decode(t, model.textures.back());
            idx = int(model.textures.size()) - 1;
        }
        texture_of[t] = idx;
        return idx;
    };

    std::map<const Value*, int> native_of; // material -> GlbNative::recipes
    if (native) {
        *native = {};
        if (layer_root) native->layer = (*layer_root)["extras"]["gt3r"]["native"];
    }
    // A primitive's draw state and texture from its material (and its surface).
    auto finish = [&](const Value& mat, scene::Primitive& p, scene::Mesh& mesh, bool want_surfaces) {
        const Value& pbr = mat["pbrMetallicRoughness"];
        const u32 first_index = p.first_index, index_count = p.index_count;
        float texel_scale = 1;
        if (!read_state(mat, p, &texel_scale)) { // a material without the exported state: glTF's own fields
            const std::string mode = mat["alphaMode"].string();
            if (mode == "BLEND") p.flags |= scene::kAlphaBlend | scene::kNoDepthWrite;
            if (mode == "MASK") p.flags |= scene::kAlphaTest, p.alpha_ref = float(mat["alphaCutoff"].number(0.5));
            if (mat["doubleSided"].boolean()) p.flags |= scene::kDoubleSided;
            if (mat["extensions"].has("KHR_materials_unlit")) p.flags |= scene::kUnlit;
        }
        p.first_index = first_index, p.index_count = index_count;
        if (native)
            if (const Value& n = mat["extras"]["gt3r"]["native"]; n.is_object()) {
                auto [it, added] = native_of.emplace(&mat, int(native->recipes.size()));
                if (added) native->recipes.push_back(n);
                p.recipe = it->second;
            }
        p.texture = pbr["baseColorTexture"].is_object() ? texture_index(pbr["baseColorTexture"]["index"].integer()) : -1;
        // An exported material moved under a root of one's own: its picture is the copy written as seen, and a 3D program
        // keeps no note of that on the picture. Taken as seen, its vertex colors count as they show.
        if (texel_scale != 1 && p.texture >= 0 && image_texture.empty() &&
            !tlist[size_t(pbr["baseColorTexture"]["index"].integer())]["extras"]["gt3r"].has("texelScale"))
            p.flags &= ~u32(scene::kVertexColor2x);
        mesh.primitives.push_back(p);
        if (want_surfaces) {
            GlbSurface sf;
            sf.roughness = float(pbr["roughnessFactor"].number(1));
            const Value& rt = pbr["metallicRoughnessTexture"];
            if (rt.is_object() && rt["texCoord"].integer(0) == 0) {
                auto t = std::make_shared<scene::Texture>();
                decode(rt["index"].integer(-1), *t);
                if (t->width && t->height) sf.roughness_map = std::move(t);
            }
            surfaces->back().push_back(std::move(sf));
        }
    };

    // A glTF mesh's triangles into `mesh` (and a moving part's key frame 1 into `key1`).
    auto read_mesh = [&](const Value& gm, scene::Mesh& mesh, std::vector<scene::Vertex>* key1, bool want_surfaces) {
            if (want_surfaces) surfaces->emplace_back();
            std::map<std::array<int, 4>, u32> base_of; // attribute accessors -> first vertex
            std::map<std::array<int, 4>, std::vector<u32>> welded_of; // and its vertices' welds (_VERTEX)
            for (const Value& prim : gm["primitives"].items()) {
                if ((prim.has("mode") ? prim["mode"].integer() : 4) != 4) continue;
                const Value& attrs = prim["attributes"];
                if (!attrs.has("POSITION")) continue;
                const Value& mat = g.doc["materials"][size_t(prim["material"].integer(-1))];
                const Value& pbr = mat["pbrMetallicRoughness"];
                // Which texture coordinates its picture takes, and their tiling (a 3D program's mapping).
                const Value& picture = pbr["baseColorTexture"];
                const Value& tiling = picture["extensions"]["KHR_texture_transform"];
                const std::string uv_set = "TEXCOORD_" + std::to_string(tiling["texCoord"].integer(picture["texCoord"].integer(0)));
                const std::array<int, 4> key{attrs["POSITION"].integer(), attrs["NORMAL"].integer(-1),
                                             attrs[uv_set].integer(-1), attrs["COLOR_0"].integer(-1)};
                // A material made in a 3D program: its colors are glTF's linear ones, taken as shown (shown_of_linear).
                const bool made = !mat["extras"].has("gt3r") && !attrs.has("_RGB");
                float base[4] = {1, 1, 1, 1};
                for (int k = 0; k < 4; ++k)
                    if (pbr["baseColorFactor"].size() == 4) base[k] = float(pbr["baseColorFactor"][size_t(k)].number());
                const bool plain = base[0] == 1 && base[1] == 1 && base[2] == 1 && base[3] == 1;
                const Glb::Accessor pos = g.accessor(key[0]);
                // (vertices shared by the primitives that read the same accessors; a base colour factor tints a copy)
                const bool shared = plain && !tiling.is_object() && !(made && key[3] >= 0);
                auto it = shared ? base_of.find(key) : base_of.end();
                u32 vbase = it != base_of.end() ? it->second : u32(mesh.vertices.size());
                if (it == base_of.end()) {
                    std::optional<Glb::Accessor> nrm, uv, col, exact_rgb, exact_alpha;
                    if (key[1] >= 0) nrm = g.accessor(key[1]);
                    if (key[2] >= 0) uv = g.accessor(key[2]);
                    if (key[3] >= 0) col = g.accessor(key[3]);
                    if (attrs.has("_RGB")) exact_rgb = g.accessor(attrs["_RGB"].integer());
                    if (attrs.has("_ALPHA")) exact_alpha = g.accessor(attrs["_ALPHA"].integer());
                    // (written for the round trip: `_VERTEX`, `_TEXCOORD`, and `_NORMAL` when the mesh has normals. The values
                    // as exported where the 3D program's are within its rounding of them: 1e-5, 0.02 for normals.)
                    const bool numbered = attrs.has("_VERTEX");
                    std::optional<Glb::Accessor> exact_n, exact_uv, zeros;
                    if (numbered && attrs.has("_NORMAL")) exact_n = g.accessor(attrs["_NORMAL"].integer());
                    if (numbered && attrs.has("_TEXCOORD")) exact_uv = g.accessor(attrs["_TEXCOORD"].integer());
                    if (numbered && attrs.has("_NEGATIVE_ZERO")) zeros = g.accessor(attrs["_NEGATIVE_ZERO"].integer());
                    // (a 3D program keeps no -0 in its attributes: `_NEGATIVE_ZERO` says which of the values are -0, bits 0-2
                    // the normal's x, y, z, 3-4 the texture coordinates')
                    auto signed_zero = [&](size_t i, int bit, float x) {
                        if (x != 0) return x;
                        return zeros && i < zeros->count && (int(zeros->get(i, 0)) >> bit & 1) ? -0.0f : 0.0f;
                    };
                    for (size_t i = 0; i < pos.count; ++i) {
                        scene::Vertex v;
                        v.pos[0] = -pos.get(i, 0), v.pos[1] = pos.get(i, 1), v.pos[2] = -pos.get(i, 2);
                        if (nrm && i < nrm->count) v.normal[0] = -nrm->get(i, 0), v.normal[1] = nrm->get(i, 1), v.normal[2] = -nrm->get(i, 2);
                        if (numbered && !exact_n) {
                            v.normal[0] = v.normal[1] = v.normal[2] = 0; // (exported without: NORMAL is the 3D program's own)
                        } else if (exact_n && exact_n->comps == 3 && i < exact_n->count) {
                            float e[3] = {-exact_n->get(i, 0), exact_n->get(i, 1), -exact_n->get(i, 2)};
                            if (std::fabs(e[0] - v.normal[0]) <= 0.02f && std::fabs(e[1] - v.normal[1]) <= 0.02f &&
                                std::fabs(e[2] - v.normal[2]) <= 0.02f) {
                                for (int k = 0; k < 3; ++k) v.normal[k] = signed_zero(i, k, e[k]);
                            }
                        }
                        if (uv && i < uv->count) v.uv[0] = uv->get(i, 0), v.uv[1] = uv->get(i, 1);
                        if (exact_uv && exact_uv->comps == 2 && i < exact_uv->count && std::fabs(exact_uv->get(i, 0) - v.uv[0]) <= 1e-5f &&
                            std::fabs(exact_uv->get(i, 1) - v.uv[1]) <= 1e-5f)
                            v.uv[0] = signed_zero(i, 3, exact_uv->get(i, 0)), v.uv[1] = signed_zero(i, 4, exact_uv->get(i, 1));
                        if (tiling.is_object()) {
                            const float r = float(tiling["rotation"].number(0)), cs = std::cos(r), sn = std::sin(r);
                            const float u = v.uv[0] * float(tiling["scale"][0].number(1)), w = v.uv[1] * float(tiling["scale"][1].number(1));
                            v.uv[0] = cs * u + sn * w + float(tiling["offset"][0].number(0));
                            v.uv[1] = cs * w - sn * u + float(tiling["offset"][1].number(0));
                        }
                        float c[4] = {base[0], base[1], base[2], base[3]};
                        if (col && i < col->count) {
                            float f[4] = {1, 1, 1, 1};
                            for (size_t k = 0; k < std::min<size_t>(col->comps, 4); ++k) f[k] = col->get(i, k);
                            // (the colors as exported where COLOR_0 still holds them: GlbExportOptions::exact_colors)
                            if (exact_rgb && exact_rgb->comps == 3 && i < exact_rgb->count) {
                                const float e[4] = {exact_rgb->get(i, 0), exact_rgb->get(i, 1), exact_rgb->get(i, 2),
                                                    exact_alpha && i < exact_alpha->count ? exact_alpha->get(i, 0) : f[3]};
                                bool near = true;
                                for (int k = 0; k < 4; ++k) near = near && std::fabs(e[k] - f[k]) <= 3.5f / 255.0f;
                                if (near) std::copy(e, e + 4, f);
                            }
                            for (int k = 0; k < 4; ++k) c[k] *= f[k];
                        }
                        if (made)
                            for (int k = 0; k < 3; ++k) c[k] = shown_of_linear(c[k]);
                        v.color = rgba8(c[0], c[1], c[2], c[3]);
                        mesh.vertices.push_back(v);
                    }
                    if (key1) { // a moving part's key frame 1: our attributes, else the morph target added, else key frame 0
                        const Value& tg = prim["targets"][0];
                        std::optional<Glb::Accessor> kp, kn, ku, kc, ka, dp, dn;
                        if (attrs.has("_KEY1_POSITION")) kp = g.accessor(attrs["_KEY1_POSITION"].integer());
                        if (attrs.has("_KEY1_NORMAL")) kn = g.accessor(attrs["_KEY1_NORMAL"].integer());
                        if (attrs.has("_KEY1_TEXCOORD_0")) ku = g.accessor(attrs["_KEY1_TEXCOORD_0"].integer());
                        if (attrs.has("_KEY1_RGB")) kc = g.accessor(attrs["_KEY1_RGB"].integer());
                        if (attrs.has("_KEY1_ALPHA")) ka = g.accessor(attrs["_KEY1_ALPHA"].integer());
                        if (!kp && tg.is_object() && tg.has("POSITION")) dp = g.accessor(tg["POSITION"].integer());
                        if (!kp && tg.is_object() && tg.has("NORMAL")) dn = g.accessor(tg["NORMAL"].integer());
                        for (size_t i = 0; i < pos.count; ++i) {
                            scene::Vertex v = mesh.vertices[vbase + i];
                            // (0 - x: a 3D program keeps no -0 in its attributes, and the key frames' 0s are +0)
                            if (kp && i < kp->count) v.pos[0] = 0.0f - kp->get(i, 0), v.pos[1] = kp->get(i, 1), v.pos[2] = 0.0f - kp->get(i, 2);
                            if (kn && i < kn->count)
                                v.normal[0] = 0.0f - kn->get(i, 0), v.normal[1] = kn->get(i, 1), v.normal[2] = 0.0f - kn->get(i, 2);
                            if (ku && i < ku->count) v.uv[0] = ku->get(i, 0), v.uv[1] = ku->get(i, 1);
                            if (kc && i < kc->count)
                                v.color = rgba8(kc->get(i, 0), kc->get(i, 1), kc->get(i, 2), ka && i < ka->count ? ka->get(i, 0) : 1.0f);
                            if (dp && i < dp->count) v.pos[0] -= dp->get(i, 0), v.pos[1] += dp->get(i, 1), v.pos[2] -= dp->get(i, 2);
                            if (dn && i < dn->count) v.normal[0] -= dn->get(i, 0), v.normal[1] += dn->get(i, 1), v.normal[2] -= dn->get(i, 2);
                            key1->push_back(v);
                        }
                    }
                    if (shared) base_of[key] = vbase;
                    // One exported vertex a 3D program split in two (its corners' normals a little apart): one again (the normals as
                    // exported restored above). `_VERTEX` (GlbExportOptions::exact_colors) numbers the vertices as exported: the
                    // vertices of one number alike in every value are welded.
                    std::vector<u32> weld(pos.count);
                    for (u32 i = 0; i < pos.count; ++i) weld[i] = i;
                    if (numbered) {
                        const Glb::Accessor ids = g.accessor(attrs["_VERTEX"].integer());
                        std::map<float, std::vector<u32>> by_id;
                        for (u32 i = 0; i < pos.count && i < ids.count; ++i) {
                            const scene::Vertex& v = mesh.vertices[vbase + i];
                            std::vector<u32>& same = by_id[ids.get(i, 0)];
                            for (u32 j : same) {
                                const scene::Vertex& w = mesh.vertices[vbase + j];
                                if (std::memcmp(v.pos, w.pos, sizeof v.pos) == 0 && std::memcmp(v.uv, w.uv, sizeof v.uv) == 0 &&
                                    v.color == w.color && std::memcmp(v.normal, w.normal, sizeof v.normal) == 0 &&
                                    (!key1 || std::memcmp(&(*key1)[key1->size() - pos.count + i], &(*key1)[key1->size() - pos.count + j],
                                                          sizeof(scene::Vertex)) == 0)) {
                                    weld[i] = j;
                                    break;
                                }
                            }
                            if (weld[i] == i) same.push_back(i);
                        }
                    }
                    welded_of[key] = std::move(weld);
                }
                const std::vector<u32>& weld = welded_of[key];
                scene::Primitive p;
                p.first_index = u32(mesh.indices.size());
                if (prim.has("indices")) {
                    const Glb::Accessor ia = g.accessor(prim["indices"].integer());
                    for (size_t i = 0; i < ia.count; ++i) {
                        const u32 k = ia.index(i);
                        if (k >= pos.count) throw FormatError("glTF: index out of range");
                        mesh.indices.push_back(vbase + (k < weld.size() ? weld[k] : k));
                    }
                } else {
                    for (u32 i = 0; i < pos.count; ++i) mesh.indices.push_back(vbase + (i < weld.size() ? weld[i] : i));
                }
                p.index_count = u32(mesh.indices.size()) - p.first_index;
                finish(mat, p, mesh, want_surfaces);
            }
    };
    std::function<void(int, const Mat4&, int, int)> visit = [&](int n, const Mat4& parent, int lod, int depth) {
        if (depth > 64) throw FormatError("glTF: node hierarchy too deep");
        const Value& node = nodes[size_t(n)];
        if (node["extras"]["gt3r"]["movingParts"].boolean() || node["extras"]["gt3r"]["colorAnimations"].boolean()) return;
        // (under an identity parent the node's own matrix as it is: a product would turn its -0s into +0s)
        const bool identity = std::equal(parent.m, parent.m + 16, Mat4{}.m);
        const Mat4 world = identity ? node_matrix(node) : parent * node_matrix(node);
        const std::string nm = node["name"].string();
        if (!node.has("mesh") && nm.rfind("LOD ", 0) == 0) lod = std::atoi(nm.c_str() + 4);
        if (node.has("mesh")) {
            scene::Mesh mesh;
            mesh.name = nm;
            const Value& x = node["extras"]["gt3r"];
            mesh.lod = x.has("lod") ? x["lod"].integer(0) : lod;
            mesh.node = x["node"].integer(-1);
            if (std::memcmp(world.m, Mat4{}.m, sizeof world.m) != 0) // (the identity as it is: turned, its 0s would be -0s)
                for (int c = 0; c < 4; ++c) // R W R: back into GT3's axes
                    for (int r = 0; r < 4; ++r) {
                        const float t[4] = {-1, 1, -1, 1};
                        mesh.transform[size_t(c * 4 + r)] = world.m[c * 4 + r] * t[r] * t[c];
                    }
            read_mesh(g.doc["meshes"][size_t(node["mesh"].integer())], mesh, nullptr, surfaces != nullptr);
            model.meshes.push_back(std::move(mesh));
        }
        for (const Value& c : node["children"].items()) visit(c.integer(), world, lod, depth + 1);
    };
    for (int n : roots) visit(n, layer_matrix, 0, 0);

    const Value& lx = layer_root ? (*layer_root)["extras"]["gt3r"] : Value{};
    auto child_with = [&](const char* flag) -> const Value* {
        for (const Value& c : (*layer_root)["children"].items())
            if (nodes[size_t(c.integer())]["extras"]["gt3r"][flag].boolean()) return &nodes[size_t(c.integer())];
        return nullptr;
    };
    // Moving parts (docs/formats/gltf.md "Moving parts").
    if (layer_root && lx["animators"].size()) {
        gtm1::MovingParts mp;
        for (const Value& a : lx["animators"].items()) {
            gtm1::MovingParts::Animator an;
            an.type = u16(a["type"].integer(0));
            an.speed = float(a["speed"].number(0)), an.start = float(a["start"].number(0));
            an.first = u16(a["first"].integer(0)), an.end = u16(a["end"].integer(0));
            mp.animators.push_back(an);
        }
        std::map<int, int> animator_of; // the nodes the animators' channels move -> animator
        if (const Value* parts = child_with("movingParts"))
            for (const Value& nn : (*parts)["children"].items()) {
                const Value& nv = nodes[size_t(nn.integer())];
                gtm1::MovingParts::Node mn;
                mn.node = u32(nv["extras"]["gt3r"]["node"].integer(0));
                mn.lod = nv["extras"]["gt3r"]["lod"].integer(0);
                for (const Value& dn : nv["children"].items()) {
                    const Value& dv = nodes[size_t(dn.integer())];
                    const Value& dx = dv["extras"]["gt3r"]["draw"];
                    gtm1::MovingParts::Draw d;
                    d.animator = dx["animator"].integer(-1);
                    if (d.animator >= int(mp.animators.size())) throw FormatError("glTF: a moving part's animator is missing");
                    d.has_matrix = dx["placed"].boolean();
                    // The node's matrix, or its translation, rotation and scale (as a 3D program writes it). None: the
                    // identity, as it is.
                    if (d.has_matrix && (dv.has("matrix") || dv.has("translation") || dv.has("rotation") || dv.has("scale"))) {
                        const Mat4 m = node_matrix(dv);
                        for (int c = 0; c < 4; ++c)
                            for (int r = 0; r < 4; ++r) {
                                const float t[4] = {-1, 1, -1, 1};
                                d.matrix[size_t(c * 4 + r)] = m.m[c * 4 + r] * t[r] * t[c];
                            }
                    }
                    d.morph = float(dx["morph"].number(0));
                    d.base = u32(dx["base"].integer(0));
                    const int pieces = dx["pieces"].integer(0);
                    if (pieces < 0 || pieces > 65536) throw FormatError("glTF: bad moving part");
                    d.pieces.resize(size_t(pieces));
                    auto read_piece = [&](const Value& holder, size_t j) {
                        if (!holder.has("mesh") || j >= d.pieces.size()) return;
                        scene::Mesh pm;
                        std::vector<scene::Vertex> key1;
                        read_mesh(g.doc["meshes"][size_t(holder["mesh"].integer())], pm, &key1, false);
                        gtm1::MovingParts::Piece& pc = d.pieces[j];
                        pc.key0 = std::move(pm.vertices), pc.key1 = std::move(key1);
                        pc.indices = std::move(pm.indices), pc.primitives = std::move(pm.primitives);
                    };
                    read_piece(dv, 0); // (a fixed draw's mesh is its own)
                    for (const Value& kn : dv["children"].items()) {
                        const Value& kv = nodes[size_t(kn.integer())];
                        read_piece(kv, size_t(kv["extras"]["gt3r"]["piece"].integer(0)));
                        if (d.animator >= 0) animator_of[kn.integer()] = d.animator;
                    }
                    mn.draws.push_back(std::move(d));
                }
                mp.nodes.push_back(std::move(mn));
            }
        // The animation made longer or shorter in a 3D program: the animators' speeds follow. (Its length as written:
        // the longest cycle of the file's animators, every layer's.)
        float written = 0;
        for (const Value& r : g.doc["scenes"][size_t(g.doc["scene"].integer(0))]["nodes"].items())
            for (const Value& a : nodes[size_t(r.integer())]["extras"]["gt3r"]["animators"].items())
                written = std::max(written, gltf_state::animator_period(u16(a["type"].integer(0)), float(a["speed"].number(0)),
                                                                        u16(a["first"].integer(0)), u16(a["end"].integer(0))));
        written = std::min(written, gltf_state::kMaxAnimationSeconds);
        std::map<int, float> length; // animator -> the last key of the channels that move its parts
        for (const Value& an : g.doc["animations"].items())
            for (const Value& ch : an["channels"].items()) {
                auto it = animator_of.find(ch["target"]["node"].integer(-1));
                if (it == animator_of.end()) continue;
                const Value& sm = an["samplers"][size_t(ch["sampler"].integer(-1))];
                const Value& in = g.doc["accessors"][size_t(sm["input"].integer(-1))];
                if (in["max"].size()) length[it->second] = std::max(length[it->second], float(in["max"][0].number(0)));
            }
        // (within half a frame at 24 frames a second, and 0.1 %: a 3D program keeps its keys on its frames)
        for (const auto& [ai, len] : length)
            if (written > 0 && len > 0 && std::fabs(len - written) > 1.0f / 48 + written * 1e-3f)
                mp.animators[size_t(ai)].speed *= written / len;
        mp.reset();
        if (moving) *moving = std::move(mp);
        else
            for (scene::Mesh& m : mp.meshes()) model.meshes.push_back(std::move(m));
    }
    // Color animations (docs/formats/gltf.md "Color animations").
    if (layer_root && clut_sets && lx["colorSets"].size()) {
        std::map<std::pair<int, int>, std::vector<u32>> colors; // (set, animation) -> its picture's texels
        std::map<std::pair<int, int>, std::pair<u32, u32>> sizes;
        if (const Value* holder = child_with("colorAnimations"))
            for (const Value& qn : (*holder)["children"].items()) {
                const Value& qv = nodes[size_t(qn.integer())];
                const Value& cx = qv["extras"]["gt3r"]["colors"];
                if (!cx.is_object() || !qv.has("mesh")) continue;
                const Value& prim = g.doc["meshes"][size_t(qv["mesh"].integer())]["primitives"][0];
                const Value& mat = g.doc["materials"][size_t(prim["material"].integer(-1))];
                const int t = mat["pbrMetallicRoughness"]["baseColorTexture"]["index"].integer(-1);
                if (t < 0) continue;
                scene::Texture tx;
                decode(t, tx);
                const std::pair<int, int> key{cx["set"].integer(-1), cx["animation"].integer(-1)};
                sizes[key] = {tx.width, tx.height};
                colors[key] = std::vector<u32>(tx.rgba.begin(), tx.rgba.end());
            }
        for (size_t si = 0; si < lx["colorSets"].size(); ++si) {
            const Value& cs = lx["colorSets"][si];
            std::vector<Tex1::ClutAnimation> anims;
            for (size_t ai = 0; ai < cs["animations"].size(); ++ai) {
                const Value& av = cs["animations"][ai];
                Tex1::ClutAnimation a;
                a.group = u16(av["group"].integer(0)), a.mode = u16(av["mode"].integer(0));
                a.words = u32(av["words"].integer(0)), a.target = u32(av["target"].integer(0));
                for (size_t f = 0; f < av["seconds"].size(); ++f)
                    a.frames.push_back({float(av["seconds"][f].number(0)), u32(av["sources"][f].integer(0))});
                const std::pair<int, int> key{int(si), int(ai)};
                const auto sz = sizes.find(key);
                if (a.frames.empty() || a.words == 0 || a.words > 256 || sz == sizes.end() || sz->second.first != a.words ||
                    sz->second.second != a.frames.size())
                    throw FormatError("glTF: a color animation's picture is missing or the wrong size");
                a.colours = colors[key];
                anims.push_back(std::move(a));
            }
            std::vector<ClutTextures::Record> recs;
            for (const Value& rv : cs["records"].items()) {
                ClutTextures::Record r;
                r.index = u32(rv["texture"].integer(0));
                r.width = u32(rv["width"].integer(0)), r.height = u32(rv["height"].integer(0));
                r.tcc = rv["tcc"].boolean(), r.cpsm = u32(rv["cpsm"].integer(0));
                std::vector<u8> bytes;
                if (!gltf_state::from_base64(rv["texels"].string(), r.texels) || r.texels.size() != size_t(r.width) * r.height ||
                    !gltf_state::from_base64(rv["palette"].string(), bytes) || bytes.size() != sizeof r.palette)
                    throw FormatError("glTF: a color animation's texture is malformed");
                std::memcpy(r.palette, bytes.data(), sizeof r.palette);
                if (!gltf_state::from_base64(rv["source"].string(), bytes) || bytes.size() != sizeof r.source)
                    throw FormatError("glTF: a color animation's texture is malformed");
                std::memcpy(r.source, bytes.data(), sizeof r.source);
                for (s32 src : r.source)
                    if (src >= 0 && (size_t(src >> 16) >= anims.size() || u32(src & 0xFFFF) >= anims[size_t(src >> 16)].words))
                        throw FormatError("glTF: a color animation's texture is malformed");
                recs.push_back(std::move(r));
            }
            clut_sets->push_back({cs["firstTexture"].integer(0), ClutTextures(std::move(anims), std::move(recs))});
        }
    }
    model.compute_bounds();
    return model;
}

std::vector<std::pair<std::string, Bytes>> glb_blobs(ByteSpan d) { return GlbDocument(d).blobs(); }

std::vector<std::pair<std::string, Bytes>> GlbDocument::blobs() const {
    const Glb& g = data_->file;
    std::vector<std::pair<std::string, Bytes>> out;
    const Value& scenes = g.doc["scenes"];
    if (!scenes.size()) return out;
    for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items())
        for (const Value& b : g.doc["nodes"][size_t(n.integer())]["extras"]["gt3r"]["blobs"].items()) {
            std::vector<u8> data;
            if (!gltf_state::from_base64(b["data"].string(), data)) throw FormatError("glTF: a course section is malformed");
            out.emplace_back(b["name"].string(), std::move(data));
        }
    return out;
}

std::vector<std::string> glb_layers(ByteSpan d) { return GlbDocument(d).layers(); }

std::vector<std::string> GlbDocument::layers() const {
    const Glb& g = data_->file;
    std::vector<std::string> out;
    const Value& scenes = g.doc["scenes"];
    if (!scenes.size()) return out;
    for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items())
        if (std::string l = layer_of(g.doc["nodes"][size_t(n.integer())]); !l.empty()) out.push_back(std::move(l));
    if (out.empty()) return out;
    // Then the roots made by hand that are layers by their name (layer_root_of).
    for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items()) {
        const Value& node = g.doc["nodes"][size_t(n.integer())];
        const std::string name = plain_name(node["name"].string());
        if (made_by_hand(node) && !name.empty() && std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    }
    return out;
}

std::vector<std::string> glb_extras_problems(ByteSpan d) {
    if (d.size() < 20 || std::memcmp(d.data(), "glTF", 4) != 0) throw FormatError("not a binary glTF (.glb) file");
    const u32 len = rd32(d, 12);
    if (20 + u64(len) > d.size() || rd32(d, 16) != 0x4E4F534A) throw FormatError("glTF: no JSON chunk");
    const Value doc = Value::parse(std::string_view(reinterpret_cast<const char*>(d.data()) + 20, len));
    std::vector<std::string> out;
    std::function<void(const std::string&, const Value&)> walk = [&](const std::string& at, const Value& v) {
        switch (v.type()) {
        case Value::Type::Number:
            // (a whole number is written without a point, and read back as an integer of 32 bits)
            if (v.number() == std::floor(v.number()) && std::fabs(v.number()) < 1e15 &&
                (v.number() < -2147483648.0 || v.number() > 2147483647.0))
                out.push_back(at + ": a whole number outside 32 bits");
            break;
        case Value::Type::Object:
            for (const auto& [k, x] : v.members()) {
                if (k.size() > 63) out.push_back(at + ": a name longer than 63 bytes");
                walk(at + "." + k, x);
            }
            break;
        case Value::Type::Array: {
            // Numbers (integers and others mixed), texts, true/false, objects or lists: one kind a list, no null.
            auto kind = [](const Value& x) {
                return x.type() == Value::Type::Number ? 0 : x.type() == Value::Type::Bool ? 1 : x.type() == Value::Type::String ? 2
                       : x.is_object() ? 3 : x.is_array() ? 4 : 5;
            };
            for (size_t i = 0; i < v.size(); ++i) {
                if (kind(v[i]) == 5) out.push_back(at + ": null in a list");
                else if (kind(v[i]) != kind(v[0])) {
                    out.push_back(at + ": a list of mixed kinds");
                    break;
                }
            }
            for (size_t i = 0; i < v.size(); ++i) walk(at + "[" + std::to_string(i) + "]", v[i]);
            break;
        }
        default: break;
        }
    };
    each_extras(doc, [&](const std::string& what, const Value& e) { walk(what + " extras", e); });
    return out;
}

// The farthest a point of a plain layer lies from the origin along an axis, meters (the lookup tables made over a road
// grow with its reach).
constexpr float kPlainReach = 32000;

GlbPlainLayer glb_plain_layer(ByteSpan d, const std::string& layer) { return GlbDocument(d).plain_layer(layer); }

GlbPlainLayer GlbDocument::plain_layer(const std::string& layer) const {
    const Glb& g = data_->file;
    const Value& nodes = g.doc["nodes"];
    GlbPlainLayer out;
    out.name = layer;
    const int root = layer_root_of(g.doc, layer);
    if (root < 0) throw FormatError("glTF: no layer \"" + layer + "\"");
    std::map<int, int> material_at; // glTF material -> out.materials
    auto material = [&](int m) {
        if (m < 0) return -1;
        auto [it, fresh] = material_at.emplace(m, int(out.materials.size()));
        if (fresh) {
            const Value& mv = g.doc["materials"][size_t(m)];
            GlbPlainMaterial pm;
            pm.name = mv["name"].string();
            const Value& f = mv["pbrMetallicRoughness"]["baseColorFactor"];
            if (f.size() >= 3)
                for (size_t k = 0; k < 3; ++k) pm.color[k] = float(f[k].number(1));
            if (mv["extras"]["gt3r"].is_object()) pm.extras = mv["extras"]["gt3r"].dump();
            out.materials.push_back(std::move(pm));
        }
        return it->second;
    };
    std::function<void(int, const Mat4&, int)> visit = [&](int n, const Mat4& parent, int depth) {
        if (depth > 64) throw FormatError("glTF: node hierarchy too deep");
        const Value& node = nodes[size_t(n)];
        if (!node.is_object()) throw FormatError("glTF: missing node");
        const Mat4 world = parent * node_matrix(node);
        if (node.has("mesh")) {
            const Value& mv = g.doc["meshes"][size_t(node["mesh"].integer())];
            if (!mv.is_object()) throw FormatError("glTF: missing mesh");
            GlbPlainMesh mesh;
            mesh.name = node["name"].string();
            std::map<int, u32> base_of; // POSITION accessor -> its first vertex
            std::map<std::string, size_t> attribute_at;
            for (const Value& prim : mv["primitives"].items()) {
                const int mode = int(prim["mode"].integer(4));
                if (mode < 1 || mode > 4) continue; // (triangles and lines)
                const Value& attrs = prim["attributes"];
                if (!attrs.has("POSITION")) continue;
                const int pa = attrs["POSITION"].integer();
                const Glb::Accessor pos = g.accessor(pa);
                auto [bit, fresh] = base_of.emplace(pa, u32(mesh.positions.size() / 3));
                const u32 base = bit->second;
                if (fresh) {
                    for (size_t i = 0; i < pos.count; ++i) {
                        float p[3], q[3];
                        pos.read_float3(i, p);
                        world.point(p, q);
                        for (float v : q)
                            if (!(std::fabs(v) <= kPlainReach))
                                throw FormatError("layer \"" + layer + "\": \"" + mesh.name + "\" has a point more than " +
                                                  std::to_string(int(kPlainReach / 1000)) + " km from the origin");
                        mesh.positions.insert(mesh.positions.end(), {-q[0], q[1], -q[2]}); // (back into GT3's axes)
                    }
                    const size_t total = mesh.positions.size() / 3;
                    for (const auto& [name, v] : attrs.members()) {
                        if (name.empty() || name[0] != '_') continue;
                        const Glb::Accessor a = g.accessor(v.integer());
                        if (a.count != pos.count) throw FormatError("glTF: attribute " + name + " has the wrong count");
                        auto [ait, added] = attribute_at.emplace(name, mesh.attributes.size());
                        if (added) mesh.attributes.push_back({name, int(a.comps), {}});
                        GlbPlainAttribute& at = mesh.attributes[ait->second];
                        if (at.components != int(a.comps)) throw FormatError("glTF: attribute " + name + " changes its type");
                        at.values.resize(size_t(base) * a.comps, NAN);
                        for (size_t i = 0; i < a.count; ++i)
                            for (size_t c = 0; c < a.comps; ++c) at.values.push_back(a.get(i, c));
                        at.values.resize(total * a.comps, NAN);
                    }
                    for (GlbPlainAttribute& at : mesh.attributes) at.values.resize(total * size_t(at.components), NAN);
                }
                GlbPlainPrimitive p;
                p.material = material(prim["material"].integer(-1));
                if (prim.has("indices")) {
                    const Glb::Accessor ia = g.accessor(prim["indices"].integer());
                    for (size_t i = 0; i < ia.count; ++i) {
                        const u32 k = ia.index(i);
                        if (k >= pos.count) throw FormatError("glTF: index out of range");
                        p.indices.push_back(base + k);
                    }
                } else {
                    for (u32 i = 0; i < pos.count; ++i) p.indices.push_back(base + i);
                }
                if (mode == 4) {
                    p.indices.resize(p.indices.size() / 3 * 3);
                } else {
                    p.lines = true;
                    if (mode == 1) p.indices.resize(p.indices.size() / 2 * 2);
                    else { // LINE_STRIP (3), LINE_LOOP (2): as pairs
                        std::vector<u32> pairs;
                        for (size_t i = 0; i + 1 < p.indices.size(); ++i) pairs.insert(pairs.end(), {p.indices[i], p.indices[i + 1]});
                        if (mode == 2 && p.indices.size() > 2) pairs.insert(pairs.end(), {p.indices.back(), p.indices.front()});
                        p.indices = std::move(pairs);
                    }
                }
                mesh.primitives.push_back(std::move(p));
            }
            if (!mesh.primitives.empty()) out.meshes.push_back(std::move(mesh));
        } else if (!node.has("children") || !node["children"].size()) {
            GlbPlainEmpty e;
            e.name = node["name"].string();
            // (the axis from a point 1 km along it: one 1 m along it would lose the yaw's last digits to the place's
            // rounding kilometres from the origin)
            float o[3] = {0, 0, 0}, q[3], f[3] = {0, 0, -1000}, fq[3];
            world.point(o, q);
            world.point(f, fq);
            for (float v : q)
                if (!(std::fabs(v) <= kPlainReach)) throw FormatError("layer \"" + layer + "\": \"" + e.name + "\" is too far from the origin");
            e.position = {-q[0], q[1], -q[2]};
            // (the -z axis turned: (-sin yaw, 0, -cos yaw) in glTF's axes)
            e.yaw = std::atan2(-(fq[0] - q[0]), -(fq[2] - q[2]));
            if (node["extras"]["gt3r"].is_object()) e.extras = node["extras"]["gt3r"].dump();
            out.empties.push_back(std::move(e));
        }
        for (const Value& c : node["children"].items()) visit(c.integer(), world, depth + 1);
    };
    if (layer_of(nodes[size_t(root)]).empty() && nodes[size_t(root)].has("mesh")) visit(root, Mat4{}, 0); // (made by hand: a mesh itself)
    else
        for (const Value& c : nodes[size_t(root)]["children"].items()) visit(c.integer(), node_matrix(nodes[size_t(root)]), 0);
    return out;
}

Bytes reencode_glb_images(ByteSpan d, u32 max_dim) {
    if (d.size() < 20 || std::memcmp(d.data(), "glTF", 4) != 0) throw FormatError("not a binary glTF (.glb) file");
    if (rd32(d, 4) != 2) throw FormatError("glTF: only version 2 is supported");
    json::Value doc;
    bool have_doc = false;
    Bytes bin;
    size_t o = 12;
    while (o + 8 <= d.size()) {
        const u32 len = rd32(d, o), type = rd32(d, o + 4);
        if (o + 8 + len > d.size()) throw FormatError("glTF: truncated chunk");
        ByteSpan body = d.subspan(o + 8, len);
        if (type == 0x4E4F534A) {
            doc = json::Value::parse(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()));
            have_doc = true;
        } else if (type == 0x004E4942 && bin.empty()) {
            bin.assign(body.begin(), body.end());
        }
        o += 8 + ((len + 3) & ~3u);
    }
    if (!have_doc || !doc.is_object()) throw FormatError("glTF: no JSON chunk");
    // The views accessors read (geometry): never zeroed, even if an image shares one.
    std::vector<bool> geometry(doc["bufferViews"].size(), false);
    for (const json::Value& a : doc["accessors"].items())
        if (const int v = a["bufferView"].integer(-1); v >= 0 && size_t(v) < geometry.size()) geometry[size_t(v)] = true;
    auto view_range = [&](int v, size_t& off, size_t& len) {
        const json::Value& bv = doc["bufferViews"][size_t(v)];
        if (!bv.is_object() || bv["buffer"].integer() != 0) return false;
        off = Glb::size_of(bv["byteOffset"], bin.size(), "buffer view offset");
        len = Glb::size_of(bv["byteLength"], bin.size() - off, "buffer view length");
        return true;
    };
    std::vector<std::pair<size_t, size_t>> old_images; // ranges to zero
    std::vector<Bytes> fresh;                          // each image's new PNG, in image order
    const Bytes white = encode_png(1, 1, {0xFFFFFFFFu});
    for (const json::Value& im : doc["images"].items()) {
        Bytes png = white;
        if (im.has("bufferView")) {
            const int v = im["bufferView"].integer(-1);
            size_t off = 0, len = 0;
            if (v >= 0 && size_t(v) < geometry.size() && view_range(v, off, len)) {
                if (im["mimeType"].string() == "image/png" || im["mimeType"].string().empty()) {
                    const PngImage p = decode_png(ByteSpan(bin).subspan(off, len), max_dim);
                    png = encode_png(p.width, p.height, p.rgba);
                }
                if (!geometry[size_t(v)]) old_images.emplace_back(off, len);
            }
        }
        fresh.push_back(std::move(png));
    }
    for (const auto& [off, len] : old_images) std::fill(bin.begin() + std::ptrdiff_t(off), bin.begin() + std::ptrdiff_t(off + len), u8(0));
    // The new images at the end of the buffer, each in a view of its own.
    json::Value* images = doc.member("images");
    for (size_t i = 0; images && i < fresh.size(); ++i) {
        while (bin.size() % 4) bin.push_back(0);
        json::Value view = json::Value::empty_object();
        view.set("buffer", json::Value::of_number(0));
        view.set("byteOffset", json::Value::of_number(double(bin.size())));
        view.set("byteLength", json::Value::of_number(double(fresh[i].size())));
        bin.insert(bin.end(), fresh[i].begin(), fresh[i].end());
        json::Value* views = doc.member("bufferViews");
        const size_t index = views ? views->size() : 0;
        if (views) views->push(std::move(view));
        else {
            json::Value arr;
            arr.push(std::move(view));
            doc.set("bufferViews", std::move(arr));
        }
        json::Value* im = images->item(i);
        im->erase("uri");
        im->set("bufferView", json::Value::of_number(double(index)));
        im->set("mimeType", json::Value::of_string("image/png"));
    }
    while (bin.size() % 4) bin.push_back(0);
    // One buffer: the GLB's own.
    json::Value buffer = json::Value::empty_object();
    buffer.set("byteLength", json::Value::of_number(double(bin.size())));
    if (json::Value* buffers = doc.member("buffers"); buffers && buffers->item(0)) {
        *buffers->item(0) = buffer;
    } else {
        json::Value arr;
        arr.push(std::move(buffer));
        doc.set("buffers", std::move(arr));
    }
    std::string text = doc.dump();
    while (text.size() % 4) text += ' ';
    Bytes out;
    auto put32 = [&](u32 v) {
        for (int k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
    };
    out.insert(out.end(), {'g', 'l', 'T', 'F'});
    put32(2);
    put32(u32(12 + 8 + text.size() + 8 + bin.size()));
    put32(u32(text.size()));
    put32(0x4E4F534A);
    out.insert(out.end(), text.begin(), text.end());
    put32(u32(bin.size()));
    put32(0x004E4942);
    out.insert(out.end(), bin.begin(), bin.end());
    return out;
}

std::vector<std::string> glb_image_warnings(ByteSpan d) {
    std::vector<std::string> out;
    if (d.size() < 20 || std::memcmp(d.data(), "glTF", 4) != 0) return out;
    json::Value doc;
    size_t o = 12;
    while (o + 8 <= d.size()) {
        const u32 len = rd32(d, o), type = rd32(d, o + 4);
        if (o + 8 + len > d.size()) return out;
        if (type == 0x4E4F534A) {
            try {
                doc = json::Value::parse(std::string_view(reinterpret_cast<const char*>(d.data() + o + 8), len));
            } catch (const std::exception&) {
                return out;
            }
            break;
        }
        o += 8 + ((len + 3) & ~3u);
    }
    for (size_t i = 0; i < doc["images"].size(); ++i) {
        const json::Value& im = doc["images"][i];
        const std::string mime = im["mimeType"].string();
        const std::string which = "texture " + (im["name"].string().empty() ? std::to_string(i)
                                                                            : "\"" + im["name"].string().substr(0, 40) + "\"");
        if (!im.has("bufferView")) out.push_back(which + ": separate file, shows white (embed it)");
        else if (!mime.empty() && mime != "image/png")
            out.push_back(which + ": " + (mime.find("jp") != std::string::npos ? std::string("JPEG") : mime) +
                          ", shows white (use PNG)");
    }
    return out;
}

std::vector<std::string> glb_image_warnings(Reader& file) {
    constexpr u64 kStart = 64 << 10; // (the example mod car has 12 KB of JSON)
    const u64 size = file.size();
    Bytes d = file.read_at(0, size_t(std::min(size, kStart)));
    if (d.size() < 20 || std::memcmp(d.data(), "glTF", 4) != 0) return {};
    const u64 first_end = 20 + u64(rd32(d, 12));
    if (first_end > size) return {}; // cut short
    const size_t want = size_t(rd32(d, 16) == 0x4E4F534A ? first_end : size), have = std::min(d.size(), want);
    d.resize(want);
    if (want > have) file.read_at(have, d.data() + have, want - have);
    return glb_image_warnings(ByteSpan(d));
}

} // namespace gt3r
