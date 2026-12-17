#include "render/view3d.h"

#include "base/file.h"
#include "base/log.h"
#include "formats/png_writer.h"
#include "platform/render_scale.h"
#include "render/frame_gen.h"
#include "render/gpu_timing.h"
#include "render/guard_band.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace gt3r::render {

namespace {

// The depth targets' clear: the far plane (the depth is reversed, see render::perspective).
constexpr float kFarDepth = 0.0f;

// Uniform blocks; layouts match model.vert / model.frag (std140).
struct VertexUniforms {
    float mvp[16];
    float model[16];
    float normal_mat[16];
    float view_z[4]; // the view matrix's z row (eye-space z of a world point)
    float fog[4];    // GT3 fog: x distance A, y 1 - minimum visibility, z = 1 on; w > 0: GT3's
                     // guard band (DrawItem::guard_band), its near plane in the item's eye space
    float far_clip[4]; // x > 0: GT3's far plane in the item's eye space (DrawOptions::far_clip)
    float spin_axis[4];  // DrawItem::spin_turn's copies (model space): the axle, w the turn between copies
    float spin_pivot[4]; // a point on the axle
};
// model.vert's VertexLighting (slot 1): GT3's VU lighting per vertex.
struct VertexLighting {
    float eye_dir[4]; // towards the viewer (world), w = 1: on; w = 2: the viewer's position (local
                      // viewer); w = 3 / 4: environment pass kind 2 / 3, xyz = the camera's position
    float light_dir[4][4];
    float light_diffuse[4][4];
    float light_specular[4][4];
    float light_ambient[4];
    float mat_ambient[4];
    float mat_diffuse[4];
    float mat_specular[4];
    float mat_emission[4];
    // Environment passes: the VU's rows (kind 2: the view rotation, x the modelview scale; kind 3:
    // the panorama's yaw), the weight rows C0 / C1, and kind 3's constants (x = 0.875 - (g + 1) / 8,
    // y = EC0 / 6, z = 0.5 + EC4).
    float env_rows[3][4];
    float env_c0[4];
    float env_c1[4];
    float env_pano[4];
    float vertex_color[4]; // x = 1: the RGB are GS bytes, scaled by 255/128 (scene::kVertexColor2x)
};
struct FragmentUniforms {
    float light_dir[4];
    float camera_pos[4];
    float params[4]; // alpha ref, unlit, env strength, flat colour
    float flat_color[4]; // wireframe colour; mode 6: the taps' Gaussian spreads; mode 5: w = 1 the haze at the field's size
    float fog_color[4];  // rgb, w = enabled
    float fog_params[4]; // start, 1 / (end - start), max amount
    float tint[4];       // final colour multiplier
    float view_row0[4];  // rows 0 and 1 of the view matrix (sphere-mapped primitives)
    float view_row1[4];
    float grade[4];      // colour-grade curve g (rgb), saturation (w; 0 = off)
    float light_ambient[4]; // rgb, w: 1 = GT3 car lighting
    float light_diffuse[4]; // rgb
    float env_sky[4];       // rgb, w: reflection Fresnel C1
    float env_horizon[4];
    float env_ground[4];
    float light_specular[4]; // rgb
    float mat_ambient[4];    // rgb, w: 1 = material valid
    float mat_diffuse[4];    // rgb, w: scale
    float mat_specular[4];   // rgb, w: exponent (0 = none)
    float mat_emission[4];
    float light2_dir[4]; // w: 1 = enabled
    float light2_diffuse[4];
    float light2_specular[4];
    float light3_dir[4];
    float light3_diffuse[4];
    float light3_specular[4];
    float light4_dir[4];
    float light4_diffuse[4];
    float light4_specular[4];
    float grade2[4]; // x black, y white, z 1 = saturation before the curve, w 1 = alpha = coverage
    float env_c0[4]; // reflection weight rows (scene::Primitive::env_c0/c1); c0.w = 1: valid
    float env_c1[4]; // car reflection passes: w = scene::Primitive::under_alpha (params x: under_ref)
    float output[4]; // x = 1: quantise the colour to 5 bits per channel (DrawOptions::quantize_rgb5);
                     // y = 1: the vertex colour is linear in screen space (DrawItem::guard_band);
                     // z = 1: the bound texture filtered as the GS does (DrawItem::gs_bilinear);
                     // w = 1: a car reflection drawn only below full reflectivity (kDestAlphaTest)
    float wheel_blur[4];  // DrawItem::wheel_blur: x mode, y the rim's mip level; z DrawItem::fade (0 = none, < 0 fade_leaving's); w spin copies' cells
    float wheel_steps[4]; // DrawItem::wheel_steps
    float uv_region[4];   // scene::Primitive::uv_region (the model's textures; zero: none)
    float picture[4];     // DrawOptions::picture_scale: the colour c leaves as c + c x - y (0, 0: as it is)
};
// model.vert's and model.frag's GBUF uniforms (slot 2 of the vertex shader's, slot 1 of the fragment shader's): the scene's
// pass writing the lighting passes' G-buffer (gbuffer.glsl, PipelineKey::gbuf 2), what CinemaPass::encode_aux pushes.
struct GbufVertexUniforms {
    float mv[16];        // object -> view
    float normal_mv[16]; // its normal matrix
    float prev_mvp[16];  // object -> the previous frame's clip space (without the jitter)
};
struct GbufFragUniforms {
    float params[4];   // x the player's own car nearer than this (m): what nothing wrote; y roughness, z the material class,
                       // w 1 = the previous frame's positions are valid
    float view_up[4];  // xyz the world's +Y in view space; w the clearcoat / metal mask, or 1 = a wet road
    float inv_res[4];  // xy 1 / the picture's size; zw the jitter (UV)
    float mat_diff[4]; // rgb the diffuse tint; w 1 = the clearcoat mask from the texel and vertex alpha
};
struct FastFragmentUniforms {
    float params[4];    // x: alpha ref (<0 off, >=2 inverted), y: unlit, z: guard_band
    float fog_color[4]; // rgb: fog colour * 255, w: fog enabled
    float picture[4];   // x: (1 + picture_x) / 255, y: picture_y, z: sampler anisotropy (FAST_UVR)
    float uv_region[4]; // FAST_UVR only
    float tex_size[4];  // FAST_UVR only: xy size in texels, zw 1 / size (first 48B for FAST, 80B for FAST_UVR)
};

// Frustum planes of `vp` (clip depth 0..w, far..near): w+x, w-x, w+y, w-y, z, w-z, normalised.
void frustum_planes(const Mat4& vp, float planes[6][4]) {
    for (int i = 0; i < 4; ++i) {
        float r0 = vp.at(0, i), r1 = vp.at(1, i), r2 = vp.at(2, i), r3 = vp.at(3, i);
        planes[0][i] = r3 + r0, planes[1][i] = r3 - r0, planes[2][i] = r3 + r1;
        planes[3][i] = r3 - r1, planes[4][i] = r2, planes[5][i] = r3 - r2;
    }
    for (int k = 0; k < 6; ++k) {
        float* p = planes[k];
        float l = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (l > 0)
            for (int i = 0; i < 4; ++i) p[i] /= l;
    }
}

// `a` is the identity (as most items' and meshes' transforms are): place() then skips the products.
inline bool mat4_is_id(const Mat4& a) {
    return a.m[0] == 1.0f && a.m[5] == 1.0f && a.m[10] == 1.0f && a.m[15] == 1.0f &&
           a.m[1] == 0.0f && a.m[2] == 0.0f && a.m[3] == 0.0f && a.m[4] == 0.0f &&
           a.m[6] == 0.0f && a.m[7] == 0.0f && a.m[8] == 0.0f && a.m[9] == 0.0f &&
           a.m[11] == 0.0f && a.m[12] == 0.0f && a.m[13] == 0.0f && a.m[14] == 0.0f;
}

// The sphere lies wholly beyond one of the planes (frustum_planes).
inline bool sphere_outside_frustum(const float planes[6][4], const Vec3& c, float r) {
    const float nr = -(r + 1e-3f);
    for (int k = 0; k < 6; ++k) {
        const float* p = planes[k];
        if (p[0] * c.x + p[1] * c.y + p[2] * c.z + p[3] < nr) return true;
    }
    return false;
}

// A mesh where an item puts it: its world transform, bounding sphere and distance from the eye.
struct Placed {
    Mat4 world;
    Vec3 center;
    float radius = 0, dist = 0;
    float scale = 1; // the world transform's largest axis scale
};
Placed place(const DrawItem& item, const GpuModel::MeshInfo& mesh, const Vec3& eye) {
    Placed m;
    const bool mesh_id = mat4_is_id(mesh.transform);
    const bool item_id = mat4_is_id(item.transform);
    m.world = mesh_id ? item.transform : (item_id ? mesh.transform : (item.transform * mesh.transform));
    m.center = (mesh_id && item_id) ? mesh.center : m.world.transform_point(mesh.center);
    if (mesh_id && item_id) {
        m.scale = 1.0f;
    } else {
        float sc2 = 0.0f;
        for (int col = 0; col < 3; ++col) {
            const float x = m.world.at(0, col), y = m.world.at(1, col), z = m.world.at(2, col);
            sc2 = std::max(sc2, x * x + y * y + z * z);
        }
        m.scale = std::sqrt(sc2);
    }
    m.radius = mesh.radius * m.scale;
    m.dist = length(m.center - eye);
    return m;
}

int item_lod(const DrawItem& item, const DrawOptions& opt) { return item.lod == -2 ? opt.lod : item.lod; }

// A point's depth in front of the eye (the view's -z).
float eye_depth(const Mat4& view, const Vec3& p) {
    return -(view.at(2, 0) * p.x + view.at(2, 1) * p.y + view.at(2, 2) * p.z + view.at(2, 3));
}

// Whether model.frag's PLAIN variant draws a primitive (PipelineKey::plain): no per-fragment fog,
// no environment but a course's per-vertex one, GT3's lighting per vertex or none.
bool plain_pass(const DrawItem& item, const scene::Primitive& p, const DrawOptions& opt) {
    if ((opt.fog && !opt.fog_gt3) || (p.flags & scene::kDepthOnly)) return false;
    if (p.flags & scene::kEnvironmentMap) {
        const bool textured =
            item.texture || (p.texture >= 0 && item.model->textures()[size_t(p.texture)].texture != nullptr);
        if (!item.sphere_map || !textured || p.env_kind == 0) return false;
    }
    return (p.flags & scene::kUnlit) || p.material.valid;
}

// Whether an item resets the depth after it (DrawItem::depth_reset: the pass needs the quad).
bool has_depth_reset(const std::vector<DrawItem>& items) {
    return std::any_of(items.begin(), items.end(), [](const DrawItem& i) { return i.depth_reset; });
}

// How much nearer an item's depth is than its distance for the clip planes (DrawItem::modelview_scale
// x DrawItem::depth_scale).
float clip_scale(const DrawItem& item) { return std::max(item.modelview_scale * item.depth_scale, 1e-6f); }

// The draw distance and frustum culling of encode, and GT3's far plane: its VU culls what lies
// wholly beyond.
bool culled(const DrawItem& item, const Placed& m, const DrawOptions& opt, const float planes[6][4], const Mat4& view) {
    if (item.background || item.helper) return false;
    const float max_dist = item.draw_distance >= 0 ? item.draw_distance : opt.draw_distance;
    if (max_dist > 0 && m.dist - m.radius > max_dist) return true;
    const float far = item_far(item, opt);
    if (far > 0 && eye_depth(view, m.center) - m.radius > far) return true;
    if (opt.frustum_cull)
        for (int k = 0; k < 6; ++k) {
            const float* p = planes[k];
            if (p[0] * m.center.x + p[1] * m.center.y + p[2] * m.center.z + p[3] < -m.radius) return true;
        }
    return false;
}

// Calls f(i) for the item's meshes (indices into its model's meshes()) in draw order: the meshes
// of DrawItem::nodes in the list's order, or every mesh in model order.
template <class F>
void for_each_mesh(const DrawItem& item, F&& f) {
    if (!item.nodes) {
        for (size_t i = 0; i < item.model->meshes().size(); ++i) f(i);
        return;
    }
    for (u16 n : *item.nodes)
        for (u32 i : item.model->node_meshes(n)) f(size_t(i));
}

// DrawItem::far_whole: whether any of the item's meshes reaches past GT3's far plane.
bool reaches_past_far(const DrawItem& item, const DrawOptions& opt, const Mat4& view, const Vec3& eye) {
    const float far = item_far(item, opt);
    if (!item.far_whole || far <= 0) return false;
    const int lod = item_lod(item, opt);
    bool past = false;
    for_each_mesh(item, [&](size_t i) {
        const GpuModel::MeshInfo& mesh = item.model->meshes()[i];
        if (past || (lod >= 0 && mesh.lod != lod)) return;
        const Placed m = place(item, mesh, eye);
        past = eye_depth(view, m.center) + m.radius > far;
    });
    return past;
}

// Whether a sphere is past the near plane, before the far plane (far_w > 0) and inside the guard
// band (|x|, |y| <= 2 w) of `vp`: none of its triangles is clipped.
bool inside_guard_band(const Mat4& vp, const Vec3& c, float r, float near_w, float far_w) {
    // The planes w - near, 2 w - x, 2 w + x, 2 w - y, 2 w + y, far - w (positive inside).
    const float kw[6] = {1, 2, 2, 2, 2, -1}, kx[6] = {0, -1, 1, 0, 0, 0}, ky[6] = {0, 0, 0, -1, 1, 0};
    for (int k = 0; k < (far_w > 0 ? 6 : 5); ++k) {
        float p[4];
        for (int i = 0; i < 4; ++i) p[i] = kw[k] * vp.at(3, i) + kx[k] * vp.at(0, i) + ky[k] * vp.at(1, i);
        if (k == 0) p[3] -= near_w;
        if (k == 5) p[3] += far_w;
        const float l = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (p[0] * c.x + p[1] * c.y + p[2] * c.z + p[3] < r * l) return false;
    }
    return true;
}

} // namespace

float item_far(const DrawItem& item, const DrawOptions& opt) {
    if (opt.far_clip <= 0 || item.background || item.helper) return 0;
    return opt.far_clip / clip_scale(item);
}

void View3D::Streamed::release(SDL_GPUDevice* dev) {
    if (vb) SDL_ReleaseGPUBuffer(dev, vb);
    if (ib) SDL_ReleaseGPUBuffer(dev, ib);
    if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
}

bool View3D::Streamed::upload(SDL_GPUDevice* dev, SDL_GPUCommandBuffer* cmd, const void* verts, u32 vsize,
                              const void* idx, u32 isize) {
    auto grow = [&](SDL_GPUBuffer*& buf, u32& cap, u32 size, SDL_GPUBufferUsageFlags usage) {
        if (buf && cap >= size) return true;
        if (buf) SDL_ReleaseGPUBuffer(dev, buf);
        SDL_GPUBufferCreateInfo bi{};
        bi.usage = usage;
        bi.size = std::max(size, cap * 2);
        buf = SDL_CreateGPUBuffer(dev, &bi);
        cap = buf ? bi.size : 0;
        return buf != nullptr;
    };
    const u32 ioff = (vsize + 15u) & ~15u, total = ioff + isize;
    if (!grow(vb, vb_size, vsize, SDL_GPU_BUFFERUSAGE_VERTEX) || !grow(ib, ib_size, isize, SDL_GPU_BUFFERUSAGE_INDEX))
        return false;
    if (!tb || tb_size < total) {
        if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = std::max(total, tb_size * 2);
        tb = SDL_CreateGPUTransferBuffer(dev, &ti);
        tb_size = tb ? ti.size : 0;
        if (!tb) return false;
    }
    auto* p = static_cast<u8*>(SDL_MapGPUTransferBuffer(dev, tb, true));
    if (!p) return false;
    std::memcpy(p, verts, vsize);
    std::memcpy(p + ioff, idx, isize);
    SDL_UnmapGPUTransferBuffer(dev, tb);
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src{tb, 0};
    SDL_GPUBufferRegion dst{vb, 0, vsize};
    SDL_UploadToGPUBuffer(cp, &src, &dst, true); // (the last frame's draws may still read them)
    src.offset = ioff;
    dst = {ib, 0, isize};
    SDL_UploadToGPUBuffer(cp, &src, &dst, true);
    SDL_EndGPUCopyPass(cp);
    return true;
}

std::array<u8, 3> post_grade_pixel(const DrawOptions::PostGrade& g, u8 r, u8 gr, u8 b) {
    const float d = g.white - g.black, inv = d == 0 ? 0.0f : 1.0f / d;
    auto table = [&](float i, int c) {
        if (g.own_table) return float(g.table[size_t(i)][size_t(c)]);
        float t = (i / 255.0f - g.black) * inv;
        if (i > 0.5f) t = std::clamp(t, 0.0f, 1.0f); // entry 0 unclamped
        const float k = std::clamp(g.curve[c], 0.0f, 1.0f);
        return std::floor(std::clamp(255.0f * (t * t + 2.0f * k * t * (1.0f - t)), 0.0f, 255.0f));
    };
    const float in[3] = {float(r), float(gr), float(b)}, w[3] = {0.30f, 0.59f, 0.11f};
    const float sp = std::min(128.0f * g.saturation, 255.0f), m = std::max(128.0f - sp, 0.0f);
    std::array<u8, 3> out{};
    for (int c = 0; c < 3; ++c) {
        float sum = 0;
        for (int k = 0; k < 3; ++k) {
            const float mk = c == k ? std::floor(std::clamp(sp + m * w[k], 0.0f, 255.0f)) : std::floor(m * w[k]);
            sum += std::floor(table(in[k], c) * mk / 128.0f);
        }
        out[size_t(c)] = u8(std::min(sum, 255.0f));
    }
    return out;
}

std::array<u8, 3> gs_pixel(const float texel[3], const float color[3], const u8 fog[3], float f) {
    std::array<u8, 3> out{};
    for (int c = 0; c < 3; ++c) {
        const float t = std::floor(texel[c] + 0.05f); // the filtered texel
        const float m = std::min(std::floor(t * color[c] / 128.0f + 1e-3f), 255.0f); // MODULATE
        const float fc = fog[c];
        out[size_t(c)] = u8(std::floor(fc + (m - fc) * (f / 256.0f) + 1e-3f));
    }
    return out;
}

// The FIX of DrawOptions::picture_scale's multiply: min(255, 128 x scale); 128 (none) below 1.
static int picture_fix(float scale) { return std::clamp(int(std::floor(128.0f * scale)), 128, 255); }

// The two multiplies on a pixel as model.frag does them, c + c x - y (c and y in 0..1): the item's own (Cd x pre) >> 7, then the
// picture's (Cd x fix) >> 7. Exact where the GS's results lie on a line: fix 255 alone, 2 c - 1; pre 127 alone, c - 1; both,
// 2 c - 3 (levels 0..128, all a half-strength frame holds). A pass that adds to the frame adds its share at the line's slope
// (x 255 / 128 for a slope of 2: the rounded sum is the GS's for shares below 64). Otherwise the product, rounded where it is
// stored.
static void picture_coefficients(int pre, int fix, bool adds, float& x, float& y) {
    if (pre == 127 && fix == 255) x = adds ? 127.0f / 128.0f : 1.0f, y = adds ? 0.0f : 3.0f / 255.0f;
    else if (pre == 127 && fix == 128) x = 0, y = adds ? 0.0f : 1.0f / 255.0f;
    else if (!adds && pre == 128 && fix == 255) x = 1, y = 1.0f / 255.0f;
    else x = float(pre) * float(fix) / 16384.0f - 1.0f, y = 0;
}

float picture_multiply_level(u8 level, float scale, bool adds, int pre_fix) {
    float x, y;
    picture_coefficients(std::clamp(pre_fix, 0, 255), picture_fix(scale), adds, x, y);
    const float c = float(level);
    return std::clamp(c + c * x - y * 255.0f, 0.0f, 255.0f);
}

u8 gs_bilinear_texel(const u8* px, int w, int h, float u, float v) {
    const float tu = u - 0.5f, tv = v - 0.5f, iu = std::floor(tu), iv = std::floor(tv);
    const int fu = std::min(int(std::floor((tu - iu) * 16.0f + 1e-3f)), 15);
    const int fv = std::min(int(std::floor((tv - iv) * 16.0f + 1e-3f)), 15);
    auto at = [&](int x, int y) { return int(px[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))]); };
    auto lerp = [](int a, int b, int f) { return a + (((b - a) * f) >> 4); }; // (an arithmetic shift: floor)
    const int x = int(iu), y = int(iv);
    return u8(lerp(lerp(at(x, y), at(x + 1, y), fu), lerp(at(x, y + 1), at(x + 1, y + 1), fu), fv));
}

std::array<float, 2> region_uv(const float uv[2], const float region[4], const float tex_size[2],
                               const float duv_dx[2], const float duv_dy[2], float max_anisotropy) {
    const bool on[2] = {region[2] > region[0], region[3] > region[1]};
    if (!on[0] && !on[1]) return {uv[0], uv[1]};
    const float dx[2] = {duv_dx[0] * tex_size[0], duv_dx[1] * tex_size[1]};
    const float dy[2] = {duv_dy[0] * tex_size[0], duv_dy[1] * tex_size[1]};
    const float lx = std::hypot(dx[0], dx[1]), ly = std::hypot(dy[0], dy[1]);
    const float major = std::max(lx, ly), minor = std::min(lx, ly);
    const float taps = std::clamp(major / std::max(minor, 1e-6f), 1.0f, std::max(max_anisotropy, 1.0f));
    const float level = max_anisotropy < 0.5f ? 1.0f : std::exp2(std::ceil(std::log2(std::max(major / taps, 1.0f))));
    const float spread = taps > 1.0f ? 1.0f - 1.0f / std::ceil(taps) : 0.0f;
    const float* dom = lx >= ly ? dx : dy;
    std::array<float, 2> out{uv[0], uv[1]};
    for (int k = 0; k < 2; ++k) {
        if (!on[k]) continue;
        const float along = std::fabs(dom[k]) * spread;
        const float inset = (0.5f * level + 0.5f * along) / tex_size[k];
        const bool lo_in = region[k] > 0.0f, hi_in = region[k + 2] < 1.0f;
        const float mid = 0.5f * (region[k] + region[k + 2]);
        const float lo = lo_in ? std::min(region[k] + inset, hi_in ? mid : region[k + 2]) : region[k];
        const float hi = hi_in ? std::max(region[k + 2] - inset, lo_in ? mid : region[k]) : region[k + 2];
        out[size_t(k)] = std::clamp(uv[k], lo, hi);
    }
    return out;
}

int spin_copy_at(int x, int y, int sample, int cells) {
    static constexpr int kCells[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    return kCells[(y & 3) * 4 + (x & 3)] * cells / 16 + cells * sample;
}

int spin_copy_count(float spread_px, float radius_px, int samples, float gap) {
    samples = std::max(samples, 1);
    gap = std::max(gap, 1.5f); // (the pattern has 16 cells)
    int n = samples;
    const float most = std::min(96.0f, radius_px) / gap; // (copies a gap apart over a radian)
    const float cells = 24.0f / gap;
    while (float(2 * n) <= most && float(2 * n) <= cells * float(samples) && spread_px > gap * float(n)) n *= 2;
    return n;
}

int spin_copy_period(int cells) { return cells <= 1 ? 1 : cells <= 4 ? 2 : 4; }

std::array<u8, 3> sheen_vertex_bytes(const scene::Material& m, const Vec3& light, const float light_spec[3],
                                     const Vec3& viewer, const Vec3& pos, const Vec3& normal) {
    const Vec3 d = pos - viewer;
    const Vec3 r = d - normal * (2.0f * dot(d, normal));
    const float len = std::max(length(d), 1e-6f);
    const float c = std::max(dot(normalize(light), r) / len, 0.0f);
    // The program (exponent) comes from the shininess alone; Ms = 0 just adds nothing.
    const float p = m.shininess < 6 ? 4.0f : m.shininess < 12 ? 8.0f : 16.0f;
    std::array<u8, 3> out{};
    for (int i = 0; i < 3; ++i) {
        float b = std::floor(light_spec[i] * m.specular[i] * 128.0f * m.scale * std::pow(c, p));
        out[size_t(i)] = u8(int(std::fmod(b, 256.0f)));
    }
    return out;
}

// presentation §G17. GT3's lens (its race +0x97CC object): a film 1.333 (0x34FCF0) times as wide
// as high whose diagonal is the focal length, 0.001 m per mm (0x34FF90); the focal length f at
// the view's zoom from the projection's vertical scale; the focus s; one line of its 448-line frame
// on the film as the unit of blur. The near side: blurs 2^k lines, k from trunc(log2(4 + 1)) (the
// largest, 4) down to 0, each at d = f^2 s / (f^2 + N r c (s - f)) and drawn from the last one's
// distance on (the first from the eye); a distance before the near plane is skipped. Then the
// sharp picture from the last. The far side: 2^(k/2) lines, k = 0, 1, ... up to 8 lines, level
// k / 2, at weight 1/2 for even k (a mix of two levels) and 1 for odd k, each from
// d = f^2 s / (f^2 - N r c (s - f)) on, until a distance passes the far plane or turns negative
// (past the hyperfocal distance: everything beyond is in focus). With ln 2 (0x34FF9C, 0x34FFA0).
std::vector<DofLayer> dof_layers(const DrawOptions::DepthOfField& d, float proj_y, float near) {
    constexpr float kLn2 = 0.6931472f;
    constexpr int kNearSteps = 1, kFarSteps = 2;     // steps per doubling (+0x28, +0x24)
    constexpr float kNearMax = 4.0f, kFarMax = 8.0f; // the largest blurs (+0x20, +0x1C)
    // The program's expf / logf (exactly enough in double, rounded to float).
    auto exp_f = [](float x) { return float(std::exp(double(x))); };
    auto log_f = [](float x) { return float(std::log(double(x))); };
    const float film = 0.001f * d.focal_mm / std::sqrt(1.0f + 1.333f * 1.333f);
    const float f = film * 0.5f * proj_y;
    const float c = film / 448.0f;
    const float s = d.focus, f2 = f * f, sf = s - f;
    std::vector<DofLayer> out;
    float from = 0;
    for (int k = kNearSteps * int(log_f(kNearMax + 1.0f) / kLn2); k >= 0; --k) {
        const float r = exp_f(float(k) * kLn2 / float(kNearSteps));
        const float dist = f2 * s / (f2 + sf * r * c * d.f_number);
        if (dist < near) continue;
        out.push_back({k / kNearSteps, float(kNearSteps - k % kNearSteps) / float(kNearSteps), from});
        from = dist;
    }
    out.push_back({-1, 1.0f, from});
    for (int k = 0;; ++k) {
        const float r = exp_f(float(k) * kLn2 / float(kFarSteps));
        if (kFarMax < r) break;
        const float dist = f2 * s / (f2 - sf * r * c * d.f_number);
        if (d.far < dist || dist < 0) break;
        const int m = (k + 1) % kFarSteps;
        out.push_back({k / kFarSteps, m ? float(m) / float(kFarSteps) : 1.0f, dist});
    }
    return out;
}

// GT3's pyramid (table 0x330BD0, in one 640 x 224 buffer) at its sizes; wider pictures widen it.
std::array<int, 2> dof_level_size(int level, float aspect) {
    static constexpr int kSize[5][2] = {{320, 224}, {320, 112}, {160, 112}, {160, 56}, {160, 56}};
    const int k = std::clamp(level, 0, 4);
    const float wide = std::max(aspect, 0.1f) * 0.75f; // over 4:3
    return {std::max(1, int(std::lround(float(kSize[k][0]) * wide))), kSize[k][1]};
}

// Per axis, from the frame's pixels (spacing 1): each level is the mean of two texels of the one
// before, `s` apart (a halved axis: the pair under the texel; a kept one: a texel and the next,
// which moves the picture s / 2), adding s^2 / 4 to the variance; the layers then enlarge it
// bilinearly (a tent as wide as its texels: + s^2 / 6) half a frame pixel up and left.
DofBlur dof_level_blur(int level) {
    static constexpr int kSize[5][2] = {{320, 224}, {320, 112}, {160, 112}, {160, 56}, {160, 56}};
    constexpr float kFrame[2] = {640, 448};
    DofBlur b;
    const int k = std::clamp(level, 0, 4);
    for (int a = 0; a < 2; ++a) {
        float var = 0, shift = 0, prev = kFrame[a];
        for (int j = 0; j <= k; ++j) {
            const float s = kFrame[a] / prev; // the spacing of the level before (frame pixels)
            var += s * s / 4.0f;
            if (float(kSize[j][a]) == prev) shift += s / 2.0f;
            prev = float(kSize[j][a]);
        }
        const float spacing = kFrame[a] / prev;
        b.sigma[a] = std::sqrt(var + spacing * spacing / 6.0f);
        b.shift[a] = shift + 0.5f;
    }
    return b;
}

// The frame's gathered uploads first: what is submitted next draws with them.
bool View3D::submit_draws(SDL_GPUCommandBuffer* cmd) {
    ctx_.flush_uploads();
    return SDL_SubmitGPUCommandBuffer(cmd);
}
SDL_GPUFence* View3D::submit_draws_fence(SDL_GPUCommandBuffer* cmd) {
    ctx_.flush_uploads();
    return SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
}

void View3D::flush_batch() {
    batch_ = false;
    if (pending_cmd_) {
        submit_draws(pending_cmd_);
        pending_cmd_ = nullptr;
    }
}

View3D::~View3D() {
    flush_batch();
    release_dof_levels();
    release_target();
    if (quad_vb_) SDL_ReleaseGPUBuffer(ctx_.device(), quad_vb_);
    if (quad_ib_) SDL_ReleaseGPUBuffer(ctx_.device(), quad_ib_);
    screen_.release(ctx_.device());
    clip_.release(ctx_.device());
    release_cube();
    release_offscreen();
    release_grade_state();
    if (placeholder_cube_) SDL_ReleaseGPUTexture(ctx_.device(), placeholder_cube_);
    if (grade_table_) SDL_ReleaseGPUTexture(ctx_.device(), grade_table_);
}

SDL_GPUTexture* View3D::ensure_gbuf_depth(int w, int h) {
    if (gbuf_depth_ && gbuf_depth_w_ == w && gbuf_depth_h_ == h) return gbuf_depth_;
    if (gbuf_depth_) SDL_ReleaseGPUTexture(ctx_.device(), gbuf_depth_);
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.format = ctx_.depth_format();
    ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = u32(w), ti.height = u32(h);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    gbuf_depth_ = SDL_CreateGPUTexture(ctx_.device(), &ti);
    gbuf_depth_w_ = gbuf_depth_ ? w : 0, gbuf_depth_h_ = gbuf_depth_ ? h : 0;
    return gbuf_depth_;
}

void View3D::release_target() {
    if (gbuf_depth_) SDL_ReleaseGPUTexture(ctx_.device(), gbuf_depth_);
    gbuf_depth_ = nullptr, gbuf_depth_w_ = gbuf_depth_h_ = 0;
    for (SDL_Texture** w : {&wrapper_, &half_wrapper_, &hdr_out_wrapper_}) {
        if (*w) SDL_DestroyTexture(*w);
        *w = nullptr;
    }
    SDL_GPUDevice* dev = ctx_.device();
    for (SDL_GPUTexture** t : {&color_, &msaa_, &depth_, &hdr_color_, &hdr_msaa_, &hdr_tmp_, &scene_, &last_, &snap_, &half_, &haze_src_, &dof_, &spin_mask_, &accum_, &hdr_out_}) {
        if (*t) SDL_ReleaseGPUTexture(dev, *t);
        *t = nullptr;
    }
    last_valid_ = snap_valid_ = false;
    last_pending_ = false;
    accum_count_ = 0;
    width_ = height_ = 0;
    release_osp();
}

bool View3D::ensure_target(SDL_Renderer* renderer, int w, int h) {
    if (w == width_ && h == height_ && samples_ == ctx_.msaa() && wrapper_) return true;
    release_target();
    SDL_GPUDevice* dev = ctx_.device();
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(w);
    ti.height = u32(h);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;

    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    color_ = SDL_CreateGPUTexture(dev, &ti);
    if (ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1) {
        ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        ti.sample_count = ctx_.sample_count();
        msaa_ = SDL_CreateGPUTexture(dev, &ti);
    }
    ti.format = ctx_.depth_format();
    ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    ti.sample_count = ctx_.sample_count();
    // One sample a pixel: sampled too where it may be, the lighting passes' depth when this view's pass writes their
    // G-buffer (draw).
    depth_sampled_ = ctx_.sample_count() == SDL_GPU_SAMPLECOUNT_1 && ctx_.depth_sampleable() && ctx_.gbuffer_shaders();
    if (depth_sampled_) ti.usage |= SDL_GPU_TEXTUREUSAGE_SAMPLER;
    depth_ = SDL_CreateGPUTexture(dev, &ti);
    if (!color_ || !depth_ || (ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1 && !msaa_)) {
        LOG_WARN("3D target %dx%d creation failed: %s", w, h, SDL_GetError());
        release_target();
        return false;
    }
    wrapper_ = wrap_texture(renderer, color_, w, h); // render_scale < 1 upscales, > 1 scales down
    if (!wrapper_) {
        release_target();
        return false;
    }

    width_ = w;
    height_ = h;
    samples_ = ctx_.msaa();
    return true;
}

bool View3D::ensure_hdr() {
    if (hdr_color_ && hdr_tmp_ && (ctx_.sample_count() == SDL_GPU_SAMPLECOUNT_1 || hdr_msaa_)) return true;
    if (width_ <= 0 || height_ <= 0 || !ctx_.hdr_supported()) return false;
    SDL_GPUDevice* dev = ctx_.device();
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(width_);
    ti.height = u32(height_);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    ti.format = GpuContext::kHdrFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    if (!hdr_color_) hdr_color_ = SDL_CreateGPUTexture(dev, &ti);
    if (!hdr_tmp_) hdr_tmp_ = SDL_CreateGPUTexture(dev, &ti);
    if (ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1 && !hdr_msaa_) {
        ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        ti.sample_count = ctx_.sample_count();
        hdr_msaa_ = SDL_CreateGPUTexture(dev, &ti);
    }
    return hdr_color_ && hdr_tmp_ && (ctx_.sample_count() == SDL_GPU_SAMPLECOUNT_1 || hdr_msaa_);
}

// The supersampled picture at half size (created on first use), for SDL_BlitGPUTexture to halve
// into and the 2D renderer to composite.
bool View3D::ensure_hdr_out(SDL_Renderer* renderer) {
    if (hdr_out_wrapper_) return true;
    if (width_ <= 0 || height_ <= 0) return false;
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(width_), ti.height = u32(height_);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    ti.format = GpuContext::kHdrFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    hdr_out_ = SDL_CreateGPUTexture(ctx_.device(), &ti);
    if (!hdr_out_) {
        LOG_WARN("3D HDR output target %dx%d: %s", width_, height_, SDL_GetError());
        return false;
    }
    // Linear light (scRGB: 1 = SDR white, which the renderer scales to the display's), half floats.
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_RGBA64_FLOAT);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_SRGB_LINEAR);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width_);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height_);
    SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, hdr_out_);
    hdr_out_wrapper_ = SDL_CreateTextureWithProperties(renderer, props);
    SDL_DestroyProperties(props);
    if (!hdr_out_wrapper_) {
        LOG_WARN("3D HDR output target %dx%d for the 2D renderer: %s", width_, height_, SDL_GetError());
        SDL_ReleaseGPUTexture(ctx_.device(), hdr_out_);
        hdr_out_ = nullptr;
        return false;
    }
    SDL_SetTextureBlendMode(hdr_out_wrapper_, SDL_BLENDMODE_NONE);
    SDL_SetTextureScaleMode(hdr_out_wrapper_, SDL_SCALEMODE_LINEAR);
    return true;
}

