#include "formats/course/road_glb.h"

#include "formats/course/course_file.h"
#include "formats/json.h"
#include "formats/model/gltf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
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

void wr16(Bytes& d, size_t o, u16 v) {
    d[o] = u8(v), d[o + 1] = u8(v >> 8);
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(u8(c)));
    return s;
}

// A key for a triangle's corners, whatever corner it starts from and whichever way a 3D program turned it.
using CornerKey = std::array<u64, 3>;
CornerKey corner_key(u64 a, u64 b, u64 c) {
    CornerKey k{a, b, c};
    std::sort(k.begin(), k.end());
    return k;
}
// A position to the millimetre (corners matched by position: the vertices' indices are missing).
u64 position_key(const std::array<float, 3>& p) {
    u64 k = 0;
    for (float f : p) k = k * 0x9E3779B97F4A7C15ull + u64(s64(std::llround(double(f) * 1000.0)));
    return k;
}

} // namespace

const RoadSurfaceNames& gt3_road_surfaces() {
    // Material values and flag bits: docs/formats/course.md "GTRW: road surface" (material 6 is unused on the disc;
    // 8 and 9 have no known meaning; flags 0x08 and 0x10 are named for what they mark where they are used).
    static const RoadSurfaceNames kNames{
        {{0, "tarmac", {0.10f, 0.10f, 0.11f}},
         {1, "curb", {0.75f, 0.06f, 0.05f}},
         {2, "grass", {0.12f, 0.50f, 0.08f}},
         {3, "gravel", {0.50f, 0.46f, 0.40f}},
         {4, "sand", {0.88f, 0.76f, 0.40f}},
         {5, "dirt", {0.42f, 0.25f, 0.10f}},
         {7, "paved", {0.36f, 0.36f, 0.40f}}},
        {{0x01, "pit", {0.95f, 0.80f, 0.05f}},
         {0x02, "wet", {0.05f, 0.25f, 0.90f}},
         {0x08, "covered", {0.0f, 0.0f, 0.0f}},
         {0x10, "stripes", {1.0f, 1.0f, 1.0f}}},
        {{"kerb", 1}},
    };
    return kNames;
}

std::string road_surface_name(u16 material, u16 flags, const RoadSurfaceNames& names) {
    std::string out = "surface ";
    const auto m = std::find_if(names.materials.begin(), names.materials.end(), [&](const RoadSurfaceWord& w) { return w.value == material; });
    out += m != names.materials.end() ? std::string(m->word) : std::to_string(material);
    for (u32 bit = 1; bit <= 0x8000; bit <<= 1) {
        if (!(flags & bit)) continue;
        const auto f = std::find_if(names.flags.begin(), names.flags.end(), [&](const RoadSurfaceWord& w) { return w.value == bit; });
        char hex[16];
        std::snprintf(hex, sizeof hex, "0x%x", bit);
        out += " " + (f != names.flags.end() ? std::string(f->word) : std::string(hex));
    }
    return out;
}

std::optional<std::pair<u16, u16>> parse_road_surface_name(const std::string& name, const RoadSurfaceNames& names) {
    std::string s = lower(name);
    // (a 3D program's copy: "surface grass.001")
    if (const size_t dot = s.rfind('.'); dot != std::string::npos && dot + 1 < s.size() &&
                                         std::all_of(s.begin() + long(dot) + 1, s.end(), [](char c) { return std::isdigit(u8(c)); }))
        s.resize(dot);
    std::replace(s.begin(), s.end(), '_', ' ');
    std::istringstream in(s);
    std::string w;
    if (!(in >> w) || w != "surface" || !(in >> w)) return std::nullopt;
    auto number = [](const std::string& t, u32 max) -> std::optional<u32> {
        if (t.empty()) return std::nullopt;
        char* end = nullptr;
        const unsigned long v = std::strtoul(t.c_str(), &end, t.rfind("0x", 0) == 0 ? 16 : 10);
        if (*end || v > max || !std::isdigit(u8(t[0]))) return std::nullopt;
        return u32(v);
    };
    std::optional<u32> material;
    for (const RoadSurfaceWord& m : names.materials)
        if (w == m.word) material = m.value;
    for (const auto& [word, value] : names.aliases)
        if (w == word) material = value;
    if (!material) material = number(w, 0xFFFF);
    if (!material) return std::nullopt;
    u32 flags = 0;
    while (in >> w) {
        std::optional<u32> bit;
        for (const RoadSurfaceWord& f : names.flags)
            if (w == f.word) bit = f.value;
        if (!bit) bit = number(w, 0xFFFF);
        if (!bit) return std::nullopt;
        flags |= *bit;
    }
    return std::pair<u16, u16>{u16(*material), u16(flags)};
}

