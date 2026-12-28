#include "formats/course/road_glb.h"

#include "formats/course/course_file.h"
#include "formats/course/road_build.h"
#include "formats/json.h"
#include "formats/model/gltf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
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

namespace {

const GlbPlainAttribute* attribute_of(const GlbPlainMesh& m, const char* name, int components) {
    for (const GlbPlainAttribute& a : m.attributes)
        if (a.name == name && a.components == components) return &a;
    return nullptr;
}

RoadMesh reshaped_road(const GlbPlainLayer& file, const std::vector<std::pair<u16, u16>>& surface, const RoadMesh& original);

// The road the layer holds: `original` with the layer's surfaces and light values when its triangles are the road's own
// (reshaped false); else, with `reshape`, the road of the layer's shape (reshaped_road), without it a FormatError.
RoadMesh read_road_layer(const GlbDocument& glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer,
                         bool reshape, bool& reshaped, bool always = false) {
    reshaped = false;
    const std::vector<std::string> layers = glb.layers();
    if (std::find(layers.begin(), layers.end(), layer) == layers.end()) return original;
    const GlbPlainLayer file = glb.plain_layer(layer);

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
        const GlbPlainAttribute *id = attribute_of(m, "_GT3R_VERTEX", 1), *light = attribute_of(m, "_GT3R_LIGHT", 2);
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
    if ((added || moved || removed || always) && reshape) {
        reshaped = true;
        return reshaped_road(file, surface, original);
    }
    if (added || moved || removed)
        throw FormatError("road layer: its triangles are not the course's road (" + std::to_string(added) + " new, " +
                          std::to_string(moved) + " moved, " + std::to_string(removed) +
                          " missing): reshaping the road is not supported yet, only its surfaces and light values change");
    return out;
}

// "segment <n>" (case aside, a 3D program's ".001" suffix ignored): n; else none.
std::optional<u32> segment_of_mesh(const std::string& name) {
    std::string s = lower(name);
    if (const size_t dot = s.rfind('.'); dot != std::string::npos && dot + 1 < s.size() &&
                                         std::all_of(s.begin() + long(dot) + 1, s.end(), [](char c) { return std::isdigit(u8(c)); }))
        s.resize(dot);
    std::replace(s.begin(), s.end(), '_', ' ');
    std::istringstream in(s);
    std::string w;
    unsigned long n = 0;
    if (!(in >> w) || w != "segment" || !(in >> n) || n > 0xFFFE || (in >> w)) return std::nullopt;
    return u32(n);
}

// The original road's vertices by place seen from above (16 m cells): the nearest one to a point.
class NearestVertex {
public:
    explicit NearestVertex(const RoadMesh& road) : road_(road) {
        for (u32 v = 0; v < road.vertices.size(); ++v) cells_[cell(road.vertices[v].pos[0], road.vertices[v].pos[2])].push_back(v);
    }
    std::optional<u32> operator()(const std::array<float, 3>& p) const {
        if (cells_.empty()) return std::nullopt;
        const auto [cx, cz] = cell(p[0], p[2]);
        std::optional<u32> best;
        double best_d = 1e300;
        for (s64 r = 0; r < 1 << 16; ++r) {
            // (a ring's points lie at least (r - 1) cells away)
            if (best && double(r - 1) * kCell * double(r - 1) * kCell > best_d) break;
            for (s64 x = cx - r; x <= cx + r; ++x)
                for (s64 z = cz - r; z <= cz + r; ++z) {
                    if (std::max(std::llabs(x - cx), std::llabs(z - cz)) != r) continue;
                    auto it = cells_.find({x, z});
                    if (it == cells_.end()) continue;
                    for (u32 v : it->second) {
                        const auto& q = road_.vertices[v].pos;
                        const double d = (double(q[0]) - p[0]) * (double(q[0]) - p[0]) + (double(q[1]) - p[1]) * (double(q[1]) - p[1]) +
                                         (double(q[2]) - p[2]) * (double(q[2]) - p[2]);
                        if (d < best_d) best_d = d, best = v;
                    }
                }
            if (r > 64 && !best) { // far from every vertex: all of them
                for (u32 v = 0; v < road_.vertices.size(); ++v) {
                    const auto& q = road_.vertices[v].pos;
                    const double d = (double(q[0]) - p[0]) * (double(q[0]) - p[0]) + (double(q[1]) - p[1]) * (double(q[1]) - p[1]) +
                                     (double(q[2]) - p[2]) * (double(q[2]) - p[2]);
                    if (d < best_d) best_d = d, best = v;
                }
                break;
            }
        }
        return best;
    }

private:
    static constexpr double kCell = 16.0;
    static std::pair<s64, s64> cell(float x, float z) { return {s64(std::floor(x / kCell)), s64(std::floor(z / kCell))}; }
    const RoadMesh& road_;
    std::map<std::pair<s64, s64>, std::vector<u32>> cells_;
};

// The road of the layer's shape. The vertices: the road's own (by `_GT3R_VERTEX`, or by position in a mesh without it)
// where they are or moved (the first place the file puts a vertex is its new place; a copy elsewhere is a new vertex), then new
// ones (welded to the millimetre) with the file's light values, else the nearest original vertex's. The triangles: the
// road's own the file still holds, in their order (also those on corners it holds fewer triangles on: a 3D program
// merges repeated ones), then the file's new ones in file order (without those with a corner twice). Each in the
// segment its mesh is named for ("segment <n>"; numbers past the road's last make new segments, numbered on from it in
// the names' order), or else (a mesh of another name) the road's own triangle its original segment, a new one the
// segment of the original vertex nearest its centre.
RoadMesh reshaped_road(const GlbPlainLayer& file, const std::vector<std::pair<u16, u16>>& surface, const RoadMesh& original) {
    const NearestVertex nearest(original);
    u32 nseg = 0;
    std::vector<u32> segment_of(original.vertices.size(), 0);
    for (const RoadMesh::Triangle& t : original.triangles) {
        nseg = std::max(nseg, t.segment + 1);
        for (u32 v : t.v) segment_of[v] = t.segment;
    }
    std::set<u32> fresh_names;
    for (const GlbPlainMesh& m : file.meshes)
        if (auto n = segment_of_mesh(m.name); n && *n >= nseg) fresh_names.insert(*n);
    auto mesh_segment = [&](const GlbPlainMesh& m) -> std::optional<u32> {
        const auto n = segment_of_mesh(m.name);
        if (!n || *n < nseg) return n;
        return nseg + u32(std::distance(fresh_names.begin(), fresh_names.find(*n)));
    };
    // The road's vertices by position (for meshes without `_GT3R_VERTEX`), and each one's first copy in its segment
    // (triangles are told apart by those: a corner found by position may be another copy).
    std::map<u64, std::vector<u32>> originals_at;
    std::map<std::pair<u64, u32>, u32> first_copy;
    std::vector<u32> canon(original.vertices.size());
    for (u32 v = 0; v < original.vertices.size(); ++v) {
        const u64 k = position_key(original.vertices[v].pos);
        originals_at[k].push_back(v);
        canon[v] = first_copy.emplace(std::pair{k, segment_of[v]}, v).first->second;
    }

    RoadMesh out;
    out.vertices = original.vertices;
    std::vector<std::optional<std::array<float, 3>>> placed_at(original.vertices.size());
    std::map<u64, u32> fresh_at;
    constexpr float kTolerance = 0.005f; // metres
    auto near = [&](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return std::fabs(a[0] - b[0]) <= kTolerance && std::fabs(a[1] - b[1]) <= kTolerance && std::fabs(a[2] - b[2]) <= kTolerance;
    };

    // The road's vertex a file's vertex is: the one it names, else (no `_GT3R_VERTEX`) one at its place.
    auto own_vertex = [&](const GlbPlainAttribute* id, const std::optional<u32>& seg, size_t i, const std::array<float, 3>& p) {
        std::optional<u32> own;
        if (id) {
            const float f = id->values[i];
            if (f >= 0 && f == std::floor(f) && f < float(original.vertices.size())) own = u32(f);
        } else if (auto it = originals_at.find(position_key(p)); it != originals_at.end()) {
            own = it->second.front(); // (one of the mesh's segment when there are several)
            for (u32 v : it->second)
                if (seg && segment_of[v] == *seg) own = v;
        }
        return own;
    };
    // The vertices the file has where they were, whatever the order of its meshes: a copy of one elsewhere (a piece
    // of the road duplicated and moved) is a new vertex, and the road's own stays.
    std::vector<bool> in_place(original.vertices.size(), false);
    for (const GlbPlainMesh& m : file.meshes) {
        const GlbPlainAttribute* id = attribute_of(m, "_GT3R_VERTEX", 1);
        const std::optional<u32> seg = mesh_segment(m);
        for (size_t i = 0; i < m.positions.size() / 3; ++i) {
            const std::array<float, 3> p{m.positions[i * 3], m.positions[i * 3 + 1], m.positions[i * 3 + 2]};
            if (const std::optional<u32> own = own_vertex(id, seg, i, p); own && near(p, original.vertices[*own].pos)) in_place[*own] = true;
        }
    }

    std::map<CornerKey, std::vector<u32>> originals;
    for (u32 t = 0; t < original.triangles.size(); ++t) {
        const RoadMesh::Triangle& o = original.triangles[t];
        originals[corner_key(canon[o.v[0]], canon[o.v[1]], canon[o.v[2]])].push_back(t);
    }
    struct FileTriangle {
        std::array<u32, 3> v;
        std::pair<u16, u16> surface;
        std::optional<u32> segment;
        CornerKey key;
    };
    std::vector<FileTriangle> tris;
    for (const GlbPlainMesh& m : file.meshes) {
        const size_t n = m.positions.size() / 3;
        const GlbPlainAttribute *id = attribute_of(m, "_GT3R_VERTEX", 1), *light = attribute_of(m, "_GT3R_LIGHT", 2);
        const std::optional<u32> seg = mesh_segment(m);
        std::vector<u32> global(n);
        std::vector<u64> key(n);
        for (size_t i = 0; i < n; ++i) {
            const std::array<float, 3> p{m.positions[i * 3], m.positions[i * 3 + 1], m.positions[i * 3 + 2]};
            std::optional<std::array<u16, 2>> l;
            if (light) {
                const float a = light->values[i * 2], b = light->values[i * 2 + 1];
                if (std::isfinite(a) && std::isfinite(b))
                    l = std::array<u16, 2>{u16(std::clamp(std::lround(a), 0l, 65535l)), u16(std::clamp(std::lround(b), 0l, 65535l))};
            }
            const u64 at = position_key(p);
            const std::optional<u32> own = own_vertex(id, seg, i, p);
            if (own && (in_place[*own] ? near(p, original.vertices[*own].pos) : !placed_at[*own] || near(p, *placed_at[*own]))) {
                if (!in_place[*own] && !placed_at[*own]) placed_at[*own] = p, out.vertices[*own].pos = p;
                // (the light values a copy changed win)
                if (l)
                    for (size_t k = 0; k < 2; ++k)
                        if ((*l)[k] != original.vertices[*own].light[k]) out.vertices[*own].light[k] = (*l)[k];
                global[i] = *own;
                key[i] = canon[*own];
                continue;
            }
            auto [it, fresh] = fresh_at.emplace(at, u32(out.vertices.size()));
            if (fresh) {
                RoadMesh::Vertex v{p, {0xFFFF, 0xFFFF}};
                if (l) v.light = *l;
                else if (auto o = nearest(p)) v.light = original.vertices[*o].light;
                out.vertices.push_back(v);
            }
            global[i] = it->second;
            key[i] = u64(1) << 63 | it->second; // (no original triangle has it)
        }
        for (const GlbPlainPrimitive& p : m.primitives) {
            if (p.material < 0) throw FormatError("road layer: a mesh \"" + m.name + "\" has triangles without a material");
            for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
                const u32 a = p.indices[i], b = p.indices[i + 1], c = p.indices[i + 2];
                if (a >= n || b >= n || c >= n) throw FormatError("road layer: a triangle's corner is not a vertex of its mesh");
                tris.push_back({{global[a], global[b], global[c]}, surface[size_t(p.material)], seg, corner_key(key[a], key[b], key[c])});
            }
        }
    }