bool View3D::ensure_half(SDL_Renderer* renderer) {
    if (half_wrapper_) return true;
    if (width_ <= 0 || height_ <= 0) return false;
    const int w = (width_ + 1) / 2, h = (height_ + 1) / 2;
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(w), ti.height = u32(h);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    half_ = SDL_CreateGPUTexture(ctx_.device(), &ti);
    if (!half_) {
        LOG_WARN("3D half-size target %dx%d: %s", w, h, SDL_GetError());
        return false;
    }
    half_wrapper_ = wrap_texture(renderer, half_, w, h);
    if (!half_wrapper_) {
        SDL_ReleaseGPUTexture(ctx_.device(), half_);
        half_ = nullptr;
        return false;
    }
    half_w_ = w, half_h_ = h;
    return true;
}

void View3D::draw(SDL_Renderer* renderer, const SDL_FRect& rect, const Mat4& view, const Mat4& still_proj, const Vec3& eye,
                  const std::vector<DrawItem>& items, const DrawOptions& opt) {
    // The optional passes (opt.cinema) once their pipelines are built (GpuContext::prepare_cinema,
    // in the background): the picture without them until then.
    if (opt.cinema.any() && !ctx_.cinema_ready()) {
        ctx_.prepare_cinema();
        DrawOptions plain = opt;
        plain.cinema = {};
        draw(renderer, rect, view, still_proj, eye, items, plain);
        return;
    }
    // Logical (UI) rectangle -> physical pixels.
    float sx = 1, sy = 1;
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode;
    SDL_FRect lr;
    if (SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode) && lw > 0 && lh > 0 &&
        SDL_GetRenderLogicalPresentationRect(renderer, &lr)) {
        sx = lr.w / float(lw);
        sy = lr.h / float(lh);
    }
    // The picture: render_scale < 1 renders smaller and the 2D renderer upscales it; above 1
    // (supersampling) larger, within platform::supersample_limit, and it is scaled down. The
    // targets are sized for the largest scale (render_ceiling), so the dynamic scale only changes
    // how much of them a frame uses.
    const float out_w = rect.w * sx, out_h = rect.h * sy; // on screen
    hdr_frame_ = false;
    const float limit = opt.repeated ? 1.0f : std::min(scale_cap_, platform::supersample_limit(out_w, out_h));
    const float scale = std::min(ctx_.render_scale(), limit);
    const float alloc = std::clamp(std::max(scale, ctx_.render_ceiling()), 0.5f, limit);
    auto px = [](float v) { return std::max(1, int(std::lround(v))); };
    int pw = px(out_w * scale), ph = px(out_h * scale);
    int aw = px(out_w * alloc), ah = px(out_h * alloc);
    if (opt.fixed_width > 0 && opt.fixed_height > 0) aw = pw = opt.fixed_width, ah = ph = opt.fixed_height;
    if (!ensure_target(renderer, std::max(aw, pw), std::max(ah, ph))) {
        flush_batch();
        // Supersampled targets the GPU could not create (memory, size): smaller from the next frame.
        if (alloc > 1.0f && opt.fixed_width <= 0) {
            scale_cap_ = std::max(1.0f, alloc * 0.75f);
            LOG_WARN("3D view: supersampling at most %d%% from now on", int(std::lround(scale_cap_ * 100)));
        }
        return;
    }
    used_w_ = pw, used_h_ = ph;
    // The temporal anti-aliasing (CinemaOptions::temporal_aa): each frame a fraction of a pixel aside, over eight places
    // (Halton 2, 3). Not in an accumulation, whose renders move by themselves.
    Mat4 proj = still_proj;
    float jitter_x = 0, jitter_y = 0;
    const bool jittered =
        opt.cinema.tier3 && opt.cinema.temporal_aa && opt.accumulate == DrawOptions::Accumulate::Off && !opt.transmission && !opt.repeated;
    // The temporal upscaling (CinemaOptions::upscale): the scene, and the passes up to the temporal anti-aliasing, drawn at
    // that share of the picture each way (sw x sh); CinemaPass rebuilds the picture at pw x ph from it and the frames before.
    // Not at a fixed size (a video's frames, photo mode's renders: accumulated, not jittered) nor on OpenGL ES (no passes).
    const float share = jittered && opt.fixed_width <= 0 && !ctx_.gles() ? std::clamp(opt.cinema.upscale, 0.25f, 1.0f) : 1.0f;
    const int out_pw = pw, out_ph = ph;
    const int sw = share < 0.999f ? px(float(pw) * share) : pw, sh = share < 0.999f ? px(float(ph) * share) : ph;
    const bool rebuilt = sw != pw || sh != ph;
    if (jittered && !rebuilt) {
        static constexpr float kPlaces[8][2] = {{0.0f, -0.16667f}, {-0.25f, 0.16667f}, {0.25f, -0.38889f}, {-0.375f, -0.05556f},
                                                {0.125f, 0.27778f}, {-0.125f, -0.27778f}, {0.375f, 0.05556f}, {-0.4375f, 0.38889f}};
        const float* at = kPlaces[jitter_frame_++ % 8];
        jitter_x = 2.0f * at[0] / float(pw), jitter_y = 2.0f * at[1] / float(ph);
    } else if (jittered) {
        // Over the scene's pixel, by more places the fewer the scene has (8 / share^2, up to 32: each pixel of the
        // picture in turn near a sample; NVIDIA DLSS, AMD FSR and Arm ASR ask for all of them, 72 at a third), Halton 2, 3.
        const unsigned n = unsigned(std::clamp(std::ceil(8.0f / (share * share)), 8.0f, opt.cinema.dlss || opt.cinema.fsr || opt.cinema.asr ? 72.0f : 32.0f));
        const unsigned k = jitter_frame_++ % n + 1;
        const auto halton = [](unsigned i, unsigned base) {
            float f = 1, r = 0;
            for (; i; i /= base) f /= float(base), r += f * float(i % base);
            return r;
        };
        jitter_x = 2.0f * (halton(k, 2) - 0.5f) / float(sw), jitter_y = 2.0f * (halton(k, 3) - 0.5f) / float(sh);
    }
    if (jittered)
        for (int c = 0; c < 4; ++c) proj.at(0, c) += jitter_x * still_proj.at(3, c), proj.at(1, c) += jitter_y * still_proj.at(3, c);
    // Supersampled targets are not cycled: SDL keeps a cycled target once for every frame in flight
    // (about three copies), and 400% of 3840x2160 with 4x MSAA then needed over 20 GB, spilled out
    // of a 10 GB RTX 3080's memory into system memory and drew a frame a second. Uncycled, SDL
    // orders the frames' uses of each target with barriers (the GPU is the limit at that size).
    const bool cycle = !(alloc > 1.0f && opt.fixed_width <= 0);
    SDL_SetTextureScaleMode(wrapper_, opt.nearest ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    SDL_GPUViewport used_viewport{0, 0, float(pw), float(ph), 0, 1};
    SDL_Rect used_rect{0, 0, pw, ph};

    batch_ = false;
    SDL_GPUCommandBuffer* cmd = pending_cmd_ ? pending_cmd_ : SDL_AcquireGPUCommandBuffer(ctx_.device());
    pending_cmd_ = nullptr;
    if (!cmd) return;
    // (GT3R_GPU_TIMING=1: the frame's passes timed from here. A frame of several views counts them all under the last.)
    gpu_timing::begin_frame(ctx_.device(), cmd);

    // Photo mode: the mean of the pictures added so far, shown again without drawing the scene.
    // With none, or another size since (the window changed), drawn as usual and a new mean begun.
    if (opt.accumulate == DrawOptions::Accumulate::Show) {
        if (accum_count_ > 0 && accum_w_ == pw && accum_h_ == ph) {
            flush_last(cmd); // (show_accumulated overwrites color_)
            if (show_accumulated(cmd, pw, ph)) {
                color_ungraded_ = false;
                present(renderer, rect, opt, cmd, pw, ph, out_w, out_h, cycle, false);
                return;
            }
        }
        accum_count_ = 0;
    }
    // The last picture is copied only when this frame reads it (the snapshot below, the trail pass) or, a quiet
    // draw not being kept as the last one, before this one writes color_.
    if (opt.snapshot || opt.trail > 0 || opt.accumulate_quiet) flush_last(cmd);
    // The dissolve's frozen picture: the last one shown.
    if (opt.snapshot) {
        snap_valid_ = last_valid_ && ensure_post(&snap_);
        if (snap_valid_) {
            snap_w_ = last_w_, snap_h_ = last_h_;
            copy_picture(cmd, last_, snap_, last_w_, last_h_, cycle);
        }
    }
    // The screen draws of the passes after the scene (presentation §L6), uploaded first.
    sync_pipeline_cache();
    const ScreenUpload screen = upload_screen(cmd, opt, pw, ph);
    // (From here to CinemaPass, the scene's size; the screen draws above keep the picture's, which encode_screen maps.)
    struct LodBias {
        GpuContext& ctx;
        ~LodBias() { ctx.set_lod_bias(0.0f); }
    } lod_bias{ctx_};
    if (rebuilt) {
        pw = sw, ph = sh, used_w_ = sw, used_h_ = sh;
        used_viewport = {0, 0, float(sw), float(sh), 0, 1};
        used_rect = {0, 0, sw, sh};
        // The models' mip levels as the picture's pixels would pick them, and one finer (the frames average the jittered
        // samples, as FSR 2 and DLSS bias), at most two (GpuContext::set_lod_bias).
        ctx_.set_lod_bias(std::log2(share) - 1.0f);
    }
    // The off-screen particles' passes (DrawOptions::offscreen_particles), before the scene's: laid over it where the
    // late items go (encode_after_scene).
    osp_ready_ = false;
    if (const int div = offscreen_division(opt);
        div > 0 && opt.offscreen_far != 0 && std::any_of(items.begin(), items.end(), [](const DrawItem& i) { return i.late; }))
        osp_ready_ = ensure_quad() && ensure_osp(div) && encode_offscreen_particles(cmd, view, proj, eye, items, opt, cycle);
    // So are the pieces of the triangles GT3 clips at the guard band.
    guard_on_ = opt.guard_near > 0 && upload_clipped(cmd, view, proj, eye, items, opt);
    if (has_depth_reset(items)) ensure_quad();
    // With tier3 (lights, materials, shadows, SSGI) the scene is drawn into the usual 8-bit targets, and CinemaPass
    // lights it in linear HDR and adds the cars' lamps, flames and brake rotors in its own emissive pass. The view's
    // grade, lenses, glow and depth of field are left out then; the vignette, the dissolve and the trail go over
    // CinemaPass's picture (hdr_overlay_post). The scene's own HDR targets (hdr_pass, ensure_hdr) are not drawn into.
    const bool cinema_hdr = opt.cinema.tier3 && !opt.transmission && !opt.repeated;
    const bool hdr_pass = false;
    const bool vignette = screen.ok && opt.vignette && !opt.vignette->empty();
    const bool want_grade_only = !cinema_hdr && opt.post_grade.on && !vignette &&
                                 !(opt.dissolve > 0 && snap_valid_) && !(opt.trail > 0 && last_valid_);
    // (Not on an HDR output: the grade's shader writes sRGB, which only our pictures' state decodes.)
    const bool fused_grade = want_grade_only && !ctx_.gles() && !opt.cinema.any() && !ctx_.hdr_output() &&
                             opt.accumulate == DrawOptions::Accumulate::Off && !opt.keep_last &&
                             !opt.transmission && opt.clear[3] >= 1.0f && opt.composite_alpha >= 1.0f &&
                             opt.fixed_width <= 0 && capture_.count == 0 &&
                             ensure_grade_state(renderer, cmd, opt.post_grade);
    const bool post = !cinema_hdr && !fused_grade && (post_wanted(opt) || vignette) && ensure_post(&scene_);
    const bool hdr_overlay_post = cinema_hdr && (vignette || (opt.dissolve > 0 && snap_valid_) ||
                                                 (opt.trail > 0 && last_valid_ && !(opt.cinema.tier2 && opt.cinema.motion_blur)));
    // The depth of field reads the picture and its depth, then writes the post passes' picture
    // (dof_) or, without them, the finished one.
    const float aspect = out_w / std::max(out_h, 1.0f);
    const bool cinema_replaces_dof = (opt.cinema.tier2 && opt.cinema.bokeh_dof) || cinema_hdr;
    const bool dof = !cinema_replaces_dof && dof_wanted(opt) && ensure_post(&scene_) &&
                     ensure_dof_levels(aspect, pw, ph, opt.dof.pyramid) && ensure_quad() && (!post || ensure_post(&dof_));
    SDL_GPUTexture* active_msaa = msaa_;
    SDL_GPUTexture* scene_target = (post || dof) ? scene_ : color_;
    // The picture after the scene and the depth of field: the passes after them draw into it, the
    // post-process passes start from it.
    SDL_GPUTexture* staged = !dof ? scene_target : post ? dof_ : color_;
    // The heat haze samples the picture as the scene (or the depth of field) left it: that pass
    // keeps its picture and depth, a copy is taken, and a second pass draws the lenses, the late
    // items and the overlay. Depth-of-field frames get the second pass too (the smoke and the glare
    // come after its composite); other frames end the scene pass with them.
    const bool lenses = !cinema_hdr && screen.ok && opt.haze && !opt.haze->empty() && ensure_post(&haze_src_);
    // Above the original's 448 lines the lenses displace the picture at the size of the original's
    // display field and keep this picture's finer detail (presentation §L6): its seams then are no
    // sharper than the original's were, so the lenses show as there, plainly in telephoto shots
    // and hardly in wide ones.
    haze_low_valid_ = lenses && ph > 448 && ensure_quad() &&
                      ensure_dof_texture(haze_low_, std::max(1, int(std::lround(480.0f * aspect))), 224);
    // The glow (DrawOptions::glow) is drawn from the picture the scene (or the depth of field)
    // left, at the start of the second pass.
    // Its picture is half as wide and a quarter as tall as the picture at most 448 lines tall (its
    // points lie radius / samples apart, wider than its texels: finer adds only work).
    const float glow_k = std::min(1.0f, 448.0f / float(std::max(ph, 1)));
    const bool glow = !cinema_hdr && opt.glow.on && opt.glow.gain > 0 && opt.glow.samples > 0 && opt.glow.radius > 0 && ensure_quad() &&
                      ensure_dof_texture(glow_, std::max(1, int(float(pw) * glow_k) / 2), std::max(1, int(float(ph) * glow_k) / 4));
    const bool after_pass = lenses || dof || glow;
    // A glow alone (multisampled, without the lenses or the depth of field) keeps no multisampled picture between the
    // passes: the scene's samples are resolved into the lenses' copy (free then), the glow's picture is taken from it,
    // and the second pass lays it back over every sample before the glow and what follows it. Its depth is kept only
    // when something after the scene tests against it (the late items, the overlay, the rims' mask); with nothing after
    // the scene the glow is added to the resolved picture alone, one sample and no depth. Storing and loading the
    // samples cost more than the glow's own work on tile GPUs; the picture is the same but where a pixel's samples
    // saturate apart.
    const bool reseed = glow && active_msaa && !lenses && !dof && ensure_post(&haze_src_);
    // The spinning rims' mask is drawn over the finished scene's depth (spin_resolve).
    const bool spin_mask = spin_mask_wanted(items);
    const bool after_depth = !reseed || spin_mask || (screen.ok && opt.overlay && !opt.overlay->empty()) ||
                             std::any_of(items.begin(), items.end(), [](const DrawItem& i) { return i.late; });
    const bool flat = reseed && !after_depth;

    hdr_active_ = hdr_pass;
    SDL_GPUColorTargetInfo ct{};
    ct.clear_color = {opt.clear[0], opt.clear[1], opt.clear[2], opt.clear[3]};
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    ct.cycle = cycle && !(opt.repeated && active_msaa);
    if (active_msaa) {
        ct.texture = active_msaa;
        // (The second pass goes on in it, unless the depth of field composites into it afresh.)
        ct.store_op = (lenses || glow) && !dof && !reseed ? SDL_GPU_STOREOP_RESOLVE_AND_STORE : SDL_GPU_STOREOP_RESOLVE;
        ct.resolve_texture = reseed && !flat ? haze_src_ : scene_target;
        ct.cycle_resolve_texture = cycle;
    } else {
        ct.texture = scene_target;
        ct.store_op = SDL_GPU_STOREOP_STORE;
    }
    // The lighting passes' G-buffer (render/cinema_pass.h) drawn in this pass, at targets 1..3 (PipelineKey::gbuf): the
    // passes then draw the scene no second time (CinemaPass::encode_aux), which on a tile GPU is a whole second geometry
    // pass with three targets and the depth written out. A pass of one sample, alone (no second pass after it, no depth
    // of field or post passes), whose picture is the whole target: the G-buffer's targets are CinemaPass's, of the
    // picture's size, the pass's own framebuffer then (Vulkan's is the smallest of its targets). A picture smaller than
    // its target (the dynamic resolution) draws its depth into a texture of its own size: the passes read it whole.
    // Only on phones and tablets: their tile GPUs keep the four targets in tile memory, so overdraw writes them for nothing
    // and the second geometry pass is saved. On a desktop GPU every overdrawn pixel of GT's passes writes the four targets
    // to memory: measured on an RTX 2000 Ada at 3840 x 2160, the merged pass took 0.9 to 1.0 ms a frame more than
    // encode_aux (Route 5 16.2 against 15.3 ms, Tsukuba 13.5 against 12.5 ms). GT3R_GBUF_MERGED=1 / GT3R_GBUF_SEPARATE=1
    // force either way.
    const bool gbuf = GpuContext::gbuffer_merged() && opt.cinema.any() && opt.cinema.needs_aux() && !after_pass && !post && !dof && !active_msaa &&
                      scene_target == color_ && depth_sampled_ && !opt.transmission && !opt.repeated && ctx_.cinema_ready() &&
                      ctx_.gbuffer_shaders();
    SDL_GPUTexture* gbuf_depth = gbuf ? (pw == width_ && ph == height_ ? depth_ : ensure_gbuf_depth(pw, ph)) : nullptr;
    CinemaPass::SceneGbuffer sg;
    if (gbuf_depth && !cinema_) cinema_ = std::make_unique<CinemaPass>(ctx_);
    const bool gbuf_on = gbuf_depth && cinema_->begin_scene_gbuffer(pw, ph, view, proj, eye, opt, jitter_x, jitter_y, gbuf_depth, sg);
    pass_depth_ = gbuf_on ? gbuf_depth : depth_;
    SDL_GPUColorTargetInfo cts[4] = {ct};
    if (gbuf_on) {
        for (int i = 0; i < 3; ++i) {
            SDL_GPUColorTargetInfo& g = cts[i + 1];
            g.texture = sg.targets[i];
            g.load_op = SDL_GPU_LOADOP_CLEAR;
            g.store_op = SDL_GPU_STOREOP_STORE;
            g.clear_color = {sg.clear[i][0], sg.clear[i][1], sg.clear[i][2], sg.clear[i][3]};
            g.cycle = true;
        }
        gbuf_.prev_vp = sg.prev_vp, gbuf_.has_prev = sg.has_prev;
        gbuf_.jitter_uv[0] = sg.jitter_uv[0], gbuf_.jitter_uv[1] = sg.jitter_uv[1];
        gbuf_.inv_res[0] = sg.inv_res[0], gbuf_.inv_res[1] = sg.inv_res[1];
        gbuf_.view_up = sg.view_up, gbuf_.wet_road = sg.wet_road;
    }
    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = pass_depth_;
    dt.clear_depth = kFarDepth;
    dt.load_op = SDL_GPU_LOADOP_CLEAR;
    dt.store_op = (after_pass && after_depth) || spin_mask || gbuf_on ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
    dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
    dt.stencil_store_op = ctx_.stencil() ? ((after_pass && after_depth) || spin_mask ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE)
                                         : SDL_GPU_STOREOP_DONT_CARE;
    dt.cycle = cycle && !opt.repeated;
    gpu_timing::mark(cmd, "before scene");
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, cts, gbuf_on ? 4 : 1, &dt);
    gbuf_pass_ = gbuf_frame_ = gbuf_on;
    gbuf_written_ = false;
    if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
    SDL_SetGPUViewport(pass, &used_viewport);
    SDL_SetGPUScissor(pass, &used_rect);
    frame_alpha_written_ = false;
    spin_rects_.clear();
    spin_px_ = 0.5f * float(pw);
    encode(cmd, pass, view, proj, eye, items, opt, Items::Early);
    spin_px_ = 0;
    if (!after_pass) encode_after_scene(cmd, pass, view, proj, eye, items, opt, screen);
    if (gbuf_on) cinema_->encode_scene_glass(cmd, pass, view, proj, eye, items, opt); // (last: its depth and G-buffer)
    gbuf_pass_ = false;
    SDL_EndGPURenderPass(pass);
    gpu_timing::mark(cmd, gbuf_on ? "scene+gbuffer" : "scene");
    if (dof) encode_dof(cmd, opt, proj, aspect, staged, cycle);
    if (after_pass) {
        if (glow) { // the glow's picture: the mean of the thresholded taps at half width, a quarter height
            SDL_GPUColorTargetInfo gt{};
            gt.texture = glow_.tex;
            gt.load_op = SDL_GPU_LOADOP_DONT_CARE;
            gt.store_op = SDL_GPU_STOREOP_STORE;
            gt.cycle = cycle;
            SDL_GPURenderPass* gp = SDL_BeginGPURenderPass(cmd, &gt, 1, nullptr);
            const SDL_GPUViewport gvp{0, 0, float(glow_.w), float(glow_.h), 0, 1};
            const SDL_Rect gsc{0, 0, glow_.w, glow_.h};
            SDL_SetGPUViewport(gp, &gvp);
            SDL_SetGPUScissor(gp, &gsc);
            const float W = float(width_), H = float(height_);
            const int n = std::clamp(opt.glow.samples, 1, 16);
            const float diag = std::sqrt(float(pw) * float(pw) + float(ph) * float(ph));
            const float step = opt.glow.radius * diag / float(n);
            Resample r;
            r.scale[0] = float(pw) / W, r.scale[1] = float(ph) / H;
            r.offset[0] = opt.glow.offset[0] * diag / W, r.offset[1] = opt.glow.offset[1] * diag / H;
            r.clamp[0] = 0.5f / W, r.clamp[1] = 0.5f / H;
            r.clamp[2] = (float(pw) - 0.5f) / W, r.clamp[3] = (float(ph) - 0.5f) / H;
            r.taps[0] = r.taps[1] = float(opt.glow.tent ? 2 * n - 1 : n);
            if (opt.glow.tent) r.sigma[0] = r.sigma[1] = -float(n); // (weights n - |k|)
            r.step[0] = step / W, r.step[1] = step / H;
            r.threshold = std::max(opt.glow.threshold, 0.0f);
            r.gain[0] = r.gain[1] = r.gain[2] = std::max(opt.glow.sum, 0.0f);
            encode_resample(cmd, gp, reseed && !flat ? haze_src_ : staged, r, 1.0f, 0.0f, true);
            SDL_EndGPURenderPass(gp);
        }
        if (lenses) copy_picture(cmd, staged, haze_src_, pw, ph, cycle);
        if (haze_low_valid_) { // the copy at the field's size: the mean of the texels under each texel
            SDL_GPUColorTargetInfo lt{};
            lt.texture = haze_low_.tex;
            lt.load_op = SDL_GPU_LOADOP_DONT_CARE;
            lt.store_op = SDL_GPU_STOREOP_STORE;
            lt.cycle = cycle;
            SDL_GPURenderPass* lp = SDL_BeginGPURenderPass(cmd, &lt, 1, nullptr);
            const SDL_GPUViewport lvp{0, 0, float(haze_low_.w), float(haze_low_.h), 0, 1};
            const SDL_Rect lsc{0, 0, haze_low_.w, haze_low_.h};
            SDL_SetGPUViewport(lp, &lvp);
            SDL_SetGPUScissor(lp, &lsc);
            const float W = float(width_), H = float(height_);
            const float fx = float(pw) / float(haze_low_.w), fy = float(ph) / float(haze_low_.h);
            Resample r;
            r.scale[0] = float(pw) / W, r.scale[1] = float(ph) / H;
            r.clamp[0] = 0.5f / W, r.clamp[1] = 0.5f / H;
            r.clamp[2] = (float(pw) - 0.5f) / W, r.clamp[3] = (float(ph) - 0.5f) / H;
            r.taps[0] = std::clamp(std::ceil(fx * 0.5f), 1.0f, 8.0f), r.taps[1] = std::clamp(std::ceil(fy * 0.5f), 1.0f, 8.0f);
            r.step[0] = fx / r.taps[0] / W, r.step[1] = fy / r.taps[1] / H;
            encode_resample(cmd, lp, haze_src_, r, 1.0f, 0.0f, true);
            SDL_EndGPURenderPass(lp);
        }
        SDL_GPUColorTargetInfo ht{};
        ht.load_op = reseed && !flat ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_LOAD;
        if (msaa_ && !flat) {
            ht.texture = msaa_;
            ht.store_op = SDL_GPU_STOREOP_RESOLVE;
            ht.resolve_texture = staged;
        } else {
            ht.texture = staged;
            ht.store_op = SDL_GPU_STOREOP_STORE;
        }
        SDL_GPUDepthStencilTargetInfo hd = dt;
        hd.load_op = after_depth ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
        hd.store_op = spin_mask ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
        hd.cycle = false;
        pass = SDL_BeginGPURenderPass(cmd, &ht, 1, flat ? nullptr : &hd);
        if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
        if (glow) { // added over the picture, stretched to it (at the nearest depth: over everything)
            SDL_SetGPUViewport(pass, &used_viewport);
            SDL_SetGPUScissor(pass, &used_rect);
            if (reseed && !flat) { // (the resolved scene over every sample first)
                const float W = float(width_), H = float(height_);
                Resample c;
                c.clamp[0] = 0.5f / W, c.clamp[1] = 0.5f / H;
                c.clamp[2] = (float(pw) - 0.5f) / W, c.clamp[3] = (float(ph) - 0.5f) / H;
                c.scale[0] = float(pw) / W, c.scale[1] = float(ph) / H;
                encode_resample(cmd, pass, haze_src_, c, 1.0f, 1.0f, false);
            }
            const float gw = float(glow_.cap_w), gh = float(glow_.cap_h);
            Resample r;
            r.scale[0] = float(glow_.w) / gw, r.scale[1] = float(glow_.h) / gh;
            r.clamp[0] = 0.5f / gw, r.clamp[1] = 0.5f / gh;
            r.clamp[2] = (float(glow_.w) - 0.5f) / gw, r.clamp[3] = (float(glow_.h) - 0.5f) / gh;
            r.gain[0] = r.gain[1] = r.gain[2] = opt.glow.gain;
            r.additive = true;
            encode_resample(cmd, pass, glow_.tex, r, 1.0f, 1.0f, msaa_ == nullptr || flat); // (the pass's samples)
        }
        if (lenses) encode_screen(cmd, pass, *opt.haze, screen.haze, true);
        if (!flat) encode_after_scene(cmd, pass, view, proj, eye, items, opt, screen);
        SDL_EndGPURenderPass(pass);
    }
    guard_on_ = false; // (the other entry points draw every triangle themselves)
    if (spin_filter_wanted()) { // (a copy a sample: nothing to even out)
        spin_px_ = 0.5f * float(pw); // (the copies as the scene pass drew them)
        spin_resolve(cmd, staged, pw, ph, cycle, spin_mask && encode_spin_mask(cmd, view, proj, eye, items, opt, pw, ph));
        spin_px_ = 0;
    }
    hdr_active_ = false;
    if (post) {
        // The finished picture (graded), then the frozen one and the last one over it.
        // The passes' quads cover the whole picture, so every sample of a multisampled target gets the same
        // colour: without a vignette (a shape with edges) they draw straight into the one-sample picture,
        // with no resolve and no depth.
        const bool single = !vignette;
        SDL_GPUColorTargetInfo pt{};
        pt.load_op = SDL_GPU_LOADOP_DONT_CARE;
        if (msaa_ && !single) {
            pt.texture = msaa_;
            pt.store_op = SDL_GPU_STOREOP_RESOLVE;
            pt.resolve_texture = color_;
            pt.cycle_resolve_texture = cycle;
        } else {
            pt.texture = color_;
            pt.store_op = SDL_GPU_STOREOP_STORE;
        }
        pt.cycle = cycle;
        SDL_GPUDepthStencilTargetInfo pd = dt;
        pd.store_op = SDL_GPU_STOREOP_DONT_CARE;
        SDL_GPUTexture* table = opt.post_grade.on && opt.post_grade.own_table ? grade_table_texture(cmd, opt.post_grade) : nullptr;
        pass = SDL_BeginGPURenderPass(cmd, &pt, 1, single ? nullptr : &pd);
        if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
        encode_post(cmd, pass, staged, pw, ph, 1.0f, opt.post_grade.on ? &opt.post_grade : nullptr, table, single);
        if (vignette) encode_screen(cmd, pass, *opt.vignette, screen.vignette, false);
        if (opt.dissolve > 0 && snap_valid_)
            encode_post(cmd, pass, snap_, snap_w_, snap_h_, std::min(opt.dissolve, 1.0f), nullptr, nullptr, single);
        if (opt.trail > 0 && last_valid_ && !(opt.cinema.tier2 && opt.cinema.motion_blur))
            encode_post(cmd, pass, last_, last_w_, last_h_, std::min(opt.trail, 1.0f), nullptr, nullptr, single);
        SDL_EndGPURenderPass(pass);
    }
    if (opt.cinema.any()) {
        // The scene's commands are submitted first: the GPU draws them while CinemaPass's passes are recorded.
        gpu_timing::mark(cmd, "after scene");
        submit_draws(cmd);
        cmd = SDL_AcquireGPUCommandBuffer(ctx_.device());
        if (!cmd) return;
        if (!cinema_) cinema_ = std::make_unique<CinemaPass>(ctx_);
        // An HDR output: the tone mapping keeps the highlights, into hdr_out_, when the picture goes straight to the
        // window. What reads or adds to color_ afterwards (the overlays, the mean of several, a capture, a transmission
        // picture, the halving of a supersampled one) takes the SDR picture as before; a picture kept for a dissolve
        // (keep_last) is shown in HDR and its SDR one written to color_ as well.
        const bool hdr_wanted = (ctx_.hdr_output() || ctx_.hdr_probe() > 1) && !hdr_overlay_post && opt.accumulate == DrawOptions::Accumulate::Off &&
                                capture_.count == 0 && !opt.transmission && opt.fixed_width <= 0 &&
                                !(float(out_pw) > 2.0f * out_w + 0.5f || float(out_ph) > 2.0f * out_h + 0.5f) &&
                                cinema_->hdr_output_ready() && ensure_hdr_out(renderer);
        cinema_->set_output_headroom(hdr_wanted ? ctx_.hdr_headroom() : 0.0f);
        cinema_->set_sdr_copy(hdr_wanted && opt.keep_last ? color_ : nullptr);
        hdr_frame_ = cinema_->encode(cmd, color_, hdr_wanted ? hdr_out_ : color_, cinema_hdr, pw, ph, width_, height_, view,
                                     proj, eye, items, opt, cycle, jitter_x, jitter_y, out_pw, out_ph) &&
                     hdr_wanted;
        cinema_->set_output_headroom(0.0f);
        cinema_->set_sdr_copy(nullptr);
        if ((ctx_.hdr_output() || ctx_.hdr_probe() > 1) && int(hdr_frame_) != hdr_logged_) {
            // (Each change, so a log shows when and why the 3D picture went SDR on an HDR output.)
            hdr_logged_ = int(hdr_frame_);
            LOG_INFO("HDR output: the 3D picture %s (overlays %d, accumulate %d, keep_last %d, capture %d, transmission %d, "
                     "fixed size %d, %dx%d for %.0fx%.0f, HDR composite %s, HDR target %s)",
                     hdr_frame_ ? "in HDR" : "in SDR", int(hdr_overlay_post), int(opt.accumulate), int(opt.keep_last),
                     int(capture_.count), int(opt.transmission), opt.fixed_width, out_pw, out_ph, double(out_w), double(out_h),
                     cinema_->hdr_output_ready() ? "ready" : "not ready", hdr_out_wrapper_ ? "made" : "none");
        }
    }
    if (rebuilt) pw = out_pw, ph = out_ph, used_w_ = pw, used_h_ = ph; // (CinemaPass wrote the picture at its own size)
    ctx_.set_lod_bias(0.0f);
    if (hdr_overlay_post) {
        // The vignette, the frozen picture and the last one over CinemaPass's picture (color_), in one single-sample
        // pass (the trail left out under tier2's motion blur, as in the post passes).
        SDL_GPUColorTargetInfo pt{};
        pt.texture = color_;
        pt.load_op = SDL_GPU_LOADOP_LOAD;
        pt.store_op = SDL_GPU_STOREOP_STORE;
        pt.cycle = false;
        pass = SDL_BeginGPURenderPass(cmd, &pt, 1, nullptr);
        if (vignette) encode_screen(cmd, pass, *opt.vignette, screen.vignette, false, true);
        if (opt.dissolve > 0 && snap_valid_)
            encode_post(cmd, pass, snap_, snap_w_, snap_h_, std::min(opt.dissolve, 1.0f), nullptr, nullptr, true);
        if (opt.trail > 0 && last_valid_ && !(opt.cinema.tier2 && opt.cinema.motion_blur))
            encode_post(cmd, pass, last_, last_w_, last_h_, std::min(opt.trail, 1.0f), nullptr, nullptr, true);
        SDL_EndGPURenderPass(pass);
    }
    if (opt.accumulate == DrawOptions::Accumulate::Add && opt.accumulate_quiet) {
        add_accumulated(cmd, pw, ph, false); // (into the mean only: the frame's last render shows it)
        submit_draws(cmd);
        return;
    }
    if (opt.accumulate == DrawOptions::Accumulate::Add) add_accumulated(cmd, pw, ph); // (color_ then holds the mean)
    if (opt.keep_last && ensure_post(&last_)) {
        // Not copied yet: color_ keeps this picture until the next draw writes it (flush_last).
        last_valid_ = true;
        last_pending_ = true;
        last_w_ = pw, last_h_ = ph;
        last_cycle_ = cycle;
    } else {
        // (Nothing kept, or no texture to keep it in: a pending picture is not copied after color_ is rewritten,
        // and last_ no longer holds the last picture.)
        last_pending_ = false;
        last_valid_ = false;
    }
    color_ungraded_ = fused_grade;
    if (fused_grade) color_grade_ = opt.post_grade;
    present(renderer, rect, opt, cmd, pw, ph, out_w, out_h, cycle, fused_grade);
}

