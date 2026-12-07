#include "formats/model/gltf.h"

#include "formats/json.h"
#include "formats/model/gltf_state.h"
#include "formats/model/gtm1.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <string_view>
#include <tuple>
#include <unordered_map>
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

// A mesh's exact copy (mesh extras "exact", docs/formats/gltf.md "Exact copies"). Empty `vertices`: none, or
// malformed.
struct ExactMesh {
    std::array<float, 16> transform{};
    std::vector<scene::Vertex> vertices, key1;
    std::vector<u32> indices;
    std::vector<std::pair<u32, u32>> ranges; // per primitive: first index, index count
    std::vector<std::string> materials;      // per primitive
};

ExactMesh decode_exact(const Value& x) {
    ExactMesh e;
    std::vector<u8> b;
    if (!x.is_object() || !gltf_state::from_base64(x["data"].string(), b) || b.size() < 80) return e;
    u32 head[4];
    std::memcpy(head, b.data(), 16);
    const u64 n = head[0], keys = head[1] ? 2 : 1, ni = head[2], np = head[3];
    if (head[1] > 1 || u64(b.size()) != 80 + n * keys * sizeof(scene::Vertex) + ni * 4 + np * 8 || x["materials"].size() != np)
        return e;
    const u8* q = b.data() + 16;
    std::memcpy(e.transform.data(), q, 64), q += 64;
    std::vector<scene::Vertex> v(static_cast<size_t>(n));
    std::memcpy(v.data(), q, size_t(n) * sizeof(scene::Vertex)), q += n * sizeof(scene::Vertex);
    if (keys == 2) {
        e.key1.resize(size_t(n));
        std::memcpy(e.key1.data(), q, size_t(n) * sizeof(scene::Vertex)), q += n * sizeof(scene::Vertex);
    }
    e.indices.resize(size_t(ni));
    std::memcpy(e.indices.data(), q, size_t(ni) * 4), q += ni * 4;
    for (u32 i : e.indices)
        if (i >= n) return {};
    for (u64 k = 0; k < np; ++k, q += 8) {
        u32 r[2];
        std::memcpy(r, q, 8);
        if (u64(r[0]) + r[1] > ni || r[1] % 3) return {};
        e.ranges.emplace_back(r[0], r[1]);
        e.materials.push_back(x["materials"][size_t(k)].string());
    }
    e.vertices = std::move(v);
    return e;
}

