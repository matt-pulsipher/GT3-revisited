#include "formats/model/mesh_simplify.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <vector>

namespace gt3r::scene {

namespace {

struct Vec3 {
    double x = 0, y = 0, z = 0;
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(double s) const { return {x * s, y * s, z * s}; }
};

inline double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double len2(const Vec3& a) { return dot(a, a); }

// Symmetric 4x4 error quadric stored as 10 doubles plus accumulated weight `w`; `eval(p)`
// divides by `w`, giving the mean-squared geometric distance in unit-extent space.
struct Quadric {
    double a00 = 0, a01 = 0, a02 = 0, a03 = 0;
    double a11 = 0, a12 = 0, a13 = 0;
    double a22 = 0, a23 = 0;
    double a33 = 0;
    double w = 0;

    void add_plane(double a, double b, double c, double d, double weight) {
        a00 += weight * a * a;
        a01 += weight * a * b;
        a02 += weight * a * c;
        a03 += weight * a * d;
        a11 += weight * b * b;
        a12 += weight * b * c;
        a13 += weight * b * d;
        a22 += weight * c * c;
        a23 += weight * c * d;
        a33 += weight * d * d;
        w += weight;
    }

    Quadric& operator+=(const Quadric& q) {
        a00 += q.a00;
        a01 += q.a01;
        a02 += q.a02;
        a03 += q.a03;
        a11 += q.a11;
        a12 += q.a12;
        a13 += q.a13;
        a22 += q.a22;
        a23 += q.a23;
        a33 += q.a33;
        w += q.w;
        return *this;
    }

