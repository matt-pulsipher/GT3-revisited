// Tests for the PS2 VIF/GIF helpers and the GTM1 car/wheel model decoders.

#include "test_framework.h"

#include "disc/disc.h"
#include "formats/course/course_model.h"
#include "formats/model/car_model.h"
#include "formats/model/gltf_export.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "formats/model/tyre_model.h"
#include "formats/model/wheel_model.h"
#include "formats/model/wheel_spec.h"
#include "formats/ps2/vif.h"
#include "formats/tex1_writer.h"
#include "game/data/car_database.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

using namespace gt3r;

namespace {

void put32(Bytes& b, u32 v) {
    for (int i = 0; i < 4; ++i) b.push_back(u8(v >> (8 * i)));
}
void putf(Bytes& b, float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    put32(b, v);
}
void pad4(Bytes& b) {
    while (b.size() % 4) b.push_back(0);
}

// One VIF packet: GIF tag, 4 positions in one strip, normals, UVs.
Bytes make_packet() {
    Bytes b;
    put32(b, 0x6801C0C0);                          // UNPACK V3-32 num=1 @0xC0 (GIF tag)
    put32(b, 0x00008004), put32(b, 0x303E4000), put32(b, 0x00001412); // NLOOP 4, EOP, PRE, PRIM 0x7C, 3 regs
    put32(b, 0x6804C000);                          // positions
    const float pos[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
    for (auto& p : pos) putf(b, p[0]), putf(b, p[1]), putf(b, p[2]);
    put32(b, 0x6202C040);                          // S-8 num=2 @0x40: 1 strip of (4-2)*3
    b.push_back(1), b.push_back(6);
    pad4(b);
    put32(b, 0x6804C080);                          // normals
    for (int i = 0; i < 4; ++i) putf(b, 0), putf(b, 0), putf(b, 1);
    put32(b, 0x7404C040);                          // masked V2-32 @0x40: UVs
    for (auto& p : pos) putf(b, p[0]), putf(b, p[1]);
    while (b.size() % 16) put32(b, 0);
    return b;
}

// A chunk appended to `g`: its header (flags `flags`, one entry: the packet right after the header), then `pkt`.
void append_quad_chunk(Bytes& g, const Bytes& pkt, u8 flags) {
    Bytes c(0x20, 0);
    c[8] = flags, c[10] = 1, c[12] = 4, c[14] = 2;
    c[16] = 0x20, c[20] = u8(pkt.size() / 16);
    g.insert(g.end(), c.begin(), c.end());
    g.insert(g.end(), pkt.begin(), pkt.end());
}

// Minimal GTM1: 1 node (draw chunk 0), 1 chunk with the packet above (or `pkt`), no textures.
Bytes make_gtm1(const Bytes& pkt = make_packet(), u8 chunk_flags = 1) {
    Bytes g(0x40, 0);
    std::memcpy(g.data(), "GTM1", 4);
    g[0x10] = 1; // nodes
    g[0x12] = 1; // chunks
    auto set32 = [&](size_t o, u32 v) { for (int i = 0; i < 4; ++i) g[o + i] = u8(v >> (8 * i)); };
    set32(0x20, 0x40);
    set32(0x24, 0x44);
    g.resize(0x48, 0);
    set32(0x40, 0x50); // node 0 program
    set32(0x44, 0x60); // chunk 0
    g.resize(0x50, 0);
    // program: 04 00 (draw chunk 0), 00 (end)
    g.insert(g.end(), {0x04, 0x00, 0x00});
    g.resize(0x60, 0);
    append_quad_chunk(g, pkt, chunk_flags);
    return g;
}

// The same chunk under two nodes: node 0 only changes render state (`state_ops`, then 00),
// node 1 draws chunk 0 (04 00 00). The layout of the licence course line (course.md "Course line").
Bytes make_gtm1_state_node(const Bytes& state_ops) {
    Bytes pkt = make_packet();
    Bytes g(0x40, 0);
    std::memcpy(g.data(), "GTM1", 4);
    g[0x10] = 2; // nodes
    g[0x12] = 1; // chunks
    auto set32 = [&](size_t o, u32 v) { for (int i = 0; i < 4; ++i) g[o + i] = u8(v >> (8 * i)); };
    set32(0x20, 0x40); // node table
    set32(0x24, 0x48); // chunk table
    g.resize(0x50, 0);
    set32(0x40, 0x50); // node 0 program
    set32(0x44, 0x70); // node 1 program
    set32(0x48, 0x80); // chunk 0
    g.insert(g.end(), state_ops.begin(), state_ops.end());
    g.push_back(0x00);
    g.resize(0x70, 0);
    g.insert(g.end(), {0x04, 0x00, 0x00});
    g.resize(0x80, 0);
    append_quad_chunk(g, pkt, 1);
    return g;
}

// Culling off (2E), depth write off (25), FBMSK 0xFF000000 (24 + u32): colour only.
const Bytes kLineStateOps = {0x2E, 0x25, 0x24, 0x00, 0x00, 0x00, 0xFF};

// One VIF packet of `make_packet`'s quad moved `dx` along X.
Bytes make_packet_at(float dx) {
    Bytes b = make_packet();
    for (int i = 0; i < 4; ++i) {
        float x;
        std::memcpy(&x, &b[20 + 12 * size_t(i)], 4);
        x += dx;
        std::memcpy(&b[20 + 12 * size_t(i)], &x, 4);
    }
    return b;
}

// Two nodes moved by +0x3C animators, two chunks (the quad, and the quad at x + 10):
//   node 0: push, rotate about Y (type 3 animator, 90 deg/s), op 0x34 phase (type 7, 0.5 per s),
//           op 0x35 chunks 0..1, pop;
//   node 1: draw chunk (type 5 animator: chunks 0..1, 1 per s).
Bytes make_animated_gtm1() {
    Bytes g(0xC0, 0);
    std::memcpy(g.data(), "GTM1", 4);
    auto set16 = [&](size_t o, u16 v) { g[o] = u8(v), g[o + 1] = u8(v >> 8); };
    auto set32 = [&](size_t o, u32 v) { for (int i = 0; i < 4; ++i) g[o + i] = u8(v >> (8 * i)); };
    auto setf = [&](size_t o, float f) { u32 v; std::memcpy(&v, &f, 4); set32(o, v); };
    g[0x10] = 2, g[0x12] = 2;
    set32(0x20, 0x40), set32(0x24, 0x48), set32(0x3C, 0x50);
    set32(0x40, 0xA0), set32(0x44, 0xB4);
    // Animators: count 3 at 0x50, entries 0x60 / 0x74 / 0x88.
    set32(0x50, 3), set32(0x54, 0x60), set32(0x58, 0x74), set32(0x5C, 0x88);
    set16(0x60, 3), set16(0x62, 1), setf(0x64, 90), setf(0x68, 0), set32(0x70, 0xA2);
    set16(0x74, 7), set16(0x76, 1), setf(0x78, 0.5f), setf(0x7C, 0), set32(0x84, 0xA7);
    set16(0x88, 5), set16(0x8A, 1), setf(0x8C, 1), set16(0x90, 0), set16(0x92, 2), setf(0x94, 0), set32(0x9C, 0xB5);
    // node 0: 0C | 15 f32 | 34 f32 | 35 u16 0, u16 2 | 0D | 00
    const u8 p0[] = {0x0C, 0x15, 0, 0, 0, 0, 0x34, 0, 0, 0, 0, 0x35, 0, 0, 2, 0, 0x0D, 0x00};
    std::memcpy(&g[0xA0], p0, sizeof(p0));
    // node 1: 05 u16 0 | 00
    const u8 p1[] = {0x05, 0, 0, 0x00};
    std::memcpy(&g[0xB4], p1, sizeof(p1));
    for (int c = 0; c < 2; ++c) {
        set32(0x48 + 4 * size_t(c), u32(g.size()));
        Bytes pkt = make_packet_at(10.0f * float(c));
        append_quad_chunk(g, pkt, 1);
    }
    return g;
}

// As the formula cars' steering: node 0 = op 0x06 callback id 5 (no branches), op 0x35 chunks 0..1;
// node 1 = a plain draw of chunk 0. No animators.
Bytes make_callback_gtm1() {
    Bytes g = make_animated_gtm1();
    std::fill(g.begin() + 0x3C, g.begin() + 0x40, u8(0));
    std::fill(g.begin() + 0xA0, g.begin() + 0xC0, u8(0));
    const u8 p0[] = {0x06, 5, 0, 0, 0x35, 0, 0, 2, 0, 0x00};
    std::memcpy(&g[0xA0], p0, sizeof(p0));
    const u8 p1[] = {0x05, 0, 0, 0x00};
    std::memcpy(&g[0xB4], p1, sizeof(p1));
    return g;
}

} // namespace

TEST(gtm1_car_morph_draws_synthetic) {
    Bytes data = make_callback_gtm1();
    gtm1::Gtm1 g = gtm1::Gtm1::parse(data);
    CHECK(g.animators.empty());
    auto x1 = [](const scene::Mesh& m) { return m.vertices.size() > 1 ? m.vertices[1].pos[0] : -1.0f; };
    // Car programs read the callback: the steering's default 0.5 x 2 chunks -> chunk 1 (x + 10).
    gtm1::Options o;
    o.run.callback = &gtm1::kCarCallbackDefaults;
    scene::Model m = gtm1::build_model(g, o);
    CHECK(m.meshes.size() == 2 && x1(m.meshes[0]) == 11 && x1(m.meshes[1]) == 1);
    // With Options::morphs that draw is left out and kept with both chunks.
    gtm1::MorphDraws md;
    o.morphs = &md;
    m = gtm1::build_model(g, o);
    CHECK(m.meshes.size() == 1 && m.meshes[0].name == "node1");
    CHECK(md.size() == 1 && md.ids() == std::vector<int>{5});
    auto at = [&](float steer) {
        gtm1::CarCallback v = gtm1::kCarCallbackDefaults;
        v.phase[5] = steer;
        std::vector<scene::Mesh> ms = md.meshes(v);
        return ms.size() == 1 ? x1(ms[0]) : -1.0f;
    };
    CHECK(at(0) == 1 && at(0.49f) == 1 && at(0.5f) == 11 && at(1) == 11);
    CHECK(at(-3) == 1 && at(7) == 11); // clamped to 0..1
    // Without the callback (not a car) op 0x06 id 5 is a plain switch and the phase stays 0.
    gtm1::Options c;
    gtm1::MorphDraws none;
    c.morphs = &none;
    m = gtm1::build_model(g, c);
    CHECK(m.meshes.size() == 2 && x1(m.meshes[0]) == 1 && none.empty());
}

// A window frame with a hole, followed by glass on exactly the same triangle. Only the
// hole takes the background alpha, and only when there is glass and no earlier alpha.
TEST(gtm1_weighted_reflection_glass_over_cutout) {
    auto reflection = [](bool glass, int backing, u32 glass_alpha = 0x6E, float depth = 0) {
        tex1::Source textures;
        tex1::Texture t;
        t.psm = u32(Psm::CT32), t.width = t.height = 8, t.tex0 = 1ull << 34;
        t.texels.assign(64, 0x40000000u);
        t.texels[0] = 0;
        textures.textures.push_back(t);
        t.texels.assign(64, glass_alpha << 24);
        textures.textures.push_back(t);

        gtm1::SourcePacket frame;
        frame.mat = 1;
        frame.gif = {0x8000, 0x301E4000, 0x1412};
        frame.strips = {3};
        frame.pos = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        frame.colors.assign(3, {0x80, 0x80, 0x80, 0x80});
        frame.uv = {{0, 0}, {0.9f, 0}, {0, 0.9f}};
        auto pane = frame, base = frame;
        pane.mat = 2, pane.gif[1] = 0x303E4000; // blended
        base.mat = 0, base.uv.clear();
        if (backing >= 0) {
            for (auto& color : base.colors) color[3] = u8(backing);
            for (auto& pos : base.pos) pos[2] = depth;
        }
        auto env = pane;
        env.mat = 0, env.uv.clear(), env.env_normals.assign(3, {0, 0, 1});

        gtm1::Source s;
        s.texsets = {tex1::write_tex1(textures)}, s.texset_table = {0};
        s.chunks = {{0, {base}}, {0, {frame}}, {0, {pane}}, {2, {env}}};
        auto& ops = s.nodes.emplace_back().program;
        if (backing >= 0) ops = {{0x24, {255, 255, 255, 0}}, {0x04, {0}}, {0x24, {0, 0, 0, 0}}};
        ops.push_back({0x04, {1}});
        if (glass) ops.insert(ops.end(), {{0x24, {0, 0, 0, 255}}, {0x04, {2}}, {0x24, {0, 0, 0, 0}}});
        ops.insert(ops.end(), {{0x20, {0x58, 0}}, {0x04, {3}}, {0, {}}});
        gtm1::Options o;
        o.program_alpha_test = o.weighted_reflection = true;
        const auto model = gtm1::decode_gtm1(gtm1::write_gtm1(s), o);
        const auto& p = model.meshes.at(0).primitives.back();
        CHECK((p.flags & scene::kEnvironmentMap) && p.texture == 0 && p.under_ref > 0);
        return p.under_alpha;
    };
    CHECK(reflection(true, -1) == 1.0f);
    CHECK(reflection(false, -1) == 0.0f); // bare cut-out, e.g. a wheel arch
    CHECK(reflection(true, -1, 0) == 0.0f); // clear overlay
    CHECK(reflection(true, -1, 0x20) == 0.0f); // fails the frame's GREATER 0x20 test
    for (float depth : {0.0f, 0.3f}) { // an earlier write on the same triangle or the cabin 30 cm behind it
        CHECK(reflection(true, 0, 0x6E, depth) == 0.0f);
        CHECK(reflection(true, 0x40, 0x6E, depth) == 128.0f / 255.0f);
    }
}

// Weighted reflection over a write-masked glass pass (`frame_alpha_reflection == false`, OpenGL ES):
// a corner grazing an adjoining horizontal reflection panel (like the RX-8 LM's windshield meeting
// the dashboard) must not turn alternate strip triangles full-alpha, while a genuine parallel
// reflection shell 5 mm behind still takes full alpha (as on the Celica GT-FOUR's rear glass).
TEST(gtm1_weighted_reflection_shell_ignores_adjoining_seam) {
    auto quad_pkt = [](const float pos[4][3], bool env, u8 alpha) {
        Bytes b;
        put32(b, 0x6801C0C0); // UNPACK V3-32 num=1 @0xC0 (GIF tag: NLOOP 4, PRE, PRIM 0x7C ABE=1)
        put32(b, 0x00008004), put32(b, 0x303E4000), put32(b, 0x00001412);
        put32(b, 0x6804C000); // positions
        for (int i = 0; i < 4; ++i) putf(b, pos[i][0]), putf(b, pos[i][1]), putf(b, pos[i][2]);
        put32(b, 0x6202C040); // S-8 num=2 @0x40: 1 strip of 4 verts
        b.push_back(1), b.push_back(6);
        pad4(b);
        put32(b, 0x6E04C080); // V4-8 @0x80: vertex colours
        for (int i = 0; i < 4; ++i) {
            const u8 rgb = env ? 0x40 : 0x80;
            b.push_back(rgb), b.push_back(rgb), b.push_back(rgb), b.push_back(alpha);
        }
        if (env) {
            put32(b, 0x7804C040); // masked V3-32 @0x40: env normals
            for (int i = 0; i < 4; ++i) putf(b, 0), putf(b, 1), putf(b, 0);
        }
        while (b.size() % 16) put32(b, 0);
        return b;
    };
    // 0: horizontal cowl reflection at y=0.74 (z=-0.95..-0.70)
    const float cowl[4][3] = {{-0.5f, 0.74f, -0.95f}, {0.5f, 0.74f, -0.95f}, {-0.5f, 0.74f, -0.70f}, {0.5f, 0.74f, -0.70f}};
    // 1/2: sloped windshield meeting the cowl along its lower edge (tri 0 has 2 bottom verts, tri 1 has 2 top verts)
    const float ws[4][3] = {{-0.4f, 0.96f, -0.45f}, {-0.4f, 0.69f, -0.91f}, {0.4f, 0.69f, -0.91f}, {0.4f, 0.96f, -0.45f}};
    // 3: outer parallel reflection shell at z=1.50; 4/5: inner glass + reflection 5 mm inside (z=1.495)
    const float outer[4][3] = {{-0.4f, 0.70f, 1.50f}, {0.4f, 0.70f, 1.50f}, {-0.4f, 1.00f, 1.50f}, {0.4f, 1.00f, 1.50f}};
    const float inner[4][3] = {{-0.4f, 0.70f, 1.495f}, {0.4f, 0.70f, 1.495f}, {-0.4f, 1.00f, 1.495f}, {0.4f, 1.00f, 1.495f}};
    const std::vector<std::pair<Bytes, u8>> chunks = {
        {quad_pkt(cowl, true, 0x80), 2},
        {quad_pkt(ws, false, 0x6E), 0},
        {quad_pkt(ws, true, 0x80), 2},
        {quad_pkt(outer, true, 0x80), 2},
        {quad_pkt(inner, false, 0x6E), 0},
        {quad_pkt(inner, true, 0x80), 2},
    };
    const Bytes prog = {
        0x20, 0x58, 0x00, 0x04, 0, // ALPHA 0x58, draw cowl reflection (chunk 0)
        0x20, 0x44, 0x00, 0x24, 0x00, 0x00, 0x00, 0xFF, 0x04, 1, // FBMSK alpha-masked, draw windshield glass (chunk 1)
        0x20, 0x58, 0x00, 0x24, 0x00, 0x00, 0x00, 0x00, 0x04, 2, // draw windshield reflection (chunk 2)
        0x04, 3, // draw outer parallel reflection shell (chunk 3)
        0x20, 0x44, 0x00, 0x24, 0x00, 0x00, 0x00, 0xFF, 0x04, 4, // FBMSK alpha-masked, draw inner shell glass (chunk 4)
        0x20, 0x58, 0x00, 0x24, 0x00, 0x00, 0x00, 0x00, 0x04, 5, // draw inner shell reflection (chunk 5)
        0x00,
    };
    Bytes g(0x40, 0);
    std::memcpy(g.data(), "GTM1", 4);
    auto set32 = [&](size_t o, u32 v) { for (int i = 0; i < 4; ++i) g[o + i] = u8(v >> (8 * i)); };
    g[0x10] = 1, g[0x12] = u8(chunks.size());
    set32(0x20, 0x40);
    set32(0x24, 0x44);
    g.resize(0x44 + 4 * chunks.size(), 0);
    while (g.size() % 16) g.push_back(0);
    set32(0x40, u32(g.size()));
    g.insert(g.end(), prog.begin(), prog.end());
    for (size_t i = 0; i < chunks.size(); ++i) {
        while (g.size() % 16) g.push_back(0);
        set32(0x44 + 4 * i, u32(g.size()));
        append_quad_chunk(g, chunks[i].first, chunks[i].second);
    }
    gtm1::Options o;
    o.weighted_reflection = true;
    o.frame_alpha_reflection = false;
    const scene::Model m = gtm1::decode_gtm1(g, o);
    CHECK(m.meshes.size() == 1);
    const scene::Mesh& mesh = m.meshes[0];
    int ws_tris = 0, shell_tris = 0;
    for (const scene::Primitive& p : mesh.primitives) {
        if (!(p.flags & scene::kEnvironmentMap)) continue;
        for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3) {
            const float my = (mesh.vertices[mesh.indices[i]].pos[1] + mesh.vertices[mesh.indices[i + 1]].pos[1] +
                              mesh.vertices[mesh.indices[i + 2]].pos[1]) / 3.0f;
            const float mz = (mesh.vertices[mesh.indices[i]].pos[2] + mesh.vertices[mesh.indices[i + 1]].pos[2] +
                              mesh.vertices[mesh.indices[i + 2]].pos[2]) / 3.0f;
            const u32 a0 = mesh.vertices[mesh.indices[i]].color >> 24;
            const u32 a1 = mesh.vertices[mesh.indices[i + 1]].color >> 24;
            const u32 a2 = mesh.vertices[mesh.indices[i + 2]].color >> 24;
            if (mz < -0.5f && my > 0.75f) { // sloped windshield reflection: uniform glass alpha (219), never 255
                ++ws_tris;
                CHECK(a0 == 219 && a1 == 219 && a2 == 219);
            } else if (mz > 1.49f && mz < 1.498f) { // inner parallel shell: full alpha (255) from outer shell
                ++shell_tris;
                CHECK(a0 == 255 && a1 == 255 && a2 == 255);
            }
        }
    }
    CHECK(ws_tris == 2);
    CHECK(shell_tris == 2);
}