// True when glTF mesh `gm` still draws exact copy `e`'s triangles: per material (by name) the same triangles,
// positions bit for bit (and a moving part's second key frame's), texture coordinates within float rounding, and
// at each place the same colors within 2/255. (A 3D program may start a triangle at another corner, merge and
// split primitives and vertices, drop the colors' alpha and recompute normals; it may also hand the colors of
// triangles drawn in one place to one another.)
bool exact_matches(const Glb& g, const Value& gm, const ExactMesh& e) {
    struct Corner {
        float pos[3], uv[2], col[3], key1[3];
    };
    struct Tri {
        Corner c[3];
        bool used = false;
    };
    auto z = [](float f) { return f + 0.0f; }; // (-0 as 0)
    // Corners in the rotation whose positions come first in order.
    auto canonical = [&](Corner* c) {
        auto seq = [&](int r) {
            std::array<float, 9> s;
            for (int k = 0; k < 3; ++k)
                for (int j = 0; j < 3; ++j) s[size_t(k * 3 + j)] = z(c[(r + k) % 3].pos[j]);
            return s;
        };
        int best = 0;
        for (int r = 1; r < 3; ++r)
            if (seq(r) < seq(best)) best = r;
        std::rotate(c, c + best, c + 3);
    };
    auto place = [&](const Tri& t) {
        std::string k(36, '\0');
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                const float f = z(t.c[i].pos[j]);
                std::memcpy(&k[size_t(i * 12 + j * 4)], &f, 4);
            }
        return k;
    };
    auto near = [](float a, float b, float tol) { return std::fabs(a - b) <= tol * std::max(1.0f, std::fabs(a)); };
    const bool has_key1 = !e.key1.empty();

    std::vector<Tri> ours;
    std::vector<std::string> our_mat;
    for (size_t pi = 0; pi < e.ranges.size(); ++pi)
        for (u32 i = 0; i < e.ranges[pi].second; i += 3) {
            Tri t;
            for (int k = 0; k < 3; ++k) {
                const u32 vi = e.indices[e.ranges[pi].first + i + u32(k)];
                const scene::Vertex& v = e.vertices[vi];
                Corner& c = t.c[k];
                c.pos[0] = -v.pos[0], c.pos[1] = v.pos[1], c.pos[2] = -v.pos[2];
                c.uv[0] = v.uv[0], c.uv[1] = v.uv[1];
                for (int j = 0; j < 3; ++j) c.col[j] = float((v.color >> (8 * j)) & 0xFF) / 255.0f;
                const scene::Vertex& w = has_key1 ? e.key1[vi] : v;
                c.key1[0] = -w.pos[0], c.key1[1] = w.pos[1], c.key1[2] = -w.pos[2];
            }
            canonical(t.c);
            ours.push_back(t), our_mat.push_back(e.materials[pi]);
        }
    std::unordered_map<std::string, std::vector<size_t>> by_key; // material + place -> our triangles
    for (size_t i = 0; i < ours.size(); ++i) by_key[our_mat[i] + '\0' + place(ours[i])].push_back(i);

    std::vector<Tri> theirs;
    for (const Value& prim : gm["primitives"].items()) {
        if ((prim.has("mode") ? prim["mode"].integer() : 4) != 4) return false;
        const Value& attrs = prim["attributes"];
        if (!attrs.has("POSITION") || !prim.has("indices")) return false;
        const std::string mat = g.doc["materials"][size_t(prim["material"].integer(-1))]["name"].string();
        const Glb::Accessor pos = g.accessor(attrs["POSITION"].integer());
        std::optional<Glb::Accessor> uv, col, k1;
        if (attrs.has("TEXCOORD_0")) uv = g.accessor(attrs["TEXCOORD_0"].integer());
        if (attrs.has("COLOR_0")) col = g.accessor(attrs["COLOR_0"].integer());
        if (attrs.has("_KEY1_POSITION")) {
            if (!has_key1) return false;
            k1 = g.accessor(attrs["_KEY1_POSITION"].integer());
        }
        const Glb::Accessor ia = g.accessor(prim["indices"].integer());
        if (ia.count % 3) return false;
        for (size_t i = 0; i < ia.count; i += 3) {
            Tri t;
            for (int k = 0; k < 3; ++k) {
                const u32 vi = ia.index(i + size_t(k));
                if (vi >= pos.count || (uv && vi >= uv->count) || (col && vi >= col->count) || (k1 && vi >= k1->count)) return false;
                Corner& c = t.c[k];
                for (int j = 0; j < 3; ++j) c.pos[j] = pos.get(vi, size_t(j));
                c.uv[0] = uv ? uv->get(vi, 0) : 0, c.uv[1] = uv ? uv->get(vi, 1) : 0;
                for (int j = 0; j < 3; ++j) c.col[j] = col ? col->get(vi, size_t(j)) : 1.0f;
                for (int j = 0; j < 3; ++j) c.key1[j] = k1 ? k1->get(vi, size_t(j)) : 0;
            }
            canonical(t.c);
            auto it = by_key.find(mat + '\0' + place(t));
            if (it == by_key.end()) return false;
            bool found = false;
            for (size_t oi : it->second) {
                Tri& o = ours[oi];
                if (o.used) continue;
                bool same = true;
                for (int k = 0; k < 3 && same; ++k) {
                    same = near(o.c[k].uv[0], t.c[k].uv[0], 1e-5f) && near(o.c[k].uv[1], t.c[k].uv[1], 1e-5f);
                    for (int j = 0; j < 3 && same && k1; ++j) same = z(o.c[k].key1[j]) == z(t.c[k].key1[j]);
                }
                if (!same) continue;
                o.used = found = true;
                break;
            }
            if (!found) return false;
            theirs.push_back(t);
        }
    }
    if (theirs.size() != ours.size()) return false;
    // Colors: at each place (its corners in either winding), every one of their triangles has the colors of one of
    // ours there, corner by corner, or is white (Blender's exporter, by default, writes white for the colors of a
    // material whose shader it finds not using them).
    auto unwound = [&](Tri t) {
        std::sort(t.c, t.c + 3, [&](const Corner& a, const Corner& b) {
            return std::make_tuple(z(a.pos[0]), z(a.pos[1]), z(a.pos[2])) < std::make_tuple(z(b.pos[0]), z(b.pos[1]), z(b.pos[2]));
        });
        return t;
    };
    std::unordered_map<std::string, std::vector<size_t>> at_place;
    for (Tri& o : ours) o = unwound(o);
    for (size_t i = 0; i < ours.size(); ++i) at_place[place(ours[i])].push_back(i);
    for (const Tri& their : theirs) {
        const Tri t = unwound(their);
        bool found = true;
        for (int k = 0; k < 3 && found; ++k)
            for (int j = 0; j < 3 && found; ++j) found = t.c[k].col[j] >= 1.0f - 2.0f / 255.0f;
        if (!found)
            for (size_t oi : at_place[place(t)]) {
                const Tri& o = ours[oi];
                bool same = true;
                for (int k = 0; k < 3 && same; ++k)
                    for (int j = 0; j < 3 && same; ++j) same = std::fabs(o.c[k].col[j] - t.c[k].col[j]) <= 2.0f / 255.0f;
                if ((found = same)) break;
            }
        if (!found) return false;
    }
    return true;
}