void View3D::present(SDL_Renderer* renderer, const SDL_FRect& rect, const DrawOptions& opt, SDL_GPUCommandBuffer* cmd,
                     int pw, int ph, float out_w, float out_h, bool cycle, bool fused_grade) {
    if (capture_.count > 0) capture_frame(cmd);
    // Supersampled past twice the on-screen size: halved first by a linear blit (each pixel the
    // mean of 2 x 2), so the 2D renderer's linear scaling, which reads 2 x 2 texels per pixel,
    // still takes in every one (4x: a 4 x 4 box in all).
    SDL_Texture* shown = hdr_frame_ ? hdr_out_wrapper_ : wrapper_;
    int sw = pw, sh = ph, tw = width_, th = height_;
    if (!hdr_frame_ && opt.fixed_width <= 0 && (float(pw) > 2.0f * out_w + 0.5f || float(ph) > 2.0f * out_h + 0.5f) &&
        ensure_half(renderer)) {
        sw = (pw + 1) / 2, sh = (ph + 1) / 2;
        SDL_GPUBlitInfo bi{};
        bi.source.texture = color_, bi.source.w = u32(pw), bi.source.h = u32(ph);
        bi.destination.texture = half_, bi.destination.w = u32(sw), bi.destination.h = u32(sh);
        bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
        bi.filter = SDL_GPU_FILTER_LINEAR;
        bi.cycle = cycle;
        SDL_BlitGPUTexture(cmd, &bi);
        shown = half_wrapper_, tw = half_w_, th = half_h_;
    }
    gpu_timing::mark(cmd, "view end");
    submit_draws(cmd);
    if (capture_.count > 0 && capture_.frame == capture_.first + capture_.count) write_capture();
    if (hdr_frame_ && ctx_.hdr_probe() > 1) dump_hdr_probe(pw, ph);

    // Opaque pictures replace what is behind (texel alpha is reflectivity, not coverage);
    // a transparent clear or a partial composite blends over it.
    bool over = opt.clear[3] < 1.0f || opt.composite_alpha < 1.0f;
    SDL_SetTextureBlendMode(shown, over ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
    // DrawItem::frame_alpha left the PS2-style frame alpha in the target: copy the colour only
    // (the 2D frame keeps its own opaque alpha).
    if (!over && frame_alpha_written_) {
        static const SDL_BlendMode kColourOnly =
            SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ZERO, SDL_BLENDOPERATION_ADD,
                                       SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
        SDL_SetTextureBlendMode(shown, kColourOnly);
    }
    SDL_SetTextureAlphaModFloat(shown, std::clamp(opt.composite_alpha, 0.0f, 1.0f));
    // A transmission picture: its colour as is, and the target's alpha (1 there) times what the
    // picture lets through: 1 - that = the coverage.
    if (opt.transmission) {
        static const SDL_BlendMode kCoverage = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ZERO, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
            SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
        SDL_SetTextureBlendMode(shown, kCoverage);
        SDL_SetTextureAlphaModFloat(shown, 1.0f);
    }
    // The used corner, scaled. Linear filtering would blend the texel beyond its right and
    // bottom edges (unused, the clear colour) into the last pixels: stop half a texel short.
    const float inset = opt.nearest ? 0.0f : 0.5f;
    const SDL_FRect src{0, 0, float(sw) - (sw < tw ? inset : 0.0f), float(sh) - (sh < th ? inset : 0.0f)};
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (fused_grade && grade_state_) SDL_SetGPURenderState(renderer, grade_state_);
#else
    (void)fused_grade;
#endif
    if (hdr_frame_ || !ctx_.hdr_output())
        SDL_RenderTexture(renderer, shown, &src, &rect);
    else
        render_picture(renderer, shown, &src, &rect); // (an SDR picture on an HDR output)
    // NVIDIA frame generation (render/frame_gen.h): a race's picture, where DLSS made it, also into the frame without the
    // interface.
    if (opt.cinema.dlss && opt.cinema.tier3 && opt.cinema.temporal_aa && !over) frame_gen::draw_scene(renderer, shown, src, rect);
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (fused_grade && grade_state_) SDL_SetGPURenderState(renderer, nullptr);
#endif
    SDL_SetTextureAlphaModFloat(shown, 1.0f);
}

void View3D::release_grade_state() {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (grade_state_) SDL_DestroyGPURenderState(grade_state_);
    grade_state_ = nullptr;
#endif
    grade_state_renderer_ = nullptr;
    grade_state_table_ = nullptr;
}

bool View3D::ensure_grade_state(SDL_Renderer* renderer, SDL_GPUCommandBuffer* cmd, const DrawOptions::PostGrade& g) {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    SDL_GPUShader* fs = ctx_.present_grade_shader();
    if (!fs || !renderer) return false;
    SDL_GPUTexture* table = g.own_table ? grade_table_texture(cmd, g) : nullptr;
    SDL_GPUTexture* bound_table = table ? table : ctx_.white_texture();
    if (!grade_state_ || grade_state_renderer_ != renderer || grade_state_table_ != bound_table) {
        release_grade_state();
        SDL_GPUTextureSamplerBinding tb{bound_table, ctx_.sampler(true, true, true)};
        SDL_GPURenderStateCreateInfo si{};
        si.fragment_shader = fs;
        si.num_sampler_bindings = 1;
        si.sampler_bindings = &tb;
        grade_state_ = SDL_CreateGPURenderState(renderer, &si);
        if (!grade_state_) return false;
        grade_state_renderer_ = renderer;
        grade_state_table_ = bound_table;
    }
    struct PresentGradeUniforms {
        float grade[4];
        float levels[4];
        float diag[4];
        float off[4];
    } pgu{};
    const float d = g.white - g.black;
    pgu.grade[0] = std::clamp(g.curve[0], 0.0f, 1.0f);
    pgu.grade[1] = std::clamp(g.curve[1], 0.0f, 1.0f);
    pgu.grade[2] = std::clamp(g.curve[2], 0.0f, 1.0f);
    pgu.grade[3] = d == 0.0f ? 0.0f : 1.0f / d;
    pgu.levels[0] = g.black;
    pgu.levels[1] = table ? 2.0f : 1.0f;
    const float sp = std::min(128.0f * g.saturation, 255.0f);
    const float m = std::max(128.0f - sp, 0.0f);
    const float w[3] = {0.30f, 0.59f, 0.11f};
    for (int i = 0; i < 3; ++i) {
        pgu.off[i] = std::floor(m * w[i]);
        pgu.diag[i] = std::floor(std::clamp(sp + m * w[i], 0.0f, 255.0f));
    }
    return SDL_SetGPURenderStateFragmentUniforms(grade_state_, 0, &pgu, sizeof(pgu));
#else
    (void)renderer;
    (void)cmd;
    (void)g;
    return false;
#endif
}

bool View3D::post_wanted(const DrawOptions& o) const {
    return o.post_grade.on || (o.dissolve > 0 && snap_valid_) || (o.trail > 0 && last_valid_);
}

// A picture-sized texture of the post-process passes (created on first use).
bool View3D::ensure_post(SDL_GPUTexture** t) {
    if (*t) return true;
    if (width_ <= 0 || height_ <= 0) return false;
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(width_), ti.height = u32(height_);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    *t = SDL_CreateGPUTexture(ctx_.device(), &ti);
    if (!*t) LOG_WARN("3D post-process target %dx%d: %s", width_, height_, SDL_GetError());
    return *t != nullptr;
}

void View3D::release_accumulation() {
    accum_count_ = 0;
    if (accum_) SDL_ReleaseGPUTexture(ctx_.device(), accum_), accum_ = nullptr;
}

// Photo mode's running mean (DrawOptions::accumulate), target-sized as the post-process pictures.
bool View3D::ensure_accum() {
    if (accum_) return true;
    if (width_ <= 0 || height_ <= 0) return false;
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(width_), ti.height = u32(height_);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    ti.format = ctx_.accum_format();
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    accum_ = SDL_CreateGPUTexture(ctx_.device(), &ti);
    if (!accum_) LOG_WARN("3D accumulation target %dx%d: %s", width_, height_, SDL_GetError());
    return accum_ != nullptr;
}

// The finished picture (color_) into the running mean: the k-th at weight 1 / k over the mean of
// the k - 1 before it (the first replaces what was there), then the mean back into color_ to be
// shown. The mean is never cycled: each picture reads the last one's.
bool View3D::add_accumulated(SDL_GPUCommandBuffer* cmd, int pw, int ph, bool show) {
    if (!ensure_accum() || !ensure_quad()) return false;
    if (accum_w_ != pw || accum_h_ != ph) accum_count_ = 0; // (another size: a new mean)
    accum_w_ = pw, accum_h_ = ph;
    const float W = float(width_), H = float(height_);
    Resample r; // one bilinear tap at each texel's centre: the texel itself
    r.scale[0] = float(pw) / W, r.scale[1] = float(ph) / H;
    r.clamp[0] = 0.5f / W, r.clamp[1] = 0.5f / H;
    r.clamp[2] = (float(pw) - 0.5f) / W, r.clamp[3] = (float(ph) - 0.5f) / H;
    r.transfer = accum_linear() ? 1 : 0;
    const SDL_GPUViewport vp{0, 0, float(pw), float(ph), 0, 1};
    const SDL_Rect sc{0, 0, pw, ph};
    SDL_GPUColorTargetInfo at{};
    at.texture = accum_;
    at.load_op = accum_count_ == 0 ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_LOAD;
    at.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &at, 1, nullptr);
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    encode_resample(cmd, pass, color_, r, 1.0f / float(accum_count_ + 1), 0.0f, true, nullptr, true);
    SDL_EndGPURenderPass(pass);
    ++accum_count_;
    return !show || show_accumulated(cmd, pw, ph);
}

// The running mean into color_ (to the colour format), for the composite.
bool View3D::show_accumulated(SDL_GPUCommandBuffer* cmd, int pw, int ph) {
    if (!accum_ || !ensure_quad()) return false;
    const float W = float(width_), H = float(height_);
    Resample r;
    r.scale[0] = float(pw) / W, r.scale[1] = float(ph) / H;
    r.clamp[0] = 0.5f / W, r.clamp[1] = 0.5f / H;
    r.clamp[2] = (float(pw) - 0.5f) / W, r.clamp[3] = (float(ph) - 0.5f) / H;
    r.transfer = accum_linear() ? 2 : 0;
    const SDL_GPUViewport vp{0, 0, float(pw), float(ph), 0, 1};
    const SDL_Rect sc{0, 0, pw, ph};
    SDL_GPUColorTargetInfo ct{};
    ct.texture = color_;
    ct.load_op = SDL_GPU_LOADOP_LOAD; // (its alpha: the frame alpha the composite may keep)
    ct.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    encode_resample(cmd, pass, accum_, r, 1.0f, 0.0f, true);
    SDL_EndGPURenderPass(pass);
    return true;
}

// The last picture shown still sits in color_ (draw did not copy it): copy it to last_ before color_ is
// written again. Every writer of color_ that does not replace or invalidate last_ calls this first.
void View3D::flush_last(SDL_GPUCommandBuffer* cmd) {
    if (!last_pending_) return;
    last_pending_ = false;
    if (last_valid_ && last_ && color_) copy_picture(cmd, color_, last_, last_w_, last_h_, last_cycle_);
}

void View3D::copy_picture(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* from, SDL_GPUTexture* to, int w, int h,
                          bool cycle) {
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureLocation src{}, dst{};
    src.texture = from, dst.texture = to;
    SDL_CopyGPUTextureToTexture(cp, &src, &dst, u32(w), u32(h), 1, cycle); // the picture's corner
    SDL_EndGPUCopyPass(cp);
}

// One picture (its picture_w x picture_h corner of a target-sized texture) over this frame's
// picture through the model shader's post mode (params.w 5): sampled 1:1 when the sizes match
// (scaled when the dynamic scale changed since it was taken), graded when `grade` is given,
// blended at `alpha` (1: replaces); `single`: drawn into a one-sample target with no depth.
void View3D::encode_post(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, SDL_GPUTexture* picture, int picture_w,
                         int picture_h, float alpha, const DrawOptions::PostGrade* grade, SDL_GPUTexture* table,
                         bool single) {
    if (picture_w <= 0 || picture_h <= 0) return;
    // The quad's texture coordinates span the whole texture: a viewport that many target-sizes
    // across puts the picture's corner over this frame's (the whole target when the sizes match);
    // the scissor keeps to this frame's.
    SDL_GPUViewport vp{0, 0, float(width_), float(height_), 0, 1};
    if (picture_w != used_w_ || picture_h != used_h_) {
        vp.w = float(used_w_) * float(width_) / float(picture_w);
        vp.h = float(used_h_) * float(height_) / float(picture_h);
        // Past the smallest viewport limit Vulkan allows: an old picture from a much smaller scale.
        if (vp.w > std::max(4096.0f, float(width_)) || vp.h > std::max(4096.0f, float(height_))) return;
    }
    const SDL_Rect sc{0, 0, used_w_, used_h_};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    if (!ensure_quad()) return;
    PipelineKey key;
    key.blend = alpha >= 1.0f ? BlendMode::Opaque : BlendMode::Alpha;
    key.cull = CullMode::None;
    key.depth_write = false;
    key.single = single;
    key.post = true;
    SDL_GPUGraphicsPipeline* p = get_pipeline(key);
    if (!p) return;
    SDL_BindGPUGraphicsPipeline(pass, p);
    SDL_GPUBufferBinding vb{quad_vb_, 0}, ib{quad_ib_, 0};
    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
    SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
    VertexUniforms vu{};
    const Mat4 id;
    std::copy(id.m.begin(), id.m.end(), vu.mvp);
    std::copy(id.m.begin(), id.m.end(), vu.model);
    std::copy(id.m.begin(), id.m.end(), vu.normal_mat);
    SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
    VertexLighting off{};
    SDL_PushGPUVertexUniformData(cmd, 1, &off, sizeof(off));
    SDL_GPUTextureSamplerBinding sbs[3] = {{picture, ctx_.sampler(true, true)},
                                           {placeholder_cube(), ctx_.sampler(true, true)},
                                           {table ? table : ctx_.white_texture(), ctx_.sampler(true, true, true)}};
    SDL_BindGPUFragmentSamplers(pass, 0, sbs, 3);
    FragmentUniforms fu{};
    fu.params[0] = -1, fu.params[1] = 1, fu.params[3] = 5;
    fu.tint[0] = fu.tint[1] = fu.tint[2] = 1, fu.tint[3] = alpha;
    fu.light_dir[1] = 1;
    if (grade) {
        for (int i = 0; i < 3; ++i) fu.grade[i] = grade->curve[i];
        fu.grade[3] = grade->saturation;
        fu.grade2[0] = grade->black, fu.grade2[1] = grade->white, fu.grade2[2] = table ? 2.0f : 1.0f;
    }
    SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
    SDL_DrawGPUIndexedPrimitives(pass, 6, 1, 0, 0, 0);
    ++stats_.draw_calls;
}

// --- The passes after the scene (presentation §L6) -------------------------------------------

View3D::ScreenUpload View3D::upload_screen(SDL_GPUCommandBuffer* cmd, const DrawOptions& o, int picture_w,
                                           int picture_h) {
    ScreenUpload up;
    const ScreenBatch* batches[3] = {o.haze, o.overlay, o.vignette};
    u32* firsts[3] = {&up.haze, &up.overlay, &up.vignette};
    std::vector<scene::Vertex> verts;
    std::vector<u32> idx;
    for (int k = 0; k < 3; ++k) {
        const ScreenBatch* b = batches[k];
        *firsts[k] = u32(idx.size());
        if (!b || b->empty()) continue;
        const u32 base = u32(verts.size());
        const float rw = std::max(b->rect.w, 1e-6f), rh = std::max(b->rect.h, 1e-6f);
        for (const ScreenBatch::Vertex& s : b->verts) {
            scene::Vertex v{};
            const float nx = (s.x - b->rect.x) / rw, ny = (s.y - b->rect.y) / rh;
            v.pos[0] = 2.0f * nx - 1.0f, v.pos[1] = 1.0f - 2.0f * ny, v.pos[2] = s.depth;
            if (k == 0) v.pos[2] = 1.0f; // the haze: in front of everything
            v.normal[2] = 1;
            if (k == 0) { // the haze: texture coordinates in the rect's units, on the copy's picture corner
                v.uv[0] = (s.u - b->rect.x) / rw * float(picture_w) / float(std::max(width_, 1));
                v.uv[1] = (s.v - b->rect.y) / rh * float(picture_h) / float(std::max(height_, 1));
            } else {
                v.uv[0] = s.u, v.uv[1] = s.v;
            }
            u32 c = 0;
            for (int i = 0; i < 4; ++i) c |= u32(std::lround(std::clamp(s.rgba[i], 0.0f, 1.0f) * 255.0f)) << (8 * i);
            v.color = c;
            verts.push_back(v);
        }
        for (u32 i : b->idx) idx.push_back(base + i);
    }
    if (verts.empty() || idx.empty()) return up;
    up.ok = screen_.upload(ctx_.device(), cmd, verts.data(), u32(verts.size() * sizeof(scene::Vertex)), idx.data(),
                           u32(idx.size() * sizeof(u32)));
    return up;
}

bool View3D::upload_clipped(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                            const std::vector<DrawItem>& items, const DrawOptions& opt) {
    clipped_.clear();
    const Mat4 view_proj = proj * view;
    float planes[6][4];
    frustum_planes(view_proj, planes);
    auto& corners = clip_corners_;
    auto& tris = clip_tris_;
    auto& clip = clip_pos_;
    auto& outside = clip_outside_;
    corners.clear();
    tris.clear();
    for (const DrawItem& item : items) {
        const GpuModel* model = item.model;
        const GpuModel::Geometry* g = model ? model->geometry() : nullptr;
        if (!item.guard_band || !g || !model->valid() || item.late) continue;
        const float near_w = opt.guard_near / clip_scale(item);
        const float far_w = item_far(item, opt);
        const int lod = item_lod(item, opt);
        const std::vector<GpuModel::MeshInfo>& meshes = model->meshes();
        for_each_mesh(item, [&](size_t mi) {
            const GpuModel::MeshInfo& mesh = meshes[mi];
            if (lod >= 0 && mesh.lod != lod) return;
            const Placed m = place(item, mesh, eye);
            if (culled(item, m, opt, planes, view) || inside_guard_band(view_proj, m.center, m.radius, near_w, far_w))
                return;
            // The mesh's vertices in clip space, and whether GT3's VU clips them: with a margin, so
            // every vertex model.vert finds outside is (a triangle the static draw leaves out is
            // always here; the clipped draw drops what the GPU keeps itself).
            const size_t first = size_t(mesh.vertex_offset);
            const size_t end = mi + 1 < meshes.size() ? size_t(meshes[mi + 1].vertex_offset) : g->vertices.size();
            if (end < first || end > g->vertices.size()) return;
            const Mat4 mvp = view_proj * m.world;
            clip.resize(end - first);
            outside.assign(end - first, 0xFF); // 0xFF: not transformed yet; else 0x40 outside the guard band, with bits
                                               // 0-5 the planes the vertex is beyond (+x, -x, +y, -y, far, near)
            const float m00 = mvp.m[0], m01 = mvp.m[4], m02 = mvp.m[8],  m03 = mvp.m[12];
            const float m10 = mvp.m[1], m11 = mvp.m[5], m12 = mvp.m[9],  m13 = mvp.m[13];
            const float m30 = mvp.m[3], m31 = mvp.m[7], m32 = mvp.m[11], m33 = mvp.m[15];
            const float near_guard = near_w * (1.0f + 1e-4f) + 1e-6f;
            const float far_guard = far_w * (1.0f - 1e-4f);
            const scene::Vertex* vbase = g->vertices.data() + first;
            auto vertex = [&](u32 k) {
                if (outside[k] != 0xFF) return;
                const float* q = vbase[k].pos;
                ClipPos& c = clip[k];
                const float cx = m00 * q[0] + m01 * q[1] + m02 * q[2] + m03;
                const float cy = m10 * q[0] + m11 * q[1] + m12 * q[2] + m13;
                const float cw = m30 * q[0] + m31 * q[1] + m32 * q[2] + m33;
                c.x = cx, c.y = cy, c.w = cw;
                const float w2 = 2.0f * cw * (1.0f - 1e-4f);
                u8 f = (cw < near_guard || std::fabs(cx) > w2 || std::fabs(cy) > w2 || (far_w > 0 && cw > far_guard))
                           ? 0x40
                           : 0;
                if (f) {
                    const float aw = std::fabs(cw);
                    if (cx > aw) f |= 0x01;
                    if (cx < -aw) f |= 0x02;
                    if (cy > aw) f |= 0x04;
                    if (cy < -aw) f |= 0x08;
                    if (cw < near_w) f |= 0x20;
                    if (far_w > 0 && cw > far_w) f |= 0x10;
                }
                outside[k] = f;
            };
            for (size_t pi = 0; pi < mesh.primitives.size(); ++pi) {
                const scene::Primitive& p = mesh.primitives[pi];
                // A primitive wholly inside (none of its triangles clipped) or wholly past the far
                // plane (all culled; the primitive's own draw leaves them out too) needs nothing.
                if (pi < mesh.primitive_spheres.size()) {
                    const GpuModel::MeshInfo::Sphere& ps = mesh.primitive_spheres[pi];
                    const Vec3 c = m.world.transform_point(ps.center);
                    const float r = ps.radius * m.scale;
                    if (opt.frustum_cull && sphere_outside_frustum(planes, c, r)) continue;
                    if (inside_guard_band(view_proj, c, r, near_w, far_w)) continue;
                    if (far_w > 0 && eye_depth(view, c) - r > far_w) continue;
                }
                const u32 tri_first = u32(tris.size());
                bool had_outside = false;
                const size_t base = size_t(mesh.index_offset) + p.first_index;
                const u32 clip_sz = u32(clip.size());
                for (u32 t = 0; t + 2 < p.index_count && base + t + 2 < g->indices.size(); t += 3) {
                    const u32* abc = &g->indices[base + t];
                    const u32 a0 = abc[0], a1 = abc[1], a2 = abc[2];
                    if (a0 >= clip_sz || a1 >= clip_sz || a2 >= clip_sz) continue;
                    vertex(a0), vertex(a1), vertex(a2);
                    const u8 o0 = outside[a0], o1 = outside[a1], o2 = outside[a2];
                    if (((o0 | o1 | o2) & 0x40) == 0) continue; // (all inside the guard band: drawn whole)
                    if ((o0 & o1 & o2 & 0x3F) != 0) continue;   // (all beyond one plane: not seen)
                    had_outside = true;
                    // Clipped in the order of their positions (clip_order), the same for every pass
                    // that lists this triangle; the stored order is a rotation of it (even) or not.
                    const float* const pos[3] = {g->vertices[first + abc[0]].pos, g->vertices[first + abc[1]].pos,
                                                 g->vertices[first + abc[2]].pos};
                    int order[3];
                    clip_order(pos, order);
                    const u32 s[3] = {abc[order[0]], abc[order[1]], abc[order[2]]};
                    const bool even = (abc[0] == s[0] && abc[1] == s[1]) || (abc[0] == s[1] && abc[1] == s[2]) ||
                                      (abc[0] == s[2] && abc[1] == s[0]);
                    const ClipPos v[3] = {clip[s[0]], clip[s[1]], clip[s[2]]};
                    ClipCorner out[kMaxClipCorners];
                    const int n = guard_clip(v, near_w, far_w, out);
                    if (n < 3) continue;
                    const u32 at = u32(corners.size());
                    for (int i = 0; i < n; ++i) {
                        ClipVertex cv;
                        for (int k = 0; k < 3; ++k) cv.v[k] = g->vertices[first + s[k]], cv.b[k] = out[i].b[k];
                        corners.push_back(cv);
                    }
                    // GT3's strip, each piece wound as the stored triangle: the sign of the
                    // determinant of its corners' weights is the sign of its turn about the
                    // triangle's.
                    for (int i = 0; i + 2 < n; ++i) {
                        const float* a = out[i].b;
                        const float* b = out[i + 1].b;
                        const float* c = out[i + 2].b;
                        const float det = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
                                          a[2] * (b[0] * c[1] - b[1] * c[0]);
                        if (det == 0) continue;
                        const u32 j = (det > 0) == even ? 1 : 2; // the second corner (else swapped)
                        tris.insert(tris.end(), {at + u32(i), at + u32(i) + j, at + u32(i) + 3 - j});
                    }
                }
                if (had_outside || tris.size() > tri_first)
                    clipped_[{&item, &mesh, pi}] = {tri_first, u32(tris.size()) - tri_first};
            }
        });
    }
    return tris.empty() || clip_.upload(ctx_.device(), cmd, corners.data(), u32(corners.size() * sizeof(ClipVertex)),
                                        tris.data(), u32(tris.size() * sizeof(u32)));
}