TEST(gtm1_animated_nodes_synthetic) {
    Bytes data = make_animated_gtm1();
    gtm1::Gtm1 g = gtm1::Gtm1::parse(data);
    CHECK(g.animators.size() == 3);
    if (g.animators.size() != 3) return;
    CHECK(g.animators[0].type == 3 && g.animators[0].speed == 90 && g.animators[0].targets == std::vector<u32>{0xA2});
    CHECK(g.animators[2].type == 5 && g.animators[2].first == 0 && g.animators[2].end == 2);
    CHECK(g.animated_nodes() == (std::vector<u32>{0, 1}));
    // Without Options::animated the nodes are built as stored (rotation 0, phase 0: chunk 0).
    CHECK(gtm1::build_model(g, {}).meshes.size() == 2);

    gtm1::AnimatedNodes an;
    gtm1::Options o;
    o.animated = &an;
    CHECK(gtm1::build_model(g, o).meshes.empty()); // both nodes move
    CHECK(an.nodes() == (std::vector<u32>{0, 1}) && an.part_count() == 2);
    auto vertex = [](const std::vector<scene::Mesh>& ms, size_t mesh, size_t v) {
        const float* p = ms[mesh].vertices[v].pos;
        return std::array<float, 3>{p[0], p[1], p[2]};
    };
    std::vector<scene::Mesh> a = an.meshes(); // reset: angle 0, phase 0, chunk 0
    CHECK(a.size() == 2 && a[0].vertices.size() == 4 && a[1].vertices.size() == 4);
    if (a.size() != 2) return;
    CHECK((vertex(a, 0, 1) == std::array<float, 3>{1, 0, 0}) && (vertex(a, 1, 1) == std::array<float, 3>{1, 0, 0}));

    an.update(1.0f); // 90 deg, phase 0.5 -> chunk 1; flip-book 1 -> chunk 1
    CHECK(an.operands().at(0xB5) == 1);
    std::vector<scene::Mesh> b = an.meshes();
    CHECK(b.size() == 2);
    if (b.size() != 2) return;
    std::array<float, 3> r = vertex(b, 0, 1); // (11, 0, 0) turned 90 degrees about Y
    CHECK(std::fabs(r[0]) < 1e-4f && std::fabs(r[1]) < 1e-6f && std::fabs(std::fabs(r[2]) - 11.0f) < 1e-4f);
    CHECK((vertex(b, 1, 1) == std::array<float, 3>{11, 0, 0}));

    an.update(0.6f); // flip-book phase 1.6 rounds to 2: wrapped back to chunk 0
    CHECK(an.operands().at(0xB5) == 0);
    an.reset();
    CHECK(an.operands().at(0xB5) == 0 && (vertex(an.meshes(), 0, 1) == std::array<float, 3>{1, 0, 0}));
}

TEST(vif_parse_and_unpack) {
    Bytes b = make_packet();
    std::vector<ps2::VifCommand> cmds = ps2::parse_vif(b);
    CHECK(cmds.size() >= 5);
    CHECK(cmds[0].is_unpack());
    ps2::VifUnpack u = cmds[1].unpack();
    CHECK(u.vn == 2 && u.vl == 0 && u.count == 4 && u.addr == 0 && u.usn && u.flg && !u.masked);
    auto f = ps2::unpack_floats(u);
    CHECK(f[3][0] == 1.0f && f[3][1] == 1.0f);
    CHECK(cmds[4].unpack().masked);
    ps2::GifTag t = ps2::GifTag::decode(cmds[0].payload);
    CHECK(t.nloop == 4 && t.eop && t.pre && t.nreg == 3);
    CHECK(t.reg(0) == ps2::kGifSt && t.reg(1) == ps2::kGifRgbaq && t.reg(2) == ps2::kGifXyzf2);
    ps2::Prim p = ps2::Prim::decode(t.prim);
    CHECK(p.type == 4 && p.iip && p.tme && p.fge && p.abe);
}

TEST(vif_signed_8bit) {
    Bytes b;
    put32(b, 0x6E02C000 & ~0x4000u); // V4-8 signed, num=2
    for (int v : {0x80, 0x7F, 0xFF, 0x00, 1, 2, 3, 4}) b.push_back(u8(v));
    auto cmds = ps2::parse_vif(b);
    auto w = ps2::unpack_words(cmds[0].unpack());
    CHECK(s32(w[0][0]) == -128 && w[0][1] == 127 && s32(w[0][2]) == -1 && w[1][3] == 4);
}

// The quad with vertex colors (V4-8 at 0x80: red 0x80, `green`, blue 0x40, `alpha`) and the GIF
// tag's PRIM word `prim` (0x7C textured, 0x2C untextured).
Bytes make_coloured_packet(u32 prim, u8 green = 0x60, u8 alpha = 0x80) {
    Bytes b = make_packet();
    const u32 tag1 = 0x30004000u | (prim << 15); // NREG 3, PRE, PRIM
    for (int i = 0; i < 4; ++i) b[8 + size_t(i)] = u8(tag1 >> (8 * i));
    put32(b, 0x6E04C080); // after the padding (VIF no-ops): V4-8 num=4 @0x80, colours
    for (int i = 0; i < 4; ++i) b.push_back(0x80), b.push_back(green), b.push_back(0x40), b.push_back(alpha);
    while (b.size() % 16) put32(b, 0);
    return b;
}

// A GS vertex colour is 0x80 = full as a factor: a texture's MODULATE, or the VU's lighting and
// reflection maths. A pre-lit chunk (kind 0) passes it straight through, and an untextured
// primitive then shows it as it is (the licence course line's mid-grey dashes). Alpha, a blend
// weight, is 0x80 = full either way.
TEST(gtm1_untextured_colours_as_the_gs_shows_them) {
    auto colour = [](u32 prim, u8 kind) -> u32 {
        scene::Model m = gtm1::decode_gtm1(make_gtm1(make_coloured_packet(prim), kind));
        return m.meshes.empty() || m.meshes[0].vertices.empty() ? 0 : m.meshes[0].vertices[0].color;
    };
    auto rgb_is = [](u32 c, u32 r, u32 g, u32 b) { return (c & 0xFF) == r && ((c >> 8) & 0xFF) == g && ((c >> 16) & 0xFF) == b; };
    const u32 prelit_textured = colour(0x7C, 0), prelit_untextured = colour(0x2C, 0), lit_untextured = colour(0x2C, 1);
    CHECK(rgb_is(prelit_textured, 255, 191, 128));
    CHECK(rgb_is(prelit_untextured, 128, 96, 64));
    CHECK(rgb_is(lit_untextured, 255, 191, 128));
    CHECK((prelit_textured >> 24) == 255 && (prelit_untextured >> 24) == 255 && (lit_untextured >> 24) == 255);
}

// Past 0x80 a factor brightens (the GS: texel x colour >> 7, up to 255/128): the packet keeps the
// GS bytes and kVertexColor2x, for the renderer to scale. An untextured pre-lit packet, shown as
// it is, keeps its bytes without the flag.
TEST(gtm1_colour_factors_past_0x80) {
    auto decode = [](u32 prim, u8 kind) {
        return gtm1::decode_gtm1(make_gtm1(make_coloured_packet(prim, 0xFF), kind));
    };
    auto check = [](const scene::Model& m, bool flagged) {
        CHECK(!m.meshes.empty() && !m.meshes[0].vertices.empty() && !m.meshes[0].primitives.empty());
        if (m.meshes.empty() || m.meshes[0].vertices.empty() || m.meshes[0].primitives.empty()) return;
        const u32 c = m.meshes[0].vertices[0].color;
        CHECK((c & 0xFFFFFFu) == (0x80u | 0xFFu << 8 | 0x40u << 16) && (c >> 24) == 255);
        CHECK(((m.meshes[0].primitives[0].flags & scene::kVertexColor2x) != 0) == flagged);
    };
    check(decode(0x7C, 0), true);  // pre-lit, textured: MODULATE
    check(decode(0x2C, 1), true);  // a factor of the VU's maths
    check(decode(0x2C, 0), false); // pre-lit, untextured: shown as it is
}