// The layer a root node holds (export_glb_layers), "" for none.
std::string layer_of(const Value& node) { return node["extras"]["gt3r"]["layer"].string(); }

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

    scene::Mesh body, env;
    body.name = "body";
    env.name = "body_env";
    // One primitive per (material) run; vertices transformed into GT3 axes.
    auto add_primitive = [&](const Value& prim, const Mat4& world) {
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
            Glb::Accessor ia = g.accessor(prim["indices"].integer());
            for (size_t i = 0; i < ia.count; ++i) idx.push_back(ia.index(i));
        } else {
            for (size_t i = 0; i < pos.count; ++i) idx.push_back(u32(i));
        }
        for (u32 i : idx)
            if (i >= pos.count) throw FormatError("glTF: index out of range");

        const Value& mat = g.doc["materials"][size_t(prim["material"].integer(-1))];
        Role role = role_of(mat["name"].string());
        const Value& pbr = mat["pbrMetallicRoughness"];
        float base[4] = {1, 1, 1, 1};
        for (int k = 0; k < 4; ++k)
            if (pbr["baseColorFactor"].size() == 4) base[k] = float(pbr["baseColorFactor"][size_t(k)].number());
        LiveryPart part;
        std::copy(base, base + 3, part.own);
        if (role == Role::Paint && opt.paint)
            for (int k = 0; k < 3; ++k) base[k] = (*opt.paint)[size_t(k)];
        scene::Primitive state;
        float texel_scale = 1;
        const bool ours = read_state(mat, state, &texel_scale);
        int tex = pbr["baseColorTexture"].is_object() ? texture_for(pbr["baseColorTexture"]["index"].integer(), ours, texel_scale) : 0;
        float emissive[3] = {0, 0, 0};
        for (int k = 0; k < 3; ++k)
            if (mat["emissiveFactor"].size() == 3) emissive[k] = float(mat["emissiveFactor"][size_t(k)].number());
        float metallic = float(pbr["metallicFactor"].number(1)), rough = float(pbr["roughnessFactor"].number(1));
        bool blend = mat["alphaMode"].string() == "BLEND" || (role == Role::Glass && base[3] < 0.999f && !ours);
        // MASK: cut out where the alpha is under the cutoff (alpha-cut spokes, grilles).
        const bool mask = ours ? (state.flags & scene::kAlphaTest) != 0 : !blend && mat["alphaMode"].string() == "MASK";
        const float cutoff = float(mat["alphaCutoff"].number(0.5));

        // Normal matrix: inverse transpose of the upper 3x3 (uniform scale: the matrix itself).
        Mat4 nm = world;
        nm.m[12] = nm.m[13] = nm.m[14] = 0;
        u32 first = u32(body.vertices.size());
        for (size_t i = 0; i < pos.count; ++i) {
            scene::Vertex v;
            float p[3] = {pos.get(i, 0), pos.get(i, 1), pos.get(i, 2)}, q[3];
            world.point(p, q);
            v.pos[0] = -q[0], v.pos[1] = q[1], v.pos[2] = -q[2]; // glTF faces +Z; GT3 noses point to -Z
            if (nrm) {
                float n[3] = {nrm->get(i, 0), nrm->get(i, 1), nrm->get(i, 2)}, m[3];
                nm.dir(n, m);
                float l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                if (l > 0) v.normal[0] = -m[0] / l, v.normal[1] = m[1] / l, v.normal[2] = -m[2] / l;
            }
            if (uv) v.uv[0] = uv->get(i, 0), v.uv[1] = uv->get(i, 1);
            float c[4] = {base[0], base[1], base[2], base[3]};
            if (col)
                for (size_t k = 0; k < std::min<size_t>(col->comps, 4); ++k) c[k] *= col->get(i, k);
            v.color = rgba8(c[0], c[1], c[2], c[3]);
            body.vertices.push_back(v);
            if (parts) {
                float w[3] = {1, 1, 1};
                if (col)
                    for (size_t k = 0; k < std::min<size_t>(col->comps, 3); ++k) w[k] = col->get(i, k);
                part.plain.push_back(rgba8(w[0], w[1], w[2], c[3]));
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
        for (size_t t = 0; t + 2 < idx.size(); t += 3) {
            u32 a = first + idx[t], b = first + idx[t + 1], c = first + idx[t + 2];
            if (det < 0) std::swap(b, c);
            body.indices.insert(body.indices.end(), {a, b, c});
        }
        p.index_count = u32(body.indices.size()) - p.first_index;
        p.texture = tex;
        if (blend) p.flags |= scene::kAlphaBlend | scene::kNoDepthWrite;
        if (mask) p.flags |= scene::kAlphaTest, p.alpha_ref = std::clamp(cutoff, 0.0f, 1.0f);
        if (mat["doubleSided"].boolean()) p.flags |= scene::kDoubleSided;
        if (role == Role::Paint) p.flags |= scene::kTintable;
        if (role == Role::Glass) p.flags |= scene::kGlass;
        // GT3-style fixed-function material: the base colour is in the vertex colours.
        p.material.valid = true;
        float spec = role == Role::Paint   ? 0.55f
                     : role == Role::Glass ? 0.8f
                     : role == Role::Metal ? 0.7f
                                           : 0.15f + 0.4f * metallic * (1 - rough);
        for (int k = 0; k < 3; ++k) {
            p.material.ambient[k] = 0.42f;
            p.material.diffuse[k] = 0.72f;
            p.material.specular[k] = spec;
            p.material.emission[k] = role == Role::Lamp ? 0.6f : emissive[k];
        }
        if (role == Role::BrakeLamp) p.material.lamp_emission[0] = 1.2f, p.material.lamp_emission[1] = 0.25f;
        p.material.shininess = role == Role::Paint ? 24 : role == Role::Glass || role == Role::Metal ? 48 : 8 + 40 * (1 - rough);
        if (mat["extensions"].has("KHR_materials_unlit")) p.flags |= scene::kUnlit; // (vertex colours only)
        if (ours) { // the draw state as exported, exactly (the texture and the geometry are this file's)
            const u32 first_index = p.first_index, count = p.index_count;
            p = state;
            p.first_index = first_index, p.index_count = count, p.texture = tex;
        }
        if (p.index_count) body.primitives.push_back(p);
        if (parts && p.index_count) {
            part.primitive = body.primitives.size() - 1;
            part.first = first, part.count = u32(body.vertices.size()) - first;
            part.role = role;
            part.material = mat["name"].string();
            std::copy(base, base + 3, part.base);
            part.uv = uv.has_value();
            parts->push_back(std::move(part));
        }

        // Reflection pass (paint, glass and metal), like GT3's car env-map packets.
        // (Not over a cut-out: the pass would fill its holes.)
        if (opt.reflections && !explicit_env && (role == Role::Paint || role == Role::Glass || role == Role::Metal) && !mask &&
            p.index_count) {
            u32 efirst = u32(env.vertices.size());
            float w = role == Role::Glass ? 0.55f : role == Role::Metal ? 0.45f : 0.32f;
            for (u32 i = first; i < body.vertices.size(); ++i) {
                scene::Vertex v = body.vertices[i];
                v.color = rgba8(w, w, w, 1);
                env.vertices.push_back(v);
            }
            scene::Primitive e;
            e.first_index = u32(env.indices.size());
            for (u32 k = p.first_index; k < p.first_index + p.index_count; ++k) env.indices.push_back(body.indices[k] - first + efirst);
            e.index_count = p.index_count;
            e.flags = scene::kAdditive | scene::kEnvironmentMap | scene::kUnlit | scene::kNoDepthWrite |
                      (role == Role::Glass ? scene::kGlass : 0u);
            e.env_rows = true;
            for (int k = 0; k < 3; ++k) e.env_c0[k] = 1.0f, e.env_c1[k] = 0.8f; // 1 - 0.8 cos: Fresnel-like
            env.primitives.push_back(e);
        }
    };

    std::function<void(int, const Mat4&, int)> visit = [&](int n, const Mat4& parent, int depth) {
        if (depth > 64) throw FormatError("glTF: node hierarchy too deep");
        const Value& node = g.doc["nodes"][size_t(n)];
        // (a course's color animation pictures are no surfaces; a moving part's chunks not shown at the start, scaled
        // to nothing, are left out: the moving parts load as they stand at the start)
        if (node["extras"]["gt3r"]["colorAnimations"].boolean()) return;
        if (node["scale"].size() == 3 && node["scale"][0].number(1) == 0 && node["scale"][1].number(1) == 0 &&
            node["scale"][2].number(1) == 0)
            return;
        Mat4 world = parent * node_matrix(node);
        if (node.has("mesh"))
            for (const Value& prim : g.doc["meshes"][size_t(node["mesh"].integer())]["primitives"].items()) add_primitive(prim, world);
        for (const Value& c : node["children"].items()) visit(c.integer(), world, depth + 1);
    };
    // The roots of the layer asked for: by default those outside any layer and the "scenery" layer.
    auto wanted = [&](int n) {
        const std::string l = layer_of(g.doc["nodes"][size_t(n)]);
        return opt.layer.empty() ? l.empty() || l == "scenery" : l == opt.layer;
    };
    const Value& scenes = g.doc["scenes"];
    if (scenes.size()) {
        for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items())
            if (wanted(n.integer())) visit(n.integer(), Mat4{}, 0);
    } else {
        for (size_t i = 0; i < g.doc["nodes"].size(); ++i)
            if (wanted(int(i))) visit(int(i), Mat4{}, 0);
    }
    if (body.indices.empty()) throw FormatError("glTF: no triangles");
    if (opt.livery && parts) apply_livery(model, body, *parts, opt);
    model.meshes.push_back(std::move(body));
    if (!env.indices.empty()) model.meshes.push_back(std::move(env));
    model.compute_bounds();
    return model;
}

} // namespace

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

