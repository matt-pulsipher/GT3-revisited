#include "race/billboards.h"

#include "base/log.h"
#include "formats/clut_animation.h"
#include "formats/gs_memory.h"
#include "formats/tex1.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>

namespace gt3r::race {

namespace {
float rdf(ByteSpan d, size_t o) {
    u32 v = rd32(d, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
} // namespace

void sprite_corners(const float (&s)[4], const float (&t)[4], float (&cx)[4], float (&cy)[4]) {
    const float smin = *std::min_element(s, s + 4), smax = *std::max_element(s, s + 4);
    const float tmin = *std::min_element(t, t + 4), tmax = *std::max_element(t, t + 4);
    for (int c = 0; c < 4; ++c) {
        cx[c] = std::fabs(s[c] - s[0]) <= 0.5f * (smax - smin) ? -1.0f : 1.0f;
        cy[c] = t[c] < 0.5f * (tmin + tmax) ? 1.0f : 0.0f;
    }
}

scene::Model Billboards::build_model(ByteSpan b, const std::string& name) {
    return build(b, name, nullptr, nullptr);
}

scene::Model Billboards::build(ByteSpan b, const std::string& name, std::vector<Sprite>* sprites_out, ClutTextures* clut_out) {
    std::vector<Sprite> sprites;
    ClutTextures clut;
    if (b.size() < 0x28 || std::memcmp(b.data(), "BLBd", 4) != 0) return {};
    u16 lists = rd16(b, 0x10), types = rd16(b, 0x14);
    u32 list_ptrs = rd32(b, 0x18), tex_off = rd32(b, 0x1C), type_off = rd32(b, 0x24);
    if (!lists || !types || list_ptrs + 4u * lists > b.size() || type_off + 16u * types > b.size()) return {};
    scene::Model model;
    model.name = name + "/billboards";
    // The sprites' UVs address the full power-of-two size of their texture (TEX0 TW / TH) while
    // the pictures are decoded to the REGION_CLAMP rectangle (Tex1::region_uv): Super Speedway's
    // poplars (96 of 128 texels, stored on their side) lost their tops.
    std::optional<Tex1> set;
    try {
        if (tex_off < b.size() && Tex1::is_tex1(b.subspan(tex_off))) {
            ByteSpan td = b.subspan(tex_off);
            Tex1 tex = Tex1::parse(td);
            set = tex;
            GsMemory gs;
            tex.upload(td, gs);
            // (Textures fed by CLUT animations: in the animations' state.)
            if (!tex.clut_animations.empty()) clut = ClutTextures(td, true);
            for (size_t i = 0; i < tex.textures.size(); ++i) {
                Tex1::Image img = tex.decode(gs, i);
                if (const std::vector<u32>* px = clut.rgba(u32(i)); px && px->size() == img.rgba.size()) img.rgba = *px;
                if (texture_pack::replace_decoded(td, i, img)) clut.erase(u32(i)); // a pack's picture: not animated
                scene::Texture t;
                t.name = name + "/billboard" + std::to_string(i);
                t.width = img.width, t.height = img.height;
                t.rgba = std::move(img.rgba);
                // (decode() already maps the GS alpha 0..0x80 to 0..255.)
                t.clamp_u = t.clamp_v = true;
                model.textures.push_back(std::move(t));
            }
        }
    } catch (const std::exception& e) {
        LOG_WARN("Billboards %s: %s", name.c_str(), e.what());
        return {};
    }
    // One mesh per list (one per slot 1 node), one primitive per texture.
    for (u16 l = 0; l < lists; ++l) {
        u32 lp = rd32(b, list_ptrs + 4u * l);
        if (!lp || lp + 4 > b.size()) continue;
        u32 n = rd32(b, lp);
        if (lp + 4 + 16ull * n > b.size()) continue;
        std::map<int, std::vector<u32>> by_tex;
        scene::Mesh mesh;
        mesh.name = "billboards" + std::to_string(l);
        mesh.node = l; // list l: slot 1 node l's billboards
        for (u32 k = 0; k < n; ++k) {
            size_t o = lp + 4 + 16ull * k;
            u16 type = rd16(b, o), param = rd16(b, o + 2);
            if (type >= types) continue;
            size_t to = type_off + 16ull * type;
            float w = rdf(b, to), h = rdf(b, to + 4);
            u32 uvp = rd32(b, to + 8), colp = rd32(b, to + 12);
            if (uvp + 32 > b.size() || colp + 16 > b.size()) continue;
            Sprite s{rdf(b, o + 4), rdf(b, o + 8), rdf(b, o + 12), w, h, {}, {}};
            // The corners' places follow their UVs, so the picture stands upright whichever order
            // a type lists them in (by column: Super Speedway's poplars, Smokey Mountain's
            // spectators; by row: most of Tahiti's): the corners on corner 0's side of the UV
            // rectangle are on the left (a type that lists the right side first is mirrored), the
            // smaller t on top.
            {
                float su[4], tv[4];
                for (int c = 0; c < 4; ++c) su[c] = rdf(b, uvp + 8 * c), tv[c] = rdf(b, uvp + 8 * c + 4);
                sprite_corners(su, tv, s.cx, s.cy);
            }
            int tex = int(param) - 1;
            if (tex < 0 || tex >= int(model.textures.size())) tex = model.textures.empty() ? -1 : 0;
            u32 base = u32(mesh.vertices.size());
            for (int c = 0; c < 4; ++c) {
                scene::Vertex v;
                v.uv[0] = rdf(b, uvp + 8 * c), v.uv[1] = rdf(b, uvp + 8 * c + 4);
                if (set && tex >= 0 && size_t(tex) < set->textures.size()) {
                    const std::array<float, 2> uv = set->region_uv(size_t(tex), v.uv[0], v.uv[1]);
                    v.uv[0] = uv[0], v.uv[1] = uv[1];
                }
                u32 rgba = rd32(b, colp + 4 * c);
                auto ch = [&](int sh) { return std::min<u32>(255, ((rgba >> sh) & 0xFF) * 2); }; // 0x80 = 1.0
                v.color = ch(0) | (ch(8) << 8) | (ch(16) << 16) | (ch(24) << 24);
                v.normal[1] = 1;
                mesh.vertices.push_back(v);
            }
            sprites.push_back(s);
            by_tex[tex].insert(by_tex[tex].end(), {base, base + 1, base + 2, base + 2, base + 1, base + 3});
        }
        if (mesh.vertices.empty()) continue;
        for (auto& [tex, idx] : by_tex) {
            scene::Primitive p;
            p.first_index = u32(mesh.indices.size());
            p.index_count = u32(idx.size());
            p.texture = tex;
            // Double-sided: the types' corner orders wind both ways. GT3's BLBd setup
            // (presentation §L2; GT4's the same) enables blending, GS ALPHA 0x44 and TEST ATE=1,
            // ATST=EQUAL, AREF=0x80, AFAIL=FB_ONLY: fully opaque texels (0x80) write depth while
            // semi-transparent texels (soft foliage and spectator edges, GT4's Route 5 streetlamp
            // flares) still blend without depth write.
            p.flags = scene::kAlphaBlend | scene::kAlphaTest | scene::kAlphaFailBlend | scene::kUnlit | scene::kDoubleSided;
            p.alpha_ref = (0x7F + 0.5f) / 128.0f;
            mesh.indices.insert(mesh.indices.end(), idx.begin(), idx.end());
            mesh.primitives.push_back(p);
        }
        model.meshes.push_back(std::move(mesh));
    }
    if (sprites.empty()) return {};
    // Initial placement (facing +z) so the per-mesh bounding spheres are right.
    size_t vi = 0;
    for (scene::Mesh& m : model.meshes)
        for (size_t k = 0; k < m.vertices.size(); k += 4) {
            const Sprite& s = sprites[vi / 4];
            for (int c = 0; c < 4; ++c) {
                m.vertices[k + c].pos[0] = s.x + s.cx[c] * s.w;
                m.vertices[k + c].pos[1] = s.y + s.cy[c] * s.h;
                m.vertices[k + c].pos[2] = s.z;
            }
            vi += 4;
        }
    if (sprites_out) *sprites_out = std::move(sprites);
    if (clut_out) *clut_out = std::move(clut);
    return model;
}

bool Billboards::load(render::GpuContext& ctx, ByteSpan b, const std::string& name) {
    sprites_.clear();
    verts_.clear();
    gpu_.reset();
    cluts_ = {};
    ClutTextures clut;
    scene::Model model = build(b, name, &sprites_, &clut);
    if (sprites_.empty()) return false;
    for (const scene::Mesh& m : model.meshes) verts_.insert(verts_.end(), m.vertices.begin(), m.vertices.end());
    gpu_ = std::make_unique<render::GpuModel>(ctx, model);
    if (!clut.empty()) {
        std::vector<gtm1::ClutSet> sets;
        sets.push_back({0, std::move(clut)}); // the model's textures are the set's records in order
        cluts_.add(gpu_.get(), std::move(sets));
    }
    LOG_INFO("Billboards %s: %zu sprites, %zu textures", name.c_str(), sprites_.size(), model.textures.size());
    return true;
}

void Billboards::add_items(std::vector<render::DrawItem>& items, const render::Vec3& right,
                           const std::vector<u16>* nodes, float fade, bool leaving) {
    if (!gpu_) return;
    render::Vec3 r{right.x, 0, right.z};
    float n = std::sqrt(r.x * r.x + r.z * r.z);
    if (n < 1e-4f) r = {1, 0, 0};
    else r = {r.x / n, 0, r.z / n};
    if (std::fabs(r.x - last_right_.x) + std::fabs(r.z - last_right_.z) > 1e-3f) { // re-face only when the camera turned
        last_right_ = r;
        for (size_t i = 0; i < sprites_.size(); ++i) {
            const Sprite& s = sprites_[i];
            for (int c = 0; c < 4; ++c) {
                scene::Vertex& v = verts_[i * 4 + size_t(c)];
                v.pos[0] = s.x + r.x * s.cx[c] * s.w;
                v.pos[1] = s.y + s.cy[c] * s.h;
                v.pos[2] = s.z + r.z * s.cx[c] * s.w;
                v.normal[0] = -r.z, v.normal[1] = 0, v.normal[2] = r.x;
            }
        }
        gpu_->update_vertices(verts_);
    }
    render::DrawItem it{gpu_.get(), {}, 0};
    // GT3 draws the billboards right after the view's scenery nodes, before the cars: the
    // semi-transparent texels (AFAIL FB_ONLY) write no depth, so a car behind a sprite covers
    // them, as with the scenery's passes without depth writes (DrawItem::in_order).
    it.in_order = true;
    it.nodes = nodes;
    it.fade = fade;
    it.fade_leaving = leaving;
    items.push_back(it);
}

} // namespace gt3r::race