std::array<float, 3> road_surface_color(u16 material, u16 flags, const RoadSurfaceNames& names) {
    const auto m = std::find_if(names.materials.begin(), names.materials.end(), [&](const RoadSurfaceWord& w) { return w.value == material; });
    std::array<float, 3> c = m != names.materials.end() ? m->color : names.unknown_color;
    for (const RoadSurfaceWord& f : names.flags)
        if (flags & f.value)
            for (size_t k = 0; k < 3; ++k) c[k] = c[k] * 0.65f + f.color[k] * 0.35f;
    return c;
}

GlbPlainLayer road_glb_layer(const RoadMesh& road, const RoadSurfaceNames& names, const std::string& layer) {
    GlbPlainLayer out;
    out.name = layer;
    std::map<u32, int> material_of; // material << 16 | flags -> out.materials
    auto material = [&](u16 m, u16 f) {
        auto [it, fresh] = material_of.emplace(u32(m) << 16 | f, int(out.materials.size()));
        if (fresh)
            out.materials.push_back({road_surface_name(m, f, names), road_surface_color(m, f, names),
                                     "{\"surface\":{\"material\":" + std::to_string(m) + ",\"flags\":" + std::to_string(f) + "}}"});
        return it->second;
    };
    // Each segment's triangles; a segment's mesh holds the vertices its triangles use, in the road's order.
    std::map<u32, std::vector<u32>> segments;
    for (u32 t = 0; t < road.triangles.size(); ++t) segments[road.triangles[t].segment].push_back(t);
    for (const auto& [segment, tris] : segments) {
        GlbPlainMesh mesh;
        mesh.name = "segment " + std::to_string(segment);
        std::vector<u32> used;
        for (u32 t : tris)
            for (u32 v : road.triangles[t].v) used.push_back(v);
        std::sort(used.begin(), used.end());
        used.erase(std::unique(used.begin(), used.end()), used.end());
        std::map<u32, u32> local;
        GlbPlainAttribute id{"_GT3R_VERTEX", 1, {}}, light{"_GT3R_LIGHT", 2, {}};
        for (u32 v : used) {
            if (v >= road.vertices.size()) continue;
            local[v] = u32(mesh.positions.size() / 3);
            const RoadMesh::Vertex& rv = road.vertices[v];
            mesh.positions.insert(mesh.positions.end(), rv.pos.begin(), rv.pos.end());
            id.values.push_back(float(v));
            light.values.push_back(float(rv.light[0])), light.values.push_back(float(rv.light[1]));
        }
        mesh.attributes = {std::move(id), std::move(light)};
        std::map<int, size_t> prim_of;
        for (u32 t : tris) {
            const RoadMesh::Triangle& tri = road.triangles[t];
            if (std::any_of(tri.v.begin(), tri.v.end(), [&](u32 v) { return !local.count(v); })) continue;
            const int m = material(tri.material, tri.flags);
            auto [it, fresh] = prim_of.emplace(m, mesh.primitives.size());
            if (fresh) mesh.primitives.push_back({m, {}});
            for (u32 v : tri.v) mesh.primitives[it->second].indices.push_back(local[v]);
        }
        out.meshes.push_back(std::move(mesh));
    }
    return out;
}