    double eval(const Vec3& p) const {
        if (w <= 1e-18) return 0.0;
        const double x = p.x, y = p.y, z = p.z;
        const double e = a00 * x * x + 2.0 * a01 * x * y + 2.0 * a02 * x * z + 2.0 * a03 * x +
                         a11 * y * y + 2.0 * a12 * y * z + 2.0 * a13 * y +
                         a22 * z * z + 2.0 * a23 * z + a33;
        return e > 0.0 ? (e / w) : 0.0;
    }
};

struct PosKey {
    s64 x, y, z;
    bool operator==(const PosKey& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct PosHash {
    size_t operator()(const PosKey& k) const {
        u64 h = u64(k.x) * 73856093uLL ^ u64(k.y) * 19349663uLL ^ u64(k.z) * 83492791uLL;
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccduLL;
        h ^= h >> 33;
        return size_t(h);
    }
};

inline u64 edge_key(u32 a, u32 b) {
    if (a > b) std::swap(a, b);
    return (u64(a) << 32) | u64(b);
}

enum VertKind : u8 {
    kInterior = 0,
    kSeam = 1,
    kLocked = 2,
};

struct Tri {
    u32 v[3];
    u32 prim;
};

struct EdgeRec {
    u64 key;
    u32 v0, v1;
    u32 prim;
    u32 tri;
};

struct Candidate {
    u32 pu, pv;
    u16 bucket;
};

// Maps a non-negative float cost monotonically onto a 10-bit logarithmic bucket [0..1023]
// using its IEEE-754 exponent + top mantissa bits for O(N) counting sort.
inline u16 cost_bucket(float cost) {
    if (!(cost > 0.0f)) return 0;
    const u32 bits = std::bit_cast<u32>(cost);
    // Non-negative finite floats have bits in [0x00000000 .. 0x7F7FFFFF]; shift down to 10 bits.
    const u32 b = bits >> 21;
    return u16(b > 1023u ? 1023u : b);
}

// `src` with each primitive's identical vertices made one: an exporter that writes three vertices a triangle leaves no
// shared edges to collapse. A vertex that several primitives index stays as it is.
Mesh weld_identical(const Mesh& src) {
    const u32 nv = u32(src.vertices.size());
    constexpr u32 kNone = ~u32(0);
    std::vector<u32> owner(nv, kNone), to(nv, kNone);
    std::vector<u8> several(nv, 0);
    for (u32 pi = 0; pi < u32(src.primitives.size()); ++pi) {
        const Primitive& p = src.primitives[pi];
        for (u32 i = p.first_index; i < p.first_index + p.index_count && i < src.indices.size(); ++i) {
            const u32 v = src.indices[i];
            if (v >= nv) continue;
            if (owner[v] == kNone) owner[v] = pi;
            else if (owner[v] != pi) several[v] = 1;
        }
    }
    static_assert(sizeof(Vertex) == 36); // (no padding: compared as bytes)
    std::vector<u32> order;
    order.reserve(nv);
    for (u32 v = 0; v < nv; ++v)
        if (owner[v] != kNone && !several[v]) order.push_back(v);
    const auto compare = [&](u32 a, u32 b) {
        if (owner[a] != owner[b]) return owner[a] < owner[b] ? -1 : 1;
        return std::memcmp(&src.vertices[a], &src.vertices[b], sizeof(Vertex));
    };
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        const int c = compare(a, b);
        return c != 0 ? c < 0 : a < b;
    });
    for (u32 v = 0; v < nv; ++v) to[v] = v;
    bool any = false;
    for (size_t i = 1; i < order.size(); ++i)
        if (compare(order[i - 1], order[i]) == 0) to[order[i]] = to[order[i - 1]], any = true;
    if (!any) return src;
    Mesh out = src;
    out.vertices.clear();
    std::vector<u32> at(nv, kNone);
    for (u32& i : out.indices) {
        if (i >= nv) continue;
        const u32 v = to[i];
        if (at[v] == kNone) at[v] = u32(out.vertices.size()), out.vertices.push_back(src.vertices[v]);
        i = at[v];
    }
    return out;
}

} // namespace

Mesh simplify_mesh(const Mesh& given, size_t target_triangles, std::vector<u32>* out_prim_map, const SimplifyOptions& opt) {
    const size_t total_tris = given.indices.size() / 3;
    if (given.vertices.empty() || given.primitives.empty() || total_tris <= target_triangles) {
        if (out_prim_map) {
            out_prim_map->resize(given.primitives.size());
            for (u32 i = 0; i < u32(given.primitives.size()); ++i) (*out_prim_map)[i] = i;
        }
        return given;
    }

    const Mesh src = weld_identical(given);
    const u32 nv = u32(src.vertices.size());

    // 1. Collect all non-degenerate triangles with their owning primitive index.
    std::vector<Tri> tris;
    tris.reserve(total_tris);
    std::vector<u32> vert_prim(nv, ~u32(0));
    std::vector<u8> vert_multi_prim(nv, 0);
    for (u32 pi = 0; pi < u32(src.primitives.size()); ++pi) {
        const Primitive& p = src.primitives[pi];
        const u32 end = std::min<u32>(p.first_index + p.index_count, u32(src.indices.size()));
        for (u32 i = p.first_index; i + 2 < end; i += 3) {
            const u32 a = src.indices[i], b = src.indices[i + 1], c = src.indices[i + 2];
            if (a >= nv || b >= nv || c >= nv || a == b || b == c || c == a) continue;
            tris.push_back({{a, b, c}, pi});
            for (u32 v : {a, b, c}) {
                if (vert_prim[v] == ~u32(0)) vert_prim[v] = pi;
                else if (vert_prim[v] != pi) vert_multi_prim[v] = 1;
            }
        }
    }
    if (tris.size() <= target_triangles) {
        if (out_prim_map) {
            out_prim_map->resize(src.primitives.size());
            for (u32 i = 0; i < u32(src.primitives.size()); ++i) (*out_prim_map)[i] = i;
        }
        return given;
    }

    // 2. Weld spatially coincident vertices (~0.01% of model extent) into canonical positions.
    Vec3 bmin{1e30, 1e30, 1e30}, bmax{-1e30, -1e30, -1e30};
    for (const Vertex& v : src.vertices) {
        bmin.x = std::min<double>(bmin.x, v.pos[0]);
        bmin.y = std::min<double>(bmin.y, v.pos[1]);
        bmin.z = std::min<double>(bmin.z, v.pos[2]);
        bmax.x = std::max<double>(bmax.x, v.pos[0]);
        bmax.y = std::max<double>(bmax.y, v.pos[1]);
        bmax.z = std::max<double>(bmax.z, v.pos[2]);
    }
    const double extent = std::max(1e-6, std::sqrt(len2(bmax - bmin)));
    const double inv_extent = 1.0 / extent;
    const double quant = 1e5;

    // Normalize all working positions into [0, 1]^3 so quadrics, seam walls, and error
    // thresholds are 100% scale-invariant across meters, centimeters, or arbitrary .glb scales.
    std::unordered_map<PosKey, u32, PosHash> pos_map;
    pos_map.reserve(nv);
    std::vector<u32> pos_id(nv, 0);
    std::vector<Vec3> pos;
    pos.reserve(nv);
    for (u32 v = 0; v < nv; ++v) {
        const Vertex& vx = src.vertices[v];
        const Vec3 np_v{(double(vx.pos[0]) - bmin.x) * inv_extent,
                        (double(vx.pos[1]) - bmin.y) * inv_extent,
                        (double(vx.pos[2]) - bmin.z) * inv_extent};
        const PosKey k{s64(std::llround(np_v.x * quant)),
                       s64(std::llround(np_v.y * quant)),
                       s64(std::llround(np_v.z * quant))};
        auto [it, ins] = pos_map.emplace(k, u32(pos.size()));
        if (ins) pos.push_back(np_v);
        pos_id[v] = it->second;
    }
    const u32 np = u32(pos.size());
    pos_map.clear();

    // 2b. Optional micro-part culling: drop tiny disconnected components (bolts, interior buttons,
    // screws, badges) whose normalized bounding-box diagonal is below `opt.min_part_fraction`.
    if (opt.min_part_fraction > 0.0f && tris.size() > target_triangles) {
        std::vector<u32> dsu(np);
        for (u32 p = 0; p < np; ++p) dsu[p] = p;
        auto find_root = [&](u32 x) {
            while (dsu[x] != x) x = dsu[x] = dsu[dsu[x]];
            return x;
        };
        auto unite = [&](u32 a, u32 b) {
            a = find_root(a), b = find_root(b);
            if (a != b) dsu[a] = b;
        };
        for (const Tri& t : tris) {
            const u32 p0 = pos_id[t.v[0]], p1 = pos_id[t.v[1]], p2 = pos_id[t.v[2]];
            unite(p0, p1);
            unite(p1, p2);
        }
        std::vector<Vec3> cmin(np, {1e30, 1e30, 1e30}), cmax(np, {-1e30, -1e30, -1e30});
        for (u32 p = 0; p < np; ++p) {
            const u32 r = find_root(p);
            cmin[r].x = std::min(cmin[r].x, pos[p].x), cmax[r].x = std::max(cmax[r].x, pos[p].x);
            cmin[r].y = std::min(cmin[r].y, pos[p].y), cmax[r].y = std::max(cmax[r].y, pos[p].y);
            cmin[r].z = std::min(cmin[r].z, pos[p].z), cmax[r].z = std::max(cmax[r].z, pos[p].z);
        }
        const double min_diag2 = double(opt.min_part_fraction) * double(opt.min_part_fraction);
        std::vector<Tri> kept;
        kept.reserve(tris.size());
        for (const Tri& t : tris) {
            const u32 r = find_root(pos_id[t.v[0]]);
            if (len2(cmax[r] - cmin[r]) >= min_diag2) kept.push_back(t);
        }
        if (!kept.empty()) tris.swap(kept);
    }

    // Average unit vertex normal per canonical position (for shading-preserving collapse cost).
    std::vector<Vec3> pnorm(np, {0, 0, 0});
    for (u32 v = 0; v < nv; ++v) {
        const float* n = src.vertices[v].normal;
        const u32 p = pos_id[v];
        pnorm[p].x += double(n[0]);
        pnorm[p].y += double(n[1]);
        pnorm[p].z += double(n[2]);
    }
    for (u32 p = 0; p < np; ++p) {
        const double l = std::sqrt(len2(pnorm[p]));
        if (l > 1e-6) pnorm[p] = pnorm[p] * (1.0 / l);
    }

    // Map each canonical position -> its original vertex indices (for UV/material-safe seam remap).
    std::vector<u32> pv_cnt(np, 0);
    for (u32 v = 0; v < nv; ++v) ++pv_cnt[pos_id[v]];
    std::vector<u32> pv_off(np + 1, 0);
    for (u32 p = 0; p < np; ++p) pv_off[p + 1] = pv_off[p] + pv_cnt[p];
    std::vector<u32> pv_list(nv);
    std::vector<u32> pv_cur(pv_off.begin(), pv_off.end() - 1);
    for (u32 v = 0; v < nv; ++v) pv_list[pv_cur[pos_id[v]]++] = v;

    // 3. Build face quadrics + detect open borders, UV/normal seams, and material boundaries.
    std::vector<Quadric> quad(np);
    std::vector<Vec3> tri_norm(tris.size());
    std::vector<EdgeRec> edges;
    edges.reserve(tris.size() * 3);

    for (u32 ti = 0; ti < u32(tris.size()); ++ti) {
        const Tri& t = tris[ti];
        const u32 p0 = pos_id[t.v[0]], p1 = pos_id[t.v[1]], p2 = pos_id[t.v[2]];
        if (p0 == p1 || p1 == p2 || p2 == p0) continue;
        const Vec3 n = cross(pos[p1] - pos[p0], pos[p2] - pos[p0]);
        const double area2 = std::sqrt(len2(n));
        if (area2 > 1e-12) {
            const Vec3 u = n * (1.0 / area2);
            tri_norm[ti] = u;
            const double d = -dot(u, pos[p0]);
            quad[p0].add_plane(u.x, u.y, u.z, d, area2);
            quad[p1].add_plane(u.x, u.y, u.z, d, area2);
            quad[p2].add_plane(u.x, u.y, u.z, d, area2);
        }
        edges.push_back({edge_key(p0, p1), t.v[0], t.v[1], t.prim, ti});
        edges.push_back({edge_key(p1, p2), t.v[1], t.v[2], t.prim, ti});
        edges.push_back({edge_key(p2, p0), t.v[2], t.v[0], t.prim, ti});
    }

    std::sort(edges.begin(), edges.end(), [](const EdgeRec& a, const EdgeRec& b) { return a.key < b.key; });

    // Identify seam/border edges and add perpendicular penalty planes to keep silhouettes & panel lines sharp.
    // Open borders (cnt == 1, e.g. wheel-arch cutouts and panel boundaries) get a much stronger wall weight
    // than internal UV seams so curved openings stay circular even at coarse LOD 2.
    std::vector<u64> seam_edges;
    std::vector<u32> seam_deg(np, 0);
    constexpr double kSeamWeight = 16.0;
    constexpr double kBorderWeight = 512.0;
    for (size_t i = 0; i < edges.size();) {
        size_t j = i + 1;
        while (j < edges.size() && edges[j].key == edges[i].key) ++j;
        const size_t cnt = j - i;
        const bool is_open_border = (cnt == 1);
        bool is_seam = (cnt != 2);
        if (!is_seam) {
            const EdgeRec& e0 = edges[i];
            const EdgeRec& e1 = edges[i + 1];
            const bool same_verts = (e0.v0 == e1.v0 && e0.v1 == e1.v1) || (e0.v0 == e1.v1 && e0.v1 == e1.v0);
            if (e0.prim != e1.prim || !same_verts) is_seam = true;
        }
        if (is_seam) {
            const u32 p0 = u32(edges[i].key >> 32);
            const u32 p1 = u32(edges[i].key & 0xFFFFFFFFu);
            seam_edges.push_back(edges[i].key);
            ++seam_deg[p0];
            ++seam_deg[p1];
            const Vec3 ev = pos[p1] - pos[p0];
            const double elen2 = len2(ev);
            const double w_edge = is_open_border ? kBorderWeight : kSeamWeight;
            if (elen2 > 1e-12) {
                for (size_t k = i; k < j; ++k) {
                    const Vec3& fn = tri_norm[edges[k].tri];
                    const Vec3 wall = cross(ev, fn);
                    const double wlen = std::sqrt(len2(wall));
                    if (wlen > 1e-12) {
                        const Vec3 wu = wall * (1.0 / wlen);
                        const double wd = -dot(wu, pos[p0]);
                        quad[p0].add_plane(wu.x, wu.y, wu.z, wd, w_edge * elen2);
                        quad[p1].add_plane(wu.x, wu.y, wu.z, wd, w_edge * elen2);
                    }
                }
            }
        }
        i = j;
    }
    edges.clear();
    edges.shrink_to_fit();

    // Classify vertices: Interior can collapse anywhere; Seam can collapse along seam edges;
    // Locked (corners where >=3 seam/border edges meet, or vertices shared across multiple primitives) stay fixed.
    std::vector<u8> kind(np, kInterior);
    for (u32 p = 0; p < np; ++p) {
        if (seam_deg[p] >= 3) kind[p] = kLocked;
        else if (seam_deg[p] > 0 || pv_cnt[p] > 1) kind[p] = kSeam;
    }
    for (u32 v = 0; v < nv; ++v)
        if (vert_multi_prim[v]) kind[pos_id[v]] = kLocked;

    // Helper: check if `pu` -> `pv` can safely remap every vertex corner at `pu` to a matching-primitive corner at `pv`,
    // matching both UV coordinates and vertex normals so split-normal hard creases never cross-contaminate shading.
    auto find_vert_match = [&](u32 va, u32 pv, float min_ndot) -> u32 {
        const u32 pr = vert_prim[va];
        const Vertex& src_v = src.vertices[va];
        const float na_len2 = src_v.normal[0] * src_v.normal[0] + src_v.normal[1] * src_v.normal[1] + src_v.normal[2] * src_v.normal[2];
        const bool na_valid = na_len2 > 1e-6f;
        const float inv_na = na_valid ? (1.0f / std::sqrt(na_len2)) : 0.0f;
        u32 best = ~u32(0);
        float best_score = std::numeric_limits<float>::max();
        for (u32 k = pv_off[pv]; k < pv_off[pv + 1]; ++k) {
            const u32 vb = pv_list[k];
            if (vert_prim[vb] != pr) continue;
            const Vertex& dst_v = src.vertices[vb];
            float n_pen = 0.0f;
            if (na_valid) {
                const float nb_len2 = dst_v.normal[0] * dst_v.normal[0] + dst_v.normal[1] * dst_v.normal[1] + dst_v.normal[2] * dst_v.normal[2];
                if (nb_len2 > 1e-6f) {
                    const float nd = (src_v.normal[0] * dst_v.normal[0] + src_v.normal[1] * dst_v.normal[1] +
                                      src_v.normal[2] * dst_v.normal[2]) *
                                     (inv_na / std::sqrt(nb_len2));
                    if (nd < min_ndot) continue;
                    n_pen = 4.0f * (1.0f - std::clamp(nd, -1.0f, 1.0f));
                }
            }
            const float du = dst_v.uv[0] - src_v.uv[0];
            const float dv = dst_v.uv[1] - src_v.uv[1];
            const float score = du * du + dv * dv + n_pen;
            if (score < best_score) best_score = score, best = vb;
        }
        return best;
    };

    auto is_seam_edge = [&](u32 a, u32 b) -> bool {
        return std::binary_search(seam_edges.begin(), seam_edges.end(), edge_key(a, b));
    };

    // 4. Multi-pass greedy batch QEM edge collapse with O(N) logarithmic counting sort.
    std::vector<u32> adj_off(np + 1), adj, adj_cnt(np);
    std::vector<Candidate> cands, sorted;
    std::vector<u8> state(np, 0); // bit 0 = collapsed (moved), bit 1 = collapse target
    std::vector<u32> pos_collapse(np);
    std::vector<u32> vert_collapse(nv);
    std::vector<Tri> next_tris;

    // All working positions are already normalized to unit extent (extent == 1.0).
    constexpr int kMaxPasses = 24;
    constexpr size_t kBuckets = 1024;
    u32 bucket_cnt[kBuckets];
    u32 bucket_off[kBuckets];

    for (int pass = 0; pass < kMaxPasses && tris.size() > target_triangles; ++pass) {
        const u32 nt = u32(tris.size());

        // Build per-position live triangle adjacency.
        std::fill(adj_cnt.begin(), adj_cnt.end(), 0);
        for (const Tri& t : tris) {
            ++adj_cnt[pos_id[t.v[0]]];
            ++adj_cnt[pos_id[t.v[1]]];
            ++adj_cnt[pos_id[t.v[2]]];
        }
        adj_off[0] = 0;
        for (u32 p = 0; p < np; ++p) adj_off[p + 1] = adj_off[p] + adj_cnt[p];
        adj.resize(adj_off[np]);
        std::copy(adj_off.begin(), adj_off.end() - 1, adj_cnt.begin());
        for (u32 ti = 0; ti < nt; ++ti) {
            const Tri& t = tris[ti];
            adj[adj_cnt[pos_id[t.v[0]]]++] = ti;
            adj[adj_cnt[pos_id[t.v[1]]]++] = ti;
            adj[adj_cnt[pos_id[t.v[2]]]++] = ti;
        }

        // Gather one best-direction candidate per triangle edge (cuts candidate count by 2x).
        cands.clear();
        cands.reserve(size_t(nt) * 3);
        std::fill(bucket_cnt, bucket_cnt + kBuckets, 0u);

        auto can_collapse = [&](u32 pu, u32 pv) -> bool {
            if (pu == pv || kind[pu] == kLocked) return false;
            if (kind[pu] == kSeam) return kind[pv] != kInterior && is_seam_edge(pu, pv);
            return true;
        };
        auto add_edge = [&](u32 a, u32 b) {
            const bool ab = can_collapse(a, b);
            const bool ba = can_collapse(b, a);
            if (!ab && !ba) return;
            const double norm_d2 = len2(pos[a] - pos[b]);
            const double ndot = std::clamp(dot(pnorm[a], pnorm[b]), -1.0, 1.0);
            Quadric q = quad[a];
            q += quad[b];
            // Shading-preservation penalty (in mean-squared unit-extent distance units):
            // collapsing across glossy curved bodywork where vertex normals diverge creates banding,
            // weighted strongly by edge length so tiny sub-centimeter details still decimate cleanly.
            const double ndiff = 1.0 - ndot;
            const double npen = 2.0e-5 * ndiff * ndiff + 8.0e-3 * ndiff * norm_d2;
            // Small linear tiebreaker plus a quartic long-edge penalty so coarse LOD 2
            // never collapses giant spanning chords across curved cavities (e.g. wheel wells).
            const double d2 = 1e-8 * norm_d2 + 1e-1 * norm_d2 * norm_d2 + npen;
            u32 pu = a, pv = b;
            double err = 0.0;
            if (ab && ba) {
                const double e_ab = q.eval(pos[b]) + d2;
                const double e_ba = q.eval(pos[a]) + d2;
                if (e_ba < e_ab) pu = b, pv = a, err = e_ba;
                else err = e_ab;
            } else if (ab) {
                err = q.eval(pos[b]) + d2;
            } else {
                pu = b, pv = a;
                err = q.eval(pos[a]) + d2;
            }
            if (opt.max_error > 0.0f && err > double(opt.max_error)) return;
            const u16 bk = cost_bucket(float(err));
            ++bucket_cnt[bk];
            cands.push_back({pu, pv, bk});
        };
        for (const Tri& t : tris) {
            const u32 p0 = pos_id[t.v[0]], p1 = pos_id[t.v[1]], p2 = pos_id[t.v[2]];
            add_edge(p0, p1);
            add_edge(p1, p2);
            add_edge(p2, p0);
        }
        if (cands.empty()) break;

        // O(N) counting sort into logarithmic cost buckets.
        u32 sum = 0;
        for (size_t b = 0; b < kBuckets; ++b) {
            bucket_off[b] = sum;
            sum += bucket_cnt[b];
        }
        sorted.resize(cands.size());
        for (const Candidate& c : cands) sorted[bucket_off[c.bucket]++] = c;

        std::fill(state.begin(), state.end(), 0);
        for (u32 p = 0; p < np; ++p) pos_collapse[p] = p;
        for (u32 v = 0; v < nv; ++v) vert_collapse[v] = v;

        const size_t max_drop = std::min(tris.size() - target_triangles, std::max<size_t>(1, tris.size() * 45 / 100));
        size_t dropped = 0;

        for (const Candidate& c : sorted) {
            if (dropped >= max_drop) break;
            // Neither endpoint may already have moved, and a collapse target cannot itself move this pass.
            if (state[c.pu] != 0 || (state[c.pv] & 1u) != 0) continue;

            // Check normal-flip guard on incident triangles of pu and ensure no incident triangle had another corner move.
            bool ok = true;
            u32 tri_drop = 0;
            const u32 beg = adj_off[c.pu], end = adj_off[c.pu + 1];
            for (u32 ai = beg; ai < end; ++ai) {
                const Tri& t = tris[adj[ai]];
                const u32 tp0 = pos_id[t.v[0]], tp1 = pos_id[t.v[1]], tp2 = pos_id[t.v[2]];
                if ((state[tp0] | state[tp1] | state[tp2]) & 1u) {
                    ok = false;
                    break;
                }
                if (tp0 == c.pv || tp1 == c.pv || tp2 == c.pv) {
                    ++tri_drop;
                    continue;
                }
                const Vec3& a = pos[tp0];
                const Vec3& b = pos[tp1];
                const Vec3& d = pos[tp2];
                const Vec3 n_old = cross(b - a, d - a);
                const Vec3 na = (tp0 == c.pu) ? pos[c.pv] : a;
                const Vec3 nb = (tp1 == c.pu) ? pos[c.pv] : b;
                const Vec3 nd = (tp2 == c.pu) ? pos[c.pv] : d;
                const Vec3 n_new = cross(nb - na, nd - na);
                const double old2 = len2(n_old), new2 = len2(n_new);
                if (old2 > 1e-16) {
                    if (new2 <= 1e-16 || dot(n_old, n_new) <= 0.35 * std::sqrt(old2 * new2)) {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok || tri_drop == 0) continue;

            // Verify vertex-level primitive & normal-compatible remap for all corners at pu.
            // Enforce full `opt.min_normal_dot` across visible body panels (> 1% of car length),
            // preserve hard creases (> 60 deg) at split-normal vertices, and let tiny smooth details collapse.
            const double edge_d2 = len2(pos[c.pu] - pos[c.pv]);
            const float min_ndot = (edge_d2 > 1.0e-4)
                                       ? opt.min_normal_dot
                                       : ((pv_cnt[c.pu] > 1 || pv_cnt[c.pv] > 1) ? std::min(opt.min_normal_dot, 0.5f)
                                                                                 : std::min(opt.min_normal_dot, 0.1f));
            for (u32 k = pv_off[c.pu]; k < pv_off[c.pu + 1]; ++k) {
                const u32 va = pv_list[k];
                if (vert_prim[va] == ~u32(0)) continue;
                if (find_vert_match(va, c.pv, min_ndot) == ~u32(0)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;

            // Accept collapse: mark pu as moved (bit 0) and pv as target (bit 1).
            // Also mark all vertices on pu's surviving incident triangles as targets (bit 1) so they cannot move
            // and invalidate our normal-flip check during this pass, while still allowing other vertices to collapse onto them.
            state[c.pu] |= 1u;
            state[c.pv] |= 2u;
            for (u32 ai = beg; ai < end; ++ai) {
                const Tri& t = tris[adj[ai]];
                state[pos_id[t.v[0]]] |= 2u;
                state[pos_id[t.v[1]]] |= 2u;
                state[pos_id[t.v[2]]] |= 2u;
            }
            pos_collapse[c.pu] = c.pv;
            for (u32 k = pv_off[c.pu]; k < pv_off[c.pu + 1]; ++k) {
                const u32 va = pv_list[k];
                if (vert_prim[va] != ~u32(0)) vert_collapse[va] = find_vert_match(va, c.pv, min_ndot);
            }
            quad[c.pv] += quad[c.pu];
            dropped += tri_drop;
        }

        if (dropped == 0) break;

        // Remap surviving triangles and drop collapsed degenerates.
        next_tris.clear();
        next_tris.reserve(tris.size() - dropped);
        for (const Tri& t : tris) {
            const u32 v0 = vert_collapse[t.v[0]];
            const u32 v1 = vert_collapse[t.v[1]];
            const u32 v2 = vert_collapse[t.v[2]];
            const u32 p0 = pos_id[v0], p1 = pos_id[v1], p2 = pos_id[v2];
            if (p0 == p1 || p1 == p2 || p2 == p0) continue;
            next_tris.push_back({{v0, v1, v2}, t.prim});
        }
        tris.swap(next_tris);

        // Update seam edge table for collapsed endpoints.
        if (!seam_edges.empty()) {
            size_t w = 0;
            for (u64 k : seam_edges) {
                const u32 a = pos_collapse[u32(k >> 32)];
                const u32 b = pos_collapse[u32(k & 0xFFFFFFFFu)];
                if (a != b) seam_edges[w++] = edge_key(a, b);
            }
            seam_edges.resize(w);
            std::sort(seam_edges.begin(), seam_edges.end());
            seam_edges.erase(std::unique(seam_edges.begin(), seam_edges.end()), seam_edges.end());
        }
    }

    // 5. Rebuild output Mesh grouped by primitive with compacted vertices.
    const u32 num_prims = u32(src.primitives.size());
    std::vector<u32> prim_cnt(num_prims, 0);
    for (const Tri& t : tris) ++prim_cnt[t.prim];

    std::vector<u32> prim_off(num_prims + 1, 0);
    for (u32 pi = 0; pi < num_prims; ++pi) prim_off[pi + 1] = prim_off[pi] + prim_cnt[pi] * 3;

    Mesh out;
    out.name = src.name;
    out.lod = src.lod;
    out.node = src.node;
    out.transform = src.transform;
    out.indices.resize(prim_off[num_prims]);
    std::vector<u32> prim_cur(prim_off.begin(), prim_off.end() - 1);
    for (const Tri& t : tris) {
        u32& cur = prim_cur[t.prim];
        out.indices[cur++] = t.v[0];
        out.indices[cur++] = t.v[1];
        out.indices[cur++] = t.v[2];
    }

    out.primitives.reserve(num_prims);
    if (out_prim_map) out_prim_map->clear();
    for (u32 pi = 0; pi < num_prims; ++pi) {
        if (prim_cnt[pi] == 0) continue;
        Primitive p = src.primitives[pi];
        p.first_index = prim_off[pi];
        p.index_count = prim_cnt[pi] * 3;
        out.primitives.push_back(p);
        if (out_prim_map) out_prim_map->push_back(pi);
    }

    // Compact vertex buffer in first-use order.
    std::vector<u32> remap(nv, ~u32(0));
    out.vertices.reserve(std::min<size_t>(nv, out.indices.size()));
    for (u32& idx : out.indices) {
        u32 r = remap[idx];
        if (r == ~u32(0)) {
            r = u32(out.vertices.size());
            remap[idx] = r;
            out.vertices.push_back(src.vertices[idx]);
        }
        idx = r;
    }

    return out;
}

} // namespace gt3r::scene