// The default alpha test (GREATER 0x20) on an opaque pre-lit packet without a texture, by its vertex
// alpha: at 0x20 or less the GS draws nothing of it.
TEST(gtm1_untextured_alpha_test) {
    gtm1::Options o;
    o.gs_state = true;
    auto tested = [&](u32 prim, u8 alpha) {
        const scene::Model m = gtm1::decode_gtm1(make_gtm1(make_coloured_packet(prim, 0x60, alpha), 0), o);
        CHECK(m.meshes.size() == 1 && m.meshes[0].primitives.size() == 1);
        if (m.meshes.empty() || m.meshes[0].primitives.empty()) return false;
        const scene::Primitive& p = m.meshes[0].primitives[0];
        if (!(p.flags & scene::kAlphaTest)) return false;
        const float a = float(m.meshes[0].vertices[0].color >> 24) / 255.0f;
        CHECK(a <= p.alpha_ref); // (the renderer discards it)
        return true;
    };
    CHECK(tested(0x2C, 0));
    CHECK(tested(0x2C, 0x20));
    CHECK(!tested(0x2C, 0x21)); // solid: nothing can fail
    CHECK(!tested(0x2C, 0x80));
    CHECK(!tested(0x6C, 0)); // blended (ABE): as before
}

TEST(gtm1_synthetic_model) {
    Bytes g = make_gtm1();
    scene::Model m = gtm1::decode_gtm1(g);
    CHECK(m.meshes.size() == 1);
    if (m.meshes.empty()) return;
    const scene::Mesh& mesh = m.meshes[0];
    CHECK(mesh.vertices.size() == 4);
    CHECK(mesh.indices.size() == 6);
    CHECK(mesh.primitives.size() == 1 && mesh.primitives[0].texture == -1);
    // Counter-clockwise when seen from +Z, matching the +Z normals.
    const float* a = mesh.vertices[mesh.indices[0]].pos;
    const float* b = mesh.vertices[mesh.indices[1]].pos;
    const float* c = mesh.vertices[mesh.indices[2]].pos;
    float cross_z = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    CHECK(cross_z > 0);
    CHECK(m.bounds_max[0] == 1.0f && m.bounds_max[1] == 1.0f);
}

// A draw mirrored by its matrix (op 0x12, x scaled by -1, as some cars draw their right side's parts from the left's):
// its triangles in the other order, so that they still face as their normals; scaled by -1 twice, as written.
TEST(gtm1_mirrored_draw_winding) {
    auto facing = [](float sx, float sy) {
        Bytes g = make_gtm1();
        // node 0: 12 sx sy 1 | 04 00 | 00 (exactly the 16 bytes before the chunk)
        g[0x50] = 0x12;
        const float s[3] = {sx, sy, 1};
        std::memcpy(&g[0x51], s, 12);
        g[0x5D] = 0x04, g[0x5E] = 0x00, g[0x5F] = 0x00;
        const scene::Model m = gtm1::decode_gtm1(g);
        int with = 0, against = 0;
        for (const scene::Mesh& mesh : m.meshes)
            for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                const scene::Vertex &a = mesh.vertices[mesh.indices[i]], &b = mesh.vertices[mesh.indices[i + 1]],
                                    &c = mesh.vertices[mesh.indices[i + 2]];
                const float cross_z = (b.pos[0] - a.pos[0]) * (c.pos[1] - a.pos[1]) - (b.pos[1] - a.pos[1]) * (c.pos[0] - a.pos[0]);
                (cross_z * a.normal[2] > 0 ? with : against) += 1;
            }
        return std::make_pair(with, against);
    };
    CHECK(facing(1, 1) == std::make_pair(2, 0));
    CHECK(facing(-1, 1) == std::make_pair(2, 0));
    CHECK(facing(-1, -1) == std::make_pair(2, 0));
}

// A texture set whose data is not a Tex1 (zeros: courses/EU/L_apricot1's slot 23) is a set without
// textures, as the game sets it up: the model loads and its textured packet is not drawn (the game
// draws it with whatever texture the GS still holds); an untextured packet still is. An offset past
// the model is still an error.
TEST(gtm1_texture_set_not_tex1) {
    auto with_set = [](u32 set_offset, u8 mat) {
        Bytes g = make_gtm1();
        auto set32 = [&](size_t o, u32 v) { for (int i = 0; i < 4; ++i) g[o + i] = u8(v >> (8 * i)); };
        g[0x60 + 0x16] = mat; // the packet's mat: 1 = the set's first texture, 0 = none
        u32 tab = u32(g.size());
        g.resize(tab + 0x10 + 0x80, 0); // the set table, then a zeroed 0x80-byte set
        g[0x16] = 1;
        set32(0x2C, tab);
        set32(tab, set_offset ? set_offset : tab + 0x10);
        return g;
    };
    auto primitives = [](const scene::Model& m) {
        size_t n = 0;
        for (const scene::Mesh& mesh : m.meshes) n += mesh.primitives.size();
        return n;
    };
    Bytes g = with_set(0, 1);
    gtm1::Gtm1 parsed = gtm1::Gtm1::parse(g);
    CHECK(parsed.texsets.size() == 1);
    scene::Model m = gtm1::decode_gtm1(g);
    CHECK(m.textures.empty() && primitives(m) == 0);
    CHECK(primitives(gtm1::decode_gtm1(with_set(0, 0))) == 1);
    bool threw = false;
    try {
        gtm1::Gtm1::parse(with_set(0x10000, 1));
    } catch (const FormatError&) {
        threw = true;
    }
    CHECK(threw);
}

// Every flag any primitive of `m` has.
static u32 flags_of(const scene::Model& m) {
    u32 f = 0;
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) f |= p.flags;
    return f;
}

// gtm1::Options::carry_state: the game's whole-model draw sets the default state once and runs
// the nodes in order, so a state-only node 0 applies to node 1's draw.
TEST(gtm1_state_carried_between_nodes) {
    Bytes g = make_gtm1_state_node(kLineStateOps);
    gtm1::Options o;
    o.gs_state = true;
    o.frame_alpha = true;
    const u32 line_state = scene::kDoubleSided | scene::kNoDepthWrite | scene::kKeepAlpha;
    scene::Model fresh = gtm1::decode_gtm1(g, o);
    CHECK(fresh.meshes.size() == 1); // node 0 draws nothing
    CHECK((flags_of(fresh) & line_state) == 0); // every node from the default state
    o.carry_state = true;
    scene::Model carried = gtm1::decode_gtm1(g, o);
    CHECK(carried.meshes.size() == 1 && carried.meshes[0].name == "node1");
    CHECK((flags_of(carried) & line_state) == line_state);
    o.node = 1; // a node picked alone still starts from what the nodes before it left
    CHECK((flags_of(gtm1::decode_gtm1(g, o)) & line_state) == line_state);
    o.node = -1;
    // Ops that turn the state back on in node 0 leave the default.
    Bytes back = make_gtm1_state_node({0x2E, 0x25, 0x2D, 0x26});
    CHECK((flags_of(gtm1::decode_gtm1(back, o)) & line_state) == 0);
    // A called node (op 02) starts from the default state, as the game's call does.
    gtm1::Gtm1 parsed = gtm1::Gtm1::parse(g);
    gtm1::Draw state;
    CHECK(parsed.run(0, {}, &state).empty());
    CHECK(!state.cull && !state.depth_write && state.fb_mask == 0xFF000000u);
    std::vector<gtm1::Draw> draws = parsed.run(1, {}, &state);
    CHECK(draws.size() == 1 && !draws[0].cull && !draws[0].depth_write);
    CHECK(parsed.run(1).size() == 1 && parsed.run(1)[0].cull);
}

// gtm1::Options::program_cull: culling off (op 0x2E) gives kDoubleSided without the rest of gs_state.
TEST(gtm1_program_cull) {
    Bytes g = make_gtm1_state_node({0x2E, 0x25});
    gtm1::Options o;
    o.carry_state = true;
    CHECK((flags_of(gtm1::decode_gtm1(g, o)) & scene::kDoubleSided) == 0); // the default: culled
    o.program_cull = true;
    const u32 f = flags_of(gtm1::decode_gtm1(g, o));
    CHECK((f & scene::kDoubleSided) != 0);
    CHECK((f & scene::kNoDepthWrite) == 0); // ZMSK (op 0x25) is gs_state's
    // Culling back on (op 0x2D) before the draw: culled.
    CHECK((flags_of(gtm1::decode_gtm1(make_gtm1_state_node({0x2E, 0x2D}), o)) & scene::kDoubleSided) == 0);
}

// A blended draw whose failing texels write no depth (AFAIL RGB_ONLY): GREATER 0x7F, 2F 03.
TEST(gtm1_soft_cutout_ref) {
    const auto draw = [](const Bytes& ops) {
        gtm1::Draw state;
        const Bytes g = make_gtm1_state_node(ops);
        const gtm1::Gtm1 parsed = gtm1::Gtm1::parse(g);
        parsed.run(0, {}, &state);
        return parsed.run(1, {}, &state).at(0);
    };
    const gtm1::Draw soft = draw({0x1C, 0x06, 0x7F, 0x2F, 0x03});
    const float ref = gtm1::soft_cutout_ref(soft, 0);
    CHECK(ref > 127.0f / 128.0f && ref < 1.0f); // only 0x80 passes
    CHECK(gtm1::soft_cutout_ref(soft, 255) < 0); // a solid picture: nothing fails
    CHECK(gtm1::soft_cutout_ref(draw({0x1C, 0x06, 0x7F}), 0) < 0);                   // AFAIL KEEP
    CHECK(gtm1::soft_cutout_ref(draw({0x1C, 0x06, 0x7F, 0x2F, 0x03, 0x1B}), 0) < 0); // the test off
    CHECK(gtm1::soft_cutout_ref(draw({0x1C, 0x06, 0x7F, 0x2F, 0x03, 0x25}), 0) < 0); // no depth writes at all
}

// gtm1::Options::node_fog: op 0x21 sets the GS fog colour for the draws after it, op 0x22 keeps the
// one in force and op 0x23 puts the kept one back (the one the node was entered with until op 0x22).
TEST(gtm1_node_fog_colour) {
    // 21 <0x112233>, draw, 23, draw, 21 <0>, 22, 21 <0x445566>, 23, draw, end.
    const Bytes program = {0x21, 0x33, 0x22, 0x11, 0x00, 0x04, 0x00, 0x23, 0x04, 0x00, 0x21, 0x00, 0x00, 0x00, 0x00,
                           0x22, 0x21, 0x66, 0x55, 0x44, 0x00, 0x23, 0x04, 0x00, 0x00};
    Bytes g = make_gtm1();
    Bytes body(g.begin() + 0x60, g.end()); // the chunk and its packet
    g.resize(0x50);
    g.insert(g.end(), program.begin(), program.end());
    while (g.size() % 16) g.push_back(0);
    const u32 chunk_at = u32(g.size());
    for (int i = 0; i < 4; ++i) g[0x44 + size_t(i)] = u8(chunk_at >> (8 * i));
    g.insert(g.end(), body.begin(), body.end());
    std::vector<gtm1::Draw> draws = gtm1::Gtm1::parse(g).run(0);
    CHECK(draws.size() == 3);
    CHECK(draws[0].fog_rgb && *draws[0].fog_rgb == 0x112233u);
    CHECK(!draws[1].fog_rgb); // put back: the scene's
    CHECK(draws[2].fog_rgb && *draws[2].fog_rgb == 0u);
    gtm1::Options o;
    auto fogs = [&](const scene::Model& m) {
        std::vector<std::array<float, 4>> f;
        for (const scene::Mesh& mesh : m.meshes)
            for (const scene::Primitive& p : mesh.primitives) f.push_back({p.fog_own ? 1.0f : 0.0f, p.fog_rgb[0], p.fog_rgb[1], p.fog_rgb[2]});
        return f;
    };
    for (const auto& f : fogs(gtm1::decode_gtm1(g, o))) CHECK(f[0] == 0); // off: the scene's everywhere
    o.node_fog = true;
    const auto f = fogs(gtm1::decode_gtm1(g, o));
    CHECK(f.size() == 3);
    CHECK(f[0][0] == 1 && std::fabs(f[0][1] - 0x33 / 255.0f) < 1e-6f && std::fabs(f[0][3] - 0x11 / 255.0f) < 1e-6f);
    CHECK(f[1][0] == 0 && f[2][0] == 1 && f[2][1] == 0 && f[2][2] == 0 && f[2][3] == 0);
}

// The licence course line (course slot 27, course.md "Course line"): its own model with the state of
// its node 0; none on a course file without the slot.
TEST(course_line_synthetic) {
    Bytes line = make_gtm1_state_node(kLineStateOps);
    auto course_with = [&](bool slot27) {
        Bytes f(course::kSlotCount * 4, 0);
        if (slot27) {
            u32 off = u32(f.size());
            for (int i = 0; i < 4; ++i) f[course::kSlotCourseLine * 4 + i] = u8(off >> (8 * i));
            f.insert(f.end(), line.begin(), line.end());
        }
        return f;
    };
    scene::Model none = course::course_line_model(course_with(false));
    CHECK(none.meshes.empty());
    scene::Model m = course::course_line_model(course_with(true));
    CHECK(m.meshes.size() == 1);
    size_t prims = 0;
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            ++prims;
            CHECK((p.flags & (scene::kDoubleSided | scene::kNoDepthWrite | scene::kKeepAlpha)) ==
                  (scene::kDoubleSided | scene::kNoDepthWrite | scene::kKeepAlpha));
        }
    CHECK(prims == 1);
    // The merged course model keeps it unless asked not to.
    course::CourseModelOptions o;
    o.textures = false;
    CHECK(course::build_course_model(course_with(true), o).meshes.size() == 1);
    o.course_line = false;
    CHECK(course::build_course_model(course_with(true), o).meshes.empty());
}

TEST(car_model_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Bytes data = disc->volume().read(*disc->volume().find("cars/day/am0006"));
    CHECK(CarFile::is_car(data));
    for (int lod = 0; lod < 3; ++lod) {
        CarModelOptions o;
        o.lod = lod;
        scene::Model m = load_car_model(data, o, "am0006");
        CHECK(!m.meshes.empty() && m.meshes[0].name == "body");
        CHECK(!m.textures.empty());
        // A car is roughly 4-5 m long, 1.2-1.4 m tall, 1.7-2.1 m wide.
        float len = m.bounds_max[2] - m.bounds_min[2];
        CHECK(len > 3.5f && len < 5.5f);
        CHECK(m.bounds_max[1] > 1.0f && m.bounds_max[1] < 1.6f);
        bool textured = false;
        for (const scene::Primitive& p : m.meshes[0].primitives) textured |= p.texture >= 0;
        CHECK(textured);
    }
    CarModelOptions o;
    o.wheels = false;
    scene::Model lod0 = load_car_model(data, o);
    size_t tris = lod0.meshes[0].indices.size() / 3;
    CHECK(tris > 2000 && tris < 6000);
}

