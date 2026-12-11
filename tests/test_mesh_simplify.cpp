#include "test_framework.h"

#include "formats/model/gltf.h"
#include "formats/model/mesh_simplify.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace gt3r;

namespace {

// Builds a curved grid (N x N quads = 2*N*N triangles) split into two materials down the middle
// with independent vertices along the seam (just like a Blender .glb export).
scene::Mesh make_two_material_hood(int n) {
    scene::Mesh m;
    m.name = "hood";
    const int half = n / 2;

    auto add_half = [&](int x0, int x1, int tex, u32 flags) {
        scene::Primitive p;
        p.first_index = u32(m.indices.size());
        p.texture = tex;
        p.flags = flags;
        const u32 base = u32(m.vertices.size());
        const int cols = x1 - x0 + 1;
        for (int y = 0; y <= n; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float u = float(x) / float(n);
                const float v = float(y) / float(n);
                const float px = (u - 0.5f) * 2.0f;
                const float pz = (v - 0.5f) * 4.0f;
                const float py = 0.8f + 0.15f * std::cos(px * 1.2f) * std::cos(pz * 0.4f);
                scene::Vertex vx;
                vx.pos[0] = px, vx.pos[1] = py, vx.pos[2] = pz;
                vx.normal[0] = 0, vx.normal[1] = 1, vx.normal[2] = 0;
                vx.uv[0] = u, vx.uv[1] = v;
                vx.color = 0xFFFFFFFFu;
                m.vertices.push_back(vx);
            }
        }
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < cols - 1; ++x) {
                const u32 i00 = base + u32(y * cols + x);
                const u32 i10 = i00 + 1;
                const u32 i01 = i00 + u32(cols);
                const u32 i11 = i01 + 1;
                m.indices.push_back(i00), m.indices.push_back(i01), m.indices.push_back(i10);
                m.indices.push_back(i10), m.indices.push_back(i01), m.indices.push_back(i11);
            }
        }
        p.index_count = u32(m.indices.size()) - p.first_index;
        m.primitives.push_back(p);
    };

    add_half(0, half, 1, scene::kTintable);
    add_half(half, n, 2, scene::kGlass | scene::kAlphaBlend | scene::kNoDepthWrite);
    return m;
}

} // namespace

TEST(mesh_simplify_reduces_and_preserves_bounds_and_seams) {
    const scene::Mesh hi = make_two_material_hood(64); // 8,192 triangles across 2 materials
    CHECK(hi.indices.size() / 3 == 8192);

    // Below target: unchanged.
    const scene::Mesh same = scene::simplify_mesh(hi, 10000);
    CHECK(same.indices.size() == hi.indices.size());

    // Simplify 8,192 -> ~1,200 tris (LOD 1) -> ~300 tris (LOD 2).
    const scene::Mesh lod1 = scene::simplify_mesh(hi, 1200);
    const scene::Mesh lod2 = scene::simplify_mesh(lod1, 300);

    const size_t t1 = lod1.indices.size() / 3;
    const size_t t2 = lod2.indices.size() / 3;
    CHECK(t1 <= 1500 && t1 >= 400);
    CHECK(t2 <= 450 && t2 >= 50);
    CHECK(lod1.primitives.size() == 2);
    CHECK(lod2.primitives.size() == 2);
    CHECK(lod1.primitives[0].texture == 1 && lod1.primitives[1].texture == 2);
    CHECK(lod2.primitives[0].texture == 1 && lod2.primitives[1].texture == 2);
    CHECK(lod1.vertices.size() < hi.vertices.size());
    CHECK(lod2.vertices.size() < lod1.vertices.size());

    // Verify bounding box, winding (+Y up), and index validity on both LODs.
    for (const scene::Mesh* m : {&lod1, &lod2}) {
        float xmin = 1e9f, xmax = -1e9f, zmin = 1e9f, zmax = -1e9f;
        for (const scene::Vertex& v : m->vertices) {
            xmin = std::min(xmin, v.pos[0]), xmax = std::max(xmax, v.pos[0]);
            zmin = std::min(zmin, v.pos[2]), zmax = std::max(zmax, v.pos[2]);
        }
        CHECK(std::fabs(xmin - (-1.0f)) < 1e-3f && std::fabs(xmax - 1.0f) < 1e-3f);
        CHECK(std::fabs(zmin - (-2.0f)) < 1e-3f && std::fabs(zmax - 2.0f) < 1e-3f);
        for (const scene::Primitive& p : m->primitives) {
            CHECK(p.first_index + p.index_count <= m->indices.size());
            for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3) {
                const u32 a = m->indices[i], b = m->indices[i + 1], c = m->indices[i + 2];
                CHECK(a < m->vertices.size() && b < m->vertices.size() && c < m->vertices.size());
                CHECK(a != b && b != c && c != a);
                const auto& va = m->vertices[a].pos;
                const auto& vb = m->vertices[b].pos;
                const auto& vc = m->vertices[c].pos;
                const float ny = (vb[2] - va[2]) * (vc[0] - va[0]) - (vb[0] - va[0]) * (vc[2] - va[2]);
                CHECK(ny > 0.0f); // no flipped triangles
            }
        }
    }
}