    // The road's own triangles the file holds (those of the same surface first), then the new ones.
    std::vector<std::optional<size_t>> taken(original.triangles.size()); // the file's triangle each original takes
    std::vector<bool> matched(tris.size(), false);
    std::map<CornerKey, std::vector<size_t>> file_at;
    for (size_t i = 0; i < tris.size(); ++i)
        if (originals.count(tris[i].key)) file_at[tris[i].key].push_back(i);
    for (const auto& [k, list] : file_at) {
        const std::vector<u32>& own = originals.at(k);
        for (int pass = 0; pass < 2; ++pass)
            for (size_t i : list) {
                if (matched[i]) continue;
                for (u32 t : own) {
                    const RoadMesh::Triangle& o = original.triangles[t];
                    if (taken[t] || (pass == 0 && tris[i].surface != std::pair<u16, u16>{o.material, o.flags})) continue;
                    taken[t] = i, matched[i] = true;
                    break;
                }
            }
    }
    for (u32 t = 0; t < original.triangles.size(); ++t) {
        RoadMesh::Triangle tri = original.triangles[t];
        const std::array<u32, 3>& c = tri.v;
        if (taken[t]) {
            const FileTriangle& f = tris[*taken[t]];
            tri.v = f.v;
            std::tie(tri.material, tri.flags) = f.surface;
            if (f.segment) tri.segment = *f.segment;
        } else {
            // Not in the file: kept when the file holds a triangle on its corners, or it has a corner twice.
            const CornerKey k = corner_key(canon[c[0]], canon[c[1]], canon[c[2]]);
            auto it = file_at.find(k);
            if (it == file_at.end() && !(k[0] == k[1] || k[1] == k[2])) continue;
            if (it != file_at.end()) {
                const FileTriangle& f = tris[it->second.front()];
                std::tie(tri.material, tri.flags) = f.surface;
                if (f.segment) tri.segment = *f.segment;
            }
        }
        out.triangles.push_back(tri);
    }
    for (size_t i = 0; i < tris.size(); ++i) {
        const FileTriangle& f = tris[i];
        if (matched[i] || f.v[0] == f.v[1] || f.v[1] == f.v[2] || f.v[0] == f.v[2]) continue;
        RoadMesh::Triangle tri;
        tri.v = f.v;
        std::tie(tri.material, tri.flags) = f.surface;
        if (f.segment) tri.segment = *f.segment;
        else {
            std::array<float, 3> centre{};
            for (u32 v : f.v)
                for (size_t k = 0; k < 3; ++k) centre[k] += out.vertices[v].pos[k] / 3.0f;
            const auto o = nearest(centre);
            tri.segment = o ? segment_of[*o] : 0;
        }
        out.triangles.push_back(tri);
    }
    return out;
}

} // namespace

RoadMesh road_mesh_from_glb(ByteSpan glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer) {
    bool reshaped = false;
    return read_road_layer(GlbDocument(glb), original, names, layer, false, reshaped);
}

RoadFromGlb road_from_glb(ByteSpan glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer,
                          bool always_reshaped) {
    return road_from_glb(GlbDocument(glb), original, names, layer, always_reshaped);
}

RoadFromGlb road_from_glb(const GlbDocument& glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer,
                          bool always_reshaped) {
    RoadFromGlb out;
    out.road = read_road_layer(glb, original, names, layer, true, out.reshaped, always_reshaped);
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

Bytes gtrw_from_glb(ByteSpan glb, ByteSpan gtrw) { return gtrw_from_glb(GlbDocument(glb), gtrw); }

Bytes gtrw_from_glb(const GlbDocument& glb, ByteSpan gtrw) {
    const RoadFromGlb road = road_from_glb(glb, gtrw_road_mesh(gtrw), gt3_road_surfaces());
    return road.reshaped ? gtrw_build(gtrw, road.road) : gtrw_with_road_mesh(gtrw, road.road);
}

} // namespace gt3r::course
