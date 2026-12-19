#include "formats/course/layout_glb.h"

#include "formats/json.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <set>

namespace gt3r::course {

namespace {

// A mesh's vertices (a point each: two points at one place stay two), its lines as pairs, each point's file vertex.
struct Lines {
    std::vector<std::array<float, 3>> pos;
    std::vector<u32> first; // file vertex
    std::vector<std::array<u32, 2>> edges;
};
Lines mesh_lines(const GlbPlainMesh& m) {
    Lines out;
    const size_t n = m.positions.size() / 3;
    for (size_t i = 0; i < n; ++i) {
        out.pos.push_back({m.positions[3 * i], m.positions[3 * i + 1], m.positions[3 * i + 2]});
        out.first.push_back(u32(i));
    }
    std::set<std::array<u32, 2>> seen;
    for (const GlbPlainPrimitive& p : m.primitives) {
        if (!p.lines) continue;
        for (size_t k = 0; k + 1 < p.indices.size(); k += 2) {
            if (p.indices[k] >= n || p.indices[k + 1] >= n) continue;
            const u32 a = p.indices[k], b = p.indices[k + 1];
            if (a == b || !seen.insert({std::min(a, b), std::max(a, b)}).second) continue;
            out.edges.push_back({a, b});
        }
    }
    return out;
}

// The connected pieces of a line mesh, each a chain or a loop in walking order. Throws when a piece branches.
struct Piece {
    std::vector<u32> v;
    bool loop = false;
};
std::vector<Piece> pieces(const Lines& l, const std::string& what) {
    std::vector<std::vector<u32>> adj(l.pos.size());
    for (const auto& e : l.edges) adj[e[0]].push_back(e[1]), adj[e[1]].push_back(e[0]);
    for (size_t v = 0; v < adj.size(); ++v)
        if (adj[v].size() > 2) throw FormatError(what + ": a point joins more than two lines (each must be one chain or loop)");
    std::vector<bool> done(l.pos.size());
    std::vector<Piece> out;
    auto walk = [&](u32 start) {
        Piece p;
        u32 prev = u32(-1), cur = start;
        for (;;) {
            done[cur] = true;
            p.v.push_back(cur);
            u32 next = u32(-1);
            for (u32 n : adj[cur])
                if (n != prev && !done[n]) {
                    next = n;
                    break;
                }
            if (next == u32(-1)) {
                p.loop = p.v.size() > 2 && std::find(adj[cur].begin(), adj[cur].end(), start) != adj[cur].end();
                break;
            }
            prev = cur, cur = next;
        }
        out.push_back(std::move(p));
    };
    // (chains from their ends first, the lower file vertex first; then loops from their lowest file vertex)
    std::vector<u32> order(l.pos.size());
    for (u32 i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return l.first[a] < l.first[b]; });
    for (u32 v : order)
        if (!done[v] && adj[v].size() == 1) walk(v);
    for (u32 v : order)
        if (!done[v] && adj[v].size() == 2) walk(v);
    for (u32 v : order)
        if (!done[v]) walk(v); // (a lone point)
    return out;
}

void start_at(Piece& p, size_t at) { std::rotate(p.v.begin(), p.v.begin() + long(at), p.v.end()); }
void reverse(Piece& p) {
    if (p.loop) std::reverse(p.v.begin() + 1, p.v.end());
    else std::reverse(p.v.begin(), p.v.end());
}

} // namespace

long layout_name_number(const std::string& name, const std::string& word) {
    if (name.size() <= word.size() + 1 || name.compare(0, word.size() + 1, word + " ") != 0) return -1;
    const std::string rest = name.substr(word.size() + 1);
    char* end = nullptr;
    const long n = std::strtol(rest.c_str(), &end, 10);
    return end != rest.c_str() && (*end == 0 || *end == '.') ? n : -1;
}
bool layout_named(const std::string& name, const std::string& word) {
    return name == word || name.compare(0, word.size() + 1, word + " ") == 0 || name.compare(0, word.size() + 1, word + ".") == 0;
}

