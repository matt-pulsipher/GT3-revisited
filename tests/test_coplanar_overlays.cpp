// Course faces drawn over an earlier face from other vertices (formats/model/coplanar_overlays.h,
// issue 349): on made-up quads, on random faces against every pair compared directly, and Midfield's grandstand windows on a
// real disc (GT3R_DISC).

#include "test_framework.h"

#include "disc/disc.h"
#include "formats/course/course_model.h"
#include "formats/model/coplanar_overlays.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <random>
#include <set>
#include <vector>

using namespace gt3r;

namespace {

using P = std::array<float, 3>;

// A quad (two triangles, facing +z for a, b, c, d counter-clockwise) as its own primitive.
size_t add_quad(scene::Mesh& mesh, P a, P b, P c, P d, u32 flags = 0) {
    const u32 base = u32(mesh.vertices.size());
    for (const P& p : {a, b, c, d}) {
        scene::Vertex v;
        v.pos[0] = p[0], v.pos[1] = p[1], v.pos[2] = p[2];
        mesh.vertices.push_back(v);
    }
    scene::Primitive prim;
    prim.first_index = u32(mesh.indices.size());
    for (u32 k : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.indices.push_back(base + k);
    prim.index_count = 6;
    prim.flags = flags;
    mesh.primitives.push_back(prim);
    return mesh.primitives.size() - 1;
}

// An axis-aligned quad in the plane z, from (x0, y0) to (x1, y1).
size_t add_rect(scene::Mesh& mesh, float x0, float y0, float x1, float y1, float z, u32 flags = 0) {
    return add_quad(mesh, {x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z}, flags);
}

bool marked(const scene::Mesh& mesh, size_t prim) {
    return (mesh.primitives[prim].flags & scene::kCoplanarOverlay) != 0;
}

P operator+(const P& a, const P& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
P operator-(const P& a, const P& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
P operator*(const P& a, float k) { return {a[0] * k, a[1] * k, a[2] * k}; }
float dot(const P& a, const P& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
P cross(const P& a, const P& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
P unit(const P& a) {
    const float len = std::sqrt(dot(a, a));
    return {a[0] / len, a[1] / len, a[2] / len};
}

// The rules of mark_coplanar_overlays with every pair of triangles compared: the reference for its bins and its sweep.
struct Face {
    std::array<P, 3> p, key; // `key`: the corners sorted
    P n, lo, hi;
    float d;
    size_t prim;
};

bool faces_overlap(const Face& a, const Face& b) {
    size_t ax = 0;
    for (size_t k = 1; k < 3; ++k)
        if (std::fabs(a.n[k]) > std::fabs(a.n[ax])) ax = k;
    const size_t u = ax == 0 ? 1 : 0, v = ax == 2 ? 1 : 2;
    for (const Face* t : {&a, &b})
        for (size_t e = 0; e < 3; ++e) {
            const P &p0 = t->p[e], &p1 = t->p[(e + 1) % 3];
            float nx = p0[v] - p1[v], ny = p1[u] - p0[u];
            const float len = std::sqrt(nx * nx + ny * ny);
            if (len < 1e-6f) return false;
            nx /= len, ny /= len;
            float amin = 1e30f, amax = -1e30f, bmin = 1e30f, bmax = -1e30f;
            for (size_t k = 0; k < 3; ++k) {
                const float pa = a.p[k][u] * nx + a.p[k][v] * ny, pb = b.p[k][u] * nx + b.p[k][v] * ny;
                amin = std::min(amin, pa), amax = std::max(amax, pa);
                bmin = std::min(bmin, pb), bmax = std::max(bmax, pb);
            }
            if (std::min(amax, bmax) - std::max(amin, bmin) <= 0.001f) return false;
        }
    return true;
}

std::vector<bool> marks_by_every_pair(const scene::Mesh& mesh) {
    std::vector<Face> faces;
    for (size_t pi = 0; pi < mesh.primitives.size(); ++pi)
        for (u32 i = 0; i + 2 < mesh.primitives[pi].index_count; i += 3) {
            Face f;
            for (size_t k = 0; k < 3; ++k) {
                const float* q = mesh.vertices[mesh.indices[mesh.primitives[pi].first_index + i + k]].pos;
                f.p[k] = {q[0], q[1], q[2]};
            }
            const P n = cross(f.p[1] - f.p[0], f.p[2] - f.p[0]);
            if (std::sqrt(dot(n, n)) < 1e-6f) continue;
            f.n = unit(n), f.d = dot(f.n, f.p[0]), f.prim = pi, f.key = f.p;
            std::sort(f.key.begin(), f.key.end());
            for (size_t k = 0; k < 3; ++k) {
                f.lo[k] = std::min({f.p[0][k], f.p[1][k], f.p[2][k]}) - 0.005f;
                f.hi[k] = std::max({f.p[0][k], f.p[1][k], f.p[2][k]}) + 0.005f;
            }
            faces.push_back(f);
        }
    std::vector<bool> marks(mesh.primitives.size(), false);
    for (const Face& t : faces)
        for (const Face& s : faces) { // t on s
            if (s.prim >= t.prim || (mesh.primitives[s.prim].flags & scene::kNoDepthWrite)) continue;
            bool on = s.key != t.key && dot(s.n, t.n) >= 0.9995f;
            for (size_t k = 0; k < 3; ++k)
                on = on && s.lo[k] <= t.hi[k] && t.lo[k] <= s.hi[k] && std::fabs(dot(s.n, t.p[k]) - s.d) <= 0.005f;
            if (on && faces_overlap(s, t)) marks[t.prim] = true;
        }
    std::set<std::array<P, 3>> marked_faces;
    for (size_t pi = 0; pi < marks.size(); ++pi) {
        for (const Face& f : faces)
            if (f.prim == pi && marked_faces.count(f.key)) marks[pi] = true;
        for (const Face& f : faces)
            if (f.prim == pi && marks[pi]) marked_faces.insert(f.key);
    }
    return marks;
}

float between(std::mt19937& rng, float a, float b) { return a + (b - a) * float(rng() % 1000001) / 1000000.0f; }

// A normal, mostly one whose x is where the bins could go wrong: at either end, or a rounding from a bin's edge.
P random_normal(std::mt19937& rng) {
    float x = between(rng, -1, 1);
    if (rng() % 4 == 0) x = rng() % 2 ? 1.0f : -1.0f;
    else if (rng() % 3) x = std::clamp(float(rng() % 62) * 0.0325f - 1 + between(rng, -2e-6f, 2e-6f), -1.0f, 1.0f);
    const float turn = between(rng, -3.14159f, 3.14159f), r = std::sqrt(std::max(0.0f, 1 - x * x));
    return unit({x, r * std::cos(turn), r * std::sin(turn)});
}

// `n` turned by `angle`: half the time the way that changes its x most, else any way.
P turned(std::mt19937& rng, const P& n, float angle) {
    P to = rng() % 2 ? P{1, 0, 0} : random_normal(rng);
    if (rng() % 2) to = to * -1.0f;
    to = to - n * dot(to, n);
    if (dot(to, to) < 1e-4f) return n;
    return unit(n * std::cos(angle) + unit(to) * std::sin(angle));
}

// A triangle around `center` with normal `n`, as a primitive of its own.
void add_triangle(std::mt19937& rng, scene::Mesh& mesh, const P& center, const P& n, float size, u32 flags) {
    const P u = unit(cross(n, std::fabs(n[0]) < 0.8f ? P{1, 0, 0} : P{0, 1, 0})), v = cross(n, u);
    scene::Primitive prim;
    prim.first_index = u32(mesh.indices.size());
    prim.index_count = 3;
    prim.flags = flags;
    const float start = between(rng, 0, 6.28f);
    for (int k = 0; k < 3; ++k) {
        const float a = start + float(k) * 2.0944f + between(rng, -0.4f, 0.4f), r = size * between(rng, 0.6f, 1);
        const P p = center + u * (r * std::cos(a)) + v * (r * std::sin(a));
        scene::Vertex vert;
        vert.pos[0] = p[0], vert.pos[1] = p[1], vert.pos[2] = p[2];
        mesh.indices.push_back(u32(mesh.vertices.size()));
        mesh.vertices.push_back(vert);
    }
    mesh.primitives.push_back(prim);
}

} // namespace

TEST(coplanar_overlays_random_faces_match_every_pair) {
    std::mt19937 rng(41);
    const float limit = std::acos(0.9995f); // the largest angle between two faces that face the same way
    size_t marked_prims = 0, prims = 0;
    for (int round = 0; round < 300; ++round) {
        scene::Mesh mesh;
        const float away = round % 3 == 0 ? 800.0f : 0.0f; // (far from the origin the corners are coarser)
        const P flat = random_normal(rng);
        for (int place = 0; place < 40; ++place) {
            const P center{away + between(rng, -2, 2), between(rng, -2, 2), between(rng, -2, 2)};
            const P n = round % 10 == 0 ? flat : random_normal(rng); // (every tenth mesh faces one way)
            for (u32 k = 2 + rng() % 3; k > 0; --k) {
                // Beside the limit, at it to a few roundings, or the same.
                const float angle = rng() % 3 == 0 ? 0.0f : limit * (1 + between(rng, -1, 1) * (rng() % 2 ? 1e-4f : 0.5f));
                P facing = turned(rng, n, angle);
                if (rng() % 16 == 0) facing = facing * -1.0f;
                add_triangle(rng, mesh, center, facing, between(rng, 0.02f, rng() % 8 ? 0.15f : 2.0f),
                             rng() % 6 == 0 ? u32(scene::kNoDepthWrite) : 0u);
            }
            // A later pass over the vertices of one drawn before, from another corner; and a strip join.
            if (rng() % 3 == 0) {
                const u32 at = mesh.primitives[rng() % mesh.primitives.size()].first_index;
                const u32 v[3] = {mesh.indices[at + 1], mesh.indices[at + 2], mesh.indices[at]};
                scene::Primitive pass;
                pass.first_index = u32(mesh.indices.size());
                pass.index_count = 6;
                mesh.indices.insert(mesh.indices.end(), {v[0], v[1], v[2], v[0], v[0], v[1]});
                mesh.primitives.push_back(pass);
            }
        }
        std::shuffle(mesh.primitives.begin(), mesh.primitives.end(), rng);
        const std::vector<bool> want = marks_by_every_pair(mesh);
        const int count = gtm1::mark_coplanar_overlays(mesh);
        CHECK(count == int(std::count(want.begin(), want.end(), true)));
        size_t wrong = 0;
        for (size_t i = 0; i < want.size(); ++i) wrong += marked(mesh, i) != want[i];
        CHECK(wrong == 0);
        marked_prims += size_t(count), prims += want.size();
    }
    CHECK(marked_prims * 5 > prims && marked_prims * 5 < prims * 4); // (many of each)
}

TEST(coplanar_overlays_skip_faces_without_a_plane) {
    // A triangle with a corner that is not a number, or whose size overflows, is neither marked nor marks another.
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    for (const float bad : {nan, inf, -inf, 1e25f, -1e38f})
        for (size_t axis = 0; axis < 3; ++axis) {
            scene::Mesh mesh;
            P corner{0, 0, 0};
            corner[axis] = bad;
            const size_t before = add_quad(mesh, corner, {1, 0, 0}, {1, 1, 0}, corner);
            const size_t wall = add_rect(mesh, 0, 0, 1, 1, 0);
            const size_t between_them = add_quad(mesh, {0, 0, 0}, {1, 0, 0}, corner, corner);
            const size_t sign = add_rect(mesh, 0.2f, 0.2f, 0.8f, 0.8f, 0.0001f);
            CHECK(gtm1::mark_coplanar_overlays(mesh) == 1);
            CHECK(!marked(mesh, before) && !marked(mesh, wall) && !marked(mesh, between_them) && marked(mesh, sign));
        }
}

TEST(coplanar_overlays_made_up_faces) {
    scene::Mesh mesh;
    // A window: the glass, then its frame on the same plane from other corners (0.1 mm off).
    const size_t glass = add_rect(mesh, 0, 0, 28, 3, 0);
    const size_t frame = add_rect(mesh, -0.07f, 0, 28.04f, 3, -0.0001f);
    // A second pass over the frame's vertices (an environment pass): drawn at the frame's depth.
    const size_t frame_pass =
        add_rect(mesh, -0.07f, 0, 28.04f, 3, -0.0001f, scene::kAdditive | scene::kNoDepthWrite);
    // A pass over the glass's own vertices: equal depth with the glass, and on the frame drawn
    // since, which it wins over in GT3 too.
    const size_t glass_pass = add_rect(mesh, 0, 0, 28, 3, 0, scene::kAdditive | scene::kNoDepthWrite);
    // Faces that are not overlays: 5 cm in front, beside the glass (touching along an edge),
    // facing the other way.
    const size_t in_front = add_rect(mesh, 2, 0.5f, 4, 1.5f, 0.05f);
    const size_t beside = add_rect(mesh, 28.04f, 0, 30, 3, 0);
    const size_t back = add_quad(mesh, {5, 0, 0}, {5, 3, 0}, {7, 3, 0}, {7, 0, 0});
    // A decal drawn without depth writes, then a face on it: nothing to win over.
    const size_t decal = add_rect(mesh, 40, 0, 42, 2, 0, scene::kNoDepthWrite);
    const size_t on_decal = add_rect(mesh, 40.5f, 0.5f, 41.5f, 1.5f, 0);
    CHECK(gtm1::mark_coplanar_overlays(mesh) == 3);
    CHECK(!marked(mesh, glass));
    CHECK(marked(mesh, frame));
    CHECK(marked(mesh, frame_pass));
    CHECK(marked(mesh, glass_pass));
    CHECK(!marked(mesh, in_front));
    CHECK(!marked(mesh, beside));
    CHECK(!marked(mesh, back));
    CHECK(!marked(mesh, decal));
    CHECK(!marked(mesh, on_decal));
}

TEST(coplanar_overlays_midfield_windows_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = disc->volume().find("courses/US/midfield");
    if (!e) SKIP("no Midfield on this disc");
    Bytes data = disc->volume().read(*e);
    course::CourseModelOptions o;
    o.backdrop = o.course_line = false;
    o.reflections = o.frame_alpha = true; // (as the race builds it)
    scene::Model m = course::build_course_model(data, o, "midfield");
    // The grandstand at the start of the main straight (node 595): the window frames lie on their
    // glass and win over it, as GT3's Z buffer lets them.
    const scene::Mesh* stand = nullptr;
    for (const scene::Mesh& mesh : m.meshes)
        if (mesh.node == 595) stand = &mesh;
    CHECK(stand != nullptr);
    if (!stand) return;
    int marked_here = 0, total = 0;
    for (const scene::Primitive& p : stand->primitives)
        marked_here += (p.flags & scene::kCoplanarOverlay) != 0;
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) total += (p.flags & scene::kCoplanarOverlay) != 0;
    CHECK(marked_here > 0);
    // Few in all: the course's faces mostly lie on no other.
    size_t prims = 0;
    for (const scene::Mesh& mesh : m.meshes) prims += mesh.primitives.size();
    CHECK(total > 0 && size_t(total) * 20 < prims);
}
