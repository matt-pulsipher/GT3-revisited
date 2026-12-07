#include "formats/model/gltf_export.h"

#include "base/app_identity.h"
#include "formats/model/gltf_state.h"
#include "formats/png_writer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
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

// glTF faces +Z, GT3 -Z: a half turn about Y, r = (-1, 1, -1).
constexpr float kTurn[4] = {-1, 1, -1, 1};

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

Bytes export_glb_layers(const std::vector<GlbLayer>& layers, const GlbExportOptions& opt, const std::vector<GlbBlob>& blobs) {
    Writer w;
    std::string images, textures, sampler_list, materials, meshes, nodes;
    int image_count = 0, texture_count = 0, sampler_count = 0, mesh_count = 0, node_count = 0;
    std::map<int, int> samplers; // (clamp u, clamp v, nearest, no mips) -> sampler
    std::map<std::string, int> material_of; // material JSON (without its name) -> material
    std::map<std::string, int> names;       // material name -> uses
    bool unlit_used = false, specular_used = false;
    std::vector<int> roots;
    const bool grouped = layers.size() != 1 || !layers[0].name.empty();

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
            images += std::string(image_count ? "," : "") + "{\"name\":" +
                      quoted(tx.name.empty() ? "tex" + std::to_string(image_count) : tx.name) + ",\"bufferView\":" +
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
        for (const scene::Texture& tx : model.textures) add_image(tx, nullptr, {});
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

        auto material_index = [&](const scene::Primitive& p) -> int {
            int tex = p.texture >= 0 && size_t(p.texture) < model.textures.size() ? p.texture : -1;
            bool scaled = false;
            if (tex >= 0 && (p.flags & scene::kVertexColor2x)) {
                const int s = scaled_texture(tex);
                if (s >= 0) scaled = true;
                tex = s >= 0 ? s : first_texture + tex;
            } else if (tex >= 0) {
                tex += first_texture;
            }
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
            m += ",\"extras\":" + state_extras(p, scaled);
            if (auto it = material_of.find(m); it != material_of.end()) return it->second;
            const int n = int(material_of.size());
            std::string name = role_of(p, opt.rim, shiny_rim) + (tex >= 0 ? "_tex" + std::to_string(tex) : "_plain") +
                               (blend ? "_blend" : test ? "_cutout" : "") + (p.flags & scene::kDoubleSided ? "_2s" : "");
            if (const int used = names[name]++) name += "_" + std::to_string(used + 1);
            materials += std::string(n ? "," : "") + "{\"name\":" + quoted(name) + m + "}";
            material_of[m] = n;
            return n;
        };

        std::map<int, std::vector<int>> lod_nodes; // LOD -> mesh nodes
        for (const scene::Mesh& mesh : model.meshes) {
            if (opt.lod >= 0 && mesh.lod != opt.lod) continue;
            std::vector<const scene::Primitive*> prims;
            for (const scene::Primitive& p : mesh.primitives)
                if (exported(p, opt) && p.first_index + u64(p.index_count) <= mesh.indices.size()) prims.push_back(&p);
            if (prims.empty() || mesh.vertices.empty()) continue;
            const size_t n = mesh.vertices.size();
            bool normals = false;
            for (const scene::Vertex& v : mesh.vertices) normals |= any_nonzero(v.normal, 3);
            std::vector<float> pos(n * 3), nrm(normals ? n * 3 : 0), uv(n * 2);
            std::vector<u32> col(n);
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
            for (size_t i = 0; i < n; ++i) {
                const scene::Vertex& v = mesh.vertices[i];
                const float p[3] = {-v.pos[0], v.pos[1], -v.pos[2]};
                for (int k = 0; k < 3; ++k) {
                    pos[i * 3 + k] = p[k];
                    lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
                }
                if (normals) // (as the model holds them, a vertex without one included: (0, 0, 0))
                    nrm[i * 3] = -v.normal[0], nrm[i * 3 + 1] = v.normal[1], nrm[i * 3 + 2] = -v.normal[2];
                uv[i * 2] = v.uv[0], uv[i * 2 + 1] = v.uv[1];
                col[i] = v.color; // (the bytes as they are: kVertexColor2x primitives count 0x80 as 1.0)
            }
            char bounds[160];
            std::snprintf(bounds, sizeof bounds, ",\"min\":[%s,%s,%s],\"max\":[%s,%s,%s]", num(lo[0]).c_str(), num(lo[1]).c_str(),
                          num(lo[2]).c_str(), num(hi[0]).c_str(), num(hi[1]).c_str(), num(hi[2]).c_str());
            const int ap = w.accessor(w.view(pos.data(), pos.size() * 4, 34962), 5126, n, "VEC3", bounds);
            const int an = normals ? w.accessor(w.view(nrm.data(), nrm.size() * 4, 34962), 5126, n, "VEC3") : -1;
            const int au = w.accessor(w.view(uv.data(), uv.size() * 4, 34962), 5126, n, "VEC2");
            const int ac = w.accessor(w.view(col.data(), col.size() * 4, 34962), 5121, n, "VEC4", ",\"normalized\":true");
            std::string prim_list;
            for (const scene::Primitive* p : prims) {
                const int ai = w.accessor(w.view(mesh.indices.data() + p->first_index, size_t(p->index_count) * 4, 34963), 5125,
                                          p->index_count, "SCALAR");
                prim_list += std::string(prim_list.empty() ? "" : ",") + "{\"attributes\":{\"POSITION\":" + std::to_string(ap) +
                             (an >= 0 ? ",\"NORMAL\":" + std::to_string(an) : std::string()) + ",\"TEXCOORD_0\":" +
                             std::to_string(au) + ",\"COLOR_0\":" + std::to_string(ac) + "},\"indices\":" + std::to_string(ai) +
                             ",\"material\":" + std::to_string(material_index(*p)) + "}";
            }
            meshes += std::string(mesh_count ? "," : "") + "{\"name\":" + quoted(mesh.name) + ",\"primitives\":[" + prim_list + "]}";
            // The node's transform, turned with the vertices: R M R (R its own inverse).
            std::string matrix;
            static const std::array<float, 16> kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            if (mesh.transform != kIdentity) {
                matrix = ",\"matrix\":[";
                for (int c = 0; c < 4; ++c)
                    for (int r = 0; r < 4; ++r)
                        matrix += (c || r ? "," : "") + num(mesh.transform[size_t(c * 4 + r)] * kTurn[r] * kTurn[c]);
                matrix += "]";
            }
            std::string extras;
            if (mesh.lod != 0) extras += "\"lod\":" + std::to_string(mesh.lod);
            if (mesh.node != -1) extras += std::string(extras.empty() ? "" : ",") + "\"node\":" + std::to_string(mesh.node);
            nodes += std::string(node_count ? "," : "") + "{\"name\":" + quoted(mesh.name) + ",\"mesh\":" +
                     std::to_string(mesh_count) + matrix + (extras.empty() ? "" : ",\"extras\":{\"gt3r\":{" + extras + "}}") + "}";
            lod_nodes[mesh.lod].push_back(node_count++);
            ++mesh_count;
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
        nodes += std::string(node_count ? "," : "") + "{\"name\":" + quoted(layer.name) +
                 (top.empty() ? std::string() : ",\"children\":[" + join(top) + "]") + ",\"extras\":{\"gt3r\":{\"layer\":" +
                 quoted(layer.name) + ",\"model\":" + quoted(model.name) + ",\"firstTexture\":" + std::to_string(first_texture) +
                 ",\"textures\":" + std::to_string(model.textures.size()) + "}}}";
        roots.push_back(node_count++);
    }

    const std::string scene_name = layers.empty() || !layers[0].model ? std::string() : layers[0].model->name;
    std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":" + quoted(app_identity().name) +
                       ",\"extras\":{\"gt3r\":{\"version\":1";
    if (!blobs.empty()) {
        json += ",\"blobs\":[";
        for (size_t i = 0; i < blobs.size(); ++i)
            json += std::string(i ? "," : "") + "{\"name\":" + quoted(blobs[i].name) + ",\"bufferView\":" +
                    std::to_string(w.view(blobs[i].data.data(), blobs[i].data.size(), 0)) + "}";
        json += "]";
    }
    json += "}}}";
    std::string used;
    if (unlit_used) used += "\"KHR_materials_unlit\"";
    if (specular_used) used += std::string(used.empty() ? "" : ",") + "\"KHR_materials_specular\"";
    if (!used.empty()) json += ",\"extensionsUsed\":[" + used + "]";
    json += ",\"scene\":0,\"scenes\":[{\"name\":" + quoted(scene_name) + ",\"nodes\":[" + join(roots) + "]}]";
    if (node_count) json += ",\"nodes\":[" + nodes + "]";
    if (mesh_count) json += ",\"meshes\":[" + meshes + "]";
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

Bytes export_glb(const scene::Model& model, const GlbExportOptions& opt) { return export_glb_layers({{&model, ""}}, opt); }

} // namespace gt3r
