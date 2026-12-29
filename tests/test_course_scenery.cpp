// A course's scenery modelled in a 3D program: its textures and materials (course_native.h plain_source), from a .glb as
// such a program writes it to the course's own model block and back through the game's decoder.
#include "test_framework.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_limits.h"
#include "formats/course/course_native.h"
#include "formats/course/course_textures.h"
#include "formats/model/gltf.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "formats/tex1_writer.h"

#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace gt3r;
using namespace gt3r::course;

namespace {

// A course scenery to take the draw settings of: one pre-lit packet, textured or not.
Bytes scenery_like(bool textured) {
    gtm1::Source s;
    s.materials.push_back(Bytes(0x50, 0));
    gtm1::SourceChunk c;
    c.flags = textured ? 0 : 0x100;
    gtm1::SourcePacket p;
    p.mat = textured ? 1 : 0;
    p.gif = {0x8000, textured ? 0x301E4000u : 0x30164000u, 0x1412};
    p.strips = {3};
    p.pos = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    p.colors = {{0x80, 0x80, 0x80, 0x80}, {0x80, 0x80, 0x80, 0x80}, {0x80, 0x80, 0x80, 0x80}};
    p.uv = {{0, 0}, {1, 0}, {0, 1}};
    c.packets.push_back(p);
    s.chunks.push_back(c);
    gtm1::SourceNode n;
    n.sphere = {0, 0, 0, 2};
    n.program = {{0x04, {0}, 0}, {0x00, {}, 0}};
    s.nodes.push_back(n);
    return gtm1::write_gtm1(s);
}

// A .glb as a 3D program writes one: an exported empty layer beside a root named "scenery" made by hand with one mesh, a
// quad per material.
struct Glb {
    std::string materials, images, textures, samplers, prims, views, accessors;
    Bytes bin;
    int view_count = 0, accessor_count = 0, image_count = 0, material_count = 0;

    static void item(std::string& list, const std::string& x) { list += (list.empty() ? "" : ",") + x; }
    int view(const void* d, size_t n) {
        while (bin.size() % 4) bin.push_back(0);
        item(views, "{\"buffer\":0,\"byteOffset\":" + std::to_string(bin.size()) + ",\"byteLength\":" + std::to_string(n) + "}");
        const u8* b = static_cast<const u8*>(d);
        bin.insert(bin.end(), b, b + n);
        return view_count++;
    }
    int floats(const std::vector<float>& v, int comps) {
        const int at = view(v.data(), v.size() * 4);
        item(accessors, "{\"bufferView\":" + std::to_string(at) + ",\"componentType\":5126,\"count\":" + std::to_string(v.size() / size_t(comps)) +
                            ",\"type\":\"" + (comps == 4 ? "VEC4" : comps == 3 ? "VEC3" : "VEC2") + "\"}");
        return accessor_count++;
    }
    int image(const Bytes& file, const std::string& name, bool clamp = false) {
        const int at = view(file.data(), file.size());
        item(images, "{\"bufferView\":" + std::to_string(at) + ",\"mimeType\":\"image/png\",\"name\":\"" + name + "\"}");
        item(samplers, clamp ? "{\"wrapS\":33071,\"wrapT\":33071}" : "{}");
        const std::string n = std::to_string(image_count);
        item(textures, "{\"source\":" + n + ",\"sampler\":" + n + "}");
        return image_count++;
    }
    // A quad at height `y` whose corners' UVs are (0,0) (1,0) (0,1) (1,1), on a material of JSON `m`.
    void quad(float y, const std::string& m, const std::string& extra = "") {
        const int pos = floats({0, y, 0, 1, y, 0, 0, y, 1, 1, y, 1}, 3), uv = floats({0, 0, 1, 0, 0, 1, 1, 1}, 2);
        const u16 idx[6] = {0, 1, 2, 2, 1, 3};
        const int iv = view(idx, sizeof idx);
        item(accessors, "{\"bufferView\":" + std::to_string(iv) + ",\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}");
        const int ia = accessor_count++;
        item(materials, m);
        item(prims, "{\"attributes\":{\"POSITION\":" + std::to_string(pos) + ",\"TEXCOORD_0\":" + std::to_string(uv) + extra +
                        "},\"indices\":" + std::to_string(ia) + ",\"material\":" + std::to_string(material_count++) + "}");
    }
    Bytes file() {
        while (bin.size() % 4) bin.push_back(0);
        std::string js = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],\"nodes\":[{\"name\":\"sky\",\"extras\":{\"gt3r\":{"
                         "\"layer\":\"sky_part\"}}},{\"name\":\"scenery\",\"mesh\":0}],\"meshes\":[{\"primitives\":[" + prims + "]}],\"materials\":[" +
                         materials + "],\"images\":[" + images + "],\"textures\":[" + textures + "],\"samplers\":[" + samplers +
                         "],\"accessors\":[" + accessors + "],\"bufferViews\":[" + views + "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]}";
        while (js.size() % 4) js += ' ';
        Bytes out;
        auto put = [&](u32 v) {
            for (int k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
        };
        put(0x46546C67), put(2), put(u32(28 + js.size() + bin.size())), put(u32(js.size())), put(0x4E4F534A);
        out.insert(out.end(), js.begin(), js.end());
        put(u32(bin.size())), put(0x004E4942);
        out.insert(out.end(), bin.begin(), bin.end());
        return out;
    }
};

std::string textured(int texture, const std::string& more = "", const std::string& in_texture = "") {
    return "{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" + std::to_string(texture) + in_texture + "}}" + more + "}";
}

u32 rgb(u32 r, u32 g, u32 b, u32 a = 255) { return r | g << 8 | b << 16 | a << 24; }

const scene::Primitive* primitive_at(const scene::Model& m, float y, const scene::Mesh** of = nullptr) {
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives)
            if (p.index_count && mesh.vertices[mesh.indices[p.first_index]].pos[1] == y) {
                if (of) *of = &mesh;
                return &p;
            }
    return nullptr;
}