// GT3 samples car textures from their full-size images (every car texture's TEX1 has MXL 0): no
// mips blend a packed picture with its neighbours, as the 787B's far windshield took the orange
// paint around it (issue 418). Course scenery keeps its mips.
TEST(car_textures_without_mips_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = disc->volume().find("cars/eve/ma0095");
    if (!e) SKIP("no 787B on this disc");
    const Bytes data = disc->volume().read(*e);
    for (int lod = 0; lod < 3; ++lod) {
        CarModelOptions o;
        o.lod = lod;
        o.wheels = false;
        scene::Model m = load_car_model(data, o, "ma0095");
        CHECK(!m.textures.empty());
        for (const scene::Texture& t : m.textures) CHECK(t.no_mips);
    }
    const Volume::Entry* c = disc->volume().find("courses/US/midfield");
    if (!c) c = disc->volume().find("courses/midfield"); // (NTSC-J)
    if (!c) return;
    course::CourseModelOptions co;
    co.backdrop = co.course_line = false;
    scene::Model course = course::build_course_model(disc->volume().read(*c), co, "midfield");
    CHECK(!course.textures.empty());
    for (const scene::Texture& t : course.textures) CHECK(!t.no_mips);
}

// As the later builds' pod lamps: node 0 = op 0x06 callback id 8 with two branches, chunk 0 or chunk 1, meeting again past
// them (the out-of-range jump past the table); node 1 = a plain draw of chunk 0.
Bytes make_branch_callback_gtm1() {
    Bytes g = make_callback_gtm1();
    std::fill(g.begin() + 0xA0, g.begin() + 0xB4, u8(0));
    // A0: 06 u16 8, n 2, rel AA, rel AF | A8: 08 -> B2 | AA: 05 u16 0, 08 -> B2 | AF: 05 u16 1 | B2: 00
    const u8 p0[] = {0x06, 8, 0, 2, 6, 0, 9, 0, 0x08, 9, 0x05, 0, 0, 0x08, 4, 0x05, 1, 0, 0x00};
    std::memcpy(&g[0xA0], p0, sizeof(p0));
    return g;
}

TEST(gtm1_car_callback_branches_synthetic) {
    Bytes data = make_branch_callback_gtm1();
    gtm1::Gtm1 g = gtm1::Gtm1::parse(data);
    auto x1 = [](const scene::Mesh& m) { return m.vertices.size() > 1 ? m.vertices[1].pos[0] : -1.0f; };
    // The values pick the branch: 0 chunk 0, 1 chunk 1 (x + 10), out of range nothing.
    gtm1::CarCallback v = gtm1::kCarCallbackDefaults;
    gtm1::Options o;
    o.run.callback = &v;
    auto node0 = [&](int branch) {
        v.branch[8] = branch;
        scene::Model m = gtm1::build_model(g, o);
        return m.meshes.size() == 2 ? x1(m.meshes[0]) : m.meshes.size() == 1 ? 0.0f : -1.0f;
    };
    CHECK(node0(0) == 1 && node0(1) == 11 && node0(2) == 0);
    // Every branch with Options::morphs: both draws left out, each under its branch, drawn as the values pick.
    gtm1::MorphDraws md;
    o.morphs = &md;
    o.run.every_branch = true;
    v.branch[8] = 0;
    scene::Model m = gtm1::build_model(g, o);
    CHECK(m.meshes.size() == 1 && m.meshes[0].name == "node1");
    CHECK(md.size() == 2 && md.ids().empty() && md.branch_ids() == std::vector<int>{8});
    auto drawn = [&](int branch) {
        gtm1::CarCallback w = gtm1::kCarCallbackDefaults;
        w.branch[8] = branch;
        std::vector<scene::Mesh> ms = md.meshes(w);
        return ms.size() == 1 && ms[0].vertices.size() == 4 ? x1(ms[0]) : ms.empty() ? 0.0f : -1.0f;
    };
    CHECK(drawn(0) == 1 && drawn(1) == 11 && drawn(2) == 0);
}

// The cars whose node programs morph parts by the car's callback (op 0x06 ids 1-5, op 0x35): the rally
// cars' mud flaps and two race cars' aerials (ids 1-4, the wheels' pendulums), the formula cars'
// driver's arms and steering wheel (id 5).
TEST(car_morph_draws_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume& vol = disc->volume();
    std::map<std::string, std::vector<int>> found; // model -> LOD 0's callback ids
    std::map<std::string, size_t> draws;
    size_t cars = 0;
    for (const Volume::Entry& e : vol.entries()) {
        if (e.path.rfind("cars/day/", 0) != 0 || e.size == 0) continue;
        std::optional<Bytes> data = vol.read(e);
        ++cars;
        std::vector<gtm1::MorphDraws> morphs;
        CarModelOptions o;
        o.lod = 0;
        o.wheels = false;
        o.morphs = &morphs;
        scene::Model m = load_car_model(*data, o);
        if (morphs.empty()) continue;
        std::string id = e.path.substr(e.path.rfind('/') + 1);
        found[id] = morphs[0].ids();
        draws[id] = morphs[0].size();
        // The parts move with their value, and the body leaves them out.
        gtm1::CarCallback lo = gtm1::kCarCallbackDefaults, hi = lo;
        for (int i = 1; i <= 5; ++i) lo.phase[size_t(i)] = 0, hi.phase[size_t(i)] = 1;
        std::vector<scene::Mesh> a = morphs[0].meshes(lo), b = morphs[0].meshes(hi);
        bool moved = a.size() == 1 && b.size() == 1 && a[0].vertices.size() == b[0].vertices.size();
        float most = 0;
        for (size_t i = 0; moved && i < a[0].vertices.size(); ++i)
            for (int k = 0; k < 3; ++k) most = std::max(most, std::fabs(a[0].vertices[i].pos[k] - b[0].vertices[i].pos[k]));
        std::printf("  %s: %zu morph draws, ids", id.c_str(), draws[id]);
        for (int i : found[id]) std::printf(" %d", i);
        std::printf(", parts move %.3f m\n", most);
        CHECK(moved && most > 0.01f && most < 1.0f);
        CarModelOptions s;
        s.lod = 0;
        s.wheels = false;
        size_t with = load_car_model(*data, s).meshes[0].indices.size(), without = m.meshes[0].indices.size();
        CHECK(without < with);
    }
    CHECK(cars == 286);
    const std::map<std::string, std::vector<int>> expect = {
        {"la0008", {4}},          {"la0011", {3, 4}}, {"ma0095", {1, 2}}, {"ma0099", {3, 4}},
        {"ml0003", {5}},          {"pd0010", {5}},    {"ty0032", {1, 2, 3, 4}},
    };
    CHECK(found == expect);
    CHECK(draws["ty0032"] == 4 && draws["la0011"] == 2 && draws["ml0003"] == 1); // (LOD 1 has as many)
}

// Issue 379: the RX-8's (ma0100) brake branch draws its round lamps' glow, a red ring on black, with
// GS ALPHA 0x48 (Cs*As + Cd). It adds to the lens under it; blended over it, the black covered the lens.
TEST(car_brake_lamp_glow_adds_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = disc->volume().find("cars/day/ma0100");
    CHECK(e != nullptr);
    if (!e) return;
    const Bytes data = disc->volume().read(*e);
    auto added = [&](bool brake) {
        CarModelOptions o;
        o.lod = 0;
        o.wheels = false;
        o.brake = brake;
        size_t n = 0;
        for (const scene::Mesh& mesh : load_car_model(data, o).meshes)
            for (const scene::Primitive& p : mesh.primitives)
                if ((p.flags & scene::kAdditive) && !(p.flags & scene::kEnvironmentMap) && p.texture >= 0) {
                    CHECK(!(p.flags & scene::kAlphaBlend));
                    ++n;
                }
        return n;
    };
    size_t off = added(false), on = added(true);
    std::printf("  ma0100: %zu added textured passes, %zu braking\n", off, on);
    CHECK(on == off + 2); // the glow of each of the two lamp chunks the brake branch adds
}

TEST(wheel_model_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    for (const char* id : {"wheel/am0006", "wheel/enw001_s", "wheel/not_exist"}) {
        Bytes data = disc->volume().read(*disc->volume().find(id));
        CHECK(WheelFile::is_wheel(data));
        scene::Model m = load_wheel_model(data);
        CHECK(!m.meshes.empty());
        // Unit-scale rim: radius about 1.
        CHECK(m.bounds_max[1] > 0.8f && m.bounds_max[1] < 1.5f);
    }
}

// The rim's runtime texture slot holds the rim image (texture table entry 1, issue 159): on the
// Miata LS the current set's first texture is a dark copy under another palette, a flat disc.
TEST(wheel_rim_image_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Bytes data = disc->volume().read(*disc->volume().find("wheel/ma2096"));
    const gtm1::Gtm1 g = gtm1::Gtm1::parse(WheelFile::parse(data).gtm1);
    CHECK(!g.texset_tables.empty() && g.texset_tables[0].size() > 1);
    if (g.texset_tables.empty() || g.texset_tables[0].size() <= 1) return;
    std::vector<scene::Texture> image;
    gtm1::decode_texture_set(g.data.subspan(g.texsets[g.texset_tables[0][1]]), image, "");
    CHECK(!image.empty());
    if (image.empty()) return;
    auto shows_image = [&](int runtime_set) {
        gtm1::Options o;
        o.runtime_set = runtime_set;
        const scene::Model m = load_wheel_model(data, o);
        for (const scene::Mesh& mesh : m.meshes)
            for (const scene::Primitive& p : mesh.primitives)
                if (p.texture >= 0 && m.textures[size_t(p.texture)].rgba == image[0].rgba) return true;
        return false;
    };
    CHECK(shows_image(1));
    CHECK(!shows_image(-1));
}

TEST(car_paint_variants_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Bytes data = disc->volume().read(*disc->volume().find("cars/day/am0006"));
    CarFile f = CarFile::parse(data);
    gtm1::Gtm1 g = gtm1::Gtm1::parse(f.body);
    CHECK(g.texsets.size() == 4);
    ByteSpan set0 = f.body.subspan(g.texsets[0]);
    std::vector<gtm1::PaintVariant> v = gtm1::paint_variants(set0);
    CHECK(v.size() == 7); // seven colours in database/carcolor.db for am0006
    if (v.size() < 7) return;
    // Texture 19 (512x128 side panel) is painted: British Racing Green by default (TEX0.CSA honoured),
    // Braemar Blue for colour 3.
    auto mean = [](const scene::Texture& t) {
        double s[3] = {0, 0, 0};
        for (u32 p : t.rgba) for (int k = 0; k < 3; ++k) s[k] += (p >> (8 * k)) & 0xFF;
        for (double& x : s) x /= double(t.rgba.size());
        return std::array<double, 3>{s[0], s[1], s[2]};
    };
    std::vector<scene::Texture> t0, t3;
    gtm1::decode_texture_set(set0, t0, "", 0);
    gtm1::decode_texture_set(set0, t3, "", 3);
    CHECK(t0.size() == 43 && t3.size() == 43);
    auto g0 = mean(t0[19]), b3 = mean(t3[19]);
    CHECK(g0[1] > g0[0] + 5 && g0[1] > g0[2]); // green
    CHECK(b3[2] > b3[0] + 10);                   // blue
}

TEST(car_alpha_test_and_reflection_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Bytes data = disc->volume().read(*disc->volume().find("cars/day/ni0137")); // R34 GT-R V-spec
    CarModelOptions o;
    o.wheels = false;
    scene::Model m = load_car_model(data, o, "ni0137");
    CHECK(!m.meshes.empty());
    if (m.meshes.empty()) return;
    // The body's side panels are alpha-tested (wheel-arch cut-outs) and the reflection passes
    // become additive environment layers weighted by the alpha the passes under them left.
    size_t cut = 0, per_pixel = 0;
    const scene::Mesh& body = m.meshes[0];
    for (const scene::Primitive& p : body.primitives) {
        if (p.flags & scene::kAlphaTest) {
            ++cut;
            CHECK(p.texture >= 0);
            if (p.texture >= 0)
                for (u32 c : m.textures[size_t(p.texture)].rgba) CHECK((c >> 24) == 0 || (c >> 24) == 255);
        }
        u32 want = scene::kAdditive | scene::kEnvironmentMap | scene::kUnlit | scene::kNoDepthWrite;
        // Reflection triangles over one textured pass carry that texture: its alpha is the reflectivity.
        if ((p.flags & want) == want && p.texture >= 0) ++per_pixel;
    }
    CHECK(cut > 0);
    CHECK(per_pixel > 0);
}

// Issue 368. A cut-out copy of a texture the game samples point-filtered: the cut texels take their
// nearest kept texels' mean colour, ring by ring, so filtering never brings in the hidden key
// colour; alpha stays as cut.
TEST(gtm1_cut_texels_take_their_kept_neighbours_colour) {
    auto texel = [](u32 r, u32 g, u32 b, u32 a) { return r | g << 8 | b << 16 | a << 24; };
    const u32 key = texel(255, 0, 0, 0);
    scene::Texture row;
    row.width = 5, row.height = 1, row.clamp_u = row.clamp_v = true;
    row.rgba = {texel(0, 0, 0, 255), key, key, key, texel(200, 100, 50, 255)};
    gtm1::colour_cut_texels(row);
    CHECK(row.rgba[1] == texel(0, 0, 0, 0));
    CHECK(row.rgba[2] == texel(100, 50, 25, 0)); // the second ring: the mean of the first
    CHECK(row.rgba[3] == texel(200, 100, 50, 0));
    CHECK(row.rgba[0] == texel(0, 0, 0, 255) && row.rgba[4] == texel(200, 100, 50, 255));
    // A repeating texture's edges meet: the left texel takes the right edge's colour too.
    scene::Texture wrap = row;
    wrap.clamp_u = false;
    wrap.rgba = {key, texel(10, 20, 30, 255), key, key};
    wrap.width = 4;
    gtm1::colour_cut_texels(wrap);
    CHECK(wrap.rgba[0] == texel(10, 20, 30, 0) && wrap.rgba[3] == texel(10, 20, 30, 0));
    // Unless no face repeats it there (issue 409): the edge texel takes only what is inside.
    scene::Texture across = wrap, inside = wrap;
    across.rgba = inside.rgba = {key, texel(10, 20, 30, 255), key, texel(50, 60, 70, 255)};
    gtm1::colour_cut_texels(across, true, false);
    gtm1::colour_cut_texels(inside, false, false);
    CHECK(across.rgba[0] == texel(30, 40, 50, 0));
    CHECK(inside.rgba[0] == texel(10, 20, 30, 0));
    // Nothing kept: nothing to take a colour from.
    scene::Texture empty = row;
    empty.rgba = {key, key, key, key, key};
    gtm1::colour_cut_texels(empty);
    CHECK(empty.rgba == std::vector<u32>(5, key));
}