void View3D::encode_screen(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const ScreenBatch& b, u32 first_index,
                           bool frame, bool single) {
    if (b.empty() || !screen_.vb || !screen_.ib) return;
    const SDL_GPUViewport vp{0, 0, float(used_w_), float(used_h_), 0, 1};
    const SDL_Rect sc{0, 0, used_w_, used_h_};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    SDL_GPUBufferBinding vb{screen_.vb, 0}, ib{screen_.ib, 0};
    VertexUniforms vu{};
    const Mat4 id;
    std::copy(id.m.begin(), id.m.end(), vu.mvp);
    std::copy(id.m.begin(), id.m.end(), vu.model);
    std::copy(id.m.begin(), id.m.end(), vu.normal_mat);
    SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
    VertexLighting off{};
    SDL_PushGPUVertexUniformData(cmd, 1, &off, sizeof(off));
    for (const ScreenBatch::Draw& d : b.draws) {
        PipelineKey key;
        key.blend = d.blend;
        key.cull = CullMode::None;
        key.depth_write = false;
        key.single = single;
        key.fx = frame && haze_low_valid_;
        key.hdr = hdr_active_;
        SDL_GPUGraphicsPipeline* p = get_pipeline(key);
        if (!p || d.count == 0) continue;
        SDL_BindGPUGraphicsPipeline(pass, p);
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        SDL_GPUTexture* tex = frame ? haze_src_ : d.texture && d.texture->gpu() ? d.texture->gpu() : ctx_.white_texture();
        const bool low = frame && haze_low_valid_;
        SDL_GPUTextureSamplerBinding sbs[3] = {{tex, ctx_.sampler(true, true, true)},
                                               {placeholder_cube(), ctx_.sampler(true, true)},
                                               {low ? haze_low_.tex : ctx_.white_texture(), ctx_.sampler(true, true, true)}};
        SDL_BindGPUFragmentSamplers(pass, 0, sbs, 3);
        FragmentUniforms fu{};
        fu.light_dir[1] = 1;
        fu.params[0] = -1; // no alpha test
        fu.params[1] = 1;  // unlit: texture x vertex colour
        if (hdr_active_ && !frame) {
            fu.picture[2] = 1.0f / std::max(1.0f, float(d.passes)); // (a lamp drawn in several passes keeps its size)
            fu.picture[3] = 3.0f; // the HDR target: lamp bulbs and the sun's disc brightened at their cores
        }
        for (float& t : fu.tint) t = 1;
        if (frame) {
            // The post mode: the picture's copy, its alpha ignored; GS ALPHA FIX 64 = 0.5.
            fu.params[3] = 5;
            fu.tint[3] = 0.5f;
            if (low) { // the field-sized copy displaced, plus this pixel's finer detail (model.frag)
                const float px = float(used_w_) / float(width_), py = float(used_h_) / float(height_);
                const float lx = float(haze_low_.w) / float(haze_low_.cap_w), ly = float(haze_low_.h) / float(haze_low_.cap_h);
                fu.view_row0[0] = px, fu.view_row0[1] = py, fu.view_row0[2] = lx, fu.view_row0[3] = ly;
                fu.view_row1[0] = lx / px, fu.view_row1[1] = ly / py;
                fu.flat_color[3] = 1;
            }
        }
        SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
        for (int k = 0; k < d.passes; ++k) {
            SDL_DrawGPUIndexedPrimitives(pass, d.count, 1, first_index + d.first, 0, 0);
            ++stats_.draw_calls;
        }
    }
}

// --- Off-screen particles (DrawOptions::offscreen_particles) ---------------------------------------------------

int View3D::offscreen_division(const DrawOptions& o) {
    int d = o.offscreen_particles;
    if (d < 0) {
        static const int env = [] {
            const char* v = SDL_getenv("GT3R_OFFSCREEN_PARTICLES");
            return v ? std::atoi(v) : 0;
        }();
        d = env;
    }
    return d == 1 || d == 2 || d == 4 ? d : 0;
}

void View3D::release_osp() {
    for (SDL_GPUTexture** t : {&osp_color_, &osp_through_, &osp_depth_}) {
        if (*t) SDL_ReleaseGPUTexture(ctx_.device(), *t);
        *t = nullptr;
    }
    osp_w_ = osp_h_ = osp_div_ = 0;
}

bool View3D::ensure_osp(int div) {
    if (ctx_.gles() || width_ <= 0 || height_ <= 0) return false;
    const int w = std::max(1, (width_ + div - 1) / div), h = std::max(1, (height_ + div - 1) / div);
    if (osp_color_ && osp_w_ == w && osp_h_ == h) return true;
    release_osp();
    SDL_GPUDevice* dev = ctx_.device();
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.width = u32(w), ti.height = u32(h);
    ti.layer_count_or_depth = 1, ti.num_levels = 1;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    osp_color_ = SDL_CreateGPUTexture(dev, &ti);
    osp_through_ = SDL_CreateGPUTexture(dev, &ti);
    ti.format = ctx_.depth_format();
    ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    osp_depth_ = SDL_CreateGPUTexture(dev, &ti);
    if (!osp_color_ || !osp_through_ || !osp_depth_) {
        LOG_WARN("Off-screen particle targets %dx%d failed: %s", w, h, SDL_GetError());
        release_osp();
        return false;
    }
    osp_w_ = w, osp_h_ = h, osp_div_ = div;
    LOG_INFO("Off-screen particles: %dx%d (1/%d of %dx%d)", w, h, div, width_, height_);
    return true;
}

// Three one-sample passes at 1 / osp_div_ of the view: the scene's depth (the items before the late ones, each pass
// that writes depth), the late items' colour over black and their transmittance over white, both tested against
// that depth. The view then shows scene x transmittance + colour (encode_osp_composite): what drawing them back to
// front over it gives, for the alpha-blended and the additive draws alike.
bool View3D::encode_offscreen_particles(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                                        const std::vector<DrawItem>& items, const DrawOptions& opt, bool cycle) {
    // Compute conservative screen-space scissor of visible late items (expanded for the 5x5 tent composite).
    float min_x = 2.0f, max_x = -2.0f, min_y = 2.0f, max_y = -2.0f;
    bool any_vis = false, full_rect = false;
    for (const DrawItem& item : items) {
        if (!item.late || !item.model || !item.model->valid() || item.cinema_class == 2 || item.spin_mask_shape) continue;
        const int lod = item_lod(item, opt);
        for_each_mesh(item, [&](size_t mi) {
            if (full_rect) return;
            const GpuModel::MeshInfo& mesh = item.model->meshes()[mi];
            if (lod >= 0 && mesh.lod != lod) return;
            const Placed m = place(item, mesh, eye);
            const Vec3 ec = view.transform_point(m.center);
            const float r = m.radius * 1.05f;
            if (ec.z - r > 0.0f) return; // wholly behind camera
            if (ec.z + r >= -0.05f) {
                any_vis = full_rect = true;
                return;
            }
            for (int sx : {-1, 1})
                for (int sy : {-1, 1})
                    for (int sz : {-1, 1}) {
                        const float x = ec.x + sx * r, y = ec.y + sy * r, z = ec.z + sz * r;
                        const float cw = proj.at(3, 0) * x + proj.at(3, 1) * y + proj.at(3, 2) * z + proj.at(3, 3);
                        if (cw <= 1e-4f) {
                            any_vis = full_rect = true;
                            return;
                        }
                        const float cx = (proj.at(0, 0) * x + proj.at(0, 1) * y + proj.at(0, 2) * z + proj.at(0, 3)) / cw;
                        const float cy = (proj.at(1, 0) * x + proj.at(1, 1) * y + proj.at(1, 2) * z + proj.at(1, 3)) / cw;
                        min_x = std::min(min_x, cx), max_x = std::max(max_x, cx);
                        min_y = std::min(min_y, cy), max_y = std::max(max_y, cy);
                        any_vis = true;
                    }
        });
        if (full_rect) break;
    }
    if (!any_vis) {
        osp_scissor_ = {0, 0, 0, 0};
        return false;
    }
    if (full_rect) {
        osp_scissor_ = {0, 0, used_w_, used_h_};
    } else {
        const int pad = 5 * osp_div_ + 4;
        const int x0 = std::clamp(int(std::floor((min_x * 0.5f + 0.5f) * float(used_w_))) - pad, 0, used_w_);
        const int x1 = std::clamp(int(std::ceil((max_x * 0.5f + 0.5f) * float(used_w_))) + pad, 0, used_w_);
        const int y0 = std::clamp(int(std::floor((0.5f - max_y * 0.5f) * float(used_h_))) - pad, 0, used_h_);
        const int y1 = std::clamp(int(std::ceil((0.5f - min_y * 0.5f) * float(used_h_))) + pad, 0, used_h_);
        if (x1 <= x0 || y1 <= y0) {
            osp_scissor_ = {0, 0, 0, 0};
            return false;
        }
        osp_scissor_ = {x0, y0, x1 - x0, y1 - y0};
    }
    const float lw = float(used_w_) / float(osp_div_), lh = float(used_h_) / float(osp_div_);
    const SDL_GPUViewport vp{0, 0, lw, lh, 0, 1};
    const int max_lw = std::min(osp_w_, int(std::ceil(lw)));
    const int max_lh = std::min(osp_h_, int(std::ceil(lh)));
    const int lx0 = std::clamp(osp_scissor_.x / osp_div_ - 4, 0, max_lw);
    const int ly0 = std::clamp(osp_scissor_.y / osp_div_ - 4, 0, max_lh);
    const int lx1 = std::clamp((osp_scissor_.x + osp_scissor_.w + osp_div_ - 1) / osp_div_ + 4, lx0, max_lw);
    const int ly1 = std::clamp((osp_scissor_.y + osp_scissor_.h + osp_div_ - 1) / osp_div_ + 4, ly0, max_lh);
    const SDL_Rect sc{lx0, ly0, lx1 - lx0, ly1 - ly0};
    if (sc.w <= 0 || sc.h <= 0) {
        osp_scissor_ = {0, 0, 0, 0};
        return false;
    }
    const DrawStats kept = stats_;
    for (int k = 1; k <= 3; ++k) {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = k == 3 ? osp_through_ : osp_color_;
        const float c = k == 3 ? 1.0f : 0.0f;
        ct.clear_color = {c, c, c, 1};
        ct.load_op = SDL_GPU_LOADOP_CLEAR;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPUDepthStencilTargetInfo dt{};
        dt.texture = osp_depth_;
        dt.clear_depth = kFarDepth;
        dt.load_op = k == 1 ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        dt.store_op = k < 3 ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE, dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        if (k == 1) ct.load_op = SDL_GPU_LOADOP_DONT_CARE, ct.store_op = SDL_GPU_STOREOP_DONT_CARE; // (no colour written)
        // Each target is wholly cleared (or, the colour of the depth pass, unused) before it is drawn into, so each
        // frame takes a fresh one, as the view's other targets do: the colour in the depth pass (the colour pass then
        // draws into that one), the transmittance in its own pass, the depth in the depth pass.
        ct.cycle = cycle && k != 2;
        dt.cycle = cycle && k == 1;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
        if (!pass) return false;
        SDL_SetGPUViewport(pass, &vp);
        SDL_SetGPUScissor(pass, &sc);
        osp_pass_ = k;
        encode(cmd, pass, view, proj, eye, items, opt, k == 1 ? Items::Early : Items::Late);
        osp_pass_ = 0;
        SDL_EndGPURenderPass(pass);
    }
    stats_ = kept;
    return true;
}

// The off-screen particles over the view (in its pass, where the late items go): the view times their
// transmittance, then their colour added, each stretched from 1 / osp_div_ of the size. Where an object cuts them, a
// step of a fifth or more per texel in their opacity or brightness (model.frag's dof_sample: 4 bilinear taps a texel out
// diagonally, a smoothed Sobel filter; their own borders fade more gently), a tent of 5 x 5 taps a texel apart (1, 2/3,
// 1/3) blurs the blocks of the smaller depth's test into each other; bilinear elsewhere.
void View3D::encode_osp_composite(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass) {
    const float W = float(osp_w_), H = float(osp_h_);
    const float lw = float(used_w_) / float(osp_div_), lh = float(used_h_) / float(osp_div_);
    Resample r;
    r.scale[0] = lw / W, r.scale[1] = lh / H;
    r.clamp[0] = 0.5f / W, r.clamp[1] = 0.5f / H;
    r.clamp[2] = (lw - 0.5f) / W, r.clamp[3] = (lh - 0.5f) / H;
    r.guide = osp_through_, r.edges = 0.2f;
    r.taps[0] = r.taps[1] = 5;
    r.step[0] = 1.0f / W, r.step[1] = 1.0f / H;
    r.sigma[0] = r.sigma[1] = -3.0f;
    if (osp_scissor_.w > 0 && osp_scissor_.h > 0) SDL_SetGPUScissor(pass, &osp_scissor_);
    r.multiply = true;
    encode_resample(cmd, pass, osp_through_, r, 1.0f, 1.0f, false);
    r.multiply = false, r.additive = true;
    encode_resample(cmd, pass, osp_color_, r, 1.0f, 1.0f, false);
    const SDL_Rect full_sc{0, 0, used_w_, used_h_};
    SDL_SetGPUScissor(pass, &full_sc);
}

void View3D::encode_after_scene(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const Mat4& view, const Mat4& proj,
                                const Vec3& eye, const std::vector<DrawItem>& items, const DrawOptions& o,
                                const ScreenUpload& up) {
    const SDL_GPUViewport vp{0, 0, float(used_w_), float(used_h_), 0, 1};
    const SDL_Rect sc{0, 0, used_w_, used_h_};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    // The late items (the tyre smoke), with the scene's depth; their counts add to the scene's.
    const DrawStats early = stats_;
    // Drawn off screen before the scene (encode_offscreen_particles), then the passes the off-screen ones leave out,
    // straight into the view (osp_rest_).
    if (osp_ready_) encode_osp_composite(cmd, pass), osp_rest_ = true;
    encode(cmd, pass, view, proj, eye, items, o, Items::Late);
    osp_rest_ = false;
    stats_.meshes_drawn += early.meshes_drawn, stats_.meshes_culled += early.meshes_culled;
    stats_.draw_calls += early.draw_calls, stats_.triangles += early.triangles;
    if (up.ok && o.overlay && !o.overlay->empty()) encode_screen(cmd, pass, *o.overlay, up.overlay, false);
}

// A quad over the viewport: clip-space corners (an identity transform), texture rows from the
// top (SDL_GPU), v_uv 0..1 across.
bool View3D::ensure_quad() {
    if (quad_vb_ && quad_ib_) return true;
    scene::Vertex v[4] = {};
    const float xy[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}}, uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (int i = 0; i < 4; ++i) {
        v[i].pos[0] = xy[i][0], v[i].pos[1] = xy[i][1], v[i].pos[2] = 0;
        v[i].normal[2] = 1;
        v[i].uv[0] = uv[i][0], v[i].uv[1] = uv[i][1];
    }
    const u32 idx[6] = {0, 2, 1, 1, 2, 3};
    Uploader up(ctx_.device());
    if (!quad_vb_) quad_vb_ = up.buffer(SDL_GPU_BUFFERUSAGE_VERTEX, v, sizeof(v));
    if (!quad_ib_) quad_ib_ = up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, idx, sizeof(idx));
    up.submit();
    return quad_vb_ && quad_ib_;
}

void View3D::release_dof_levels() {
    for (DofLevel* set : {dof_level_, dof_tmp_, &haze_low_, &glow_})
        for (int k = 0; k < (set == dof_level_ ? 5 : set == dof_tmp_ ? 2 : 1); ++k) {
            if (set[k].tex) SDL_ReleaseGPUTexture(ctx_.device(), set[k].tex);
            set[k] = {};
        }
}

// A w x h picture in the corner of `l`'s texture (created on first use; again only when a larger
// picture needs more).
bool View3D::ensure_dof_texture(DofLevel& l, int w, int h) {
    w = std::max(w, 1), h = std::max(h, 1);
    if (!l.tex || l.cap_w < w || l.cap_h < h) {
        if (l.tex) SDL_ReleaseGPUTexture(ctx_.device(), l.tex);
        const int cw = std::max(w, l.cap_w), ch = std::max(h, l.cap_h);
        SDL_GPUTextureCreateInfo ti{};
        ti.type = SDL_GPU_TEXTURETYPE_2D;
        ti.width = u32(cw), ti.height = u32(ch);
        ti.layer_count_or_depth = 1;
        ti.num_levels = 1;
        ti.format = GpuContext::kColorFormat;
        ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
        l.tex = SDL_CreateGPUTexture(ctx_.device(), &ti);
        l.cap_w = cw, l.cap_h = ch;
        if (!l.tex) {
            LOG_WARN("Depth of field target %dx%d: %s", cw, ch, SDL_GetError());
            release_dof_levels();
            return false;
        }
    }
    l.w = w, l.h = h;
    return true;
}

// The downsampled pictures for a pw x ph picture `aspect` times as wide as high. Up to the frame's
// 448 lines GT3's pyramid at its sizes; taller pictures get each level at their own resolution:
// `dx` x `dy` pixels a texel, as many as keep its blur (dof_level_blur) over 1.2 texels, and the
// two intermediate pictures of its blur.
bool View3D::ensure_dof_levels(float aspect, int pw, int ph, bool pyramid) {
    const bool frame = ph <= 448 || pyramid;
    const float px[2] = {float(pw) / (480.0f * aspect), float(ph) / 448.0f}; // picture pixels a frame pixel
    int tmp_w = 1, tmp_h = 1;
    for (int k = 0; k < 5; ++k) {
        DofLevel& l = dof_level_[k];
        std::array<int, 2> size = dof_level_size(k, aspect);
        l.dx = l.dy = 1;
        if (!frame) {
            const DofBlur b = dof_level_blur(k);
            int d[2] = {1, 1};
            for (int a = 0; a < 2; ++a)
                while (d[a] * 2 <= 16 && float(d[a] * 2) * 1.2f <= b.sigma[a] * px[a]) d[a] *= 2;
            l.dx = d[0], l.dy = d[1];
            size = {(pw + d[0] - 1) / d[0], (ph + d[1] - 1) / d[1]};
            tmp_w = std::max(tmp_w, size[0]), tmp_h = std::max(tmp_h, size[1]);
        }
        if (!ensure_dof_texture(l, size[0], size[1])) return false;
    }
    if (!frame)
        for (DofLevel& t : dof_tmp_)
            if (!ensure_dof_texture(t, tmp_w, tmp_h)) return false;
    return true;
}

void View3D::encode_resample(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, SDL_GPUTexture* src,
                             const Resample& r, float alpha, float depth, bool single, SDL_GPUTexture* mask, bool accum,
                             bool hdr) {
    PipelineKey key;
    key.accum = accum;
    key.hdr = hdr;
    key.blend = r.additive ? BlendMode::Additive : alpha >= 1.0f && !mask ? BlendMode::Opaque : BlendMode::Alpha;
    if (r.multiply) key.blend = BlendMode::Opaque, key.offscreen = 4;
    key.cull = CullMode::None;
    key.depth_write = false;
    key.single = single;
    key.resample = true;
    SDL_GPUGraphicsPipeline* p = get_pipeline(key);
    if (!p) return;
    SDL_BindGPUGraphicsPipeline(pass, p);
    SDL_GPUBufferBinding vb{quad_vb_, 0}, ib{quad_ib_, 0};
    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
    SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
    VertexUniforms vu{};
    const Mat4 at_depth = translate({0, 0, depth}), id;
    std::copy(at_depth.m.begin(), at_depth.m.end(), vu.mvp);
    std::copy(id.m.begin(), id.m.end(), vu.model);
    std::copy(id.m.begin(), id.m.end(), vu.normal_mat);
    SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
    VertexLighting off{};
    SDL_PushGPUVertexUniformData(cmd, 1, &off, sizeof(off));
    SDL_GPUTextureSamplerBinding sbs[3] = {{src, ctx_.sampler(true, true, true)},
                                           {placeholder_cube(), ctx_.sampler(true, true)},
                                           {mask ? mask : r.guide ? r.guide : ctx_.white_texture(), ctx_.sampler(true, true, true)}};
    SDL_BindGPUFragmentSamplers(pass, 0, sbs, 3);
    FragmentUniforms fu{};
    fu.params[0] = -1, fu.params[1] = 1, fu.params[2] = float(r.transfer), fu.params[3] = 6;
    if (r.edges > 0 && !mask) fu.picture[3] = 1, fu.picture[1] = r.edges; // (model.frag's dof_sample)
    fu.flat_color[2] = mask ? 1.0f : 0.0f;
    fu.flat_color[3] = r.threshold;
    fu.tint[0] = r.gain[0], fu.tint[1] = r.gain[1], fu.tint[2] = r.gain[2], fu.tint[3] = alpha;
    fu.light_dir[1] = 1;
    fu.view_row0[0] = r.scale[0], fu.view_row0[1] = r.scale[1];
    fu.view_row0[2] = r.offset[0], fu.view_row0[3] = r.offset[1];
    std::copy(r.clamp, r.clamp + 4, fu.view_row1);
    fu.grade[0] = r.taps[0], fu.grade[1] = r.taps[1], fu.grade[2] = r.step[0], fu.grade[3] = r.step[1];
    fu.flat_color[0] = r.sigma[0], fu.flat_color[1] = r.sigma[1];
    SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
    SDL_DrawGPUIndexedPrimitives(pass, 6, 1, 0, 0, 0);
    ++stats_.draw_calls;
}

// A modelled rim's turned copies (DrawItem::spin_turn) leave each pixel the mean of the copies its
// samples hold, a different set from its neighbours' over a 2 x 2 or 4 x 4 cell pattern. Over each
// rim's place on screen the picture is then filtered by a kernel that weighs every cell alike
// (spin_copy_period's taps, from a copy of the picture): the mean of all the copies, at the weight
// of how far apart a pixel's own copies lie at the rim's edge (1 from a pixel on), so a rim hardly
// turning keeps its sharpness. The heat haze's copy of the picture is free by then and is reused.
// With the rims' mask (`masked`, encode_spin_mask: their shapes, DrawItem::spin_mask_shape) the filter
// reads and changes only the pixels of the rims' faces, at their coverage; without it, the whole
// rectangle (the body too).
void View3D::spin_resolve(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* picture, int pw, int ph, bool cycle,
                          bool masked) {
    const int samples = ctx_.gles() ? 1 : ctx_.msaa(); // (the OpenGL ES variant has no sample masks)
    auto weight_of = [&](const SpinRect& s) { return s.period < 2 ? 0.0f : std::min(s.spread_px / float(samples), 1.0f); };
    SDL_GPUTexture* copy_tex = hdr_active_ ? hdr_tmp_ : haze_src_;
    if ((!hdr_active_ && !ensure_post(&haze_src_)) || !copy_tex || !ensure_quad()) return;
    copy_picture(cmd, picture, copy_tex, pw, ph, cycle);
    SDL_GPUColorTargetInfo t{};
    t.texture = picture;
    t.load_op = SDL_GPU_LOADOP_LOAD;
    t.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &t, 1, nullptr);
    if (!pass) return;
    const SDL_GPUViewport vp{0, 0, float(pw), float(ph), 0, 1};
    SDL_SetGPUViewport(pass, &vp);
    const float W = float(width_), H = float(height_);
    Resample r;
    r.scale[0] = float(pw) / W, r.scale[1] = float(ph) / H;
    r.clamp[0] = 0.5f / W, r.clamp[1] = 0.5f / H;
    r.clamp[2] = (float(pw) - 0.5f) / W, r.clamp[3] = (float(ph) - 0.5f) / H;
    r.step[0] = 1.0f / W, r.step[1] = 1.0f / H;
    for (const SpinRect& s : spin_rects_) {
        const float weight = weight_of(s);
        r.taps[0] = r.taps[1] = float(s.period);
        const int x0 = std::clamp(int(std::floor((s.x0 * 0.5f + 0.5f) * float(pw))), 0, pw);
        const int x1 = std::clamp(int(std::ceil((s.x1 * 0.5f + 0.5f) * float(pw))), 0, pw);
        const int y0 = std::clamp(int(std::floor((0.5f - s.y1 * 0.5f) * float(ph))), 0, ph);
        const int y1 = std::clamp(int(std::ceil((0.5f - s.y0 * 0.5f) * float(ph))), 0, ph);
        if (weight < 0.02f || x1 <= x0 || y1 <= y0) continue;
        const SDL_Rect sc{x0, y0, x1 - x0, y1 - y0};
        SDL_SetGPUScissor(pass, &sc);
        encode_resample(cmd, pass, copy_tex, r, weight, 0.0f, true, masked ? spin_mask_ : nullptr, false, hdr_active_);
    }
    SDL_EndGPURenderPass(pass);
}

bool View3D::spin_mask_wanted(const std::vector<DrawItem>& items) const {
    return ctx_.spin_copies() && std::any_of(items.begin(), items.end(), [](const DrawItem& i) {
               return i.spin_mask_shape && !i.late;
           });
}

bool View3D::spin_filter_wanted() const {
    const int samples = ctx_.gles() ? 1 : ctx_.msaa();
    return std::any_of(spin_rects_.begin(), spin_rects_.end(), [&](const SpinRect& s) {
        return s.period >= 2 && std::min(s.spread_px / float(samples), 1.0f) >= 0.02f;
    });
}

bool View3D::encode_spin_mask(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                              const std::vector<DrawItem>& items, const DrawOptions& o, int pw, int ph) {
    if (!ensure_post(&spin_mask_)) return false;
    SDL_GPUColorTargetInfo ct{};
    ct.clear_color = {1, 1, 1, 1};
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    if (msaa_) { // (free again: the scene's samples were resolved)
        ct.texture = msaa_;
        ct.store_op = SDL_GPU_STOREOP_RESOLVE;
        ct.resolve_texture = spin_mask_;
    } else {
        ct.texture = spin_mask_;
        ct.store_op = SDL_GPU_STOREOP_STORE;
    }
    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = pass_depth_;
    dt.load_op = SDL_GPU_LOADOP_LOAD;
    dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
    dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    // (the lighting passes read the scene's depth after this when its pass wrote their G-buffer: kept then)
    dt.store_op = pass_depth_ != depth_ || gbuf_frame_ ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
    if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
    if (!pass) return false;
    const SDL_GPUViewport vp{0, 0, float(pw), float(ph), 0, 1};
    const SDL_Rect sc{0, 0, pw, ph};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    const bool prev_hdr = hdr_active_;
    hdr_active_ = false;
    const DrawStats kept = stats_; // (the frame's counters stay the scene's)
    encode(cmd, pass, view, proj, eye, items, o, Items::SpinMask);
    stats_ = kept;
    hdr_active_ = prev_hdr;
    SDL_EndGPURenderPass(pass);
    return true;
}

// presentation §G17. The GS samples a pixel at its corner, the bilinear filter at the
// coordinate - 0.5: GT3's coordinates (+0.5 +0.5 in the pyramid, -0.5 +0.5 in the layers) make
// each level the mean of 2 x 2 texels of the one before, or of 2 x 1 / 1 x 2 where an axis keeps
// its size (a texel and the next one: that picture moves half a texel right / down), and show
// each pixel its level half a frame pixel up and left of its centre (the blurred picture moves
// half a pixel right and down). Ours keeps those offsets; its texel centres sit at +0.5.
void View3D::encode_dof(SDL_GPUCommandBuffer* cmd, const DrawOptions& o, const Mat4& proj, float aspect,
                        SDL_GPUTexture* out, bool cycle) {
    const int pw = used_w_, ph = used_h_;
    const float W = float(width_), H = float(height_);
    // The picture's texels in scene_ (the target's corner), clamped half a texel in.
    Resample pic;
    pic.scale[0] = float(pw) / W, pic.scale[1] = float(ph) / H;
    pic.clamp[0] = 0.5f / W, pic.clamp[1] = 0.5f / H;
    pic.clamp[2] = (float(pw) - 0.5f) / W, pic.clamp[3] = (float(ph) - 0.5f) / H;
    auto pass_into = [&](const DofLevel& l) {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = l.tex;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = cycle;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        const SDL_GPUViewport vp{0, 0, float(l.w), float(l.h), 0, 1};
        const SDL_Rect sc{0, 0, l.w, l.h};
        SDL_SetGPUViewport(pass, &vp);
        SDL_SetGPUScissor(pass, &sc);
        return pass;
    };
    auto texels = [&](const DofLevel& l) { // a picture's texels in its texture, clamped half a texel in
        Resample r;
        r.scale[0] = float(l.w) / float(l.cap_w), r.scale[1] = float(l.h) / float(l.cap_h);
        r.clamp[0] = 0.5f / float(l.cap_w), r.clamp[1] = 0.5f / float(l.cap_h);
        r.clamp[2] = (float(l.w) - 0.5f) / float(l.cap_w), r.clamp[3] = (float(l.h) - 0.5f) / float(l.cap_h);
        return r;
    };
    // Mean of the picture's texels under each of `l`'s texels (bilinear taps 2 texels apart: exact
    // for an even number of texels).
    auto downsample = [&](const DofLevel& l, float fx, float fy) {
        SDL_GPURenderPass* pass = pass_into(l);
        Resample r = pic;
        r.scale[0] = float(l.w) * fx / W, r.scale[1] = float(l.h) * fy / H;
        r.taps[0] = std::clamp(std::ceil(fx * 0.5f), 1.0f, 8.0f);
        r.taps[1] = std::clamp(std::ceil(fy * 0.5f), 1.0f, 8.0f);
        r.step[0] = fx / r.taps[0] / W, r.step[1] = fy / r.taps[1] / H;
        encode_resample(cmd, pass, scene_, r, 1.0f, 0.0f, true);
        SDL_EndGPURenderPass(pass);
    };
    const bool frame = ph <= 448 || o.dof.pyramid;
    const float frame_w = 480.0f * aspect; // the frame's pixels across (its 448 lines at their spacing)
    if (frame) {
        // Level 0: GT3's 2 x 2 mean of its 640 x 448 frame; levels 1-4 from the one before: a
        // halved axis samples between two texels (their mean), a kept one half a texel on (a
        // texel and the next).
        downsample(dof_level_[0], float(pw) / float(dof_level_[0].w), float(ph) / float(dof_level_[0].h));
        for (int k = 1; k < 5; ++k) {
            const DofLevel &src = dof_level_[k - 1], &dst = dof_level_[k];
            SDL_GPURenderPass* pass = pass_into(dst);
            Resample r = texels(src);
            if (dst.w == src.w) r.offset[0] = 0.5f / float(src.cap_w);
            if (dst.h == src.h) r.offset[1] = 0.5f / float(src.cap_h);
            encode_resample(cmd, pass, src.tex, r, 1.0f, 0.0f, true);
            SDL_EndGPURenderPass(pass);
        }
    } else {
        // A taller picture: each level at its own resolution (dx x dy pixels a texel: their mean),
        // then a Gaussian across and down that brings the spread to the original level's
        // (dof_level_blur, in this picture's pixels; the layers' bilinear filter adds its share).
        const float px[2] = {float(pw) / frame_w, float(ph) / 448.0f};
        for (int k = 0; k < 5; ++k) {
            DofLevel& l = dof_level_[k];
            const DofBlur b = dof_level_blur(k);
            const int d[2] = {l.dx, l.dy};
            float sigma[2];
            for (int a = 0; a < 2; ++a) {
                const float s = b.sigma[a] * px[a], dd = float(d[a]);
                const float rest = s * s - (dd * dd - 1.0f) / 12.0f - dd * dd / 6.0f;
                sigma[a] = std::sqrt(std::max(rest, 0.0625f)) / dd;
            }
            DofLevel &t0 = dof_tmp_[0], &t1 = dof_tmp_[1];
            t0.w = t1.w = l.w, t0.h = t1.h = l.h;
            downsample(t0, float(d[0]), float(d[1]));
            for (int a = 0; a < 2; ++a) {
                const DofLevel& src = a == 0 ? t0 : t1;
                SDL_GPURenderPass* pass = pass_into(a == 0 ? t1 : l);
                Resample r = texels(src);
                const float n = std::min(2.0f * std::ceil(2.5f * sigma[a]) + 1.0f, 15.0f);
                r.taps[a] = n, r.sigma[a] = sigma[a];
                r.step[a] = 1.0f / float(a == 0 ? src.cap_w : src.cap_h);
                encode_resample(cmd, pass, src.tex, r, 1.0f, 0.0f, true);
                SDL_EndGPURenderPass(pass);
            }
        }
    }
    // The layers, each tested (GEQUAL on the reversed depth) at its distance against the scene's
    // depth: the multisampled one with MSAA, so the layers' edges are smooth. The picture and the
    // depth stay for the passes after it (the haze, the smoke, the glare: View3D::draw).
    SDL_GPUColorTargetInfo ct{};
    ct.clear_color = {0, 0, 0, 1};
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    ct.cycle = cycle;
    if (msaa_) {
        ct.texture = msaa_;
        ct.store_op = SDL_GPU_STOREOP_RESOLVE_AND_STORE;
        ct.resolve_texture = out;
        ct.cycle_resolve_texture = cycle;
    } else {
        ct.texture = out;
        ct.store_op = SDL_GPU_STOREOP_STORE;
    }
    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = depth_;
    dt.load_op = SDL_GPU_LOADOP_LOAD;
    dt.store_op = SDL_GPU_STOREOP_STORE;
    dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
    dt.stencil_store_op = ctx_.stencil() ? dt.store_op : SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
    if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
    const SDL_GPUViewport vp{0, 0, float(pw), float(ph), 0, 1};
    const SDL_Rect sc{0, 0, pw, ph};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
    // A distance as this projection's depth (column vectors: clip z = m22 z + m23, w = -z); the
    // near plane's is 1.
    const float m22 = proj.at(2, 2), m23 = proj.at(2, 3);
    const float near = m23 / std::max(1.0f + m22, 1e-6f);
    auto depth_at = [&](float dist) { return dist <= 0 ? 1.0f : std::clamp((m23 - m22 * dist) / dist, 0.0f, 1.0f); };
    for (const DofLayer& layer : dof_layers(o.dof, proj.at(1, 1), near)) {
        if (layer.level < 0) {
            encode_resample(cmd, pass, scene_, pic, 1.0f, depth_at(layer.distance), false);
            continue;
        }
        const DofLevel& l = dof_level_[layer.level];
        Resample r = texels(l);
        if (frame) { // half a frame pixel up and left (the pyramid made the rest of the shift)
            r.offset[0] = -0.5f / frame_w * r.scale[0], r.offset[1] = -0.5f / 448.0f * r.scale[1];
        } else { // the level's texels over the picture's pixels, the original level's whole shift
            const DofBlur b = dof_level_blur(layer.level);
            r.scale[0] = float(pw) / float(l.dx * l.cap_w), r.scale[1] = float(ph) / float(l.dy * l.cap_h);
            r.offset[0] = -b.shift[0] / frame_w * r.scale[0], r.offset[1] = -b.shift[1] / 448.0f * r.scale[1];
        }
        encode_resample(cmd, pass, l.tex, r, layer.alpha, depth_at(layer.distance), false);
    }
    SDL_EndGPURenderPass(pass);
}