std::vector<const GlbPlainMesh*> layout_meshes_named(const GlbPlainLayer& l, const std::string& word) {
    std::vector<const GlbPlainMesh*> out;
    for (const GlbPlainMesh& m : l.meshes)
        if (layout_named(m.name, word)) out.push_back(&m);
    std::stable_sort(out.begin(), out.end(), [&](const GlbPlainMesh* a, const GlbPlainMesh* b) {
        const long na = layout_name_number(a->name, word), nb = layout_name_number(b->name, word);
        if ((na < 0) != (nb < 0)) return na >= 0;
        return na >= 0 ? na < nb : a->name < b->name;
    });
    return out;
}

void layout_require_lines(const GlbPlainLayer& layer, const GlbPlainLayer& exported) {
    auto lines = [](const GlbPlainLayer& l) {
        for (const GlbPlainMesh& m : l.meshes)
            for (const GlbPlainPrimitive& p : m.primitives)
                if (p.lines && !p.indices.empty()) return true;
        return false;
    };
    if (lines(exported) && !lines(layer))
        throw FormatError("layer \"" + layer.name + "\" has none of its lines (walls, checkpoint lines, AI lines): export it "
                          "with them (Blender: Data > Mesh > Loose Edges)");
}

const GlbPlainAttribute* layout_attribute(const GlbPlainMesh& m, const char* name) {
    for (const GlbPlainAttribute& a : m.attributes)
        if (a.name == name && a.components == 1) return &a;
    return nullptr;
}
float layout_value(const GlbPlainAttribute* a, u32 v) { return a && v < a->values.size() ? a->values[v] : NAN; }
long layout_index(const GlbPlainAttribute* a, u32 v) {
    const float f = layout_value(a, v);
    if (!std::isfinite(f) || f < 0 || f != std::floor(f)) return -1;
    return long(f);
}

std::vector<LayoutWall> layout_walls(const GlbPlainLayer& layer, bool fresh, const std::function<bool(float, float)>& road_at) {
    std::vector<LayoutWall> out;
    for (const GlbPlainMesh* m : layout_meshes_named(layer, "wall")) {
        const Lines lines = mesh_lines(*m);
        const GlbPlainAttribute* ia = fresh ? nullptr : layout_attribute(*m, "_GT3R_WALL_POINT");
        const GlbPlainAttribute* fa = layout_attribute(*m, "_GT3R_WALL_FLAGS");
        std::vector<Piece> ps = pieces(lines, "\"" + m->name + "\"");
        std::vector<std::pair<s64, Piece>> keyed;
        for (Piece& p : ps) {
            if (p.v.size() < 2) continue; // (a lone point is no wall)
            // Start and direction: by the points' numbers when they have them, else the road on the left.
            long lo = -1;
            size_t at = 0;
            for (size_t i = 0; i < p.v.size(); ++i) {
                const long k = layout_index(ia, lines.first[p.v[i]]);
                if (k >= 0 && (lo < 0 || k < lo)) lo = k, at = i;
            }
            bool decided = false;
            if (lo >= 0) {
                if (p.loop) {
                    start_at(p, at);
                    const long nxt = layout_index(ia, lines.first[p.v[1]]), prv = layout_index(ia, lines.first[p.v.back()]);
                    if (nxt >= 0 || prv >= 0) {
                        if (nxt < 0 || (prv >= 0 && prv < nxt)) reverse(p);
                        decided = true;
                    }
                } else if (at == p.v.size() - 1) {
                    reverse(p), decided = true;
                } else if (at == 0) {
                    decided = true;
                }
            }
            if (!decided) {
                int vote = 0;
                for (size_t i = 0; i < p.v.size(); ++i) {
                    if (!p.loop && i + 1 == p.v.size()) break;
                    const auto& a = lines.pos[p.v[i]];
                    const auto& b = lines.pos[p.v[(i + 1) % p.v.size()]];
                    const float dx = b[0] - a[0], dz = b[2] - a[2], len = std::hypot(dx, dz);
                    if (len < 1e-4f) continue;
                    const float mx = (a[0] + b[0]) / 2, mz = (a[2] + b[2]) / 2, lx = dz / len, lz = -dx / len;
                    vote += int(road_at(mx + lx, mz + lz)) - int(road_at(mx - lx, mz - lz));
                }
                // (a wall with road on both sides, an island, keeps the file's order unless the road is clearly on its right)
                if (vote < 0 && -vote * 4 > int(p.v.size())) reverse(p);
            }
            keyed.push_back({lo < 0 ? s64(1) << 40 : s64(lo), std::move(p)});
        }
        std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (auto& [key, p] : keyed) {
            LayoutWall w;
            for (u32 v : p.v) {
                const u32 fv = lines.first[v];
                const float f = layout_value(fa, fv);
                w.flags.push_back(std::isfinite(f) && f >= 0 && f <= 65535 ? u16(f) : 0);
                w.pos.push_back(lines.pos[v]);
                w.number.push_back(layout_index(ia, fv));
            }
            out.push_back(std::move(w));
        }
    }
    return out;
}

