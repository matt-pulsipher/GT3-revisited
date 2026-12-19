#include "formats/model/gltf_export.h"

#include "base/app_identity.h"
#include "formats/model/gltf_state.h"
#include "formats/model/gtm1.h"
#include "formats/png_writer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {

namespace {

std::string quoted(std::string_view s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (u8(c) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", unsigned(u8(c)));
            out += b;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

// glTF faces +Z, GT3 -Z: a half turn about Y, r = (-1, 1, -1).
constexpr float kTurn[4] = {-1, 1, -1, 1};

std::string num(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.9g", std::isfinite(v) ? double(v) : 0.0);
    return b;
}

std::string list(const float* v, int n) {
    std::string out = "[";
    for (int i = 0; i < n; ++i) out += (i ? "," : "") + num(v[i]);
    return out + "]";
}

bool any_nonzero(const float* v, int n) {
    for (int i = 0; i < n; ++i)
        if (v[i] != 0) return true;
    return false;
}

// Passes drawn over other geometry are not surfaces of their own (kept with GlbExportOptions::passes).
bool exported(const scene::Primitive& p, const GlbExportOptions& opt) {
    if (p.index_count < 3) return false;
    if (opt.passes) return true;
    if (p.flags & (scene::kAlphaOnly | scene::kDepthOnly | scene::kMultiplyDest)) return false;
    if (!opt.reflections && ((p.flags & scene::kEnvironmentMap) || p.env_kind != 0)) return false;
    return true;
}

// The name load_glb gives a role by (gltf.h). `shiny_rim`: a rim that draws reflection passes (GlbExportOptions::rim).
// Passes are named for what they do, with none of the role words.
std::string role_of(const scene::Primitive& p, bool rim, bool shiny_rim) {
    if (p.flags & scene::kAlphaOnly) return "framealpha";
    if (p.flags & scene::kDepthOnly) return "depthpass";
    if (p.flags & scene::kMultiplyDest) return "multiply";
    if (p.material.valid && p.material.specular_local) return "sheen";
    if ((p.flags & scene::kEnvironmentMap) || p.env_kind != 0) return "env";
    if (rim) return shiny_rim && !(p.flags & (scene::kAlphaBlend | scene::kAdditive | scene::kAlphaTest)) ? "chrome" : "mat";
    if (p.flags & scene::kTintable) return "paint";
    const scene::Material& m = p.material;
    if (m.valid) {
        if (std::max({m.lamp_emission[0], m.lamp_emission[1], m.lamp_emission[2]}) > 0) return "brake";
        if (std::max({m.emission[0], m.emission[1], m.emission[2]}) > 0.5f) return "lamp";
        if ((p.flags & scene::kAlphaBlend) && !(p.flags & scene::kUnlit)) return "glass";
    }
    return "mat";
}

// The material's extras: the primitive's draw state that glTF's own fields do not hold (docs/formats/gltf.md).
std::string state_extras(const scene::Primitive& p, bool texel_scaled) {
    std::string e = "\"flags\":[";
    bool first = true;
    for (const gltf_state::FlagName& f : gltf_state::kFlagNames)
        if (p.flags & f.flag) e += std::string(first ? "" : ",") + quoted(f.name), first = false;
    e += "]";
    if ((p.flags & scene::kAlphaTest) || p.alpha_ref != -1) e += ",\"alphaRef\":" + num(p.alpha_ref);
    if (p.material.valid) {
        const scene::Material& m = p.material;
        e += ",\"lighting\":{\"ambient\":" + list(m.ambient, 3) + ",\"diffuse\":" + list(m.diffuse, 3) +
             ",\"specular\":" + list(m.specular, 3) + ",\"emission\":" + list(m.emission, 3) +
             ",\"lampEmission\":" + list(m.lamp_emission, 3) + ",\"shininess\":" + num(m.shininess) +
             ",\"scale\":" + num(m.scale) + ",\"localViewer\":" + (m.specular_local ? "true" : "false") + "}";
    }
    const float c0[3] = {1, 1, 1}, a[2] = {1, 0};
    if (p.env_kind != 0 || p.env_rows || std::memcmp(p.env_c0, c0, sizeof c0) != 0 || any_nonzero(p.env_c1, 3) ||
        std::memcmp(p.env_alpha, a, sizeof a) != 0 || p.env_point || any_nonzero(p.env_point_pos, 3)) {
        e += ",\"environment\":{\"kind\":" + std::to_string(int(p.env_kind)) + ",\"rows\":" + (p.env_rows ? "true" : "false") +
             ",\"c0\":" + list(p.env_c0, 3) + ",\"c1\":" + list(p.env_c1, 3) + ",\"alpha\":" + list(p.env_alpha, 2);
        if (p.env_point || any_nonzero(p.env_point_pos, 3)) {
            const float pt[3] = {-p.env_point_pos[0], p.env_point_pos[1], -p.env_point_pos[2]}; // (glTF's axes)
            e += ",\"point\":" + list(pt, 3) + ",\"pointSet\":" + (p.env_point ? "true" : "false");
        }
        e += "}";
    }
    if (p.under_ref != -1 || p.under_alpha != 0)
        e += ",\"under\":{\"ref\":" + num(p.under_ref) + ",\"alpha\":" + num(p.under_alpha) + "}";
    if (any_nonzero(p.uv_region, 4)) e += ",\"uvRegion\":" + list(p.uv_region, 4);
    if (p.fog_own) e += ",\"fog\":" + list(p.fog_rgb, 3);
    if (texel_scaled) e += ",\"texelScale\":" + num(gltf_state::kTexelScale);
    return "{\"gt3r\":{" + e + "}}";
}

// The bytes of primitives' draw state that tell pieces apart (their indices, texture, flags and state extras).
std::string state_extras_key(const std::vector<scene::Primitive>& prims);

// A node's "matrix" for a transform in GT3's axes (row vectors, translation in row 3: the same order as glTF's
// column-major), turned with the vertices: R M R (R its own inverse). Empty for the identity.
std::string turned_matrix(const std::array<float, 16>& m) {
    static const std::array<float, 16> kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (std::memcmp(m.data(), kIdentity.data(), sizeof kIdentity) == 0) return {}; // (bit for bit: a -0 is written)
    std::string out = ",\"matrix\":[";
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) out += (c || r ? "," : "") + num(m[size_t(c * 4 + r)] * kTurn[r] * kTurn[c]);
    return out + "]";
}

std::string state_extras_key(const std::vector<scene::Primitive>& prims) {
    std::string k;
    for (const scene::Primitive& p : prims)
        k += std::to_string(p.first_index) + ":" + std::to_string(p.index_count) + ":" + std::to_string(p.texture) + ":" +
             state_extras(p, false) + ";";
    return k;
}

class Writer {
public:
    Bytes bin;
    std::string views, accessors;
    int view_count = 0, accessor_count = 0;

    int view(const void* data, size_t bytes, int target) {
        const size_t offset = bin.size();
        const u8* p = static_cast<const u8*>(data);
        bin.insert(bin.end(), p, p + bytes);
        while (bin.size() % 4) bin.push_back(0);
        views += std::string(view_count ? "," : "") + "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
                 ",\"byteLength\":" + std::to_string(bytes) + (target ? ",\"target\":" + std::to_string(target) : "") + "}";
        return view_count++;
    }
    int accessor(int view, int component, size_t count, const char* type, const std::string& extra = {}) {
        accessors += std::string(accessor_count ? "," : "") + "{\"bufferView\":" + std::to_string(view) +
                     ",\"componentType\":" + std::to_string(component) + ",\"count\":" + std::to_string(count) +
                     ",\"type\":\"" + type + "\"" + extra + "}";
        return accessor_count++;
    }
};

void append_chunk(Bytes& out, u32 type, const u8* data, size_t size, u8 pad) {
    const size_t padded = (size + 3) & ~size_t(3);
    const u32 head[2] = {u32(padded), type};
    const u8* h = reinterpret_cast<const u8*>(head);
    out.insert(out.end(), h, h + 8);
    out.insert(out.end(), data, data + size);
    out.insert(out.end(), padded - size, pad);
}

std::string join(const std::vector<int>& v) {
    std::string out;
    for (int i : v) out += (out.empty() ? "" : ",") + std::to_string(i);
    return out;
}

} // namespace

Bytes export_glb_layers(const std::vector<GlbLayer>& layers, const GlbExportOptions& opt, const std::vector<GlbBlob>& blobs,
                        const std::vector<GlbPlainLayer>& plain) {
    Writer w;
    std::string images, textures, sampler_list, materials, meshes, nodes, animations;
    int image_count = 0, texture_count = 0, sampler_count = 0, mesh_count = 0, node_count = 0, animation_count = 0;
    std::map<int, int> samplers; // (clamp u, clamp v, nearest, no mips) -> sampler
    std::map<std::string, int> material_of; // material JSON (without its name) -> material
    std::map<std::string, int> names;       // material name -> uses
    bool unlit_used = false, specular_used = false;
    std::vector<int> roots;
    // Image names: unique and without dots (a 3D program takes what follows a dot for a file extension and drops it).
    std::set<std::string> image_names;
    std::string last_image;
    std::set<int> used_textures; // glTF textures a material draws
    const bool grouped = layers.size() != 1 || !layers[0].name.empty();
    // The moving parts' animation: as long as the longest cycle (gltf_state::kMaxAnimationSeconds at most).
    float length = 0;
    for (const GlbLayer& layer : layers)
        if (layer.moving)
            for (const gtm1::MovingParts::Animator& a : layer.moving->animators)
                length = std::max(length, gltf_state::animator_period(a.type, a.speed, a.first, a.end));
    length = std::min(length, gltf_state::kMaxAnimationSeconds);
    struct Channel {
        int node = 0;
        const char* path = "";
        std::vector<float> times, values;
        bool step = false;
    };
    std::vector<Channel> channels;

    for (const GlbLayer& layer : layers) {
        if (!layer.model) continue;
        const scene::Model& model = *layer.model;
        // Every texture, in the model's order (texture i is the layer's first + i), then the copies drawn by
        // kVertexColor2x primitives with their colours as seen.
        auto add_image = [&](const scene::Texture& tx, const std::vector<u32>* scaled, const std::string& extras) {
            Bytes png;
            bool empty = tx.width == 0 || tx.height == 0 || tx.rgba.size() < size_t(tx.width) * tx.height;
            if (empty) png = encode_png(1, 1, std::vector<u32>{0u});
            else if (scaled) png = encode_png(tx.width, tx.height, *scaled);
            else png = encode_png(tx.width, tx.height, tx.rgba);
            const int v = w.view(png.data(), png.size(), 0);
            std::string base = tx.name.empty() ? "tex" + std::to_string(image_count) : tx.name;
            std::replace(base.begin(), base.end(), '.', '_');
            if (scaled) base += " seen";
            last_image = base;
            for (int k = 2; !image_names.insert(last_image).second; ++k) last_image = base + " (" + std::to_string(k) + ")";
            images += std::string(image_count ? "," : "") + "{\"name\":" + quoted(last_image) + ",\"bufferView\":" +
                      std::to_string(v) + ",\"mimeType\":\"image/png\"" +
                      (empty ? ",\"extras\":{\"gt3r\":{\"empty\":true}}" : "") + "}";
            const int s = (tx.clamp_u ? 1 : 0) | (tx.clamp_v ? 2 : 0) | (tx.nearest ? 4 : 0) | (tx.no_mips ? 8 : 0);
            auto it = samplers.find(s);
            if (it == samplers.end()) {
                const int mag = tx.nearest ? 9728 : 9729;
                const int min = tx.no_mips ? (tx.nearest ? 9728 : 9729) : (tx.nearest ? 9986 : 9987);
                sampler_list += std::string(sampler_count ? "," : "") + "{\"magFilter\":" + std::to_string(mag) +
                                ",\"minFilter\":" + std::to_string(min) + ",\"wrapS\":" + (tx.clamp_u ? "33071" : "10497") +
                                ",\"wrapT\":" + (tx.clamp_v ? "33071" : "10497") + "}";
                it = samplers.emplace(s, sampler_count++).first;
            }
            textures += std::string(texture_count ? "," : "") + "{\"source\":" + std::to_string(image_count) +
                        ",\"sampler\":" + std::to_string(it->second) + extras + "}";
            ++image_count;
            return texture_count++;
        };
        const int first_texture = texture_count;
        std::vector<std::string> image_of, seen_of(model.textures.size());
        for (const scene::Texture& tx : model.textures) add_image(tx, nullptr, {}), image_of.push_back(last_image);
        std::map<int, int> scaled_of; // model texture -> its copy as seen (-1: a texel past 0x80, none)
        auto scaled_texture = [&](int t) -> int {
            if (auto it = scaled_of.find(t); it != scaled_of.end()) return it->second;
            const scene::Texture& tx = model.textures[size_t(t)];
            int out = -1;
            if (tx.width && tx.height && tx.rgba.size() >= size_t(tx.width) * tx.height) {
                bool fits = true;
                for (u32 c : tx.rgba)
                    fits &= (c & 0xFF) <= 0x80 && ((c >> 8) & 0xFF) <= 0x80 && ((c >> 16) & 0xFF) <= 0x80;
                if (fits) {
                    std::vector<u32> seen(tx.rgba.begin(), tx.rgba.end());
                    for (u32& c : seen) {
                        u32 o = c & 0xFF000000u;
                        for (int k = 0; k < 3; ++k)
                            o |= u32(std::lround(float((c >> (8 * k)) & 0xFF) * gltf_state::kTexelScale)) << (8 * k);
                        c = o;
                    }
                    out = add_image(tx, &seen, ",\"extras\":{\"gt3r\":{\"texture\":" + std::to_string(t) + ",\"texelScale\":" +
                                                   num(gltf_state::kTexelScale) + "}}");
                    seen_of[size_t(t)] = last_image;
                }
            }
            scaled_of[t] = out;
            return out;
        };

        bool shiny_rim = false;
        if (opt.rim)
            for (const scene::Mesh& mesh : model.meshes)
                for (const scene::Primitive& p : mesh.primitives)
                    shiny_rim |= (opt.lod < 0 || mesh.lod == opt.lod) && ((p.flags & scene::kEnvironmentMap) || p.env_kind != 0);

        // `copy`: a material of its own with the same fields, the copy-th (a primitive drawing a material an earlier
        // primitive of its mesh draws: a 3D program merges the primitives of a material, and the passes drawn over
        // others would lose their order).
        auto material_index = [&](const scene::Primitive& p, int copy) -> int {
            int tex = p.texture >= 0 && size_t(p.texture) < model.textures.size() ? p.texture : -1;
            bool scaled = false;
            if (tex >= 0 && (p.flags & scene::kVertexColor2x)) {
                const int s = scaled_texture(tex);
                if (s >= 0) scaled = true;
                tex = s >= 0 ? s : first_texture + tex;
            } else if (tex >= 0) {
                tex += first_texture;
            }
            if (tex >= 0) used_textures.insert(tex);
            const u32 blend = p.flags & gltf_state::kBlendFlags;
            const bool test = p.flags & scene::kAlphaTest;
            const scene::Material& sm = p.material;
            std::string m = ",\"pbrMetallicRoughness\":{" +
                            (tex >= 0 ? "\"baseColorTexture\":{\"index\":" + std::to_string(tex) + "}," : std::string()) +
                            "\"metallicFactor\":0,\"roughnessFactor\":" +
                            num(sm.valid ? gltf_state::roughness_of_shininess(sm.shininess) : 1.0f) + "}";
            if (blend) m += ",\"alphaMode\":\"BLEND\"";
            else if (test) m += ",\"alphaMode\":\"MASK\"" + (p.alpha_ref >= 0 ? ",\"alphaCutoff\":" + num(p.alpha_ref) : "");
            if (p.flags & scene::kDoubleSided) m += ",\"doubleSided\":true";
            if (sm.valid && any_nonzero(sm.emission, 3)) {
                const float e[3] = {std::clamp(sm.emission[0], 0.0f, 1.0f), std::clamp(sm.emission[1], 0.0f, 1.0f),
                                    std::clamp(sm.emission[2], 0.0f, 1.0f)};
                m += ",\"emissiveFactor\":" + list(e, 3);
            }
            std::string ext;
            if (p.flags & scene::kUnlit) ext += "\"KHR_materials_unlit\":{}", unlit_used = true;
            if (sm.valid && any_nonzero(sm.specular, 3)) {
                float s[3];
                for (int k = 0; k < 3; ++k) s[k] = std::max(sm.specular[k], 0.0f);
                ext += std::string(ext.empty() ? "" : ",") + "\"KHR_materials_specular\":{\"specularColorFactor\":" + list(s, 3) + "}";
                specular_used = true;
            }
            if (!ext.empty()) m += ",\"extensions\":{" + ext + "}";
            std::string extras = state_extras(p, scaled);
            if (layer.native && p.recipe >= 0 && size_t(p.recipe) < layer.native->size())
                extras.insert(extras.size() - 2, ",\"native\":" + (*layer.native)[size_t(p.recipe)]);
            m += ",\"extras\":" + extras;
            const std::string key = copy ? m + "#" + std::to_string(copy) : m;
            if (auto it = material_of.find(key); it != material_of.end()) return it->second;
            const int n = int(material_of.size());
            std::string name = role_of(p, opt.rim, shiny_rim) + (tex >= 0 ? "_tex" + std::to_string(tex) : "_plain") +
                               (blend ? "_blend" : test ? "_cutout" : "") + (p.flags & scene::kDoubleSided ? "_2s" : "");
            if (const int used = names[name]++) name += "_" + std::to_string(used + 1);
            materials += std::string(n ? "," : "") + "{\"name\":" + quoted(name) + m + "}";
            material_of[key] = n;
            return n;
        };

        // A mesh: its vertices, and per primitive its indices and material. `key1`: a moving part's second key
        // frame, as attributes of our own (_KEY1_POSITION, _KEY1_NORMAL, _KEY1_TEXCOORD_0, _KEY1_RGB, _KEY1_ALPHA) when it
        // differs from the first; `morph`: also as a morph target (POSITION, NORMAL), for a 3D program to play.
        // -1: nothing to draw.
        auto write_mesh = [&](const scene::Mesh& mesh, const std::vector<scene::Vertex>* key1, bool morph) -> int {
            std::vector<const scene::Primitive*> prims;
            for (const scene::Primitive& p : mesh.primitives)
                if (exported(p, opt) && p.first_index + u64(p.index_count) <= mesh.indices.size()) prims.push_back(&p);
            if (prims.empty() || mesh.vertices.empty()) return -1;
            const size_t n = mesh.vertices.size();
            if (key1 && (key1->size() != n || std::memcmp(key1->data(), mesh.vertices.data(), n * sizeof(scene::Vertex)) == 0))
                key1 = nullptr;
            bool normals = false;
            for (const scene::Vertex& v : mesh.vertices) normals |= any_nonzero(v.normal, 3);
            if (key1)
                for (const scene::Vertex& v : *key1) normals |= any_nonzero(v.normal, 3);
            struct Arrays {
                std::vector<float> pos, nrm, uv;
                std::vector<u32> col;
                float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
            };
            auto arrays = [&](const std::vector<scene::Vertex>& vs) {
                Arrays a;
                a.pos.resize(n * 3), a.nrm.resize(normals ? n * 3 : 0), a.uv.resize(n * 2), a.col.resize(n);
                for (size_t i = 0; i < n; ++i) {
                    const scene::Vertex& v = vs[i];
                    const float p[3] = {-v.pos[0], v.pos[1], -v.pos[2]};
                    for (int k = 0; k < 3; ++k) {
                        a.pos[i * 3 + k] = p[k];
                        a.lo[k] = std::min(a.lo[k], p[k]), a.hi[k] = std::max(a.hi[k], p[k]);
                    }
                    if (normals) // (as the model holds them, a vertex without one included: (0, 0, 0))
                        a.nrm[i * 3] = -v.normal[0], a.nrm[i * 3 + 1] = v.normal[1], a.nrm[i * 3 + 2] = -v.normal[2];
                    a.uv[i * 2] = v.uv[0], a.uv[i * 2 + 1] = v.uv[1];
                    a.col[i] = v.color; // (the bytes as they are: kVertexColor2x primitives count 0x80 as 1.0)
                }
                return a;
            };
            auto bounds = [](const float* lo, const float* hi) {
                return ",\"min\":[" + num(lo[0]) + "," + num(lo[1]) + "," + num(lo[2]) + "],\"max\":[" + num(hi[0]) + "," +
                       num(hi[1]) + "," + num(hi[2]) + "]";
            };
            const Arrays a0 = arrays(mesh.vertices);
            const int ap = w.accessor(w.view(a0.pos.data(), a0.pos.size() * 4, 34962), 5126, n, "VEC3", bounds(a0.lo, a0.hi));
            const int an = normals ? w.accessor(w.view(a0.nrm.data(), a0.nrm.size() * 4, 34962), 5126, n, "VEC3") : -1;
            const int au = w.accessor(w.view(a0.uv.data(), a0.uv.size() * 4, 34962), 5126, n, "VEC2");
            const int ac = w.accessor(w.view(a0.col.data(), a0.col.size() * 4, 34962), 5121, n, "VEC4", ",\"normalized\":true");
            std::string attrs = "\"POSITION\":" + std::to_string(ap) + (an >= 0 ? ",\"NORMAL\":" + std::to_string(an) : std::string()) +
                                ",\"TEXCOORD_0\":" + std::to_string(au) + ",\"COLOR_0\":" + std::to_string(ac);
            if (opt.exact_colors) {
                std::vector<float> rgb(n * 3), alpha(n);
                for (size_t i = 0; i < n; ++i) {
                    for (int k = 0; k < 3; ++k) rgb[i * 3 + size_t(k)] = float((a0.col[i] >> (8 * k)) & 0xFF) / 255.0f;
                    alpha[i] = float(a0.col[i] >> 24) / 255.0f;
                }
                attrs += ",\"_RGB\":" + std::to_string(w.accessor(w.view(rgb.data(), rgb.size() * 4, 34962), 5126, n, "VEC3"));
                attrs += ",\"_ALPHA\":" + std::to_string(w.accessor(w.view(alpha.data(), alpha.size() * 4, 34962), 5126, n, "SCALAR"));
                // (a 3D program that stores v as 1 - v gives small ones back a little off)
                attrs += ",\"_TEXCOORD\":" + std::to_string(w.accessor(w.view(a0.uv.data(), a0.uv.size() * 4, 34962), 5126, n, "VEC2"));
                if (normals) // (exactly: a 3D program keeps its own normals a little apart per corner)
                    attrs += ",\"_NORMAL\":" + std::to_string(w.accessor(w.view(a0.nrm.data(), a0.nrm.size() * 4, 34962), 5126, n, "VEC3"));
                // (which of those are -0, which a 3D program does not keep: bits 0-2 the normal's x, y, z, 3-4 u, v)
                std::vector<float> zeros(n);
                bool any_zero = false;
                for (size_t i = 0; i < n; ++i) {
                    const scene::Vertex& v = mesh.vertices[i];
                    int b = 0;
                    for (int k = 0; k < 3; ++k) b |= (normals && v.normal[k] == 0 && std::signbit(v.normal[k])) << k;
                    for (int k = 0; k < 2; ++k) b |= (v.uv[k] == 0 && std::signbit(v.uv[k])) << (3 + k);
                    zeros[i] = float(b), any_zero |= b != 0;
                }
                if (any_zero)
                    attrs += ",\"_NEGATIVE_ZERO\":" + std::to_string(w.accessor(w.view(zeros.data(), zeros.size() * 4, 34962), 5126, n, "SCALAR"));
                std::vector<float> id(n);
                for (size_t i = 0; i < n; ++i) id[i] = float(i); // (whole numbers exact as floats up to 2^24)
                attrs += ",\"_VERTEX\":" + std::to_string(w.accessor(w.view(id.data(), id.size() * 4, 34962), 5126, n, "SCALAR"));
            }
            std::string targets;
            if (key1) {
                const Arrays a1 = arrays(*key1);
                attrs += ",\"_KEY1_POSITION\":" + std::to_string(w.accessor(w.view(a1.pos.data(), a1.pos.size() * 4, 34962), 5126, n, "VEC3"));
                if (normals)
                    attrs += ",\"_KEY1_NORMAL\":" + std::to_string(w.accessor(w.view(a1.nrm.data(), a1.nrm.size() * 4, 34962), 5126, n, "VEC3"));
                attrs += ",\"_KEY1_TEXCOORD_0\":" + std::to_string(w.accessor(w.view(a1.uv.data(), a1.uv.size() * 4, 34962), 5126, n, "VEC2"));
                // (the colors as floats, 0xFF as 1: a 3D program takes four normalized bytes for a second set of vertex
                // colors, and then writes the first set wrong)
                std::vector<float> rgb(n * 3), alpha(n);
                for (size_t i = 0; i < n; ++i) {
                    for (int k = 0; k < 3; ++k) rgb[i * 3 + size_t(k)] = float((a1.col[i] >> (8 * k)) & 0xFF) / 255.0f;
                    alpha[i] = float(a1.col[i] >> 24) / 255.0f;
                }
                attrs += ",\"_KEY1_RGB\":" + std::to_string(w.accessor(w.view(rgb.data(), rgb.size() * 4, 34962), 5126, n, "VEC3"));
                attrs += ",\"_KEY1_ALPHA\":" + std::to_string(w.accessor(w.view(alpha.data(), alpha.size() * 4, 34962), 5126, n, "SCALAR"));
                if (morph) { // (the differences: what a 3D program blends by the weight)
                    std::vector<float> dp(n * 3), dn(normals ? n * 3 : 0);
                    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
                    for (size_t i = 0; i < n * 3; ++i) {
                        dp[i] = a1.pos[i] - a0.pos[i];
                        lo[i % 3] = std::min(lo[i % 3], dp[i]), hi[i % 3] = std::max(hi[i % 3], dp[i]);
                        if (normals) dn[i] = a1.nrm[i] - a0.nrm[i];
                    }
                    targets = ",\"targets\":[{\"POSITION\":" +
                              std::to_string(w.accessor(w.view(dp.data(), dp.size() * 4, 34962), 5126, n, "VEC3", bounds(lo, hi))) +
                              (normals ? ",\"NORMAL\":" + std::to_string(w.accessor(w.view(dn.data(), dn.size() * 4, 34962), 5126, n, "VEC3"))
                                       : std::string()) +
                              "}]";
                }
            }
            std::string prim_list;
            std::map<int, int> uses; // material -> its primitives so far in this mesh
            for (const scene::Primitive* p : prims) {
                const int base = material_index(*p, 0);
                const int copy = uses[base]++;
                const int ai = w.accessor(w.view(mesh.indices.data() + p->first_index, size_t(p->index_count) * 4, 34963), 5125,
                                          p->index_count, "SCALAR");
                prim_list += std::string(prim_list.empty() ? "" : ",") + "{\"attributes\":{" + attrs + "},\"indices\":" +
                             std::to_string(ai) + ",\"material\":" + std::to_string(copy ? material_index(*p, copy) : base) + targets + "}";
            }
            meshes += std::string(mesh_count ? "," : "") + "{\"name\":" + quoted(mesh.name) + ",\"primitives\":[" + prim_list + "]" +
                      (targets.empty() ? "" : ",\"weights\":[0]") + "}";
            return mesh_count++;
        };
        auto add_node = [&](const std::string& body) {
            nodes += std::string(node_count ? "," : "") + "{" + body + "}";
            return node_count++;
        };

        std::map<int, std::vector<int>> lod_nodes; // LOD -> mesh nodes
        for (const scene::Mesh& mesh : model.meshes) {
            if (opt.lod >= 0 && mesh.lod != opt.lod) continue;
            const int mi = write_mesh(mesh, nullptr, false);
            if (mi < 0) continue;
            // The node's transform, turned with the vertices: R M R (R its own inverse).
            std::string extras;
            if (mesh.lod != 0) extras += "\"lod\":" + std::to_string(mesh.lod);
            if (mesh.node != -1) extras += std::string(extras.empty() ? "" : ",") + "\"node\":" + std::to_string(mesh.node);
            if (mesh.name.rfind("wheel_", 0) == 0) extras += std::string(extras.empty() ? "" : ",") + "\"carWheel\":true";
            lod_nodes[mesh.lod].push_back(add_node("\"name\":" + quoted(mesh.name) + ",\"mesh\":" + std::to_string(mi) +
                                                   turned_matrix(mesh.transform) +
                                                   (extras.empty() ? "" : ",\"extras\":{\"gt3r\":{" + extras + "}}")));
        }

        // Moving parts: a node "moving parts" with a node per moving node, and under it a node per draw (extras
        // "draw": its animator and data), its pieces as meshes; a glTF animation per animator moves them.
        std::string layer_extras;
        std::vector<int> layer_children;
        if (layer.moving && !layer.moving->empty()) {
            const gtm1::MovingParts& mp = *layer.moving;
            gtm1::MovingParts clock; // (the animators alone: their values at reset)
            clock.animators = mp.animators;
            clock.reset();
            const gtm1::MovingParts::State at_reset = clock.state();
            auto f32 = [](u32 bits) {
                float f;
                std::memcpy(&f, &bits, 4);
                return f;
            };
            layer_extras += ",\"animators\":[";
            for (size_t i = 0; i < mp.animators.size(); ++i) {
                const gtm1::MovingParts::Animator& a = mp.animators[i];
                const char* kind = a.type == 2 ? "spinX" : a.type == 3 ? "spinY" : a.type == 4 ? "spinZ" : a.type == 5 ? "flipbook"
                                   : a.type == 7 ? "wave" : "other";
                layer_extras += std::string(i ? "," : "") + "{\"kind\":\"" + kind + "\",\"type\":" + std::to_string(a.type) +
                                ",\"speed\":" + num(a.speed) + ",\"start\":" + num(a.start) +
                                (a.type == 5 ? ",\"first\":" + std::to_string(a.first) + ",\"end\":" + std::to_string(a.end) : std::string()) +
                                "}";
            }
            layer_extras += "]";
            std::map<std::string, int> piece_mesh; // (pieces drawn by more than one draw: one mesh)
            auto piece_index = [&](const gtm1::MovingParts::Piece& pc, const std::string& name, bool morph) {
                std::string k(morph ? "m" : "s");
                k.append(reinterpret_cast<const char*>(pc.key0.data()), pc.key0.size() * sizeof(scene::Vertex));
                k.append(reinterpret_cast<const char*>(pc.key1.data()), pc.key1.size() * sizeof(scene::Vertex));
                k.append(reinterpret_cast<const char*>(pc.indices.data()), pc.indices.size() * 4);
                k += state_extras_key(pc.primitives);
                if (auto it = piece_mesh.find(k); it != piece_mesh.end()) return it->second;
                scene::Mesh m;
                m.name = name;
                m.vertices = pc.key0, m.indices = pc.indices, m.primitives = pc.primitives;
                return piece_mesh[k] = write_mesh(m, &pc.key1, morph);
            };
            // STEP keys of a piece's visibility (scale 1 or 0) from (time, shown) events over [0, end].
            auto visibility = [](const std::vector<std::pair<float, bool>>& ev, float end) {
                Channel c;
                c.path = "scale", c.step = true;
                for (const auto& [t, on] : ev) {
                    if (!c.values.empty() && (c.values.back() != 0) == on) continue;
                    if (!c.times.empty() && t <= c.times.back()) c.values.resize(c.values.size() - 3), c.times.pop_back();
                    c.times.push_back(t);
                    for (int k = 0; k < 3; ++k) c.values.push_back(on ? 1.0f : 0.0f);
                }
                if (c.times.empty() || c.times.back() < end) {
                    const float v = c.values.empty() ? 0.0f : c.values.back();
                    c.times.push_back(end);
                    for (int k = 0; k < 3; ++k) c.values.push_back(v);
                }
                return c;
            };
            std::vector<int> moving_nodes;
            for (const gtm1::MovingParts::Node& mn : mp.nodes) {
                const std::string nname = "node" + std::to_string(mn.node);
                std::vector<int> draw_nodes;
                for (size_t di = 0; di < mn.draws.size(); ++di) {
                    const gtm1::MovingParts::Draw& d = mn.draws[di];
                    const int ai = d.animator;
                    const bool moved = ai >= 0 && size_t(ai) < mp.animators.size();
                    const gtm1::MovingParts::Animator an = moved ? mp.animators[size_t(ai)] : gtm1::MovingParts::Animator{};
                    const u16 type = an.type;
                    const float period = moved ? gltf_state::animator_period(type, an.speed, an.first, an.end) : 0.0f;
                    const std::string dname = nname + " draw " + std::to_string(di);
                    std::string body = "\"name\":" + quoted(dname) + (d.has_matrix ? turned_matrix(d.matrix) : std::string());
                    const std::string extras = ",\"extras\":{\"gt3r\":{\"draw\":{\"animator\":" + std::to_string(ai) +
                                               ",\"placed\":" + (d.has_matrix ? "true" : "false") +
                                               ",\"morph\":" + num(d.morph) +
                                               ",\"base\":" + std::to_string(d.base) + ",\"pieces\":" + std::to_string(d.pieces.size()) +
                                               "}}}";
                    std::vector<int> kids;
                    if (type >= 2 && type <= 4) { // spin: a child turned about the axis, the angle animated
                        const float axis[3] = {type == 2 ? -1.0f : 0.0f, type == 3 ? 1.0f : 0.0f, type == 4 ? -1.0f : 0.0f};
                        auto quat = [&](float degrees, float* q) {
                            const double h = double(degrees) * 3.14159265358979 / 360.0;
                            for (int k = 0; k < 3; ++k) q[k] = float(axis[k] * std::sin(h));
                            q[3] = float(std::cos(h));
                        };
                        const int mi = d.pieces.empty() ? -1 : piece_index(d.pieces[0], dname, false);
                        float q[4];
                        const float angle0 = f32(at_reset.outputs[size_t(ai)]);
                        quat(angle0, q);
                        const int turn = add_node("\"name\":" + quoted(dname + " turn") + ",\"rotation\":" + list(q, 4) +
                                                  (mi >= 0 ? ",\"mesh\":" + std::to_string(mi) : std::string()) +
                                                  ",\"extras\":{\"gt3r\":{\"piece\":0}}");
                        kids.push_back(turn);
                        if (period > 0 && length > 0) { // (a key every eighth of a turn)
                            Channel c;
                            c.node = turn, c.path = "rotation";
                            for (int k = 0;; ++k) {
                                const float t = std::min(length, period * float(k) / 8.0f);
                                c.times.push_back(t);
                                quat(angle0 + an.speed * t, q);
                                c.values.insert(c.values.end(), q, q + 4);
                                if (t >= length) break;
                            }
                            channels.push_back(std::move(c));
                        }
                    } else if (type == 5 || type == 7) { // a child per chunk, shown in turn (a wave's also morphed)
                        const size_t n = d.pieces.size();
                        // (time, piece, weight at its start, at its end) over one period, from the value at reset
                        struct Segment {
                            float t0, t1;
                            int piece;
                            float w0, w1;
                        };
                        std::vector<Segment> segs;
                        int shown = -1;
                        float weight = 0;
                        const float v0 = at_reset.values[size_t(ai)];
                        if (type == 5) {
                            const u32 chunk = at_reset.outputs[size_t(ai)] & 0xFFFF;
                            shown = chunk >= d.base && chunk - d.base < n ? int(chunk - d.base) : -1;
                            const int range = int(an.end) - int(an.first);
                            if (period > 0 && range > 0 && length > 0) {
                                const double x0 = double(v0) + 0.5; // (the frame: x rounded down)
                                const double rate = an.speed;
                                auto piece_at = [&](double x) {
                                    const int f = int(std::floor(x));
                                    const int c = int(an.first) + (((f - int(an.first)) % range) + range) % range;
                                    return c - int(d.base);
                                };
                                double t = 0;
                                for (int k = 0; t < length; ++k) {
                                    const double edge = rate > 0 ? std::floor(x0) + 1 + k : std::ceil(x0) - 1 - k;
                                    const double t1 = std::min(double(length), (edge - x0) / rate);
                                    segs.push_back({float(t), float(t1), piece_at(x0 + rate * (t + t1) / 2), 0, 0});
                                    t = t1;
                                }
                            }
                        } else {
                            const float phase = std::clamp(f32(at_reset.outputs[size_t(ai)]), 0.0f, 1.0f);
                            if (n) {
                                const float f = phase * float(n);
                                int k = int(f);
                                if (!(k < int(n))) k = int(n) - 1;
                                shown = k, weight = f - float(k);
                            }
                            if (period > 0 && n && length > 0) {
                                const double y0 = double(v0) * double(n), rate = double(an.speed) * double(n);
                                double t = 0;
                                for (size_t k = 0; t < length; ++k) {
                                    const double edge = rate > 0 ? std::floor(y0) + 1 + double(k) : std::ceil(y0) - 1 - double(k);
                                    const double t1 = std::min(double(length), (edge - y0) / rate);
                                    if (t1 <= t) continue;
                                    const double mid = y0 + rate * (t + t1) / 2, fl = std::floor(mid);
                                    const int piece = int(((long long)(fl) % (long long)(n) + (long long)(n)) % (long long)(n));
                                    segs.push_back({float(t), float(t1), piece, float(y0 + rate * t - fl), float(y0 + rate * t1 - fl)});
                                    t = t1;
                                }
                            }
                        }
                        for (size_t j = 0; j < n; ++j) {
                            const int mi = piece_index(d.pieces[j], dname + " chunk " + std::to_string(j), type == 7);
                            if (mi < 0) continue;
                            const bool on = int(j) == shown;
                            const int kid = add_node("\"name\":" + quoted(dname + " chunk " + std::to_string(j)) + ",\"mesh\":" +
                                                     std::to_string(mi) + (on ? std::string() : ",\"scale\":[0,0,0]") +
                                                     (type == 7 ? ",\"weights\":[" + num(on ? weight : 0.0f) + "]" : std::string()) +
                                                     ",\"extras\":{\"gt3r\":{\"piece\":" + std::to_string(j) + "}}");
                            kids.push_back(kid);
                            bool ever = false;
                            for (const Segment& sg : segs) ever |= sg.piece == int(j);
                            if (!ever) continue;
                            std::vector<std::pair<float, bool>> ev;
                            for (const Segment& sg : segs) ev.push_back({sg.t0, sg.piece == int(j)});
                            Channel vis = visibility(ev, length);
                            vis.node = kid;
                            channels.push_back(std::move(vis));
                            if (type == 7) {
                                Channel wc;
                                wc.node = kid, wc.path = "weights";
                                for (const Segment& sg : segs) {
                                    if (sg.piece != int(j)) continue;
                                    float t0 = sg.t0;
                                    if (!wc.times.empty() && t0 <= wc.times.back()) t0 = wc.times.back() + period * 1e-3f;
                                    if (t0 >= sg.t1) continue;
                                    wc.times.push_back(t0), wc.values.push_back(sg.w0);
                                    wc.times.push_back(sg.t1), wc.values.push_back(sg.w1);
                                }
                                if (!wc.times.empty() && wc.times.front() > 0)
                                    wc.times.insert(wc.times.begin(), 0.0f), wc.values.insert(wc.values.begin(), wc.values.front());
                                if (!wc.times.empty() && wc.times.back() < length) wc.times.push_back(length), wc.values.push_back(wc.values.back());
                                if (!wc.times.empty()) channels.push_back(std::move(wc));
                            }
                        }
                    } else if (!d.pieces.empty()) { // fixed
                        const int mi = piece_index(d.pieces[0], dname, false);
                        if (mi >= 0) body += ",\"mesh\":" + std::to_string(mi);
                    }
                    if (!kids.empty()) body += ",\"children\":[" + join(kids) + "]";
                    draw_nodes.push_back(add_node(body + extras));
                }
                moving_nodes.push_back(add_node("\"name\":" + quoted(nname) + (draw_nodes.empty() ? std::string() : ",\"children\":[" + join(draw_nodes) + "]") +
                                                ",\"extras\":{\"gt3r\":{\"node\":" + std::to_string(mn.node) + ",\"lod\":" +
                                                std::to_string(mn.lod) + "}}"));
            }
            layer_children.push_back(add_node("\"name\":\"moving parts\"" +
                                              (moving_nodes.empty() ? std::string() : ",\"children\":[" + join(moving_nodes) + "]") +
                                              ",\"extras\":{\"gt3r\":{\"movingParts\":true}}"));
        }

        // Color animations: their data in the layer's extras ("colorSets"), each animation's colors as a picture
        // (a row per frame, a column per color) on a quad under a node "color animations".
        if (layer.clut_sets && !layer.clut_sets->empty()) {
            layer_extras += ",\"colorSets\":[";
            std::vector<int> quads;
            float x = 0;
            for (size_t si = 0; si < layer.clut_sets->size(); ++si) {
                const gtm1::ClutSet& cs = (*layer.clut_sets)[si];
                const std::vector<Tex1::ClutAnimation>& anims = cs.textures.player().animations();
                layer_extras += std::string(si ? "," : "") + "{\"firstTexture\":" + std::to_string(cs.first) + ",\"animations\":[";
                for (size_t ai = 0; ai < anims.size(); ++ai) {
                    const Tex1::ClutAnimation& a = anims[ai];
                    std::vector<float> secs;
                    for (const Tex1::ClutAnimation::Frame& f : a.frames) secs.push_back(f.seconds);
                    std::vector<u32> sources;
                    for (const Tex1::ClutAnimation::Frame& f : a.frames) sources.push_back(f.source);
                    std::string src;
                    for (size_t k = 0; k < sources.size(); ++k) src += (k ? "," : "") + std::to_string(sources[k]);
                    layer_extras += std::string(ai ? "," : "") + "{\"group\":" + std::to_string(a.group) + ",\"mode\":" +
                                    std::to_string(a.mode) + ",\"words\":" + std::to_string(a.words) + ",\"target\":" +
                                    std::to_string(a.target) + ",\"seconds\":" + list(secs.data(), int(secs.size())) +
                                    ",\"sources\":[" + src + "]}";
                    // The picture: colors as stored, frame f in row f.
                    scene::Texture tx;
                    tx.name = layer.name + " colors " + std::to_string(si) + "." + std::to_string(ai);
                    tx.width = std::max<u32>(a.words, 1), tx.height = u32(std::max<size_t>(a.frames.size(), 1));
                    std::vector<u32> px(size_t(tx.width) * tx.height, 0);
                    for (size_t k = 0; k < px.size() && k < a.colours.size(); ++k) px[k] = a.colours[k];
                    tx.rgba = px;
                    tx.nearest = true, tx.no_mips = true, tx.clamp_u = tx.clamp_v = true;
                    const int tex = add_image(tx, nullptr, {});
                    const std::string mj = ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" + std::to_string(tex) +
                                           "},\"metallicFactor\":0,\"roughnessFactor\":1},\"doubleSided\":true,\"extensions\":{"
                                           "\"KHR_materials_unlit\":{}},\"extras\":{\"gt3r\":{\"colors\":true}}";
                    unlit_used = true;
                    const int mat = int(material_of.size());
                    materials += std::string(mat ? "," : "") + "{\"name\":" + quoted("colors_tex" + std::to_string(tex)) + mj + "}";
                    material_of[mj] = mat;
                    // A quad 0.05 m a color, the first frame at the top.
                    const float wq = 0.05f * float(tx.width), hq = 0.05f * float(tx.height);
                    const float pos[12] = {x, 0, 0, x + wq, 0, 0, x + wq, hq, 0, x, hq, 0};
                    const float uv[8] = {0, 1, 1, 1, 1, 0, 0, 0};
                    const u32 idx[6] = {0, 1, 2, 0, 2, 3};
                    const float lo[3] = {x, 0, 0}, hi[3] = {x + wq, hq, 0};
                    const int ap = w.accessor(w.view(pos, sizeof pos, 34962), 5126, 4, "VEC3",
                                              ",\"min\":" + list(lo, 3) + ",\"max\":" + list(hi, 3));
                    const int au = w.accessor(w.view(uv, sizeof uv, 34962), 5126, 4, "VEC2");
                    const int ix = w.accessor(w.view(idx, sizeof idx, 34963), 5125, 6, "SCALAR");
                    meshes += std::string(mesh_count ? "," : "") + "{\"name\":" + quoted(tx.name) +
                              ",\"primitives\":[{\"attributes\":{\"POSITION\":" + std::to_string(ap) + ",\"TEXCOORD_0\":" +
                              std::to_string(au) + "},\"indices\":" + std::to_string(ix) + ",\"material\":" + std::to_string(mat) + "}]}";
                    quads.push_back(add_node("\"name\":" + quoted(tx.name) + ",\"mesh\":" + std::to_string(mesh_count++) +
                                             ",\"extras\":{\"gt3r\":{\"colors\":{\"set\":" + std::to_string(si) + ",\"animation\":" +
                                             std::to_string(ai) + "}}}"));
                    x += wq + 0.25f;
                }
                layer_extras += "],\"records\":[";
                const std::vector<ClutTextures::Record>& recs = cs.textures.record_list();
                for (size_t ri = 0; ri < recs.size(); ++ri) {
                    const ClutTextures::Record& r = recs[ri];
                    layer_extras += std::string(ri ? "," : "") + "{\"texture\":" + std::to_string(r.index) + ",\"width\":" +
                                    std::to_string(r.width) + ",\"height\":" + std::to_string(r.height) + ",\"tcc\":" +
                                    (r.tcc ? "true" : "false") + ",\"cpsm\":" + std::to_string(r.cpsm) + ",\"texels\":\"" +
                                    gltf_state::base64(r.texels.data(), r.texels.size()) + "\",\"palette\":\"" +
                                    gltf_state::base64(r.palette, sizeof r.palette) + "\",\"source\":\"" +
                                    gltf_state::base64(r.source, sizeof r.source) + "\"}";
                }
                layer_extras += "]}";
            }
            layer_extras += "]";
            layer_children.push_back(add_node("\"name\":\"color animations\",\"translation\":[0,-20,0]" +
                                              (quads.empty() ? std::string() : ",\"children\":[" + join(quads) + "]") +
                                              ",\"extras\":{\"gt3r\":{\"colorAnimations\":true}}"));
        }

        std::vector<int> top;
        for (const auto& [lod, list] : lod_nodes) {
            if (opt.lod >= 0) {
                top.insert(top.end(), list.begin(), list.end());
                continue;
            }
            nodes += std::string(node_count ? "," : "") + "{\"name\":\"LOD " + std::to_string(lod) + "\",\"children\":[" +
                     join(list) + "]}";
            top.push_back(node_count++);
        }
        if (!grouped) {
            roots = top;
            continue;
        }
        top.insert(top.end(), layer_children.begin(), layer_children.end());
        // The layer's textures: each one's name, image, flags, and the picture itself when no material draws it (a
        // 3D program drops those images).
        std::string texture_list;
        for (size_t i = 0; i < model.textures.size(); ++i) {
            const scene::Texture& tx = model.textures[i];
            const bool empty = tx.width == 0 || tx.height == 0 || tx.rgba.size() < size_t(tx.width) * tx.height;
            std::string e = "{\"name\":" + quoted(tx.name) + ",\"image\":" + quoted(image_of[i]);
            const auto sc = scaled_of.find(int(i));
            const bool seen = sc != scaled_of.end() && sc->second >= 0;
            if (seen) e += ",\"seen\":" + quoted(seen_of[i]) + ",\"texelScale\":" + num(gltf_state::kTexelScale);
            if (tx.clamp_u) e += ",\"clampU\":true";
            if (tx.clamp_v) e += ",\"clampV\":true";
            if (tx.nearest) e += ",\"nearest\":true";
            if (tx.no_mips) e += ",\"noMips\":true";
            if (empty) e += ",\"empty\":true";
            else if (!used_textures.count(first_texture + int(i)) && !(seen && used_textures.count(sc->second))) {
                const Bytes png = encode_png(tx.width, tx.height, tx.rgba);
                e += ",\"png\":\"" + gltf_state::base64(png.data(), png.size()) + "\"";
            }
            texture_list += std::string(i ? "," : "") + e + "}";
        }
        nodes += std::string(node_count ? "," : "") + "{\"name\":" + quoted(layer.name) +
                 (top.empty() ? std::string() : ",\"children\":[" + join(top) + "]") + ",\"extras\":{\"gt3r\":{\"layer\":" +
                 quoted(layer.name) + ",\"model\":" + quoted(model.name) + ",\"firstTexture\":" + std::to_string(first_texture) +
                 ",\"textures\":[" + texture_list + "]" + layer_extras +
                 (layer.native_layer.empty() ? std::string() : ",\"native\":" + layer.native_layer) + "}}}";
        roots.push_back(node_count++);
    }

    // The plain layers: a node per mesh under the layer's root, every primitive of a mesh on its vertices.
    for (const GlbPlainLayer& layer : plain) {
        std::vector<int> material_at(layer.materials.size());
        for (size_t i = 0; i < layer.materials.size(); ++i) {
            const GlbPlainMaterial& pm = layer.materials[i];
            const int n = int(material_of.size());
            material_of["plain:" + layer.name + ":" + std::to_string(i)] = n;
            names[pm.name]++;
            const float c[4] = {pm.color[0], pm.color[1], pm.color[2], 1};
            materials += std::string(n ? "," : "") + "{\"name\":" + quoted(pm.name) + ",\"pbrMetallicRoughness\":{\"baseColorFactor\":" +
                         list(c, 4) + ",\"metallicFactor\":0,\"roughnessFactor\":1},\"extensions\":{\"KHR_materials_unlit\":{}}" +
                         (pm.extras.empty() ? std::string() : ",\"extras\":{\"gt3r\":" + pm.extras + "}") + "}";
            unlit_used = true;
            material_at[i] = n;
        }
        std::vector<int> children;
        for (const GlbPlainMesh& m : layer.meshes) {
            const size_t n = m.positions.size() / 3;
            if (n == 0 || m.primitives.empty()) continue;
            std::vector<float> pos(n * 3);
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
            for (size_t i = 0; i < n * 3; ++i) {
                pos[i] = m.positions[i] * kTurn[i % 3];
                lo[i % 3] = std::min(lo[i % 3], pos[i]), hi[i % 3] = std::max(hi[i % 3], pos[i]);
            }
            std::string attrs = "\"POSITION\":" + std::to_string(w.accessor(w.view(pos.data(), pos.size() * 4, 34962), 5126, n, "VEC3",
                                                                            ",\"min\":" + list(lo, 3) + ",\"max\":" + list(hi, 3)));
            for (const GlbPlainAttribute& a : m.attributes) {
                static const char* const kType[] = {"SCALAR", "VEC2", "VEC3", "VEC4"};
                if (a.components < 1 || a.components > 4 || a.values.size() != n * size_t(a.components)) continue;
                attrs += "," + quoted(a.name) + ":" +
                         std::to_string(w.accessor(w.view(a.values.data(), a.values.size() * 4, 34962), 5126, n, kType[a.components - 1]));
            }
            std::string prim_list;
            for (const GlbPlainPrimitive& p : m.primitives) {
                if (p.indices.empty() || p.material < 0 || size_t(p.material) >= material_at.size()) continue;
                const int ai = w.accessor(w.view(p.indices.data(), p.indices.size() * 4, 34963), 5125, p.indices.size(), "SCALAR");
                prim_list += std::string(prim_list.empty() ? "" : ",") + "{\"attributes\":{" + attrs + "},\"indices\":" +
                             std::to_string(ai) + ",\"material\":" + std::to_string(material_at[size_t(p.material)]) +
                             (p.lines ? ",\"mode\":1" : "") + "}";
            }
            if (prim_list.empty()) continue;
            meshes += std::string(mesh_count ? "," : "") + "{\"name\":" + quoted(m.name) + ",\"primitives\":[" + prim_list + "]}";
            nodes += std::string(node_count ? "," : "") + "{\"name\":" + quoted(m.name) + ",\"mesh\":" + std::to_string(mesh_count++) + "}";
            children.push_back(node_count++);
        }
        for (const GlbPlainEmpty& e : layer.empties) {
            // (GT3's axes turned into glTF's: x and z negated; the turn about the vertical stays)
            const float t[3] = {e.position[0] * kTurn[0], e.position[1] * kTurn[1], e.position[2] * kTurn[2]};
            const float q[4] = {0, std::sin(e.yaw * 0.5f), 0, std::cos(e.yaw * 0.5f)};
            nodes += std::string(node_count ? "," : "") + "{\"name\":" + quoted(e.name) + ",\"translation\":" + list(t, 3) +
                     ",\"rotation\":" + list(q, 4) + (e.extras.empty() ? std::string() : ",\"extras\":{\"gt3r\":" + e.extras + "}") + "}";
            children.push_back(node_count++);
        }
        nodes += std::string(node_count ? "," : "") + "{\"name\":" + quoted(layer.name) +
                 (children.empty() ? std::string() : ",\"children\":[" + join(children) + "]") + ",\"extras\":{\"gt3r\":{\"layer\":" +
                 quoted(layer.name) + (layer.extras.empty() ? std::string() : "," + layer.extras) + "}}}";
        roots.push_back(node_count++);
    }

    // The moving parts' one animation.
    if (!channels.empty()) {
        std::string ch, sm;
        int k = 0;
        for (const Channel& c : channels) {
            const size_t keys = c.times.size();
            if (keys == 0) continue;
            const int in = w.accessor(w.view(c.times.data(), keys * 4, 0), 5126, keys, "SCALAR",
                                      ",\"min\":[" + num(c.times.front()) + "],\"max\":[" + num(c.times.back()) + "]");
            const size_t comps = c.values.size() / keys;
            const int out = w.accessor(w.view(c.values.data(), c.values.size() * 4, 0), 5126, keys,
                                       comps == 4 ? "VEC4" : comps == 3 ? "VEC3" : "SCALAR");
            sm += std::string(k ? "," : "") + "{\"input\":" + std::to_string(in) + ",\"output\":" + std::to_string(out) +
                  ",\"interpolation\":\"" + (c.step ? "STEP" : "LINEAR") + "\"}";
            ch += std::string(k ? "," : "") + "{\"sampler\":" + std::to_string(k) + ",\"target\":{\"node\":" + std::to_string(c.node) +
                  ",\"path\":\"" + c.path + "\"}}";
            ++k;
        }
        if (k) animations = "{\"name\":\"moving parts\",\"channels\":[" + ch + "],\"samplers\":[" + sm + "]}", animation_count = 1;
    }

    // The course's other sections, in a node's extras (a 3D program keeps those; docs/formats/gltf.md "Course files").
    if (!blobs.empty()) {
        std::string list;
        for (size_t i = 0; i < blobs.size(); ++i)
            list += std::string(i ? "," : "") + "{\"name\":" + quoted(blobs[i].name) + ",\"data\":\"" +
                    gltf_state::base64(blobs[i].data.data(), blobs[i].data.size()) + "\"}";
        nodes += std::string(node_count ? "," : "") + "{\"name\":\"course data\",\"extras\":{\"gt3r\":{\"blobs\":[" + list + "]}}}";
        roots.push_back(node_count++);
    }

    const std::string scene_name = layers.empty() || !layers[0].model ? std::string() : layers[0].model->name;
    std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":" + quoted(app_identity().name) +
                       ",\"extras\":{\"gt3r\":{\"version\":1";
    json += "}}}";
    std::string used;
    if (unlit_used) used += "\"KHR_materials_unlit\"";
    if (specular_used) used += std::string(used.empty() ? "" : ",") + "\"KHR_materials_specular\"";
    if (!used.empty()) json += ",\"extensionsUsed\":[" + used + "]";
    json += ",\"scene\":0,\"scenes\":[{\"name\":" + quoted(scene_name) + ",\"nodes\":[" + join(roots) + "]}]";
    if (node_count) json += ",\"nodes\":[" + nodes + "]";
    if (mesh_count) json += ",\"meshes\":[" + meshes + "]";
    if (animation_count) json += ",\"animations\":[" + animations + "]";
    if (!materials.empty()) json += ",\"materials\":[" + materials + "]";
    if (image_count)
        json += ",\"images\":[" + images + "],\"textures\":[" + textures + "],\"samplers\":[" + sampler_list + "]";
    if (w.accessor_count) json += ",\"accessors\":[" + w.accessors + "]";
    if (w.view_count) json += ",\"bufferViews\":[" + w.views + "]";
    if (!w.bin.empty()) json += ",\"buffers\":[{\"byteLength\":" + std::to_string(w.bin.size()) + "}]";
    json += "}";

    Bytes out;
    const u32 header[3] = {0x46546C67u, 2, 0};
    out.insert(out.end(), reinterpret_cast<const u8*>(header), reinterpret_cast<const u8*>(header) + 12);
    append_chunk(out, 0x4E4F534Au, reinterpret_cast<const u8*>(json.data()), json.size(), ' ');
    if (!w.bin.empty()) append_chunk(out, 0x004E4942u, w.bin.data(), w.bin.size(), 0);
    const u32 total = u32(out.size());
    std::memcpy(&out[8], &total, 4);
    return out;
}

Bytes export_glb(const scene::Model& model, const GlbExportOptions& opt) {
    return export_glb_layers({{.model = &model, .name = ""}}, opt);
}

} // namespace gt3r