// Primitives that never repeat their texture on an axis sample it clamped there (gtm1::mark_inside_uvs).
TEST(inside_uvs_clamp_their_axis) {
    scene::Mesh mesh;
    auto prim = [&](std::initializer_list<std::array<float, 2>> uvs, int texture = 0, u8 env_kind = 0) {
        scene::Primitive p;
        p.first_index = u32(mesh.indices.size());
        for (const std::array<float, 2>& uv : uvs) {
            scene::Vertex v;
            v.uv[0] = uv[0], v.uv[1] = uv[1];
            mesh.indices.push_back(u32(mesh.vertices.size()));
            mesh.vertices.push_back(v);
        }
        p.index_count = u32(uvs.size());
        p.texture = texture;
        p.env_kind = env_kind;
        mesh.primitives.push_back(p);
        return mesh.primitives.size() - 1;
    };
    const size_t inside = prim({{0.0059f, 0.0089f}, {0.5859f, 0.0089f}, {0.0059f, 0.9922f}}); // a packed picture
    const size_t edges = prim({{0, 0}, {1, 0}, {1, 1}});
    const size_t tiled_u = prim({{0, 0}, {2, 0}, {2, 1}});
    const size_t tiled_v = prim({{0, -0.5f}, {1, -0.5f}, {1, 1}});
    const size_t untextured = prim({{0.5f, 0.5f}, {0.6f, 0.5f}, {0.6f, 0.6f}}, -1);
    const size_t env = prim({{0.5f, 0.5f}, {0.6f, 0.5f}, {0.6f, 0.6f}}, 0, 3); // UVs made per frame
    CHECK(gtm1::mark_inside_uvs(mesh) == 4);
    auto flags = [&](size_t i) { return mesh.primitives[i].flags & (scene::kClampU | scene::kClampV); };
    CHECK(flags(inside) == (scene::kClampU | scene::kClampV));
    CHECK(flags(edges) == (scene::kClampU | scene::kClampV));
    CHECK(flags(tiled_u) == scene::kClampV);
    CHECK(flags(tiled_v) == scene::kClampU);
    CHECK(flags(untextured) == 0 && flags(env) == 0);
    // A float step past the edge is on it (the Astra Touring Car's grille, issue 409); a texel is not.
    mesh = {};
    const size_t float_step = prim({{-5.96e-8f, 0}, {0.99999988f, 0}, {0, 1.0000001f}});
    const size_t texel_out = prim({{-1.0f / 64, 0}, {1, 0}, {1, 1}});
    gtm1::mark_inside_uvs(mesh);
    CHECK(flags(float_step) == (scene::kClampU | scene::kClampV));
    CHECK(flags(texel_out) == scene::kClampV);
    // A morph's second key frame counts too: its parts blend between the two.
    mesh = {};
    const size_t morphed = prim({{0, 0}, {1, 0}, {1, 1}});
    std::vector<scene::Vertex> key1 = mesh.vertices;
    key1[1].uv[0] = 1.5f;
    gtm1::mark_inside_uvs(mesh, &key1);
    CHECK(flags(morphed) == scene::kClampV);
    // With the textures: a face that stops on a texel edge beside different texels (a picture packed
    // beside another) gets its region; one that stops inside a continuous picture, or off a texel
    // edge, does not.
    mesh = {};
    scene::Texture t;
    t.width = 8, t.height = 2;
    for (u32 y = 0; y < 2; ++y)
        for (u32 x = 0; x < 8; ++x) t.rgba.push_back(x < 6 ? 0xFF303030u : 0xFF2020C0u); // grey, then red
    const std::vector<scene::Texture> textures{t};
    const size_t beside = prim({{0, 0}, {0.75f, 0}, {0.75f, 1}});      // to texel 6: the red starts
    const size_t within = prim({{0, 0}, {0.5f, 0}, {0.5f, 1}});        // to texel 4: grey goes on
    const size_t off_edge = prim({{0, 0}, {0.7f, 0}, {0.7f, 1}});      // inside texel 5
    const size_t whole = prim({{0, 0}, {1, 0}, {1, 1}});
    gtm1::mark_inside_uvs(mesh, nullptr, &textures);
    auto region = [&](size_t i) { return std::array<float, 4>{mesh.primitives[i].uv_region[0], mesh.primitives[i].uv_region[1],
                                                              mesh.primitives[i].uv_region[2], mesh.primitives[i].uv_region[3]}; };
    CHECK((region(beside) == std::array<float, 4>{0, 0, 0.75f, 0}));
    CHECK((region(within) == std::array<float, 4>{0, 0, 0, 0}));
    CHECK((region(off_edge) == std::array<float, 4>{0, 0, 0, 0}));
    CHECK((region(whole) == std::array<float, 4>{0, 0, 0, 0}));
    // An edge within a float step of the texture's border is stored exactly on it (0 or 1), where
    // region_uv never insets: 5e-5 inside the left edge, 5e-5 past or inside the bottom one.
    mesh = {};
    const size_t near_border = prim({{5e-5f, 0}, {0.75f, 0}, {0.75f, 1.00005f}});
    const size_t near_inside = prim({{5e-5f, 0.5f}, {0.75f, 0.5f}, {0.75f, 0.99995f}}); // lower half
    gtm1::mark_inside_uvs(mesh, nullptr, &textures);
    CHECK((region(near_border) == std::array<float, 4>{0, 0, 0.75f, 0}));
    CHECK((region(near_inside) == std::array<float, 4>{0, 0.5f, 0.75f, 1}));
}

// Midfield's pines share a repeating texture with other pictures and start their UVs 1.5 texels
// inside its edge; they sample it clamped, so the picture on its far side never shows as a line
// down their sides. Tiled faces keep repeating.
TEST(course_packed_pictures_sample_clamped_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = disc->volume().find("courses/US/midfield");
    if (!e) e = disc->volume().find("courses/midfield"); // (NTSC-J)
    if (!e) SKIP("no Midfield on this disc");
    course::CourseModelOptions o;
    o.backdrop = o.course_line = false;
    o.reflections = o.frame_alpha = true; // (as the race builds it)
    scene::Model m = course::build_course_model(disc->volume().read(*e), o, "midfield");
    size_t cut_outs = 0, clamped = 0, tiled = 0, tiled_marked = 0;
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            if (p.texture < 0 || p.env_kind != 0) continue;
            const scene::Texture& t = m.textures[size_t(p.texture)];
            float lo = 1, hi = 0;
            for (u32 i = p.first_index; i < p.first_index + p.index_count; ++i)
                lo = std::min(lo, mesh.vertices[mesh.indices[i]].uv[0]), hi = std::max(hi, mesh.vertices[mesh.indices[i]].uv[0]);
            if (hi > 1.0001f || lo < -1e-4f) { // (past a float step outside the edge)
                ++tiled;
                tiled_marked += (p.flags & scene::kClampU) != 0;
            } else if ((p.flags & scene::kAlphaTest) && !t.clamp_u && lo > 0.0f) {
                ++cut_outs;
                clamped += (p.flags & scene::kClampU) != 0;
            }
        }
    CHECK(cut_outs > 0 && clamped == cut_outs);
    CHECK(tiled > 0 && tiled_marked == 0);
}

// Trial Mountain's GRAN TURISMO billboards use the left three quarters of a texture whose last
// quarter holds another picture, from u = -4.5e-8: a float step outside its edge. They sample it
// clamped like faces exactly on the edge, so that picture never shows as a line down their left
// side (as the Astra Touring Car's grille, issue 409), and keep to their region on the right,
// where it starts inside the texture.
TEST(course_float_step_outside_samples_clamped_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = disc->volume().find("courses/US/trialmt");
    if (!e) e = disc->volume().find("courses/trialmt"); // (NTSC-J)
    if (!e) SKIP("no Trial Mountain on this disc");
    course::CourseModelOptions o;
    o.backdrop = o.course_line = false;
    o.reflections = o.frame_alpha = true; // (as the race builds it)
    scene::Model m = course::build_course_model(disc->volume().read(*e), o, "trialmt");
    size_t outside = 0, clamped = 0, billboards = 0, regions = 0;
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            if (p.texture < 0 || p.env_kind != 0 || (p.flags & scene::kEnvironmentMap)) continue;
            float lo = 1, hi = 0;
            for (u32 i = p.first_index; i < p.first_index + p.index_count; ++i)
                lo = std::min(lo, mesh.vertices[mesh.indices[i]].uv[0]), hi = std::max(hi, mesh.vertices[mesh.indices[i]].uv[0]);
            if (lo >= 0.0f || lo < -1e-4f || hi > 1.0001f) continue;
            ++outside;
            clamped += (p.flags & scene::kClampU) != 0;
            const scene::Texture& t = m.textures[size_t(p.texture)];
            const bool billboard = t.width == 256 && t.height == 64 && std::fabs(hi - 0.75f) < 1e-4f;
            billboards += billboard;
            // Their right edge meets the other picture inside the texture: they sample only their own part.
            regions += billboard && p.uv_region[0] == 0.0f && std::fabs(p.uv_region[2] - hi) < 1e-6f;
        }
    std::printf("  %zu faces a float step left of their texture, %zu clamped, %zu billboards\n", outside, clamped, billboards);
    CHECK(outside > 0 && clamped == outside);
    CHECK(billboards > 0 && regions == billboards);
}

// Issue 368. The Astra Touring Car's headlamp surround (point-filtered in the game) is keyed in pure
// red where the lamps show through; its cut-out copy no longer holds that red to filter in.
TEST(car_cut_outs_hide_their_key_colour_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto* e = disc->volume().find("cars/day/op0011"); // Astra Touring Car
    if (!e) SKIP("no cars/day/op0011 on this disc");
    CarModelOptions o;
    o.wheels = false;
    scene::Model m = load_car_model(disc->volume().read(*e), o, "op0011");
    const u32 red = 0x0000FFu;
    size_t point_filtered = 0, keyed = 0;
    for (const scene::Primitive& p : m.meshes.empty() ? std::vector<scene::Primitive>{} : m.meshes[0].primitives) {
        if (!(p.flags & scene::kAlphaTest) || p.texture < 0) continue;
        const scene::Texture& t = m.textures[size_t(p.texture)];
        if (!t.nearest) continue;
        ++point_filtered;
        bool kept_red = false, cut_red = false;
        for (u32 c : t.rgba) ((c >> 24) ? kept_red : cut_red) |= (c & 0xFFFFFFu) == red;
        keyed += !kept_red;
        if (!kept_red) CHECK(!cut_red);
    }
    CHECK(point_filtered > 0 && keyed > 0);
}

// Issue 409. The Astra Touring Car's grille is two mirrored halves whose UVs meet on the texture's
// right edge (u = 1) at the car's centre line. The GS never samples past that edge; repeating the
// texture there blended its left edge (the light chrome rim) into a white line down the centre of
// the grille and badge. Faces that stay inside their texture sample it clamped, on cars too, and
// the cut texels on that edge (the gaps between the bars) take their colour from inside it.
TEST(car_mirrored_halves_sample_clamped_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t models = 0;
    for (const char* path : {"cars/day/op0011", "menu/cars/op0011"}) { // Astra Touring Car: race, showroom
        const auto* e = disc->volume().find(path);
        if (!e) continue;
        ++models;
        CarModelOptions o;
        o.wheels = false;
        scene::Model m = load_car_model(disc->volume().read(*e), o, "op0011");
        CHECK(!m.meshes.empty());
        if (m.meshes.empty()) continue;
        const scene::Mesh& body = m.meshes[0];
        size_t seams = 0, clamped = 0, cut_edges = 0;
        for (const scene::Primitive& p : body.primitives) {
            if (p.texture < 0 || p.env_kind != 0 || (p.flags & scene::kEnvironmentMap)) continue;
            bool inside = true, centre_edge = false;
            for (u32 i = p.first_index; i < p.first_index + p.index_count; ++i) {
                const scene::Vertex& v = body.vertices[body.indices[i]];
                inside &= v.uv[0] >= -1e-4f && v.uv[0] <= 1.0001f; // (its UVs: 0 and 1 give or take a float step)
                centre_edge |= std::fabs(v.pos[0]) < 1e-3f && v.uv[0] > 0.9999f;
            }
            if (!inside || !centre_edge) continue;
            ++seams;
            clamped += (p.flags & scene::kClampU) != 0;
            const scene::Texture& t = m.textures[size_t(p.texture)];
            if (!t.nearest || !(p.flags & scene::kAlphaTest)) continue;
            // A cut-out copy: its cut texels coloured as they would be from inside the texture alone.
            scene::Texture inside_only = t;
            size_t edge_cuts = 0;
            for (size_t i = 0; i < inside_only.rgba.size(); ++i)
                if (!(inside_only.rgba[i] >> 24)) {
                    inside_only.rgba[i] = 0x00FF00FFu;
                    edge_cuts += i % t.width == t.width - 1;
                }
            gtm1::colour_cut_texels(inside_only, false, false);
            cut_edges += edge_cuts > 0;
            CHECK(inside_only.rgba == t.rgba);
        }
        std::printf("  %s: %zu faces meet on their texture's edge at the centre line, %zu clamped\n", path, seams, clamped);
        CHECK(seams > 0);
        CHECK(clamped == seams);
        CHECK(cut_edges > 0);
    }
    if (!models) SKIP("no op0011 on this disc");
}

namespace {

// The reflection primitives (kAdditive | kEnvironmentMap | kUnlit | kNoDepthWrite) of a model's body.
std::vector<const scene::Primitive*> reflection_prims(const scene::Model& m) {
    std::vector<const scene::Primitive*> out;
    const u32 want = scene::kAdditive | scene::kEnvironmentMap | scene::kUnlit | scene::kNoDepthWrite;
    if (!m.meshes.empty())
        for (const scene::Primitive& p : m.meshes[0].primitives)
            if ((p.flags & want) == want) out.push_back(&p);
    return out;
}

} // namespace

// Issue 278. The Alto Works' windows: an alpha-only shell writes full reflectivity (0x80) over the
// whole car, the roof and pillar passes are alpha-tested with the windows cut out, and the glass
// reflection is drawn on those passes' own triangles. On the GS the cut-out texels write nothing,
// so the window keeps the shell's alpha and reflects; the frame's texels write their own.
TEST(car_reflection_keeps_alpha_under_cut_outs_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto* e = disc->volume().find("menu/cars/sz0004"); // ALTO WORKS SUZUKI SPORTS LIMITED
    if (!e) SKIP("no menu/cars/sz0004 on this disc");
    Bytes data = disc->volume().read(*e);
    CarModelOptions o;
    o.wheels = false;
    scene::Model m = load_car_model(data, o, "sz0004");
    size_t under = 0;
    for (const scene::Primitive* p : reflection_prims(m)) {
        if (p->texture < 0 || p->under_ref < 0 || p->under_alpha < 1.0f) continue;
        ++under;
        // Its pass's texture has cut-out texels (alpha at or below the test's reference): the
        // window, where the shell's full reflectivity stays.
        size_t cut = 0;
        for (u32 c : m.textures[size_t(p->texture)].rgba) cut += float(c >> 24) / 255.0f <= p->under_ref;
        CHECK(cut > 0);
    }
    CHECK(under > 0);
}

