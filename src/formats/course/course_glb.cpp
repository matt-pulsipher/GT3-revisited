#include "formats/course/course_glb.h"

#include "formats/course/course_file.h"
#include "formats/course/course_model.h"
#include "formats/course/course_native.h"
#include "formats/course/road_glb.h"
#include "formats/course/road_layout.h"
#include "formats/model/gltf_export.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <sstream>

namespace gt3r::course {

namespace {

float rdf(ByteSpan d, size_t o) {
    u32 v = rd32(d, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

std::string num(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.9g", std::isfinite(v) ? double(v) : 0.0);
    return b;
}

std::vector<float> numbers(const std::string& s) {
    std::vector<float> out;
    std::istringstream in(s);
    std::string w;
    while (in >> w) {
        char* end = nullptr;
        const float f = std::strtof(w.c_str(), &end);
        if (end != w.c_str()) out.push_back(f);
    }
    return out;
}

bool yes(const std::string& s) {
    const std::string v = to_lower(trim(s));
    return v == "yes" || v == "on" || v == "true" || v == "1";
}

void clamp_sizes(RoadReflectionSettings& p) {
    p.width = std::clamp(p.width, 8, 1024);
    p.height = std::clamp(p.height, 8, 1024);
    p.blur = std::clamp(p.blur, 0, 16);
}

// The passes drawn over the scenery: no surface of their own.
bool pass(const scene::Primitive& p) {
    return (p.flags & (scene::kAlphaOnly | scene::kDepthOnly | scene::kMultiplyDest | scene::kEnvironmentMap |
                       scene::kDestAlphaAdd)) ||
           p.env_kind != 0 || (p.material.valid && p.material.specular_local);
}

std::array<float, 3> world(const scene::Mesh& m, const float* p) {
    const float* t = m.transform.data();
    return {t[0] * p[0] + t[4] * p[1] + t[8] * p[2] + t[12], t[1] * p[0] + t[5] * p[1] + t[9] * p[2] + t[13],
            t[2] * p[0] + t[6] * p[1] + t[10] * p[2] + t[14]};
}
std::array<float, 3> world_dir(const scene::Mesh& m, const float* n) {
    const float* t = m.transform.data();
    return {t[0] * n[0] + t[4] * n[1] + t[8] * n[2], t[1] * n[0] + t[5] * n[1] + t[9] * n[2], t[2] * n[0] + t[6] * n[1] + t[10] * n[2]};
}

// The height of the reflective surfaces on a grid over them; a point off them takes the nearest cell's.
class HeightField {
public:
    void add(const std::array<float, 3>& a, const std::array<float, 3>& b, const std::array<float, 3>& c) { tris_.push_back({a, b, c}); }
    bool empty() const { return tris_.empty(); }
    void build() {
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        for (const auto& t : tris_)
            for (const auto& v : t) lo[0] = std::min(lo[0], v[0]), lo[1] = std::min(lo[1], v[2]), hi[0] = std::max(hi[0], v[0]), hi[1] = std::max(hi[1], v[2]);
        x0_ = lo[0], z0_ = lo[1];
        cell_ = std::max({2.0f, (hi[0] - lo[0]) / 1024.0f, (hi[1] - lo[1]) / 1024.0f});
        nx_ = std::max(1, int((hi[0] - lo[0]) / cell_) + 1), nz_ = std::max(1, int((hi[1] - lo[1]) / cell_) + 1);
        h_.assign(size_t(nx_) * nz_, -1e30f);
        std::vector<bool> set(h_.size(), false);
        for (const auto& t : tris_) {
            const float minx = std::min({t[0][0], t[1][0], t[2][0]}), maxx = std::max({t[0][0], t[1][0], t[2][0]});
            const float minz = std::min({t[0][2], t[1][2], t[2][2]}), maxz = std::max({t[0][2], t[1][2], t[2][2]});
            const int i0 = std::clamp(int((minx - x0_) / cell_), 0, nx_ - 1), i1 = std::clamp(int((maxx - x0_) / cell_), 0, nx_ - 1);
            const int k0 = std::clamp(int((minz - z0_) / cell_), 0, nz_ - 1), k1 = std::clamp(int((maxz - z0_) / cell_), 0, nz_ - 1);
            const float d = (t[1][2] - t[2][2]) * (t[0][0] - t[2][0]) + (t[2][0] - t[1][0]) * (t[0][2] - t[2][2]);
            for (int k = k0; k <= k1; ++k)
                for (int i = i0; i <= i1; ++i) {
                    const float x = x0_ + (float(i) + 0.5f) * cell_, z = z0_ + (float(k) + 0.5f) * cell_;
                    float y;
                    if (std::fabs(d) > 1e-9f) {
                        const float a = ((t[1][2] - t[2][2]) * (x - t[2][0]) + (t[2][0] - t[1][0]) * (z - t[2][2])) / d;
                        const float b = ((t[2][2] - t[0][2]) * (x - t[2][0]) + (t[0][0] - t[2][0]) * (z - t[2][2])) / d;
                        const float c = 1 - a - b;
                        const float slack = cell_ / std::max(1.0f, std::max(maxx - minx, maxz - minz)); // (thin strips: the cell's centre)
                        if (a < -slack || b < -slack || c < -slack) continue;
                        y = a * t[0][1] + b * t[1][1] + c * t[2][1];
                    } else {
                        y = std::max({t[0][1], t[1][1], t[2][1]});
                    }
                    float& h = h_[size_t(k) * nx_ + i];
                    if (!set[size_t(k) * nx_ + i] || y > h) h = y, set[size_t(k) * nx_ + i] = true;
                }
        }
        // Cells off the surfaces: the nearest set cell's height (breadth first).
        std::deque<int> q;
        for (size_t i = 0; i < set.size(); ++i)
            if (set[i]) q.push_back(int(i));
        if (q.empty()) { // (no triangle reached a cell's center)
            float y = 0;
            for (const auto& t : tris_) y += t[0][1];
            std::fill(h_.begin(), h_.end(), y / float(tris_.size()));
            return;
        }
        while (!q.empty()) {
            const int c = q.front();
            q.pop_front();
            const int i = c % nx_, k = c / nx_;
            const int nb[4][2] = {{i - 1, k}, {i + 1, k}, {i, k - 1}, {i, k + 1}};
            for (const auto& n : nb) {
                if (n[0] < 0 || n[1] < 0 || n[0] >= nx_ || n[1] >= nz_) continue;
                const size_t j = size_t(n[1]) * nx_ + n[0];
                if (set[j]) continue;
                set[j] = true, h_[j] = h_[size_t(c)];
                q.push_back(int(j));
            }
        }
    }
    float at(float x, float z) const {
        const int i = std::clamp(int(std::floor((x - x0_) / cell_)), 0, nx_ - 1), k = std::clamp(int(std::floor((z - z0_) / cell_)), 0, nz_ - 1);
        return h_[size_t(k) * nx_ + i];
    }

private:
    std::vector<std::array<std::array<float, 3>, 3>> tris_;
    std::vector<float> h_;
    float x0_ = 0, z0_ = 0, cell_ = 2;
    int nx_ = 1, nz_ = 1;
};

} // namespace

RoadReflectionSettings RoadReflectionSettings::from_env0(ByteSpan env, bool tinted) {
    RoadReflectionSettings p;
    if (env.size() < 0xE80 || std::memcmp(env.data(), "Env0", 4) != 0) return p;
    const u32 flags = rd32(env, 0x10);
    p.mode = int(rd32(env, 0xC20) & 0xFF);
    p.width = int(rd32(env, 0xC24)), p.height = int(rd32(env, 0xC28)), p.blur = int(rd32(env, 0xC2C));
    clamp_sizes(p);
    if (tinted) {
        p.tint = {rdf(env, 0xC10), rdf(env, 0xC14), rdf(env, 0xC18)};
        p.gain = rdf(env, 0xC1C);
    }
    p.fog_rgb = {rdf(env, 0xC40), rdf(env, 0xC44), rdf(env, 0xC48)};
    p.fog_a = rdf(env, 0xC50), p.fog_b = rdf(env, 0xC54);
    p.cars = (flags & 0x10000) != 0;
    p.streaks = (flags & 0x20000) != 0;
    p.streak_rgb = {rdf(env, 0xE60), rdf(env, 0xE64), rdf(env, 0xE68)};
    p.streak_gain = rdf(env, 0xE6C);
    p.width_head_on = rdf(env, 0xE70), p.width_side = rdf(env, 0xE74);
    p.cap = rdf(env, 0xE78), p.length = rdf(env, 0xE7C);
    return p;
}

RoadReflectionSettings RoadReflectionSettings::from_ini(const IniDocument::Section& s) {
    RoadReflectionSettings p;
    auto three = [](const std::vector<float>& v, std::array<float, 3>& out) {
        if (v.size() >= 3) out = {v[0], v[1], v[2]};
        else if (v.size() == 1) out = {v[0], v[0], v[0]};
    };
    for (const auto& [key_raw, value] : s.entries) {
        const std::string key = to_lower(trim(key_raw));
        const std::vector<float> v = numbers(value);
        const std::string word = to_lower(trim(value));
        if (key == "blend") p.mode = word == "add" ? 0x58 : word == "mix" ? 0x54 : v.empty() ? p.mode : int(v[0]);
        else if (key == "size" && v.size() >= 2) p.width = int(v[0]), p.height = int(v[1]);
        else if (key == "size" && v.size() == 1) p.width = p.height = int(v[0]);
        else if (key == "blur" && !v.empty()) p.blur = int(v[0]);
        else if (key == "color") three(v, p.tint);
        else if (key == "gain" && !v.empty()) p.gain = v[0];
        else if (key == "fog") three(v, p.fog_rgb);
        else if (key == "fog_distance" && !v.empty()) p.fog_a = v[0];
        else if (key == "fog_visibility" && !v.empty()) p.fog_b = v[0];
        else if (key == "mirrored_cars") p.cars = yes(value);
        else if (key == "lamp_streaks") p.streaks = yes(value);
        else if (key == "streak_color") three(v, p.streak_rgb);
        else if (key == "streak_gain" && !v.empty()) p.streak_gain = v[0];
        else if (key == "streak_width" && v.size() >= 2) p.width_head_on = v[0], p.width_side = v[1];
        else if (key == "streak_cap" && !v.empty()) p.cap = v[0];
        else if (key == "streak_length" && !v.empty()) p.length = v[0];
    }
    clamp_sizes(p);
    return p;
}

std::string RoadReflectionSettings::to_ini(bool tinted) const {
    std::string o = "[road_reflection]\n";
    o += "blend = " + (mode == 0x58 ? std::string("add") : mode == 0x54 ? std::string("mix") : std::to_string(mode)) + "\n";
    o += "size = " + std::to_string(width) + " " + std::to_string(height) + "\n";
    o += "blur = " + std::to_string(blur) + "\n";
    if (tinted) o += "color = " + num(tint[0]) + " " + num(tint[1]) + " " + num(tint[2]) + "\ngain = " + num(gain) + "\n";
    o += "fog = " + num(fog_rgb[0]) + " " + num(fog_rgb[1]) + " " + num(fog_rgb[2]) + "\n";
    o += "fog_distance = " + num(fog_a) + "\nfog_visibility = " + num(fog_b) + "\n";
    o += std::string("mirrored_cars = ") + (cars ? "yes" : "no") + "\nlamp_streaks = " + (streaks ? "yes" : "no") + "\n";
    o += "streak_color = " + num(streak_rgb[0]) + " " + num(streak_rgb[1]) + " " + num(streak_rgb[2]) + "\n";
    o += "streak_gain = " + num(streak_gain) + "\nstreak_width = " + num(width_head_on) + " " + num(width_side) + "\n";
    o += "streak_cap = " + num(cap) + "\nstreak_length = " + num(length) + "\n";
    return o;
}

Bytes export_course_glb(ByteSpan course, const std::string& name, std::string* ini) {
    const CourseFile file = CourseFile::parse(course);
    std::vector<scene::Model> models;
    std::vector<const char*> names;
    std::vector<gtm1::MovingParts> moving;          // per layer: its moving parts
    std::vector<std::vector<gtm1::ClutSet>> cluts; // and its color animations
    std::vector<NativeJson> native;                // and its native data
    models.reserve(std::size(kCourseLayers));
    moving.reserve(std::size(kCourseLayers));
    cluts.reserve(std::size(kCourseLayers));
    native.reserve(std::size(kCourseLayers));
    for (const CourseLayer& l : kCourseLayers) {
        const ByteSpan s = file.section(course, l.slot);
        if (s.empty() || !gtm1::Gtm1::is_gtm1(s)) continue;
        CourseModelOptions o;
        o.scenery = l.slot == kSlotScenery, o.scenery2 = l.slot == kSlotScenery2, o.course_line = l.slot == kSlotCourseLine;
        o.backdrop = l.slot == kSlotBackdrop, o.sky = l.slot == kSlotSky, o.sky_low = l.slot == kSlotSky2;
        o.sky_object = l.slot == kSlotSkyObject, o.road_reflection = l.slot == 9, o.road_reflection_mask = l.slot == 13;
        o.reflections = true;  // the road sheen and the environment passes
        o.frame_alpha = true;  // the frame-alpha masks and colour-only passes
        std::vector<gtm1::AnimatedNodes> animated;
        cluts.emplace_back();
        std::vector<gtm1::PacketRecipe> recipes;
        models.push_back(build_course_model(course, o, name, &cluts.back(), &animated, &recipes));
        native.push_back(native_json(s, recipes));
        moving.push_back(animated.empty() ? gtm1::MovingParts{} : animated[0].moving_parts());
        names.push_back(l.name);
    }
    std::vector<GlbLayer> layers;
    for (size_t i = 0; i < models.size(); ++i)
        layers.push_back({&models[i], names[i], &moving[i], &cluts[i], &native[i].recipes, native[i].layer});
    GlbExportOptions eo;
    eo.lod = -1;
    eo.passes = true;
    eo.exact_colors = true;
    if (ini) {
        ini->clear();
        const ByteSpan reflection = file.section(course, 9);
        if (!reflection.empty() && gtm1::Gtm1::is_gtm1(reflection))
            *ini = RoadReflectionSettings::from_env0(file.section(course, kSlotEnv)).to_ini();
    }
    // Every other section as it is ("slot <n>"): the environment, visibility lists, road, AI lines, cameras, map...
    std::vector<GlbBlob> blobs;
    for (const CourseSection& sec : file.sections()) {
        if (std::any_of(std::begin(kCourseLayers), std::end(kCourseLayers), [&](const CourseLayer& l) {
                const ByteSpan s = file.section(course, l.slot);
                return l.slot == sec.slot && !s.empty() && gtm1::Gtm1::is_gtm1(s);
            }))
            continue;
        blobs.push_back({"slot " + std::to_string(sec.slot), file.section(course, sec.slot)});
    }
    // The road's triangles, their surfaces and light values to edit (the section itself is among the blobs).
    std::vector<GlbPlainLayer> plain;
    const ByteSpan road = file.section(course, kSlotRoad);
    if (has_magic(road, "GTRW") && road.size() >= 0x60) {
        plain.push_back(road_glb_layer(gtrw_road_mesh(road), gt3_road_surfaces()));
        plain.push_back(layout_glb_layer(road, file.section(course, kSlotAiLines)));
    }
    return export_glb_layers(layers, eo, blobs, plain);
}

float road_reflectivity(float r) { return std::clamp((0.5f - r) / 0.5f, 0.0f, 1.0f); }

RoadReflectionModels make_road_reflection(const scene::Model& scenery, const std::vector<std::vector<GlbSurface>>& rough) {
    RoadReflectionModels out;
    out.mirror.name = scenery.name + "/road_reflection";
    out.mask.name = scenery.name + "/road_reflection_mask";
    auto surface = [&](size_t m, size_t p) -> const GlbSurface* {
        return m < rough.size() && p < rough[m].size() ? &rough[m][p] : nullptr;
    };
    // The mask: each reflective surface, in world space.
    HeightField hf;
    std::map<const scene::Texture*, int> mask_texture;
    std::vector<std::vector<bool>> reflective(scenery.meshes.size());
    for (size_t mi = 0; mi < scenery.meshes.size(); ++mi) {
        const scene::Mesh& m = scenery.meshes[mi];
        reflective[mi].assign(m.primitives.size(), false);
        for (size_t pi = 0; pi < m.primitives.size(); ++pi) {
            const scene::Primitive& p = m.primitives[pi];
            const GlbSurface* s = surface(mi, pi);
            if (!s || pass(p) || p.index_count < 3) continue;
            float w = road_reflectivity(s->roughness);
            int tex = -1;
            if (s->roughness_map) {
                // Each texel's reflectivity in the alpha of a texture of its own (glTF: roughness in green, x the factor).
                auto it = mask_texture.find(s->roughness_map.get());
                if (it == mask_texture.end()) {
                    scene::Texture t = *s->roughness_map;
                    t.name += "_reflectivity";
                    std::vector<u32> v(t.rgba.begin(), t.rgba.end());
                    bool any = false;
                    for (u32& c : v) {
                        const float r = s->roughness * float((c >> 8) & 0xFF) / 255.0f;
                        const u32 a = u32(std::lround(road_reflectivity(r) * 255.0f));
                        any |= a != 0;
                        c = 0x00FFFFFFu | a << 24;
                    }
                    t.rgba = std::move(v);
                    int idx = -1;
                    if (any) {
                        idx = int(out.mask.textures.size());
                        out.mask.textures.push_back(std::move(t));
                    }
                    it = mask_texture.emplace(s->roughness_map.get(), idx).first;
                }
                tex = it->second;
                w = tex >= 0 ? 1.0f : 0.0f;
            }
            if (w <= 0) continue;
            reflective[mi][pi] = true;
            scene::Mesh mk;
            mk.name = m.name;
            mk.node = m.node;
            std::map<u32, u32> remap;
            for (u32 i = p.first_index; i < p.first_index + p.index_count && i < m.indices.size(); ++i) {
                auto [it, fresh] = remap.emplace(m.indices[i], u32(mk.vertices.size()));
                if (fresh) {
                    scene::Vertex v = m.vertices[m.indices[i]];
                    const auto q = world(m, v.pos);
                    std::copy(q.begin(), q.end(), v.pos);
                    v.color = 0x00FFFFFFu | u32(std::lround(w * 255.0f)) << 24;
                    mk.vertices.push_back(v);
                }
                mk.indices.push_back(it->second);
            }
            for (size_t i = 0; i + 2 < mk.indices.size(); i += 3)
                hf.add({mk.vertices[mk.indices[i]].pos[0], mk.vertices[mk.indices[i]].pos[1], mk.vertices[mk.indices[i]].pos[2]},
                       {mk.vertices[mk.indices[i + 1]].pos[0], mk.vertices[mk.indices[i + 1]].pos[1], mk.vertices[mk.indices[i + 1]].pos[2]},
                       {mk.vertices[mk.indices[i + 2]].pos[0], mk.vertices[mk.indices[i + 2]].pos[1], mk.vertices[mk.indices[i + 2]].pos[2]});
            scene::Primitive q;
            q.index_count = u32(mk.indices.size());
            q.texture = tex;
            q.flags = scene::kAlphaOnly | scene::kUnlit | scene::kNoDepthWrite | (p.flags & scene::kDoubleSided);
            mk.primitives.push_back(q);
            out.mask.meshes.push_back(std::move(mk));
        }
    }
    if (hf.empty()) return {};
    hf.build();

    // The mirror: every other surface, about the height under it.
    std::map<int, int> texture_of;
    for (size_t mi = 0; mi < scenery.meshes.size(); ++mi) {
        const scene::Mesh& m = scenery.meshes[mi];
        scene::Mesh mr;
        mr.name = m.name;
        mr.node = m.node;
        std::vector<int> at(m.vertices.size(), -1);
        std::vector<float> plane(m.vertices.size(), 0);
        for (size_t pi = 0; pi < m.primitives.size(); ++pi) {
            const scene::Primitive& p = m.primitives[pi];
            if (reflective[mi][pi] || pass(p) || (p.flags & scene::kAlphaOnly)) continue;
            scene::Primitive q = p;
            q.first_index = u32(mr.indices.size());
            for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count && i + 2 < m.indices.size(); i += 3) {
                u32 tri[3];
                bool above = false;
                for (int k = 0; k < 3; ++k) {
                    const u32 src = m.indices[i + u32(k)];
                    if (at[src] < 0) {
                        scene::Vertex v = m.vertices[src];
                        const auto w = world(m, v.pos);
                        const auto n = world_dir(m, v.normal);
                        const float h = hf.at(w[0], w[2]);
                        plane[src] = w[1] - h;
                        v.pos[0] = w[0], v.pos[1] = 2 * h - w[1], v.pos[2] = w[2];
                        v.normal[0] = n[0], v.normal[1] = -n[1], v.normal[2] = n[2];
                        at[src] = int(mr.vertices.size());
                        mr.vertices.push_back(v);
                    }
                    above |= plane[src] > 0;
                    tri[k] = u32(at[src]);
                }
                if (!above) continue; // (wholly below the road: under it, not reflected in it)
                mr.indices.insert(mr.indices.end(), {tri[0], tri[2], tri[1]}); // (mirrored: the winding turns)
            }
            q.index_count = u32(mr.indices.size()) - q.first_index;
            if (q.index_count == 0) continue;
            if (p.texture >= 0 && size_t(p.texture) < scenery.textures.size()) {
                auto [it, fresh] = texture_of.emplace(p.texture, int(out.mirror.textures.size()));
                if (fresh) out.mirror.textures.push_back(scenery.textures[size_t(p.texture)]);
                q.texture = it->second;
            }
            mr.primitives.push_back(q);
        }
        if (!mr.primitives.empty()) out.mirror.meshes.push_back(std::move(mr));
    }
    out.mirror.compute_bounds();
    out.mask.compute_bounds();
    return out;
}

std::vector<int> node_list_slots(int model_slot) {
    switch (model_slot) {
    case kSlotScenery: return {2, 3, 4, 7, 29}; // the view's, the mirror's and the 2P halves' lists; the lamp glows' per node
    case kSlotScenery2: return {6};
    case 9: return {10};
    case 13: return {14};
    default: return {};
    }
}

std::array<Bytes, kSlotCount> course_sections_from_glb(ByteSpan file, const std::vector<int>& slots,
                                                       std::array<scene::Model, kSlotCount>* models, ByteSpan plain_like) {
    const GlbDocument glb(file);
    auto wanted = [&](int slot) { return slots.empty() || std::find(slots.begin(), slots.end(), slot) != slots.end(); };
    std::array<Bytes, kSlotCount> sections;
    for (auto& [name, data] : glb.blobs()) {
        if (name.rfind("slot ", 0) != 0) continue;
        const int slot = std::atoi(name.c_str() + 5);
        if (slot >= 0 && slot < int(kSlotCount) && wanted(slot)) sections[size_t(slot)] = std::move(data);
    }
    if (!sections[kSlotRoad].empty()) {
        // The road, then its layout (walls, start grid, checkpoints) and the AI lines on it.
        sections[kSlotRoad] = gtrw_from_glb(glb, sections[kSlotRoad]);
        LayoutFromGlb layout = layout_from_glb(glb, sections[kSlotRoad], wanted(kSlotAiLines) ? ByteSpan(sections[kSlotAiLines]) : ByteSpan());
        sections[kSlotRoad] = std::move(layout.gtrw);
        if (wanted(kSlotAiLines) && !sections[kSlotAiLines].empty()) sections[kSlotAiLines] = std::move(layout.ai);
    }
    const std::vector<std::string> present = glb.layers();
    for (const CourseLayer& l : kCourseLayers) {
        if (!wanted(l.slot) || std::find(present.begin(), present.end(), l.name) == present.end()) continue;
        GlbNative native;
        gtm1::MovingParts moving;
        scene::Model m = glb.model(l.name, texture_pack::Pack::kMaxSide, nullptr, &moving, nullptr, &native);
        if (native.layer.is_object()) {
            sections[size_t(l.slot)] = gtm1::write_gtm1(native_source(m, native.recipes, native.layer, &moving));
        } else {
            // A model of its own (made in a 3D program): drawn whole, the lists that name another model's nodes left out.
            if (plain_like.empty())
                throw FormatError(std::string("layer \"") + l.name + "\" has no native data: a model of your own is made through a course recipe");
            std::vector<PlainTexture> placed;
            sections[size_t(l.slot)] = gtm1::write_gtm1(plain_source(m, plain_like, &placed));
            if (models) // (its pictures under the names of the textures written: check_ps2_limits)
                for (const PlainTexture& t : placed) {
                    scene::Texture copy = m.textures[size_t(t.texture)];
                    copy.name = "set" + std::to_string(t.set) + "_" + std::to_string(t.record);
                    m.textures.push_back(std::move(copy));
                }
            for (int list : node_list_slots(l.slot)) sections[size_t(list)].clear();
        }
        if (models) (*models)[size_t(l.slot)] = std::move(m);
    }
    // A layer missing whose model the carried sections name (its visibility lists): refused, not a course without it.
    for (const CourseLayer& l : kCourseLayers) {
        if (!wanted(l.slot) || !sections[size_t(l.slot)].empty()) continue;
        for (int list : node_list_slots(l.slot))
            if (wanted(list) && !sections[size_t(list)].empty())
                throw FormatError(std::string("the file has no layer \"") + l.name + "\", and its section " + std::to_string(list) +
                                  " names that model's nodes (was the layer's root node deleted, or its custom properties lost?)");
    }
    return sections;
}

RoadReflectionModels glb_road_reflection(ByteSpan glb) { return glb_road_reflection(GlbDocument(glb)); }

RoadReflectionModels glb_road_reflection(const GlbDocument& glb) {
    const std::vector<std::string> layers = glb.layers();
    const bool has = [&](const char* l) { return std::find(layers.begin(), layers.end(), l) != layers.end(); }("road_reflection");
    if (has && std::find(layers.begin(), layers.end(), "road_reflection_mask") != layers.end()) {
        RoadReflectionModels out;
        out.mirror = glb.model("road_reflection");
        out.mask = glb.model("road_reflection_mask");
        return out;
    }
    std::vector<std::vector<GlbSurface>> rough;
    const scene::Model scenery =
        glb.model(std::find(layers.begin(), layers.end(), "scenery") != layers.end() ? "scenery" : "", 8192, &rough);
    return make_road_reflection(scenery, rough);
}

} // namespace gt3r::course