int worst(const std::vector<u32>& a, const scene::Texture& b) {
    int w = a.size() == b.rgba.size() ? 0 : 999;
    for (size_t i = 0; i < a.size() && i < b.rgba.size(); ++i)
        for (int k = 0; k < 32; k += 8) w = std::max(w, std::abs(int(a[i] >> k & 0xFF) - int(b.rgba.data()[i] >> k & 0xFF)));
    return w;
}

scene::Model decoded(const Bytes& block) {
    gtm1::Options o;
    o.gs_state = true;
    return gtm1::decode_gtm1(block, o, "own");
}

} // namespace

TEST(course_scenery_textures) {
    // Four colors; a smooth picture of many; one with holes; a wide one past the largest side.
    const std::vector<u32> checks = {rgb(255, 0, 0), rgb(0, 255, 0), rgb(0, 0, 255), rgb(250, 240, 20)};
    std::vector<u32> small, smooth, holes, wide;
    for (u32 y = 0; y < 16; ++y)
        for (u32 x = 0; x < 16; ++x) small.push_back(checks[(x / 8) + 2 * (y / 8)]);
    for (u32 y = 0; y < 64; ++y)
        for (u32 x = 0; x < 64; ++x) smooth.push_back(rgb(x * 4, y * 4, 60)), holes.push_back(rgb(40, 160, 40, (x / 8 + y / 8) & 1 ? 255 : 0));
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 2048; ++x) wide.push_back(x < 1024 ? rgb(200, 30, 30) : rgb(30, 30, 200));
    Glb g;
    const int t_small = g.image(encode_png(16, 16, small), "small"), t_smooth = g.image(encode_png(64, 64, smooth), "smooth", true),
              t_holes = g.image(encode_png(64, 64, holes), "holes"), t_wide = g.image(encode_png(2048, 8, wide), "wide");
    g.quad(0, textured(t_small, ",\"doubleSided\":true"));
    g.quad(1, textured(t_smooth));
    g.quad(2, textured(t_holes, ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5"));
    g.quad(3, textured(t_holes, ",\"alphaMode\":\"BLEND\""));
    g.quad(4, "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.5,0.2140411,0,1]}}"); // (linear: 188, 127, 0 as shown)
    g.quad(5, textured(t_wide));
    g.quad(6, textured(t_holes)); // (opaque: no holes)
    g.quad(7, textured(t_small, "", ",\"extensions\":{\"KHR_texture_transform\":{\"scale\":[4,2],\"offset\":[0.5,0.25],\"rotation\":1.5707963}}"));
    // A material of the exported scenery, its picture the copy written as seen: not brightened twice.
    g.quad(8, textured(t_small, ",\"extras\":{\"gt3r\":{\"flags\":[\"vertexColor2x\"],\"texelScale\":1.9921875}}"));
    const Bytes file = g.file();
    for (const bool like_textured : {false, true}) {
        std::array<scene::Model, kSlotCount> models;
        const std::array<Bytes, kSlotCount> sections = course_sections_from_glb(file, {kSlotScenery}, &models, scenery_like(like_textured));
        const scene::Model m = decoded(sections[kSlotScenery]);
        auto texture = [&](const scene::Primitive* p) -> const scene::Texture& {
            static const scene::Texture none;
            return p && p->texture >= 0 ? m.textures[size_t(p->texture)] : none;
        };
        auto flags = [&](const scene::Primitive* p) { return p ? p->flags : ~0u; };
        const scene::Mesh* mesh = nullptr;
        const scene::Primitive* p = primitive_at(m, 0, &mesh);
        CHECK(p && worst(small, texture(p)) == 0 && (flags(p) & scene::kDoubleSided) && !(flags(p) & (scene::kAlphaBlend | scene::kAlphaTest)));
        if (p) {
            const scene::Vertex& v = mesh->vertices[mesh->indices[p->first_index]];
            CHECK(v.color == 0xFFFFFFFF);
        }
        p = primitive_at(m, 1);
        CHECK(p && worst(smooth, texture(p)) <= 16 && texture(p).clamp_u && texture(p).clamp_v && !(flags(p) & scene::kDoubleSided));
        p = primitive_at(m, 2);
        CHECK(p && worst(holes, texture(p)) <= 1 && (flags(p) & scene::kAlphaTest) && !(flags(p) & scene::kAlphaBlend) && std::fabs(p->alpha_ref - 0.5f) < 0.01f);
        p = primitive_at(m, 3);
        CHECK(p && (flags(p) & scene::kAlphaBlend) && (flags(p) & scene::kNoDepthWrite));
        p = primitive_at(m, 4, &mesh);
        CHECK(p && p->texture < 0 && mesh->vertices[mesh->indices[p->first_index]].color == rgb(188, 127, 0));
        p = primitive_at(m, 5);
        CHECK(p && texture(p).width == 1024 && texture(p).height == 8);
        p = primitive_at(m, 6);
        CHECK(p && texture(p).width == 64 && texture(p).rgba.data()[0] == rgb(40, 160, 40) && !(flags(p) & scene::kAlphaTest));
        p = primitive_at(m, 7, &mesh);
        CHECK(p != nullptr);
        for (u32 i = 0; p && i < p->index_count; ++i) {
            const scene::Vertex& v = mesh->vertices[mesh->indices[p->first_index + i]];
            const float u0 = -v.pos[0], v0 = -v.pos[2]; // (the quad's own UVs: its corners)
            CHECK(std::fabs(v.uv[0] - (2 * v0 + 0.5f)) < 1e-5f && std::fabs(v.uv[1] - (-4 * u0 + 0.25f)) < 1e-5f);
        }
        p = primitive_at(m, 8, &mesh);
        CHECK(p && !(flags(p) & scene::kVertexColor2x) && worst(small, texture(p)) == 0 && mesh->vertices[mesh->indices[p->first_index]].color == 0xFFFFFFFF);
        // The see-through quad last; every set within the GS's addresses; the wide picture kept for a texture pack.
        CHECK(!m.meshes.empty() && !m.meshes.back().primitives.empty() && (m.meshes.back().primitives[0].flags & scene::kAlphaBlend));
        std::array<const scene::Model*, kSlotCount> sources{};
        sources[kSlotScenery] = &models[kSlotScenery];
        const Ps2Report report = check_ps2_limits(sections, {}, sources);
        CHECK(report.pictures.size() == 1 && report.pictures[0].width == 2048);
    }
    // A JPEG is refused, saying which picture and what to do.
    Glb j;
    const int t = j.image({0xFF, 0xD8, 0xFF, 0xE0, 0, 0, 0, 0}, "grass");
    j.quad(0, textured(t));
    std::string why;
    try {
        course_sections_from_glb(j.file(), {kSlotScenery}, nullptr, scenery_like(true));
    } catch (const FormatError& e) {
        why = e.what();
    }
    CHECK(why.find("\"grass\" is a JPEG") != std::string::npos && why.find("export with PNG pictures") != std::string::npos);
}

// The sets hold the game's largest at most: pictures go into as many sets as they need, each drawn with its own.
TEST(course_scenery_texture_sets) {
    Glb g;
    std::vector<u32> colors;
    for (u32 i = 0; i < 12; ++i) {
        colors.push_back(rgb(20 * i, 255 - 20 * i, 10 * i));
        std::vector<u32> pic(256 * 256, colors.back());
        for (u32 k = 0; k < 40; ++k) pic[k] = rgb(k, k, k); // (256 colors' worth)
        g.quad(float(i), textured(g.image(encode_png(256, 256, pic), "p" + std::to_string(i))));
    }
    scene::Model own = load_glb_model(g.file(), "scenery");
    // `like` with a set of 1,000 blocks or so: three 256 x 256 pictures of 256 colors fit one.
    gtm1::Source like = gtm1::source_of(gtm1::Gtm1::parse(scenery_like(true)));
    tex1::Source big;
    tex1::Texture t;
    t.psm = u32(Psm::T8), t.width = 512, t.height = 512, t.tex0 = u64(1) << 34 | u64(1) << 61;
    std::vector<u32> ramp(512 * 512);
    for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = rgb(u32(i) & 0xFF, u32(i >> 8) & 0xFF, 0);
    encode_texture(t, big, ramp, 512, 512, 512, 512);
    big.textures.push_back(t);
    like.texsets.push_back(tex1::write_tex1(big)), like.texset_table = {0};
    const u32 capacity = tex1::set_blocks(like.texsets[0]);
    const gtm1::Source made = plain_source(own, gtm1::write_gtm1(like));
    CHECK(made.texsets.size() > 2 && made.texsets.size() < 12 && made.texset_table.size() == made.texsets.size());
    for (const Bytes& s : made.texsets) CHECK(tex1::set_blocks(s) <= capacity);
    const scene::Model m = decoded(gtm1::write_gtm1(made));
    for (u32 i = 0; i < 12; ++i) {
        const scene::Primitive* p = primitive_at(m, float(i));
        CHECK(p && p->texture >= 0 && m.textures[size_t(p->texture)].rgba.data()[128 * 256 + 128] == colors[i]);
    }
}