// Issue 278. The MR2 G-Limited's hood is two overlapping packets of one texture: the reflection
// triangles there are each one base pass's own, so all of them read that pass's texel alpha (a
// per-vertex weight left flat patches beside the headlamp lids).
TEST(car_reflection_hood_reads_its_pass_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto* e = disc->volume().find("menu/cars/ty0076"); // MR2 G-Limited
    if (!e) SKIP("no menu/cars/ty0076 on this disc");
    Bytes data = disc->volume().read(*e);
    CarModelOptions o;
    o.wheels = false;
    scene::Model m = load_car_model(data, o, "ty0076");
    const scene::Mesh& body = m.meshes.empty() ? scene::Mesh{} : m.meshes[0];
    size_t hood = 0, flat = 0;
    for (const scene::Primitive* p : reflection_prims(m))
        for (u32 i = p->first_index; i < p->first_index + p->index_count; ++i) {
            const float* q = body.vertices[body.indices[i]].pos;
            if (q[1] < 0.55f || q[1] > 0.69f || q[2] < -1.58f || q[2] > -0.63f) continue; // the front hood
            ++hood;
            flat += p->texture < 0;
        }
    CHECK(hood > 0);
    CHECK(flat == 0);
}

// Issue 378. The Celica GT-FOUR's rear window: the frame pass is alpha-tested with the window cut
// out and the cabin, drawn before it, lies 5-33 cm behind, so the GS keeps the cabin's full alpha
// (0x80) in the holes. The first reflection pass (destination alpha test: only where the alpha is
// below 0x80) draws nothing there; the second, over the glass 5 mm inside the first one's
// triangles, adds at full weight (each reflection leaves 0x80). Measured in the original's frame.
// The corners alone (nothing written at most of them) gave the holes 0 and the glass the tint's
// own alpha: a dark patch under the spoiler.
TEST(car_reflection_rear_window_reads_the_cabin_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto* e = disc->volume().find("cars/day/ty0028"); // CELICA GT-FOUR (ST205)
    if (!e) SKIP("no cars/day/ty0028 on this disc");
    Bytes data = disc->volume().read(*e);
    CarModelOptions o;
    o.wheels = false;
    scene::Model m = load_car_model(data, o, "ty0028");
    const scene::Mesh& body = m.meshes.empty() ? scene::Mesh{} : m.meshes[0];
    size_t holes = 0, glass = 0;
    for (const scene::Primitive* p : reflection_prims(m))
        for (u32 i = p->first_index; i + 2 < p->first_index + p->index_count; i += 3) {
            float c[3] = {0, 0, 0};
            u32 alpha = 0;
            for (u32 j = 0; j < 3; ++j) {
                const scene::Vertex& v = body.vertices[body.indices[i + j]];
                for (int k = 0; k < 3; ++k) c[k] += v.pos[k] / 3;
                alpha += v.color >> 24;
            }
            if (std::fabs(c[0]) > 0.6f || c[1] < 0.78f || c[2] < -0.8f || c[2] > -0.3f) continue; // the rear glass
            if (p->flags & scene::kDestAlphaTest) {
                if (p->under_ref < 0) continue;
                ++holes;
                CHECK(p->under_alpha == 1.0f);
            } else {
                ++glass;
                CHECK(p->texture < 0);
                CHECK(alpha == 3 * 255);
            }
        }
    CHECK(holes > 0);
    CHECK(glass > 0);
}

// PR 607. The Pagani Zonda's windshield: its tint (alpha 0 over the glass) and the glass (219) are
// both drawn with the alpha write-masked and share four triangles. Neither writes the frame alpha;
// the first drawn (the tint) used to stand, so those four triangles had no reflection. The more
// reflective estimate stands now: every reflection triangle over the windshield has some weight. (The tint's
// clear texels draw nothing at all, so they weigh by what lies behind the windshield.)
TEST(car_reflection_windshield_tint_over_glass_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto* e = disc->volume().find("cars/day/pg0001"); // ZONDA C12
    if (!e) SKIP("no cars/day/pg0001 on this disc");
    Bytes data = disc->volume().read(*e);
    CarModelOptions o;
    o.wheels = false;
    scene::Model m = load_car_model(data, o, "pg0001");
    const scene::Mesh& body = m.meshes.empty() ? scene::Mesh{} : m.meshes[0];
    size_t glass = 0;
    for (const scene::Primitive* p : reflection_prims(m))
        for (u32 i = p->first_index; i + 2 < p->first_index + p->index_count; i += 3) {
            float c[3] = {0, 0, 0}, uv[2] = {0, 0}, va = 0;
            for (u32 j = 0; j < 3; ++j) {
                const scene::Vertex& v = body.vertices[body.indices[i + j]];
                for (int k = 0; k < 3; ++k) c[k] += v.pos[k] / 3;
                uv[0] += v.uv[0] / 3, uv[1] += v.uv[1] / 3, va += float(v.color >> 24) / 3;
            }
            if (std::fabs(c[0]) > 0.5f || c[1] < 0.74f || c[1] > 0.9f || c[2] < -1.2f || c[2] > -0.85f) continue; // the windshield
            ++glass;
            float weight = va; // at the centre, as the renderer weights it (texel alpha x vertex alpha)
            if (p->texture >= 0) {
                const scene::Texture& t = m.textures[size_t(p->texture)];
                auto wrap = [](float x) { return x - std::floor(x); };
                u32 x = std::min(t.width - 1, u32(wrap(uv[0]) * float(t.width)));
                u32 y = std::min(t.height - 1, u32(wrap(uv[1]) * float(t.height)));
                float ta = float(t.rgba[size_t(y) * t.width + x] >> 24) / 255.0f;
                if (p->under_ref >= 0 && ta <= p->under_ref) ta = p->under_alpha; // (a texel that drew nothing: what lay behind)
                weight = weight * ta;
            }
            CHECK(weight > 0);
        }
    CHECK(glass > 0);
}

namespace {

float radial(const scene::Vertex& v) { return std::sqrt(v.pos[1] * v.pos[1] + v.pos[2] * v.pos[2]); }

// Vertices a primitive's triangles use.
std::vector<const scene::Vertex*> prim_vertices(const scene::Mesh& m, const scene::Primitive& p) {
    std::vector<const scene::Vertex*> out;
    for (u32 i = p.first_index; i < p.first_index + p.index_count; ++i) out.push_back(&m.vertices[m.indices[i]]);
    return out;
}

} // namespace

// The tyre ring as the game builds it (the SLK 230's front tyre, 205/55R16): the menus' 30
// segments with the shoulder, the outer sidewall from the rim out, the tyre material, the black
// inner faces and the arch shade over the top.
TEST(tyre_ring_as_the_game_builds_it) {
    TyreShape s;
    s.radius = 0.31595f, s.width = 0.205f, s.sidewall = 0.205f * 0.55f;
    const float b = s.radius - 0.75f * s.sidewall, h = 0.25f * (s.radius - b);
    std::vector<scene::Mesh> t = build_tyre(s, menu_tyre_detail(), 3, false, 0);
    CHECK(t.size() == 2 && t[0].primitives.size() == 2);
    if (t.size() != 2 || t[0].primitives.size() != 2) return;
    const scene::Mesh& ring = t[0];
    const scene::Primitive &lit = ring.primitives[0], &black = ring.primitives[1];
    CHECK(lit.texture == 3 && lit.flags == 0 && lit.material.valid);
    CHECK(lit.material.ambient[0] == 0.3f && lit.material.diffuse[0] == 0.15f && lit.material.specular[0] == 0.9f);
    CHECK(lit.material.shininess == 8.0f);
    CHECK(black.texture == -1 && (black.flags & scene::kUnlit));
    // Tread, shoulder and sidewall: 3 strips of 31 vertex pairs.
    std::vector<const scene::Vertex*> lv = prim_vertices(ring, lit);
    float xmin = 1, xmax = -1, rmin = 1;
    bool shoulder_out = false, shoulder_in = false;
    for (const scene::Vertex* v : lv) {
        xmin = std::min(xmin, v->pos[0]), xmax = std::max(xmax, v->pos[0]), rmin = std::min(rmin, radial(*v));
        const float xo = -0.5f * s.width + 0.001f;
        shoulder_out |= std::fabs(v->pos[0] - xo) < 1e-5f && std::fabs(radial(*v) - (s.radius - h)) < 1e-4f;
        shoulder_in |= std::fabs(v->pos[0] - (xo + h)) < 1e-5f && std::fabs(radial(*v) - s.radius) < 1e-4f;
    }
    CHECK(ring.vertices.size() == 3 * 2 * 31 + 2 * 30 + 2 * 31);
    CHECK(std::fabs(xmin - (-0.1025f + 0.001f)) < 1e-5f && std::fabs(xmax - 0.1025f) < 1e-5f);
    CHECK(std::fabs(rmin - b) < 1e-4f);
    CHECK(shoulder_out && shoulder_in);
    // The textured faces look away from the tyre: the tread outwards, the sidewall towards -X.
    size_t tread = 0, side = 0, wrong = 0;
    for (u32 i = lit.first_index; i < lit.first_index + lit.index_count; i += 3) {
        const scene::Vertex &a = ring.vertices[ring.indices[i]], &c = ring.vertices[ring.indices[i + 1]],
                            &d = ring.vertices[ring.indices[i + 2]];
        float e1[3], e2[3], g[3], mid[3];
        for (int k = 0; k < 3; ++k) e1[k] = c.pos[k] - a.pos[k], e2[k] = d.pos[k] - a.pos[k], mid[k] = (a.pos[k] + c.pos[k] + d.pos[k]) / 3;
        g[0] = e1[1] * e2[2] - e1[2] * e2[1], g[1] = e1[2] * e2[0] - e1[0] * e2[2], g[2] = e1[0] * e2[1] - e1[1] * e2[0];
        const bool on_tread = radial(a) > s.radius - 1e-4f && radial(c) > s.radius - 1e-4f && radial(d) > s.radius - 1e-4f;
        if (on_tread) ++tread, wrong += g[1] * mid[1] + g[2] * mid[2] <= 0;
        else if (a.pos[0] == c.pos[0] && c.pos[0] == d.pos[0]) ++side, wrong += g[0] >= 0;
    }
    CHECK(tread == 60 && side == 60 && wrong == 0);
    // The tread texture: S runs down round a left wheel, up round a right one (2 repeats).
    const float s0 = ring.vertices[0].uv[0], s1 = ring.vertices[2].uv[0];
    CHECK(std::fabs(s0 - 2.0f) < 1e-5f && s1 < s0);
    std::vector<scene::Mesh> r = build_tyre(s, menu_tyre_detail(), 3, true, 0);
    CHECK(r[0].vertices[0].uv[0] == 0.0f && r[0].vertices[2].uv[0] > 0.0f);
    // The arch shade: 16 columns of 3, from 2 cm inboard of each face, alpha 256 - (i - 8)^2 4 at
    // the inner edge (0 at both ends), fully black where it passes 128.
    const scene::Mesh& band = t[1];
    CHECK(band.vertices.size() == 48 && band.primitives.size() == 1);
    CHECK(band.primitives[0].flags == (scene::kAlphaBlend | scene::kUnlit | scene::kNoDepthWrite | scene::kDoubleSided));
    auto alpha = [&](int col, int k) { return band.vertices[size_t(3 * col + k)].color >> 24; };
    CHECK(alpha(0, 2) == 0 && alpha(15, 2) == 0 && alpha(8, 0) == 0);
    CHECK(alpha(1, 2) == 120 && alpha(8, 1) == 255 && alpha(8, 2) == 255);
    const scene::Vertex& top = band.vertices[3 * 8 + 2];
    const float th = 2 * 3.14159265f * 8 / 30;
    CHECK(std::fabs(top.pos[0] - (0.1025f + 0.02f)) < 1e-5f);
    CHECK(std::fabs(top.pos[1] - (s.radius * std::sin(th) + 0.003f)) < 1e-5f);
    CHECK(std::fabs(top.pos[2] - std::sqrt(s.radius * s.radius + 0.25f * 0.205f * 0.205f) * std::cos(th)) < 1e-5f);
    CHECK(std::fabs(band.vertices[3 * 8 + 1].pos[0] - (-0.1025f + 0.02f + 128.0f / 255.0f * 0.205f)) < 1e-5f);

    // The race's far level: 8 segments, no shoulder, no inner faces, no shade, the outer face
    // 4 mm out from the rim's.
    std::vector<scene::Mesh> far = build_tyre(s, race_tyre_detail(2), 0, false, 0);
    CHECK(far.size() == 1 && far[0].vertices.size() == 2 * 2 * 9 + 8);
    float fmin = 1;
    for (const scene::Vertex& v : far[0].vertices) fmin = std::min(fmin, v.pos[0]);
    CHECK(std::fabs(fmin - (-0.1025f - 0.004f)) < 1e-5f);
    CHECK(race_tyre_detail(0).segments == 18 && race_tyre_detail(1).segments == 12 && !race_tyre_detail(1).band);

    // A symmetric tyre (GTTR flag 2): both sides textured, the disc only to the rim, no shade.
    s.flags = 2;
    std::vector<scene::Mesh> sym = build_tyre(s, menu_tyre_detail(), 0, false, 0);
    CHECK(sym.size() == 1);
    float rdisc = 0, inner_side = 0;
    for (const scene::Vertex* v : prim_vertices(sym[0], sym[0].primitives[1]))
        if (std::fabs(v->pos[0] - 0.1025f) < 1e-6f && v->normal[1] == 0 && v->normal[2] == 0) rdisc = std::max(rdisc, radial(*v));
    for (const scene::Vertex* v : prim_vertices(sym[0], sym[0].primitives[0]))
        if (std::fabs(v->pos[0] - 0.1025f) < 1e-6f) inner_side = std::max(inner_side, v->normal[0]);
    CHECK(std::fabs(rdisc - b) < 1e-4f && inner_side > 0.7f);
}