namespace {

// Minimal valid GLB builder for testing authored LOD nodes and automatic LOD generation.
// `loose`: three vertices a triangle, none shared, curved both ways (without normals: shaded flat).
Bytes make_grid_glb(const std::vector<std::pair<std::string, int>>& node_grids, bool loose = false) {
    std::vector<u8> bin;
    auto push_bytes = [&](const void* data, size_t n) -> size_t {
        while (bin.size() % 4) bin.push_back(0);
        const size_t off = bin.size();
        bin.resize(off + n);
        std::memcpy(bin.data() + off, data, n);
        return off;
    };

    std::string views, accessors, meshes, nodes, scene_nodes;
    int bv = 0, acc = 0, mi = 0;
    for (const auto& [node_name, n] : node_grids) {
        std::vector<float> pos;
        std::vector<u32> idx;
        for (int y = 0; y <= n; ++y)
            for (int x = 0; x <= n; ++x) {
                pos.push_back(float(x) / float(n) * 2.0f - 1.0f);
                pos.push_back(0.5f + 0.1f * std::sin(float(x) * 0.2f) + (loose ? 0.1f * std::sin(float(y) * 0.3f + float(x) * 0.1f) : 0.0f));
                pos.push_back(float(y) / float(n) * 4.0f - 2.0f);
            }
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const u32 a = u32(y * (n + 1) + x), b = a + 1, c = a + u32(n + 1), d = c + 1;
                idx.push_back(a), idx.push_back(c), idx.push_back(b);
                idx.push_back(b), idx.push_back(c), idx.push_back(d);
            }
        if (loose) {
            std::vector<float> apart;
            for (u32& i : idx) {
                for (u32 k = 0; k < 3; ++k) apart.push_back(pos[i * 3 + k]);
                i = u32(apart.size() / 3 - 1);
            }
            pos = std::move(apart);
        }
        const size_t poff = push_bytes(pos.data(), pos.size() * sizeof(float));
        const size_t plen = pos.size() * sizeof(float);
        const size_t ioff = push_bytes(idx.data(), idx.size() * sizeof(u32));
        const size_t ilen = idx.size() * sizeof(u32);
        const int pbv = bv++, ibv = bv++;
        const int pacc = acc++, iacc = acc++;

        if (!views.empty()) views += ',';
        views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(poff) + ",\"byteLength\":" + std::to_string(plen) + "},"
                 "{\"buffer\":0,\"byteOffset\":" + std::to_string(ioff) + ",\"byteLength\":" + std::to_string(ilen) + "}";
        if (!accessors.empty()) accessors += ',';
        accessors += "{\"bufferView\":" + std::to_string(pbv) + ",\"componentType\":5126,\"count\":" + std::to_string(pos.size() / 3) +
                     ",\"type\":\"VEC3\"},"
                     "{\"bufferView\":" + std::to_string(ibv) + ",\"componentType\":5125,\"count\":" + std::to_string(idx.size()) +
                     ",\"type\":\"SCALAR\"}";
        if (!meshes.empty()) meshes += ',';
        meshes += "{\"primitives\":[{\"attributes\":{\"POSITION\":" + std::to_string(pacc) + "},\"indices\":" + std::to_string(iacc) +
                  ",\"material\":0}]}";
        if (!nodes.empty()) nodes += ',';
        nodes += "{\"name\":\"" + node_name + "\",\"mesh\":" + std::to_string(mi) + "}";
        if (!scene_nodes.empty()) scene_nodes += ',';
        scene_nodes += std::to_string(mi);
        ++mi;
    }
    while (bin.size() % 4) bin.push_back(0);
    std::string js = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[" + scene_nodes + "]}],"
                     "\"nodes\":[" + nodes + "],\"meshes\":[" + meshes + "],"
                     "\"materials\":[{\"name\":\"car_paint\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.1,0.1,1]}}],"
                     "\"accessors\":[" + accessors + "],\"bufferViews\":[" + views + "],"
                     "\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]}";
    while (js.size() % 4) js.push_back(' ');

    Bytes out;
    auto put32 = [&](u32 v) {
        for (int k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
    };
    out.insert(out.end(), {'g', 'l', 'T', 'F'});
    put32(2);
    put32(u32(12 + 8 + js.size() + 8 + bin.size()));
    put32(u32(js.size()));
    put32(0x4E4F534A);
    out.insert(out.end(), js.begin(), js.end());
    put32(u32(bin.size()));
    put32(0x004E4942);
    out.insert(out.end(), bin.begin(), bin.end());
    return out;
}

} // namespace