bool View3D::draw_to(SDL_GPUTexture* target, int w, int h, const Mat4& view, const Mat4& proj, const Vec3& eye,
                     const std::vector<DrawItem>& items, const DrawOptions& opt,
                     SDL_GPUCommandBuffer* batch_cmd, bool one_sample) {
    if (!target || w <= 0 || h <= 0) return false;
    SDL_GPUDevice* dev = ctx_.device();
    Offscreen& o = direct_;
    const int want_samples = one_sample ? 1 : ctx_.msaa();
    const SDL_GPUSampleCount sc = one_sample ? SDL_GPU_SAMPLECOUNT_1 : ctx_.sample_count();
    if (!o.depth || o.w != w || o.h != h || o.samples != want_samples) {
        for (SDL_GPUTexture** t : {&o.msaa, &o.depth}) {
            if (*t) SDL_ReleaseGPUTexture(dev, *t);
            *t = nullptr;
        }
        SDL_GPUTextureCreateInfo ti{};
        ti.type = SDL_GPU_TEXTURETYPE_2D;
        ti.width = u32(w), ti.height = u32(h);
        ti.layer_count_or_depth = 1;
        ti.num_levels = 1;
        ti.sample_count = sc;
        if (sc != SDL_GPU_SAMPLECOUNT_1) {
            ti.format = GpuContext::kColorFormat;
            ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            o.msaa = SDL_CreateGPUTexture(dev, &ti);
        }
        ti.format = ctx_.depth_format();
        ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        o.depth = SDL_CreateGPUTexture(dev, &ti);
        o.w = w, o.h = h, o.samples = want_samples;
        if (!o.depth || (sc != SDL_GPU_SAMPLECOUNT_1 && !o.msaa)) {
            LOG_WARN("3D target %dx%d: %s", w, h, SDL_GetError());
            return false;
        }
    }
    if (has_depth_reset(items)) ensure_quad();
    SDL_GPUCommandBuffer* cmd = batch_cmd ? batch_cmd : SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) return false;
    SDL_GPUColorTargetInfo ct{};
    ct.clear_color = {opt.clear[0], opt.clear[1], opt.clear[2], opt.clear[3]};
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    if (o.msaa) {
        ct.texture = o.msaa;
        ct.store_op = SDL_GPU_STOREOP_RESOLVE;
        ct.resolve_texture = target;
        ct.cycle = true;
        ct.cycle_resolve_texture = true;
    } else {
        ct.texture = target;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
    }
    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = o.depth;
    dt.clear_depth = kFarDepth;
    dt.load_op = SDL_GPU_LOADOP_CLEAR;
    dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
    dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
    dt.stencil_store_op = ctx_.stencil() ? dt.store_op : SDL_GPU_STOREOP_DONT_CARE;
    dt.cycle = true;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
    const SDL_GPUViewport vp{0, 0, float(w), float(h), 0, 1};
    const SDL_Rect sc_rect{0, 0, w, h};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc_rect);
    if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
    frame_alpha_written_ = false;
    one_sample_pass_ = one_sample && ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1;
    encode(cmd, pass, view, proj, eye, items, opt, Items::Early);
    const DrawStats early = stats_;
    encode(cmd, pass, view, proj, eye, items, opt, Items::Late);
    one_sample_pass_ = false;
    stats_.meshes_drawn += early.meshes_drawn, stats_.meshes_culled += early.meshes_culled;
    stats_.draw_calls += early.draw_calls, stats_.triangles += early.triangles;
    SDL_EndGPURenderPass(pass);
    return batch_cmd ? true : submit_draws(cmd);
}

bool View3D::blur_to(SDL_GPUTexture* src, int sw, int sh, SDL_GPUTexture* tmp, SDL_GPUTexture* dst, int dw, int dh,
                     int taps, float sigma, SDL_GPUCommandBuffer* batch_cmd) {
    if (!src || !tmp || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || !ensure_quad()) return false;
    SDL_GPUCommandBuffer* cmd = batch_cmd ? batch_cmd : SDL_AcquireGPUCommandBuffer(ctx_.device());
    if (!cmd) return false;
    const float n = float(std::clamp(taps, 1, 15));
    const SDL_GPUViewport vp{0, 0, float(dw), float(dh), 0, 1};
    const SDL_Rect sc{0, 0, dw, dh};
    SDL_GPUTexture* h_src = src;
    // When downsampling (e.g. 1080p/4K or 640x480 -> 320x224), run a bilinear box downsample into `dst` first
    // so every source pixel is covered without skipping rows/columns before the separable blur passes.
    if (sw != dw || sh != dh) {
        const int nx = std::clamp(int(std::ceil(float(sw) / float(dw) * 0.5f)), 1, 8);
        const int ny = std::clamp(int(std::ceil(float(sh) / float(dh) * 0.5f)), 1, 8);
        SDL_GPUColorTargetInfo ct{};
        ct.texture = dst;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* gp = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        SDL_SetGPUViewport(gp, &vp);
        SDL_SetGPUScissor(gp, &sc);
        Resample r;
        r.clamp[0] = 0.5f / float(sw), r.clamp[1] = 0.5f / float(sh);
        r.clamp[2] = (float(sw) - 0.5f) / float(sw), r.clamp[3] = (float(sh) - 0.5f) / float(sh);
        r.taps[0] = float(nx), r.taps[1] = float(ny);
        r.step[0] = 1.0f / float(dw * nx), r.step[1] = 1.0f / float(dh * ny);
        r.sigma[0] = r.sigma[1] = 0.0f; // box mean
        encode_resample(cmd, gp, src, r, 1.0f, 0.0f, true);
        SDL_EndGPURenderPass(gp);
        h_src = dst;
    }
    const float fw = float(dw), fh = float(dh);
    for (int pass_idx = 0; pass_idx < 2; ++pass_idx) {
        SDL_GPUTexture* from = pass_idx == 0 ? h_src : tmp;
        SDL_GPUTexture* to = pass_idx == 0 ? tmp : dst;
        SDL_GPUColorTargetInfo ct{};
        ct.texture = to;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* gp = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        SDL_SetGPUViewport(gp, &vp);
        SDL_SetGPUScissor(gp, &sc);
        Resample r;
        r.clamp[0] = 0.5f / fw, r.clamp[1] = 0.5f / fh;
        r.clamp[2] = (fw - 0.5f) / fw, r.clamp[3] = (fh - 0.5f) / fh;
        r.taps[0] = pass_idx == 0 ? n : 1.0f;
        r.taps[1] = pass_idx == 0 ? 1.0f : n;
        r.step[0] = pass_idx == 0 ? 1.0f / fw : 0.0f;
        r.step[1] = pass_idx == 0 ? 0.0f : 1.0f / fh;
        r.sigma[0] = pass_idx == 0 ? sigma : 0.0f;
        r.sigma[1] = pass_idx == 0 ? 0.0f : sigma;
        encode_resample(cmd, gp, from, r, 1.0f, 0.0f, true);
        SDL_EndGPURenderPass(gp);
    }
    return batch_cmd ? true : submit_draws(cmd);
}

