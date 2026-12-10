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
        void read_float3(size_t i, float out[3]) const {
            if (ctype == 5126) {
                std::memcpy(out, base + i * stride, 12);
                return;
            }
            out[0] = get(i, 0), out[1] = get(i, 1), out[2] = get(i, 2);
        }
        void read_float2(size_t i, float out[2]) const {
            if (ctype == 5126) {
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

bool same_material(const scene::Material& a, const scene::Material& b) {
    return a.valid == b.valid && a.specular_local == b.specular_local && a.shininess == b.shininess && a.scale == b.scale &&
           std::memcmp(a.ambient, b.ambient, sizeof(a.ambient)) == 0 && std::memcmp(a.diffuse, b.diffuse, sizeof(a.diffuse)) == 0 &&
           std::memcmp(a.specular, b.specular, sizeof(a.specular)) == 0 && std::memcmp(a.emission, b.emission, sizeof(a.emission)) == 0 &&
           std::memcmp(a.lamp_emission, b.lamp_emission, sizeof(a.lamp_emission)) == 0;
}

bool same_primitive_state(const scene::Primitive& a, const scene::Primitive& b) {
    return a.texture == b.texture && a.flags == b.flags && a.alpha_ref == b.alpha_ref && a.env_rows == b.env_rows &&
           a.env_kind == b.env_kind && a.env_point == b.env_point && a.under_ref == b.under_ref && a.under_alpha == b.under_alpha &&
           a.fog_own == b.fog_own && a.recipe == b.recipe && same_material(a.material, b.material) &&
           std::memcmp(a.env_c0, b.env_c0, sizeof(a.env_c0)) == 0 && std::memcmp(a.env_c1, b.env_c1, sizeof(a.env_c1)) == 0 &&
           std::memcmp(a.env_point_pos, b.env_point_pos, sizeof(a.env_point_pos)) == 0 &&
           std::memcmp(a.env_alpha, b.env_alpha, sizeof(a.env_alpha)) == 0 &&
           std::memcmp(a.uv_region, b.uv_region, sizeof(a.uv_region)) == 0 &&
           std::memcmp(a.fog_rgb, b.fog_rgb, sizeof(a.fog_rgb)) == 0;
}

// Merges opaque primitives (or all additive primitives when `all_additive`) that share identical
// draw state into contiguous index runs, reducing draw calls and uniform uploads on multi-part
// mod exports without changing any rendered pixel. Blended primitives keep their exact order.
void merge_mesh_primitives(scene::Mesh& mesh, bool all_additive) {
    if (mesh.primitives.size() <= 1) return;
    constexpr u32 kBlended = scene::kAlphaBlend | scene::kAdditive | scene::kMultiplyDest | scene::kAlphaOnly | scene::kDepthOnly;
    std::vector<scene::Primitive> merged;
    std::vector<std::vector<size_t>> groups;
    std::vector<size_t> blended;
    for (size_t i = 0; i < mesh.primitives.size(); ++i) {
        const scene::Primitive& p = mesh.primitives[i];
        if (!all_additive && (p.flags & kBlended)) {
            blended.push_back(i);
            continue;
        }
        size_t g = 0;
        for (; g < merged.size(); ++g)
            if (same_primitive_state(merged[g], p)) break;
        if (g == merged.size()) {
            merged.push_back(p);
            groups.emplace_back();
        }
        groups[g].push_back(i);
    }
    const size_t new_count = merged.size() + blended.size();
    if (new_count == mesh.primitives.size()) return;

    std::vector<u32> new_indices;
    new_indices.reserve(mesh.indices.size());
    std::vector<scene::Primitive> out_prims;
    out_prims.reserve(new_count);
    for (size_t g = 0; g < merged.size(); ++g) {
        scene::Primitive dst = merged[g];
        dst.first_index = u32(new_indices.size());
        for (size_t pi : groups[g]) {
            const scene::Primitive& src = mesh.primitives[pi];
            new_indices.insert(new_indices.end(), mesh.indices.begin() + ptrdiff_t(src.first_index),
                               mesh.indices.begin() + ptrdiff_t(src.first_index + src.index_count));
        }
        dst.index_count = u32(new_indices.size()) - dst.first_index;
        out_prims.push_back(dst);
    }
    for (size_t pi : blended) {
        scene::Primitive dst = mesh.primitives[pi];
        dst.first_index = u32(new_indices.size());
        new_indices.insert(new_indices.end(), mesh.indices.begin() + ptrdiff_t(mesh.primitives[pi].first_index),
                           mesh.indices.begin() + ptrdiff_t(mesh.primitives[pi].first_index + mesh.primitives[pi].index_count));
        out_prims.push_back(dst);
    }
    mesh.indices = std::move(new_indices);
    mesh.primitives = std::move(out_prims);
}

struct CacheOptScratch {
    std::vector<u32> live, adj_off, adj, used, out;
    std::vector<s8> cache_pos;
    std::vector<float> vscore, tscore;
    std::vector<u8> emitted;
};

// Tom Forsyth's linear-speed post-transform vertex cache optimizer (32-entry LRU cache) on a
// triangle list `tri_indices` referencing vertices in `0..vertex_count - 1`.
void optimize_primitive_cache(u32* tri_indices, u32 index_count, u32 vertex_count, CacheOptScratch& sc) {
    const u32 tri_count = index_count / 3;
    if (tri_count < 256 || vertex_count == 0) return;

    constexpr int kCacheSize = 32;
    struct Tables {
        float cache[kCacheSize];
        float valence[33];
        Tables() {
            for (int i = 0; i < kCacheSize; ++i) {
                if (i < 3) cache[i] = 0.75f;
                else {
                    const float s = 1.0f - float(i - 3) / float(kCacheSize - 3);
                    cache[i] = std::pow(s, 1.5f);
                }
            }
            valence[0] = 0.0f;
            for (int i = 1; i <= 32; ++i) valence[i] = 2.0f * std::pow(float(i), -0.5f);
        }
    };
    static const Tables kTab;
    auto vertex_score = [](int cache_pos, u32 live) -> float {
        if (live == 0) return -1.0f;
        float s = cache_pos >= 0 && cache_pos < kCacheSize ? kTab.cache[cache_pos] : 0.0f;
        s += live <= 32 ? kTab.valence[live] : 2.0f * std::pow(float(live), -0.5f);
        return s;
    };

    if (sc.live.size() < vertex_count) {
        sc.live.assign(vertex_count, 0);
        sc.adj_off.resize(vertex_count, 0);
        sc.cache_pos.assign(vertex_count, -1);
        sc.vscore.resize(vertex_count, -1.0f);
    }
    u32* live = sc.live.data();
    u32* adj_off = sc.adj_off.data();
    s8* cache_pos = sc.cache_pos.data();
    float* vscore = sc.vscore.data();

    sc.used.clear();
    for (u32 i = 0; i < tri_count * 3; ++i) {
        const u32 v = tri_indices[i];
        if (live[v]++ == 0) sc.used.push_back(v);
    }
    u32 total_adj = 0;
    for (u32 v : sc.used) {
        adj_off[v] = total_adj;
        total_adj += live[v];
        live[v] = 0; // reuse live[] as fill cursor
    }
    sc.adj.resize(total_adj);
    u32* adj = sc.adj.data();
    for (u32 t = 0; t < tri_count; ++t) {
        const u32 v0 = tri_indices[3 * t], v1 = tri_indices[3 * t + 1], v2 = tri_indices[3 * t + 2];
        adj[adj_off[v0] + live[v0]++] = t;
        adj[adj_off[v1] + live[v1]++] = t;
        adj[adj_off[v2] + live[v2]++] = t;
    }

    for (u32 v : sc.used) vscore[v] = vertex_score(-1, live[v]);

    sc.tscore.resize(tri_count);
    float* tscore = sc.tscore.data();
    u32 best_t = 0;
    float best_s = -1.0f;
    for (u32 t = 0; t < tri_count; ++t) {
        const float s = vscore[tri_indices[3 * t]] + vscore[tri_indices[3 * t + 1]] + vscore[tri_indices[3 * t + 2]];
        tscore[t] = s;
        if (s > best_s) best_s = s, best_t = t;
    }

    sc.emitted.assign(tri_count, 0);
    u8* emitted = sc.emitted.data();
    sc.out.resize(tri_count * 3);
    u32* out = sc.out.data();
    u32 cache[kCacheSize + 3];
    int cache_len = 0;
    u32 scan = 0;

    for (u32 out_t = 0; out_t < tri_count; ++out_t) {
        if (best_s < 0.0f) {
            while (scan < tri_count && emitted[scan]) ++scan;
            if (scan >= tri_count) break;
            best_t = scan;
        }
        const u32 t = best_t;
        emitted[t] = 1;
        const u32 v0 = tri_indices[3 * t], v1 = tri_indices[3 * t + 1], v2 = tri_indices[3 * t + 2];
        out[3 * out_t + 0] = v0;
        out[3 * out_t + 1] = v1;
        out[3 * out_t + 2] = v2;

        const u32 tv[3] = {v0, v1, v2};
        for (int k = 0; k < 3; ++k) {
            const u32 v = tv[k];
            // Swap-remove emitted triangle `t` from v's live adjacency list.
            u32& cnt = live[v];
            u32* list = adj + adj_off[v];
            for (u32 ai = 0; ai < cnt; ++ai) {
                if (list[ai] == t) {
                    list[ai] = list[--cnt];
                    break;
                }
            }
            int pos = cache_pos[v];
            if (pos < 0) pos = cache_len++;
            for (int j = pos; j > 0; --j) {
                cache[j] = cache[j - 1];
                cache_pos[cache[j]] = s8(j);
            }
            cache[0] = v;
            cache_pos[v] = 0;
        }

        best_s = -1.0f;
        int write_pos = 0;
        for (int j = 0; j < cache_len; ++j) {
            const u32 v = cache[j];
            const u32 cnt = live[v];
            const bool evicted = j >= kCacheSize || cnt == 0;
            if (evicted) {
                cache_pos[v] = -1;
            } else {
                cache[write_pos] = v;
                cache_pos[v] = s8(write_pos);
                ++write_pos;
            }
            if (cnt == 0) {
                vscore[v] = -1.0f;
                continue;
            }
            const float ns = vertex_score(evicted ? -1 : cache_pos[v], cnt);
            const float delta = ns - vscore[v];
            vscore[v] = ns;
            const u32* list = adj + adj_off[v];
            if (evicted) {
                if (delta != 0.0f)
                    for (u32 ai = 0; ai < cnt; ++ai) tscore[list[ai]] += delta;
            } else {
                for (u32 ai = 0; ai < cnt; ++ai) {
                    const u32 nt = list[ai];
                    const float ts = (tscore[nt] += delta);
                    if (ts > best_s) best_s = ts, best_t = nt;
                }
            }
        }
        cache_len = write_pos;
    }
    for (int j = 0; j < cache_len; ++j) cache_pos[cache[j]] = -1;
    for (u32 v : sc.used) live[v] = 0;
    std::memcpy(tri_indices, out, sc.out.size() * sizeof(u32));
}

// Optimizes triangle order for GPU post-transform vertex cache and remaps vertices in sequential
// first-use order (improving mobile DRAM vertex-fetch locality and dropping unreferenced vertices).
void optimize_mesh_locality(scene::Mesh& mesh) {
    if (mesh.vertices.empty() || mesh.indices.size() < 3 * 256) return;
    const u32 nv = u32(mesh.vertices.size());
    CacheOptScratch sc;
    for (const scene::Primitive& p : mesh.primitives) {
        if (p.first_index + p.index_count <= mesh.indices.size())
            optimize_primitive_cache(mesh.indices.data() + p.first_index, p.index_count, nv, sc);
    }
    std::vector<u32> remap(nv, ~u32(0));
    std::vector<scene::Vertex> new_verts;
    new_verts.reserve(nv);
    for (u32& idx : mesh.indices) {
        u32 r = remap[idx];
        if (r == ~u32(0)) {
            r = u32(new_verts.size());
            remap[idx] = r;
            new_verts.push_back(mesh.vertices[idx]);
        }
        idx = r;
    }
    mesh.vertices = std::move(new_verts);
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
    bool any_gt3r_extras = false;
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
        any_gt3r_extras |= ours;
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
        body.vertices.resize(first + pos.count);
        const u32 const_color = rgba8(base[0], base[1], base[2], base[3]);
        const u32 const_plain = rgba8(1, 1, 1, base[3]);
        if (parts) part.plain.resize(pos.count);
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
                for (size_t k = 0; k < std::min<size_t>(col->comps, 4); ++k) c[k] *= col->get(i, k);
                v.color = rgba8(c[0], c[1], c[2], c[3]);
                if (parts) {
                    float w[3] = {1, 1, 1};
                    for (size_t k = 0; k < std::min<size_t>(col->comps, 3); ++k) w[k] = col->get(i, k);
                    part.plain[i] = rgba8(w[0], w[1], w[2], c[3]);
                }
            } else {
                v.color = const_color;
                if (parts) part.plain[i] = const_plain;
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
            const u32 efirst = u32(env.vertices.size());
            const u32 vcount = u32(body.vertices.size()) - first;
            const float w = role == Role::Glass ? 0.55f : role == Role::Metal ? 0.45f : 0.32f;
            const u32 env_col = rgba8(w, w, w, 1);
            env.vertices.resize(efirst + vcount);
            for (u32 i = 0; i < vcount; ++i) {
                scene::Vertex v = body.vertices[first + i];
                v.color = env_col;
                env.vertices[efirst + i] = v;
            }
            scene::Primitive e;
            e.first_index = u32(env.indices.size());
            env.indices.resize(e.first_index + p.index_count);
            u32* edst = env.indices.data() + e.first_index;
            const u32* esrc = body.indices.data() + p.first_index;
            for (u32 k = 0; k < p.index_count; ++k) edst[k] = esrc[k] - first + efirst;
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
    // External mod .glb files (no exported gt3r packet state, and not building livery templates):
    // merge identical-state opaque/additive primitives and optimize triangle/vertex cache locality.
    if (!any_gt3r_extras && (!parts || opt.livery != nullptr)) {
        merge_mesh_primitives(body, false);
        optimize_mesh_locality(body);
        if (!env.indices.empty()) {
            merge_mesh_primitives(env, true);
            optimize_mesh_locality(env);
        }
    }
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
                            std::vector<gtm1::ClutSet>* clut_sets, GlbNative* native) {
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

    std::map<const Value*, int> native_of; // material -> GlbNative::recipes
    if (native) {
        *native = {};
        if (layer_root) native->layer = (*layer_root)["extras"]["gt3r"]["native"];
    }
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
        if (native)
            if (const Value& n = mat["extras"]["gt3r"]["native"]; n.is_object()) {
                auto [it, added] = native_of.emplace(&mat, int(native->recipes.size()));
                if (added) native->recipes.push_back(n);
                p.recipe = it->second;
            }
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

    // A glTF mesh's triangles into `mesh` (and a moving part's key frame 1 into `key1`).
    auto read_mesh = [&](const Value& gm, scene::Mesh& mesh, std::vector<scene::Vertex>* key1, bool want_surfaces) {
            if (want_surfaces) surfaces->emplace_back();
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