RoadMesh road_mesh_from_glb(ByteSpan glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer) {
    const std::vector<std::string> layers = glb_layers(glb);
    if (std::find(layers.begin(), layers.end(), layer) == layers.end()) return original;
    const GlbPlainLayer file = glb_plain_layer(glb, layer);

    // Each material's surface: its name when it reads as one, else its extras.
    std::vector<std::pair<u16, u16>> surface(file.materials.size());
    for (size_t i = 0; i < file.materials.size(); ++i) {
        const GlbPlainMaterial& m = file.materials[i];
        if (auto s = parse_road_surface_name(m.name, names)) {
            surface[i] = *s;
            continue;
        }
        const json::Value x = m.extras.empty() ? json::Value{} : json::Value::parse(m.extras);
        const json::Value& s = x["surface"];
        if (!s["material"].is_number())
            throw FormatError("road layer: the material \"" + m.name +
                              "\" is no road surface (name it like \"surface tarmac\" or \"surface grass wet\")");
        surface[i] = {u16(std::clamp(s["material"].integer(), 0, 0xFFFF)), u16(std::clamp(s["flags"].integer(), 0, 0xFFFF))};
    }

    // The road's triangles by their corners: the vertices' indices, or without them their positions.
    bool by_index = !file.meshes.empty();
    for (const GlbPlainMesh& m : file.meshes)
        by_index &= std::any_of(m.attributes.begin(), m.attributes.end(), [](const GlbPlainAttribute& a) { return a.name == "_GT3R_VERTEX"; });
    auto original_key = [&](const RoadMesh::Triangle& t) {
        if (by_index) return corner_key(t.v[0], t.v[1], t.v[2]);
        return corner_key(position_key(original.vertices[t.v[0]].pos), position_key(original.vertices[t.v[1]].pos),
                          position_key(original.vertices[t.v[2]].pos));
    };
    std::map<CornerKey, std::vector<u32>> originals;
    for (u32 t = 0; t < original.triangles.size(); ++t) originals[original_key(original.triangles[t])].push_back(t);

    RoadMesh out = original;
    std::map<CornerKey, std::vector<std::pair<u16, u16>>> found; // per corner key, the surfaces of the file's triangles
    size_t added = 0, moved = 0;
    constexpr float kTolerance = 0.005f; // metres
    for (const GlbPlainMesh& m : file.meshes) {
        const size_t n = m.positions.size() / 3;
        const GlbPlainAttribute *id = nullptr, *light = nullptr;
        for (const GlbPlainAttribute& a : m.attributes) {
            if (a.name == "_GT3R_VERTEX" && a.components == 1) id = &a;
            if (a.name == "_GT3R_LIGHT" && a.components == 2) light = &a;
        }
        std::vector<u64> key_of(n);
        std::vector<bool> placed(n, true);
        for (size_t i = 0; i < n; ++i) {
            const std::array<float, 3> p{m.positions[i * 3], m.positions[i * 3 + 1], m.positions[i * 3 + 2]};
            if (!by_index) {
                key_of[i] = position_key(p);
                continue;
            }
            const float f = id ? id->values[i] : NAN;
            if (!(f >= 0) || f != std::floor(f) || f >= float(original.vertices.size())) {
                placed[i] = false;
                continue;
            }
            const u32 v = u32(f);
            key_of[i] = v;
            const RoadMesh::Vertex& ov = original.vertices[v];
            for (size_t k = 0; k < 3; ++k) placed[i] = placed[i] && std::fabs(p[k] - ov.pos[k]) <= kTolerance;
            if (placed[i] && light) {
                for (size_t k = 0; k < 2; ++k) {
                    const float l = light->values[i * 2 + k];
                    if (!std::isfinite(l)) continue;
                    const u16 value = u16(std::clamp(std::lround(l), 0l, 65535l));
                    if (value != ov.light[k]) out.vertices[v].light[k] = value; // (a copy that changed wins)
                }
            }
        }
        for (const GlbPlainPrimitive& p : m.primitives) {
            const std::pair<u16, u16> s = p.material >= 0 ? surface[size_t(p.material)] : std::pair<u16, u16>{0, 0};
            if (p.material < 0) throw FormatError("road layer: a mesh \"" + m.name + "\" has triangles without a material");
            for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
                const u32 a = p.indices[i], b = p.indices[i + 1], c = p.indices[i + 2];
                if (!placed[a] || !placed[b] || !placed[c]) {
                    ++moved;
                    continue;
                }
                const CornerKey k = corner_key(key_of[a], key_of[b], key_of[c]);
                if (!originals.count(k)) {
                    ++added;
                    continue;
                }
                found[k].push_back(s);
            }
        }
    }

    // Each of the road's triangles takes a surface of the file's triangles on its corners: first those that kept
    // theirs, then the rest in order. Corners the file has fewer triangles on than the road (a 3D program drops a
    // triangle with a repeated corner and merges triangles on the same corners) keep theirs, or take the surface
    // the file changed one of them to.
    size_t removed = 0;
    for (const auto& [k, tris] : originals) {
        auto it = found.find(k);
        std::vector<std::pair<u16, u16>> got = it == found.end() ? std::vector<std::pair<u16, u16>>{} : it->second;
        if (got.size() > tris.size()) {
            added += got.size() - tris.size();
            continue;
        }
        const bool degenerate = k[0] == k[1] || k[1] == k[2];
        if (got.empty()) {
            if (!degenerate) removed += tris.size();
            continue;
        }
        std::vector<bool> done(tris.size(), false);
        std::vector<bool> used(got.size(), false);
        for (size_t g = 0; g < got.size(); ++g)
            for (size_t t = 0; t < tris.size(); ++t) {
                const RoadMesh::Triangle& o = original.triangles[tris[t]];
                if (!done[t] && got[g] == std::pair<u16, u16>{o.material, o.flags}) {
                    done[t] = used[g] = true;
                    break;
                }
            }
        std::optional<std::pair<u16, u16>> changed;
        for (size_t g = 0, t = 0; g < got.size(); ++g) {
            if (used[g]) continue;
            while (done[t]) ++t;
            out.triangles[tris[t]].material = got[g].first, out.triangles[tris[t]].flags = got[g].second;
            done[t] = true;
            if (!changed) changed = got[g];
        }
        if (changed)
            for (size_t t = 0; t < tris.size(); ++t)
                if (!done[t]) out.triangles[tris[t]].material = changed->first, out.triangles[tris[t]].flags = changed->second;
    }
    if (added || moved || removed)
        throw FormatError("road layer: its triangles are not the course's road (" + std::to_string(added) + " new, " +
                          std::to_string(moved) + " moved, " + std::to_string(removed) +
                          " missing): reshaping the road is not supported yet, only its surfaces and light values change");
    return out;
}