void View3D::encode(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const Mat4& view, const Mat4& proj,
                    const Vec3& eye, const std::vector<DrawItem>& items, const DrawOptions& opt, Items which,
                    const std::vector<PrePlaced>* preplaced) {
    const Mat4 view_proj = proj * view;
    // Wireframe lines are pulled slightly towards the camera (to a larger depth) to avoid z-fighting.
    Mat4 line_proj = proj;
    for (int c = 0; c < 4; ++c) line_proj.at(2, c) += 1e-4f * proj.at(3, c);
    const Mat4 line_view_proj = line_proj * view;

    float planes[6][4];
    frustum_planes(view_proj, planes);

    Vec3 l = normalize(opt.light_dir);
    FragmentUniforms fu{};
    fu.light_dir[0] = l.x, fu.light_dir[1] = l.y, fu.light_dir[2] = l.z, fu.light_dir[3] = opt.ambient;
    fu.camera_pos[0] = eye.x, fu.camera_pos[1] = eye.y, fu.camera_pos[2] = eye.z;
    for (int i = 0; i < 4; ++i) fu.flat_color[i] = opt.wire_color[i];
    for (int i = 0; i < 3; ++i) fu.fog_color[i] = opt.fog_color[i];
    fu.fog_params[0] = opt.fog_start;
    fu.fog_params[1] = 1.0f / std::max(opt.fog_end - opt.fog_start, 1e-3f);
    fu.fog_params[2] = opt.fog_max;
    fu.fog_params[3] = opt.fog_gt3 ? 1.0f : 0.0f;
    for (int i = 0; i < 3; ++i) {
        fu.light_ambient[i] = opt.light_ambient[i], fu.light_diffuse[i] = opt.light_diffuse[i];
        fu.env_sky[i] = opt.env_sky[i], fu.env_horizon[i] = opt.env_horizon[i], fu.env_ground[i] = opt.env_ground[i];
    }
    for (int i = 0; i < 3; ++i) fu.light_specular[i] = opt.light_specular[i];
    for (int k = 0; k < 3 && k < opt.fill_count; ++k) {
        float* d = k == 0 ? fu.light2_dir : k == 1 ? fu.light3_dir : fu.light4_dir;
        float* df = k == 0 ? fu.light2_diffuse : k == 1 ? fu.light3_diffuse : fu.light4_diffuse;
        float* sp = k == 0 ? fu.light2_specular : k == 1 ? fu.light3_specular : fu.light4_specular;
        for (int i = 0; i < 3; ++i) d[i] = opt.fill_dir[k][i], df[i] = opt.fill_diffuse[k][i], sp[i] = opt.fill_specular[k][i];
        d[3] = 1;
    }
    fu.light_ambient[3] = opt.gt3_lighting ? 1.0f : 0.0f;
    fu.env_sky[3] = opt.reflection_fresnel;
    SDL_GPUTexture* env_tex = opt.env_cube ? opt.env_cube : placeholder_cube();
    fu.env_ground[3] = opt.env_sphere ? 3.0f : opt.env_cube ? (opt.env_gt3_lookup ? 2.0f : 1.0f) : 0.0f;
    SDL_GPUTextureSamplerBinding sphere_sb{opt.env_sphere ? opt.env_sphere : ctx_.white_texture(),
                                           ctx_.sampler(true, true)};
    fu.output[0] = opt.quantize_rgb5 ? 1.0f : 0.0f;
    for (float& t : fu.tint) t = 1.0f;
    // The view-dependent lookups' orientation (DrawOptions::reflection_view).
    const Mat4& rview = opt.reflection_view ? *opt.reflection_view : view;
    for (int i = 0; i < 4; ++i) fu.view_row0[i] = rview.at(0, i), fu.view_row1[i] = rview.at(1, i);

    // Visibility: one entry per mesh that passes LOD selection and culling.
    auto& vis = vis_;
    vis.clear();
    stats_ = {};
    auto no_clip_ok = [&](const DrawItem& it, const Vec3& center, float radius) {
        if (it.background || it.helper) return true;
        const float far = item_far(it, opt);
        if (guard_on_ && it.guard_band)
            return inside_guard_band(view_proj, center, radius, opt.guard_near / clip_scale(it), far);
        if (far <= 0) return true;
        if (clip_scale(it) != 1.0f) return false;
        const float w = view_proj.at(3, 0) * center.x + view_proj.at(3, 1) * center.y +
                        view_proj.at(3, 2) * center.z + view_proj.at(3, 3);
        return w + radius < far;
    };
    if (preplaced) {
        const DrawItem* far_item = nullptr;
        bool far_culled = false;
        for (const PrePlaced& pp : *preplaced) {
            const DrawItem& item = *pp.item;
            if (&item != far_item) {
                far_item = &item;
                far_culled = reaches_past_far(item, opt, view, eye);
            }
            if (far_culled) {
                ++stats_.meshes_culled;
                continue;
            }
            const Placed m{pp.world, pp.center, pp.radius, pp.dist, pp.scale};
            if (culled(item, m, opt, planes, view)) {
                ++stats_.meshes_culled;
                continue;
            }
            ++stats_.meshes_drawn;
            vis.push_back({&item, pp.mesh, pp.world, pp.dist, pp.scale, 0, 0, false,
                           no_clip_ok(item, pp.center, pp.radius), mat4_is_id(pp.world)});
        }
    } else
    for (const DrawItem& item : items) {
        const GpuModel* model = item.model;
        if (!model || !model->valid() || item.cinema_class == 2) continue;
        if ((which == Items::Early && item.late) || (which == Items::Late && !item.late)) continue;
        // The rims' mask shapes go into their mask alone, and the mask has nothing else.
        if (which == Items::SpinMask ? !item.spin_mask_shape || item.late || !ctx_.spin_copies() : item.spin_mask_shape)
            continue;
        // DrawItem::offscreen_depth: into the off-screen particles' depth alone, or never into it.
        if (item.offscreen_depth == (osp_pass_ == 1 ? 2 : 1)) continue;
        if (reaches_past_far(item, opt, view, eye)) {
            stats_.meshes_culled += int(model->meshes().size());
            continue;
        }
        const int lod = item_lod(item, opt);
        // DrawItem::depth_prepass: where nothing of the mesh lies beyond GT3's far plane (model.frag
        // drops those fragments; the pre-pass's no_color.frag would write their depth).
        auto prepass_ok = [&](const DrawItem& it, const Placed& m) {
            if (!it.depth_prepass || !it.model_order || it.alpha < 1.0f || it.fade < 1.0f || it.wheel_blur ||
                it.half_samples || it.spin_turn != 0 || it.background || it.helper || (guard_on_ && it.guard_band) ||
                which == Items::SpinMask)
                return false;
            const float far = item_far(it, opt);
            if (far <= 0) return true;
            if (clip_scale(it) != 1.0f) return false;
            const Vec3 c = m.center;
            const float w = view_proj.at(3, 0) * c.x + view_proj.at(3, 1) * c.y + view_proj.at(3, 2) * c.z + view_proj.at(3, 3);
            return w + m.radius < far;
        };
        for_each_mesh(item, [&](size_t mi) {
            const GpuModel::MeshInfo& mesh = model->meshes()[mi];
            if (lod >= 0 && mesh.lod != lod) return;
            const Placed m = place(item, mesh, eye);
            if (culled(item, m, opt, planes, view)) {
                ++stats_.meshes_culled;
                return;
            }
            // The off-screen particles' depth: only what may lie in front of them (DrawOptions::offscreen_far). Kept
            // whatever their distance: the backdrop, the depth resets and the models drawn at another depth scale.
            if (osp_pass_ == 1 && opt.offscreen_far >= 0 && !item.background && !item.depth_reset && clip_scale(item) == 1.0f &&
                m.dist - m.radius > opt.offscreen_far)
                return;
            ++stats_.meshes_drawn;
            if (item.spin_turn == 0 || !ctx_.spin_copies()) {
                vis.push_back({&item, &mesh, m.world, m.dist, m.scale});
                vis.back().prepass = prepass_ok(item, m);
                vis.back().no_clip = no_clip_ok(item, m.center, m.radius);
                vis.back().is_id = mat4_is_id(m.world);
                return;
            }
            // A spinning modelled rim: copies turned about the item's x axis, as many as its size on
            // screen asks (the mesh's bounding sphere, widened by its nearest depth). Views without
            // spin_resolve (VR eyes, offscreen buffers, the reflection cube) draw one a sample.
            const int samples = ctx_.gles() ? 1 : ctx_.msaa(); // (the OpenGL ES variant has no sample masks)
            const Vec3 c = m.center;
            const float r = m.radius;
            const float cw = view_proj.at(3, 0) * c.x + view_proj.at(3, 1) * c.y + view_proj.at(3, 2) * c.z +
                             view_proj.at(3, 3);
            const float sx = std::fabs(proj.at(0, 0)), sy = std::fabs(proj.at(1, 1));
            const bool in_front = cw - r > 1e-3f;
            const float radius_px = in_front ? r * sx / cw * spin_px_ : 0.0f;
            const float spread_px = radius_px * std::fabs(item.spin_turn);
            const float gap = item.spin_copy_gap > 0 ? item.spin_copy_gap : opt.spin_copy_gap;
            const int most = item.spin_copy_most > 0 ? std::max(item.spin_copy_most, samples) : 64;
            const int n = spin_px_ > 0 ? std::max(std::min(spin_copy_count(spread_px, radius_px, samples, gap), most),
                                                  item.spin_copy_least)
                                       : samples;
            const int cells = std::max(n / samples, 1);
            vis.push_back({&item, &mesh, m.world, m.dist, m.scale, n, cells});
            if (spin_px_ > 0 && in_front) { // (the SpinMask pass has no copies: only mask shapes)
                const Vec3 cc = view_proj.transform_point(c);
                const float rx = 1.1f * r * sx / (cw - r), ry = 1.1f * r * sy / (cw - r);
                SpinRect s{&item, cc.x / cw - rx, cc.y / cw - ry, cc.x / cw + rx, cc.y / cw + ry, spread_px,
                           spin_copy_period(cells)};
                if (!spin_rects_.empty() && spin_rects_.back().item == &item) {
                    SpinRect& u = spin_rects_.back(); // another mesh of the same rim
                    u.x0 = std::min(u.x0, s.x0), u.y0 = std::min(u.y0, s.y0);
                    u.x1 = std::max(u.x1, s.x1), u.y1 = std::max(u.y1, s.y1);
                    u.spread_px = std::max(u.spread_px, s.spread_px), u.period = std::max(u.period, s.period);
                } else {
                    spin_rects_.push_back(s);
                }
            }
        });
    }

    // A draw waits until the next one: while nothing changes in between (pipeline, buffers,
    // uniforms, textures) and the next primitive's indices continue its own in the same mesh,
    // the two are one draw. State is only set when it differs from what the pass has, and any
    // change sends the waiting draw first.
    struct PendingDraw {
        u32 first = 0, count = 0;
        s32 vertex_offset = 0;
        u32 instances = 1;
    } pending;
    auto flush = [&] {
        if (pending.count == 0) return;
        SDL_DrawGPUIndexedPrimitives(pass, pending.count, pending.instances, pending.first, pending.vertex_offset, 0);
        ++stats_.draw_calls;
        pending.count = 0;
    };
    SDL_GPUGraphicsPipeline* bound = nullptr;
    u64 bound_key_packed = 0;
    bool has_bound_key = false;
    u8 stencil_ref = 1; // (as set at the pass's start)
    bool covered = false; // a pass set the stencil's cover bit (PipelineKey::cover)
    auto bind = [&](const PipelineKey& in) {
        // The off-screen particles' passes take only their own one-sample pipelines (draw_prim_one): of the rest,
        // the depth reset after the backdrop in the depth pass, nothing else (the frame alpha's quads).
        PipelineKey key = in;
        if (osp_pass_ && !key.offscreen) {
            if (osp_pass_ != 1 || !key.depth_reset) return false;
            key.offscreen = 1;
        }
        // A one-sample pass in a multisampled view (one_sample_pass_): its own pipelines, the frame alpha's stencil
        // kept; no sample masks.
        if (one_sample_pass_ && !key.single && !key.offscreen) key.offscreen = 5, key.half_samples = false;
        if (hdr_active_) key.hdr = true;
        const u64 packed = key.pack();
        if (has_bound_key && packed == bound_key_packed) return true; // (bound, its stencil reference set)
        SDL_GPUGraphicsPipeline* p = get_pipeline(key);
        if (!p) return false; // (not drawn; what is bound stays, under its own key)
        if (p != bound) flush(), SDL_BindGPUGraphicsPipeline(pass, p);
        bound = p;
        bound_key_packed = packed;
        has_bound_key = true;
        const u8 ref = key.stencil == 4 ? 2 : key.stencil == 5 ? 0 : !key.cover ? 1 : key.stencil == 2 || key.stencil == 3 ? 3 : 2;
        if (ctx_.stencil() && (key.stencil || key.cover) && ref != stencil_ref)
            flush(), SDL_SetGPUStencilReference(pass, ref), stencil_ref = ref;
        covered = covered || key.cover;
        return true;
    };
    SDL_GPUTextureSamplerBinding bound_sbs[3]{};
    int sbs_bound_count = 0; // 0 = unbound, 1 = 1-sampler fast pipeline, 3 = 3-sampler pipeline
    auto bind_samplers = [&](const SDL_GPUTextureSamplerBinding (&sbs)[3]) {
        bool same = sbs_bound_count == 3;
        for (int i = 0; i < 3 && same; ++i)
            same = sbs[i].texture == bound_sbs[i].texture && sbs[i].sampler == bound_sbs[i].sampler;
        if (same) return;
        flush();
        SDL_BindGPUFragmentSamplers(pass, 0, sbs, 3);
        std::copy(std::begin(sbs), std::end(sbs), bound_sbs);
        sbs_bound_count = 3;
    };
    auto bind_sampler0 = [&](const SDL_GPUTextureSamplerBinding& sb) {
        if (sbs_bound_count == 1 && sb.texture == bound_sbs[0].texture && sb.sampler == bound_sbs[0].sampler) return;
        flush();
        SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
        bound_sbs[0] = sb;
        sbs_bound_count = 1;
    };
    VertexLighting pushed_vl{};
    bool vl_pushed = false;
    auto push_lighting = [&](const VertexLighting& vl) {
        if (vl_pushed && std::memcmp(&vl, &pushed_vl, sizeof(vl)) == 0) return;
        flush();
        SDL_PushGPUVertexUniformData(cmd, 1, &vl, sizeof(vl));
        pushed_vl = vl, vl_pushed = true;
    };
    FragmentUniforms pushed_fu{};
    FastFragmentUniforms pushed_ffu{};
    int fu_kind = 0; // 0 = none, 1 = fast48, 2 = fast64, 3 = full
    auto push_fragment = [&](const FragmentUniforms& u) {
        if (fu_kind == 3 && std::memcmp(&u, &pushed_fu, sizeof(u)) == 0) return;
        flush();
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        pushed_fu = u, fu_kind = 3;
    };
    auto push_fast_fragment = [&](const FastFragmentUniforms& u, bool with_uvr) {
        const int kind = with_uvr ? 2 : 1;
        const size_t sz = with_uvr ? 80 : 48;
        if (fu_kind == kind && std::memcmp(&u, &pushed_ffu, sz) == 0) return;
        flush();
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, u32(sz));
        std::memcpy(&pushed_ffu, &u, sz);
        fu_kind = kind;
    };
    const GpuModel* bound_model = nullptr;
    const Visible* pushed = nullptr;
    bool pushed_lines = false;
    VertexUniforms pushed_vu{};
    bool vu_pushed = false;
    bool vu_last_id = false;
    float vu_last_near = -1.0f, vu_last_far = -1.0f;
    Mat4 cached_world{};
    Mat4 cached_nm{};
    bool cached_world_valid = false;
    auto use_mesh = [&](const Visible& v, bool lines) {
        const GpuModel* model = v.item->model;
        if (model != bound_model) {
            flush();
            SDL_GPUBufferBinding vb{model->vertex_buffer(), 0};
            SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
            SDL_GPUBufferBinding ib{model->index_buffer(), 0};
            SDL_BindGPUIndexBuffer(pass, &ib, model->index_element_size());
            bound_model = model;
        }
        if (pushed == &v && pushed_lines == lines) return;
        const bool is_id = v.is_id;
        const float near_g = (guard_on_ && v.item->guard_band && !lines) ? opt.guard_near / clip_scale(*v.item) : 0.0f;
        const float far_c = !lines ? item_far(*v.item, opt) : 0.0f;
        if (is_id && !lines && v.copies == 0 && vu_pushed && vu_last_id && vu_last_near == near_g && vu_last_far == far_c) {
            pushed = &v;
            pushed_lines = false;
            return;
        }
        Mat4 mvp = is_id ? (lines ? line_view_proj : view_proj) : ((lines ? line_view_proj : view_proj) * v.world);
        Mat4 nm;
        if (is_id) {
            nm = Mat4::identity();
        } else if (cached_world_valid && std::memcmp(v.world.m.data(), cached_world.m.data(), sizeof(v.world.m)) == 0) {
            nm = cached_nm;
        } else {
            nm = normal_matrix_3x3(v.world);
            cached_world = v.world, cached_nm = nm, cached_world_valid = true;
        }
        VertexUniforms vu{};
        std::copy(mvp.m.begin(), mvp.m.end(), vu.mvp);
        std::copy(v.world.m.begin(), v.world.m.end(), vu.model);
        std::copy(nm.m.begin(), nm.m.end(), vu.normal_mat);
        for (int i = 0; i < 4; ++i) vu.view_z[i] = view.at(2, i);
        vu.fog[0] = opt.fog_start, vu.fog[1] = opt.fog_max, vu.fog[2] = opt.fog_gt3 ? 1.0f : 0.0f;
        if (v.copies > 0) { // the item's x axis through its origin, in the mesh's frame
            const Mat4 to_mesh = affine_inverse(v.mesh->transform);
            const Vec3 o = to_mesh.transform_point({0, 0, 0}), a = normalize(to_mesh.transform_point({1, 0, 0}) - o);
            vu.spin_axis[0] = a.x, vu.spin_axis[1] = a.y, vu.spin_axis[2] = a.z;
            vu.spin_axis[3] = v.item->spin_turn / float(v.copies);
            vu.spin_pivot[0] = o.x, vu.spin_pivot[1] = o.y, vu.spin_pivot[2] = o.z;
        }
        // GT3's near plane in the item's eye space (the backdrop's modelview scale: s x the depth).
        vu.fog[3] = near_g;
        vu.far_clip[0] = far_c; // (GT3's far plane)
        if (!vu_pushed || std::memcmp(&vu, &pushed_vu, sizeof(vu)) != 0) {
            flush();
            SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
            pushed_vu = vu, vu_pushed = true;
        }
        vu_last_id = is_id && !lines && v.copies == 0;
        vu_last_near = near_g;
        vu_last_far = far_c;
        pushed = &v;
        pushed_lines = lines;
    };
    // The lighting passes' G-buffer in this pass (gbuf_pass_, View3D::draw): what CinemaPass::encode_aux would draw of
    // a primitive, the same values. Not the cars' glass (blended here: CinemaPass::encode_scene_glass at the pass's end).
    const Visible* gbuf_v = nullptr;
    GbufFragUniforms gbuf_fu{};
    bool gbuf_fu_pushed = false;
    auto gbuf_car = [](const DrawItem& it) { return it.cinema_class == 1 || it.cinema_class == 3; };
    auto gbuf_own_car = [&](const DrawItem& it) {
        const Vec3 to{it.transform.at(0, 3) - eye.x, it.transform.at(1, 3) - eye.y, it.transform.at(2, 3) - eye.z};
        return gbuf_car(it) && dot(to, to) < 2.2f * 2.2f;
    };
    auto gbuf_draws = [&](const Visible& v, const scene::Primitive& p, int half, const PipelineKey& key) {
        const DrawItem& it = *v.item;
        if (it.background || it.helper || it.late || it.depth_reset || it.spin_mask_shape || it.alpha < 0.99f ||
            it.cinema_class == 2 || it.cinema_class == 4 || half > 1)
            return false;
        if (key.depth_only || key.depth_reset || key.prepass || key.alpha_fill || key.alpha_zero || key.env_refl ||
            key.gs_filter || key.half_samples || key.resample || key.post || key.lines || key.alpha == AlphaWrite::Only ||
            key.cover_alpha || (key.blend != BlendMode::Opaque && key.blend != BlendMode::Alpha))
            return false;
        const bool car = gbuf_car(it);
        const bool lamp = p.material.valid && !(p.flags & scene::kUnlit) &&
                          std::max({p.material.emission[0], p.material.emission[1], p.material.emission[2],
                                    p.material.lamp_emission[0], p.material.lamp_emission[1], p.material.lamp_emission[2]}) > 0.45f;
        const bool glass = car && !gbuf_own_car(it) && ((p.flags & scene::kGlass) || ((p.flags & scene::kAlphaBlend) && !lamp)) &&
                           !(p.flags & (scene::kAdditive | scene::kAlphaOnly | scene::kMultiplyDest | scene::kDepthOnly));
        if (glass) return false;
        if (p.flags & (scene::kAlphaBlend | scene::kAdditive | scene::kNoDepthWrite | scene::kAlphaOnly | scene::kMultiplyDest |
                       scene::kDepthOnly)) {
            // (encode_aux: alpha-tested cut-outs of the course's scenery alone, foliage)
            if (!(it.cinema_class == 0 && (p.flags & scene::kAlphaTest) && !(p.flags & scene::kNoDepthWrite))) return false;
        }
        return !(it.hide_glass && (p.flags & scene::kGlass));
    };
    auto push_gbuf = [&](const Visible& v, const scene::Primitive& p, bool neutral) {
        const DrawItem& it = *v.item;
        if (gbuf_v != &v) {
            GbufVertexUniforms gv{};
            const Mat4 mv = view * v.world;
            const Mat4 nm = normal_matrix_3x3(mv);
            const Mat4 prev_world = it.prev_transform ? *it.prev_transform * v.mesh->transform : v.world;
            const Mat4 prev = gbuf_.prev_vp * prev_world;
            std::copy(mv.m.begin(), mv.m.end(), gv.mv);
            std::copy(nm.m.begin(), nm.m.end(), gv.normal_mv);
            std::copy(prev.m.begin(), prev.m.end(), gv.prev_mvp);
            flush();
            SDL_PushGPUVertexUniformData(cmd, 2, &gv, sizeof(gv));
            gbuf_v = &v;
        }
        // encode_aux's material for the primitive.
        const bool car = gbuf_car(it);
        float mat_class = 0.0f, roughness = 0.88f, metal_or_wet = gbuf_.wet_road ? 1.0f : 0.0f, gloss = 0.0f;
        if (car) {
            if (p.flags & scene::kFullAlphaAll) {
                mat_class = 0.85f, roughness = 0.84f, metal_or_wet = 0.0f;
            } else if (p.flags & scene::kFrameAlpha) {
                mat_class = 1.0f, roughness = 0.22f, metal_or_wet = 0.85f, gloss = 1.0f;
            } else if (p.flags & (scene::kTintable | scene::kEnvironmentMap)) {
                mat_class = 1.0f, roughness = 0.22f, metal_or_wet = 0.80f;
            } else {
                mat_class = 0.85f, roughness = 0.84f, metal_or_wet = 0.0f;
            }
        }
        GbufFragUniforms fu{};
        fu.params[0] = neutral ? 3.0e38f : gbuf_own_car(it) ? 0.85f : 0.0f; // (3e38: nearer than that, the cleared values)
        fu.params[1] = roughness, fu.params[2] = mat_class, fu.params[3] = gbuf_.has_prev ? 1.0f : 0.0f;
        fu.view_up[0] = gbuf_.view_up.x, fu.view_up[1] = gbuf_.view_up.y, fu.view_up[2] = gbuf_.view_up.z, fu.view_up[3] = metal_or_wet;
        fu.inv_res[0] = gbuf_.inv_res[0], fu.inv_res[1] = gbuf_.inv_res[1];
        fu.inv_res[2] = gbuf_.jitter_uv[0], fu.inv_res[3] = gbuf_.jitter_uv[1];
        const bool prim_tex = p.texture >= 0 && size_t(p.texture) < it.model->textures().size() &&
                              it.model->textures()[size_t(p.texture)].texture != nullptr;
        if (car && p.material.valid && !(p.flags & scene::kUnlit)) {
            const float dmax = std::max({p.material.diffuse[0], p.material.diffuse[1], p.material.diffuse[2]});
            const float dnorm = !prim_tex || mat_class < 0.95f ? 1.0f : std::max(dmax, 0.65f);
            for (int i = 0; i < 3; ++i) fu.mat_diff[i] = std::clamp(p.material.diffuse[i] / dnorm, 0.0f, 1.0f);
        } else {
            fu.mat_diff[0] = fu.mat_diff[1] = fu.mat_diff[2] = 1.0f;
        }
        fu.mat_diff[3] = gloss;
        if (!gbuf_fu_pushed || std::memcmp(&fu, &gbuf_fu, sizeof(fu)) != 0) {
            flush();
            SDL_PushGPUFragmentUniformData(cmd, 1, &fu, sizeof(fu));
            gbuf_fu = fu, gbuf_fu_pushed = true;
        }
    };
    // half: kAlphaFailBlend primitives are drawn in two halves: 1 = fragments passing the
    // alpha test (with depth write, in the opaque phase), 2 = the failing ones (blended,
    // no depth write, in the blended phase). 0 = whole primitive. Car reflections over a
    // cut-out (hole_split) too: 3 = the cut-out's hole, in the opaque phase, 4 = the rest.
    // Per-vertex lighting off until a primitive needs it (slot 1 of the vertex uniforms).
    sync_pipeline_cache();
    const Vec3 opt_light_dir = normalize(opt.light_dir);
    // The lights' directions (and the fills' on flags), once per encode: items without lights of their own take them.
    float def_light_dir[4] = {opt_light_dir.x, opt_light_dir.y, opt_light_dir.z, 0.0f};
    float def_fill_dir[3][4]{};
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) def_fill_dir[k][i] = opt.fill_dir[k][i];
        def_fill_dir[k][3] = (k < opt.fill_count) ? 1.0f : 0.0f;
    }
    push_lighting(VertexLighting{});
    bool vl_on = false;
    const bool spin_mask = which == Items::SpinMask;
    // half 6: the second draw of a scene::kFrameAlpha pass whose alpha reaches the full 0x80 on some of
    // its fragments: those set the stencil's full bit, nothing else (draw_prim). In a picture over a transparent
    // clear, a glass's (blended as coverage): its cover bit. 7 and 8: a glass's coverage again at the end
    // (PipelineKey::cover_alpha), where nothing covers the picture.
    auto draw_prim_one = [&](const Visible& v, const scene::Primitive& p, int half, u8 pre_flags = 0) {
        if (v.item->hide_glass && (p.flags & scene::kGlass)) return;
        // The mask: what covers the picture (not the depth-only, alpha-only or added passes).
        if (spin_mask && (p.flags & (scene::kDepthOnly | scene::kAlphaOnly | scene::kAdditive | scene::kMultiplyDest)))
            return;
        bool background = v.item->background;
        PipelineKey key;
        key.blend = (p.flags & scene::kMultiplyDest) ? BlendMode::MultiplyDest
                    : (p.flags & scene::kAdditive)   ? BlendMode::Additive
                    : (p.flags & scene::kAlphaBlend) ? BlendMode::Alpha
                                                     : BlendMode::Opaque;
        key.cull = opt.cull                                                  ? *opt.cull
                   : (p.flags & scene::kDoubleSided) && !v.item->single_sided ? CullMode::None
                                                                               : CullMode::Back;
        if (opt.mirrored && key.cull != CullMode::None)
            key.cull = key.cull == CullMode::Back ? CullMode::Front : CullMode::Back;
        key.depth_write = !(p.flags & scene::kNoDepthWrite) && !background && half != 2;
        key.depth_bias = (p.flags & scene::kCoplanarOverlay) != 0;
        key.coverage = opt.clear[3] < 1.0f || opt.transmission;
        // A car on the frame alpha in a picture over a transparent clear (a showroom's): its passes on the frame alpha
        // as in a race, its glass's alpha blended as coverage, and the stencil's cover bit where it covers the picture
        // (afterwards the alpha 1 there: View3D's cover pass).
        const bool cover_fa = (p.flags & scene::kFrameAlpha) && ctx_.stencil() && opt.clear[3] < 1.0f &&
                              !opt.transmission && !spin_mask;
        if (cover_fa && !((p.flags & scene::kAlphaBlend) && !(p.flags & scene::kAdditive))) key.coverage = false;
        key.spin_copy = v.copies > 0;
        key.plain = !v.item->wheel_blur && !key.spin_copy && plain_pass(*v.item, p, opt);
        key.gs_filter = key.plain && v.item->texture && v.item->gs_bilinear;
        key.fx = v.item->wheel_blur != 0 || (v.item->gs_bilinear && !key.gs_filter);
        bool faded = v.item->alpha < 1.0f;
        if (faded && key.blend == BlendMode::Opaque) key.blend = BlendMode::Alpha;
        if (v.item->dest_alpha_blend && key.blend != BlendMode::Opaque)
            key.blend = v.item->dest_alpha_blend == 1 ? BlendMode::DestAlphaLerp : BlendMode::DestAlphaAdd;
        if (p.flags & scene::kDepthOnly) {
            key.blend = BlendMode::Opaque, key.depth_only = true;
        } else if (p.flags & scene::kAlphaOnly) {
            if (!v.item->frame_alpha && (!(p.flags & scene::kFrameAlpha) || key.coverage)) return;
            key.blend = BlendMode::Opaque, key.alpha = AlphaWrite::Only;
            frame_alpha_written_ = true;
        } else if ((v.item->frame_alpha || (p.flags & scene::kFrameAlpha)) && !key.coverage) {
            if ((p.flags & scene::kAdditive) && (p.flags & scene::kDestAlphaAdd)) {
                key.blend = BlendMode::DestAlphaAdd; // GS ALPHA 0x58: Cs * Ad + Cd
                // (a car's pass writes its own alpha: a reflection leaves 0x80; the road sheen keeps it)
                if ((p.flags & scene::kFrameAlpha) && !(p.flags & scene::kKeepAlpha) && !cover_fa) key.alpha = AlphaWrite::Write;
            } else if (!(p.flags & scene::kKeepAlpha)) key.alpha = AlphaWrite::Write;
            frame_alpha_written_ = frame_alpha_written_ || key.alpha != AlphaWrite::Keep;
        }
        // The failing fragments of a pass with GS TEST.AFAIL RGB_ONLY (half 2) leave the frame alpha.
        if (half == 2 && (p.flags & scene::kFrameAlpha)) key.alpha = AlphaWrite::Keep;
        // The frame alpha's full 0x80 in the stencil (PipelineKey::stencil): set by the passes that write
        // it, cleared by those writing less, and tested by the passes with GS TEST.DATE (DATM 0).
        // (In a picture over a transparent clear a reflection keeps the alpha, the glass's coverage, but tests and
        // sets the stencil as one that writes it.)
        if ((p.flags & scene::kFrameAlpha) && ctx_.stencil() && (key.alpha != AlphaWrite::Keep || (cover_fa && (p.flags & scene::kDestAlphaAdd) && !(p.flags & scene::kKeepAlpha))))
            key.stencil = (p.flags & scene::kDestAlphaTest) ? 3 : (p.flags & scene::kFullAlphaAll) ? 2 : 1;
        // In a picture over a transparent clear the frame alpha weighs the reflections as in a race, and the stencil's
        // cover bit keeps where the car covers the picture: set by the opaque colour passes (their frame alpha masked
        // off, too) and by a glass's fragments at full alpha. Not by an alpha-only pass: that alpha is the reflections'
        // weight, not what covers (a glass's coverage is laid again at the end, halves 7 and 8).
        const bool glass = cover_fa && key.blend == BlendMode::Alpha && key.coverage && !key.depth_only;
        if (half == 6) {
            if (key.stencil != 1 && !glass) return;
            key.stencil = key.stencil == 1 ? 2 : 0, key.depth_only = true, key.depth_write = false, key.blend = BlendMode::Opaque;
            key.alpha = AlphaWrite::Keep, key.plain = key.gs_filter = false;
        }
        key.cover = half == 6 ? glass : glass ? (p.flags & scene::kFullAlphaAll) != 0 : cover_fa && key.blend == BlendMode::Opaque && !key.depth_only && key.alpha != AlphaWrite::Only;
        if (half == 7 || half == 8) {
            if (!glass) return;
            key.depth_write = false, key.stencil = 5, key.cover = false, key.cover_alpha = u8(half - 6);
        }
        key.transmission = opt.transmission && !key.depth_only;
        // DrawItem::half_samples: every pass of the item (its depth-only ones too) in model.frag's HALF_SAMPLES
        // variant, which covers the plain and rare sampling paths; without sample masks the fade's dither instead.
        const bool half_samples = v.item->half_samples && !spin_mask && !key.spin_copy && !key.single && ctx_.half_samples();
        if (half_samples) key.half_samples = true, key.plain = key.gs_filter = key.fx = false;
        // The mask's shapes are no copies (one instance, spin_axis.w 0: model.vert turns them by
        // nothing), but take the copies' mask pipeline: no cells, so spin_copy_samples writes every
        // sample (gl_SampleMask -1) and the blend leaves black wherever a shape is.
        if (spin_mask) {
            const CullMode cull = key.cull;
            key = PipelineKey{};
            key.cull = cull, key.depth_write = false, key.spin_copy = key.spin_mask = true;
        }
        if (half == 5) { // the depth pre-pass (DrawItem::depth_prepass)
            const CullMode cull = key.cull;
            key = PipelineKey{};
            key.cull = cull, key.depth_write = true, key.depth_only = key.prepass = true;
        }
        // The off-screen particles' passes (encode_offscreen_particles): the scene's depth from every pass that writes it,
        // blended or not (the car glass writes its depth as the view's own pass does: what lies behind it stays hidden),
        // then the particles' colour and transmittance, tested against it. One sample, no frame alpha, stencil or coverage.
        // The late items' colour passes taken off screen: those alpha-blended or added; the view's own late pass
        // (osp_rest_) draws the rest.
        const bool own_pass = spin_mask || key.spin_copy || key.alpha == AlphaWrite::Only || half == 2 || half == 4 || half >= 6;
        const bool off_screen = !own_pass && (key.blend == BlendMode::Alpha || key.blend == BlendMode::Additive);
        if (osp_rest_ && off_screen) return;
        if (osp_pass_) {
            if (own_pass) return;
            if (osp_pass_ == 1 ? !key.depth_write : !off_screen || (osp_pass_ == 3 && key.blend == BlendMode::Additive))
                return;
            key.alpha = AlphaWrite::Keep, key.stencil = 0, key.cover = false, key.cover_alpha = 0;
            key.coverage = key.transmission = key.half_samples = false;
            if (osp_pass_ > 1) key.depth_write = false;
            if (osp_pass_ == 1) key.blend = BlendMode::Opaque; // (no colour written: one pipeline whatever the blend)
            key.offscreen = u8(osp_pass_);
        }
        // WetRoad stencil masking (1: alpha-zero clear + clear bit 0, 2: mask sets bit 0, 3: composite tests bit 0 == 1).
        if (v.item->wet_stencil && !osp_pass_ && !spin_mask && !opt.transmission && opt.clear[3] >= 1.0f) {
            if (v.item->wet_stencil == 1 && key.alpha == AlphaWrite::Only) key.alpha_zero = true, key.plain = false;
            if (ctx_.stencil())
                key.stencil = v.item->wet_stencil == 1 ? 1 : v.item->wet_stencil == 2 ? 2 : 6;
        }
        // HDR draws use the full model.frag so PLAIN stays free of the HDR lamp-glow path (and dead varyings).
        if (hdr_active_ && !key.gs_filter) key.plain = false;
        const size_t pi = size_t(&p - v.mesh->primitives.data());
        const bool guard = guard_on_ && v.item->guard_band;
        // Per-primitive clip check: if the mesh touched the guard band, upload_clipped already marked
        // every primitive with any visible vertex outside the guard band in `clipped_`.
        auto clip_it = clipped_.end();
        bool prim_no_clip = (pre_flags & 1u) ? ((pre_flags & 2u) != 0) : v.no_clip;
        if (!(pre_flags & 1u) && !prim_no_clip && !key.clipped) {
            if (guard && !v.item->late && v.item->model->geometry()) {
                if (!clipped_.empty()) clip_it = clipped_.find({v.item, v.mesh, pi});
                if (clip_it == clipped_.end()) prim_no_clip = true;
            } else if (!guard && pi < v.mesh->primitive_spheres.size()) {
                const float far = item_far(*v.item, opt);
                if (far <= 0) {
                    prim_no_clip = true;
                } else if (clip_scale(*v.item) == 1.0f) {
                    const GpuModel::MeshInfo::Sphere& ps = v.mesh->primitive_spheres[pi];
                    const Vec3 c = v.is_id ? ps.center : v.world.transform_point(ps.center);
                    const float w = view_proj.at(3, 0) * c.x + view_proj.at(3, 1) * c.y +
                                    view_proj.at(3, 2) * c.z + view_proj.at(3, 3);
                    if (w + ps.radius * v.scale < far) prim_no_clip = true;
                }
            }
        }
        const GpuModel* model = v.item->model;
        const bool textured_p =
            v.item->texture || (p.texture >= 0 && model->textures()[size_t(p.texture)].texture != nullptr);
        const bool blended_p = key.blend != BlendMode::Opaque;
        const bool vertex_env_p = v.item->sphere_map && (p.flags & scene::kEnvironmentMap) && textured_p && p.env_kind != 0;
        // Opaque-texture alpha-test elision: when min_tex_alpha * min_vert_alpha is guaranteed above
        // alpha_ref, the alpha test can never fail (restores Early-Z/LRZ and skips dead half==2 draws).
        bool alpha_test_active = (pre_flags & 1u) ? ((pre_flags & 4u) != 0) : ((p.flags & scene::kAlphaTest) != 0);
        if (!(pre_flags & 1u) && alpha_test_active && v.item->alpha >= 1.0f && !v.item->wheel_blur && !v.item->texture && !vertex_env_p &&
            half != 6) {
            const float aref = p.alpha_ref >= 0 ? p.alpha_ref : blended_p ? opt.blend_alpha_ref : opt.alpha_ref;
            u8 tex_min = 255;
            if (p.texture >= 0) {
                const GpuModel::TextureInfo& ti = model->textures()[size_t(p.texture)];
                if (ti.texture)
                    tex_min = (!ti.dynamic && pi < v.mesh->primitive_tex_min_alpha.size())
                                  ? v.mesh->primitive_tex_min_alpha[pi]
                                  : ti.min_alpha;
            }
            const u8 vert_min = pi < v.mesh->primitive_min_alpha.size() ? v.mesh->primitive_min_alpha[pi] : u8(0);
            const float min_a = (float(tex_min) * float(vert_min)) * (1.0f / 65025.0f);
            if (min_a > aref + 0.004f) {
                if (half == 2) return; // kAlphaFailBlend failing pass can never draw a pixel
                alpha_test_active = false;
            }
        }
        // Off-screen particle depth pass (osp_pass_ == 1): non-discard draws use depth_only + no_discard
        // (vs_depth_ + fs_no_color_, zero samplers, zero fragment UBOs).
        if (osp_pass_ == 1 && !key.clipped && !key.spin_copy && !key.half_samples &&
            prim_no_clip && v.item->fade >= 1.0f && !alpha_test_active && half == 0) {
            key.depth_only = true;
            key.no_discard = true;
            key.plain = key.fast_plain = key.fast_uvr = key.fx = key.gs_filter = false;
        }
        if (key.depth_only && !key.prepass && !key.clipped && !key.spin_copy && !key.half_samples &&
            prim_no_clip && v.item->fade >= 1.0f && !alpha_test_active && half == 0)
            key.no_discard = true;
        if (key.plain && !key.clipped && !key.fx && !key.gs_filter && !key.spin_copy && !key.half_samples &&
            !key.depth_only && !key.depth_reset && !hdr_active_ && key.alpha != AlphaWrite::Only && !key.alpha_fill &&
            !key.alpha_zero && prim_no_clip && v.item->fade >= 1.0f && !alpha_test_active && half <= 1)
            key.no_discard = true;
        if (!key.depth_only && !key.depth_reset && !key.spin_copy && !key.half_samples && !key.fx && !key.gs_filter &&
            !hdr_active_ && !key.alpha_fill && !key.alpha_zero) {
            if (key.plain) {
                const bool has_uv_region = textured_p && !v.item->texture && !v.item->wheel_blur &&
                                           (p.uv_region[2] > p.uv_region[0] || p.uv_region[3] > p.uv_region[1]);
                const bool is_sheen = p.material.valid && p.material.specular_local && !(p.flags & scene::kUnlit);
                const bool full_cut = (p.flags & (scene::kFrameAlpha | scene::kAlphaTest | scene::kFullAlphaAll)) ==
                                          (scene::kFrameAlpha | scene::kAlphaTest | scene::kFullAlphaAll) &&
                                      key.alpha == AlphaWrite::Write && !blended_p;
                const bool force_a1 = ((opt.clear[3] < 1.0f && !cover_fa) || full_cut) && !blended_p;
                const bool tint_id = v.item->alpha == 1.0f && v.item->tint == 1.0f;
                if (!is_sheen && !force_a1 && tint_id && !opt.quantize_rgb5 && v.item->fade >= 1.0f && half <= 2) {
                    key.fast_plain = true;
                    key.fast_uvr = has_uv_region;
                }
            } else {
                const bool env_add = (p.flags & scene::kAdditive) && (p.flags & scene::kEnvironmentMap);
                const bool reflection = env_add && ((p.flags & scene::kUnlit) || !textured_p);
                if (reflection && v.item->fade >= 1.0f && !opt.quantize_rgb5 && (!opt.fog || opt.fog_gt3) &&
                    half != 6 && !key.clipped)
                    key.env_refl = true;
            }
        }
        // Alpha-to-coverage for the item's cut-outs (DrawItem::alpha_coverage): with MSAA, opaque, a whole pass or a split
        // one's passing half (1: GS AFAIL RGB_ONLY's failing half 2 stays a blend), not an accumulation's render (its
        // renders smooth the edges themselves). A frame alpha written takes the covered alpha. On the fast path, or the
        // plain one's slow draws (a node fading in or out of a visibility list, its dither then no coverage, a tint):
        // the same look either way, no step as a fade ends.
        const bool slow_plain = key.plain && !key.fast_plain && !key.clipped && !key.fx && !key.gs_filter && !key.spin_copy &&
                                !key.half_samples && !key.depth_only && !key.depth_reset && !hdr_active_ && !opt.quantize_rgb5 &&
                                !v.item->wheel_blur && !(opt.clear[3] < 1.0f && !cover_fa) &&
                                (p.flags & (scene::kFrameAlpha | scene::kAlphaTest | scene::kFullAlphaAll)) !=
                                    (scene::kFrameAlpha | scene::kAlphaTest | scene::kFullAlphaAll);
        key.alpha_coverage = v.item->alpha_coverage && (key.fast_plain || slow_plain) && alpha_test_active && !blended_p && half <= 1 &&
                             key.alpha != AlphaWrite::Only && !key.accum &&
                             ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1;
        // Not in the G-buffer, an opaque draw before any of it (the sky, the backdrop) writes what the targets were cleared
        // to rather than leave them as they are: the same G-buffer, and an Adreno keeps its depth rejection (LRZ) on, which
        // it turns off for a draw that writes some targets and not others. The later opaque draws outside the G-buffer
        // (alpha-only and depth-only passes) already leave the picture's own target partly unwritten.
        bool neutral = false;
        if (gbuf_pass_) {
            if (gbuf_draws(v, p, half, key)) key.gbuf = 2, gbuf_written_ = true;
            else if (!gbuf_written_ && (v.item->background || v.item->depth_reset) && key.blend == BlendMode::Opaque &&
                     !key.depth_only && !key.depth_reset && !key.prepass && !key.env_refl && !key.gs_filter && !key.half_samples &&
                     !key.lines && key.alpha != AlphaWrite::Only)
                key.gbuf = 2, neutral = true;
        }
        if (!bind(key)) return;
        use_mesh(v, false);
        if (key.gbuf == 2) push_gbuf(v, p, neutral);
        // Zero-sampler, zero-UBO fast path (no_color_frag / alpha_zero_frag): skips all uniform/sampler work.
        if (key.alpha_zero || key.prepass || (key.depth_only && key.no_discard)) {
            const u32 first = v.mesh->index_offset + p.first_index;
            const s32 voff = model->index_baked() ? 0 : v.mesh->vertex_offset;
            const u32 instances = u32(std::max(v.copies, 1));
            if (pending.count > 0 && pending.first + pending.count == first &&
                pending.vertex_offset == voff && pending.instances == instances)
                pending.count += p.index_count;
            else {
                flush();
                pending = {first, p.index_count, voff, instances};
            }
            stats_.triangles += p.index_count / 3 * instances;
            return;
        }
        SDL_GPUTextureSamplerBinding sb{ctx_.white_texture(), ctx_.sampler(false, false)};
        bool textured = false;
        bool base_only = false; // (sampled without mips: GpuModel::TextureInfo::no_mips)
        u32 tex_w = 1, tex_h = 1;
        if (v.item->texture) {
            sb = {v.item->texture, ctx_.sampler(true, true)};
            textured = true;
        } else if (p.texture >= 0) {
            const GpuModel::TextureInfo& t = model->textures()[size_t(p.texture)];
            if (t.texture) {
                sb = {t.texture, ctx_.sampler(t.clamp_u || (p.flags & scene::kClampU), t.clamp_v || (p.flags & scene::kClampV),
                                              t.no_mips)};
                tex_w = std::max(t.width, 1u), tex_h = std::max(t.height, 1u);
            }
            textured = t.texture != nullptr;
            base_only = t.no_mips;
        }
        // Hot fast_plain / fast_uvr path: 1 sampler + 48/64-byte UBO, skipping the 528-byte FragmentUniforms fill.
        if (key.fast_plain) {
            bind_sampler0(sb);
            const bool unlit_p = (p.flags & scene::kUnlit) != 0;
            const bool vertex_lit = p.material.valid && !unlit_p && !vertex_env_p;
            const bool color_2x = (p.flags & scene::kVertexColor2x) != 0;
            if (vertex_lit || vertex_env_p || color_2x || vl_on) {
                VertexLighting vl{};
                vl.vertex_color[0] = color_2x ? 1.0f : 0.0f;
                if (vertex_env_p) {
                    const float s = v.item->modelview_scale;
                    for (int i = 0; i < 3; ++i) vl.eye_dir[i] = s * s * fu.camera_pos[i];
                    vl.eye_dir[3] = p.env_kind == 3 ? 4.0f : 3.0f;
                    for (int i = 0; i < 3; ++i) vl.env_c0[i] = p.env_c0[i], vl.env_c1[i] = p.env_c1[i];
                    vl.env_c0[3] = p.env_alpha[0], vl.env_c1[3] = p.env_alpha[1];
                    if (p.env_kind == 2) {
                        for (int r = 0; r < 3; ++r)
                            for (int i = 0; i < 3; ++i) vl.env_rows[r][i] = s * rview.at(r, i);
                    } else {
                        Vec3 d = p.env_point ? Vec3{p.env_point_pos[0] - fu.camera_pos[0], p.env_point_pos[1] - fu.camera_pos[1],
                                                    p.env_point_pos[2] - fu.camera_pos[2]}
                                             : Vec3{-rview.at(2, 0), -rview.at(2, 1), -rview.at(2, 2)};
                        const float g = d.x + d.y + d.z > 0 ? 0.0f : 4.0f;
                        const float phi = 0.78539816f * (g + 1.0f), c = std::cos(phi), sn = std::sin(phi);
                        const float rows[3][3] = {{c, 0, -sn}, {0, 1, 0}, {sn, 0, c}};
                        for (int r = 0; r < 3; ++r)
                            for (int i = 0; i < 3; ++i) vl.env_rows[r][i] = rows[r][i];
                        vl.env_pano[0] = 0.875f - (g + 1.0f) / 8.0f;
                        vl.env_pano[1] = opt.panorama[0] / 6.0f;
                        vl.env_pano[2] = 0.5f + opt.panorama[1];
                    }
                } else if (vertex_lit) {
                    const scene::Material& mt = p.material;
                    for (int i = 0; i < 3; ++i) vl.eye_dir[i] = rview.at(2, i);
                    vl.eye_dir[3] = 1.0f;
                    if (const ItemLights* il = v.item->lights) {
                        for (int k = 0; k < 4; ++k) {
                            const bool on = k < il->count;
                            for (int i = 0; i < 3; ++i) {
                                vl.light_dir[k][i] = on ? il->dir[k][i] : 0.0f;
                                vl.light_diffuse[k][i] = on ? il->diffuse[k][i] * v.item->light_scale[1] : 0.0f;
                                vl.light_specular[k][i] = on ? il->specular[k][i] * v.item->light_scale[2] : 0.0f;
                            }
                            if (k == 0 && !on) vl.light_dir[0][1] = 1.0f;
                            vl.light_dir[k][3] = k == 0 ? 1.0f : (on ? 1.0f : 0.0f);
                        }
                        for (int i = 0; i < 3; ++i) vl.light_ambient[i] = il->ambient[i] * v.item->light_scale[0];
                    } else {
                        const float ls0 = v.item->light_scale[0], ls1 = v.item->light_scale[1], ls2 = v.item->light_scale[2];
                        for (int i = 0; i < 3; ++i) {
                            vl.light_ambient[i] = opt.light_ambient[i] * ls0;
                            vl.light_dir[0][i] = def_light_dir[i];
                            vl.light_diffuse[0][i] = opt.light_diffuse[i] * ls1;
                            vl.light_specular[0][i] = opt.light_specular[i] * ls2;
                        }
                        vl.light_dir[0][3] = 1.0f;
                        for (int k = 0; k < 3; ++k) {
                            for (int i = 0; i < 3; ++i) {
                                vl.light_dir[k + 1][i] = def_fill_dir[k][i];
                                vl.light_diffuse[k + 1][i] = opt.fill_diffuse[k][i] * ls1;
                                vl.light_specular[k + 1][i] = opt.fill_specular[k][i] * ls2;
                            }
                            vl.light_dir[k + 1][3] = def_fill_dir[k][3];
                        }
                    }
                    for (int i = 0; i < 3; ++i) {
                        vl.mat_ambient[i] = mt.ambient[i], vl.mat_diffuse[i] = mt.diffuse[i];
                        vl.mat_specular[i] = mt.specular[i], vl.mat_emission[i] = mt.emission[i] + mt.lamp_emission[i] * v.item->lamp;
                    }
                    vl.mat_ambient[3] = 1.0f;
                    vl.mat_diffuse[3] = mt.scale;
                    vl.mat_emission[3] = textured ? 1.0f : 128.0f / 255.0f;
                    const bool spec = mt.specular[0] > 0 || mt.specular[1] > 0 || mt.specular[2] > 0;
                    vl.mat_specular[3] = !spec ? 0.0f : mt.shininess < 6 ? 4.0f : mt.shininess < 12 ? 8.0f : 16.0f;
                }
                push_lighting(vl);
                vl_on = vertex_lit || vertex_env_p || color_2x;
            }
            FastFragmentUniforms ffu{};
            ffu.params[0] = !alpha_test_active ? -1.0f
                            : p.alpha_ref >= 0 ? p.alpha_ref
                            : blended_p        ? opt.blend_alpha_ref
                                               : opt.alpha_ref;
            if (half == 2 && ffu.params[0] >= 0) ffu.params[0] += 2.0f;
            if (key.alpha_coverage && ffu.params[0] >= 0) // (model.frag: no discard, the coverage by the alpha and the view's samples)
                ffu.params[0] += 4.0f, ffu.params[3] = float(1 << int(ctx_.sample_count()));
            ffu.params[1] = (unlit_p || vertex_env_p) ? 1.0f : 0.0f;
            ffu.params[2] = guard ? 1.0f : 0.0f;
            const bool fog_on = opt.fog && !background && !v.item->helper && !v.item->no_fog;
            ffu.fog_color[3] = fog_on ? 1.0f : 0.0f;
            if (fog_on)
                for (int i = 0; i < 3; ++i) ffu.fog_color[i] = (p.fog_own ? p.fog_rgb[i] : opt.fog_color[i]) * 255.0f;
            const bool multiplied = !v.item->late && !spin_mask;
            const int fix = opt.picture_scale != 1.0f && multiplied ? picture_fix(opt.picture_scale) : 128;
            const int pre = multiplied ? std::clamp(v.item->pre_fix, 0, 255) : 128;
            const bool adds = key.blend == BlendMode::Additive || key.blend == BlendMode::DestAlphaAdd;
            float pic_x = 0.0f, pic_y = 0.0f;
            picture_coefficients(pre, fix, adds, pic_x, pic_y);
            ffu.picture[0] = (1.0f + pic_x) * (1.0f / 255.0f);
            ffu.picture[1] = pic_y;
            if (key.fast_uvr) {
                ffu.picture[2] = base_only ? 0.0f : float(ctx_.sampler_anisotropy());
                for (int i = 0; i < 4; ++i) ffu.uv_region[i] = p.uv_region[i];
                const float fw = float(tex_w), fh = float(tex_h);
                ffu.tex_size[0] = fw, ffu.tex_size[1] = fh;
                ffu.tex_size[2] = 1.0f / fw, ffu.tex_size[3] = 1.0f / fh;
            }
            push_fast_fragment(ffu, key.fast_uvr);
            const u32 first = v.mesh->index_offset + p.first_index;
            const s32 voff = model->index_baked() ? 0 : v.mesh->vertex_offset;
            const u32 instances = u32(std::max(v.copies, 1));
            if (pending.count > 0 && pending.first + pending.count == first &&
                pending.vertex_offset == voff && pending.instances == instances)
                pending.count += p.index_count;
            else {
                flush();
                pending = {first, p.index_count, voff, instances};
            }
            stats_.triangles += p.index_count / 3 * instances;
            if (!guard || clipped_.empty()) return;
            const auto it = clip_it != clipped_.end() ? clip_it : clipped_.find({v.item, v.mesh, pi});
            if (it == clipped_.end() || it->second.count == 0) return;
            PipelineKey clip_key = key;
            clip_key.clipped = true;
            clip_key.no_discard = false;
            clip_key.env_refl = false;
            if (!bind(clip_key)) return;
            flush();
            SDL_GPUBufferBinding vb{clip_.vb, 0};
            SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
            SDL_GPUBufferBinding ib{clip_.ib, 0};
            SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
            bound_model = nullptr;
            SDL_DrawGPUIndexedPrimitives(pass, it->second.count, 1, it->second.first, 0, 0);
            ++stats_.draw_calls;
            return;
        }
        SDL_GPUTextureSamplerBinding sbs[3] = {sb, {env_tex, ctx_.sampler(true, true)}, sphere_sb};
        bind_samplers(sbs);
        bool blended_prim = key.blend != BlendMode::Opaque;
        // Transparent pictures (composited over the 2D frame): opaque primitives cover fully,
        // whatever their texel alpha (which is reflectivity there).
        // A cut-out on the frame alpha that writes 0x80 on every fragment (scene::kFullAlphaAll): 1, not its filtered
        // edges' lower alpha (a reflection after it would be weaker along them, a dark line round the cut).
        const bool full_cut = (p.flags & (scene::kFrameAlpha | scene::kAlphaTest | scene::kFullAlphaAll)) ==
                                  (scene::kFrameAlpha | scene::kAlphaTest | scene::kFullAlphaAll) &&
                              key.alpha == AlphaWrite::Write && !blended_prim;
        fu.grade2[3] = (((opt.clear[3] < 1.0f && !cover_fa) || full_cut) && !blended_prim) ? 1.0f : 0.0f;
        fu.params[0] = !alpha_test_active ? -1.0f
                       : p.alpha_ref >= 0 ? p.alpha_ref
                       : blended_prim     ? opt.blend_alpha_ref
                                          : opt.alpha_ref;
        if (textured && v.item->wheel_blur && v.item->wheel_blur_alpha_ref >= 0 && (p.flags & scene::kAlphaTest) &&
            p.alpha_ref < 0)
            fu.params[0] = v.item->wheel_blur_alpha_ref;
        if (half == 2 && fu.params[0] >= 0) fu.params[0] += 2.0f; // keep only the failing fragments
        if (half == 6) fu.params[0] = std::max(fu.params[0], 254.5f / 255.0f); // only the fragments at full alpha
        if (key.alpha_coverage && fu.params[0] >= 0 && fu.params[0] < 2) // (model.frag: no discard, ref + 4 / + 8 by the samples)
            fu.params[0] += ctx_.sample_count() >= SDL_GPU_SAMPLECOUNT_4 ? 8.0f : 4.0f;
        fu.params[1] = (p.flags & scene::kUnlit) ? 1.0f : 0.0f;
        // kAdditive | kEnvironmentMap: car reflection pass when kUnlit is set or nothing is
        // bound (the PS2 binds the env map at run time; a bound texture only supplies the
        // per-pixel reflectivity in its alpha).
        bool env_add = (p.flags & scene::kAdditive) && (p.flags & scene::kEnvironmentMap);
        bool reflection = env_add && ((p.flags & scene::kUnlit) || !textured);
        // The course road sheen: GT3's specular-only VU program (scene::Material::specular_local).
        bool sheen = p.material.valid && p.material.specular_local && !(p.flags & scene::kUnlit);
        fu.params[2] = reflection ? opt.reflection_strength
                       : (p.flags & scene::kEnvironmentMap) ? opt.env_strength
                                                            : 0.0f;
        fu.params[3] = reflection ? 3.0f : sheen ? 2.0f : 0.0f;
        // Prize scenes (.prm, DrawItem::sphere_map): a textured kEnvironmentMap primitive
        // carries its own sphere map, sampled from the view-space normal.
        // Course environment passes (kinds 2 and 3): UVs and colour weight per vertex
        // (model.vert), then texture x vertex colour like any unlit packet.
        const bool vertex_env = v.item->sphere_map && (p.flags & scene::kEnvironmentMap) && textured && p.env_kind != 0;
        if (vertex_env) {
            fu.params[1] = 1.0f, fu.params[2] = 0.0f, fu.params[3] = 0.0f;
        } else if (v.item->sphere_map && (p.flags & scene::kEnvironmentMap) && textured) {
            fu.params[3] = 4.0f;
            // Additive layers (GS ALPHA 0x58: Cs * Ad + Cd) are weighted by the frame
            // buffer alpha the base pass wrote (1.0 on these models), not by the texel alpha.
            fu.params[2] = (p.flags & scene::kAdditive) ? 1.0f : 0.0f;
        }
        if (const ItemLights* il = v.item->lights) {
            float* dirs[4] = {fu.light_dir, fu.light2_dir, fu.light3_dir, fu.light4_dir};
            float* difs[4] = {fu.light_diffuse, fu.light2_diffuse, fu.light3_diffuse, fu.light4_diffuse};
            float* spes[4] = {fu.light_specular, fu.light2_specular, fu.light3_specular, fu.light4_specular};
            for (int k = 0; k < 4; ++k) {
                bool on = k < il->count;
                for (int i = 0; i < 3; ++i) {
                    dirs[k][i] = on ? il->dir[k][i] : (k == 0 ? 0.0f : 0.0f);
                    difs[k][i] = on ? il->diffuse[k][i] * v.item->light_scale[1] : 0.0f;
                    spes[k][i] = on ? il->specular[k][i] * v.item->light_scale[2] : 0.0f;
                }
                if (k == 0 && !on) dirs[0][1] = 1; // keep a valid direction
                if (k > 0) dirs[k][3] = on ? 1.0f : 0.0f;
            }
            for (int i = 0; i < 3; ++i) fu.light_ambient[i] = il->ambient[i] * v.item->light_scale[0];
        } else if (v.item->light_scale[0] == 1.0f && v.item->light_scale[1] == 1.0f && v.item->light_scale[2] == 1.0f) {
            std::memcpy(fu.light_ambient, opt.light_ambient, 12);
            std::memcpy(fu.light_diffuse, opt.light_diffuse, 12);
            std::memcpy(fu.light_specular, opt.light_specular, 12);
            std::memcpy(fu.light_dir, def_light_dir, 12);
            std::memcpy(fu.light2_dir, def_fill_dir[0], 16);
            std::memcpy(fu.light3_dir, def_fill_dir[1], 16);
            std::memcpy(fu.light4_dir, def_fill_dir[2], 16);
            std::memcpy(fu.light2_diffuse, opt.fill_diffuse[0], 12);
            std::memcpy(fu.light3_diffuse, opt.fill_diffuse[1], 12);
            std::memcpy(fu.light4_diffuse, opt.fill_diffuse[2], 12);
            std::memcpy(fu.light2_specular, opt.fill_specular[0], 12);
            std::memcpy(fu.light3_specular, opt.fill_specular[1], 12);
            std::memcpy(fu.light4_specular, opt.fill_specular[2], 12);
        } else {
            for (int i = 0; i < 3; ++i) {
                fu.light_ambient[i] = opt.light_ambient[i] * v.item->light_scale[0];
                fu.light_diffuse[i] = opt.light_diffuse[i] * v.item->light_scale[1];
                fu.light_specular[i] = opt.light_specular[i] * v.item->light_scale[2];
            }
            std::memcpy(fu.light_dir, def_light_dir, 12);
            float* dirs[3] = {fu.light2_dir, fu.light3_dir, fu.light4_dir};
            float* difs[3] = {fu.light2_diffuse, fu.light3_diffuse, fu.light4_diffuse};
            float* spes[3] = {fu.light2_specular, fu.light3_specular, fu.light4_specular};
            for (int k = 0; k < 3; ++k) {
                std::memcpy(dirs[k], def_fill_dir[k], 16);
                for (int i = 0; i < 3; ++i) { // GT3 road shade scales every car light
                    difs[k][i] = opt.fill_diffuse[k][i] * v.item->light_scale[1];
                    spes[k][i] = opt.fill_specular[k][i] * v.item->light_scale[2];
                }
            }
        }
        if (reflection && !vertex_env) fu.params[2] *= v.item->reflection_scale;
        fu.env_c0[3] = p.env_rows ? 1.0f : 0.0f;
        for (int i = 0; i < 3; ++i) fu.env_c0[i] = p.env_c0[i], fu.env_c1[i] = p.env_c1[i];
        // Car reflections over an alpha-tested pass: its failing texels keep the alpha under it.
        fu.env_c1[3] = 0;
        if (reflection) {
            fu.params[0] = p.under_ref, fu.env_c1[3] = p.under_alpha;
            if (half == 3) fu.params[0] += 2.0f; // the failing texels only
            if (half == 4) fu.env_c1[3] = 0;     // the passing ones only (the failing ones add nothing)
        }
        const scene::Material& mt = p.material;
        fu.mat_ambient[3] = mt.valid ? 1.0f : 0.0f;
        if (mt.valid) {
            for (int i = 0; i < 3; ++i) {
                fu.mat_ambient[i] = mt.ambient[i], fu.mat_diffuse[i] = mt.diffuse[i];
                fu.mat_specular[i] = mt.specular[i], fu.mat_emission[i] = mt.emission[i] + mt.lamp_emission[i] * v.item->lamp;
            }
            fu.mat_diffuse[3] = mt.scale;
            // The GS uses the lit colour as is without a texture (255 = 1.0) and as a MODULATE
            // factor with one (0x80 = 1.0): untextured packets show it at 128/255.
            fu.mat_emission[3] = textured ? 1.0f : 128.0f / 255.0f;
            // GT3's VU kernels quantise the exponent: shininess < 6 -> 4, < 12 -> 8, else 16. The
            // sheen's program is picked from the shininess alone (some course materials have
            // Ms = 0 and a shininess of ~0: p 4, adding nothing).
            bool spec = mt.specular[0] > 0 || mt.specular[1] > 0 || mt.specular[2] > 0;
            fu.mat_specular[3] = !spec && !sheen ? 0.0f : mt.shininess < 6 ? 4.0f : mt.shininess < 12 ? 8.0f : 16.0f;
        }
        fu.fog_color[3] = opt.fog && !background && !v.item->helper && !v.item->no_fog ? 1.0f : 0.0f;
        for (int i = 0; i < 3; ++i) fu.fog_color[i] = p.fog_own ? p.fog_rgb[i] : opt.fog_color[i];
        // GT3's wheel spin blurs: the item's textured primitives only.
        fu.wheel_blur[0] = textured ? float(v.item->wheel_blur) : 0.0f;
        fu.wheel_blur[1] = v.item->wheel_blur_lod;
        for (int i = 0; i < 4; ++i) fu.wheel_steps[i] = v.item->wheel_steps[size_t(i)];
        fu.wheel_blur[3] = key.spin_copy && !spin_mask ? float(v.cells) : 0.0f; // (the mask: every copy everywhere)
        fu.wheel_blur[2] = v.item->fade < 1.0f && !half_samples ? std::max(v.item->fade, 1e-3f) * (v.item->fade_leaving ? -1.0f : 1.0f) : 0.0f; // (DrawItem::fade)
        if (half_samples) { // the even samples (0x5 at 4x) or the odd ones (0xA)
            const u32 all = (1u << ctx_.msaa()) - 1u, even = all & 0x55555555u;
            fu.wheel_blur[3] = float(v.item->half_samples == 1 ? even : all & ~even);
        }
        fu.tint[3] = std::max(v.item->alpha, 0.0f); // > 1 (blended items): the blend clamps
        fu.tint[0] = fu.tint[1] = fu.tint[2] = v.item->tint;
        fu.output[1] = guard ? 1.0f : 0.0f; // model.vert sends the colour times w
        fu.output[2] = v.item->texture && v.item->gs_bilinear ? 1.0f : 0.0f;
        fu.output[3] = (p.flags & scene::kDestAlphaTest) && key.stencil != 3 ? 1.0f : 0.0f;
        // The picture's scale, on the items before the late ones (picture_multiply_level).
        const bool multiplied = !v.item->late && !spin_mask;
        const int fix = opt.picture_scale != 1.0f && multiplied ? picture_fix(opt.picture_scale) : 128;
        const int pre = multiplied ? std::clamp(v.item->pre_fix, 0, 255) : 128;
        const bool adds = key.blend == BlendMode::Additive || key.blend == BlendMode::DestAlphaAdd;
        picture_coefficients(pre, fix, adds, fu.picture[0], fu.picture[1]);
        const bool region = textured && !v.item->texture && !v.item->wheel_blur; // (the spin blurs sample around the wheel)
        for (int i = 0; i < 4; ++i) fu.uv_region[i] = region ? p.uv_region[i] : 0.0f;
        // region_uv's sampler: its anisotropic taps at most (1: none), 0 when it reads the base level only.
        fu.picture[2] = base_only ? 0.0f : float(ctx_.sampler_anisotropy());
        // The HDR target (hdr_active_): 1 the color unclamped and emissive car lamps lifted above 1, 2 also the cars'
        // additive glows (brake rotors, exhaust flames) brightened. (encode_screen's lamp bulbs and sun disc: 3.)
        fu.picture[3] = hdr_active_
                            ? ((key.blend == BlendMode::Additive && (v.item->cinema_class == 1 || v.item->cinema_class == 3) && !reflection) ? 2.0f : 1.0f)
                            : 0.0f;
        // GT3's lighting runs per vertex (the VU), with the infinite viewer: the lights and
        // material go to the vertex shader. The sheen's program has a local viewer instead:
        // GT3's light model viewer (0, 2, 0) in eye space, 2 m along the camera's up axis.
        const bool vertex_lit = mt.valid && fu.params[1] < 0.5f && (fu.params[3] < 0.5f || sheen);
        const bool color_2x = (p.flags & scene::kVertexColor2x) != 0;
        if (vertex_lit || vertex_env || color_2x || vl_on) {
            VertexLighting vl{};
            vl.vertex_color[0] = color_2x ? 1.0f : 0.0f;
            if (vertex_env) {
                // The VU's environment programs read the camera's position in object space
                // through a rigid inverse of the modelview (the backdrop: scale s, so s^2 x camera).
                const float s = v.item->modelview_scale;
                for (int i = 0; i < 3; ++i) vl.eye_dir[i] = s * s * fu.camera_pos[i];
                vl.eye_dir[3] = p.env_kind == 3 ? 4.0f : 3.0f;
                for (int i = 0; i < 3; ++i) vl.env_c0[i] = p.env_c0[i], vl.env_c1[i] = p.env_c1[i];
                vl.env_c0[3] = p.env_alpha[0], vl.env_c1[3] = p.env_alpha[1];
                if (p.env_kind == 2) {
                    for (int r = 0; r < 3; ++r)
                        for (int i = 0; i < 3; ++i) vl.env_rows[r][i] = s * rview.at(r, i);
                } else {
                    // Kind 3: yawed by 45 (g + 1) degrees about y, g from the sign of the summed
                    // components of the op 0x31 point minus the camera, or of the camera's forward
                    // (GT3 sums them instead of rotating them; 0 when the sum is positive, else 4).
                    Vec3 d = p.env_point ? Vec3{p.env_point_pos[0] - fu.camera_pos[0], p.env_point_pos[1] - fu.camera_pos[1],
                                                p.env_point_pos[2] - fu.camera_pos[2]}
                                         : Vec3{-rview.at(2, 0), -rview.at(2, 1), -rview.at(2, 2)};
                    const float g = d.x + d.y + d.z > 0 ? 0.0f : 4.0f;
                    const float phi = 0.78539816f * (g + 1.0f), c = std::cos(phi), sn = std::sin(phi);
                    const float rows[3][3] = {{c, 0, -sn}, {0, 1, 0}, {sn, 0, c}};
                    for (int r = 0; r < 3; ++r)
                        for (int i = 0; i < 3; ++i) vl.env_rows[r][i] = rows[r][i];
                    vl.env_pano[0] = 0.875f - (g + 1.0f) / 8.0f;
                    vl.env_pano[1] = opt.panorama[0] / 6.0f;
                    vl.env_pano[2] = 0.5f + opt.panorama[1];
                }
            } else if (vertex_lit) {
                for (int i = 0; i < 3; ++i) vl.eye_dir[i] = rview.at(2, i);
                vl.eye_dir[3] = 1;
                if (sheen) {
                    const float up = opt.sheen_viewer_up; // the light model's viewer (0, up, 0) in eye space
                    const float s = v.item->modelview_scale;
                    for (int i = 0; i < 3; ++i) vl.eye_dir[i] = s * s * fu.camera_pos[i] + up * s * rview.at(1, i);
                    vl.eye_dir[3] = 2;
                }
                const float* dirs[4] = {fu.light_dir, fu.light2_dir, fu.light3_dir, fu.light4_dir};
                const float* difs[4] = {fu.light_diffuse, fu.light2_diffuse, fu.light3_diffuse, fu.light4_diffuse};
                const float* spes[4] = {fu.light_specular, fu.light2_specular, fu.light3_specular, fu.light4_specular};
                for (int k = 0; k < 4; ++k) {
                    for (int i = 0; i < 3; ++i) {
                        vl.light_dir[k][i] = dirs[k][i];
                        vl.light_diffuse[k][i] = difs[k][i];
                        vl.light_specular[k][i] = spes[k][i];
                    }
                    vl.light_dir[k][3] = k == 0 ? 1.0f : dirs[k][3]; // light 0 is always on
                }
                std::copy(std::begin(fu.light_ambient), std::end(fu.light_ambient), vl.light_ambient);
                std::copy(std::begin(fu.mat_ambient), std::end(fu.mat_ambient), vl.mat_ambient);
                std::copy(std::begin(fu.mat_diffuse), std::end(fu.mat_diffuse), vl.mat_diffuse);
                std::copy(std::begin(fu.mat_specular), std::end(fu.mat_specular), vl.mat_specular);
                std::copy(std::begin(fu.mat_emission), std::end(fu.mat_emission), vl.mat_emission);
            }
            push_lighting(vl);
            vl_on = vertex_lit || vertex_env || color_2x;
        }
        push_fragment(fu);
        const u32 first = v.mesh->index_offset + p.first_index;
        const s32 voff = model->index_baked() ? 0 : v.mesh->vertex_offset;
        const u32 instances = u32(std::max(v.copies, 1));
        if (pending.count > 0 && pending.first + pending.count == first &&
            pending.vertex_offset == voff && pending.instances == instances)
            pending.count += p.index_count;
        else {
            flush();
            pending = {first, p.index_count, voff, instances};
        }
        stats_.triangles += p.index_count / 3 * instances;
        // The triangles GT3 clips at the guard band: their pieces (upload_clipped), in place of the
        // ones the draw above leaves out (model.vert).
        if (!guard || clipped_.empty()) return;
        const auto it = clipped_.find({v.item, v.mesh, size_t(&p - v.mesh->primitives.data())});
        if (it == clipped_.end() || it->second.count == 0) return;
        PipelineKey clip_key = key;
        clip_key.clipped = true;
        clip_key.no_discard = false;
        clip_key.env_refl = false;
        if (!bind(clip_key)) return;
        flush();
        SDL_GPUBufferBinding vb{clip_.vb, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        SDL_GPUBufferBinding ib{clip_.ib, 0};
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        bound_model = nullptr; // the next mesh binds its own buffers again
        SDL_DrawGPUIndexedPrimitives(pass, it->second.count, 1, it->second.first, 0, 0);
        ++stats_.draw_calls;
    };
    // GT4 sets the frame alpha to 0x80 over the whole picture before its cars (the course's last full-screen
    // blend writes its source alpha 0x80): a car's reflection adds in full over what its windows show of
    // the course. Here: before the first scene::kFrameAlpha pass, the alpha 1 and the stencil's full bit set.
    bool alpha_filled = false;
    auto& glass_drawn = glass_drawn_; // (draw_prim_one's halves 7 and 8)
    glass_drawn.clear();
    // The alpha 1 over the viewport, the colour untouched, with PipelineKey::stencil `stencil` (2: the full bit set;
    // 4: only where the cover bit is set).
    auto alpha_quad = [&](u8 stencil) {
        if (!ensure_quad()) return;
        PipelineKey key;
        key.cull = CullMode::None, key.depth_write = false;
        key.alpha = AlphaWrite::Only, key.alpha_fill = true, key.stencil = stencil;
        if (!bind(key)) return;
        flush();
        SDL_GPUBufferBinding vb{quad_vb_, 0}, ib{quad_ib_, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        bound_model = nullptr; // the next mesh binds its own buffers again
        VertexUniforms vu{};
        const Mat4 id;
        std::copy(id.m.begin(), id.m.end(), vu.mvp);
        std::copy(id.m.begin(), id.m.end(), vu.model);
        std::copy(id.m.begin(), id.m.end(), vu.normal_mat);
        SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
        pushed = nullptr; // (the next mesh pushes its own)
        vu_pushed = false;
        vu_last_id = false;
        SDL_DrawGPUIndexedPrimitives(pass, 6, 1, 0, 0, 0);
        ++stats_.draw_calls;
    };
    auto draw_prim = [&](const Visible& v, const scene::Primitive& p, int half = 0) {
        if (!v.item->background && !v.item->helper && v.copies == 0 && !v.mesh->primitive_spheres.empty()) {
            const size_t pi = size_t(&p - v.mesh->primitives.data());
            if (pi < v.mesh->primitive_spheres.size()) {
                const GpuModel::MeshInfo::Sphere& ps = v.mesh->primitive_spheres[pi];
                const Vec3 c = v.is_id ? ps.center : v.world.transform_point(ps.center);
                const float r = ps.radius * v.scale;
                if (opt.frustum_cull && v.mesh->primitives.size() > 1 && sphere_outside_frustum(planes, c, r)) return;
                if (guard_on_ && v.item->guard_band) {
                    const float far_w = item_far(*v.item, opt);
                    if (far_w > 0 && eye_depth(view, c) - r > far_w) return;
                }
            }
        }
        // (Not in a picture over a transparent clear: its alpha is the coverage, scene::kFrameAlpha passes leave it. Not at
        // the depth pre-pass (half 5), which comes before the last of the course's passes: they write their alpha first.)
        if (!alpha_filled && half != 5 && ctx_.stencil() && (p.flags & scene::kFrameAlpha) && !spin_mask &&
            opt.clear[3] >= 1.0f && !opt.transmission)
            alpha_filled = true, alpha_quad(2);
        draw_prim_one(v, p, half);
        if ((half == 0 || half == 2) && (p.flags & scene::kFrameAlpha) && (p.flags & scene::kAlphaBlend) &&
            !(p.flags & (scene::kAdditive | scene::kAlphaOnly | scene::kDepthOnly)) && ctx_.stencil() && opt.clear[3] < 1.0f &&
            !opt.transmission && !spin_mask)
            glass_drawn.push_back({&v, &p});
        constexpr u32 kSome = scene::kFrameAlpha | scene::kFullAlphaSome;
        if ((half == 0 || half == 1) && ctx_.stencil() && (p.flags & (kSome | scene::kFullAlphaAll)) == kSome)
            draw_prim_one(v, p, 6);
    };
    // (Depth-only passes too: they follow the blended passes before them in model order.)
    auto prim_blended = [](const scene::Primitive& p) {
        return (p.flags & (scene::kAlphaBlend | scene::kAdditive | scene::kMultiplyDest | scene::kAlphaOnly |
                           scene::kDepthOnly)) != 0;
    };
    auto split = [](const scene::Primitive& p) {
        return (p.flags & (scene::kAlphaFailBlend | scene::kAlphaTest)) == (scene::kAlphaFailBlend | scene::kAlphaTest);
    };
    // A car reflection over an alpha-tested pass, weighted where that pass's texels failed (a
    // wheel arch cut out of a side panel). GT3 draws the body's passes before the wheels: the
    // hole wrote no depth, so the wheels behind it cover what the reflection put there (public
    // issue 364). The hole is drawn with the item's opaque passes, before the items after it.
    auto hole_split = [](const scene::Primitive& p) {
        constexpr u32 kReflection = scene::kAdditive | scene::kEnvironmentMap | scene::kUnlit;
        return (p.flags & kReflection) == kReflection && p.under_ref >= 0 && p.under_alpha > 0;
    };
    // DrawItem::model_order: every pass of the item in model order, at its place in the list.
    auto model_order = [](const Visible& v) { return v.item->model_order && v.item->alpha >= 1.0f; };
    bool solid = opt.wire != WireMode::Only;

    // Background (sky, backdrop): everything in model order, no depth writes.
    for (const Visible& v : vis)
        if (v.item->background && solid)
            for (const scene::Primitive& p : v.mesh->primitives) draw_prim(v, p);
    auto draw_blended = [&](const Visible& v) {
        for (const scene::Primitive& p : v.mesh->primitives)
            if ((prim_blended(p) || v.item->alpha < 1.0f) && !model_order(v))
                draw_prim(v, p, v.item->alpha < 1.0f ? 0 : split(p) ? 2 : hole_split(p) ? 4 : 0);
    };
    // Opaque and alpha-tested, item by item; an in-order item's blended primitives follow its
    // opaque ones, in model order, before the next item's opaque ones (DrawItem::in_order_join
    // items count as part of the in-order item before them).
    // DrawItem::depth_reset: the far plane's depth over the viewport (GT3's Z-only sprite after
    // its backdrop), the colour and alpha untouched.
    auto reset_depth = [&] {
        if (!quad_vb_ || !quad_ib_) return;
        PipelineKey key;
        key.cull = CullMode::None;
        key.depth_write = false;
        key.depth_reset = true;
        if (!bind(key)) return;
        flush();
        SDL_GPUBufferBinding vb{quad_vb_, 0}, ib{quad_ib_, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        bound_model = nullptr; // the next mesh binds its own buffers again
        VertexUniforms vu{};
        const Mat4 id;
        std::copy(id.m.begin(), id.m.end(), vu.mvp);
        std::copy(id.m.begin(), id.m.end(), vu.model);
        std::copy(id.m.begin(), id.m.end(), vu.normal_mat);
        SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
        pushed = nullptr; // (the next mesh pushes its own)
        vu_pushed = false;
        vu_last_id = false;
        SDL_DrawGPUIndexedPrimitives(pass, 6, 1, 0, 0, 0);
        ++stats_.draw_calls;
    };
    auto same_run = [&](size_t i) { // vis[i] belongs to the run of vis[i - 1]
        const DrawItem* a = vis[i - 1].item;
        const DrawItem* b = vis[i].item;
        return a == b || (a->in_order && b->in_order && b->in_order_join);
    };
    // DrawItem::depth_prepass: the items' opaque passes, depth only, nearest item first (the list
    // has them far to near), before the first model_order item.
    auto depth_prepass = [&] {
        constexpr u32 kSkip = scene::kAlphaTest | scene::kDestAlphaTest | scene::kNoDepthWrite | scene::kCoplanarOverlay |
                              scene::kGlass | scene::kAlphaFailBlend;
        for (size_t i = vis.size(); i-- > 0;) {
            const Visible& v = vis[i];
            if (!v.prepass || v.copies > 0 || !model_order(v)) continue;
            for (const scene::Primitive& p : v.mesh->primitives)
                if (!prim_blended(p) && !(p.flags & kSkip) && !hole_split(p)) draw_prim(v, p, 5);
        }
    };
    bool prepassed = !solid;
    size_t prepass_at = vis.size(); // (DrawOptions::prepass_first: the entry it comes before)
    if (opt.prepass_first) {
        prepass_at = 0;
        for (size_t i = 0; i < vis.size(); ++i)
            if (vis[i].item->depth_reset && vis[i].item->in_order && !vis[i].item->background) prepass_at = i + 1;
    }
    size_t run = 0; // first entry of the current item (or joined items)
    for (size_t i = 0; i < vis.size(); ++i) {
        const Visible& v = vis[i];
        if (i > 0 && !same_run(i)) run = i;
        if (!prepassed && i >= prepass_at) prepassed = true, depth_prepass();
        if (v.item->background || !(solid || v.item->helper)) continue;
        if (model_order(v)) {
            if (!prepassed) prepassed = true, depth_prepass();
            for (const scene::Primitive& p : v.mesh->primitives) {
                if (!prim_blended(p)) draw_prim(v, p);
                else if (split(p)) draw_prim(v, p, 1), draw_prim(v, p, 2);
                else if (hole_split(p)) draw_prim(v, p, 3), draw_prim(v, p, 4);
                else draw_prim(v, p);
            }
            continue;
        }
        // State-sort depth-writing opaque primitives across multi-mesh in_order scenery runs:
        // draws all no_discard opaque solids first (maximizing Early-Z/LRZ), grouped by
        // (model, pipeline, texture, lighting), then discard opaques grouped the same way,
        // then coplanar overlays / non-depth-writing / split passes in exact original order.
        if (v.item->in_order && i == run && !spin_mask && opt.wire == WireMode::Off) {
            size_t run_end = i;
            while (run_end + 1 < vis.size() && same_run(run_end + 1)) ++run_end;
            if (run_end > run) {
                auto& sorted = opaque_sort_;
                auto& ordered = opaque_order_;
                sorted.clear();
                ordered.clear();
                // Opaque state-sorting groups no_discard/pipeline/texture draws to cut mobile driver
                // encode churn and preserve Adreno LRZ, while desktop keeps original draw order so
                // distant depth ties stay bit-exact (and desktop RADV avoids sort bookkeeping cost).
                // Depth-only passes (osp_pass_ == 1) write no color and are always order-independent.
                const bool do_sort = (osp_pass_ == 1) || platform::is_mobile();
                const GpuModel* models[8]{};
                int nmodels = 0;
                auto model_rank = [&](const GpuModel* m) -> u64 {
                    for (int r = 0; r < nmodels; ++r)
                        if (models[r] == m) return u64(r);
                    if (nmodels < 8) {
                        models[nmodels] = m;
                        return u64(nmodels++);
                    }
                    return 7;
                };
                constexpr u32 kUnsortable = scene::kNoDepthWrite | scene::kCoplanarOverlay | scene::kDestAlphaTest |
                                            scene::kGlass | scene::kAlphaOnly | scene::kDepthOnly | scene::kFrameAlpha;
                for (size_t k = run; k <= run_end; ++k) {
                    const Visible& vk = vis[k];
                    if (vk.item->background || vk.item->alpha < 1.0f || model_order(vk)) continue;
                    const GpuModel* mdl = vk.item->model;
                    const u64 mr = do_sort ? model_rank(mdl) : 0ull;
                    const bool item_sortable = !vk.item->wheel_blur && !vk.item->gs_bilinear && !vk.item->half_samples &&
                                               vk.copies == 0 && vk.item->fade >= 1.0f && !vk.item->wet_stencil &&
                                               !vk.item->texture;
                    const bool guard = guard_on_ && vk.item->guard_band;
                    const float far_w = guard ? item_far(*vk.item, opt) : 0.0f;
                    const auto& prims = vk.mesh->primitives;
                    for (size_t pi = 0; pi < prims.size(); ++pi) {
                        const scene::Primitive& p = prims[pi];
                        if (prim_blended(p)) {
                            if (split(p)) ordered.push_back({0, u32(k), u16(pi), 1});
                            else if (hole_split(p)) ordered.push_back({0, u32(k), u16(pi), 3});
                            continue;
                        }
                        if (!vk.item->helper && vk.copies == 0 && pi < vk.mesh->primitive_spheres.size()) {
                            const GpuModel::MeshInfo::Sphere& ps = vk.mesh->primitive_spheres[pi];
                            const Vec3 c = vk.is_id ? ps.center : vk.world.transform_point(ps.center);
                            const float r = ps.radius * vk.scale;
                            if (opt.frustum_cull && prims.size() > 1 && sphere_outside_frustum(planes, c, r)) continue;
                            if (far_w > 0 && eye_depth(view, c) - r > far_w) continue;
                        }
                        if (!item_sortable || (p.flags & kUnsortable)) {
                            ordered.push_back({0, u32(k), u16(pi), 0});
                            continue;
                        }
                        bool p_no_clip = vk.no_clip;
                        if (!p_no_clip && guard && !vk.item->late && mdl->geometry()) {
                            if (clipped_.empty() || clipped_.find({vk.item, vk.mesh, pi}) == clipped_.end())
                                p_no_clip = true;
                        }
                        bool atest = (p.flags & scene::kAlphaTest) != 0;
                        if (atest) {
                            const float aref = p.alpha_ref >= 0 ? p.alpha_ref : opt.alpha_ref;
                            u8 tmin = 255;
                            if (p.texture >= 0) {
                                const GpuModel::TextureInfo& ti = mdl->textures()[size_t(p.texture)];
                                if (ti.texture)
                                    tmin = (!ti.dynamic && pi < vk.mesh->primitive_tex_min_alpha.size())
                                               ? vk.mesh->primitive_tex_min_alpha[pi]
                                               : ti.min_alpha;
                            }
                            const u8 vmin = pi < vk.mesh->primitive_min_alpha.size() ? vk.mesh->primitive_min_alpha[pi] : u8(0);
                            if ((float(tmin) * float(vmin)) * (1.0f / 65025.0f) > aref + 0.004f) atest = false;
                        }
                        u64 sk = 0;
                        if (do_sort) {
                            const u64 disc_bit = (p_no_clip && !atest) ? 0ull : 1ull;
                            const CullMode cm = opt.cull ? *opt.cull
                                                : (p.flags & scene::kDoubleSided) && !vk.item->single_sided ? CullMode::None
                                                                                                             : CullMode::Back;
                            const u64 cull_bits = u64(cm);
                            if (osp_pass_ == 1 && disc_bit == 0) {
                                // Depth-only no_discard pass: zero samplers, zero UBOs — group by model & cull only.
                                sk = (mr << 59) | (cull_bits << 57);
                            } else {
                                const u64 aw_bit = (vk.item->frame_alpha && !(p.flags & scene::kKeepAlpha)) ? 1ull : 0ull;
                                const u64 uvr_bit = (p.texture >= 0 && (p.uv_region[2] > p.uv_region[0] || p.uv_region[3] > p.uv_region[1])) ? 1ull : 0ull;
                                const u64 lit_bit = (p.flags & scene::kUnlit) ? 0ull : (p.material.valid ? 1ull : 2ull);
                                const u64 c2x_bit = (p.flags & scene::kVertexColor2x) ? 1ull : 0ull;
                                const u64 fog_bit = p.fog_own ? 1ull : 0ull;
                                const u64 tex_bits = u64(u16(p.texture + 1));
                                const u64 world_bit = vk.is_id ? 0ull : 1ull;
                                sk = (disc_bit << 63) | (mr << 59) | (world_bit << 58) | (cull_bits << 56) |
                                     (aw_bit << 55) | (uvr_bit << 54) | (lit_bit << 52) | (c2x_bit << 51) |
                                     (fog_bit << 50) | (tex_bits << 34) | u64(k & 0xFFFFu);
                            }
                        }
                        const u8 pf = u8(1u | (p_no_clip ? 2u : 0u) | (atest ? 4u : 0u));
                        sorted.push_back({sk, u32(k), u16(pi), 0, pf});
                    }
                }
                if (do_sort) {
                    std::sort(sorted.begin(), sorted.end(), [](const SortPrim& a, const SortPrim& b) {
                        if (a.key != b.key) return a.key < b.key;
                        return a.vis_i != b.vis_i ? a.vis_i < b.vis_i : a.prim_i < b.prim_i;
                    });
                }
                for (const SortPrim& s : sorted) draw_prim_one(vis[s.vis_i], vis[s.vis_i].mesh->primitives[s.prim_i], 0, s.flags);
                for (const SortPrim& s : ordered) draw_prim(vis[s.vis_i], vis[s.vis_i].mesh->primitives[s.prim_i], s.half);
                for (size_t k = run; k <= run_end; ++k) draw_blended(vis[k]);
                if (vis[run_end].item->depth_reset) reset_depth();
                i = run_end;
                continue;
            }
        }
        for (const scene::Primitive& p : v.mesh->primitives) {
            if (v.item->alpha < 1.0f) continue;
            if (!prim_blended(p)) draw_prim(v, p);
            else if (split(p)) draw_prim(v, p, 1);
            else if (hole_split(p)) draw_prim(v, p, 3);
        }
        if (v.item->in_order && (i + 1 == vis.size() || !same_run(i + 1))) {
            for (size_t k = run; k <= i; ++k) draw_blended(vis[k]);
            if (v.item->depth_reset) reset_depth();
        }
    }
    // The other blended primitives: model order, or back to front by mesh distance.
    std::vector<const Visible*> blended;
    for (const Visible& v : vis)
        if (!v.item->background && !v.item->in_order && !model_order(v) && (solid || v.item->helper))
            for (const scene::Primitive& p : v.mesh->primitives)
                if (prim_blended(p) || v.item->alpha < 1.0f) {
                    blended.push_back(&v);
                    break;
                }
    if (opt.sort_blended)
        std::stable_sort(blended.begin(), blended.end(),
                         [](const Visible* a, const Visible* b) { return a->dist > b->dist; });
    for (const Visible* v : blended) draw_blended(*v);
    // The glasses' coverage where nothing covers the picture (the frame alpha the reflections were weighed by
    // there: what is behind shows through the glass), then the cover pass: the alpha 1 where a car on the frame
    // alpha covers the picture (PipelineKey::cover).
    for (int half : {7, 8})
        for (const auto& [v, p] : glass_drawn) draw_prim_one(*v, *p, half);
    if (covered) alpha_quad(4);
    flush();
    // Wireframe.
    if (opt.wire != WireMode::Off)
        for (const Visible& v : vis) {
            if (v.item->helper || v.item->background || !v.mesh->line_count) continue;
            if (!bind({BlendMode::Opaque, CullMode::None, true, true})) continue;
            use_mesh(v, true);
            SDL_GPUTextureSamplerBinding sbs[3] = {{ctx_.white_texture(), ctx_.sampler(false, false)},
                                                   {env_tex, ctx_.sampler(true, true)}, sphere_sb};
            bind_samplers(sbs);
            fu.params[0] = -1, fu.params[1] = 1, fu.params[2] = 0, fu.params[3] = 1;
            fu.fog_color[3] = 0;
            fu.wheel_blur[2] = 0; // (no fade)
            push_fragment(fu);
            const s32 voff = v.item->model->index_baked() ? 0 : v.mesh->vertex_offset;
            SDL_DrawGPUIndexedPrimitives(pass, v.mesh->line_count, 1, v.mesh->index_offset + v.mesh->line_first, voff, 0);
            ++stats_.draw_calls;
        }
}

void View3D::capture_from_env() {
    const char* e = SDL_getenv("GT3R_CAPTURE3D");
    if (!e || capture_.count > 0) return;
    std::string s = e;
    size_t a = s.find(','), b = a == std::string::npos ? a : s.find(',', a + 1);
    if (b == std::string::npos) return;
    capture_.first = std::atoi(s.substr(0, a).c_str());
    capture_.count = std::max(0, std::atoi(s.substr(a + 1, b - a - 1).c_str()));
    capture_.path = s.substr(b + 1);
}

void View3D::capture_frame(SDL_GPUCommandBuffer* cmd) {
    int k = capture_.frame++ - capture_.first;
    if (k < 0 || k >= capture_.count) return;
    if (k == 0) capture_.w = used_w_, capture_.h = used_h_;
    if (used_w_ != capture_.w || used_h_ != capture_.h) return; // one size per capture
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = u32(used_w_);
    ti.height = u32(used_h_);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    SDL_GPUTexture* t = SDL_CreateGPUTexture(ctx_.device(), &ti);
    capture_.frames.push_back(t);
    if (!t) return;
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureLocation src{}, dst{};
    src.texture = color_;
    dst.texture = t;
    SDL_CopyGPUTextureToTexture(cp, &src, &dst, u32(used_w_), u32(used_h_), 1, false);
    SDL_EndGPUCopyPass(cp);
}

namespace {

float half_to_float(u16 h) {
    const u32 sign = u32(h & 0x8000u) << 16, exp = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
    float f;
    if (exp == 0) f = std::ldexp(float(man), -24);
    else if (exp == 31) f = man ? 0.0f : 65504.0f;
    else f = std::ldexp(float(man | 0x400u), int(exp) - 25);
    return sign ? -f : f;
}

// An HDR picture's value (cinema_composite.frag's hdr_display: linear, 1 = SDR white) as the SDR picture's 8 bits: the
// same below SDR white's 0.444 (the curves' shared part), the SDR curve's shoulder over what the HDR one kept linear
// above it, so a photo or an export looks as it does with the HDR output off.
u32 hdr_to_sdr8(float v, float headroom) {
    v = std::max(v, 0.0f);
    float c = v;
    if (v < 1.0f) { // (hdr_display decoded c^(1/2.2) as sRGB: encoded back)
        const float e = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
        c = std::pow(std::clamp(e, 0.0f, 1.0f), 2.2f);
    }
    if (c > 0.444f) {
        // The scene's light from the HDR curve's linear part (x = 2.5 c up to 0.444 of its peak; above it its shoulder
        // inverted), then the SDR curve on it.
        constexpr float kPaper = 2.5f, k = 0.741333333f;
        const float peak = kPaper * std::max(headroom, 1.0f);
        float x = kPaper * c;
        if (x > 0.444f * peak) {
            const float ka = peak * (0.444f + k), kb = -peak * k * std::exp(0.444f / k), kc = -1.0f / (k * peak);
            x = std::log(std::max((x - ka) / kb, 1e-6f)) / kc;
        }
        const float ka = kPaper * (0.444f + k), kb = -kPaper * k * std::exp(0.444f / k), kc = -1.0f / (k * kPaper);
        c = x <= 0.444f * kPaper ? x / kPaper : std::min(ka + kb * std::exp(x * kc), kPaper) / kPaper;
    }
    return u32(std::lround(std::pow(std::clamp(c, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f));
}

} // namespace

bool View3D::read_picture(std::vector<u32>& rgba, int& w, int& h) {
    if (!color_ || used_w_ <= 0 || used_h_ <= 0) return false;
    SDL_GPUDevice* dev = ctx_.device();
    const u32 pw = u32(used_w_), ph = u32(used_h_);
    // (An HDR output's last picture is hdr_out_'s, half floats: made SDR below.)
    const bool hdr = hdr_frame_ && hdr_out_;
    SDL_GPUTransferBufferCreateInfo bi{};
    bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    bi.size = pw * ph * (hdr ? 8 : 4);
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(dev, &bi);
    if (!tb) return false;
    bool ok = false;
    if (SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev)) {
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureRegion src{};
        src.texture = hdr ? hdr_out_ : color_; // (the picture's corner of the target)
        src.w = pw, src.h = ph, src.d = 1;
        SDL_GPUTextureTransferInfo dst{};
        dst.transfer_buffer = tb;
        SDL_DownloadFromGPUTexture(cp, &src, &dst);
        SDL_EndGPUCopyPass(cp);
        if (SDL_GPUFence* f = submit_draws_fence(cmd)) {
            SDL_WaitForGPUFences(dev, true, &f, 1);
            SDL_ReleaseGPUFence(dev, f);
            if (void* p = SDL_MapGPUTransferBuffer(dev, tb, false)) {
                rgba.resize(size_t(pw) * ph);
                if (hdr) {
                    const float headroom = ctx_.hdr_headroom();
                    const u16* px = static_cast<const u16*>(p);
                    for (size_t i = 0; i < rgba.size(); ++i, px += 4)
                        rgba[i] = hdr_to_sdr8(half_to_float(px[0]), headroom) | (hdr_to_sdr8(half_to_float(px[1]), headroom) << 8) |
                                  (hdr_to_sdr8(half_to_float(px[2]), headroom) << 16);
                } else {
                    std::memcpy(rgba.data(), p, rgba.size() * 4);
                }
                SDL_UnmapGPUTransferBuffer(dev, tb);
                for (u32& c : rgba) {
                    if (color_ungraded_) {
                        const auto g = post_grade_pixel(color_grade_, u8(c & 0xFFu), u8((c >> 8) & 0xFFu), u8((c >> 16) & 0xFFu));
                        c = u32(g[0]) | (u32(g[1]) << 8) | (u32(g[2]) << 16) | 0xFF000000u;
                    } else {
                        c |= 0xFF000000u; // texel alpha is reflectivity
                    }
                }
                w = int(pw), h = int(ph);
                ok = true;
            }
        }
    }
    SDL_ReleaseGPUTransferBuffer(dev, tb);
    if (!ok) LOG_WARN("3D picture read back failed: %s", SDL_GetError());
    return ok;
}

// GpuContext::hdr_probe: this frame's HDR picture to GT3R_HDR_PROBE_DUMP, a test's (each frame, replacing the last):
// "HDRPROBE <w> <h>\n" then w x h RGBA half floats, linear, 1 = SDR white.
void View3D::dump_hdr_probe(int pw, int ph) {
    const char* path = SDL_getenv("GT3R_HDR_PROBE_DUMP");
    if (!path || !*path || !hdr_out_) return;
    SDL_GPUDevice* dev = ctx_.device();
    SDL_GPUTransferBufferCreateInfo bi{};
    bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    bi.size = u32(pw) * u32(ph) * 8;
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(dev, &bi);
    if (!tb) return;
    if (SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev)) {
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureRegion src{};
        src.texture = hdr_out_, src.w = u32(pw), src.h = u32(ph), src.d = 1;
        SDL_GPUTextureTransferInfo dst{};
        dst.transfer_buffer = tb;
        SDL_DownloadFromGPUTexture(cp, &src, &dst);
        SDL_EndGPUCopyPass(cp);
        if (SDL_GPUFence* f = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd)) {
            SDL_WaitForGPUFences(dev, true, &f, 1);
            SDL_ReleaseGPUFence(dev, f);
            if (const void* p = SDL_MapGPUTransferBuffer(dev, tb, false)) {
                if (SDL_IOStream* io = SDL_IOFromFile(path, "wb")) {
                    SDL_IOprintf(io, "HDRPROBE %d %d\n", pw, ph);
                    SDL_WriteIO(io, p, bi.size);
                    SDL_CloseIO(io);
                }
                SDL_UnmapGPUTransferBuffer(dev, tb);
            }
        }
    }
    SDL_ReleaseGPUTransferBuffer(dev, tb);
}

void View3D::write_capture() {
    SDL_GPUDevice* dev = ctx_.device();
    SDL_WaitForGPUIdle(dev);
    u32 w = u32(capture_.w), h = u32(capture_.h);
    for (size_t k = 0; k < capture_.frames.size(); ++k) {
        SDL_GPUTexture* t = capture_.frames[k];
        if (!t) continue;
        SDL_GPUTransferBufferCreateInfo bi{};
        bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        bi.size = w * h * 4;
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(dev, &bi);
        SDL_GPUCommandBuffer* cmd = tb ? SDL_AcquireGPUCommandBuffer(dev) : nullptr;
        if (cmd) {
            SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureRegion src{};
            src.texture = t;
            src.w = w, src.h = h, src.d = 1;
            SDL_GPUTextureTransferInfo dst{};
            dst.transfer_buffer = tb;
            SDL_DownloadFromGPUTexture(cp, &src, &dst);
            SDL_EndGPUCopyPass(cp);
            SDL_GPUFence* f = submit_draws_fence(cmd);
            if (f) {
                SDL_WaitForGPUFences(dev, true, &f, 1);
                SDL_ReleaseGPUFence(dev, f);
            }
            std::vector<u32> px(size_t(w) * h);
            if (void* p = SDL_MapGPUTransferBuffer(dev, tb, false)) {
                std::memcpy(px.data(), p, px.size() * 4);
                SDL_UnmapGPUTransferBuffer(dev, tb);
            }
            for (u32& c : px) c |= 0xFF000000u; // texel alpha is reflectivity
            std::string path = capture_.path;
            size_t dot = path.rfind('.');
            std::string suffix = "-" + std::to_string(k);
            path = dot == std::string::npos ? path + suffix : path.substr(0, dot) + suffix + path.substr(dot);
            if (write_host_file(path, encode_png(w, h, px))) LOG_INFO("3D capture saved: %s", path.c_str());
        }
        if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
        SDL_ReleaseGPUTexture(dev, t);
    }
    capture_ = {};
}

SDL_GPUTexture* View3D::grade_table_texture(SDL_GPUCommandBuffer* cmd, const DrawOptions::PostGrade& g) {
    SDL_GPUDevice* dev = ctx_.device();
    if (!grade_table_) {
        SDL_GPUTextureCreateInfo ti{};
        ti.type = SDL_GPU_TEXTURETYPE_2D;
        ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ti.width = 256, ti.height = 1;
        ti.layer_count_or_depth = 1, ti.num_levels = 1;
        grade_table_ = SDL_CreateGPUTexture(dev, &ti);
        if (!grade_table_) return nullptr;
        grade_table_valid_ = false;
    }
    if (grade_table_valid_ && grade_table_bytes_ == g.table) return grade_table_;
    SDL_GPUTransferBufferCreateInfo bi{};
    bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    bi.size = 256 * 4;
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(dev, &bi);
    u8* p = tb ? static_cast<u8*>(SDL_MapGPUTransferBuffer(dev, tb, false)) : nullptr;
    if (!p) {
        if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
        return nullptr;
    }
    for (size_t i = 0; i < 256; ++i) p[4 * i] = g.table[i][0], p[4 * i + 1] = g.table[i][1], p[4 * i + 2] = g.table[i][2], p[4 * i + 3] = 255;
    SDL_UnmapGPUTransferBuffer(dev, tb);
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureTransferInfo src{};
    src.transfer_buffer = tb;
    src.pixels_per_row = 256, src.rows_per_layer = 1;
    SDL_GPUTextureRegion dst{};
    dst.texture = grade_table_;
    dst.w = 256, dst.h = 1, dst.d = 1;
    SDL_UploadToGPUTexture(cp, &src, &dst, true); // (the last frame's pass may still read it)
    SDL_EndGPUCopyPass(cp);
    SDL_ReleaseGPUTransferBuffer(dev, tb);
    grade_table_bytes_ = g.table;
    grade_table_valid_ = true;
    return grade_table_;
}

SDL_GPUTexture* View3D::placeholder_cube() {
    if (placeholder_cube_) return placeholder_cube_;
    SDL_GPUDevice* dev = ctx_.device();
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_CUBE;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = ti.height = 1;
    ti.layer_count_or_depth = 6;
    ti.num_levels = 1;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    placeholder_cube_ = SDL_CreateGPUTexture(dev, &ti);
    if (!placeholder_cube_) return nullptr;
    if (SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev)) {
        for (u32 f = 0; f < 6; ++f) {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = placeholder_cube_;
            ct.layer_or_depth_plane = f;
            ct.clear_color = {0.5f, 0.5f, 0.5f, 1.0f};
            ct.load_op = SDL_GPU_LOADOP_CLEAR;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr));
        }
        submit_draws(cmd);
    }
    return placeholder_cube_;
}