scene::Model load_glb_model(ByteSpan d, const std::string& layer, u32 max_texture_dim,
                            std::vector<std::vector<GlbSurface>>* surfaces, gtm1::MovingParts* moving,
                            std::vector<gtm1::ClutSet>* clut_sets) {
    const Glb g = parse_glb(d);
    const Value& nodes = g.doc["nodes"];
    // The layer's roots, and the root node's record of its textures.
    std::vector<int> roots;
    const Value* layer_root = nullptr;
    {
        std::vector<int> top;
        const Value& scenes = g.doc["scenes"];
        if (scenes.size())
            for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items()) top.push_back(n.integer());
        for (int n : top) {
            const std::string l = layer_of(nodes[size_t(n)]);
            if (layer.empty() ? l.empty() : l == layer) {
                if (!l.empty()) {
                    layer_root = &nodes[size_t(n)];
                    for (const Value& c : nodes[size_t(n)]["children"].items()) roots.push_back(c.integer());
                } else {
                    roots.push_back(n);
                }
            }
        }
        if (!layer.empty() && !layer_root) throw FormatError("glTF: no layer \"" + layer + "\"");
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
        PngImage png = decode_png(g.view(im["bufferView"].integer()), max_texture_dim);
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
    const Value& layer_textures = layer_root ? (*layer_root)["extras"]["gt3r"]["textures"] : Value{};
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

    std::map<std::string, int> material_named;
    for (size_t i = 0; i < g.doc["materials"].size(); ++i) material_named.emplace(g.doc["materials"][i]["name"].string(), int(i));
    // A primitive's draw state and texture from its material (and its surface).
    auto finish = [&](const Value& mat, scene::Primitive& p, scene::Mesh& mesh, bool want_surfaces) {
        const Value& pbr = mat["pbrMetallicRoughness"];
        const u32 first_index = p.first_index, index_count = p.index_count;
        if (!read_state(mat, p)) { // a material without the exported state: glTF's own fields
            const std::string mode = mat["alphaMode"].string();
            if (mode == "BLEND") p.flags |= scene::kAlphaBlend | scene::kNoDepthWrite;
            if (mode == "MASK") p.flags |= scene::kAlphaTest, p.alpha_ref = float(mat["alphaCutoff"].number(0.5));
            if (mat["doubleSided"].boolean()) p.flags |= scene::kDoubleSided;
            if (mat["extensions"].has("KHR_materials_unlit")) p.flags |= scene::kUnlit;
        }
        p.first_index = first_index, p.index_count = index_count;
        p.texture = pbr["baseColorTexture"].is_object() ? texture_index(pbr["baseColorTexture"]["index"].integer()) : -1;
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

    // A glTF mesh's triangles into `mesh` (and a moving part's key frame 1 into `key1`): its exact copy while the
    // triangles are still that copy's (then true, and the copy's transform in `exact_transform`).
    auto read_mesh = [&](const Value& gm, scene::Mesh& mesh, std::vector<scene::Vertex>* key1, bool want_surfaces,
                         std::array<float, 16>* exact_transform) -> bool {
            if (want_surfaces) surfaces->emplace_back();
            if (const Value& x = gm["extras"]["gt3r"]["exact"]; x.is_object()) {
                ExactMesh e = decode_exact(x);
                if (!e.vertices.empty() && exact_matches(g, gm, e)) {
                    mesh.vertices = e.vertices, mesh.indices = e.indices;
                    if (key1) *key1 = e.key1.empty() ? e.vertices : e.key1;
                    for (size_t i = 0; i < e.ranges.size(); ++i) {
                        scene::Primitive p;
                        p.first_index = e.ranges[i].first, p.index_count = e.ranges[i].second;
                        finish(g.doc["materials"][size_t(material_named.at(e.materials[i]))], p, mesh, want_surfaces);
                    }
                    if (exact_transform) *exact_transform = e.transform;
                    return true;
                }
            }
            std::map<std::array<int, 4>, u32> base_of; // attribute accessors -> first vertex
            for (const Value& prim : gm["primitives"].items()) {
                if ((prim.has("mode") ? prim["mode"].integer() : 4) != 4) continue;
                const Value& attrs = prim["attributes"];
                if (!attrs.has("POSITION")) continue;
                const std::array<int, 4> key{attrs["POSITION"].integer(), attrs["NORMAL"].integer(-1),
                                             attrs["TEXCOORD_0"].integer(-1), attrs["COLOR_0"].integer(-1)};
                const Value& mat = g.doc["materials"][size_t(prim["material"].integer(-1))];
                const Value& pbr = mat["pbrMetallicRoughness"];
                float base[4] = {1, 1, 1, 1};
                for (int k = 0; k < 4; ++k)
                    if (pbr["baseColorFactor"].size() == 4) base[k] = float(pbr["baseColorFactor"][size_t(k)].number());
                const bool plain = base[0] == 1 && base[1] == 1 && base[2] == 1 && base[3] == 1;
                const Glb::Accessor pos = g.accessor(key[0]);
                // (vertices shared by the primitives that read the same accessors; a base colour factor tints a copy)
                auto it = plain ? base_of.find(key) : base_of.end();
                u32 vbase = it != base_of.end() ? it->second : u32(mesh.vertices.size());
                if (it == base_of.end()) {
                    std::optional<Glb::Accessor> nrm, uv, col;
                    if (key[1] >= 0) nrm = g.accessor(key[1]);
                    if (key[2] >= 0) uv = g.accessor(key[2]);
                    if (key[3] >= 0) col = g.accessor(key[3]);
                    for (size_t i = 0; i < pos.count; ++i) {
                        scene::Vertex v;
                        v.pos[0] = -pos.get(i, 0), v.pos[1] = pos.get(i, 1), v.pos[2] = -pos.get(i, 2);
                        if (nrm && i < nrm->count) v.normal[0] = -nrm->get(i, 0), v.normal[1] = nrm->get(i, 1), v.normal[2] = -nrm->get(i, 2);
                        if (uv && i < uv->count) v.uv[0] = uv->get(i, 0), v.uv[1] = uv->get(i, 1);
                        float c[4] = {base[0], base[1], base[2], base[3]};
                        if (col && i < col->count)
                            for (size_t k = 0; k < std::min<size_t>(col->comps, 4); ++k) c[k] *= col->get(i, k);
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
                            if (kp && i < kp->count) v.pos[0] = -kp->get(i, 0), v.pos[1] = kp->get(i, 1), v.pos[2] = -kp->get(i, 2);
                            if (kn && i < kn->count) v.normal[0] = -kn->get(i, 0), v.normal[1] = kn->get(i, 1), v.normal[2] = -kn->get(i, 2);
                            if (ku && i < ku->count) v.uv[0] = ku->get(i, 0), v.uv[1] = ku->get(i, 1);
                            if (kc && i < kc->count)
                                v.color = rgba8(kc->get(i, 0), kc->get(i, 1), kc->get(i, 2), ka && i < ka->count ? ka->get(i, 0) : 1.0f);
                            if (dp && i < dp->count) v.pos[0] -= dp->get(i, 0), v.pos[1] += dp->get(i, 1), v.pos[2] -= dp->get(i, 2);
                            if (dn && i < dn->count) v.normal[0] -= dn->get(i, 0), v.normal[1] += dn->get(i, 1), v.normal[2] -= dn->get(i, 2);
                            key1->push_back(v);
                        }
                    }
                    if (plain) base_of[key] = vbase;
                }
                scene::Primitive p;
                p.first_index = u32(mesh.indices.size());
                if (prim.has("indices")) {
                    const Glb::Accessor ia = g.accessor(prim["indices"].integer());
                    for (size_t i = 0; i < ia.count; ++i) {
                        const u32 k = ia.index(i);
                        if (k >= pos.count) throw FormatError("glTF: index out of range");
                        mesh.indices.push_back(vbase + k);
                    }
                } else {
                    for (u32 i = 0; i < pos.count; ++i) mesh.indices.push_back(vbase + i);
                }
                p.index_count = u32(mesh.indices.size()) - p.first_index;
                finish(mat, p, mesh, want_surfaces);
            }
            return false;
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
            std::array<float, 16> exact{};
            const bool same = read_mesh(g.doc["meshes"][size_t(node["mesh"].integer())], mesh, nullptr, surfaces != nullptr, &exact);
            std::array<float, 16> turned; // R W R: back into GT3's axes
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) {
                    const float t[4] = {-1, 1, -1, 1};
                    turned[size_t(c * 4 + r)] = world.m[c * 4 + r] * t[r] * t[c];
                }
            bool moved = !same;
            for (size_t i = 0; i < 16 && !moved; ++i)
                moved = std::fabs(turned[i] - exact[i]) > 1e-5f * std::max(1.0f, std::fabs(exact[i]));
            if (!moved) mesh.transform = exact; // (as it was, bit for bit)
            else if (std::memcmp(world.m, Mat4{}.m, sizeof world.m) != 0) mesh.transform = turned; // (the identity as it is: turned, its 0s would be -0s)
            model.meshes.push_back(std::move(mesh));
        }
        for (const Value& c : node["children"].items()) visit(c.integer(), world, lod, depth + 1);
    };
    for (int n : roots) visit(n, Mat4{}, 0, 0);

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
                    if (d.has_matrix) { // the node's transform; as it was, bit for bit, while still that (none: the identity)
                        const Mat4 m = node_matrix(dv);
                        std::array<float, 16> turned, exact;
                        for (int c = 0; c < 4; ++c)
                            for (int r = 0; r < 4; ++r) {
                                const float t[4] = {-1, 1, -1, 1};
                                turned[size_t(c * 4 + r)] = m.m[c * 4 + r] * t[r] * t[c];
                            }
                        std::vector<u8> eb;
                        bool same = gltf_state::from_base64(dx["exactMatrix"].string(), eb) && eb.size() == 64;
                        if (same) std::memcpy(exact.data(), eb.data(), 64);
                        for (size_t i = 0; i < 16 && same; ++i)
                            same = std::fabs(turned[i] - exact[i]) <= 1e-5f * std::max(1.0f, std::fabs(exact[i]));
                        if (same) d.matrix = exact;
                        else if (dv.has("matrix") || dv.has("translation") || dv.has("rotation") || dv.has("scale")) d.matrix = turned;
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
                        read_mesh(g.doc["meshes"][size_t(holder["mesh"].integer())], pm, &key1, false, nullptr);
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

std::vector<std::pair<std::string, Bytes>> glb_blobs(ByteSpan d) {
    const Glb g = parse_glb(d);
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

std::vector<std::string> glb_layers(ByteSpan d) {
    const Glb g = parse_glb(d);
    std::vector<std::string> out;
    const Value& scenes = g.doc["scenes"];
    if (!scenes.size()) return out;
    for (const Value& n : scenes[size_t(g.doc["scene"].integer(0))]["nodes"].items())
        if (std::string l = layer_of(g.doc["nodes"][size_t(n.integer())]); !l.empty()) out.push_back(std::move(l));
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

} // namespace gt3r