std::vector<LayoutPlace> layout_places(const GlbPlainLayer& layer, const std::string& word) {
    std::vector<LayoutPlace> out;
    for (const GlbPlainEmpty& e : layer.empties)
        if (layout_named(e.name, word)) out.push_back({layout_name_number(e.name, word), e.position, e.yaw, e.extras});
    std::stable_sort(out.begin(), out.end(), [](const LayoutPlace& a, const LayoutPlace& b) {
        if ((a.number < 0) != (b.number < 0)) return a.number >= 0;
        return a.number < b.number;
    });
    return out;
}

void layout_place_exact(LayoutPlace& p, bool fresh) {
    if (fresh || p.extras.empty()) return;
    const json::Value x = json::Value::parse(p.extras);
    const std::array<float, 3> was{float(x["x"].number(NAN)), float(x["y"].number(NAN)), float(x["z"].number(NAN))};
    const float yaw = float(x["yaw"].number(NAN));
    if (std::fabs(was[0] - p.pos[0]) < 1e-3f && std::fabs(was[1] - p.pos[1]) < 1e-3f && std::fabs(was[2] - p.pos[2]) < 1e-3f) p.pos = was;
    if (std::fabs(std::remainder(double(p.yaw) - yaw, 2 * std::numbers::pi)) < 1e-4) p.yaw = yaw;
}

std::vector<LayoutCheckpointLine> layout_checkpoint_lines(const GlbPlainLayer& layer, bool fresh) {
    std::vector<LayoutCheckpointLine> got;
    for (const GlbPlainMesh* m : layout_meshes_named(layer, "checkpoints")) {
        const GlbPlainAttribute* ia = fresh ? nullptr : layout_attribute(*m, "_GT3R_CHECKPOINT");
        const GlbPlainAttribute* ea = layout_attribute(*m, "_GT3R_END");
        const GlbPlainAttribute* da = layout_attribute(*m, "_GT3R_DISTANCE");
        const size_t nv = m->positions.size() / 3;
        for (const GlbPlainPrimitive& p : m->primitives) {
            if (!p.lines) continue;
            for (size_t k = 0; k + 1 < p.indices.size(); k += 2) {
                u32 u = p.indices[k], v = p.indices[k + 1];
                if (u >= nv || v >= nv || u == v) continue;
                LayoutCheckpointLine c;
                const float eu = layout_value(ea, u), ev = layout_value(ea, v);
                if (eu == 1 && ev == 0) std::swap(u, v);
                c.ends_known = (eu == 0 && ev == 1) || (eu == 1 && ev == 0);
                c.a = {m->positions[3 * u], m->positions[3 * u + 1], m->positions[3 * u + 2]};
                c.b = {m->positions[3 * v], m->positions[3 * v + 1], m->positions[3 * v + 2]};
                const long iu = layout_index(ia, u), iv = layout_index(ia, v);
                c.index = iu == iv ? iu : -1;
                const float du = layout_value(da, u), dv = layout_value(da, v);
                if (std::isfinite(du) && std::memcmp(&du, &dv, 4) == 0) c.distance = du;
                got.push_back(c);
            }
        }
    }
    return got;
}