void View3D::release_offscreen() {
    for (Offscreen* p : {&offscreen_[0], &offscreen_[1], &offscreen_[2], &offscreen_[3], &direct_}) {
        Offscreen& o = *p;
        for (SDL_GPUTexture** t : {&o.color, &o.msaa, &o.depth}) {
            if (*t) SDL_ReleaseGPUTexture(ctx_.device(), *t);
            *t = nullptr;
        }
        o.w = o.h = o.samples = 0;
    }
}

SDL_GPUTexture* View3D::render_offscreen(int slot, int w, int h, const Mat4& view, const Mat4& proj, const Vec3& eye,
                                         const std::vector<DrawItem>& items, const DrawOptions& opt) {
    if (slot < 0 || slot >= 4 || w <= 0 || h <= 0) return nullptr;
    Offscreen& o = offscreen_[slot];
    SDL_GPUDevice* dev = ctx_.device();
    if (!o.color || o.w != w || o.h != h || o.samples != ctx_.msaa()) {
        for (SDL_GPUTexture** t : {&o.color, &o.msaa, &o.depth}) {
            if (*t) SDL_ReleaseGPUTexture(dev, *t);
            *t = nullptr;
        }
        SDL_GPUTextureCreateInfo ti{};
        ti.type = SDL_GPU_TEXTURETYPE_2D;
        ti.format = GpuContext::kColorFormat;
        ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ti.width = u32(w), ti.height = u32(h);
        ti.layer_count_or_depth = 1;
        ti.num_levels = 1;
        ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
        o.color = SDL_CreateGPUTexture(dev, &ti);
        // The scene pipelines are built for the context's sample count.
        if (ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1) {
            ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            ti.sample_count = ctx_.sample_count();
            o.msaa = SDL_CreateGPUTexture(dev, &ti);
        }
        ti.format = ctx_.depth_format();
        ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        ti.sample_count = ctx_.sample_count();
        o.depth = SDL_CreateGPUTexture(dev, &ti);
        o.w = w, o.h = h, o.samples = ctx_.msaa();
        if (!o.color || !o.depth || (ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1 && !o.msaa)) {
            LOG_WARN("Offscreen buffer %dx%d: %s", w, h, SDL_GetError());
            return nullptr;
        }
    }
    if (has_depth_reset(items)) ensure_quad();
    SDL_GPUCommandBuffer* cmd = batch_ ? (pending_cmd_ ? pending_cmd_ : (pending_cmd_ = SDL_AcquireGPUCommandBuffer(dev)))
                                       : SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) return nullptr;
    SDL_GPUColorTargetInfo ct{};
    ct.clear_color = {opt.clear[0], opt.clear[1], opt.clear[2], opt.clear[3]};
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    // The previous frame's commands may still sample the buffer: cycle it.
    if (o.msaa) {
        ct.texture = o.msaa;
        ct.store_op = SDL_GPU_STOREOP_RESOLVE;
        ct.resolve_texture = o.color;
        ct.cycle = true;
        ct.cycle_resolve_texture = true;
    } else {
        ct.texture = o.color;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
    }
    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = o.depth;
    dt.clear_depth = kFarDepth;
    dt.load_op = SDL_GPU_LOADOP_CLEAR;
    dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
    dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
    dt.stencil_store_op = ctx_.stencil() ? dt.store_op : SDL_GPU_STOREOP_DONT_CARE;
    dt.cycle = true;
    DrawStats keep = stats_;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
    if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
    encode(cmd, pass, view, proj, eye, items, opt);
    SDL_EndGPURenderPass(pass);
    if (!batch_) submit_draws(cmd);
    stats_ = keep;
    return o.color;
}