RoadMesh gtrw_road_mesh(ByteSpan d) {
    if (!has_magic(d, "GTRW") || d.size() < 0x60) throw FormatError("GTRW: bad header");
    RoadMesh out;
    const u32 nseg = rd32(d, 0x30), seg_off = rd32(d, 0x34);
    if (u64(seg_off) + u64(nseg) * 0x40 > d.size()) throw FormatError("GTRW: segment table out of range");
    for (u32 s = 0; s < nseg; ++s) {
        const size_t r = seg_off + size_t(s) * 0x40;
        const u32 nv = rd16(d, r), nt = rd16(d, r + 2), voff = rd32(d, r + 4), toff = rd32(d, r + 8);
        if (u64(voff) + u64(nv) * 16 > d.size() || u64(toff) + u64(nt) * 16 > d.size())
            throw FormatError("GTRW: segment out of range");
        const u32 base = u32(out.vertices.size());
        for (u32 k = 0; k < nv; ++k) {
            const size_t v = voff + size_t(k) * 16;
            out.vertices.push_back({{rdf(d, v), rdf(d, v + 4), rdf(d, v + 8)}, {rd16(d, v + 12), rd16(d, v + 14)}});
        }
        for (u32 k = 0; k < nt; ++k) {
            const size_t t = toff + size_t(k) * 16;
            RoadMesh::Triangle tri;
            for (size_t c = 0; c < 3; ++c) {
                const u32 i = rd16(d, t + 2 * c);
                if (i >= nv) throw FormatError("GTRW: triangle index out of range");
                tri.v[c] = base + i;
            }
            tri.material = rd16(d, t + 8), tri.flags = rd16(d, t + 12), tri.segment = s;
            out.triangles.push_back(tri);
        }
    }
    return out;
}

Bytes gtrw_with_road_mesh(ByteSpan d, const RoadMesh& road) {
    const RoadMesh own = gtrw_road_mesh(d);
    if (own.vertices.size() != road.vertices.size() || own.triangles.size() != road.triangles.size())
        throw FormatError("GTRW: the road's vertex or triangle count differs");
    Bytes out(d.begin(), d.end());
    const u32 nseg = rd32(d, 0x30), seg_off = rd32(d, 0x34);
    size_t vi = 0, ti = 0;
    for (u32 s = 0; s < nseg; ++s) {
        const size_t r = seg_off + size_t(s) * 0x40;
        const u32 nv = rd16(d, r), nt = rd16(d, r + 2), voff = rd32(d, r + 4), toff = rd32(d, r + 8);
        for (u32 k = 0; k < nv; ++k, ++vi) {
            wr16(out, voff + size_t(k) * 16 + 12, road.vertices[vi].light[0]);
            wr16(out, voff + size_t(k) * 16 + 14, road.vertices[vi].light[1]);
        }
        for (u32 k = 0; k < nt; ++k, ++ti) {
            wr16(out, toff + size_t(k) * 16 + 8, road.triangles[ti].material);
            wr16(out, toff + size_t(k) * 16 + 12, road.triangles[ti].flags);
        }
    }
    return out;
}

Bytes gtrw_from_glb(ByteSpan glb, ByteSpan gtrw) {
    const RoadMesh own = gtrw_road_mesh(gtrw);
    return gtrw_with_road_mesh(gtrw, road_mesh_from_glb(glb, own, gt3_road_surfaces()));
}

} // namespace gt3r::course