std::vector<LayoutCheckpointLine> layout_checkpoint_order(const std::vector<LayoutCheckpointLine>& got, bool ring, std::array<float, 2> from,
                                                          std::array<float, 2> heading) {
    using Line = LayoutCheckpointLine;
    auto mid = [](const Line& c) { return std::array<float, 2>{(c.a[0] + c.b[0]) / 2, (c.a[2] + c.b[2]) / 2}; };
    std::vector<Line> order, loose;
    bool all_distances = !got.empty();
    for (const Line& c : got) all_distances = all_distances && c.index < 0 && std::isfinite(c.distance);
    if (all_distances) {
        // (none numbered, every one with its distance: in distance order)
        order = got;
        std::stable_sort(order.begin(), order.end(), [](const Line& a, const Line& b) { return a.distance < b.distance; });
    } else {
        for (const Line& c : got) (c.index >= 0 ? order : loose).push_back(c);
    }
    std::stable_sort(order.begin(), order.end(), [](const Line& a, const Line& b) { return a.index < b.index; });
    if (order.empty() && !loose.empty()) {
        // (the start line: the line nearest the pole place ahead of it)
        size_t at = 0;
        float best = INFINITY;
        for (size_t i = 0; i < loose.size(); ++i) {
            const auto m = mid(loose[i]);
            float d = std::hypot(m[0] - from[0], m[1] - from[1]);
            if ((m[0] - from[0]) * heading[0] + (m[1] - from[1]) * heading[1] <= 0) d += 1e6f;
            if (d < best) best = d, at = i;
        }
        order.push_back(loose[at]);
        loose.erase(loose.begin() + long(at));
        bool first_step = true;
        while (!loose.empty()) {
            const auto m = mid(order.back());
            size_t pick = 0;
            float bd = INFINITY;
            for (size_t i = 0; i < loose.size(); ++i) {
                const auto q = mid(loose[i]);
                float d = std::hypot(q[0] - m[0], q[1] - m[1]);
                // (the first step goes the way the pole place faces)
                if (first_step && (q[0] - m[0]) * heading[0] + (q[1] - m[1]) * heading[1] < 0) d += 1e6f;
                if (d < bd) bd = d, pick = i;
            }
            order.push_back(loose[pick]);
            loose.erase(loose.begin() + long(pick));
            first_step = false;
        }
    }
    for (const Line& c : loose) {
        const auto q = mid(c);
        size_t after = order.size() - 1;
        float bd = INFINITY;
        for (size_t k = 0; k < order.size(); ++k) {
            if (!ring && k + 1 == order.size()) break;
            const auto a = mid(order[k]), b = mid(order[(k + 1) % order.size()]);
            const float ex = b[0] - a[0], ez = b[1] - a[1], l2 = ex * ex + ez * ez;
            const float t = l2 > 0 ? std::clamp(((q[0] - a[0]) * ex + (q[1] - a[1]) * ez) / l2, 0.0f, 1.0f) : 0;
            const float d = std::hypot(a[0] + t * ex - q[0], a[1] + t * ez - q[1]);
            if (d < bd) bd = d, after = k;
        }
        order.insert(order.begin() + long(after + 1), c);
    }
    return order;
}

LayoutAiLine layout_ai_line(const GlbPlainMesh& m, bool fresh) {
    const Lines lines = mesh_lines(m);
    const GlbPlainAttribute* ia = fresh ? nullptr : layout_attribute(m, "_GT3R_AI_POINT");
    const GlbPlainAttribute* ra = layout_attribute(m, "_GT3R_AI_RADIUS");
    std::vector<Piece> ps = pieces(lines, "\"" + m.name + "\"");
    if (ps.size() != 1) throw FormatError("\"" + m.name + "\": an AI line must be one chain of points");
    Piece& p = ps[0];
    long lo = -1;
    size_t at = 0;
    for (size_t i = 0; i < p.v.size(); ++i) {
        const long k = layout_index(ia, lines.first[p.v[i]]);
        if (k >= 0 && (lo < 0 || k < lo)) lo = k, at = i;
    }
    if (lo >= 0) {
        if (p.loop) {
            start_at(p, at);
            const long nxt = p.v.size() > 1 ? layout_index(ia, lines.first[p.v[1]]) : -1;
            const long prv = layout_index(ia, lines.first[p.v.back()]);
            if (nxt < 0 ? prv >= 0 : (prv >= 0 && prv < nxt)) reverse(p);
        } else if (at + 1 == p.v.size() && p.v.size() > 1) {
            reverse(p);
        }
    }
    LayoutAiLine out;
    for (u32 v : p.v) {
        const u32 fv = lines.first[v];
        out.pos.push_back(lines.pos[v]);
        out.number.push_back(layout_index(ia, fv));
        out.radius.push_back(layout_value(ra, fv));
    }
    return out;
}

} // namespace gt3r::course