void View3D::release_cube() {
    SDL_GPUDevice* dev = ctx_.device();
    for (SDL_GPUTexture** t : {&cube_, &cube_depth_, &cube_atlas_, &cube_atlas_depth_}) {
        if (*t) SDL_ReleaseGPUTexture(dev, *t);
        *t = nullptr;
    }
    cube_size_ = 0;
}

bool View3D::ensure_cube(int size) {
    if (cube_ && size == cube_size_) return true;
    SDL_GPUDevice* dev = ctx_.device();
    release_cube();
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_CUBE;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = ti.height = u32(size);
    ti.layer_count_or_depth = 6;
    ti.num_levels = 1;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    cube_ = SDL_CreateGPUTexture(dev, &ti);
    // The faces are drawn 1-sample (PipelineKey::offscreen == 5 when MSAA > 1): no MSAA resolves. Side by side
    // in one 2D picture, 3 x 2 faces, copied into the cube's layers after (render_env_cube); or, with
    // GT3R_ENV_CUBE_FACES set, each straight into its layer with a depth of a face's size.
    static const bool faces_apart = SDL_getenv("GT3R_ENV_CUBE_FACES") != nullptr;
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.layer_count_or_depth = 1;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    bool made = cube_ != nullptr;
    if (!faces_apart && made) {
        ti.width = u32(3 * size), ti.height = u32(2 * size);
        ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET; // (a render target and a copy's source only)
        cube_atlas_ = SDL_CreateGPUTexture(dev, &ti);
        ti.format = ctx_.depth_format();
        ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        cube_atlas_depth_ = SDL_CreateGPUTexture(dev, &ti);
        if (!cube_atlas_ || !cube_atlas_depth_) {
            LOG_WARN("Environment cube %d: no picture of its faces (%s); a pass a face", size, SDL_GetError());
            for (SDL_GPUTexture** t : {&cube_atlas_, &cube_atlas_depth_}) {
                if (*t) SDL_ReleaseGPUTexture(dev, *t);
                *t = nullptr;
            }
        }
    }
    if (!cube_atlas_ && made) {
        ti.width = ti.height = u32(size);
        ti.format = ctx_.depth_format();
        ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        cube_depth_ = SDL_CreateGPUTexture(dev, &ti);
        made = cube_depth_ != nullptr;
    }
    if (!made) {
        LOG_WARN("Environment cube %d creation failed: %s", size, SDL_GetError());
        release_cube();
        return false;
    }
    cube_size_ = size;
    return true;
}

SDL_GPUTexture* View3D::render_env_cube(const Vec3& pos, const std::vector<DrawItem>& items, const DrawOptions& opt,
                                        int size, unsigned faces) {
    if (!ensure_cube(size)) return nullptr;
    SDL_GPUCommandBuffer* cmd = batch_ ? (pending_cmd_ ? pending_cmd_ : (pending_cmd_ = SDL_AcquireGPUCommandBuffer(ctx_.device())))
                                       : SDL_AcquireGPUCommandBuffer(ctx_.device());
    if (!cmd) return nullptr;
    gpu_timing::mark(cmd, "before env cube");
    // Standard cube-map face frames (direction, up), as the sampler addresses them: texel row 0
    // of a side face is +Y, of +Y / -Y it is -Z / +Z. SDL_GPU stores a target's top row (NDC +Y)
    // first, so that direction is each face camera's up (OpenGL's table negates them for its
    // bottom-up rows; with the x mirror below it turned every face half a turn).
    static const Vec3 kDir[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    static const Vec3 kUp[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};
    // Cube faces are seen from inside, left-handed: mirror x in clip space.
    Mat4 proj = perspective(1.5707963f, 1.0f, 0.1f, std::max(opt.draw_distance, 10.0f) * 1.5f);
    for (int c = 0; c < 4; ++c) proj.at(0, c) = -proj.at(0, c);
    DrawStats keep = stats_;
    DrawOptions o = opt;
    o.env_cube = nullptr; // no reflections of reflections
    o.mirrored = !opt.mirrored;
    // Place and distance-cull every mesh once for all six faces instead of repeating it six times.
    cube_placed_.clear();
    for (const DrawItem& item : items) {
        const GpuModel* model = item.model;
        if (!model || !model->valid() || item.cinema_class == 2 || item.spin_mask_shape || item.offscreen_depth == 1)
            continue;
        const int lod = item_lod(item, o);
        const float max_dist = item.draw_distance >= 0 ? item.draw_distance : o.draw_distance;
        for_each_mesh(item, [&](size_t mi) {
            const GpuModel::MeshInfo& mesh = model->meshes()[mi];
            if (lod >= 0 && mesh.lod != lod) return;
            const Placed m = place(item, mesh, pos);
            if (!item.background && !item.helper && max_dist > 0 && m.dist - m.radius > max_dist) return;
            cube_placed_.push_back({&item, &mesh, m.world, m.center, m.radius, m.dist, m.scale});
        });
    }
    // The previous frame's command buffer may still be sampling the cube: a full refresh cycles
    // it (SDL_GPU: overwriting a texture a pending command references is undefined), at its first
    // face only - cycling undefines the whole cube. A partial refresh keeps the other faces.
    bool cycle = (faces & 0x3Fu) == 0x3Fu;
    bool first = true;
    one_sample_pass_ = ctx_.sample_count() != SDL_GPU_SAMPLECOUNT_1;
    if (cube_atlas_) {
        // One pass: face f in the picture's column f % 3, row f / 3, through its own viewport and scissor (the same
        // pixels as a face's own target), then each face copied into its layer.
        SDL_GPUColorTargetInfo ct{};
        ct.clear_color = {opt.clear[0], opt.clear[1], opt.clear[2], 1.0f};
        ct.load_op = SDL_GPU_LOADOP_CLEAR;
        ct.texture = cube_atlas_;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true; // (the last refresh's copies may still read it)
        SDL_GPUDepthStencilTargetInfo dt{};
        dt.texture = cube_atlas_depth_;
        dt.clear_depth = kFarDepth;
        dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
        dt.stencil_store_op = ctx_.stencil() ? dt.store_op : SDL_GPU_STOREOP_DONT_CARE;
        dt.cycle = true;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
        for (int f = 0; f < 6; ++f) {
            if (!(faces & (1u << f))) continue;
            if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1); // (encode starts from it, as at a pass's start)
            const SDL_GPUViewport vp{float((f % 3) * size), float((f / 3) * size), float(size), float(size), 0, 1};
            const SDL_Rect sc{(f % 3) * size, (f / 3) * size, size, size};
            SDL_SetGPUViewport(pass, &vp);
            SDL_SetGPUScissor(pass, &sc);
            encode(cmd, pass, look_at(pos, pos + kDir[f], kUp[f]), proj, pos, items, o, Items::All, &cube_placed_);
        }
        SDL_EndGPURenderPass(pass);
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        for (int f = 0; f < 6; ++f) {
            if (!(faces & (1u << f))) continue;
            SDL_GPUTextureLocation src{}, dst{};
            src.texture = cube_atlas_;
            src.x = u32((f % 3) * size), src.y = u32((f / 3) * size);
            dst.texture = cube_;
            dst.layer = u32(f);
            SDL_CopyGPUTextureToTexture(copy, &src, &dst, u32(size), u32(size), 1, cycle);
            cycle = false;
        }
        SDL_EndGPUCopyPass(copy);
        gpu_timing::mark(cmd, "env cube");
        one_sample_pass_ = false;
        if (!batch_) submit_draws(cmd);
        stats_ = keep;
        return cube_;
    }
    for (int f = 0; f < 6; ++f) {
        if (!(faces & (1u << f))) continue;
        SDL_GPUColorTargetInfo ct{};
        ct.clear_color = {opt.clear[0], opt.clear[1], opt.clear[2], 1.0f};
        ct.load_op = SDL_GPU_LOADOP_CLEAR;
        ct.texture = cube_;
        ct.layer_or_depth_plane = u32(f);
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = cycle;
        SDL_GPUDepthStencilTargetInfo dt{};
        dt.texture = cube_depth_;
        dt.clear_depth = kFarDepth;
        dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.stencil_load_op = ctx_.stencil() ? dt.load_op : SDL_GPU_LOADOP_DONT_CARE; // (the frame alpha's full bit: PipelineKey::stencil)
        dt.stencil_store_op = ctx_.stencil() ? dt.store_op : SDL_GPU_STOREOP_DONT_CARE;
        dt.cycle = first;
        cycle = first = false;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
        if (ctx_.stencil()) SDL_SetGPUStencilReference(pass, 1);
        encode(cmd, pass, look_at(pos, pos + kDir[f], kUp[f]), proj, pos, items, o, Items::All, &cube_placed_);
        SDL_EndGPURenderPass(pass);
    }
    one_sample_pass_ = false;
    gpu_timing::mark(cmd, "env cube");
    if (!batch_) submit_draws(cmd);
    stats_ = keep;
    return cube_;
}

} // namespace gt3r::render