// The SLK 230's wheels where the game draws them (the tread less its per-side offset: 1488 - 70
// and 1485 - 40 mm hub to hub), its menu model's tyres and their texture.
TEST(tyre_placement_and_menu_tyres_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    std::optional<WheelSpec> ws = wheel_spec_for_car(db, "slk230_komp_00");
    CHECK(ws.has_value());
    if (!ws) return;
    CHECK(std::fabs(ws->track[0] - 1.418f) < 1e-5f && std::fabs(ws->track[1] - 1.445f) < 1e-5f);
    Bytes data = disc->volume().read(*disc->volume().find("menu/cars/mb0007"));
    CarModelOptions o;
    o.lod = 0;
    o.menu_tyres = true;
    o.wheel_spec = ws;
    scene::Model m = load_car_model(data, o, "mb0007");
    const scene::Mesh *tyre = nullptr, *band = nullptr;
    for (const scene::Mesh& mesh : m.meshes) {
        if (mesh.name == "wheel_fl_tyre") tyre = &mesh;
        if (mesh.name == "wheel_fl_band") band = &mesh;
    }
    CHECK(tyre && band);
    if (!tyre || tyre->primitives.empty()) return;
    float xmin = 0;
    for (const scene::Vertex& v : tyre->vertices) xmin = std::min(xmin, v.pos[0]);
    CHECK(std::fabs(xmin - (-0.709f - 0.1025f + 0.001f)) < 1e-4f); // the outer sidewall, 46 mm inside the body
    const scene::Primitive& lit = tyre->primitives[0];
    CHECK(lit.material.shininess == 8.0f && lit.texture >= 0);
    if (lit.texture < 0) return;
    const scene::Texture& tex = m.textures[size_t(lit.texture)];
    CHECK(tex.no_mips && tex.clamp_v && !tex.clamp_u && tex.width == 256 && tex.height == 128);
    // The race car: 18, 12 and 8 segments for levels 0-2.
    CarModelOptions ro;
    ro.lod = -1;
    ro.wheel_spec = ws;
    scene::Model race = load_car_model(disc->volume().read(*disc->volume().find("cars/day/mb0007")), ro, "mb0007");
    std::array<size_t, 3> verts{};
    for (const scene::Mesh& mesh : race.meshes)
        if (mesh.name == "wheel_fl_tyre" && mesh.lod < 3) verts[size_t(mesh.lod)] = mesh.vertices.size();
    CHECK(verts[0] == 3 * 2 * 19 + 2 * 18 + 2 * 19 && verts[1] == 3 * 2 * 13 + 2 * 12 + 2 * 13 && verts[2] == 2 * 2 * 9 + 8);
}

// Menu cars' brake disc and caliper: nodes 2 (front) and 3 (rear) of the menu body, drawn in each wheel's
// frame like the rim (scaled by R - 0.75 sidewall, at the outer sidewall), the right wheels' mirrored in x
// about the hub. Race car files have neither.
TEST(menu_brake_parts_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    std::optional<WheelSpec> ws = wheel_spec_for_car(db, "slk230_komp_00");
    CHECK(ws.has_value());
    if (!ws) return;
    Bytes data = disc->volume().read(*disc->volume().find("menu/cars/mb0007"));
    CarModelOptions o;
    o.lod = 0;
    o.menu_tyres = true;
    o.wheel_spec = ws;
    scene::Model m = load_car_model(data, o, "mb0007");
    auto find = [](const scene::Model& model, const std::string& name) -> const scene::Mesh* {
        for (const scene::Mesh& mesh : model.meshes)
            if (mesh.name == name) return &mesh;
        return nullptr;
    };
    const char* names[4] = {"wheel_fl", "wheel_fr", "wheel_rl", "wheel_rr"};
    std::array<const scene::Mesh*, 4> brake{};
    for (int i = 0; i < 4; ++i) brake[size_t(i)] = find(m, std::string(names[i]) + "_brake");
    CHECK(brake[0] && brake[1] && brake[2] && brake[3]);
    CHECK(!find(m, "node2") && !find(m, "node3") && !find(m, "node6")); // not drawn with the body
    if (!brake[0] || !brake[1] || !brake[2] || !brake[3]) return;
    for (int i = 0; i < 4; ++i) {
        const scene::Mesh& b = *brake[size_t(i)];
        CHECK(!b.vertices.empty() && !b.primitives.empty() && b.primitives[0].texture >= 0);
        // Inside the wheel: between the rim face and the inner face, within the rim's radius.
        const int axle = i >> 1;
        const float r = ws->radius[axle], w = ws->width[axle], rim = r - 0.75f * ws->sidewall[axle];
        const float cx = (i & 1 ? 0.5f : -0.5f) * ws->track[axle], cz = (axle ? 0.5f : -0.5f) * ws->wheelbase;
        bool inside = true;
        for (const scene::Vertex& v : b.vertices) {
            const float out = (i & 1 ? 1.0f : -1.0f) * (v.pos[0] - cx); // towards the outside of the car
            inside &= out < 0.5f * w && out > -0.5f * w && std::hypot(v.pos[1] - r, v.pos[2] - cz) < rim;
        }
        CHECK(inside);
    }
    // Front and rear parts differ (nodes 2 and 3); a right wheel's are the left one's mirrored in x,
    // its triangles turned back.
    CHECK(brake[0]->vertices.size() == brake[1]->vertices.size());
    CHECK(brake[2]->vertices.size() == brake[3]->vertices.size());
    bool mirrored = brake[0]->indices.size() == brake[1]->indices.size();
    for (size_t k = 0; mirrored && k < brake[0]->vertices.size(); ++k) {
        const scene::Vertex &l = brake[0]->vertices[k], &rv = brake[1]->vertices[k];
        mirrored = std::fabs(l.pos[0] + rv.pos[0]) < 1e-5f && std::fabs(l.pos[1] - rv.pos[1]) < 1e-5f &&
                   std::fabs(l.pos[2] - rv.pos[2]) < 1e-5f && std::fabs(l.normal[0] + rv.normal[0]) < 1e-5f;
    }
    for (size_t k = 0; mirrored && k + 2 < brake[0]->indices.size(); k += 3)
        mirrored = brake[1]->indices[k] == brake[0]->indices[k] && brake[1]->indices[k + 1] == brake[0]->indices[k + 2];
    CHECK(mirrored);
    // The parts use the body's own textures: no texture is added for them.
    CarModelOptions plain = o;
    plain.menu_tyres = false;
    CHECK(load_car_model(data, plain, "mb0007").textures.size() == m.textures.size());
    // Race cars: no brake parts in the file (nodes 2 and 3 are empty).
    CarModelOptions ro;
    ro.lod = -1;
    ro.effects = true;
    ro.wheel_spec = ws;
    scene::Model race = load_car_model(disc->volume().read(*disc->volume().find("cars/day/mb0007")), ro, "mb0007");
    bool none = true;
    for (const scene::Mesh& mesh : race.meshes)
        none &= mesh.name.find("_brake") == std::string::npos && mesh.name != "node2" && mesh.name != "node3";
    CHECK(none);
}

// The showroom's floor shadow: node 6 of a menu car, a textured quad on the floor (y = 0)
// blended over it without depth writes; only with CarModelOptions::floor_shadow.
TEST(menu_floor_shadow_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Bytes data = disc->volume().read(*disc->volume().find("menu/cars/mb0007"));
    CarModelOptions o;
    o.lod = 0;
    o.menu_tyres = true;
    o.floor_shadow = true;
    scene::Model m = load_car_model(data, o, "mb0007");
    const scene::Mesh* shadow = nullptr;
    bool brakes = false, body = false;
    for (const scene::Mesh& mesh : m.meshes) {
        if (mesh.name == "node6") shadow = &mesh;
        brakes |= mesh.name.find("_brake") != std::string::npos;
        body |= mesh.name == "body";
        CHECK(mesh.name != "node2" && mesh.name != "node3" && mesh.name != "node5");
    }
    CHECK(shadow && brakes && body);
    if (!shadow) return;
    CHECK(shadow->vertices.size() == 4 && shadow->primitives.size() == 1);
    for (const scene::Vertex& v : shadow->vertices) CHECK(std::fabs(v.pos[1]) < 1e-5f);
    const scene::Primitive& p = shadow->primitives[0];
    CHECK(p.texture >= 0);
    CHECK((p.flags & scene::kAlphaBlend) && (p.flags & scene::kNoDepthWrite) && (p.flags & scene::kUnlit));
    o.floor_shadow = false;
    for (const scene::Mesh& mesh : load_car_model(data, o, "mb0007").meshes) CHECK(mesh.name != "node6");
}

TEST(showroom_wheels_in_race_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    std::optional<WheelSpec> ws = wheel_spec_for_car(db, "slk230_komp_00");
    CHECK(ws.has_value());
    if (!ws) return;
    auto& vol = disc->volume();
    const Bytes race_file = vol.read(*vol.find("cars/day/mb0007")), menu_file = vol.read(*vol.find("menu/cars/mb0007"));
    CarModelOptions ro; // as the race loads it
    ro.lod = -1;
    ro.effects = true;
    ro.wheel_spec = ws;
    CarModelOptions so = ro;
    so.showroom_car = menu_file;
    CarModelOptions mo; // as the menus load it
    mo.lod = 0;
    mo.menu_tyres = true;
    mo.wheel_spec = ws;
    const scene::Model race = load_car_model(race_file, ro, "mb0007"), showroom = load_car_model(race_file, so, "mb0007"),
                       menu = load_car_model(menu_file, mo, "mb0007");
    // The vertex positions of the meshes named `name` at `lod`, in order.
    auto verts = [](const scene::Model& m, const std::string& name, int lod) {
        std::vector<float> out;
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.name == name && mesh.lod == lod)
                for (const scene::Vertex& v : mesh.vertices) out.insert(out.end(), v.pos, v.pos + 3);
        return out;
    };
    auto triangles = [](const scene::Model& m, const std::string& name, int lod) {
        size_t n = 0;
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.name == name && mesh.lod == lod) n += mesh.indices.size() / 3;
        return n;
    };
    int lods = 0;
    for (const scene::Mesh& mesh : race.meshes) lods = std::max(lods, mesh.lod + 1);
    CHECK(lods >= 2);
    for (const std::string w : {"wheel_fl", "wheel_fr", "wheel_rl", "wheel_rr"})
        for (const std::string& n : {w, w + "_tyre", w + "_band"}) {
            // LOD 0: the menus' rim and tyre, where the menus put them; the other levels the race's.
            CHECK(!verts(showroom, n, 0).empty() && verts(showroom, n, 0) == verts(menu, n, 0));
            for (int lod = 1; lod < lods; ++lod) CHECK(verts(showroom, n, lod) == verts(race, n, lod));
        }
    CHECK(triangles(showroom, "wheel_fl", 0) > 4 * triangles(race, "wheel_fl", 0)); // modelled spokes
    CHECK(verts(showroom, "body", 0) == verts(race, "body", 0));
    // No brake parts: races draw race/brake.bin's.
    bool none = true;
    for (const scene::Mesh& mesh : showroom.meshes) none &= mesh.name.find("_brake") == std::string::npos;
    CHECK(none);

    // A fitted wheel: its menu/wheel model at LOD 0, else (none on the disc) its race model there.
    std::string label;
    for (const auto& e : vol.entries())
        if (e.path.rfind("menu/wheel/", 0) == 0 && vol.find("wheel/" + e.path.substr(11))) {
            label = e.path.substr(11);
            break;
        }
    CHECK(!label.empty());
    if (label.empty()) return;
    const Bytes menu_wheel = vol.read(*vol.find("menu/wheel/" + label)), race_wheel = vol.read(*vol.find("wheel/" + label));
    CarModelOptions rf = ro, sf = so, mf = mo;
    rf.wheel_override = sf.wheel_override = race_wheel;
    sf.showroom_wheel = mf.wheel_override = menu_wheel;
    const scene::Model race_fitted = load_car_model(race_file, rf, "mb0007"),
                       showroom_fitted = load_car_model(race_file, sf, "mb0007"),
                       menu_fitted = load_car_model(menu_file, mf, "mb0007");
    CHECK(verts(showroom_fitted, "wheel_fl", 0) == verts(menu_fitted, "wheel_fl", 0));
    CHECK(verts(showroom_fitted, "wheel_fl", 0) != verts(showroom, "wheel_fl", 0));
    CHECK(verts(showroom_fitted, "wheel_fl", 1) == verts(race_fitted, "wheel_fl", 1));
    sf.showroom_wheel = {};
    const scene::Model no_menu_model = load_car_model(race_file, sf, "mb0007");
    CHECK(verts(no_menu_model, "wheel_fl", 0) == verts(race_fitted, "wheel_fl", 0));
    CHECK(verts(no_menu_model, "wheel_fl_tyre", 0) == verts(menu, "wheel_fl_tyre", 0));
}

namespace {

// A GTTW wheel of make_gtm1()'s model, and a car file around a wheel (that model for a body, a GTTR without a tyre set).
Bytes synthetic_wheel() {
    const Bytes model = make_gtm1();
    Bytes gttw(0x20, 0);
    std::memcpy(gttw.data(), "GTTW", 4);
    wr32(gttw, 0x1C, u32(gttw.size()));
    gttw.insert(gttw.end(), model.begin(), model.end());
    wr32(gttw, 0x0C, u32(gttw.size()));
    return gttw;
}

Bytes synthetic_car(ByteSpan wheel) {
    const Bytes model = make_gtm1();
    Bytes car(0x20, 0);
    wr32(car, 4, u32(car.size()));
    car.insert(car.end(), {'G', 'T', 'C', 'I'});
    wr32(car, 8, u32(car.size()));
    car.insert(car.end(), model.begin(), model.end());
    wr32(car, 12, u32(car.size()));
    car.insert(car.end(), {'G', 'T', 'T', 'R'});
    wr32(car, 16, u32(car.size()));
    car.insert(car.end(), wheel.begin(), wheel.end());
    return car;
}

} // namespace

// Race spin effects follow the rim that drew, including a substitution across formats.
TEST(wheel_stand_in_rim_format) {
    const Bytes gttw = synthetic_wheel();
    Bytes empty = gttw;
    empty[0x20 + 0x50] = 0; // end node 0 without drawing
    const Bytes glb = export_glb(load_wheel_model(gttw)), empty_glb = export_glb(scene::Model{});
    const Bytes shaped = wrap_shaped_rim(glb, RimShape{1.5f, 0, 1});
    const Bytes car = synthetic_car(empty);

    CarModelOptions opt;
    opt.wheel_spec = WheelSpec{};
    opt.body = false;
    opt.even_menu_rim_light = true;
    int reads = 0;
    opt.stand_in_rim = [&] { ++reads; return shaped; };
    auto drawn = [&](int lod) {
        Bytes file;
        CarModelOptions o = opt;
        o.lod = lod;
        Bytes rear;
        o.on_race_rim = [&](int level, int axle, ByteSpan rim) {
            Bytes& got = axle ? rear : file;
            CHECK(level == lod && got.empty());
            got.assign(rim.begin(), rim.end());
        };
        const scene::Model m = load_car_model(car, o);
        CHECK(std::any_of(m.meshes.begin(), m.meshes.end(), [](const scene::Mesh& x) { return x.name == "wheel_fl"; }));
        CHECK(rear == file); // (one rim for all four)
        return file;
    };
    CHECK(drawn(0) == glb && reads == 1);
    opt.wheel_override = empty_glb;
    opt.stand_in_rim = [&] { ++reads; return gttw; };
    CHECK(drawn(0) == gttw && reads == 2);

    // Showroom LOD 0 uses geometry copies. At LOD 1 the menu file can stand in directly.
    opt.showroom_car = car;
    opt.showroom_wheel = shaped;
    opt.wheel_override = empty;
    CHECK(drawn(0).empty() && drawn(1) == glb && reads == 2);
    opt.wheel_override = gttw;
    CHECK(drawn(1) == gttw && reads == 2);
}

