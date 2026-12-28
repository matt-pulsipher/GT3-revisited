#include "formats/model/coplanar_overlays.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <set>
#include <utility>
#include <vector>

namespace gt3r::gtm1 {

namespace {

using P3 = std::array<float, 3>;
using Corners = std::array<P3, 3>;

constexpr float kPlaneTolerance = 0.005f; // m: GT3's Z merges faces this close at race distances
constexpr float kOverlapMargin = 0.001f;  // m: more than touching along an edge
constexpr float kSameFacing = 0.9995f;    // cos of the largest angle between the two faces

// The triangles are kept in bins by their normal's x, this wide, so that a triangle is held only against its own bin and
// the two beside it. No two that face the same way are further apart: dot(a, b) >= kSameFacing means
// |a - b|^2 = |a|^2 + |b|^2 - 2 dot(a, b) <= 2 - 2 kSameFacing, so their x differ by at most 0.03163. The normals are of
// length 1 to a few float steps (triangle_plane refuses the rest), and the rounding in them, in the dot product and in
// facing_bin adds less than 0.0001 to that. x closer than a bin's width give quotients less than 1 apart, which truncate
// to the same whole number or to neighbors.
constexpr float kFacingBin = 0.0325f;
static_assert(kFacingBin * kFacingBin > 1.05f * (2 - 2 * kSameFacing));
constexpr int kFacingBins = int(2 / kFacingBin) + 3; // (an empty one at each end: every bin has two beside it)

struct Tri {
    Corners p;
    P3 n;
    float d = 0;
    P3 lo, hi;
};

P3 sub(const P3& a, const P3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
float dot(const P3& a, const P3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// The normal and distance of the triangle's plane. False for a triangle without one: no area (strip joins), or corners
// that are not numbers or so far apart (millions of kilometers) that the length overflows.
bool triangle_plane(Tri& t) {
    const P3 e1 = sub(t.p[1], t.p[0]), e2 = sub(t.p[2], t.p[0]);
    const P3 n{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const float len = std::sqrt(dot(n, n));
    if (!(len >= 1e-6f && len <= FLT_MAX)) return false;
    t.n = {n[0] / len, n[1] / len, n[2] / len};
    t.d = dot(t.n, t.p[0]);
    return true;
}

// The bin of a normal's x: 1 to kFacingBins - 2, also for an x a rounding past -1 or 1.
int facing_bin(float x) { return std::clamp(int((x + 1) / kFacingBin), 0, kFacingBins - 3) + 1; }

// A triangle's corners sorted: the same for the same triangle in any order.
Corners sorted(Corners c) {
    std::sort(c.begin(), c.end());
    return c;
}

// The two triangles projected on the plane of `a` overlap by more than kOverlapMargin along every
// separating axis (the six edge normals).
bool overlaps(const Tri& a, const Tri& b) {
    int ax = 0;
    for (int k = 1; k < 3; ++k)
        if (std::fabs(a.n[size_t(k)]) > std::fabs(a.n[size_t(ax)])) ax = k;
    const int u = ax == 0 ? 1 : 0, v = ax == 2 ? 1 : 2;
    std::array<std::array<float, 2>, 3> A, B;
    for (size_t k = 0; k < 3; ++k) {
        A[k] = {a.p[k][size_t(u)], a.p[k][size_t(v)]};
        B[k] = {b.p[k][size_t(u)], b.p[k][size_t(v)]};
    }
    for (const auto* t : {&A, &B})
        for (size_t e = 0; e < 3; ++e) {
            const auto& p0 = (*t)[e];
            const auto& p1 = (*t)[(e + 1) % 3];
            float nx = p0[1] - p1[1], ny = p1[0] - p0[0];
            const float len = std::sqrt(nx * nx + ny * ny);
            if (len < 1e-6f) return false;
            nx /= len, ny /= len;
            float amin = 1e30f, amax = -1e30f, bmin = 1e30f, bmax = -1e30f;
            for (size_t k = 0; k < 3; ++k) {
                const float pa = A[k][0] * nx + A[k][1] * ny, pb = B[k][0] * nx + B[k][1] * ny;
                amin = std::min(amin, pa), amax = std::max(amax, pa);
                bmin = std::min(bmin, pb), bmax = std::max(bmax, pb);
            }
            if (std::min(amax, bmax) - std::max(amin, bmin) <= kOverlapMargin) return false;
        }
    return true;
}

} // namespace

int mark_coplanar_overlays(scene::Mesh& mesh) {
    if (mesh.primitives.size() < 2) return 0; // (nothing drawn earlier to lie on)
    // Every triangle with its primitive, then the pairs whose boxes meet (sorted by their
    // lowest x and swept: no grid, so a kilometre-wide backdrop triangle costs no more).
    std::vector<Tri> tris;
    std::vector<u32> prim_of;
    for (u32 pi = 0; pi < mesh.primitives.size(); ++pi) {
        const scene::Primitive& prim = mesh.primitives[pi];
        for (u32 i = prim.first_index; i + 2 < prim.first_index + prim.index_count; i += 3) {
            Tri t;
            for (size_t k = 0; k < 3; ++k) {
                const float* q = mesh.vertices[mesh.indices[i + k]].pos;
                t.p[k] = {q[0], q[1], q[2]};
            }
            if (!triangle_plane(t)) continue;
            for (size_t k = 0; k < 3; ++k) {
                t.lo[k] = std::min({t.p[0][k], t.p[1][k], t.p[2][k]}) - kPlaneTolerance;
                t.hi[k] = std::max({t.p[0][k], t.p[1][k], t.p[2][k]}) + kPlaneTolerance;
            }
            tris.push_back(t);
            prim_of.push_back(pi);
        }
    }
    // later[j]: primitive j lies on an earlier depth-writing primitive's surface.
    std::vector<bool> later(mesh.primitives.size(), false);
    auto lies_on = [](const Tri& t, const Tri& s) { // t on s's plane, overlapping (the two face the same way)
        for (const P3& q : t.p)
            if (std::fabs(dot(s.n, q) - s.d) > kPlaneTolerance) return false;
        return overlaps(s, t) && sorted(s.p) != sorted(t.p); // (same vertices: equal depth)
    };
    // The pairs, swept along x on a compact copy (box, normal, primitive). A primitive is marked if any one of its pairs
    // says so, and no pair's answer depends on another's: they may come in any order, and once marked it needs no more.
    struct Box {
        float lo[3], hi[3], n[3];
        u32 prim, tri;
    };
    std::vector<std::pair<float, u32>> order(tris.size()); // (lowest x, triangle)
    for (u32 i = 0; i < tris.size(); ++i) order[i] = {tris[i].lo[0], i};
    std::sort(order.begin(), order.end());
    std::array<std::vector<Box>, size_t(kFacingBins)> open; // the boxes not yet passed, by facing_bin
    for (const auto& [lo_x, index] : order) {
        const Tri& t = tris[index];
        const Box a{{t.lo[0], t.lo[1], t.lo[2]}, {t.hi[0], t.hi[1], t.hi[2]}, {t.n[0], t.n[1], t.n[2]},
                    prim_of[index], index};
        const int bin = facing_bin(a.n[0]);
        for (int beside = bin - 1; beside <= bin + 1; ++beside) {
            std::vector<Box>& boxes = open[size_t(beside)];
            for (size_t k = 0; k < boxes.size();) {
                const Box& b = boxes[k];
                if (b.hi[0] < lo_x) { // it ends before this one starts
                    boxes[k] = boxes.back();
                    boxes.pop_back();
                    continue;
                }
                ++k;
                // (One branch for all six: which of them fails is hard to predict.)
                if (!((b.prim != a.prim) & (a.n[0] * b.n[0] + a.n[1] * b.n[1] + a.n[2] * b.n[2] >= kSameFacing) &
                      (a.hi[1] >= b.lo[1]) & (b.hi[1] >= a.lo[1]) & (a.hi[2] >= b.lo[2]) & (b.hi[2] >= a.lo[2])))
                    continue;
                const Box& i = a.prim < b.prim ? a : b; // drawn first
                const Box& j = &i == &a ? b : a;
                if (later[j.prim] || (mesh.primitives[i.prim].flags & scene::kNoDepthWrite)) continue;
                if (lies_on(tris[j.tri], tris[i.tri])) later[j.prim] = true;
            }
        }
        open[size_t(bin)].push_back(a);
    }
    // In draw order: the primitives found above, and the passes over a marked one's vertices.
    std::set<Corners> marked_tris;
    int marked = 0;
    size_t t = 0;
    for (u32 pi = 0; pi < mesh.primitives.size(); ++pi) {
        const size_t first = t;
        while (t < tris.size() && prim_of[t] == pi) ++t;
        bool overlay = later[pi];
        for (size_t k = first; k < t && !overlay; ++k) overlay = marked_tris.count(sorted(tris[k].p)) > 0;
        if (!overlay) continue;
        mesh.primitives[pi].flags |= scene::kCoplanarOverlay;
        ++marked;
        for (size_t k = first; k < t; ++k) marked_tris.insert(sorted(tris[k].p));
    }
    return marked;
}

} // namespace gt3r::gtm1
