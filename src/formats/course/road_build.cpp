#include "formats/course/road_build.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>

namespace gt3r::course {

namespace {

float rdf(ByteSpan d, size_t o) {
    u32 v = rd32(d, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
void put16(Bytes& d, size_t o, u16 v) { d[o] = u8(v), d[o + 1] = u8(v >> 8); }
void put32(Bytes& d, size_t o, u32 v) {
    for (int k = 0; k < 4; ++k) d[o + size_t(k)] = u8(v >> (8 * k));
}
void putf(Bytes& d, size_t o, float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    put32(d, o, v);
}
void append(Bytes& out, ByteSpan d, size_t off, size_t n) {
    if (off > d.size() || n > d.size() - off) throw FormatError("GTRW: a table is out of range");
    out.insert(out.end(), d.begin() + long(off), d.begin() + long(off + n));
}
void pad(Bytes& out, size_t to) { out.resize((out.size() + to - 1) / to * to, 0); }

using Pos = std::array<float, 3>;

// A position to the millimetre.
std::array<s64, 3> mm(const Pos& p) {
    return {s64(std::llround(double(p[0]) * 1000.0)), s64(std::llround(double(p[1]) * 1000.0)),
            s64(std::llround(double(p[2]) * 1000.0))};
}

// A lookup grid's breakpoints and its byte length (cells_off word, counts, breakpoints, cell table and the cells'
// group lists, each ended by 4 zero bytes).
struct GridHead {
    u32 off = 0, cells_off = 0, end = 0;
    std::vector<float> xs, zs;
};
GridHead grid_head(ByteSpan d, u32 off) {
    GridHead g;
    g.off = off;
    if (!off || u64(off) + 8 > d.size()) throw FormatError("GTRW: a lookup grid is out of range");
    g.cells_off = rd32(d, off);
    const int nx = s16(rd16(d, off + 4)), nz = s16(rd16(d, off + 6));
    if (nx < 2 || nz < 2 || u64(off) + 8 + 4 * u64(nx + nz) > d.size()) throw FormatError("GTRW: a lookup grid is malformed");
    for (int i = 0; i < nx; ++i) g.xs.push_back(rdf(d, off + 8 + 4 * size_t(i)));
    for (int i = 0; i < nz; ++i) g.zs.push_back(rdf(d, off + 8 + 4 * size_t(nx + i)));
    const u64 cells = u64(nx - 1) * u64(nz - 1);
    if (g.cells_off != off + 8 + 4 * u32(nx + nz) || u64(g.cells_off) + 4 * cells > d.size())
        throw FormatError("GTRW: a lookup grid is laid out otherwise");
    u64 end = g.cells_off + 4 * cells;
    for (u64 c = 0; c < cells; ++c) {
        u64 p = rd32(d, g.cells_off + 4 * c);
        for (;;) {
            if (p + 4 > d.size()) throw FormatError("GTRW: a lookup grid's cell is out of range");
            const u32 n = rd16(d, p);
            if (!n) break;
            p += 4 + 2 * u64(n);
        }
        end = std::max(end, p + 4);
    }
    g.end = u32(end);
    return g;
}

// The breakpoint cell range [lo, hi] a span [a, b] overlaps along sorted breakpoints (clamped into the cells).
std::pair<int, int> cell_span(const std::vector<float>& bp, float a, float b) {
    const int last = int(bp.size()) - 2;
    auto cell = [&](float v) {
        const int i = int(std::upper_bound(bp.begin(), bp.end(), v) - bp.begin()) - 1;
        return std::clamp(i, 0, last);
    };
    return {cell(a), cell(b)};
}

// Breakpoints widened in 8 m steps to reach [lo, hi].
std::vector<float> widened(std::vector<float> bp, float lo, float hi, bool& changed) {
    while (lo < bp.front()) bp.insert(bp.begin(), bp.front() - 8.0f), changed = true;
    while (hi > bp.back()) bp.push_back(bp.back() + 8.0f), changed = true;
    return bp;
}

// Separated (seen from above) along one of the polygons' edge normals.
bool overlap_2d(const std::vector<std::array<float, 2>>& a, const std::vector<std::array<float, 2>>& b) {
    for (const auto* p : {&a, &b}) {
        const size_t n = p->size();
        for (size_t i = 0; i < n; ++i) {
            const auto &u = (*p)[i], &v = (*p)[(i + 1) % n];
            const double nx = double(v[1]) - u[1], nz = double(u[0]) - v[0];
            if (nx == 0 && nz == 0) continue;
            double a0 = 1e300, a1 = -1e300, b0 = 1e300, b1 = -1e300;
            for (const auto& q : a) a0 = std::min(a0, nx * q[0] + nz * q[1]), a1 = std::max(a1, nx * q[0] + nz * q[1]);
            for (const auto& q : b) b0 = std::min(b0, nx * q[0] + nz * q[1]), b1 = std::max(b1, nx * q[0] + nz * q[1]);
            if (a1 < b0 || b1 < a0) return false;
        }
    }
    return true;
}

// The convex hull of a few points (counterclockwise; the points as they are when fewer than three remain).
std::vector<std::array<float, 2>> hull(std::vector<std::array<float, 2>> p) {
    std::sort(p.begin(), p.end());
    p.erase(std::unique(p.begin(), p.end()), p.end());
    if (p.size() < 3) return p;
    auto cross = [](const auto& o, const auto& a, const auto& b) {
        return (double(a[0]) - o[0]) * (double(b[1]) - o[1]) - (double(a[1]) - o[1]) * (double(b[0]) - o[0]);
    };
    std::vector<std::array<float, 2>> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k;
        h[k++] = p[i];
    }
    for (size_t i = p.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross(h[k - 2], h[k - 1], p[i - 1]) <= 0) --k;
        h[k++] = p[i - 1];
    }
    h.resize(k - 1);
    return h;
}

struct Segment {
    std::vector<u32> vertices; // RoadMesh vertex ids, ascending
    std::vector<const RoadMesh::Triangle*> triangles;
    std::vector<std::array<u16, 3>> corners; // local
    bool original = false, same = false;
    std::vector<u16> neighbours, checkpoints;
};

// Per segment (of `nseg`), the segments sharing one of its vertex positions (to 1 mm), ascending.
std::vector<std::vector<u16>> sharing(const RoadMesh& road, u32 nseg) {
    std::vector<std::vector<u32>> verts(nseg);
    for (const RoadMesh::Triangle& t : road.triangles)
        if (t.segment < nseg) verts[t.segment].insert(verts[t.segment].end(), t.v.begin(), t.v.end());
    std::map<std::array<s64, 3>, std::vector<u16>> at;
    for (u32 s = 0; s < nseg; ++s) {
        std::sort(verts[s].begin(), verts[s].end());
        verts[s].erase(std::unique(verts[s].begin(), verts[s].end()), verts[s].end());
        for (u32 v : verts[s]) at[mm(road.vertices[v].pos)].push_back(u16(s));
    }
    std::vector<std::set<u16>> n(nseg);
    for (auto& [p, list] : at) {
        list.erase(std::unique(list.begin(), list.end()), list.end());
        if (list.size() < 2) continue;
        for (u16 a : list)
            for (u16 b : list)
                if (a != b) n[a].insert(b);
    }
    std::vector<std::vector<u16>> out(nseg);
    for (u32 s = 0; s < nseg; ++s) out[s].assign(n[s].begin(), n[s].end());
    return out;
}

// Per segment `which` names, the checkpoints whose stretch (to the next checkpoint) overlaps one of its triangles seen
// from above, with the stretches before and after them; ascending.
std::vector<std::vector<u16>> checkpoints_over(ByteSpan d, const RoadMesh& road, u32 nseg, const std::vector<bool>& which,
                                               bool either_side = true) {
    const u32 ncp = rd32(d, 0x40), cp_off = rd32(d, 0x44);
    const bool wraps = u8(rd16(d, 0x20)) != 0;
    if (u64(cp_off) + 32 * u64(ncp) > d.size()) throw FormatError("GTRW: checkpoint table out of range");
    struct Stretch {
        std::vector<std::array<float, 2>> hull;
        float x0 = 0, x1 = 0, z0 = 0, z1 = 0;
    };
    std::vector<Stretch> stretch(ncp);
    for (u32 k = 0; k < ncp; ++k) {
        u32 n = k + 1;
        if (n == ncp) {
            if (!wraps) continue;
            n = 0;
        }
        const size_t a = cp_off + 32 * size_t(k), b = cp_off + 32 * size_t(n);
        Stretch& st = stretch[k];
        st.hull = hull({{rdf(d, a), rdf(d, a + 4)}, {rdf(d, a + 8), rdf(d, a + 12)}, {rdf(d, b + 8), rdf(d, b + 12)}, {rdf(d, b), rdf(d, b + 4)}});
        st.x0 = st.z0 = 1e30f, st.x1 = st.z1 = -1e30f;
        for (const auto& p : st.hull)
            st.x0 = std::min(st.x0, p[0]), st.x1 = std::max(st.x1, p[0]), st.z0 = std::min(st.z0, p[1]), st.z1 = std::max(st.z1, p[1]);
    }
    // (per segment, the stretches its bounds overlap)
    std::vector<std::array<float, 4>> bounds(nseg, {1e30f, -1e30f, 1e30f, -1e30f});
    for (const RoadMesh::Triangle& t : road.triangles)
        if (t.segment < nseg)
            for (u32 v : t.v) {
                std::array<float, 4>& b = bounds[t.segment];
                const Pos& p = road.vertices[v].pos;
                b = {std::min(b[0], p[0]), std::max(b[1], p[0]), std::min(b[2], p[2]), std::max(b[3], p[2])};
            }
    std::vector<std::vector<u32>> near(nseg);
    for (u32 s = 0; s < nseg; ++s)
        if (which[s])
            for (u32 k = 0; k < ncp; ++k) {
                const Stretch& st = stretch[k];
                const std::array<float, 4>& b = bounds[s];
                if (st.hull.size() >= 3 && !(b[1] < st.x0 || b[0] > st.x1 || b[3] < st.z0 || b[2] > st.z1)) near[s].push_back(k);
            }
    std::vector<std::set<u16>> got(nseg);
    for (const RoadMesh::Triangle& t : road.triangles) {
        if (t.segment >= nseg || !which[t.segment]) continue;
        std::vector<std::array<float, 2>> tri;
        float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
        for (u32 v : t.v) {
            const Pos& p = road.vertices[v].pos;
            tri.push_back({p[0], p[2]});
            x0 = std::min(x0, p[0]), x1 = std::max(x1, p[0]), z0 = std::min(z0, p[2]), z1 = std::max(z1, p[2]);
        }
        for (u32 k : near[t.segment]) {
            const Stretch& st = stretch[k];
            if (x1 < st.x0 || x0 > st.x1 || z1 < st.z0 || z0 > st.z1 || !overlap_2d(tri, st.hull)) continue;
            std::set<u16>& c = got[t.segment];
            c.insert(u16(k));
            if (!either_side) continue;
            if (k > 0) c.insert(u16(k - 1));
            else if (wraps) c.insert(u16(ncp - 1));
            if (k + 1 < ncp) c.insert(u16(k + 1));
            else if (wraps) c.insert(0);
        }
    }
    std::vector<std::vector<u16>> out(nseg);
    for (u32 s = 0; s < nseg; ++s) out[s].assign(got[s].begin(), got[s].end());
    return out;
}

u32 segment_count(const RoadMesh& road) {
    u32 n = 0;
    for (const RoadMesh::Triangle& t : road.triangles) n = std::max(n, t.segment + 1);
    return n;
}

} // namespace

std::vector<std::vector<u16>> road_segments_sharing_vertices(const RoadMesh& road) { return sharing(road, segment_count(road)); }

std::vector<std::vector<u16>> road_checkpoints_over(ByteSpan gtrw, const RoadMesh& road, bool either_side) {
    if (!has_magic(gtrw, "GTRW") || gtrw.size() < 0x60) throw FormatError("GTRW: bad header");
    const u32 n = segment_count(road);
    return checkpoints_over(gtrw, road, n, std::vector<bool>(n, true), either_side);
}

Bytes gtrw_build(ByteSpan d, const RoadMesh& road, RoadBuildReport* report, const RoadBuildOptions& options) {
    if (!has_magic(d, "GTRW") || d.size() < 0x60) throw FormatError("GTRW: bad header");
    const u32 seg_off = rd32(d, 0x34), nseg0 = rd32(d, 0x30);
    if (seg_off < 0x60 || u64(seg_off) + 0x40 * u64(nseg0) > d.size()) throw FormatError("GTRW: segment table out of range");
    const u32 nwall = rd32(d, 0x38), wall_off = rd32(d, 0x3C), ncp = rd32(d, 0x40), cp_off = rd32(d, 0x44);
    const u32 nextra = rd32(d, 0x50), extra_off = rd32(d, 0x54), nlamp = rd32(d, 0x58), lamp_off = rd32(d, 0x5C);

    // The original segments: their records, vertex positions and triangles' corners.
    struct Original {
        std::vector<Pos> pos;
        std::vector<std::array<u16, 3>> corners;
        std::vector<u16> neighbours, checkpoints;
    };
    std::vector<Original> orig(nseg0);
    for (u32 s = 0; s < nseg0; ++s) {
        const size_t r = seg_off + 0x40 * size_t(s);
        const u32 nv = rd16(d, r), nt = rd16(d, r + 2), voff = rd32(d, r + 4), toff = rd32(d, r + 8), coff = rd32(d, r + 0x10);
        const u32 ncps = rd16(d, r + 0x14), nn = std::min<u32>(rd16(d, r + 0x16), 20);
        if (u64(voff) + 16 * u64(nv) > d.size() || u64(toff) + 16 * u64(nt) > d.size() || u64(coff) + 2 * u64(ncps) > d.size())
            throw FormatError("GTRW: segment out of range");
        for (u32 k = 0; k < nv; ++k) orig[s].pos.push_back({rdf(d, voff + 16 * k), rdf(d, voff + 16 * k + 4), rdf(d, voff + 16 * k + 8)});
        for (u32 k = 0; k < nt; ++k)
            orig[s].corners.push_back({rd16(d, toff + 16 * k), rd16(d, toff + 16 * k + 2), rd16(d, toff + 16 * k + 4)});
        for (u32 k = 0; k < nn; ++k) orig[s].neighbours.push_back(rd16(d, r + 0x18 + 2 * k));
        for (u32 k = 0; k < ncps; ++k) orig[s].checkpoints.push_back(rd16(d, coff + 2 * k));
    }

    // The new segments: the triangles in each, the vertices they use.
    u32 nseg = nseg0;
    for (const RoadMesh::Triangle& t : road.triangles) {
        if (t.segment >= 0xFFFF) throw FormatError("GTRW: segment number " + std::to_string(t.segment) + " is too large");
        nseg = std::max(nseg, t.segment + 1);
        for (u32 v : t.v)
            if (v >= road.vertices.size()) throw FormatError("GTRW: a triangle's corner is not a vertex of the road");
    }
    std::vector<Segment> segs(nseg);
    for (const RoadMesh::Triangle& t : road.triangles) segs[t.segment].triangles.push_back(&t);
    size_t reshaped = 0;
    for (u32 s = 0; s < nseg; ++s) {
        Segment& g = segs[s];
        for (const RoadMesh::Triangle* t : g.triangles) g.vertices.insert(g.vertices.end(), t->v.begin(), t->v.end());
        std::sort(g.vertices.begin(), g.vertices.end());
        g.vertices.erase(std::unique(g.vertices.begin(), g.vertices.end()), g.vertices.end());
        if (g.vertices.size() > 0xFFFF || g.triangles.size() > 0xFFFF)
            throw FormatError("GTRW: segment " + std::to_string(s) + " has more than 65,535 vertices or triangles");
        for (const RoadMesh::Triangle* t : g.triangles) {
            std::array<u16, 3> c{};
            for (size_t k = 0; k < 3; ++k)
                c[k] = u16(std::lower_bound(g.vertices.begin(), g.vertices.end(), t->v[k]) - g.vertices.begin());
            g.corners.push_back(c);
        }
        g.original = s < nseg0;
        g.same = g.original && g.corners == orig[s].corners && g.vertices.size() == orig[s].pos.size();
        for (size_t k = 0; g.same && k < g.vertices.size(); ++k)
            g.same = std::memcmp(road.vertices[g.vertices[k]].pos.data(), orig[s].pos[k].data(), 12) == 0;
        if (options.every_segment_reshaped) g.same = false;
        reshaped += g.original && !g.same;
    }

    // Neighbours: the original lists between segments in their original shape; any other pair, an original entry or a
    // shared vertex position.
    const std::vector<std::vector<u16>> shared = sharing(road, nseg);
    for (u32 s = 0; s < nseg; ++s) {
        std::set<u16> n;
        if (s < nseg0)
            for (u16 o : orig[s].neighbours)
                if (o < nseg && o != s) n.insert(o);
        for (u16 o : shared[s])
            if (!(segs[s].same && segs[o].same)) n.insert(o);
        if (n.size() > 20)
            throw FormatError("GTRW: segment " + std::to_string(s) + " touches more than 20 other segments");
        segs[s].neighbours.assign(n.begin(), n.end());
    }
    // Checkpoints.
    std::vector<bool> reshaped_mask(nseg);
    for (u32 s = 0; s < nseg; ++s) reshaped_mask[s] = !segs[s].same;
    const std::vector<std::vector<u16>> over = checkpoints_over(d, road, nseg, reshaped_mask);
    for (u32 s = 0; s < nseg; ++s) {
        Segment& g = segs[s];
        if (g.same) {
            g.checkpoints = orig[s].checkpoints;
            continue;
        }
        std::set<u16> c(over[s].begin(), over[s].end());
        if (s < nseg0) c.insert(orig[s].checkpoints.begin(), orig[s].checkpoints.end());
        g.checkpoints.assign(c.begin(), c.end());
    }

    // The triangle grid's breakpoints: the original's, widened for reshaped and new segments.
    // (a block without lookup grids: the triangle grid's breakpoints every 8 m from below the road to above it)
    const std::optional<GridHead> grid_a = rd32(d, 0x48) ? std::optional(grid_head(d, rd32(d, 0x48))) : std::nullopt;
    const std::optional<GridHead> grid_b = rd32(d, 0x4C) ? std::optional(grid_head(d, rd32(d, 0x4C))) : std::nullopt;
    std::vector<float> xs, zs;
    bool widened_grid = false;
    if (grid_a) xs = grid_a->xs, zs = grid_a->zs;
    else if (!road.triangles.empty()) {
        const Pos& p = road.vertices[road.triangles[0].v[0]].pos;
        xs = {std::floor(p[0] / 8) * 8, std::floor(p[0] / 8) * 8 + 8}, zs = {std::floor(p[2] / 8) * 8, std::floor(p[2] / 8) * 8 + 8};
    } else xs = {0, 8}, zs = {0, 8};
    for (u32 s = 0; s < nseg; ++s)
        if (!segs[s].same || !grid_a)
            for (u32 v : segs[s].vertices) {
                const Pos& p = road.vertices[v].pos;
                xs = widened(std::move(xs), p[0], p[0], widened_grid);
                zs = widened(std::move(zs), p[2], p[2], widened_grid);
            }
    if (!grid_a) widened_grid = false;
    if (xs.size() > 0x7FFF || zs.size() > 0x7FFF) throw FormatError("GTRW: the road reaches too far for its lookup grid");

    // The block: the header and what precedes the segment table as they are, the segment table, each segment's
    // vertices, triangles and checkpoint list (to 16 bytes), the wall points and checkpoints as they are, the triangle
    // grid, the wall grid (to 4 bytes, its offsets moved), the placements (from 16 bytes) and lamps, to 64 bytes.
    Bytes out(d.begin(), d.begin() + seg_off);
    out.resize(seg_off + 0x40 * size_t(nseg), 0);
    for (u32 s = 0; s < nseg; ++s) {
        const Segment& g = segs[s];
        const size_t r = seg_off + 0x40 * size_t(s);
        put16(out, r, u16(g.vertices.size())), put16(out, r + 2, u16(g.triangles.size()));
        put32(out, r + 4, u32(out.size()));
        for (u32 v : g.vertices) {
            const RoadMesh::Vertex& rv = road.vertices[v];
            const size_t o = out.size();
            out.resize(o + 16, 0);
            putf(out, o, rv.pos[0]), putf(out, o + 4, rv.pos[1]), putf(out, o + 8, rv.pos[2]);
            put16(out, o + 12, rv.light[0]), put16(out, o + 14, rv.light[1]);
        }
        put32(out, r + 8, u32(out.size()));
        for (size_t k = 0; k < g.triangles.size(); ++k) {
            const size_t o = out.size();
            out.resize(o + 16, 0);
            for (size_t c = 0; c < 3; ++c) put16(out, o + 2 * c, g.corners[k][c]);
            put16(out, o + 8, g.triangles[k]->material), put16(out, o + 12, g.triangles[k]->flags);
        }
        put32(out, r + 0x10, u32(out.size()));
        for (u16 c : g.checkpoints) {
            out.push_back(u8(c)), out.push_back(u8(c >> 8));
        }
        pad(out, 16);
        put16(out, r + 0x14, u16(g.checkpoints.size()));
        put16(out, r + 0x16, u16(g.neighbours.size()));
        for (size_t k = 0; k < g.neighbours.size(); ++k) put16(out, r + 0x18 + 2 * k, g.neighbours[k]);
    }
    put32(out, 0x30, nseg);
    put32(out, 0x3C, u32(out.size()));
    append(out, d, wall_off, 16 * size_t(nwall));
    put32(out, 0x44, u32(out.size()));
    append(out, d, cp_off, 32 * size_t(ncp));

    // The triangle grid: each triangle in every cell its bounds overlap; per cell, its segments' groups in order.
    {
        const u32 off = u32(out.size()), nx = u32(xs.size()), nz = u32(zs.size()), cells = (nx - 1) * (nz - 1);
        const u32 cells_off = off + 8 + 4 * (nx + nz);
        out.resize(cells_off + 4 * size_t(cells), 0);
        put32(out, off, cells_off), put16(out, off + 4, u16(nx)), put16(out, off + 6, u16(nz));
        for (u32 i = 0; i < nx; ++i) putf(out, off + 8 + 4 * i, xs[i]);
        for (u32 i = 0; i < nz; ++i) putf(out, off + 8 + 4 * (nx + i), zs[i]);
        std::vector<std::vector<std::pair<u16, u16>>> in(cells); // (segment, triangle), in order
        for (u32 s = 0; s < nseg; ++s) {
            const Segment& g = segs[s];
            for (size_t k = 0; k < g.triangles.size(); ++k) {
                float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
                for (u32 v : g.triangles[k]->v) {
                    const Pos& p = road.vertices[v].pos;
                    x0 = std::min(x0, p[0]), x1 = std::max(x1, p[0]), z0 = std::min(z0, p[2]), z1 = std::max(z1, p[2]);
                }
                // (a triangle wholly past the breakpoints is in no cell)
                if (x1 < xs.front() || x0 >= xs.back() || z1 < zs.front() || z0 >= zs.back()) continue;
                const auto [ix0, ix1] = cell_span(xs, x0, x1);
                const auto [iz0, iz1] = cell_span(zs, z0, z1);
                for (int iz = iz0; iz <= iz1; ++iz)
                    for (int ix = ix0; ix <= ix1; ++ix) in[size_t(iz) * (nx - 1) + size_t(ix)].push_back({u16(s), u16(k)});
            }
        }
        for (u32 c = 0; c < cells; ++c) {
            put32(out, cells_off + 4 * c, u32(out.size()));
            const auto& list = in[c];
            for (size_t i = 0; i < list.size();) {
                size_t j = i;
                while (j < list.size() && list[j].first == list[i].first) ++j;
                const size_t o = out.size();
                out.resize(o + 4 + 2 * (j - i), 0);
                put16(out, o, u16(j - i)), put16(out, o + 2, list[i].first);
                for (size_t k = i; k < j; ++k) put16(out, o + 4 + 2 * (k - i), list[k].second);
                i = j;
            }
            out.resize(out.size() + 4, 0);
        }
        put32(out, 0x48, off);
    }

    // The wall grid as it is, its offsets moved.
    pad(out, 4);
    if (grid_b) {
        const u32 off = u32(out.size());
        const s64 delta = s64(off) - s64(grid_b->off);
        append(out, d, grid_b->off, grid_b->end - grid_b->off);
        put32(out, off, u32(s64(grid_b->cells_off) + delta));
        const u32 cells = u32(grid_b->xs.size() - 1) * u32(grid_b->zs.size() - 1);
        for (u32 c = 0; c < cells; ++c) {
            const size_t at = size_t(s64(grid_b->cells_off) + delta) + 4 * c;
            put32(out, at, u32(s64(rd32(out, at)) + delta));
        }
        put32(out, 0x4C, off);
    }
    pad(out, 16);
    put32(out, 0x54, u32(out.size()));
    append(out, d, extra_off, 32 * size_t(nextra));
    put32(out, 0x5C, u32(out.size()));
    append(out, d, lamp_off, 32 * size_t(nlamp));
    pad(out, 64);
    put32(out, 0x0C, u32(out.size() - 16));

    if (report) {
        report->segments = nseg, report->new_segments = nseg - nseg0, report->reshaped_segments = reshaped;
        report->grid_widened = widened_grid;
    }
    return out;
}

} // namespace gt3r::course