// A mod car's own rear rim (CarBodyMod::wheel_rear): the rear wheels wear it, the front ones `wheel`'s, each axle's
// race rim reported for the spin effects; an empty rear label is the car file's own rim; a fitted wheel goes on all four.
TEST(mod_car_rim_per_axle) {
    const Bytes gttw = synthetic_wheel();
    const Bytes car = synthetic_car(gttw);
    const Bytes glb = export_glb(load_wheel_model(gttw));
    const Bytes deep = wrap_shaped_rim(glb, RimShape{2.0f, 0, 1});
    CarModelOptions opt;
    opt.wheel_spec = WheelSpec{};
    opt.body = false;
    std::array<Bytes, 2> files;
    opt.on_race_rim = [&](int, int axle, ByteSpan rim) { files[size_t(axle)].assign(rim.begin(), rim.end()); };
    // The rim of a wheel in its hub frame (the vertices less the hub's place).
    const auto hub_rim = [](const scene::Model& m, const char* name, int axle) {
        const WheelSpec ws;
        std::vector<std::array<float, 3>> out;
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.name == name)
                for (const scene::Vertex& v : mesh.vertices)
                    out.push_back({v.pos[0] + 0.5f * ws.track[axle], v.pos[1] - ws.radius[axle],
                                   v.pos[2] - (axle ? 0.5f : -0.5f) * ws.wheelbase});
        return out;
    };
    for (int lod : {0, 1}) {
        opt.lod = lod;
        files = {};
        opt.wheel_override = glb;
        opt.body_mod.wheel = opt.body_mod.wheel_rear = "front_rim"; // (one rim for all four)
        const scene::Model same = load_car_model(car, opt);
        CHECK(files[0] == glb && files[1] == glb);
        CHECK(hub_rim(same, "wheel_fl", 0) == hub_rim(same, "wheel_rl", 1));

        files = {};
        opt.body_mod.wheel_rear = "rear_rim";
        opt.body_mod.rear_rim = std::make_shared<const Bytes>(deep);
        const scene::Model own = load_car_model(car, opt);
        CHECK(files[0] == glb && files[1] == glb); // (the rim inside the shaped one)
        CHECK(hub_rim(own, "wheel_fl", 0) == hub_rim(same, "wheel_fl", 0));
        CHECK(!hub_rim(own, "wheel_rl", 1).empty() && hub_rim(own, "wheel_rl", 1) != hub_rim(same, "wheel_rl", 1));
        CHECK(hub_rim(own, "wheel_rr", 1).size() == hub_rim(own, "wheel_rl", 1).size());

        // No rear rim of its own: the car file's.
        files = {};
        opt.body_mod.wheel_rear.clear(), opt.body_mod.rear_rim.reset();
        const scene::Model donor_rear = load_car_model(car, opt);
        CHECK(files[0] == glb && files[1] == gttw);

        // A rear rim of its own that cannot be read (a truncated glTF, bytes of no format): the car file's rim there,
        // the rest of the car as it is.
        for (const Bytes& bad : {Bytes(glb.begin(), glb.begin() + 40), Bytes(64, 0x5A)}) {
            files = {};
            opt.body_mod.wheel_rear = "broken_rim";
            opt.body_mod.rear_rim = std::make_shared<const Bytes>(bad);
            scene::Model fell;
            bool threw = false;
            try {
                fell = load_car_model(car, opt);
            } catch (const std::exception&) {
                threw = true;
            }
            CHECK(!threw && files[0] == glb && files[1] == gttw);
            CHECK(hub_rim(fell, "wheel_fl", 0) == hub_rim(same, "wheel_fl", 0));
            CHECK(hub_rim(fell, "wheel_rl", 1) == hub_rim(donor_rear, "wheel_rl", 1));
            CHECK(hub_rim(fell, "wheel_rr", 1) == hub_rim(donor_rear, "wheel_rr", 1));
        }

        // A fitted wheel: on all four.
        files = {};
        opt.body_mod.wheel_rear = "rear_rim";
        opt.body_mod.rear_rim = std::make_shared<const Bytes>(deep);
        opt.body_mod.fit_wheel("fitted");
        CHECK(!opt.body_mod.own_rear_wheel() && !opt.body_mod.rear_rim);
        load_car_model(car, opt);
        CHECK(files[0] == glb && files[1] == glb);
        opt.body_mod = {};
    }
}

// A rim with nothing to draw (a modified game's wheels that one kind of model lacks): in races the menus' rim stands in at
// every LOD whatever the showroom wheels setting (a fitted wheel's own menu rim; none for a fitted wheel without one); in
// the menus the race's (stand_in_rim, race_rim). An unknown opcode at every node's start makes a rim draw nothing.
TEST(wheel_stand_ins_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    std::optional<WheelSpec> ws = wheel_spec_for_car(db, "slk230_komp_00");
    CHECK(ws.has_value());
    if (!ws) return;
    auto& vol = disc->volume();
    const Bytes race_file = vol.read(*vol.find("cars/day/mb0007")), menu_file = vol.read(*vol.find("menu/cars/mb0007"));
    // `file` with the GTTW at `at` drawing nothing.
    auto empty_rim = [](Bytes file, size_t at) {
        const gtm1::Gtm1 g = gtm1::Gtm1::parse(WheelFile::parse(ByteSpan(file).subspan(at)).gtm1);
        const size_t base = at + rd32(file, at + 0x1C);
        for (u32 n : g.nodes) file[base + n] = 0x58;
        return file;
    };
    const Bytes no_race_rim = empty_rim(race_file, rd32(race_file, 0x10)), no_menu_rim = empty_rim(menu_file, rd32(menu_file, 0x10));
    auto rim_verts = [](const scene::Model& m, int lod) {
        std::vector<float> out;
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.name == "wheel_fl" && mesh.lod == lod)
                for (const scene::Vertex& v : mesh.vertices) out.insert(out.end(), v.pos, v.pos + 3);
        return out;
    };
    auto read = [&](const std::string& p) -> std::optional<Bytes> {
        const Volume::Entry* e = vol.find(p);
        return e ? std::optional<Bytes>(vol.read(*e)) : std::nullopt;
    };
    CarModelOptions ro; // as the race loads it, the showroom wheels setting off
    ro.lod = -1;
    ro.wheel_spec = ws;
    ro.stand_in_rim = [&] { return menu_rim(read, "mb0007"); };
    CarModelOptions mo; // as the menus load it
    mo.lod = 0;
    mo.menu_tyres = true;
    mo.wheel_spec = ws;
    const scene::Model race = load_car_model(race_file, ro, "mb0007"), menu = load_car_model(menu_file, mo, "mb0007");
    CHECK(!rim_verts(race, 0).empty() && rim_verts(race, 0) != rim_verts(menu, 0)); // (the setting off: the race's rim)
    CarModelOptions bare = ro;
    bare.stand_in_rim = {};
    CHECK(rim_verts(load_car_model(no_race_rim, bare, "mb0007"), 0).empty());
    const scene::Model stood_in = load_car_model(no_race_rim, ro, "mb0007");
    int lods = 0;
    for (const scene::Mesh& mesh : race.meshes) lods = std::max(lods, mesh.lod + 1);
    for (int lod = 0; lod < lods; ++lod) CHECK(!rim_verts(stood_in, lod).empty() && rim_verts(stood_in, lod) == rim_verts(menu, 0));
    // The menus: an empty menu rim shows the race's.
    CHECK(rim_verts(load_car_model(no_menu_rim, mo, "mb0007"), 0).empty());
    CarModelOptions ms = mo;
    ms.stand_in_rim = [&] { return race_rim(read, "mb0007"); };
    const scene::Model menu_stood_in = load_car_model(no_menu_rim, ms, "mb0007");
    CHECK(!rim_verts(menu_stood_in, 0).empty() && rim_verts(menu_stood_in, 0) == rim_verts(race, 0));
    // Not read while the menu rim draws.
    bool asked = false;
    ms.stand_in_rim = [&] { return asked = true, std::optional<Bytes>(); };
    CHECK(rim_verts(load_car_model(menu_file, ms, "mb0007"), 0) == rim_verts(menu, 0) && !asked);
}

// A mod car's tire pictures per axle (CarBodyMod::tire_front, tire_rear, else tire): the front tires wear the front's,
// the rear ones the rear's, sampled as tires; one picture for both axles is one texture.
TEST(mod_car_tire_picture_per_axle_model) {
    const Bytes car = synthetic_car(synthetic_wheel());
    // The pixels of the textures a mesh's primitives draw with (one entry per textured primitive).
    const auto mesh_textures = [](const scene::Model& m, const std::string& name) {
        std::vector<std::vector<u32>> out;
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.name == name)
                for (const scene::Primitive& p : mesh.primitives)
                    if (p.texture >= 0) out.push_back(m.textures.at(size_t(p.texture)).rgba);
        return out;
    };
    const auto picture = [](u32 colour) {
        scene::Texture t;
        t.width = 8, t.height = 2;
        t.rgba = std::vector<u32>(16, colour);
        return std::make_shared<const scene::Texture>(std::move(t));
    };
    const auto all = picture(0xFF808080), front = picture(0xFF0000FF), rear = picture(0xFF00FF00);
    CarModelOptions opt;
    opt.wheel_spec = WheelSpec{};
    opt.body = false;
    for (int lod : {0, 1}) {
        opt.lod = lod;
        opt.body_mod.tire = all;
        opt.body_mod.tire_front = front, opt.body_mod.tire_rear = rear;
        scene::Model m = load_car_model(car, opt);
        for (const char* w : {"wheel_fl_tyre", "wheel_fr_tyre", "wheel_rl_tyre", "wheel_rr_tyre"}) {
            const auto seen = mesh_textures(m, w);
            CHECK(!seen.empty());
            for (const auto& px : seen) CHECK(px == (w[6] == 'f' ? front : rear)->rgba);
        }
        for (const scene::Texture& t : m.textures)
            if (t.rgba == front->rgba || t.rgba == rear->rgba) CHECK(!t.clamp_u && t.clamp_v && t.no_mips);
        // `tire` alone: every tire, one texture.
        opt.body_mod.tire_front.reset(), opt.body_mod.tire_rear.reset();
        m = load_car_model(car, opt);
        CHECK(std::count_if(m.textures.begin(), m.textures.end(), [&](const scene::Texture& t) { return t.rgba == all->rgba; }) == 1);
        for (const char* w : {"wheel_fl_tyre", "wheel_rr_tyre"})
            for (const auto& px : mesh_textures(m, w)) CHECK(px == all->rgba);
        // One axle's own: the other axle keeps `tire`.
        opt.body_mod.tire_rear = rear;
        m = load_car_model(car, opt);
        for (const auto& px : mesh_textures(m, "wheel_fr_tyre")) CHECK(px == all->rgba);
        for (const auto& px : mesh_textures(m, "wheel_rl_tyre")) CHECK(px == rear->rgba);
        opt.body_mod = {};
    }
}

// Opcode 0x08 takes an unsigned 8-bit forward offset (0..255); offsets >= 128 must jump forward, not backward.
TEST(gtm1_unsigned_short_jump) {
    auto build_with_prog = [](const Bytes& prog) {
        Bytes pkt = make_packet();
        Bytes g(0x50, 0);
        std::memcpy(g.data(), "GTM1", 4);
        g[0x10] = 1; // nodes
        g[0x12] = 1; // chunks
        auto set32 = [&](size_t o, u32 v) {
            for (int i = 0; i < 4; ++i) g[o + i] = u8(v >> (8 * i));
        };
        set32(0x20, 0x40); // node table
        set32(0x24, 0x44); // chunk table
        set32(0x40, 0x50); // node 0 program
        g.insert(g.end(), prog.begin(), prog.end());
        while (g.size() % 16) g.push_back(0);
        set32(0x44, u32(g.size())); // chunk 0
        append_quad_chunk(g, pkt, 1);
        return g;
    };

    // Direct 0x08 jump with offset 0x90 (144 > 127) over 143 padding bytes to draw chunk 0.
    {
        Bytes prog;
        prog.push_back(0x08);
        prog.push_back(0x90);
        prog.insert(prog.end(), 0x90 - 1, 0x00);
        prog.insert(prog.end(), {0x04, 0x00, 0x00});
        const gtm1::Gtm1 g = gtm1::Gtm1::parse(build_with_prog(prog));
        const std::vector<gtm1::Draw> draws = g.run(0);
        CHECK(draws.size() == 1 && draws[0].chunk == 0);
    }

    // Callback switch (0x06) join jump using 0x08 with offset 0x90 under every_branch = true.
    {
        // 0x06 id=2 (headlamp: callback_branches(2) is true), n=1, rel[0]=+4 (points to 0x04 0x00 after 0x08 0x90)
        // Layout: [0]=06, [1..2]=02 00, [3]=01, [4..5]=rel[0], [6]=08, [7]=90 (join = 7 + 0x90 = 0x97)
        // Branch 0 at [8]: 04 00, then 0x08 0x8C jumping to 0x97 (0x0B + 0x8C = 0x97); at 0x97: 04 00 00.
        Bytes prog = {0x06, 0x02, 0x00, 0x01, 0x04, 0x00, 0x08, 0x90, 0x04, 0x00, 0x08, 0x8C};
        prog.resize(0x97, 0x00);
        prog.insert(prog.end(), {0x04, 0x00, 0x00});
        const gtm1::Gtm1 g = gtm1::Gtm1::parse(build_with_prog(prog));
        gtm1::CarCallback cb;
        gtm1::RunParams rp;
        rp.callback = &cb;
        rp.every_branch = true;
        const std::vector<gtm1::Draw> draws = g.run(0, rp);
        CHECK(draws.size() == 2 && draws[0].chunk == 0 && draws[1].chunk == 0);
    }
}