TEST(mesh_simplify_glb_authored_and_auto_lods) {
    // 1. Modder-authored LOD 0 / LOD 1 / LOD 2 nodes take precedence over auto-simplification.
    const Bytes authored_glb = make_grid_glb({{"LOD 0", 12}, {"LOD1_body", 6}, {"lod_2", 3}});
    GlbOptions opt;
    opt.generate_lods = true;
    const scene::Model authored = load_glb(authored_glb, opt, "authored");
    size_t body_tris[3]{}, env_tris[3]{};
    for (const scene::Mesh& m : authored.meshes) {
        CHECK(m.lod >= 0 && m.lod <= 2);
        if (m.name.rfind("body_env", 0) == 0) env_tris[m.lod] += m.indices.size() / 3;
        else body_tris[m.lod] += m.indices.size() / 3;
    }
    CHECK(body_tris[0] == 288 && body_tris[1] == 72 && body_tris[2] == 18);
    CHECK(env_tris[0] == 288 && env_tris[1] == 72 && env_tris[2] == 18);

    // 2. Single-LOD high-poly .glb (> 20,000 tris) auto-generates LOD 1 and LOD 2 when generate_lods = true,
    // leaving LOD 0 completely untouched.
    const Bytes hipoly_glb = make_grid_glb({{"BodyMesh", 110}}); // 24,200 triangles
    const scene::Model auto_m = load_glb(hipoly_glb, opt, "hipoly");
    size_t atris[3]{}, aenv[3]{};
    for (const scene::Mesh& m : auto_m.meshes) {
        CHECK(m.lod >= 0 && m.lod <= 2);
        if (m.name.rfind("body_env", 0) == 0) aenv[m.lod] += m.indices.size() / 3;
        else atris[m.lod] += m.indices.size() / 3;
    }
    CHECK(atris[0] == 24200);
    CHECK(atris[1] > 0 && atris[1] < atris[0]);
    CHECK(atris[2] > 0 && atris[2] < atris[1]);
    CHECK(aenv[0] == 24200 && aenv[1] > 0 && aenv[1] < aenv[0] && aenv[2] > 0 && aenv[2] < aenv[1]);

    // Default generate_lods = false leaves single-LOD model at LOD 0 only.
    const scene::Model plain = load_glb(hipoly_glb, GlbOptions{}, "hipoly_plain");
    for (const scene::Mesh& m : plain.meshes) CHECK(m.lod == 0);
}

TEST(mesh_simplify_glb_levels_in_the_file) {
    const auto tris = [](const scene::Model& m) {
        std::array<size_t, 3> n{};
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.name.rfind("body_env", 0) != 0) n[size_t(mesh.lod)] += mesh.indices.size() / 3;
        return n;
    };
    using Levels = std::array<size_t, 3>;
    // Coarser levels than the third are left out, not drawn over it.
    CHECK(tris(load_glb(make_grid_glb({{"LOD0", 12}, {"LOD1", 6}, {"LOD2", 3}, {"LOD3", 2}, {"LOD4", 1}}))) == (Levels{288, 72, 18}));
    // A file without a LOD 0 starts at its lowest.
    CHECK(tris(load_glb(make_grid_glb({{"LOD 1", 6}, {"LOD 2", 3}}))) == (Levels{72, 18, 0}));
    CHECK(tris(load_glb(make_grid_glb({{"LOD 2", 3}}))) == (Levels{18, 0, 0}));
    // Names that are no level.
    CHECK(tris(load_glb(make_grid_glb({{"lodge", 6}, {"LOD", 3}, {"lod1x", 3}}))) == (Levels{72 + 18 + 18, 0, 0}));
}

TEST(mesh_simplify_loose_triangles) {
    // Three vertices a triangle simplify as the shared ones do.
    const auto hood = [](bool loose) {
        scene::Mesh m = make_two_material_hood(100);
        if (loose) {
            std::vector<scene::Vertex> apart;
            for (u32& i : m.indices) apart.push_back(m.vertices[i]), i = u32(apart.size() - 1);
            m.vertices = std::move(apart);
        }
        return scene::simplify_mesh(m, 4000).indices.size() / 3;
    };
    const size_t shared = hood(false), loose = hood(true);
    CHECK(shared <= 4400);
    CHECK(loose <= shared + shared / 10);
}

TEST(mesh_simplify_glb_without_gain) {
    // Flat shading: every edge hard, nothing to collapse. LOD 0 alone, no copies of it.
    GlbOptions opt;
    opt.generate_lods = true;
    size_t lod0 = 0;
    for (const scene::Mesh& m : load_glb(make_grid_glb({{"Body", 110}}, true), opt).meshes) {
        CHECK(m.lod == 0);
        lod0 += m.name == "body" ? m.indices.size() / 3 : 0;
    }
    CHECK(lod0 == 24200);
}
