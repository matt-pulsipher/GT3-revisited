#include "render/cinema_pass.h"

#include "base/log.h"
#include "render/gpu_context.h"
#include "render/gpu_model.h"
#include "render/gpu_timing.h"
#include "render/rt_bvh.h"
#include "render/rt_hw.h"
#include "render/view3d.h"

#include "render/shaders/generated/cinema_autoexp_comp.h"
#include "render/shaders/generated/cinema_aux_frag.h"
#include "render/shaders/generated/cinema_aux_opaque_frag.h"
#include "render/shaders/generated/cinema_aux_glass_frag.h"
#include "render/shaders/generated/cinema_aux_vert.h"
#include "render/shaders/generated/cinema_bilateral_frag.h"
#include "render/shaders/generated/cinema_bloom_down_frag.h"
#include "render/shaders/generated/cinema_bloom_up_frag.h"
#include "render/shaders/generated/cinema_composite_frag.h"
#include "render/shaders/generated/cinema_dof_frag.h"
#include "render/shaders/generated/cinema_emissive_frag.h"
#include "render/shaders/generated/cinema_emissive_vert.h"
#include "render/shaders/generated/cinema_fluid_advect_comp.h"
#include "render/shaders/generated/cinema_fluid_curl_comp.h"
#include "render/shaders/generated/cinema_fluid_div_comp.h"
#include "render/shaders/generated/cinema_fluid_jacobi_comp.h"
#include "render/shaders/generated/cinema_fluid_project_comp.h"
#include "render/shaders/generated/cinema_fluid_vort_comp.h"
#include "render/shaders/generated/cinema_gtao_frag.h"
#include "render/shaders/generated/cinema_half_hdr_frag.h"
#include "render/shaders/generated/cinema_half_prep_frag.h"
#include "render/shaders/generated/cinema_light_cull_comp.h"
#include "render/shaders/generated/cinema_lighting_frag.h"
#include "render/shaders/generated/cinema_lighting_nort_frag.h"
#include "render/shaders/generated/cinema_mblur_comp_frag.h"
#include "render/shaders/generated/cinema_mblur_half_frag.h"
#include "render/shaders/generated/cinema_mblur_tile_frag.h"
#include "render/shaders/generated/cinema_taa_frag.h"
#include "render/shaders/generated/cinema_dlss_mv_frag.h"
#include "render/shaders/generated/cinema_taau_frag.h"
#include "render/shaders/generated/cinema_taau_half_frag.h"
#include "render/shaders/generated/cinema_rcas_half_frag.h"
#include "render/shaders/generated/cinema_bloom_down_half_frag.h"
#include "render/shaders/generated/cinema_bloom_up_half_frag.h"
#include "render/shaders/generated/cinema_mblur_half_half_frag.h"
#include "render/shaders/generated/cinema_mblur_comp_half_frag.h"
#include "render/shaders/generated/cinema_rcas_frag.h"
#include "render/shaders/generated/cinema_part_spawn_comp.h"
#include "render/shaders/generated/cinema_part_step_comp.h"
#include "render/shaders/generated/cinema_quad_vert.h"
#include "render/shaders/generated/cinema_rt_gi_comp.h"
#include "render/shaders/generated/cinema_rt_reflect_comp.h"
#include "render/shaders/generated/cinema_rt_shadow_comp.h"
#include "render/shaders/generated/cinema_rt_shadow_rq_comp.h"
#include "render/shaders/generated/cinema_rt_reflect_rq_comp.h"
#include "render/shaders/generated/cinema_rt_gi_rq_comp.h"
#include "render/shaders/generated/cinema_rt_temporal_comp.h"
#include "render/shaders/generated/cinema_shadow_eval_frag.h"
#include "render/shaders/generated/cinema_shadow_frag.h"
#include "render/shaders/generated/cinema_shadow_vert.h"
#include "render/shaders/generated/cinema_spray_comp_frag.h"
#include "render/shaders/generated/cinema_spray_drop_frag.h"
#include "render/shaders/generated/cinema_spray_frag.h"
#include "render/shaders/generated/cinema_spray_vert.h"
#include "render/shaders/generated/cinema_ssgi_frag.h"
#include "render/shaders/generated/cinema_veil_frag.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gt3r::render {

namespace {

constexpr int kMaxLights = 48;

struct AuxVertUBO {
    Mat4 cur_mvp;
    Mat4 prev_mvp;
    Mat4 mv;
    Mat4 normal_mv;
    float params[4];
};

struct AuxFragUBO {
    float params[4];
    float view_up[4];
    float inv_res[4];
    float mat_diff[4];
};

struct EmissiveVertUBO {
    Mat4 mvp;
    Mat4 model;
    Mat4 normal_mat;
};

struct EmissiveFragUBO {
    float cam_pos[4];
    float emission[4];
    float params[4];
    float cull_info[4]; // x: cull (0=none, +1=back, -1=front), y: textured (0/1), z: alpha_blend (0/1)
};

struct ShadowVertUBO {
    Mat4 light_mvp;
};

struct ShadowFragUBO {
    float params[4];
};

struct ShadowEvalUBO {
    Mat4 inv_view;
    Mat4 csm_vp[2];
    float csm_texel[4];
    float csm_inv_z[4];
    float proj_info[4];
    float sun_dir_world[4];
    float car_shade[6][4];
};

struct HalfPrepUBO {
    float proj_info[4];
    float params[4];
};

// The lighting's slices of depth (LightingUBO::zbins).
constexpr int kZBins = 64;
constexpr float kZBinDepth = 4.0f;

struct LightCullUBO {
    Mat4 view;
    float proj_info[4];
    float tile_info[4];
    float light_pos[kMaxLights][4];
    float light_dir[kMaxLights][4];
};

struct LightingUBO {
    Mat4 inv_view;
    Mat4 proj;
    float sh_info[4];
    float proj_info[4];
    float sun_dir_world[4];
    float sun_dir_view[4];
    float sun_color[4];
    float sky_color[4];
    float horizon_color[4];
    float flags[4];
    float light_pos[kMaxLights][4];
    float light_dir[kMaxLights][4];
    float light_col[kMaxLights][4];
    float car_occ[6][4];
    float src_uv_scale[4];
    float rt_info[4];
    // The lights each slice of depth may hold (cinema_lighting.frag's z bins): slice k, kZBinDepth m deep, in the
    // halves (k & 1) of entry k / 2; the last slice holds everything beyond.
    u32 zbins[kZBins / 2][4];
};

constexpr int kMaxRtLights = 16;

struct RtShadowUBO {
    Mat4 inv_view;
    Mat4 proj;
    float proj_info[4];
    float sun_dir_world[4];
    float flags[4];
    float extra[4];
    float car_shade[6][4];
    float light_pos[kMaxLights][4];
    float light_dir[kMaxLights][4];
    float light_col[kMaxLights][4];
    uint32_t tlas_roots[4]; // x: car_tlas_root, y: shadow_tlas_root (~0u if empty)
};

struct RtReflectUBO {
    Mat4 inv_view;
    Mat4 proj;
    float proj_info[4];
    float sun_dir_world[4];
    float sun_color[4];
    float sky_color[4];
    float horizon_color[4];
    float extra[4];
    float light_pos[kMaxRtLights][4];
    float light_dir[kMaxRtLights][4];
    float light_col[kMaxRtLights][4];
    uint32_t rt_extra[4]; // x: car_tlas_root, y: frame_idx, z: do_sun_shadows, w: reserved
};

struct RtTemporalUBO {
    Mat4 cur_inv_view;
    Mat4 prev_view;
    float size_info[4];
    float proj_info[4];
    float params[4];
};

struct SsgiUBO {
    float proj_info[4];
    float size_info[4];
};

struct GtaoUBO {
    float proj_info[4];
    float size_info[4];
};

struct BilatUBO {
    float dir_step[4];
    float params[4];
};

struct DofUBO {
    float lens[4];
    float size_info[4];
    float texel[4];
    float depth_proj[4];
};

struct MblurTileUBO {
    float params[4];
    float size_info[4];
};

struct MblurUBO {
    float params[4];
    float size_info[4];
    float tile_info[4];
};

struct BloomDownUBO {
    float texel[4];
    float params[4];
};

struct BloomUpUBO {
    float texel[4];
    float rgb_weight[4];
};

struct AutoExpUBO {
    float params[4];
};

struct CompositeUBO {
    float weights[4];
    float params[4];
};

constexpr int kMaxFluidCars = CinemaFluidFrame::kMaxCars;
constexpr int kMaxFluidWheels = CinemaFluidFrame::kMaxWheels;
constexpr int kMaxSprayLights = 16;

struct FluidSimUBO {
    int32_t org[4];
    int32_t prev_org[4];
    float cell_dt[4];
    float counts[4];

    float car_pos_spd[kMaxFluidCars][4];
    float car_vel_int[kMaxFluidCars][4];
    float car_right_hx[kMaxFluidCars][4];
    float car_up_hy[kMaxFluidCars][4];
    float car_fwd_hz[kMaxFluidCars][4];
    float car_meta[kMaxFluidCars][4];

    float w_pos_rad[kMaxFluidWheels][4];
    float w_prev_spd[kMaxFluidWheels][4];
    float w_vel_slip[kMaxFluidWheels][4];
    float w_fwd_int[kMaxFluidWheels][4];
    float w_right_load[kMaxFluidWheels][4];
    float w_col_kind[kMaxFluidWheels][4];
    float w_extra[kMaxFluidWheels][4];
};

struct FluidPassUBO {
    int32_t org[4];
    float cell_dt[4];
};

struct SprayRenderUBO {
    Mat4 view_proj;
    float cam_right[4];
    float cam_up[4];
    float cam_eye[4];
    float sun_dir[4];
    float sun_color[4];
    float sky_color[4];
    float horizon_col[4];
    float light_pos[kMaxSprayLights][4];
    float light_dir[kMaxSprayLights][4];
    float light_col[kMaxSprayLights][4];
};

struct SprayFragUBO {
    float inv_res[4];
    float proj_info[4];
};

// The device's form of a generated shader: SPIR-V (Vulkan) or MSL (Metal; spirv-cross names its entry
// point main0). False when the device takes neither.
template <class Info>
bool pick_code(SDL_GPUDevice* dev, const ShaderCode& code, Info& ci) {
    const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(dev);
    if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
        ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
        ci.code = code.spv;
        ci.code_size = code.spv_size;
        ci.entrypoint = "main";
    } else if ((formats & SDL_GPU_SHADERFORMAT_MSL) && code.msl[0]) {
        ci.format = SDL_GPU_SHADERFORMAT_MSL;
        ci.code = reinterpret_cast<const Uint8*>(code.msl);
        ci.code_size = std::strlen(code.msl);
        ci.entrypoint = "main0";
    } else {
        return false;
    }
    return true;
}

SDL_GPUComputePipeline* make_compute_pipe(SDL_GPUDevice* dev, const ShaderCode& code,
                                          Uint32 samplers, Uint32 ro_tex, Uint32 ro_buf, Uint32 rw_tex,
                                          Uint32 rw_buf, Uint32 ubos, Uint32 tx, Uint32 ty, Uint32 tz) {
    SDL_GPUComputePipelineCreateInfo ci{};
    if (!pick_code(dev, code, ci)) return nullptr;
    ci.num_samplers = samplers;
    ci.num_readonly_storage_textures = ro_tex;
    ci.num_readonly_storage_buffers = ro_buf;
    ci.num_readwrite_storage_textures = rw_tex;
    ci.num_readwrite_storage_buffers = rw_buf;
    ci.num_uniform_buffers = ubos;
    ci.threadcount_x = tx;
    ci.threadcount_y = ty;
    ci.threadcount_z = tz;
    return SDL_CreateGPUComputePipeline(dev, &ci);
}

SDL_GPUShader* make_vertex_ssbo_shader(SDL_GPUDevice* dev, const ShaderCode& code,
                                       Uint32 samplers, Uint32 storage_bufs, Uint32 ubos) {
    SDL_GPUShaderCreateInfo ci{};
    if (!pick_code(dev, code, ci)) return nullptr;
    ci.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    ci.num_samplers = samplers;
    ci.num_storage_buffers = storage_bufs;
    ci.num_uniform_buffers = ubos;
    return SDL_CreateGPUShader(dev, &ci);
}

SDL_GPUTexture* make_tex(SDL_GPUDevice* dev, SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage, int w, int h,
                         SDL_GPUTextureType type = SDL_GPU_TEXTURETYPE_2D, Uint32 layers = 1) {
    SDL_GPUTextureCreateInfo ti{};
    ti.type = type;
    ti.format = fmt;
    ti.usage = usage;
    ti.width = Uint32(std::max(w, 1));
    ti.height = Uint32(std::max(h, 1));
    ti.layer_count_or_depth = layers;
    ti.num_levels = 1;
    ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    return SDL_CreateGPUTexture(dev, &ti);
}

SDL_GPUGraphicsPipeline* make_quad_pipe(SDL_GPUDevice* dev, SDL_GPUShader* vs, SDL_GPUShader* fs,
                                        SDL_GPUTextureFormat fmt, bool additive = false) {
    SDL_GPUColorTargetDescription ct{};
    ct.format = fmt;
    if (additive) {
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    }
    SDL_GPUGraphicsPipelineCreateInfo pi{};
    pi.vertex_shader = vs;
    pi.fragment_shader = fs;
    pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pi.target_info.color_target_descriptions = &ct;
    pi.target_info.num_color_targets = 1;
    return SDL_CreateGPUGraphicsPipeline(dev, &pi);
}

void set_vp(SDL_GPURenderPass* pass, int w, int h) {
    SDL_GPUViewport vp{0, 0, float(w), float(h), 0.0f, 1.0f};
    SDL_Rect sc{0, 0, w, h};
    SDL_SetGPUViewport(pass, &vp);
    SDL_SetGPUScissor(pass, &sc);
}

void extract_planes(const Mat4& vp, float planes[5][4]) {
    auto row = [&](int r, float out[4]) {
        for (int c = 0; c < 4; ++c) out[c] = vp.at(r, c);
    };
    float r0[4], r1[4], r2[4], r3[4];
    row(0, r0), row(1, r1), row(2, r2), row(3, r3);
    auto set = [&](int i, float a, float b, float c, float d) {
        float l = std::sqrt(a * a + b * b + c * c);
        if (l > 0) a /= l, b /= l, c /= l, d /= l;
        planes[i][0] = a, planes[i][1] = b, planes[i][2] = c, planes[i][3] = d;
    };
    set(0, r3[0] + r0[0], r3[1] + r0[1], r3[2] + r0[2], r3[3] + r0[3]);
    set(1, r3[0] - r0[0], r3[1] - r0[1], r3[2] - r0[2], r3[3] - r0[3]);
    set(2, r3[0] + r1[0], r3[1] + r1[1], r3[2] + r1[2], r3[3] + r1[3]);
    set(3, r3[0] - r1[0], r3[1] - r1[1], r3[2] - r1[2], r3[3] - r1[3]);
    set(4, r2[0], r2[1], r2[2], r2[3]); // reversed-Z far plane
}

bool sphere_outside(const float planes[5][4], const Vec3& c, float r) {
    for (int i = 0; i < 5; ++i) {
        if (planes[i][0] * c.x + planes[i][1] * c.y + planes[i][2] * c.z + planes[i][3] < -r) return true;
    }
    return false;
}

bool mat4_is_identity(const Mat4& m) {
    static constexpr float kId[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return std::memcmp(m.m.data(), kId, sizeof(kId)) == 0;
}

float max_scale(const Mat4& m) {
    const float sx = m.m[0] * m.m[0] + m.m[1] * m.m[1] + m.m[2] * m.m[2];
    const float sy = m.m[4] * m.m[4] + m.m[5] * m.m[5] + m.m[6] * m.m[6];
    const float sz = m.m[8] * m.m[8] + m.m[9] * m.m[9] + m.m[10] * m.m[10];
    const float ms = std::max({sx, sy, sz});
    return std::fabs(ms - 1.0f) < 1e-4f ? 1.0f : std::sqrt(ms);
}

// An orthographic projection to depth 0..1: z_view = -zn -> 0, z_view = -zf -> 1.
Mat4 ortho_01(float l, float r, float b, float t, float zn, float zf) {
    Mat4 m;
    m.m.fill(0.0f);
    m.at(0, 0) = 2.0f / (r - l);
    m.at(0, 3) = -(r + l) / (r - l);
    m.at(1, 1) = 2.0f / (t - b);
    m.at(1, 3) = -(t + b) / (t - b);
    m.at(2, 2) = -1.0f / (zf - zn);
    m.at(2, 3) = -zn / (zf - zn);
    m.at(3, 3) = 1.0f;
    return m;
}

float s2l(float c) { return std::pow(std::clamp(c, 0.0f, 1.0f), 2.2f); }

} // namespace

CinemaPass::CinemaPass(GpuContext& ctx) : ctx_(ctx) {}
CinemaPass::~CinemaPass() {
    release_targets();
    release_pipelines();
}

void CinemaPass::release_rt_targets() {
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev) return;
    auto rel = [dev](SDL_GPUTexture*& t) {
        if (t) SDL_ReleaseGPUTexture(dev, t), t = nullptr;
    };
    rel(rt_sh_raw_), rel(rt_sh_tmp_), rel(rt_sh_blur_), rel(rt_light_vis_);
    rel(rt_refl_raw_), rel(rt_refl_tmp_), rel(rt_refl_blur_);
    rel(rt_refl_hist_[0]), rel(rt_refl_hist_[1]);
    rel(rt_ao_raw_), rel(rt_gi_raw_);
    rel(rt_ao_hist_[0]), rel(rt_ao_hist_[1]);
    rel(rt_gi_hist_[0]), rel(rt_gi_hist_[1]);
    rel(rt_prev_dn_);
    rt_w_ = rt_h_ = 0;
    rt_gi_w_ = rt_gi_h_ = 0;
    rt_refl_hist_valid_ = false;
    rt_gi_hist_valid_ = false;
}

void CinemaPass::release_targets() {
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev) return;
    release_rt_targets();
    auto rel = [dev](SDL_GPUTexture*& t) {
        if (t) SDL_ReleaseGPUTexture(dev, t), t = nullptr;
    };
    rel(aux_dn_), rel(aux_vm_), rel(aux_alb_), rel(aux_depth_);
    rel(half_dn_), rel(half_depth_), rel(half_vel_), rel(half_hdr_), rel(light_mask_);
    rel(hdr_a_), rel(hdr_b_);
    rel(ao_raw_), rel(ao_tmp_), rel(ao_blur_);
    rel(dof_src_), rel(dof_coc_tmp_), rel(dof_coc_), rel(dof_out_);
    rel(mblur_tile_), rel(mblur_neigh_), rel(mblur_half_);
    rel(taa_hist_[0]), rel(taa_hist_[1]), rel(hdr_out_[0]), rel(hdr_out_[1]), rel(taa_prev_depth_);
    taa_valid_ = false;
    rel(dlss_mv_), rel(dlss_out_);
    std::fill(dlss_size_, dlss_size_ + 4, 0);
    dlss_valid_ = fsr_valid_ = asr_valid_ = false;
    rel(gi_raw_), rel(gi_tmp_), rel(gi_blur_);
    rel(spray_accum_), rel(spray_reveal_);
    rel(sh_raw_), rel(sh_tmp_), rel(sh_blur_);
    for (int i = 0; i < kCsmCount; ++i) rel(csm_[i]);
    for (int i = 0; i < kBloomMips; ++i) {
        rel(bloom_[i]);
        rel(bloom_up_[i]);
        bloom_w_[i] = bloom_h_[i] = 0;
    }
    w_ = h_ = 0;
}

void CinemaPipelines::release(SDL_GPUDevice* dev) {
    if (!dev) return;
    auto relp = [dev](SDL_GPUGraphicsPipeline*& p) {
        if (p) SDL_ReleaseGPUGraphicsPipeline(dev, p), p = nullptr;
    };
    auto rels = [dev](SDL_GPUShader*& s) {
        if (s) SDL_ReleaseGPUShader(dev, s), s = nullptr;
    };
    auto relc = [&](SDL_GPUComputePipeline*& cp) {
        if (cp) SDL_ReleaseGPUComputePipeline(dev, cp), cp = nullptr;
    };
    relp(pipe_aux_back_), relp(pipe_aux_none_), relp(pipe_aux_front_);
    relp(pipe_aux_opaque_back_), relp(pipe_aux_opaque_none_), relp(pipe_aux_opaque_front_), relp(pipe_emissive_);
    relp(pipe_gbuf_glass_back_), relp(pipe_gbuf_glass_none_), relp(pipe_gbuf_glass_front_), relp(pipe_emissive_scene_);
    relp(pipe_csm_back_), relp(pipe_csm_none_), relp(pipe_shadow_eval_);
    relp(pipe_lighting_), relp(pipe_lighting_nort_), relp(pipe_ssgi_);
    relp(pipe_gtao_), relp(pipe_veil_), relp(pipe_spray_), relp(pipe_spray_drops_), relp(pipe_spray_comp_), relp(pipe_bilat_ao_), relp(pipe_bilat_hdr_), relp(pipe_bilat_rgba16f_);
    relp(pipe_half_prep_), relp(pipe_half_hdr_);
    relp(pipe_dof_), relp(pipe_dof_comp_), relp(pipe_dof_coc_), relp(pipe_mblur_tile_), relp(pipe_mblur_half_), relp(pipe_mblur_comp_), relp(pipe_taa_), relp(pipe_taau_), relp(pipe_rcas_), relp(pipe_dlss_mv_);
    relp(pipe_bloom_down_), relp(pipe_bloom_up_), relp(pipe_composite_), relp(pipe_composite_hdr_);
    relc(pipe_fluid_advect_), relc(pipe_fluid_curl_), relc(pipe_fluid_vort_);
    relc(pipe_fluid_div_), relc(pipe_fluid_jacobi_), relc(pipe_fluid_project_);
    relc(pipe_part_spawn_), relc(pipe_part_step_), relc(pipe_autoexp_), relc(pipe_light_cull_);
    relc(pipe_rt_shadow_), relc(pipe_rt_reflect_), relc(pipe_rt_gi_), relc(pipe_rt_temporal_);
    relc(pipe_rt_shadow_rq_), relc(pipe_rt_reflect_rq_), relc(pipe_rt_gi_rq_);

    rels(vs_quad_), rels(vs_aux_), rels(fs_aux_), rels(fs_aux_opaque_), rels(fs_aux_glass_), rels(vs_emissive_), rels(fs_emissive_), rels(vs_shadow_), rels(fs_shadow_), rels(fs_shadow_eval_);
    rels(fs_lighting_), rels(fs_lighting_nort_), rels(fs_ssgi_), rels(fs_gtao_), rels(fs_veil_), rels(vs_spray_), rels(fs_spray_), rels(fs_spray_drop_), rels(fs_spray_comp_), rels(fs_bilat_);
    rels(fs_half_prep_), rels(fs_half_hdr_);
    rels(fs_dof_), rels(fs_mblur_tile_), rels(fs_mblur_half_), rels(fs_mblur_comp_), rels(fs_taa_), rels(fs_taau_), rels(fs_rcas_), rels(fs_dlss_mv_);
    rels(fs_bloom_down_), rels(fs_bloom_up_), rels(fs_composite_);
}

void CinemaPass::release_pipelines() {
    SDL_GPUDevice* dev = ctx_.device();
    // The shaders and pipelines are the GpuContext's (GpuContext::cinema_pipelines): only forgotten here.
    static_cast<CinemaPipelines&>(*this) = CinemaPipelines{};
    if (!dev) return;
    auto relt = [dev](SDL_GPUTexture*& t) {
        if (t) SDL_ReleaseGPUTexture(dev, t), t = nullptr;
    };
    relt(dummy_cube_), relt(dummy_black_), relt(dummy_u32_), relt(autoexp_tex_);
    relt(fluid_vel_a_), relt(fluid_vel_b_), relt(fluid_curl_), relt(fluid_div_), relt(fluid_pres_a_), relt(fluid_pres_b_);
    if (nearest_clamp_) SDL_ReleaseGPUSampler(dev, nearest_clamp_), nearest_clamp_ = nullptr;
    if (fluid_repeat_) SDL_ReleaseGPUSampler(dev, fluid_repeat_), fluid_repeat_ = nullptr;
    if (part_buf_) SDL_ReleaseGPUBuffer(dev, part_buf_), part_buf_ = nullptr;
    if (part_alive_buf_) SDL_ReleaseGPUBuffer(dev, part_alive_buf_), part_alive_buf_ = nullptr;
    if (part_ind_buf_) SDL_ReleaseGPUBuffer(dev, part_ind_buf_), part_ind_buf_ = nullptr;
    if (part_ind_tb_) SDL_ReleaseGPUTransferBuffer(dev, part_ind_tb_), part_ind_tb_ = nullptr;
    if (rt_scene_) rt_scene_->release(), rt_scene_.reset();
    rt_hw_.reset();
    dummies_valid_ = false;
    autoexp_initialized_ = false;
    fluid_initialized_ = false;
}

bool CinemaPipelines::build(GpuContext& ctx, const std::atomic<bool>& stop) {
    SDL_GPUDevice* dev = ctx.device();
    if (!dev || ctx.gles()) return false;
    const auto fail = [&](const char* what) {
        if (!stop) LOG_WARN("CinemaPass: %s creation failed: %s", what, SDL_GetError());
        release(dev);
        return false;
    };

    vs_quad_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_quad_vert), true, 0, 0);
    vs_aux_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_aux_vert), true, 0, 1);
    fs_aux_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_aux_frag), false, 1, 1);
    fs_aux_opaque_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_aux_opaque_frag), false, 1, 1);
    fs_aux_glass_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_aux_glass_frag), false, 1, 1);
    vs_emissive_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_emissive_vert), true, 0, 1);
    fs_emissive_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_emissive_frag), false, 1, 1);
    vs_shadow_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_shadow_vert), true, 0, 1);
    fs_shadow_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_shadow_frag), false, 1, 1);
    fs_shadow_eval_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_shadow_eval_frag), false, 5, 1);
    fs_lighting_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_lighting_frag), false, 10, 1);
    fs_lighting_nort_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_lighting_nort_frag), false, 10, 1);
    fs_ssgi_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_ssgi_frag), false, 4, 1);
    fs_gtao_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_gtao_frag), false, 2, 1);
    fs_veil_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_veil_frag), false, 2, 1);
    vs_spray_ = make_vertex_ssbo_shader(dev, GT3R_SHADER_CODE(cinema_spray_vert), 0, 2, 1);
    fs_spray_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_spray_frag), false, 1, 1);
    fs_spray_drop_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_spray_drop_frag), false, 1, 1);
    fs_spray_comp_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_spray_comp_frag), false, 2, 1);
    fs_bilat_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_bilateral_frag), false, 2, 1);
    fs_half_prep_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_half_prep_frag), false, 3, 1);
    fs_half_hdr_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_half_hdr_frag), false, 1, 0);
    fs_dof_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_dof_frag), false, 4, 1);
    fs_mblur_tile_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_mblur_tile_frag), false, 1, 1);
    // The passes at the picture's size in half precision where the GPU runs it faster (GpuContext::half_precision_passes).
    const bool half = ctx.half_precision_passes();
    fs_mblur_half_ = ctx.create_shader(half ? GT3R_SHADER_CODE(cinema_mblur_half_half_frag) : GT3R_SHADER_CODE(cinema_mblur_half_frag), false, 6, 1);
    fs_mblur_comp_ = ctx.create_shader(half ? GT3R_SHADER_CODE(cinema_mblur_comp_half_frag) : GT3R_SHADER_CODE(cinema_mblur_comp_frag), false, 3, 1);
    fs_taa_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_taa_frag), false, 4, 1);
    fs_dlss_mv_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_dlss_mv_frag), false, 2, 1);
    fs_taau_ = ctx.create_shader(half ? GT3R_SHADER_CODE(cinema_taau_half_frag) : GT3R_SHADER_CODE(cinema_taau_frag), false, 5, 1);
    fs_rcas_ = ctx.create_shader(half ? GT3R_SHADER_CODE(cinema_rcas_half_frag) : GT3R_SHADER_CODE(cinema_rcas_frag), false, 1, 1);
    fs_bloom_down_ = ctx.create_shader(half ? GT3R_SHADER_CODE(cinema_bloom_down_half_frag) : GT3R_SHADER_CODE(cinema_bloom_down_frag), false, 1, 1);
    fs_bloom_up_ = ctx.create_shader(half ? GT3R_SHADER_CODE(cinema_bloom_up_half_frag) : GT3R_SHADER_CODE(cinema_bloom_up_frag), false, 2, 1);
    fs_composite_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_composite_frag), false, 6, 1);

    if (!vs_quad_ || !vs_aux_ || !fs_aux_ || !fs_aux_opaque_ || !fs_aux_glass_ || !vs_emissive_ || !fs_emissive_ ||
        !vs_shadow_ || !fs_shadow_ || !fs_shadow_eval_ ||
        !fs_lighting_ || !fs_lighting_nort_ || !fs_ssgi_ || !fs_gtao_ || !fs_veil_ || !vs_spray_ || !fs_spray_ || !fs_spray_drop_ ||
        !fs_spray_comp_ || !fs_bilat_ || !fs_half_prep_ || !fs_half_hdr_ || !fs_dof_ || !fs_mblur_tile_ ||
        !fs_mblur_half_ || !fs_mblur_comp_ || !fs_taa_ || !fs_taau_ || !fs_rcas_ || !fs_bloom_down_ || !fs_bloom_up_ ||
        !fs_composite_) {
        return fail("shader");
    }
    if (stop) return fail("pipeline");

    constexpr SDL_GPUTextureFormat kHdr = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    constexpr SDL_GPUTextureFormat kCol = GpuContext::kColorFormat;
    const SDL_GPUTextureUsageFlags rt_chk = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    hdr_rgb_fmt_ = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT, SDL_GPU_TEXTURETYPE_2D, rt_chk)
                       ? SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT
                       : kHdr;
    dn_fmt_ = ctx.gbuf_dn_format(); // (R10G10B10A2 where the device renders to it and samples it: the scene pass's too)
    const SDL_GPUTextureFormat kHdrRgb = hdr_rgb_fmt_;

    // The aux G-buffer pipelines: three targets (normal dn_fmt_, velocity and material RGBA16F, albedo
    // RGBA8) and reversed-Z depth. The opaque variant has no discard, so early depth testing stays on; the
    // alpha variant handles alpha-tested foliage and the own car's clip.
    // `scene`: in the scene's own pass instead (begin_scene_gbuffer), the G-buffer at its targets 1..3 after its picture
    // (left as it is), its depth format.
    auto make_aux_pipe = [&](SDL_GPUCullMode cull, SDL_GPUShader* fs, bool scene = false) {
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = sizeof(scene::Vertex);
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, pos))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, normal))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(scene::Vertex, uv))};
        attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(scene::Vertex, color))};
        SDL_GPUColorTargetDescription all[4]{};
        SDL_GPUColorTargetDescription* cts = scene ? all + 1 : all;
        cts[0].format = dn_fmt_;
        cts[1].format = GpuContext::kGbufVmFormat;
        cts[2].format = GpuContext::kGbufAlbFormat;
        if (scene) {
            all[0].format = GpuContext::kColorFormat;
            all[0].blend_state.enable_color_write_mask = true;
            all[0].blend_state.color_write_mask = 0;
        }
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_aux_;
        pi.fragment_shader = fs;
        pi.vertex_input_state.vertex_buffer_descriptions = &vb;
        pi.vertex_input_state.num_vertex_buffers = 1;
        pi.vertex_input_state.vertex_attributes = attrs;
        pi.vertex_input_state.num_vertex_attributes = 4;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = cull;
        pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.depth_stencil_state.enable_depth_test = true;
        pi.depth_stencil_state.enable_depth_write = true;
        pi.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL; // reversed-Z
        pi.target_info.color_target_descriptions = all;
        pi.target_info.num_color_targets = scene ? 4 : 3;
        pi.target_info.has_depth_stencil_target = true;
        pi.target_info.depth_stencil_format = scene ? ctx.depth_format() : SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        return SDL_CreateGPUGraphicsPipeline(dev, &pi);
    };
    pipe_aux_back_ = make_aux_pipe(SDL_GPU_CULLMODE_BACK, fs_aux_);
    pipe_aux_none_ = make_aux_pipe(SDL_GPU_CULLMODE_NONE, fs_aux_);
    pipe_aux_front_ = make_aux_pipe(SDL_GPU_CULLMODE_FRONT, fs_aux_);
    pipe_aux_opaque_back_ = make_aux_pipe(SDL_GPU_CULLMODE_BACK, fs_aux_opaque_);
    pipe_aux_opaque_none_ = make_aux_pipe(SDL_GPU_CULLMODE_NONE, fs_aux_opaque_);
    pipe_aux_opaque_front_ = make_aux_pipe(SDL_GPU_CULLMODE_FRONT, fs_aux_opaque_);
    if (ctx.gbuffer_shaders() && ctx.depth_sampleable()) {
        pipe_gbuf_glass_back_ = make_aux_pipe(SDL_GPU_CULLMODE_BACK, fs_aux_glass_, true);
        pipe_gbuf_glass_none_ = make_aux_pipe(SDL_GPU_CULLMODE_NONE, fs_aux_glass_, true);
        pipe_gbuf_glass_front_ = make_aux_pipe(SDL_GPU_CULLMODE_FRONT, fs_aux_glass_, true);
    }

    // The cars' emissive pipeline: additive HDR light from emissive car materials, depth-tested against aux_depth_.
    {
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = sizeof(scene::Vertex);
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, pos))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, normal))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(scene::Vertex, uv))};
        attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(scene::Vertex, color))};
        SDL_GPUColorTargetDescription ct{};
        ct.format = kHdrRgb;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_emissive_;
        pi.fragment_shader = fs_emissive_;
        pi.vertex_input_state.vertex_buffer_descriptions = &vb;
        pi.vertex_input_state.num_vertex_buffers = 1;
        pi.vertex_input_state.vertex_attributes = attrs;
        pi.vertex_input_state.num_vertex_attributes = 4;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.depth_stencil_state.enable_depth_test = true;
        pi.depth_stencil_state.enable_depth_write = false;
        pi.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL; // reversed-Z against aux_depth_
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pi.target_info.has_depth_stencil_target = true;
        pi.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        pipe_emissive_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
        if (ctx.depth_format() != SDL_GPU_TEXTUREFORMAT_D32_FLOAT && ctx.gbuffer_shaders() && ctx.depth_sampleable()) {
            pi.target_info.depth_stencil_format = ctx.depth_format(); // (against the scene's own depth: begin_scene_gbuffer)
            pipe_emissive_scene_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
        }
    }

    // The shadow cascades' depth-only pipelines (D32_FLOAT, forward 0..1 depth, slope-scaled bias).
    auto make_csm_pipe = [&](SDL_GPUCullMode cull) {
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = sizeof(scene::Vertex);
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, pos))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, normal))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(scene::Vertex, uv))};
        attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(scene::Vertex, color))};
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_shadow_;
        pi.fragment_shader = fs_shadow_;
        pi.vertex_input_state.vertex_buffer_descriptions = &vb;
        pi.vertex_input_state.num_vertex_buffers = 1;
        pi.vertex_input_state.vertex_attributes = attrs;
        pi.vertex_input_state.num_vertex_attributes = 4;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = cull;
        pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.rasterizer_state.enable_depth_bias = true;
        pi.rasterizer_state.depth_bias_constant_factor = 1.25f;
        pi.rasterizer_state.depth_bias_slope_factor = 2.0f;
        pi.depth_stencil_state.enable_depth_test = true;
        pi.depth_stencil_state.enable_depth_write = true;
        pi.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        pi.target_info.num_color_targets = 0;
        pi.target_info.has_depth_stencil_target = true;
        pi.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        return SDL_CreateGPUGraphicsPipeline(dev, &pi);
    };
    pipe_csm_back_ = make_csm_pipe(SDL_GPU_CULLMODE_BACK);
    pipe_csm_none_ = make_csm_pipe(SDL_GPU_CULLMODE_NONE);

    // The veil pipeline: translucent smoke, dust and spray blend ao_blur_ toward 1 (no occlusion) where they
    // cover opaque scenery.
    {
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = sizeof(scene::Vertex);
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, pos))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, normal))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(scene::Vertex, uv))};
        attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(scene::Vertex, color))};
        SDL_GPUColorTargetDescription ct{};
        ct.format = kCol;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_aux_;
        pi.fragment_shader = fs_veil_;
        pi.vertex_input_state.vertex_buffer_descriptions = &vb;
        pi.vertex_input_state.num_vertex_buffers = 1;
        pi.vertex_input_state.vertex_attributes = attrs;
        pi.vertex_input_state.num_vertex_attributes = 4;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pipe_veil_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }

    // tier4 (volumetric spray): the spray particles' pipelines.
    {
        // Weighted blended OIT for the mist: two targets; the vertex shader reads the particles from the
        // storage buffer (no vertex buffers).
        SDL_GPUColorTargetDescription cts[2]{};
        // Target 0 (RGBA16F): weighted HDR radiance (rgb) and weight (a), summed
        cts[0].format = kHdr;
        cts[0].blend_state.enable_blend = true;
        cts[0].blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        cts[0].blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        // Target 1 (RGBA8): transmittance T = prod(1 - alpha)
        cts[1].format = kCol;
        cts[1].blend_state.enable_blend = true;
        cts[1].blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        cts[1].blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        cts[1].blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        cts[1].blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        cts[1].blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        cts[1].blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_spray_;
        pi.fragment_shader = fs_spray_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.target_info.color_target_descriptions = cts;
        pi.target_info.num_color_targets = 2;
        pipe_spray_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }
    {
        // Droplets, gravel and snowflakes: small streaks alpha-blended straight onto the full-resolution HDR target.
        SDL_GPUColorTargetDescription ct{};
        ct.format = kHdrRgb;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_spray_;
        pi.fragment_shader = fs_spray_drop_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pipe_spray_drops_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }
    {
        // The OIT composite onto cur_hdr by blending: dst.rgb = src.rgb + dst.rgb * src.a, where src.a = T.
        SDL_GPUColorTargetDescription ct{};
        ct.format = kHdrRgb;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_quad_;
        pi.fragment_shader = fs_spray_comp_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pipe_spray_comp_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }

    // Compute pipelines: the Navier-Stokes solver on the 3D fluid grid, the particle spawn and step, auto
    // exposure and light culling.
    pipe_fluid_advect_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_fluid_advect_comp), 1, 0, 0, 1, 0, 1, 8, 8, 8);
    pipe_fluid_curl_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_fluid_curl_comp), 0, 1, 0, 1, 0, 1, 8, 8, 8);
    pipe_fluid_vort_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_fluid_vort_comp), 0, 2, 0, 1, 0, 1, 8, 8, 8);
    pipe_fluid_div_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_fluid_div_comp), 0, 1, 0, 1, 0, 1, 8, 8, 8);
    pipe_fluid_jacobi_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_fluid_jacobi_comp), 0, 3, 0, 1, 0, 1, 8, 8, 8);
    pipe_fluid_project_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_fluid_project_comp), 0, 2, 0, 1, 0, 1, 8, 8, 8);
    pipe_part_spawn_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_part_spawn_comp), 0, 0, 0, 0, 1, 1, 256, 1, 1);
    pipe_part_step_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_part_step_comp), 1, 0, 0, 0, 3, 1, 256, 1, 1);
    pipe_autoexp_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_autoexp_comp), 1, 0, 0, 1, 0, 1, 16, 16, 1);
    pipe_light_cull_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_light_cull_comp), 1, 0, 0, 1, 0, 1, 16, 16, 1);
    pipe_rt_shadow_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_shadow_comp), 4, 0, 4, 2, 0, 1, 8, 8, 1);
    pipe_rt_reflect_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_reflect_comp), 4, 0, 4, 1, 0, 1, 8, 8, 1);
    pipe_rt_gi_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_gi_comp), 4, 0, 4, 2, 0, 1, 8, 8, 1);
    pipe_rt_temporal_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_temporal_comp), 7, 0, 0, 2, 0, 1, 8, 8, 1);
    // On the GPU's ray tracing hardware (render/rt_hw.h): the same bindings and a second uniform slot (rt_query.glsl).
    // None made, or one failing: the compute traversal traces, as everywhere else.
    if (rt_hw::available()) {
        pipe_rt_shadow_rq_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_shadow_rq_comp), 4, 0, 4, 2, 0, 2, 8, 8, 1);
        pipe_rt_reflect_rq_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_reflect_rq_comp), 4, 0, 4, 1, 0, 2, 8, 8, 1);
        pipe_rt_gi_rq_ = make_compute_pipe(dev, GT3R_SHADER_CODE(cinema_rt_gi_rq_comp), 4, 0, 4, 2, 0, 2, 8, 8, 1);
        if (!pipe_rt_shadow_rq_ || !pipe_rt_reflect_rq_ || !pipe_rt_gi_rq_) {
            LOG_WARN("CinemaPass: ray query pipelines failed (%s); the compute traversal traces", SDL_GetError());
            if (pipe_rt_shadow_rq_) SDL_ReleaseGPUComputePipeline(dev, pipe_rt_shadow_rq_), pipe_rt_shadow_rq_ = nullptr;
            if (pipe_rt_reflect_rq_) SDL_ReleaseGPUComputePipeline(dev, pipe_rt_reflect_rq_), pipe_rt_reflect_rq_ = nullptr;
            if (pipe_rt_gi_rq_) SDL_ReleaseGPUComputePipeline(dev, pipe_rt_gi_rq_), pipe_rt_gi_rq_ = nullptr;
        }
    }
    if (stop) return fail("pipeline");

    // Full-screen HDR and post-processing pipelines.
    {
        SDL_GPUColorTargetDescription cts[3]{};
        cts[0].format = kHdr;
        cts[1].format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
        cts[2].format = SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_quad_;
        pi.fragment_shader = fs_half_prep_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.target_info.color_target_descriptions = cts;
        pi.target_info.num_color_targets = 3;
        pipe_half_prep_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }
    pipe_half_hdr_ = make_quad_pipe(dev, vs_quad_, fs_half_hdr_, kHdrRgb);
    pipe_shadow_eval_ = make_quad_pipe(dev, vs_quad_, fs_shadow_eval_, kCol);
    pipe_lighting_ = make_quad_pipe(dev, vs_quad_, fs_lighting_, kHdrRgb);
    pipe_lighting_nort_ = make_quad_pipe(dev, vs_quad_, fs_lighting_nort_, kHdrRgb);
    pipe_ssgi_ = make_quad_pipe(dev, vs_quad_, fs_ssgi_, kHdrRgb);
    pipe_gtao_ = make_quad_pipe(dev, vs_quad_, fs_gtao_, kCol);
    pipe_bilat_ao_ = make_quad_pipe(dev, vs_quad_, fs_bilat_, kCol);
    pipe_bilat_hdr_ = make_quad_pipe(dev, vs_quad_, fs_bilat_, kHdrRgb);
    pipe_bilat_rgba16f_ = make_quad_pipe(dev, vs_quad_, fs_bilat_, kHdr);
    pipe_dof_ = make_quad_pipe(dev, vs_quad_, fs_dof_, kHdr);
    {
        // Depth of field's composite: alpha-blended onto cur_hdr, so in-focus pixels (alpha 0) keep the scene and
        // no full-resolution copy is needed.
        SDL_GPUColorTargetDescription ct{};
        ct.format = kHdrRgb;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_quad_;
        pi.fragment_shader = fs_dof_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pipe_dof_comp_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }
    pipe_dof_coc_ = make_quad_pipe(dev, vs_quad_, fs_dof_, SDL_GPU_TEXTUREFORMAT_R16_FLOAT);
    pipe_mblur_tile_ = make_quad_pipe(dev, vs_quad_, fs_mblur_tile_, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT);
    pipe_mblur_half_ = make_quad_pipe(dev, vs_quad_, fs_mblur_half_, kHdr);
    {
        // Motion blur's composite: alpha-blended onto cur_hdr like the depth of field's, so what does not blur is
        // neither read nor written and no full-resolution copy is needed.
        SDL_GPUColorTargetDescription ct{};
        ct.format = kHdrRgb;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_quad_;
        pi.fragment_shader = fs_mblur_comp_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pipe_mblur_comp_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }
    pipe_rcas_ = make_quad_pipe(dev, vs_quad_, fs_rcas_, kHdrRgb);
    { // two targets: the picture and the history
        SDL_GPUColorTargetDescription cts[2]{};
        cts[0].format = kHdrRgb, cts[1].format = kHdr;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs_quad_, pi.fragment_shader = fs_taa_;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.target_info.color_target_descriptions = cts;
        pi.target_info.num_color_targets = 2;
        pipe_taa_ = SDL_CreateGPUGraphicsPipeline(dev, &pi);
        pi.fragment_shader = fs_taau_;
        // (Its half-precision build writes the history alone: encode_upscale.)
        pipe_taau_ = ctx.half_precision_passes() ? make_quad_pipe(dev, vs_quad_, fs_taau_, kHdr, false)
                                                 : SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }
    if (fs_dlss_mv_) pipe_dlss_mv_ = make_quad_pipe(dev, vs_quad_, fs_dlss_mv_, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, false);
    pipe_bloom_down_ = make_quad_pipe(dev, vs_quad_, fs_bloom_down_, kHdrRgb);
    pipe_bloom_up_ = make_quad_pipe(dev, vs_quad_, fs_bloom_up_, kHdrRgb, false); // no blend: the shader mixes the mips
    pipe_composite_ = make_quad_pipe(dev, vs_quad_, fs_composite_, kCol);
    if (ctx.hdr_output() || ctx.hdr_probe() > 1) pipe_composite_hdr_ = make_quad_pipe(dev, vs_quad_, fs_composite_, GpuContext::kHdrFormat);

    if (stop || !pipe_aux_back_ || !pipe_aux_none_ || !pipe_aux_front_ || !pipe_aux_opaque_back_ || !pipe_aux_opaque_none_ ||
        !pipe_aux_opaque_front_ || !pipe_emissive_ || !pipe_csm_back_ || !pipe_csm_none_ ||
        !pipe_half_prep_ || !pipe_half_hdr_ || !pipe_light_cull_ ||
        !pipe_shadow_eval_ || !pipe_lighting_ || !pipe_lighting_nort_ || !pipe_ssgi_ || !pipe_gtao_ || !pipe_veil_ || !pipe_spray_ ||
        !pipe_spray_drops_ || !pipe_spray_comp_ || !pipe_bilat_ao_ || !pipe_bilat_hdr_ || !pipe_bilat_rgba16f_ || !pipe_dof_ ||
        !pipe_dof_comp_ || !pipe_dof_coc_ || !pipe_mblur_tile_ || !pipe_mblur_half_ || !pipe_mblur_comp_ || !pipe_taa_ || !pipe_taau_ ||
        !pipe_rcas_ || !pipe_bloom_down_ || !pipe_bloom_up_ ||
        !pipe_composite_ || !pipe_autoexp_ ||
        !pipe_fluid_advect_ || !pipe_fluid_curl_ || !pipe_fluid_vort_ || !pipe_fluid_div_ || !pipe_fluid_jacobi_ ||
        !pipe_fluid_project_ || !pipe_part_spawn_ || !pipe_part_step_ ||
        !pipe_rt_shadow_ || !pipe_rt_reflect_ || !pipe_rt_gi_ || !pipe_rt_temporal_)
        return fail("pipeline");
    return true;
}

bool CinemaPass::ensure_pipelines() {
    if (pipe_composite_) return true;
    const CinemaPipelines* shared = ctx_.cinema_pipelines();
    if (!shared) return false;
    SDL_GPUDevice* dev = ctx_.device();
    constexpr SDL_GPUTextureFormat kHdr = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    constexpr SDL_GPUTextureFormat kCol = GpuContext::kColorFormat;

    // The fluid grid's 3D textures (kFluidNx x kFluidNy x kFluidNz, wrapping) and the particle buffers.
    {
        const SDL_GPUTextureUsageFlags u3d = SDL_GPU_TEXTUREUSAGE_SAMPLER |
                                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ |
                                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
        auto make_3d = [&](SDL_GPUTextureFormat fmt) {
            SDL_GPUTextureCreateInfo ti{};
            ti.type = SDL_GPU_TEXTURETYPE_3D;
            ti.format = fmt;
            ti.usage = u3d;
            ti.width = kFluidNx;
            ti.height = kFluidNy;
            ti.layer_count_or_depth = kFluidNz;
            ti.num_levels = 1;
            ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
            return SDL_CreateGPUTexture(dev, &ti);
        };
        fluid_vel_a_ = make_3d(SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT);
        fluid_vel_b_ = make_3d(SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT);
        fluid_curl_ = make_3d(SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT);
        fluid_div_ = make_3d(SDL_GPU_TEXTUREFORMAT_R32_FLOAT);
        fluid_pres_a_ = make_3d(SDL_GPU_TEXTUREFORMAT_R32_FLOAT);
        fluid_pres_b_ = make_3d(SDL_GPU_TEXTUREFORMAT_R32_FLOAT);

        SDL_GPUSamplerCreateInfo r3d{};
        r3d.min_filter = SDL_GPU_FILTER_LINEAR;
        r3d.mag_filter = SDL_GPU_FILTER_LINEAR;
        r3d.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        r3d.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        r3d.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        r3d.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        fluid_repeat_ = SDL_CreateGPUSampler(dev, &r3d);

        SDL_GPUBufferCreateInfo pbi{};
        pbi.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ |
                    SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE |
                    SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        pbi.size = kMaxGpuParticles * 64u; // 64 bytes a particle: 8 MiB
        part_buf_ = SDL_CreateGPUBuffer(dev, &pbi);

        SDL_GPUBufferCreateInfo abi{};
        abi.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        abi.size = kMaxGpuParticles * 2u * sizeof(uint32_t); // the live mist and drop indices, compacted
        part_alive_buf_ = SDL_CreateGPUBuffer(dev, &abi);

        SDL_GPUBufferCreateInfo ibi{};
        ibi.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE |
                    SDL_GPU_BUFFERUSAGE_INDIRECT;
        ibi.size = 32u; // 2 x SDL_GPUIndirectDrawCommand
        part_ind_buf_ = SDL_CreateGPUBuffer(dev, &ibi);

        SDL_GPUTransferBufferCreateInfo tbi{};
        tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tbi.size = 32u;
        part_ind_tb_ = SDL_CreateGPUTransferBuffer(dev, &tbi);
        if (part_ind_tb_) {
            if (auto* ptr = static_cast<uint32_t*>(SDL_MapGPUTransferBuffer(dev, part_ind_tb_, false))) {
                const uint32_t init_cmds[8] = {6u, 0u, 0u, 0u, 6u, 0u, 0u, 0u};
                std::memcpy(ptr, init_cmds, sizeof(init_cmds));
                SDL_UnmapGPUTransferBuffer(dev, part_ind_tb_);
            }
        }
    }

    // Placeholder textures, the 1x1 auto-exposure state kept between frames, and a nearest clamped sampler.
    const SDL_GPUTextureUsageFlags rt = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    const SDL_GPUTextureUsageFlags ae_usage = SDL_GPU_TEXTUREUSAGE_SAMPLER |
                                              SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ |
                                              SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
    dummy_cube_ = make_tex(dev, kCol, rt, 1, 1, SDL_GPU_TEXTURETYPE_CUBE, 6);
    dummy_black_ = make_tex(dev, kHdr, rt, 1, 1);
    dummy_u32_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R32G32_UINT,
                          SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE, 1, 1);
    autoexp_tex_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT, ae_usage, 1, 1);
    {
        SDL_GPUSamplerCreateInfo si{};
        si.min_filter = SDL_GPU_FILTER_NEAREST;
        si.mag_filter = SDL_GPU_FILTER_NEAREST;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        si.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        nearest_clamp_ = SDL_CreateGPUSampler(dev, &si);
    }

    if (!dummy_cube_ || !dummy_black_ || !dummy_u32_ || !autoexp_tex_ || !nearest_clamp_ || !fluid_vel_a_ ||
        !fluid_vel_b_ || !fluid_curl_ || !fluid_div_ || !fluid_pres_a_ || !fluid_pres_b_ || !fluid_repeat_ || !part_buf_) {
        LOG_WARN("CinemaPass: texture or buffer creation failed: %s", SDL_GetError());
        release_pipelines();
        return false;
    }
    static_cast<CinemaPipelines&>(*this) = *shared;
    return true;
}

bool CinemaPass::ensure_dlss_targets(int in_w, int in_h, int out_w, int out_h, bool storage) {
    SDL_GPUDevice* dev = ctx_.device();
    const SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER |
                                           (storage ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE : 0);
    dlss_ok_ = dev && SDL_GPUTextureSupportsFormat(dev, hdr_rgb_fmt_, SDL_GPU_TEXTURETYPE_2D, usage);
    if (!dlss_ok_) return false;
    const int size[4] = {in_w, in_h, out_w, out_h};
    if (!std::equal(size, size + 4, dlss_size_) || (storage && !dlss_storage_)) {
        if (dlss_mv_) SDL_ReleaseGPUTexture(dev, dlss_mv_), dlss_mv_ = nullptr;
        if (dlss_out_) SDL_ReleaseGPUTexture(dev, dlss_out_), dlss_out_ = nullptr;
        std::copy(size, size + 4, dlss_size_);
    }
    const SDL_GPUTextureUsageFlags rt = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (!dlss_mv_) dlss_mv_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, in_w, in_h), dlss_valid_ = false;
    if (!dlss_out_) dlss_out_ = make_tex(dev, hdr_rgb_fmt_, usage, out_w, out_h), dlss_valid_ = false, dlss_storage_ = storage;
    return dlss_mv_ && dlss_out_;
}

bool CinemaPass::encode_upscaler_motion(SDL_GPUCommandBuffer* cmd, int in_w, int in_h, int out_w, int out_h,
                                        const Mat4& reproject, bool storage) {
    if (!pipe_dlss_mv_ || !aux_vm_ || !depth_src_ || !ensure_dlss_targets(in_w, in_h, out_w, out_h, storage)) return false;
    SDL_GPUColorTargetInfo ct{};
    ct.texture = dlss_mv_;
    ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
    ct.store_op = SDL_GPU_STOREOP_STORE;
    ct.cycle = true;
    SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
    set_vp(p, in_w, in_h);
    SDL_BindGPUGraphicsPipeline(p, pipe_dlss_mv_);
    const SDL_GPUTextureSamplerBinding tbs[2]{{aux_vm_, nearest_clamp_}, {depth_src_, nearest_clamp_}};
    SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);
    struct {
        Mat4 reproject;
        float params[4];
    } u;
    u.reproject = reproject;
    u.params[0] = jitter_uv_[0], u.params[1] = jitter_uv_[1], u.params[2] = u.params[3] = 0.0f;
    SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
    SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
    SDL_EndGPURenderPass(p);
    return true;
}

bool CinemaPass::encode_dlss(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* color, int in_w, int in_h, int out_w, int out_h,
                             dlss::Mode mode, const Mat4& view, const Mat4& still_proj, const Vec3& eye, const Mat4& reproject,
                             bool reset) {
    if (!encode_upscaler_motion(cmd, in_w, in_h, out_w, out_h, reproject)) return false;
    dlss::Input in;
    in.color = color, in.depth = depth_src_, in.motion = dlss_mv_;
    in.in_w = in_w, in.in_h = in_h, in.out_w = out_w, in.out_h = out_h;
    in.jitter_px[0] = jitter_uv_[0] * float(in_w), in.jitter_px[1] = jitter_uv_[1] * float(in_h);
    in.reset = reset;
    in.mode = in_w == out_w && in_h == out_h ? dlss::Mode::Dlaa : mode;
    in.view = view, in.proj = still_proj, in.eye = eye;
    in.clip_to_prev_clip = reproject;
    in.fov_y = 2.0f * std::atan(1.0f / std::max(std::abs(still_proj.at(1, 1)), 1e-6f));
    return dlss::evaluate(cmd, in, dlss_out_);
}

bool CinemaPass::encode_fsr(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* color, int in_w, int in_h, int out_w, int out_h,
                            const Mat4& still_proj, const Mat4& reproject, bool reset, float frame_dt) {
    if (!encode_upscaler_motion(cmd, in_w, in_h, out_w, out_h, reproject)) return false;
    fsr::Input in;
    in.color = color, in.depth = depth_src_, in.motion = dlss_mv_;
    in.in_w = in_w, in.in_h = in_h, in.out_w = out_w, in.out_h = out_h;
    in.jitter_px[0] = jitter_uv_[0] * float(in_w), in.jitter_px[1] = jitter_uv_[1] * float(in_h);
    in.reset = reset;
    in.proj = still_proj;
    in.frame_dt = frame_dt;
    return fsr::evaluate(cmd, in, dlss_out_);
}

bool CinemaPass::encode_asr(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* color, int in_w, int in_h, int out_w, int out_h,
                            const Mat4& still_proj, const Mat4& reproject, bool reset, float frame_dt, asr::Preset preset) {
    if (!encode_upscaler_motion(cmd, in_w, in_h, out_w, out_h, reproject, false)) return false;
    asr::Input in;
    in.color = color, in.depth = depth_src_, in.motion = dlss_mv_;
    in.in_w = in_w, in.in_h = in_h, in.out_w = out_w, in.out_h = out_h;
    in.jitter_px[0] = jitter_uv_[0] * float(in_w), in.jitter_px[1] = jitter_uv_[1] * float(in_h);
    in.reset = reset;
    in.proj = still_proj;
    in.frame_dt = frame_dt;
    in.preset = preset;
    return asr::evaluate(cmd, in, dlss_out_);
}

bool CinemaPass::ensure_targets(int pw, int ph, bool need_aux, bool need_csm, bool need_ao, bool need_dof,
                                bool need_mblur, bool need_tier3, bool need_fluid, bool need_bloom, int rt_mode, bool need_taa,
                                int out_w, int out_h) {
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev) return false;
    if (pw != w_ || ph != h_ || out_w != out_w_ || out_h != out_h_) {
        release_targets();
        w_ = pw, h_ = ph, out_w_ = out_w, out_h_ = out_h;
        has_prev_ = false;
    }

    const int hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
    // The passes after the temporal anti-aliasing (the depth of field, the bloom) at the picture's own size.
    const bool rebuilt = out_w != pw || out_h != ph;
    const int ohw = std::max(out_w / 2, 1), ohh = std::max(out_h / 2, 1);
    const SDL_GPUTextureUsageFlags rt = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    constexpr SDL_GPUTextureFormat kHdr = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    const SDL_GPUTextureFormat kHdrRgb = hdr_rgb_fmt_;
    constexpr SDL_GPUTextureFormat kCol = GpuContext::kColorFormat;

    if (!hdr_a_) hdr_a_ = make_tex(dev, kHdrRgb, rt, pw, ph);
    if (!hdr_b_) hdr_b_ = make_tex(dev, kHdrRgb, rt, pw, ph);

    if (need_aux) {
        const SDL_GPUTextureUsageFlags du = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (!aux_dn_) aux_dn_ = make_tex(dev, dn_fmt_, rt, pw, ph);
        if (!aux_vm_) aux_vm_ = make_tex(dev, GpuContext::kGbufVmFormat, rt, pw, ph);
        if (!aux_alb_) aux_alb_ = make_tex(dev, GpuContext::kGbufAlbFormat, rt, pw, ph);
        if (!aux_depth_ && !scene_gbuf_) aux_depth_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, du, pw, ph);
        if (!half_dn_) half_dn_ = make_tex(dev, kHdr, rt, hw, hh);
        if (!half_depth_) half_depth_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R32_FLOAT, rt, hw, hh);
        if (!half_vel_) half_vel_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, hw, hh);
    }
    if (need_csm) {
        const SDL_GPUTextureUsageFlags du = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        for (int i = 0; i < kCsmCount; ++i) {
            if (!csm_[i]) csm_[i] = make_tex(dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, du, kCsmRes[i], kCsmRes[i]);
        }
        if (!sh_raw_) sh_raw_ = make_tex(dev, kCol, rt, hw, hh);
        if (!sh_tmp_) sh_tmp_ = make_tex(dev, kCol, rt, hw, hh);
        if (!sh_blur_) sh_blur_ = make_tex(dev, kCol, rt, hw, hh);
    }
    if (need_ao) {
        if (!ao_raw_) ao_raw_ = make_tex(dev, kCol, rt, hw, hh);
        if (!ao_tmp_) ao_tmp_ = make_tex(dev, kCol, rt, hw, hh);
        if (!ao_blur_) ao_blur_ = make_tex(dev, kCol, rt, hw, hh);
    }
    if (need_dof) {
        if (!dof_src_) dof_src_ = make_tex(dev, kHdr, rt, ohw, ohh);
        if (!dof_coc_tmp_) dof_coc_tmp_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16_FLOAT, rt, ohw, ohh);
        if (!dof_coc_) dof_coc_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16_FLOAT, rt, ohw, ohh);
        if (!dof_out_) dof_out_ = make_tex(dev, kHdr, rt, ohw, ohh);
    }
    if (need_mblur) {
        const int tw = std::max((pw + 15) / 16, 1);
        const int th = std::max((ph + 15) / 16, 1);
        if (!mblur_half_) mblur_half_ = make_tex(dev, kHdr, rt, ohw, ohh); // (the gather at half the picture's size)
        if (!mblur_tile_) mblur_tile_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, tw, th);
        if (!mblur_neigh_) mblur_neigh_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, tw, th);
    }
    if (need_taa) {
        for (SDL_GPUTexture*& t : taa_hist_)
            if (!t) t = make_tex(dev, kHdr, rt, out_w, out_h), taa_valid_ = false;
        if (rebuilt) {
            for (SDL_GPUTexture*& t : hdr_out_)
                if (!t && !(t = make_tex(dev, kHdrRgb, rt, out_w, out_h))) return false;
            if (!taa_prev_depth_ && !(taa_prev_depth_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R32_FLOAT, rt, hw, hh))) return false;
        }
    } else {
        taa_valid_ = false;
    }
    if (need_tier3) {
        if (!half_hdr_) half_hdr_ = make_tex(dev, kHdrRgb, rt, hw, hh);
        if (!gi_raw_) gi_raw_ = make_tex(dev, kHdrRgb, rt, hw, hh);
        if (!gi_tmp_) gi_tmp_ = make_tex(dev, kHdrRgb, rt, hw, hh);
        if (!gi_blur_) gi_blur_ = make_tex(dev, kHdrRgb, rt, hw, hh);
        const int ltw = std::max((pw + 31) / 32, 1);
        const int lth = std::max((ph + 31) / 32, 1);
        if (!light_mask_)
            light_mask_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R32G32_UINT,
                                   SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE, ltw, lth);
    }
    if (need_fluid) {
        // The mist and dust OIT targets: half resolution, at most 720 lines tall (the puffs are soft); the
        // droplets draw at full resolution.
        const float sc = (hh > 720) ? (720.0f / float(hh)) : 1.0f;
        spray_w_ = std::max(int(std::lround(float(hw) * sc)), 1);
        spray_h_ = std::max(int(std::lround(float(hh) * sc)), 1);
        if (!spray_accum_) spray_accum_ = make_tex(dev, kHdr, rt, spray_w_, spray_h_);
        if (!spray_reveal_) spray_reveal_ = make_tex(dev, kCol, rt, spray_w_, spray_h_);
    }
    if (need_bloom) {
        int bw = ohw, bh = ohh;
        for (int i = 0; i < kBloomMips; ++i) {
            bloom_w_[i] = bw, bloom_h_[i] = bh;
            if (!bloom_[i]) bloom_[i] = make_tex(dev, kHdrRgb, rt, bw, bh);
            if (!bloom_up_[i]) bloom_up_[i] = make_tex(dev, kHdrRgb, rt, bw, bh);
            bw = std::max(bw / 2, 1), bh = std::max(bh / 2, 1);
        }
    }
    if (rt_mode > 0) {
        // Cap RT compute trace resolution so 4K/8K supersampling (render_scale 2.0) keeps 60-120 FPS;
        // bilateral upsampling onto the full-res G-buffer keeps car edges and paint lines razor-sharp.
        const int base_w = (rt_mode >= 3) ? pw : hw;
        const int base_h = (rt_mode >= 3) ? ph : hh;
        const int max_rt_w = (rt_mode >= 3) ? 2880 : 1600;
        const int max_rt_h = (rt_mode >= 3) ? 1200 : 720;
        float rt_sc = 1.0f;
        if (base_h > max_rt_h) rt_sc = std::min(rt_sc, float(max_rt_h) / float(base_h));
        if (base_w > max_rt_w) rt_sc = std::min(rt_sc, float(max_rt_w) / float(base_w));
        const int want_rt_w = std::max(int(std::lround(float(base_w) * rt_sc)), 1);
        const int want_rt_h = std::max(int(std::lround(float(base_h) * rt_sc)), 1);

        float gi_sc = 1.0f;
        if (hh > 540) gi_sc = std::min(gi_sc, 540.0f / float(hh));
        if (hw > 1280) gi_sc = std::min(gi_sc, 1280.0f / float(hw));
        const int want_gi_w = std::max(int(std::lround(float(hw) * gi_sc)), 1);
        const int want_gi_h = std::max(int(std::lround(float(hh) * gi_sc)), 1);

        if (rt_w_ != want_rt_w || rt_h_ != want_rt_h || rt_gi_w_ != want_gi_w || rt_gi_h_ != want_gi_h) {
            release_rt_targets();
            rt_w_ = want_rt_w;
            rt_h_ = want_rt_h;
            rt_gi_w_ = want_gi_w;
            rt_gi_h_ = want_gi_h;
        }
        const SDL_GPUTextureUsageFlags cs_w = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
        if (!rt_sh_raw_) rt_sh_raw_ = make_tex(dev, kCol, cs_w, rt_w_, rt_h_);
        if (!rt_sh_tmp_) rt_sh_tmp_ = make_tex(dev, kCol, rt, rt_w_, rt_h_);
        if (!rt_sh_blur_) rt_sh_blur_ = make_tex(dev, kCol, rt, rt_w_, rt_h_);
        if (!rt_light_vis_) rt_light_vis_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R32G32_UINT, cs_w, rt_w_, rt_h_);
        if (rt_mode >= 2) {
            if (!rt_refl_raw_) rt_refl_raw_ = make_tex(dev, kHdr, cs_w, rt_w_, rt_h_);
            if (!rt_refl_tmp_) rt_refl_tmp_ = make_tex(dev, kHdr, rt | cs_w, rt_w_, rt_h_);
            if (!rt_refl_blur_) rt_refl_blur_ = make_tex(dev, kHdr, rt, rt_w_, rt_h_);
            if (!rt_refl_hist_[0]) rt_refl_hist_[0] = make_tex(dev, kHdr, cs_w, rt_w_, rt_h_);
            if (!rt_refl_hist_[1]) rt_refl_hist_[1] = make_tex(dev, kHdr, cs_w, rt_w_, rt_h_);
            if (!rt_prev_dn_) rt_prev_dn_ = make_tex(dev, kHdr, rt, hw, hh);
        }
        if (rt_mode >= 3) {
            if (!rt_ao_raw_) rt_ao_raw_ = make_tex(dev, kCol, cs_w, rt_gi_w_, rt_gi_h_);
            if (!rt_gi_raw_) rt_gi_raw_ = make_tex(dev, kHdr, cs_w, rt_gi_w_, rt_gi_h_);
            if (!rt_ao_hist_[0]) rt_ao_hist_[0] = make_tex(dev, kHdr, cs_w, rt_gi_w_, rt_gi_h_);
            if (!rt_ao_hist_[1]) rt_ao_hist_[1] = make_tex(dev, kHdr, cs_w, rt_gi_w_, rt_gi_h_);
            if (!rt_gi_hist_[0]) rt_gi_hist_[0] = make_tex(dev, kHdr, cs_w, rt_gi_w_, rt_gi_h_);
            if (!rt_gi_hist_[1]) rt_gi_hist_[1] = make_tex(dev, kHdr, cs_w, rt_gi_w_, rt_gi_h_);
        }
    }
    return hdr_a_ && hdr_b_;
}

void CinemaPass::encode_aux(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                            std::span<const DrawItem> items, const DrawOptions& opt, bool has_prev_vp, const Mat4& prev_vp) {
    SDL_GPUColorTargetInfo cts[3]{};
    cts[0].texture = aux_dn_;
    cts[0].load_op = SDL_GPU_LOADOP_CLEAR;
    cts[0].store_op = SDL_GPU_STOREOP_STORE;
    cts[0].clear_color = {0.5f, 0.5f, 1.0f, 1.0f}; // packed unit normal (0, 0, 1) -> n*0.5+0.5
    cts[0].cycle = true;

    cts[1].texture = aux_vm_;
    cts[1].load_op = SDL_GPU_LOADOP_CLEAR;
    cts[1].store_op = SDL_GPU_STOREOP_STORE;
    cts[1].clear_color = {0.0f, 0.0f, 0.9f, 0.0f};
    cts[1].cycle = true;

    cts[2].texture = aux_alb_;
    cts[2].load_op = SDL_GPU_LOADOP_CLEAR;
    cts[2].store_op = SDL_GPU_STOREOP_STORE;
    cts[2].clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
    cts[2].cycle = true;

    SDL_GPUDepthStencilTargetInfo dt{};
    dt.texture = aux_depth_;
    dt.load_op = SDL_GPU_LOADOP_CLEAR;
    dt.store_op = SDL_GPU_STOREOP_STORE; // later passes read the full D32 depth
    dt.clear_depth = 0.0f; // reversed-Z
    dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    dt.cycle = true;

    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, cts, 3, &dt);
    draw_aux_items(cmd, pass, view, proj, eye, items, opt, has_prev_vp, prev_vp, false);
    SDL_EndGPURenderPass(pass);
}

void CinemaPass::draw_aux_items(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const Mat4& view, const Mat4& proj,
                                const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt, bool has_prev_vp,
                                const Mat4& prev_vp, bool glass_only) {
    set_vp(pass, w_, h_);

    const Mat4 vp = proj * view;
    float planes[5][4];
    extract_planes(vp, planes);
    const Vec3 view_up = normalize(Vec3{view.at(0, 1), view.at(1, 1), view.at(2, 1)});
    SDL_GPUTexture* white = ctx_.white_texture();
    SDL_GPUSampler* clamp_samp = ctx_.sampler(true, true, false);
    SDL_GPUGraphicsPipeline* bound_pipe = nullptr;
    const GpuModel* bound_model = nullptr;
    SDL_GPUTexture* bound_tex = nullptr;
    SDL_GPUSampler* bound_samp = nullptr;
    AuxFragUBO pushed_fu{};
    bool has_pushed_fu = false;
    struct AuxPending {
        u32 first = 0, count = 0;
        s32 vertex_offset = 0;
    } pending;
    auto flush = [&] {
        if (pending.count == 0) return;
        SDL_DrawGPUIndexedPrimitives(pass, pending.count, 1, pending.first, pending.vertex_offset, 0);
        pending.count = 0;
    };

    struct ItemCache {
        Mat4 mvp, prev_mvp, mv, normal_mv;
        float item_scale;
        bool item_id, prev_same, is_car_vis, is_own_car, allow_car_glass;
        int want_lod;
    };
    const Mat4 pv_mat = has_prev_vp ? prev_vp : vp;
    auto draw_mesh = [&](const DrawItem& item, const GpuModel::MeshInfo& mesh, const Mat4& prev_item_tf,
                         const ItemCache& ic) {
        if (ic.want_lod >= 0 && mesh.lod != ic.want_lod) return;
        const bool mesh_id = mat4_is_identity(mesh.transform);
        const Mat4 world = mesh_id ? item.transform : (ic.item_id ? mesh.transform : (item.transform * mesh.transform));
        const float mesh_scale = mesh_id ? ic.item_scale : max_scale(world);
        bool mesh_near_far_clip = false;
        if (mesh.radius > 0.0f) {
            const Vec3 wc = (mesh_id && ic.item_id) ? mesh.center : world.transform_point(mesh.center);
            const float wr = mesh.radius * mesh_scale;
            if (sphere_outside(planes, wc, wr)) return;
            const Vec3 d = wc - eye;
            const float d2 = dot(d, d);
            const float max_d = item.draw_distance >= 0 ? item.draw_distance : opt.draw_distance;
            if (max_d > 0.0f && d2 > (max_d + wr) * (max_d + wr)) return;
            if (opt.far_clip > 0.0f) {
                const float lim = std::max(opt.far_clip - wr, 0.0f);
                mesh_near_far_clip = (d2 > lim * lim);
            }
        } else {
            mesh_near_far_clip = (opt.far_clip > 0.0f);
        }
        const bool is_car_vis = ic.is_car_vis;
        const bool is_own_car = ic.is_own_car;
        const bool allow_car_glass = ic.allow_car_glass;
        bool pushed_vert = false;
        const auto& textures = item.model->textures();
        const bool cull_prims = (mesh.primitives.size() > 1 && !mesh.primitive_spheres.empty());
        const bool world_id = mesh_id && ic.item_id;
        for (size_t pi = 0; pi < mesh.primitives.size(); ++pi) {
            const scene::Primitive& prim = mesh.primitives[pi];
            if (prim.index_count == 0) continue;
            if (cull_prims && pi < mesh.primitive_spheres.size()) {
                const auto& ps = mesh.primitive_spheres[pi];
                const Vec3 pc = world_id ? ps.center : world.transform_point(ps.center);
                if (sphere_outside(planes, pc, ps.radius * mesh_scale)) continue;
            }
            const bool is_emissive_lamp = prim.material.valid && !(prim.flags & scene::kUnlit) &&
                                          (std::max({prim.material.emission[0], prim.material.emission[1], prim.material.emission[2],
                                                     prim.material.lamp_emission[0], prim.material.lamp_emission[1], prim.material.lamp_emission[2]}) > 0.45f);
            const bool is_car_glass = allow_car_glass &&
                                      ((prim.flags & scene::kGlass) || ((prim.flags & scene::kAlphaBlend) && !is_emissive_lamp)) &&
                                      !(prim.flags & (scene::kAdditive | scene::kAlphaOnly | scene::kMultiplyDest | scene::kDepthOnly));
            if (glass_only && !is_car_glass) continue;
            if (prim.flags & (scene::kAlphaBlend | scene::kAdditive | scene::kNoDepthWrite | scene::kAlphaOnly |
                              scene::kMultiplyDest | scene::kDepthOnly)) {
                // Alpha-tested cutouts (foliage) are drawn for track scenery (cinema_class 0) only, not cars.
                const bool is_foliage = (item.cinema_class == 0) && (prim.flags & scene::kAlphaTest) &&
                                        !(prim.flags & scene::kNoDepthWrite);
                if (!is_car_glass && !is_foliage) continue;
            }
            if (item.hide_glass && (prim.flags & scene::kGlass)) continue;

            if (item.model != bound_model) {
                flush();
                SDL_GPUBufferBinding vb{item.model->vertex_buffer(), 0};
                SDL_GPUBufferBinding ib{item.model->index_buffer(), 0};
                SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                SDL_BindGPUIndexBuffer(pass, &ib, item.model->index_element_size());
                bound_model = item.model;
            }
            const float aref = (prim.flags & scene::kAlphaTest) ? (prim.alpha_ref >= 0.0f ? prim.alpha_ref : opt.alpha_ref)
                                                                : (is_car_glass ? 0.14f : 0.0f);
            const bool use_early_z = (aref <= 0.0f) && !is_own_car && !mesh_near_far_clip;
            SDL_GPUGraphicsPipeline* want_pipe = glass_only
                ? ((prim.flags & scene::kDoubleSided) ? pipe_gbuf_glass_none_ : (opt.mirrored ? pipe_gbuf_glass_front_ : pipe_gbuf_glass_back_))
                : use_early_z
                ? ((prim.flags & scene::kDoubleSided) ? pipe_aux_opaque_none_ : (opt.mirrored ? pipe_aux_opaque_front_ : pipe_aux_opaque_back_))
                : ((prim.flags & scene::kDoubleSided) ? pipe_aux_none_ : (opt.mirrored ? pipe_aux_front_ : pipe_aux_back_));
            if (want_pipe != bound_pipe) {
                flush();
                SDL_BindGPUGraphicsPipeline(pass, want_pipe);
                bound_pipe = want_pipe;
            }
            if (!pushed_vert) {
                flush();
                AuxVertUBO vu{};
                if (mesh_id) {
                    vu.cur_mvp = ic.mvp;
                    vu.prev_mvp = ic.prev_mvp;
                    vu.mv = ic.mv;
                    vu.normal_mv = ic.normal_mv;
                } else {
                    const Mat4 mv = view * world;
                    vu.cur_mvp = vp * world;
                    vu.prev_mvp = ic.prev_same ? (pv_mat * world) : (pv_mat * (prev_item_tf * mesh.transform));
                    vu.mv = mv;
                    vu.normal_mv = normal_matrix_3x3(mv);
                }
                vu.params[0] = opt.far_clip;
                vu.params[1] = is_own_car ? 0.85f : std::max(opt.guard_near, 0.0f);
                vu.params[2] = is_car_vis ? 1.0f : 0.0f;
                vu.params[3] = 0.0f;
                SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
                pushed_vert = true;
            }

            float mat_class = 0.0f;
            float roughness = 0.88f;
            float metal_or_wet = opt.cinema.wet_road ? 1.0f : 0.0f;
            float use_frame_alpha_gloss = 0.0f;
            if (is_car_vis) {
                if (is_car_glass) {
                    mat_class = 2.0f; // car glass: a smooth, dark tinted occluder seen from outside
                    roughness = 0.06f;
                    metal_or_wet = 0.0f;
                } else if (prim.flags & scene::kFullAlphaAll) {
                    // The reflection pass skips pixels whose frame alpha is 0x80 (GS TEST.DATE, DATM = 0), so
                    // kFullAlphaAll primitives never reflect: diffusers, plastic trim, tires, lamp housings.
                    mat_class = 0.85f; // car, not paint: takes the scenery's shadows, matte
                    roughness = 0.84f;
                    metal_or_wet = 0.0f;
                } else if (prim.flags & scene::kFrameAlpha) {
                    // Painted bodies keep the clearcoat's reflectivity per pixel in tex.a * v_color.a
                    // (0 < alpha < 0x80: glossy paint; 0 or 0x80: matte trim, plates, vents).
                    mat_class = 1.0f;
                    roughness = 0.22f;
                    metal_or_wet = 0.85f;
                    use_frame_alpha_gloss = 1.0f;
                } else if (prim.flags & (scene::kTintable | scene::kEnvironmentMap)) {
                    mat_class = 1.0f;
                    roughness = 0.22f;
                    metal_or_wet = 0.80f;
                } else {
                    mat_class = 0.85f; // matte plastic, diffusers, tires, interior trim
                    roughness = 0.84f;
                    metal_or_wet = 0.0f;
                }
            }

            SDL_GPUTexture* tex = white;
            SDL_GPUSampler* samp = clamp_samp;
            if (prim.texture >= 0 && size_t(prim.texture) < textures.size() && textures[size_t(prim.texture)].texture) {
                const auto& ti = textures[size_t(prim.texture)];
                tex = ti.texture;
                samp = ctx_.sampler(ti.clamp_u || (prim.flags & scene::kClampU),
                                    ti.clamp_v || (prim.flags & scene::kClampV), ti.no_mips);
            }
            if (tex != bound_tex || samp != bound_samp) {
                flush();
                SDL_GPUTextureSamplerBinding tb{tex, samp};
                SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
                bound_tex = tex;
                bound_samp = samp;
            }

            AuxFragUBO fu{};
            fu.params[0] = aref;
            fu.params[1] = roughness;
            fu.params[2] = mat_class;
            fu.params[3] = has_prev_vp ? 1.0f : 0.0f;
            fu.view_up[0] = view_up.x;
            fu.view_up[1] = view_up.y;
            fu.view_up[2] = view_up.z;
            fu.view_up[3] = metal_or_wet;
            fu.inv_res[0] = 1.0f / float(w_);
            fu.inv_res[1] = 1.0f / float(h_);
            fu.inv_res[2] = jitter_uv_[0];
            fu.inv_res[3] = jitter_uv_[1];
            if (is_car_vis && prim.material.valid && !(prim.flags & scene::kUnlit)) {
                const float dmax = std::max({prim.material.diffuse[0], prim.material.diffuse[1], prim.material.diffuse[2]});
                if (tex == white || mat_class < 0.95f) {
                    // Untextured & matte car parts (rubber tires, wheel wells, black diffusers, trim):
                    // keep their true dark diffuse instead of normalizing black rubber to white!
                    fu.mat_diff[0] = std::clamp(prim.material.diffuse[0], 0.0f, 1.0f);
                    fu.mat_diff[1] = std::clamp(prim.material.diffuse[1], 0.0f, 1.0f);
                    fu.mat_diff[2] = std::clamp(prim.material.diffuse[2], 0.0f, 1.0f);
                } else {
                    // Textured car paint: normalize only mid-to-bright diffuse so dark liveries (black,
                    // British Racing Green, deep metallic) keep true dark albedo and never wash out.
                    const float dnorm = std::max(dmax, 0.65f);
                    fu.mat_diff[0] = std::clamp(prim.material.diffuse[0] / dnorm, 0.0f, 1.0f);
                    fu.mat_diff[1] = std::clamp(prim.material.diffuse[1] / dnorm, 0.0f, 1.0f);
                    fu.mat_diff[2] = std::clamp(prim.material.diffuse[2] / dnorm, 0.0f, 1.0f);
                }
            } else {
                fu.mat_diff[0] = fu.mat_diff[1] = fu.mat_diff[2] = 1.0f;
            }
            fu.mat_diff[3] = use_frame_alpha_gloss;
            if (!has_pushed_fu || std::memcmp(&fu, &pushed_fu, sizeof(fu)) != 0) {
                flush();
                SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
                pushed_fu = fu;
                has_pushed_fu = true;
            }

            const u32 first = mesh.index_offset + prim.first_index;
            if (pending.count > 0 && pending.first + pending.count == first && pending.vertex_offset == mesh.vertex_offset) {
                pending.count += prim.index_count;
            } else {
                flush();
                pending = {first, prim.index_count, mesh.vertex_offset};
            }
        }
    };

    // Cars first, then the track scenery: the cars' depth lets early depth testing skip the scenery hidden
    // behind them.
    for (int phase = 0; phase < 2; ++phase) {
        for (const DrawItem& item : items) {
            if (!item.model || !item.model->valid() || item.background || item.helper || item.late ||
                item.depth_reset || item.spin_mask_shape || item.alpha < 0.99f || item.cinema_class == 2 ||
                item.cinema_class == 4)
                continue;
            const bool is_car_vis = (item.cinema_class == 1 || item.cinema_class == 3);
            if ((phase == 0) != is_car_vis || (glass_only && phase != 0)) continue;

            const Mat4& prev_tf = item.prev_transform ? *item.prev_transform : item.transform;
            ItemCache ic{};
            ic.item_id = mat4_is_identity(item.transform);
            ic.prev_same = !item.prev_transform;
            ic.item_scale = ic.item_id ? 1.0f : max_scale(item.transform);
            ic.mvp = ic.item_id ? vp : (vp * item.transform);
            ic.prev_mvp = (ic.item_id && ic.prev_same) ? pv_mat : (pv_mat * prev_tf);
            ic.mv = ic.item_id ? view : (view * item.transform);
            ic.normal_mv = normal_matrix_3x3(ic.mv);
            const Vec3 item_pos{item.transform.at(0, 3), item.transform.at(1, 3), item.transform.at(2, 3)};
            const Vec3 to_car = item_pos - eye;
            ic.is_car_vis = is_car_vis;
            ic.is_own_car = is_car_vis && (dot(to_car, to_car) < 2.2f * 2.2f);
            ic.allow_car_glass = is_car_vis && !ic.is_own_car;
            ic.want_lod = item.lod == -1 ? -1 : (item.lod >= 0 ? item.lod : opt.lod);

            if (item.nodes) {
                for (u16 node : *item.nodes) {
                    for (u32 mi : item.model->node_meshes(node))
                        draw_mesh(item, item.model->meshes()[mi], prev_tf, ic);
                }
            } else {
                for (const auto& mesh : item.model->meshes())
                    draw_mesh(item, mesh, prev_tf, ic);
            }
        }
    }
    flush();

}

bool CinemaPass::begin_scene_gbuffer(int pw, int ph, const Mat4& view, const Mat4& proj, const Vec3& eye, const DrawOptions& opt,
                                     float jitter_x, float jitter_y, SDL_GPUTexture* scene_depth, SceneGbuffer& out) {
    scene_gbuf_ = false;
    if (!scene_depth || pw <= 0 || ph <= 0 || !ensure_pipelines() || !pipe_gbuf_glass_back_ || !pipe_gbuf_glass_none_ ||
        !pipe_gbuf_glass_front_)
        return false;
    SDL_GPUDevice* dev = ctx_.device();
    if (pw != w_ || ph != h_) { // (as ensure_targets: what encode will find)
        release_targets();
        w_ = pw, h_ = ph;
        has_prev_ = false;
    }
    const SDL_GPUTextureUsageFlags rt = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (!aux_dn_) aux_dn_ = make_tex(dev, dn_fmt_, rt, pw, ph);
    if (!aux_vm_) aux_vm_ = make_tex(dev, GpuContext::kGbufVmFormat, rt, pw, ph);
    if (!aux_alb_) aux_alb_ = make_tex(dev, GpuContext::kGbufAlbFormat, rt, pw, ph);
    if (!aux_dn_ || !aux_vm_ || !aux_alb_) return false;
    // encode's motion and jitter for this frame, as it works them out (before it moves them on).
    jitter_uv_[0] = jitter_x * 0.5f, jitter_uv_[1] = -jitter_y * 0.5f;
    const bool eye_jump = has_prev_ && length(eye - prev_eye_) > 8.0f;
    scene_has_prev_ = has_prev_ && !opt.cinema.camera_cut && !eye_jump;
    scene_prev_vp_ = scene_has_prev_ ? prev_vp_ : proj * view;
    out.targets[0] = aux_dn_, out.targets[1] = aux_vm_, out.targets[2] = aux_alb_;
    const float clears[3][4] = {{0.5f, 0.5f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.9f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}}; // (encode_aux's)
    std::memcpy(out.clear, clears, sizeof(clears));
    out.prev_vp = scene_prev_vp_;
    out.has_prev = scene_has_prev_;
    out.jitter_uv[0] = jitter_uv_[0], out.jitter_uv[1] = jitter_uv_[1];
    out.inv_res[0] = 1.0f / float(pw), out.inv_res[1] = 1.0f / float(ph);
    out.view_up = normalize(Vec3{view.at(0, 1), view.at(1, 1), view.at(2, 1)});
    out.wet_road = opt.cinema.wet_road;
    (void)proj;
    scene_depth_ = scene_depth;
    scene_gbuf_ = true;
    return true;
}

void CinemaPass::encode_scene_glass(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const Mat4& view, const Mat4& proj,
                                    const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt) {
    if (!scene_gbuf_) return;
    draw_aux_items(cmd, pass, view, proj, eye, items, opt, scene_has_prev_, scene_prev_vp_, true);
}

void CinemaPass::encode_emissive(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* hdr_target, const Mat4& view,
                                 const Mat4& proj, const Vec3& eye, std::span<const DrawItem> items,
                                 const DrawOptions& opt) {
    SDL_GPUGraphicsPipeline* const emissive = depth_src_ == scene_depth_ && pipe_emissive_scene_ ? pipe_emissive_scene_ : pipe_emissive_;
    if (!emissive || !depth_src_) return;
    const Mat4 vp = proj * view;
    float planes[5][4];
    extract_planes(vp, planes);
    const float inv_scale = 1.0f / std::max(opt.picture_scale, 1.0f);
    SDL_GPUTexture* white = ctx_.white_texture();
    SDL_GPUSampler* clamp_samp = ctx_.sampler(true, true, false);

    SDL_GPURenderPass* pass = nullptr;
    const GpuModel* bound_model = nullptr;
    SDL_GPUTexture* bound_tex = nullptr;
    SDL_GPUSampler* bound_samp = nullptr;
    auto begin_if_needed = [&] {
        if (pass) return;
        SDL_GPUColorTargetInfo ct{};
        ct.texture = hdr_target;
        ct.load_op = SDL_GPU_LOADOP_LOAD;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = false;
        SDL_GPUDepthStencilTargetInfo dt{};
        dt.texture = depth_src_;
        dt.load_op = SDL_GPU_LOADOP_LOAD;
        dt.store_op = SDL_GPU_STOREOP_STORE;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.cycle = false;
        pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
        set_vp(pass, w_, h_);
        SDL_BindGPUGraphicsPipeline(pass, emissive);
    };

    for (const DrawItem& item : items) {
        if (!item.model || !item.model->valid() || (item.cinema_class != 1 && item.cinema_class != 3) ||
            item.alpha < 0.01f)
            continue;
        const int want_lod = item.lod == -1 ? -1 : (item.lod >= 0 ? item.lod : opt.lod);
        const auto& textures = item.model->textures();
        const bool item_id = mat4_is_identity(item.transform);
        const float item_scale = item_id ? 1.0f : max_scale(item.transform);
        auto visit_mesh = [&](const GpuModel::MeshInfo& mesh) {
            if (want_lod >= 0 && mesh.lod != want_lod) return;
            const bool mesh_id = mat4_is_identity(mesh.transform);
            const Mat4 world = mesh_id ? item.transform : (item_id ? mesh.transform : (item.transform * mesh.transform));
            if (mesh.radius > 0.0f) {
                const Vec3 wc = (mesh_id && item_id) ? mesh.center : world.transform_point(mesh.center);
                const float wr = mesh.radius * (mesh_id ? item_scale : max_scale(world));
                if (sphere_outside(planes, wc, wr)) return;
            }

            bool pushed_vert = false;
            for (const scene::Primitive& prim : mesh.primitives) {
                if (prim.index_count == 0) continue;
                // Reflection, clearcoat, depth-only, alpha-only, and multiply passes are not emissive.
                if ((prim.flags & (scene::kEnvironmentMap | scene::kDestAlphaAdd | scene::kGlass |
                                   scene::kDepthOnly | scene::kAlphaOnly | scene::kMultiplyDest)) ||
                    prim.env_kind != 0)
                    continue;
                // Additive glows (brake rotors, exhaust flames) come from accessory items (cinema_class 3), not bodies.
                const bool is_add = (item.cinema_class == 3) && (prim.flags & scene::kAdditive) != 0;
                float er = 0.0f, eg = 0.0f, eb = 0.0f;
                if (!is_add && prim.material.valid && !(prim.flags & scene::kUnlit)) {
                    er = prim.material.emission[0] + prim.material.lamp_emission[0] * item.lamp;
                    eg = prim.material.emission[1] + prim.material.lamp_emission[1] * item.lamp;
                    eb = prim.material.emission[2] + prim.material.lamp_emission[2] * item.lamp;
                }
                if (!is_add && std::max({er, eg, eb}) <= 0.25f) continue;

                begin_if_needed();
                if (item.model != bound_model) {
                    SDL_GPUBufferBinding vb{item.model->vertex_buffer(), 0};
                    SDL_GPUBufferBinding ib{item.model->index_buffer(), 0};
                    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                    SDL_BindGPUIndexBuffer(pass, &ib, item.model->index_element_size());
                    bound_model = item.model;
                }
                if (!pushed_vert) {
                    EmissiveVertUBO vu{};
                    vu.mvp = vp * world;
                    vu.model = world;
                    vu.normal_mat = normal_matrix_3x3(world);
                    // Column 3 of normal_mat carries the car's forward direction (world, item.transform's -Z), so
                    // cinema_emissive.frag can tell forward headlights from lit number panels on the sides and roof.
                    const Vec3 cfwd = normalize(Vec3{-item.transform.at(0, 2), -item.transform.at(1, 2), -item.transform.at(2, 2)});
                    vu.normal_mat.m[12] = cfwd.x;
                    vu.normal_mat.m[13] = cfwd.y;
                    vu.normal_mat.m[14] = cfwd.z;
                    SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
                    pushed_vert = true;
                }

                SDL_GPUTexture* tex = white;
                SDL_GPUSampler* samp = clamp_samp;
                bool textured = false;
                if (prim.texture >= 0 && size_t(prim.texture) < textures.size() && textures[size_t(prim.texture)].texture) {
                    const auto& ti = textures[size_t(prim.texture)];
                    tex = ti.texture;
                    samp = ctx_.sampler(ti.clamp_u || (prim.flags & scene::kClampU),
                                        ti.clamp_v || (prim.flags & scene::kClampV), ti.no_mips);
                    textured = true;
                }
                if (tex != bound_tex || samp != bound_samp) {
                    SDL_GPUTextureSamplerBinding tb{tex, samp};
                    SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
                    bound_tex = tex;
                    bound_samp = samp;
                }

                EmissiveFragUBO fu{};
                fu.cam_pos[0] = eye.x;
                fu.cam_pos[1] = eye.y;
                fu.cam_pos[2] = eye.z;
                fu.cam_pos[3] = is_add ? 1.0f : 0.0f;
                fu.emission[0] = er;
                fu.emission[1] = eg;
                fu.emission[2] = eb;
                fu.emission[3] = (prim.flags & scene::kAlphaTest) ? (prim.alpha_ref >= 0.0f ? prim.alpha_ref : opt.alpha_ref) : -1.0f;
                fu.params[0] = item.tint;
                fu.params[1] = item.alpha;
                fu.params[2] = inv_scale;
                fu.params[3] = 0.0f;
                const bool dbl = (prim.flags & scene::kDoubleSided) && !item.single_sided;
                fu.cull_info[0] = dbl ? 0.0f : (opt.mirrored ? -1.0f : 1.0f);
                fu.cull_info[1] = textured ? 1.0f : 0.0f;
                fu.cull_info[2] = (prim.flags & scene::kAlphaBlend) ? 1.0f : 0.0f;
                fu.cull_info[3] = 0.0f;
                SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
                SDL_DrawGPUIndexedPrimitives(pass, prim.index_count, 1, mesh.index_offset + prim.first_index, mesh.vertex_offset, 0);
            }
        };
        if (item.nodes) {
            for (u16 node : *item.nodes)
                for (u32 mi : item.model->node_meshes(node)) visit_mesh(item.model->meshes()[mi]);
        } else {
            for (const auto& mesh : item.model->meshes()) visit_mesh(mesh);
        }
    }
    if (pass) SDL_EndGPURenderPass(pass);
}

void CinemaPass::encode_csm(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Vec3& eye, const Vec3& sun_dir,
                            std::span<const DrawItem> items, const DrawOptions& opt, Mat4 out_vp[2],
                            float out_texel[2], float out_inv_z[2]) {
    const Vec3 cam_fwd = normalize(Vec3{-view.at(2, 0), -view.at(2, 1), -view.at(2, 2)});
    const Vec3 up = (std::abs(sun_dir.y) > 0.92f) ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 1.0f, 0.0f};
    const CinemaOptions& ci = opt.cinema;
    const bool use_focus = ci.has_focus_pos && length(ci.focus_pos - eye) < 240.0f;

    // Two shadow maps for the cars (the scenery casts none here), centered on the focus car or a point ahead of
    // the camera:
    //   [0] near: radius 32 m, 1536 texels (4.17 cm each)
    //   [1] far: radius 100 m, 1024 texels (19.5 cm each)
    constexpr float kRad[2] = {32.0f, 100.0f};
    constexpr float kBack[2] = {75.0f, 140.0f};
    constexpr float kZFar[2] = {150.0f, 280.0f};
    constexpr float kFallbackDist[2] = {18.0f, 65.0f};

    SDL_GPUTexture* white = ctx_.white_texture();
    SDL_GPUSampler* clamp_samp = ctx_.sampler(true, true, false);

    for (int c = 0; c < kCsmCount; ++c) {
        const Vec3 center = use_focus ? ci.focus_pos : (eye + cam_fwd * kFallbackDist[c]);
        const float radius = kRad[c];
        const int res = kCsmRes[c];
        const float zn = 1.0f;
        const float zf = kZFar[c];

        // The light's view snaps to whole texels, so shadow edges do not swim as the camera moves.
        const Mat4 raw_lv = look_at(center + sun_dir * kBack[c], center, up);
        const float texel_world = (2.0f * radius) / float(res);
        const Vec3 origin_ls = raw_lv.transform_point(Vec3{0.0f, 0.0f, 0.0f});
        const float snap_x = std::floor(origin_ls.x / texel_world) * texel_world - origin_ls.x;
        const float snap_y = std::floor(origin_ls.y / texel_world) * texel_world - origin_ls.y;
        const Mat4 light_proj = ortho_01(-radius - snap_x, radius - snap_x, -radius - snap_y, radius - snap_y, zn, zf);
        const Mat4 light_vp = light_proj * raw_lv;
        out_vp[c] = light_vp;
        out_texel[c] = texel_world;
        out_inv_z[c] = 1.0f / (zf - zn);

        SDL_GPUDepthStencilTargetInfo dt{};
        dt.texture = csm_[c];
        dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_STORE;
        dt.clear_depth = 1.0f;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.cycle = true;

        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, nullptr, 0, &dt);
        set_vp(pass, res, res);

        SDL_GPUGraphicsPipeline* bound_pipe = nullptr;
        const GpuModel* bound_model = nullptr;
        SDL_GPUTexture* bound_tex = nullptr;
        SDL_GPUSampler* bound_samp = nullptr;
        float bound_aref = -1.0f;
        struct CsmPending {
            u32 first = 0, count = 0;
            s32 vertex_offset = 0;
        } pending;
        auto flush = [&] {
            if (pending.count == 0) return;
            SDL_DrawGPUIndexedPrimitives(pass, pending.count, 1, pending.first, pending.vertex_offset, 0);
            pending.count = 0;
        };
        const bool want_cars = (c < 2);
        const float lx_min = -radius - snap_x, lx_max = radius - snap_x;
        const float ly_min = -radius - snap_y, ly_max = radius - snap_y;

        auto draw_shadow_mesh = [&](const DrawItem& item, const GpuModel::MeshInfo& mesh, bool item_id, float item_scale,
                                    const Mat4& item_lvp) {
            if (item.lod != -1) {
                const int want_lod = item.lod >= 0 ? item.lod : opt.lod;
                if (want_lod >= 0 && mesh.lod != want_lod) return;
            }
            const bool mesh_id = mat4_is_identity(mesh.transform);
            const Mat4 world = mesh_id ? item.transform : (item_id ? mesh.transform : (item.transform * mesh.transform));
            if (mesh.radius > 0.0f) {
                const Vec3 wc = (mesh_id && item_id) ? mesh.center : world.transform_point(mesh.center);
                const float wr = mesh.radius * (mesh_id ? item_scale : max_scale(world));
                if (!want_cars && wr < 0.35f) return;
                const Vec3 ls = raw_lv.transform_point(wc);
                if (ls.x + wr < lx_min || ls.x - wr > lx_max || ls.y + wr < ly_min || ls.y - wr > ly_max) return;
                const float depth_ls = -ls.z;
                if (depth_ls + wr < zn || depth_ls - wr > zf) return;
            }

            bool pushed_vert = false;
            const auto& textures = item.model->textures();
            const bool is_hull = (item.cinema_class == 2);
            for (const scene::Primitive& prim : mesh.primitives) {
                if (prim.index_count == 0) continue;
                if (!is_hull) {
                    const bool is_car_glass = want_cars && (prim.flags & scene::kGlass) &&
                                              !(prim.flags & (scene::kAdditive | scene::kAlphaOnly | scene::kMultiplyDest | scene::kDepthOnly));
                    if (prim.flags & (scene::kAlphaBlend | scene::kAdditive | scene::kNoDepthWrite | scene::kAlphaOnly |
                                      scene::kMultiplyDest | scene::kDepthOnly | scene::kGlass)) {
                        const bool is_foliage = (prim.flags & scene::kAlphaTest) && !(prim.flags & scene::kNoDepthWrite);
                        if (!is_car_glass && !is_foliage) continue;
                    }
                }
                if (item.model != bound_model) {
                    flush();
                    SDL_GPUBufferBinding vb{item.model->vertex_buffer(), 0};
                    SDL_GPUBufferBinding ib{item.model->index_buffer(), 0};
                    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                    SDL_BindGPUIndexBuffer(pass, &ib, item.model->index_element_size());
                    bound_model = item.model;
                }
                SDL_GPUGraphicsPipeline* want_pipe =
                    (is_hull || want_cars || (prim.flags & scene::kDoubleSided)) ? pipe_csm_none_ : pipe_csm_back_;
                if (want_pipe != bound_pipe) {
                    flush();
                    SDL_BindGPUGraphicsPipeline(pass, want_pipe);
                    bound_pipe = want_pipe;
                }
                if (!pushed_vert) {
                    flush();
                    ShadowVertUBO vu{mesh_id ? item_lvp : (light_vp * world)};
                    SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
                    pushed_vert = true;
                }
                const bool alpha_test = (!is_hull && (prim.flags & scene::kAlphaTest) != 0);
                SDL_GPUTexture* tex = white;
                SDL_GPUSampler* samp = clamp_samp;
                if (alpha_test && prim.texture >= 0 && size_t(prim.texture) < textures.size() &&
                    textures[size_t(prim.texture)].texture) {
                    const auto& ti = textures[size_t(prim.texture)];
                    tex = ti.texture;
                    samp = ctx_.sampler(ti.clamp_u || (prim.flags & scene::kClampU),
                                        ti.clamp_v || (prim.flags & scene::kClampV), ti.no_mips);
                }
                if (tex != bound_tex || samp != bound_samp) {
                    flush();
                    SDL_GPUTextureSamplerBinding tb{tex, samp};
                    SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
                    bound_tex = tex;
                    bound_samp = samp;
                }
                const float aref = alpha_test ? opt.alpha_ref : 0.0f;
                if (aref != bound_aref) {
                    flush();
                    ShadowFragUBO fu{{aref, 0.0f, 0.0f, 0.0f}};
                    SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
                    bound_aref = aref;
                }
                const u32 first = mesh.index_offset + prim.first_index;
                if (pending.count > 0 && pending.first + pending.count == first &&
                    pending.vertex_offset == mesh.vertex_offset) {
                    pending.count += prim.index_count;
                } else {
                    flush();
                    pending = {first, prim.index_count, mesh.vertex_offset};
                }
            }
        };

        for (const DrawItem& item : items) {
            if (!item.model || !item.model->valid() || item.background || item.helper || item.late ||
                item.depth_reset || item.spin_mask_shape || item.alpha < (want_cars ? 0.99f : 0.50f))
                continue;
            const bool is_car_caster = (item.cinema_class == 2 || item.cinema_class == 3);
            const bool is_scenery_caster = (item.cinema_class == 0);
            if (want_cars ? !is_car_caster : !is_scenery_caster) continue;
            const bool item_id = mat4_is_identity(item.transform);
            const float item_scale = item_id ? 1.0f : max_scale(item.transform);
            const Mat4 item_lvp = item_id ? light_vp : (light_vp * item.transform);
            if (item.nodes) {
                for (u16 node : *item.nodes) {
                    for (u32 mi : item.model->node_meshes(node))
                        draw_shadow_mesh(item, item.model->meshes()[mi], item_id, item_scale, item_lvp);
                }
            } else {
                for (const auto& mesh : item.model->meshes())
                    draw_shadow_mesh(item, mesh, item_id, item_scale, item_lvp);
            }
        }
        flush();
        SDL_EndGPURenderPass(pass);
    }
}

bool CinemaPass::encode_upscale(SDL_GPUCommandBuffer* cmd, const UpscaleInput& in, SDL_GPUTexture* out, SDL_GPUTexture* spare) {
    if (!pipe_taau_ || !pipe_rcas_ || !taa_hist_[0] || !taa_hist_[1] || !in.color || !in.depth || !in.motion || !out || !spare)
        return false;
    const int ihw = std::max(in.in_w / 2, 1), ihh = std::max(in.in_h / 2, 1);
    const Mat4 inv_view = inverse(in.view);
    const int next = 1 - taa_last_;
    // On Arm GPUs (GpuContext::half_precision_passes) the rebuilt picture is written once, as the history (RGBA16F, which
    // Mali does not compress), and the sharpening reads it there: a copy of 32 bits a pixel at the picture's size less.
    const bool history_only = ctx_.half_precision_passes();
    SDL_GPUColorTargetInfo cts[2]{};
    cts[0].texture = spare, cts[1].texture = taa_hist_[next];
    for (SDL_GPUColorTargetInfo& ct : cts) ct.load_op = SDL_GPU_LOADOP_DONT_CARE, ct.store_op = SDL_GPU_STOREOP_STORE;
    cts[0].cycle = true;
    SDL_GPURenderPass* p = history_only ? SDL_BeginGPURenderPass(cmd, &cts[1], 1, nullptr) : SDL_BeginGPURenderPass(cmd, cts, 2, nullptr);
    set_vp(p, in.out_w, in.out_h);
    SDL_BindGPUGraphicsPipeline(p, pipe_taau_);
    const SDL_GPUTextureSamplerBinding tbs[5]{{in.color, nearest_clamp_}, {taa_hist_[taa_last_], ctx_.sampler(true, true, true)},
                                              {in.motion, nearest_clamp_}, {in.depth, nearest_clamp_},
                                              {taa_prev_depth_ ? taa_prev_depth_ : dummy_black_, nearest_clamp_}};
    SDL_BindGPUFragmentSamplers(p, 0, tbs, 5);
    struct {
        Mat4 reproject;
        float size[4], params[4], in_size[4], extra[4];
        Mat4 inv_view, prev_view;
        float lens[4];
    } u;
    u.reproject = in.reproject;
    u.size[0] = 1.0f / float(in.out_w), u.size[1] = 1.0f / float(in.out_h), u.size[2] = float(in.out_w), u.size[3] = float(in.out_h);
    u.params[0] = taa_valid_ && !in.reset ? 1.0f : 0.0f, u.params[1] = 0.1f;
    u.params[2] = in.jitter_uv[0], u.params[3] = in.jitter_uv[1];
    u.in_size[0] = 1.0f / float(in.in_w), u.in_size[1] = 1.0f / float(in.in_h), u.in_size[2] = float(in.in_w), u.in_size[3] = float(in.in_h);
    u.extra[0] = float(in.in_w) / float(in.out_w), u.extra[1] = float(in.in_h) / float(in.out_h), u.extra[2] = u.extra[3] = 0.0f;
    u.inv_view = inv_view, u.prev_view = in.prev_view;
    u.lens[0] = in.proj.at(2, 2), u.lens[1] = in.proj.at(2, 3);
    u.lens[2] = in.proj.at(0, 0) != 0.0f ? 1.0f / std::abs(in.proj.at(0, 0)) : 1.0f;
    u.lens[3] = in.proj.at(1, 1) != 0.0f ? 1.0f / std::abs(in.proj.at(1, 1)) : 1.0f;
    SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
    SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
    SDL_EndGPURenderPass(p);
    gpu_timing::mark(cmd, "upscaling");
    taa_last_ = next, taa_valid_ = true;
    // This frame's half-size linear depth, for the next frame's disocclusion test.
    if (in.half_depth && taa_prev_depth_) {
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation from{in.half_depth, 0, 0, 0, 0, 0}, to{taa_prev_depth_, 0, 0, 0, 0, 0};
        SDL_CopyGPUTextureToTexture(cp, &from, &to, Uint32(ihw), Uint32(ihh), 1, true);
        SDL_EndGPUCopyPass(cp);
    }
    // Sharpened at its own size into `out` (cinema_rcas.frag, half the strongest lobe: stronger showed grain on the road).
    SDL_GPUColorTargetInfo rt{};
    rt.texture = out, rt.load_op = SDL_GPU_LOADOP_DONT_CARE, rt.store_op = SDL_GPU_STOREOP_STORE, rt.cycle = true;
    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, &rt, 1, nullptr);
    set_vp(rp, in.out_w, in.out_h);
    SDL_BindGPUGraphicsPipeline(rp, pipe_rcas_);
    const SDL_GPUTextureSamplerBinding rtb{history_only ? taa_hist_[next] : spare, nearest_clamp_};
    SDL_BindGPUFragmentSamplers(rp, 0, &rtb, 1);
    const float rcas[4] = {0.5f, 0.0f, 0.0f, 0.0f};
    SDL_PushGPUFragmentUniformData(cmd, 0, rcas, sizeof(rcas));
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
    gpu_timing::mark(cmd, "sharpening");
    return true;
}

bool CinemaPass::encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src_color, SDL_GPUTexture* dst_color,
                        bool src_is_hdr, int pw, int ph, int cap_w, int cap_h, const Mat4& view, const Mat4& proj,
                        const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt, bool cycle, float jitter_x, float jitter_y,
                        int out_w, int out_h) {
    const CinemaOptions& ci = opt.cinema;
    if (!ci.any() || pw <= 0 || ph <= 0) return false;
    // (The scene drawn smaller than the picture only with the temporal anti-aliasing, which rebuilds it: View3D::draw.)
    if (out_w <= 0 || out_h <= 0 || !(ci.tier3 && ci.temporal_aa)) out_w = pw, out_h = ph;
    const bool rebuilt = out_w != pw || out_h != ph;
    if (!ensure_pipelines()) return false;

    const bool do_bloom = ci.tier1 && ci.bloom;
    const bool do_tonemap = ci.tier1 && ci.tonemap;
    const bool do_ao = ci.tier2 && ci.gtao;
    const bool has_auto_dof = !opt.dof.on && ci.auto_dof_focus > 0.5f;
    const bool do_dof = ci.tier2 && ci.bokeh_dof && (opt.dof.on || has_auto_dof);
    const bool do_tier3 = ci.tier3;
    const bool do_tier4 = ci.tier4 && ci.volumetric_spray;
    const bool do_pbr = do_tier3 && ci.pbr;
    const bool do_shadows = do_tier3 && ci.shadows && !ci.night_course;
    const bool do_dyn_lights = do_tier3 && ci.dyn_lights && ci.lights && !ci.lights->empty();
    const bool do_ssgi = do_tier3 && ci.ssgi;
    const bool need_aux = ci.needs_aux();
    const int rt_mode = do_tier3 ? std::clamp(ci.rt_mode, 0, 3) : 0;
    // The scene's own pass wrote the G-buffer (begin_scene_gbuffer, for this size): no aux pass, its depth read instead.
    const bool scene_gbuf = scene_gbuf_ && need_aux && scene_depth_ && pw == w_ && ph == h_ && aux_dn_ && aux_vm_ && aux_alb_;
    scene_gbuf_ = scene_gbuf;
    const bool need_csm = do_shadows && (rt_mode == 0);

    // The motion vectors and the history are of the view without the jitter.
    jitter_uv_[0] = jitter_x * 0.5f, jitter_uv_[1] = -jitter_y * 0.5f;
    Mat4 still_proj = proj;
    for (int c = 0; c < 4; ++c) still_proj.at(0, c) -= jitter_x * proj.at(3, c), still_proj.at(1, c) -= jitter_y * proj.at(3, c);
    const Mat4 cur_vp = still_proj * view;
    const Mat4 last_vp = prev_vp_;
    const bool do_taa = do_tier3 && ci.temporal_aa;
    const bool eye_jump = has_prev_ && length(eye - prev_eye_) > 8.0f;
    const bool use_prev_vp = has_prev_ && !ci.camera_cut && !eye_jump;
    const bool do_mblur = ci.tier2 && ci.motion_blur && use_prev_vp;

    // The bloom mips serve tier1's bloom and tier3 (lights, materials, shadows, SSGI), whose lamps glow through them.
    const bool need_bloom_chain = do_bloom || do_tier3;
    if (!ensure_targets(pw, ph, need_aux, need_csm, do_ao, do_dof, do_mblur, do_tier3, do_tier4, need_bloom_chain, rt_mode, do_taa, out_w, out_h)) {
        scene_gbuf_ = false;
        return false;
    }
    depth_src_ = scene_gbuf ? scene_depth_ : aux_depth_;
    scene_gbuf_ = false; // (begin_scene_gbuffer's, this frame's alone)

    SDL_GPUSampler* lin_clamp = ctx_.sampler(true, true, true);
    SDL_GPUSampler* cube_samp = ctx_.sampler(true, true, false);
    int hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
    // The scene's size (pw x ph and its half, hw x hh, become the picture's after the temporal anti-aliasing).
    const int ipw = pw, iph = ph, ihw = hw, ihh = hh;

    // The placeholder black texture and cube map, cleared once.
    if (!dummies_valid_) {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = dummy_black_;
        ct.load_op = SDL_GPU_LOADOP_CLEAR;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        SDL_EndGPURenderPass(p);
        for (Uint32 face = 0; face < 6; ++face) {
            SDL_GPUColorTargetInfo fct{};
            fct.texture = dummy_cube_;
            fct.layer_or_depth_plane = face;
            fct.load_op = SDL_GPU_LOADOP_CLEAR;
            fct.store_op = SDL_GPU_STOREOP_STORE;
            fct.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
            SDL_GPURenderPass* fp = SDL_BeginGPURenderPass(cmd, &fct, 1, nullptr);
            SDL_EndGPURenderPass(fp);
        }
        dummies_valid_ = true;
    }

    // The passes sample src_color in place, scaled to its active rectangle (src_uv_scale), with no copy.
    (void)src_is_hdr;
    SDL_GPUTexture* scene_src = src_color;

    // The aux G-buffer: view normals, screen velocity, roughness and material class, albedo, reversed-Z depth.
    const float mblur_dt_clamped = std::clamp(ci.frame_dt, 1.0f / 240.0f, 1.0f / 24.0f);
    const float mblur_base_shutter = std::clamp((1.0f / 120.0f) / mblur_dt_clamped, 0.25f, 1.8f);
    const float mblur_amount = std::clamp(ci.motion_blur_amount, 0.0f, 1.0f);
    const float mblur_shutter_scale = mblur_amount * (ci.on_board ? (mblur_base_shutter * 0.65f) : mblur_base_shutter);
    const float mblur_max_uv = mblur_amount * (ci.on_board ? 0.017f : 0.028f);
    const float mblur_car_cap_uv = mblur_amount * (ci.on_board ? 0.0032f : 0.0045f);
    const float p22_early = proj.at(2, 2);
    const float p23_early = proj.at(2, 3);
    // (GT3R_GPU_TIMING=1, render/gpu_timing.h: the wait for this command buffer, then each pass.)
    gpu_timing::mark(cmd, "cinema start");
    if (need_aux) {
        if (!scene_gbuf) encode_aux(cmd, view, proj, eye, items, opt, use_prev_vp, prev_vp_), gpu_timing::mark(cmd, "gbuffer pass");

        // The half-resolution G-buffer in one pass: half_dn_, half_depth_ and the decoded velocity half_vel_. The
        // bilateral blurs, GTAO, shadow evaluation, SSGI, light culling and motion blur read these.
        if (pipe_half_prep_ && half_dn_ && half_depth_ && half_vel_) {
            SDL_GPUColorTargetInfo hcts[3]{};
            hcts[0].texture = half_dn_;
            hcts[0].load_op = SDL_GPU_LOADOP_DONT_CARE;
            hcts[0].store_op = SDL_GPU_STOREOP_STORE;
            hcts[0].cycle = true;
            hcts[1].texture = half_depth_;
            hcts[1].load_op = SDL_GPU_LOADOP_DONT_CARE;
            hcts[1].store_op = SDL_GPU_STOREOP_STORE;
            hcts[1].cycle = true;
            hcts[2].texture = half_vel_;
            hcts[2].load_op = SDL_GPU_LOADOP_DONT_CARE;
            hcts[2].store_op = SDL_GPU_STOREOP_STORE;
            hcts[2].cycle = true;
            SDL_GPURenderPass* hp = SDL_BeginGPURenderPass(cmd, hcts, 3, nullptr);
            set_vp(hp, hw, hh);
            SDL_BindGPUGraphicsPipeline(hp, pipe_half_prep_);
            SDL_GPUTextureSamplerBinding htbs[3]{{aux_dn_, nearest_clamp_}, {aux_vm_, nearest_clamp_}, {depth_src_, nearest_clamp_}};
            SDL_BindGPUFragmentSamplers(hp, 0, htbs, 3);
            HalfPrepUBO hpu{};
            hpu.proj_info[0] = p22_early;
            hpu.proj_info[1] = p23_early;
            hpu.proj_info[2] = mblur_shutter_scale;
            hpu.proj_info[3] = mblur_max_uv;
            hpu.params[0] = mblur_car_cap_uv;
            hpu.params[1] = float(pw);
            hpu.params[2] = float(ph);
            hpu.params[3] = do_mblur ? 1.0f : 0.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &hpu, sizeof(hpu));
            SDL_DrawGPUPrimitives(hp, 3, 1, 0, 0);
            SDL_EndGPURenderPass(hp);
            gpu_timing::mark(cmd, "half gbuffer");
        }
    }
    const Mat4 prev_view_for_rt = prev_view_;
    prev_vp_ = cur_vp;
    prev_view_ = view;
    prev_eye_ = eye;
    has_prev_ = true;

    // The sun's direction: the course's shadow direction when it has one (ci.shadow_dir), so the car shadows fall
    // the same way as the shadows baked into the course; else the light direction.
    Vec3 sun_w = ci.has_shadow_dir && length(ci.shadow_dir) > 1e-4f
                     ? normalize(ci.shadow_dir)
                     : (length(opt.light_dir) > 1e-4f ? normalize(opt.light_dir) : Vec3{0.4f, 0.8f, 0.4f});
    if (sun_w.y < 0.14f) sun_w = normalize(Vec3{sun_w.x, 0.14f, sun_w.z});
    Vec3 sun_v{view.at(0, 0) * sun_w.x + view.at(0, 1) * sun_w.y + view.at(0, 2) * sun_w.z,
               view.at(1, 0) * sun_w.x + view.at(1, 1) * sun_w.y + view.at(1, 2) * sun_w.z,
               view.at(2, 0) * sun_w.x + view.at(2, 1) * sun_w.y + view.at(2, 2) * sun_w.z};
    sun_v = length(sun_v) > 1e-4f ? normalize(sun_v) : Vec3{0.0f, 0.5f, -0.866f};

    // The two car shadow maps (encode_csm), skipped when compute-shader RT shadows are active.
    Mat4 csm_vp[kCsmCount] = {Mat4::identity(), Mat4::identity()};
    float csm_texel[kCsmCount] = {0.04f, 0.19f};
    float csm_inv_z[kCsmCount] = {1.0f / 149.0f, 1.0f / 279.0f};
    if (need_csm) {
        encode_csm(cmd, view, eye, sun_w, items, opt, csm_vp, csm_texel, csm_inv_z);
        gpu_timing::mark(cmd, "car shadow maps");
    }

    const float tan_x = proj.at(0, 0) != 0.0f ? 1.0f / std::abs(proj.at(0, 0)) : 1.0f;
    const float tan_y = proj.at(1, 1) != 0.0f ? 1.0f / std::abs(proj.at(1, 1)) : 1.0f;
    const float p22 = proj.at(2, 2);
    const float p23 = proj.at(2, 3);
    const Mat4 inv_view = inverse(view);

    const float sun_lum = 0.2126f * s2l(opt.light_diffuse[0]) + 0.7152f * s2l(opt.light_diffuse[1]) +
                          0.0722f * s2l(opt.light_diffuse[2]);
    const float amb_lum = 0.2126f * s2l(opt.light_ambient[0]) + 0.7152f * s2l(opt.light_ambient[1]) +
                          0.0722f * s2l(opt.light_ambient[2]);
    const float sun_ratio = sun_lum / std::max(sun_lum + amb_lum, 0.05f);
    const float sun_strength = ci.night_course ? 0.18f : std::clamp(sun_lum * 1.15f, 0.25f, 1.35f);
    const float shadow_strength = do_shadows
        ? std::clamp(0.58f + 0.28f * sun_ratio, 0.60f, 0.80f) * (ci.wet_road ? 0.80f : 1.0f)
        : 0.0f;
    const float sun_softness = ci.wet_road ? 1.50f : std::clamp(1.48f - 0.68f * sun_ratio, 0.90f, 1.45f);
    SDL_GPUTexture* depth_b = depth_src_ ? depth_src_ : dummy_black_;
    SDL_GPUTexture* hdn_b = half_dn_ ? half_dn_ : (aux_dn_ ? aux_dn_ : ctx_.white_texture());
    SDL_GPUTexture* hdepth_b = half_depth_ ? half_depth_ : dummy_black_;
    SDL_GPUTexture* hvel_b = half_vel_ ? half_vel_ : dummy_black_;
    const float bilat_scale = std::clamp(float(ph) / 1080.0f, 1.0f, 2.0f);

    auto run_bilat_size = [&](SDL_GPUGraphicsPipeline* pipe, SDL_GPUTexture* src, SDL_GPUTexture* dst, int bw, int bh,
                              float dx, float dy, float depth_sigma, float norm_pow) {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = dst;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, bw, bh);
        SDL_BindGPUGraphicsPipeline(p, pipe);
        SDL_GPUTextureSamplerBinding tbs[2]{{src, lin_clamp}, {hdn_b, lin_clamp}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);
        BilatUBO u{};
        u.dir_step[0] = dx / float(bw);
        u.dir_step[1] = dy / float(bh);
        u.dir_step[2] = 1.0f;
        u.dir_step[3] = 1.0f;
        u.params[0] = depth_sigma;
        u.params[1] = norm_pow;
        u.params[2] = 1.0f;
        u.params[3] = 1.0f;
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
    };
    auto run_bilat = [&](SDL_GPUGraphicsPipeline* pipe, SDL_GPUTexture* src, SDL_GPUTexture* dst, float dx, float dy,
                         float depth_sigma, float norm_pow) {
        run_bilat_size(pipe, src, dst, hw, hh, dx, dy, depth_sigma, norm_pow);
    };

    // Light culling: per 32x32-pixel tile, a bitmask (RG32_UINT) of the up to kMaxLights (48) lights that reach it.
    // Runs before ray-traced shadows so cinema_rt_shadow only traces lights that actually touch each tile.
    SDL_GPUTexture* light_mask_b = dummy_u32_;
    if (do_dyn_lights && light_mask_ && pipe_light_cull_ && half_depth_) {
        const Uint32 ltw = Uint32(std::max((pw + 31) / 32, 1));
        const Uint32 lth = Uint32(std::max((ph + 31) / 32, 1));
        SDL_GPUStorageTextureReadWriteBinding rw{light_mask_, 0, 0, true, 0, 0, 0};
        SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
        SDL_BindGPUComputePipeline(cp, pipe_light_cull_);
        SDL_GPUTextureSamplerBinding tb{half_depth_, nearest_clamp_};
        SDL_BindGPUComputeSamplers(cp, 0, &tb, 1);
        LightCullUBO lcu{};
        lcu.view = view;
        lcu.proj_info[0] = tan_x;
        lcu.proj_info[1] = tan_y;
        lcu.proj_info[2] = float(hw);
        lcu.proj_info[3] = float(hh);
        const int cnt = std::min(int(ci.lights->size()), kMaxLights);
        lcu.tile_info[0] = float(cnt);
        lcu.tile_info[1] = float(pw);
        lcu.tile_info[2] = float(ph);
        lcu.tile_info[3] = 0.0f;
        for (int i = 0; i < cnt; ++i) {
            const CinemaLight& L = (*ci.lights)[size_t(i)];
            lcu.light_pos[i][0] = L.pos.x;
            lcu.light_pos[i][1] = L.pos.y;
            lcu.light_pos[i][2] = L.pos.z;
            lcu.light_pos[i][3] = L.range;
            lcu.light_dir[i][0] = L.dir.x;
            lcu.light_dir[i][1] = L.dir.y;
            lcu.light_dir[i][2] = L.dir.z;
            lcu.light_dir[i][3] = L.cos_outer;
        }
        SDL_PushGPUComputeUniformData(cmd, 0, &lcu, sizeof(lcu));
        SDL_DispatchGPUCompute(cp, ltw, lth, 1);
        SDL_EndGPUComputePass(cp);
        light_mask_b = light_mask_;
        gpu_timing::mark(cmd, "light culling");
    }

    // Ray-tracing BVH update & compute passes (lazy-allocated; zero work when rt_mode == 0).
    bool rt_active = false;
    bool rt_hw_on = false; // this frame's rays on the GPU's ray tracing hardware (rt_hw_)
    // The RT pass's pipeline, with the hardware's uniforms (slot 1) when it traces there.
    auto bind_rt = [&](SDL_GPUComputePass* cp, SDL_GPUComputePipeline* compute, SDL_GPUComputePipeline* hardware) {
        SDL_BindGPUComputePipeline(cp, rt_hw_on ? hardware : compute);
        if (rt_hw_on) SDL_PushGPUComputeUniformData(cmd, 1, &rt_hw_->uniforms(), sizeof(rt_hw::Scene::Uniforms));
    };
    bool rt_full_res = (rt_mode >= 3);
    SDL_GPUTexture* shadow_tex = ctx_.white_texture();
    SDL_GPUTexture* rt_light_vis_b = dummy_u32_;
    SDL_GPUTexture* rt_refl_b = dummy_black_;
    int rt_shadow_w = hw, rt_shadow_h = hh;

    auto fill_rt_reflect_ubo = [&](RtReflectUBO& ru, int ow, int oh, bool half_input) {
        ru.inv_view = inv_view;
        ru.proj = proj;
        ru.proj_info[0] = tan_x;
        ru.proj_info[1] = tan_y;
        ru.proj_info[2] = float(ow);
        ru.proj_info[3] = float(oh);
        ru.sun_dir_world[0] = sun_w.x;
        ru.sun_dir_world[1] = sun_w.y;
        ru.sun_dir_world[2] = sun_w.z;
        ru.sun_dir_world[3] = sun_strength;
        ru.sun_color[0] = std::max(s2l(opt.light_diffuse[0]), 0.14f);
        ru.sun_color[1] = std::max(s2l(opt.light_diffuse[1]), 0.12f);
        ru.sun_color[2] = std::max(s2l(opt.light_diffuse[2]), 0.10f);
        ru.sun_color[3] = ci.night_course ? 1.0f : 0.0f;
        ru.sky_color[0] = s2l(opt.env_sky[0]);
        ru.sky_color[1] = s2l(opt.env_sky[1]);
        ru.sky_color[2] = s2l(opt.env_sky[2]);
        ru.sky_color[3] = ci.wet_road ? 1.0f : 0.0f;
        ru.horizon_color[0] = s2l(opt.env_ground[0]);
        ru.horizon_color[1] = s2l(opt.env_ground[1]);
        ru.horizon_color[2] = s2l(opt.env_ground[2]);
        ru.horizon_color[3] = half_input ? 1.0f : 0.0f;
        ru.extra[0] = float(pw);
        ru.extra[1] = float(ph);
        int nl_rt = 0;
        if (do_dyn_lights) {
            nl_rt = std::min(int(ci.lights->size()), kMaxRtLights);
            for (int i = 0; i < nl_rt; ++i) {
                const CinemaLight& L = (*ci.lights)[size_t(i)];
                ru.light_pos[i][0] = L.pos.x; ru.light_pos[i][1] = L.pos.y; ru.light_pos[i][2] = L.pos.z; ru.light_pos[i][3] = L.range;
                ru.light_dir[i][0] = L.dir.x; ru.light_dir[i][1] = L.dir.y; ru.light_dir[i][2] = L.dir.z; ru.light_dir[i][3] = L.cos_outer;
                ru.light_col[i][0] = L.rgb[0]; ru.light_col[i][1] = L.rgb[1]; ru.light_col[i][2] = L.rgb[2]; ru.light_col[i][3] = L.cos_inner;
            }
        }
        ru.extra[2] = float(nl_rt);
        ru.extra[3] = rt_full_res ? 1.0f : 0.0f;
        ru.rt_extra[0] = rt_scene_ ? rt_scene_->car_tlas_root() : ~0u;
        ru.rt_extra[1] = rt_frame_;
        ru.rt_extra[2] = do_shadows ? 1u : 0u;
        ru.rt_extra[3] = 0u;
    };

    const int rt_read_idx = rt_hist_idx_ ^ 1;
    const int rt_write_idx = rt_hist_idx_;
    auto run_rt_temporal = [&](SDL_GPUTexture* cur0, SDL_GPUTexture* cur1,
                               SDL_GPUTexture* hist0, SDL_GPUTexture* hist1,
                               SDL_GPUTexture* out0, SDL_GPUTexture* out1,
                               int ow, int oh, bool refl_mode, float alpha_base, bool hist_ok, float gamma) {
        SDL_GPUStorageTextureReadWriteBinding rws[2]{
            {out0, 0, 0, true, 0, 0, 0},
            {out1, 0, 0, true, 0, 0, 0}};
        SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, rws, 2, nullptr, 0);
        SDL_BindGPUComputePipeline(cp, pipe_rt_temporal_);
        SDL_GPUTextureSamplerBinding tbs[7]{
            {cur0, nearest_clamp_}, {cur1, nearest_clamp_},
            {hist0, lin_clamp}, {hist1, lin_clamp},
            {hdn_b, nearest_clamp_}, {rt_prev_dn_ ? rt_prev_dn_ : hdn_b, nearest_clamp_},
            {aux_vm_ ? aux_vm_ : ctx_.white_texture(), nearest_clamp_}};
        SDL_BindGPUComputeSamplers(cp, 0, tbs, 7);

        RtTemporalUBO tu{};
        tu.cur_inv_view = inv_view;
        tu.prev_view = prev_view_for_rt;
        tu.size_info[0] = float(ow);
        tu.size_info[1] = float(oh);
        tu.size_info[2] = float(pw);
        tu.size_info[3] = float(ph);
        tu.proj_info[0] = tan_x;
        tu.proj_info[1] = tan_y;
        tu.params[0] = refl_mode ? 1.0f : 0.0f;
        tu.params[1] = alpha_base;
        tu.params[2] = hist_ok ? 1.0f : 0.0f;
        tu.params[3] = gamma;
        SDL_PushGPUComputeUniformData(cmd, 0, &tu, sizeof(tu));
        SDL_DispatchGPUCompute(cp, Uint32((ow + 7) / 8), Uint32((oh + 7) / 8), 1);
        SDL_EndGPUComputePass(cp);
    };

    if (rt_mode > 0 && pipe_rt_shadow_ && rt_sh_raw_ && rt_sh_tmp_ && rt_sh_blur_ && rt_light_vis_) {
        if (!rt_scene_) rt_scene_ = std::make_unique<RtScene>(ctx_);
        RtShadowLightCone hl_cones[kMaxLights];
        int hl_count = 0;
        if (do_dyn_lights) {
            const int cnt = std::min(int(ci.lights->size()), kMaxLights);
            for (int i = 0; i < cnt; ++i) {
                const CinemaLight& L = (*ci.lights)[size_t(i)];
                if (L.cos_outer > 0.4f) {
                    const float dl = length(L.dir);
                    hl_cones[hl_count++] = {L.pos, L.range, dl > 1e-5f ? (L.dir * (1.0f / dl)) : Vec3{0.0f, 0.0f, -1.0f}, L.cos_outer};
                }
            }
        }
        if (rt_scene_->update(cmd, items, eye, 135.0f, do_shadows,
                              std::span<const RtShadowLightCone>(hl_cones, size_t(hl_count)), rt_mode >= 2) &&
            rt_scene_->valid()) {
            rt_active = true;
            if (pipe_rt_shadow_rq_ && rt_hw::available()) {
                if (!rt_hw_) rt_hw_ = std::make_unique<rt_hw::Scene>(ctx_.device());
                rt_hw_on = rt_hw_->update(cmd, *rt_scene_);
            }
            rt_shadow_w = rt_w_;
            rt_shadow_h = rt_h_;
            const bool rt_use_half_in = (rt_w_ <= hw && rt_h_ <= hh);
            SDL_GPUBuffer* rt_bufs[4]{rt_scene_->tlas_nodes_buffer(), rt_scene_->tlas_insts_buffer(),
                                      rt_scene_->blas_nodes_buffer(), rt_scene_->blas_tris_buffer()};
            SDL_GPUTexture* rt_dn = rt_use_half_in ? hdn_b : (aux_dn_ ? aux_dn_ : ctx_.white_texture());
            SDL_GPUTexture* rt_dp = rt_use_half_in ? hdepth_b : depth_b;
            const Uint32 gx = Uint32((rt_w_ + 7) / 8);
            const Uint32 gy = Uint32((rt_h_ + 7) / 8);

            // Phase 2: RT Sun + Headlight Shadows.
            {
                SDL_GPUStorageTextureReadWriteBinding rws[2]{
                    {rt_sh_raw_, 0, 0, true, 0, 0, 0},
                    {rt_light_vis_, 0, 0, true, 0, 0, 0}};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, rws, 2, nullptr, 0);
                bind_rt(cp, pipe_rt_shadow_, pipe_rt_shadow_rq_);
                SDL_GPUTextureSamplerBinding tbs[4]{
                    {rt_dn, nearest_clamp_}, {rt_dp, nearest_clamp_},
                    {aux_vm_ ? aux_vm_ : ctx_.white_texture(), nearest_clamp_}, {light_mask_b, nearest_clamp_}};
                SDL_BindGPUComputeSamplers(cp, 0, tbs, 4);
                SDL_BindGPUComputeStorageBuffers(cp, 0, rt_bufs, 4);

                RtShadowUBO rsu{};
                rsu.inv_view = inv_view;
                rsu.proj = proj;
                rsu.proj_info[0] = tan_x;
                rsu.proj_info[1] = tan_y;
                rsu.proj_info[2] = float(rt_w_);
                rsu.proj_info[3] = float(rt_h_);
                rsu.sun_dir_world[0] = sun_w.x;
                rsu.sun_dir_world[1] = sun_w.y;
                rsu.sun_dir_world[2] = sun_w.z;
                rsu.sun_dir_world[3] = sun_softness;
                rsu.flags[0] = do_shadows ? 1.0f : 0.0f;
                rsu.flags[1] = do_dyn_lights ? 1.0f : 0.0f;
                rsu.flags[2] = rt_use_half_in ? 1.0f : 0.0f;
                rsu.flags[3] = float(pw);
                rsu.extra[0] = float(ph);
                rsu.extra[1] = rt_full_res ? 1.0f : 0.0f;
                const int n_sh_cars = std::clamp(ci.car_shade_count, 0, 6);
                rsu.extra[2] = float(n_sh_cars);
                for (int i = 0; i < n_sh_cars; ++i) {
                    for (int k = 0; k < 4; ++k) rsu.car_shade[i][k] = ci.car_shade[i][k];
                }
                int nl_sh = 0;
                if (do_dyn_lights) {
                    nl_sh = std::min(int(ci.lights->size()), kMaxLights);
                    for (int i = 0; i < nl_sh; ++i) {
                        const CinemaLight& L = (*ci.lights)[size_t(i)];
                        rsu.light_pos[i][0] = L.pos.x; rsu.light_pos[i][1] = L.pos.y; rsu.light_pos[i][2] = L.pos.z; rsu.light_pos[i][3] = L.range;
                        rsu.light_dir[i][0] = L.dir.x; rsu.light_dir[i][1] = L.dir.y; rsu.light_dir[i][2] = L.dir.z; rsu.light_dir[i][3] = L.cos_outer;
                        rsu.light_col[i][0] = L.rgb[0]; rsu.light_col[i][1] = L.rgb[1]; rsu.light_col[i][2] = L.rgb[2]; rsu.light_col[i][3] = L.cos_inner;
                    }
                }
                rsu.extra[3] = float(nl_sh);
                rsu.tlas_roots[0] = rt_scene_->car_tlas_root();
                rsu.tlas_roots[1] = rt_scene_->shadow_tlas_root();
                rsu.tlas_roots[2] = rt_frame_;
                // (cinema_rt_shadow.comp's quads: the lamps' rays for one pixel of four, dispatched over the 2 x 2s)
                const bool quads = do_taa && !do_shadows && !rt_use_half_in;
                rsu.tlas_roots[3] = quads ? 1u : 0u;
                SDL_PushGPUComputeUniformData(cmd, 0, &rsu, sizeof(rsu));
                SDL_DispatchGPUCompute(cp, quads ? Uint32((rt_w_ + 15) / 16) : gx, quads ? Uint32((rt_h_ + 15) / 16) : gy, 1);
                SDL_EndGPUComputePass(cp);
            }
            if (do_shadows) {
                const float sh_step = (rt_full_res ? 1.15f : 1.25f) * bilat_scale;
                run_bilat_size(pipe_bilat_ao_, rt_sh_raw_, rt_sh_tmp_, rt_w_, rt_h_, sh_step, 0.0f, 0.08f, 12.0f);
                run_bilat_size(pipe_bilat_ao_, rt_sh_tmp_, rt_sh_blur_, rt_w_, rt_h_, 0.0f, sh_step, 0.08f, 12.0f);
                shadow_tex = rt_sh_blur_;
            }
            rt_light_vis_b = rt_light_vis_;

            // Phase 3: RT Glossy Car Paint, Glass, and Wet Road Reflections (Standard & Full).
            if (rt_mode >= 2 && pipe_rt_reflect_ && pipe_bilat_rgba16f_ && rt_refl_raw_ && rt_refl_tmp_ && rt_refl_blur_) {
                SDL_GPUStorageTextureReadWriteBinding rw{rt_refl_raw_, 0, 0, true, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                bind_rt(cp, pipe_rt_reflect_, pipe_rt_reflect_rq_);
                SDL_GPUTextureSamplerBinding tbs[4]{
                    {rt_dn, nearest_clamp_}, {rt_dp, nearest_clamp_},
                    {aux_vm_ ? aux_vm_ : ctx_.white_texture(), nearest_clamp_},
                    {aux_alb_ ? aux_alb_ : ctx_.white_texture(), nearest_clamp_}};
                SDL_BindGPUComputeSamplers(cp, 0, tbs, 4);
                SDL_BindGPUComputeStorageBuffers(cp, 0, rt_bufs, 4);

                RtReflectUBO rru{};
                fill_rt_reflect_ubo(rru, rt_w_, rt_h_, rt_use_half_in);
                SDL_PushGPUComputeUniformData(cmd, 0, &rru, sizeof(rru));
                SDL_DispatchGPUCompute(cp, gx, gy, 1);
                SDL_EndGPUComputePass(cp);

                if (ci.wet_road) {
                    // Wet asphalt uses stochastic GGX streaks: temporally accumulate wet road pixels (leaving
                    // car paint/glass mirror rays untouched) followed by a light bilateral polish.
                    SDL_GPUTexture* refl_src = rt_refl_raw_;
                    if (pipe_rt_temporal_ && rt_refl_hist_[0] && rt_refl_hist_[1] && rt_prev_dn_) {
                        const bool hist_ok = use_prev_vp && rt_refl_hist_valid_;
                        run_rt_temporal(rt_refl_raw_, dummy_black_, rt_refl_hist_[rt_read_idx], dummy_black_,
                                        rt_refl_hist_[rt_write_idx], rt_refl_tmp_, rt_w_, rt_h_,
                                        true, 0.22f, hist_ok, 1.5f);
                        refl_src = rt_refl_hist_[rt_write_idx];
                        rt_refl_hist_valid_ = true;
                    }
                    const float rf_step = (rt_full_res ? 0.45f : 0.65f) * bilat_scale;
                    run_bilat_size(pipe_bilat_rgba16f_, refl_src, rt_refl_tmp_, rt_w_, rt_h_, rf_step, 0.0f, 0.06f, 16.0f);
                    run_bilat_size(pipe_bilat_rgba16f_, rt_refl_tmp_, rt_refl_blur_, rt_w_, rt_h_, 0.0f, rf_step, 0.06f, 16.0f);
                    rt_refl_b = rt_refl_blur_;
                } else {
                    // Dry tracks only trace deterministic mirror rays on car paint and glass: skip the 7-tap
                    // blur completely so car-to-car and neon reflections stay razor-sharp (and saves ~0.12 ms).
                    rt_refl_b = rt_refl_raw_;
                    rt_refl_hist_valid_ = false;
                }
            } else {
                rt_refl_hist_valid_ = false;
            }
        }
    }

    if (rt_active) gpu_timing::mark(cmd, "ray tracing");
    // Rasterized CSM car shadows fallback (when RT is off).
    if (!rt_active && do_shadows && sh_raw_ && sh_tmp_ && sh_blur_) {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = sh_raw_;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, hw, hh);
        SDL_BindGPUGraphicsPipeline(p, pipe_shadow_eval_);
        SDL_GPUTextureSamplerBinding tbs[5]{
            {hdn_b, lin_clamp}, {aux_vm_, lin_clamp}, {hdepth_b, nearest_clamp_},
            {csm_[0], nearest_clamp_}, {csm_[1], nearest_clamp_}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 5);
        ShadowEvalUBO su{};
        su.inv_view = inv_view;
        su.csm_vp[0] = csm_vp[0];
        su.csm_vp[1] = csm_vp[1];
        su.csm_texel[0] = csm_texel[0];
        su.csm_texel[1] = csm_texel[1];
        su.csm_texel[2] = 1.0f / float(kCsmRes[0]);
        su.csm_texel[3] = 1.0f / float(kCsmRes[1]);
        su.csm_inv_z[0] = csm_inv_z[0];
        su.csm_inv_z[1] = csm_inv_z[1];
        su.csm_inv_z[2] = sun_softness;
        su.csm_inv_z[3] = float(std::clamp(ci.car_shade_count, 0, 6));
        su.proj_info[0] = tan_x;
        su.proj_info[1] = tan_y;
        su.proj_info[2] = p22;
        su.proj_info[3] = p23;
        su.sun_dir_world[0] = sun_w.x;
        su.sun_dir_world[1] = sun_w.y;
        su.sun_dir_world[2] = sun_w.z;
        su.sun_dir_world[3] = ci.wet_road ? 1.0f : 0.0f;
        for (int i = 0; i < std::clamp(ci.car_shade_count, 0, 6); ++i) {
            for (int k = 0; k < 4; ++k) su.car_shade[i][k] = ci.car_shade[i][k];
        }
        SDL_PushGPUFragmentUniformData(cmd, 0, &su, sizeof(su));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);

        const float sh_step = 1.30f * bilat_scale;
        run_bilat(pipe_bilat_ao_, sh_raw_, sh_tmp_, sh_step, 0.0f, 0.08f, 12.0f);
        run_bilat(pipe_bilat_ao_, sh_tmp_, sh_blur_, 0.0f, sh_step, 0.08f, 12.0f);
        shadow_tex = sh_blur_;
        gpu_timing::mark(cmd, "car shadows");
    }

    // The deferred lighting pass: linear HDR into hdr_a_.
    {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = hdr_a_;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, pw, ph);
        // (Without ray tracing, the lighting's build without its code: fewer registers, the same picture.)
        SDL_BindGPUGraphicsPipeline(p, rt_active ? pipe_lighting_ : pipe_lighting_nort_);

        SDL_GPUTexture* dn_b = aux_dn_ ? aux_dn_ : ctx_.white_texture();
        SDL_GPUTexture* vm_b = aux_vm_ ? aux_vm_ : ctx_.white_texture();
        SDL_GPUTexture* alb_b = aux_alb_ ? aux_alb_ : ctx_.white_texture();
        SDL_GPUTexture* env_b = opt.env_cube ? opt.env_cube : dummy_cube_;

        SDL_GPUTextureSamplerBinding tbs[10]{
            {scene_src, lin_clamp}, {dn_b, lin_clamp}, {vm_b, lin_clamp}, {alb_b, lin_clamp},
            {shadow_tex, lin_clamp}, {env_b, cube_samp}, {depth_b, nearest_clamp_}, {light_mask_b, nearest_clamp_},
            {rt_light_vis_b, nearest_clamp_}, {rt_refl_b, lin_clamp}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 10);

        LightingUBO u{};
        u.inv_view = inv_view;
        u.proj = proj;
        const int n_cars_occ = std::clamp(ci.car_shade_count, 0, 6);
        u.sh_info[0] = 1.0f / float(rt_active ? rt_shadow_w : hw);
        u.sh_info[1] = 1.0f / float(rt_active ? rt_shadow_h : hh);
        u.sh_info[2] = float(n_cars_occ);
        u.sh_info[3] = 0.0f;
        u.rt_info[0] = rt_active ? float(rt_mode) : 0.0f;
        u.rt_info[1] = 1.0f / float(rt_shadow_w);
        u.rt_info[2] = 1.0f / float(rt_shadow_h);
        u.rt_info[3] = (rt_active && rt_shadow_w == pw && rt_shadow_h == ph) ? 1.0f : 0.0f;
        for (int i = 0; i < n_cars_occ; ++i) {
            u.car_occ[i][0] = ci.car_shade[i][0];
            u.car_occ[i][1] = ci.car_shade[i][1] + 0.65f;
            u.car_occ[i][2] = ci.car_shade[i][2];
            u.car_occ[i][3] = 1.30f;
        }
        const float cw = float(std::max(cap_w, 1));
        const float ch = float(std::max(cap_h, 1));
        u.src_uv_scale[0] = float(pw) / cw;
        u.src_uv_scale[1] = float(ph) / ch;
        u.src_uv_scale[2] = (float(pw) - 0.5f) / cw;
        u.src_uv_scale[3] = (float(ph) - 0.5f) / ch;
        u.proj_info[0] = tan_x;
        u.proj_info[1] = tan_y;
        u.proj_info[2] = sun_strength;
        u.proj_info[3] = shadow_strength;
        u.sun_dir_world[0] = sun_w.x;
        u.sun_dir_world[1] = sun_w.y;
        u.sun_dir_world[2] = sun_w.z;
        u.sun_dir_world[3] = ci.night_course ? 1.0f : 0.0f;
        u.sun_dir_view[0] = sun_v.x;
        u.sun_dir_view[1] = sun_v.y;
        u.sun_dir_view[2] = sun_v.z;
        u.sun_dir_view[3] = ci.wet_road ? 1.0f : 0.0f;
        u.sun_color[0] = std::max(s2l(opt.light_diffuse[0]), 0.14f);
        u.sun_color[1] = std::max(s2l(opt.light_diffuse[1]), 0.12f);
        u.sun_color[2] = std::max(s2l(opt.light_diffuse[2]), 0.10f);
        u.sun_color[3] = opt.env_cube ? 1.0f : 0.0f;
        u.sky_color[0] = s2l(opt.env_sky[0]);
        u.sky_color[1] = s2l(opt.env_sky[1]);
        u.sky_color[2] = s2l(opt.env_sky[2]);
        u.horizon_color[0] = s2l(opt.env_ground[0]);
        u.horizon_color[1] = s2l(opt.env_ground[1]);
        u.horizon_color[2] = s2l(opt.env_ground[2]);
        u.horizon_color[3] = sun_softness;
        u.flags[0] = do_pbr ? 1.0f : 0.0f;
        u.flags[1] = do_shadows ? 1.0f : 0.0f;
        u.flags[2] = do_dyn_lights ? 1.0f : 0.0f;
        u.flags[3] = (do_tier3 && ci.atmo) ? 1.0f : 0.0f;

        int nl = 0;
        if (do_dyn_lights) {
            const int cnt = std::min(int(ci.lights->size()), kMaxLights);
            for (int i = 0; i < cnt; ++i) {
                const CinemaLight& L = (*ci.lights)[size_t(i)];
                u.light_pos[i][0] = L.pos.x;
                u.light_pos[i][1] = L.pos.y;
                u.light_pos[i][2] = L.pos.z;
                u.light_pos[i][3] = L.range;
                // (unit length here, so the lighting does not normalize it for every pixel)
                const Vec3 dir = length(L.dir) > 1e-6f ? normalize(L.dir) : Vec3{0.0f, -1.0f, 0.0f};
                u.light_dir[i][0] = dir.x;
                u.light_dir[i][1] = dir.y;
                u.light_dir[i][2] = dir.z;
                u.light_dir[i][3] = L.cos_outer;
                u.light_col[i][0] = L.rgb[0];
                u.light_col[i][1] = L.rgb[1];
                u.light_col[i][2] = L.rgb[2];
                u.light_col[i][3] = L.cos_inner;
            }
            nl = cnt;
        }
        u.sky_color[3] = float(nl);
        // Each light in the slices its sphere reaches in depth (a little wider, for float rounding): a pixel looks only
        // at the lights its own slice holds, so one at the far end of its tile skips those near the camera.
        for (int i = 0; i < nl; ++i) {
            const CinemaLight& L = (*ci.lights)[size_t(i)];
            const float z = -(view.at(2, 0) * L.pos.x + view.at(2, 1) * L.pos.y + view.at(2, 2) * L.pos.z + view.at(2, 3));
            const auto slice = [](float d) { return std::clamp(int(std::floor(d / kZBinDepth)), 0, kZBins - 1); };
            if (z + L.range < 0.0f) continue;
            for (int k = slice(z - L.range - 0.05f), k1 = slice(z + L.range + 0.05f); k <= k1; ++k)
                u.zbins[k / 2][(k & 1) * 2 + (i >> 5)] |= 1u << (i & 31);
        }

        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
        gpu_timing::mark(cmd, "lighting");
    }

    // The cars' emissive light (lamps, brake rotors, exhaust flames), added to hdr_a_.
    if (do_tier3) {
        encode_emissive(cmd, hdr_a_, view, proj, eye, items, opt);
        gpu_timing::mark(cmd, "emissive");
    }

    // Phase 4 (Full tier): half-res 2-spp stratified 1-bounce RTGI + RTAO with temporal accumulation,
    // replacing both GTAO and SSGI.
    const bool do_rt_gi = rt_active && rt_mode >= 3 && (do_ao || do_ssgi) && pipe_rt_gi_ && rt_ao_raw_ && rt_gi_raw_;
    SDL_GPUTexture* rt_ao_denoise_in = rt_ao_raw_;
    SDL_GPUTexture* rt_gi_denoise_in = rt_gi_raw_;
    if (do_rt_gi) {
        SDL_GPUBuffer* rt_bufs[4]{rt_scene_->tlas_nodes_buffer(), rt_scene_->tlas_insts_buffer(),
                                  rt_scene_->blas_nodes_buffer(), rt_scene_->blas_tris_buffer()};
        SDL_GPUStorageTextureReadWriteBinding rws[2]{
            {rt_ao_raw_, 0, 0, true, 0, 0, 0},
            {rt_gi_raw_, 0, 0, true, 0, 0, 0}};
        SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, rws, 2, nullptr, 0);
        bind_rt(cp, pipe_rt_gi_, pipe_rt_gi_rq_);
        SDL_GPUTextureSamplerBinding tbs[4]{
            {hdn_b, nearest_clamp_}, {hdepth_b, nearest_clamp_},
            {aux_vm_ ? aux_vm_ : ctx_.white_texture(), nearest_clamp_},
            {aux_alb_ ? aux_alb_ : ctx_.white_texture(), nearest_clamp_}};
        SDL_BindGPUComputeSamplers(cp, 0, tbs, 4);
        SDL_BindGPUComputeStorageBuffers(cp, 0, rt_bufs, 4);

        RtReflectUBO rgu{};
        fill_rt_reflect_ubo(rgu, rt_gi_w_, rt_gi_h_, true);
        SDL_PushGPUComputeUniformData(cmd, 0, &rgu, sizeof(rgu));
        SDL_DispatchGPUCompute(cp, Uint32((rt_gi_w_ + 7) / 8), Uint32((rt_gi_h_ + 7) / 8), 1);
        SDL_EndGPUComputePass(cp);

        if (pipe_rt_temporal_ && rt_ao_hist_[0] && rt_ao_hist_[1] && rt_gi_hist_[0] && rt_gi_hist_[1] && rt_prev_dn_) {
            const bool hist_ok = use_prev_vp && rt_gi_hist_valid_;
            run_rt_temporal(rt_ao_raw_, rt_gi_raw_, rt_ao_hist_[rt_read_idx], rt_gi_hist_[rt_read_idx],
                            rt_ao_hist_[rt_write_idx], rt_gi_hist_[rt_write_idx], rt_gi_w_, rt_gi_h_,
                            false, 0.09f, hist_ok, 1.6f);
            rt_ao_denoise_in = rt_ao_hist_[rt_write_idx];
            rt_gi_denoise_in = rt_gi_hist_[rt_write_idx];
            rt_gi_hist_valid_ = true;
        }
    } else {
        rt_gi_hist_valid_ = false;
    }

    // Save current half-res G-buffer (view normal + linear depth) for next frame's temporal disocclusion check.
    if (rt_active && rt_mode >= 2 && rt_prev_dn_ && half_dn_) {
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation src_loc{half_dn_, 0, 0, 0, 0, 0};
        SDL_GPUTextureLocation dst_loc{rt_prev_dn_, 0, 0, 0, 0, 0};
        SDL_CopyGPUTextureToTexture(cp, &src_loc, &dst_loc, Uint32(hw), Uint32(hh), 1, true);
        SDL_EndGPUCopyPass(cp);
        rt_hist_idx_ ^= 1;
        ++rt_frame_;
    }
    if (do_rt_gi) gpu_timing::mark(cmd, "ray traced gi");

    // tier2's ambient occlusion: RTAO (Full tier) or half-resolution GTAO, then bilateral blur + smoke veil.
    SDL_GPUTexture* ao_tex = ctx_.white_texture();
    if (do_ao) {
        SDL_GPUTexture* ao_src = ao_raw_;
        if (do_rt_gi) {
            ao_src = rt_ao_denoise_in;
        } else {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = ao_raw_;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_gtao_);
            SDL_GPUTextureSamplerBinding tbs[2]{{hdn_b, lin_clamp}, {hdepth_b, nearest_clamp_}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);
            GtaoUBO u{};
            u.proj_info[0] = tan_x;
            u.proj_info[1] = tan_y;
            u.proj_info[2] = 2.05f;
            u.proj_info[3] = 2.20f;
            u.size_info[0] = 1.0f / float(pw);
            u.size_info[1] = 1.0f / float(ph);
            u.size_info[2] = p22;
            u.size_info[3] = p23;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        const float ao_step = (do_rt_gi ? 0.85f : 1.0f) * bilat_scale;
        run_bilat(pipe_bilat_ao_, ao_src, ao_tmp_, ao_step, 0.0f, 0.08f, 8.0f);
        run_bilat(pipe_bilat_ao_, ao_tmp_, ao_blur_, 0.0f, ao_step, 0.08f, 8.0f);

        // Dust, smoke and spray fade the occlusion of the scenery they cover.
        bool has_veil = false;
        for (const DrawItem& item : items) {
            if (item.cinema_class == 4 && item.model && item.model->valid()) {
                has_veil = true;
                break;
            }
        }
        if (has_veil && pipe_veil_) {
            SDL_GPUColorTargetInfo vct{};
            vct.texture = ao_blur_;
            vct.load_op = SDL_GPU_LOADOP_LOAD;
            vct.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* vp_pass = SDL_BeginGPURenderPass(cmd, &vct, 1, nullptr);
            set_vp(vp_pass, hw, hh);
            SDL_BindGPUGraphicsPipeline(vp_pass, pipe_veil_);
            const float veil_u[4] = {1.0f / float(hw), 1.0f / float(hh), 0.0f, 0.0f};
            SDL_PushGPUFragmentUniformData(cmd, 0, veil_u, sizeof(veil_u));
            SDL_GPUTexture* white = ctx_.white_texture();
            SDL_GPUSampler* clamp_s = ctx_.sampler(true, true, false);
            for (const DrawItem& item : items) {
                if (item.cinema_class != 4 || !item.model || !item.model->valid()) continue;
                SDL_GPUBufferBinding vb{item.model->vertex_buffer(), 0};
                SDL_GPUBufferBinding ib{item.model->index_buffer(), 0};
                SDL_BindGPUVertexBuffers(vp_pass, 0, &vb, 1);
                SDL_BindGPUIndexBuffer(vp_pass, &ib, item.model->index_element_size());
                const auto& textures = item.model->textures();
                for (const auto& mesh : item.model->meshes()) {
                    const Mat4 world = item.transform * mesh.transform;
                    const Mat4 mv = view * world;
                    AuxVertUBO vu{};
                    vu.cur_mvp = cur_vp * world;
                    vu.prev_mvp = cur_vp * world;
                    vu.mv = mv;
                    vu.normal_mv = Mat4::identity();
                    SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
                    for (const scene::Primitive& prim : mesh.primitives) {
                        if (prim.index_count == 0) continue;
                        SDL_GPUTexture* tex = white;
                        SDL_GPUSampler* samp = clamp_s;
                        if (prim.texture >= 0 && size_t(prim.texture) < textures.size() &&
                            textures[size_t(prim.texture)].texture) {
                            const auto& ti = textures[size_t(prim.texture)];
                            tex = ti.texture;
                            samp = ctx_.sampler(ti.clamp_u, ti.clamp_v, ti.no_mips);
                        }
                        SDL_GPUTextureSamplerBinding tbs[2]{{tex, samp}, {hdn_b, lin_clamp}};
                        SDL_BindGPUFragmentSamplers(vp_pass, 0, tbs, 2);
                        SDL_DrawGPUIndexedPrimitives(vp_pass, prim.index_count, 1,
                                                     mesh.index_offset + prim.first_index, mesh.vertex_offset, 0);
                    }
                }
            }
            SDL_EndGPURenderPass(vp_pass);
        }
        ao_tex = ao_blur_;
        gpu_timing::mark(cmd, "ambient occlusion");
    }

    // tier3's indirect light: 1-bounce RTGI (Full tier) or screen-space SSGI, bilaterally denoised.
    SDL_GPUTexture* gi_tex = dummy_black_;
    if (do_ssgi) {
        SDL_GPUTexture* gi_src = gi_raw_;
        if (do_rt_gi) {
            gi_src = rt_gi_denoise_in;
        } else {
            SDL_GPUTexture* ssgi_hdr = hdr_a_;
            if (pipe_half_hdr_ && half_hdr_) {
                SDL_GPUColorTargetInfo hct{};
                hct.texture = half_hdr_;
                hct.load_op = SDL_GPU_LOADOP_DONT_CARE;
                hct.store_op = SDL_GPU_STOREOP_STORE;
                hct.cycle = true;
                SDL_GPURenderPass* hp = SDL_BeginGPURenderPass(cmd, &hct, 1, nullptr);
                set_vp(hp, hw, hh);
                SDL_BindGPUGraphicsPipeline(hp, pipe_half_hdr_);
                SDL_GPUTextureSamplerBinding htb{hdr_a_, lin_clamp};
                SDL_BindGPUFragmentSamplers(hp, 0, &htb, 1);
                SDL_DrawGPUPrimitives(hp, 3, 1, 0, 0);
                SDL_EndGPURenderPass(hp);
                ssgi_hdr = half_hdr_;
            }

            SDL_GPUColorTargetInfo ct{};
            ct.texture = gi_raw_;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_ssgi_);
            SDL_GPUTextureSamplerBinding tbs[4]{
                {ssgi_hdr, lin_clamp}, {hdn_b, lin_clamp}, {aux_alb_, lin_clamp}, {hdepth_b, nearest_clamp_}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
            SsgiUBO u{};
            u.proj_info[0] = tan_x;
            u.proj_info[1] = tan_y;
            u.proj_info[2] = 5.0f;
            u.proj_info[3] = 0.45f;
            u.size_info[0] = 1.0f / float(pw);
            u.size_info[1] = 1.0f / float(ph);
            u.size_info[2] = p22;
            u.size_info[3] = p23;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        const float gi_step = (do_rt_gi ? 1.25f : 1.5f) * bilat_scale;
        run_bilat(pipe_bilat_hdr_, gi_src, gi_tmp_, gi_step, 0.0f, 0.10f, 6.0f);
        run_bilat(pipe_bilat_hdr_, gi_tmp_, gi_blur_, 0.0f, gi_step, 0.10f, 6.0f);
        gi_tex = gi_blur_;
        gpu_timing::mark(cmd, "ssgi");
    }

    SDL_GPUTexture* cur_hdr = hdr_a_;
    SDL_GPUTexture* alt_hdr = hdr_b_;
    auto swap_hdr = [&] { std::swap(cur_hdr, alt_hdr); };

    // tier4 (volumetric spray): an incompressible Navier-Stokes fluid on a wrapping 3D grid (kFluidNx x kFluidNy x
    // kFluidNz) around the cars, which act as solid obstacles and stir the air. Up to kMaxGpuParticles (131,072)
    // particles, spray drops and fine mist, move with the grid's velocity. The mist draws at half resolution with
    // weighted blended OIT; the drops, gravel and snowflakes draw at full resolution.
    SDL_GPUTexture* spray_T_tex = ctx_.white_texture();
    const bool do_fluid_spray = do_tier4 && ci.fluid &&
                                pipe_fluid_advect_ && pipe_fluid_curl_ && pipe_fluid_vort_ && pipe_fluid_div_ &&
                                pipe_fluid_jacobi_ && pipe_fluid_project_ && pipe_part_spawn_ && pipe_part_step_ &&
                                pipe_spray_ && pipe_spray_comp_ && spray_accum_ && spray_reveal_ && part_buf_;
    if (do_fluid_spray) {
        const CinemaFluidFrame& ff = *ci.fluid;
        constexpr float kDx = 0.50f;
        constexpr float kDy = 0.32f;
        constexpr float kDz = 0.50f;

        // The grid (64 m x 7.68 m x 64 m) is centered on the focus car.
        Vec3 anchor = ff.has_focus ? ff.focus_pos : (ci.has_focus_pos ? ci.focus_pos : eye);
        const int new_ox = int(std::floor(anchor.x / kDx)) - kFluidNx / 2;
        // The grid's floor is 1.6 m below the focus car: the road lies near layer 5, with about 6 m above it.
        const int new_oy = int(std::floor((anchor.y - 1.60f) / kDy));
        const int new_oz = int(std::floor(anchor.z / kDz)) - kFluidNz / 2;

        if (ff.reset) {
            fluid_initialized_ = false;
            fluid_active_timer_ = 0.0f;
        }
        bool do_reset = !fluid_initialized_;
        if (fluid_initialized_) {
            const int dmx = std::abs(new_ox - fluid_org_[0]);
            const int dmy = std::abs(new_oy - fluid_org_[1]);
            const int dmz = std::abs(new_oz - fluid_org_[2]);
            // A move of more than half the grid resets it.
            if (dmx > kFluidNx / 2 || dmy > kFluidNy / 2 || dmz > kFluidNz / 2) do_reset = true;
        }

        const float sim_dt = (ff.sim_dt > 0.0f) ? std::clamp(ff.sim_dt, 1.0f / 240.0f, 1.0f / 25.0f) : 0.0f;
        const bool step_sim = do_reset || (sim_dt > 1e-5f);

        // The wheels' total activity sets how many particles spawn this step.
        float total_w_act = 0.0f;
        const int n_wheels = std::clamp(ff.wheel_count, 0, kMaxFluidWheels);
        for (int i = 0; i < n_wheels; ++i) {
            total_w_act += ff.wheels[i].intensity * (ff.wheels[i].is_rear > 0.5f ? 1.0f : 0.48f);
        }
        // When no wheel has thrown spray, dust or smoke for 4.2 s, the simulation, the particle draws and the
        // composite are all skipped.
        if (total_w_act > 0.01f) {
            fluid_active_timer_ = 4.2f;
        } else if (fluid_active_timer_ > 0.0f && sim_dt > 1e-5f) {
            fluid_active_timer_ = std::max(0.0f, fluid_active_timer_ - sim_dt);
        }

        if (fluid_active_timer_ > 0.0f) {
        const int prev_ox = do_reset ? new_ox : fluid_org_[0];
        const int prev_oy = do_reset ? new_oy : fluid_org_[1];
        const int prev_oz = do_reset ? new_oz : fluid_org_[2];
        fluid_org_[0] = new_ox;
        fluid_org_[1] = new_oy;
        fluid_org_[2] = new_oz;
        fluid_initialized_ = true;
        // The spawn rate per wheel is higher with one or two cars (rally stages) than with a full field, so the
        // pool of kMaxGpuParticles covers both; at most 4096 spawn a step.
        uint32_t spawn_count = 0;
        if (!do_reset && sim_dt > 1e-5f && total_w_act > 0.01f) {
            const float per_wheel_rate = (ff.car_count <= 2) ? 16500.0f : 10500.0f;
            const float rate = std::min(total_w_act * per_wheel_rate, 105000.0f);
            spawn_count = uint32_t(std::clamp(std::round(rate * sim_dt), 0.0f, 4096.0f));
        }

        if (step_sim) {
            ++fluid_frame_;
            spray_time_ += (sim_dt > 0.0f ? sim_dt : 0.016f);

            FluidSimUBO su{};
            su.org[0] = new_ox;
            su.org[1] = new_oy;
            su.org[2] = new_oz;
            su.org[3] = int32_t(fluid_frame_);
            su.prev_org[0] = prev_ox;
            su.prev_org[1] = prev_oy;
            su.prev_org[2] = prev_oz;
            su.prev_org[3] = do_reset ? 1 : 0;
            su.cell_dt[0] = kDx;
            su.cell_dt[1] = kDy;
            su.cell_dt[2] = kDz;
            su.cell_dt[3] = (sim_dt > 0.0f) ? sim_dt : (1.0f / 60.0f);

            const int n_cars = std::clamp(ff.car_count, 0, kMaxFluidCars);
            su.counts[0] = float(n_cars);
            su.counts[1] = float(n_wheels);
            su.counts[2] = float(part_cursor_);
            su.counts[3] = float(spawn_count);

            for (int c = 0; c < n_cars; ++c) {
                const CinemaFluidCar& fc = ff.cars[c];
                su.car_pos_spd[c][0] = fc.center.x;
                su.car_pos_spd[c][1] = fc.center.y;
                su.car_pos_spd[c][2] = fc.center.z;
                su.car_pos_spd[c][3] = fc.speed;
                su.car_vel_int[c][0] = fc.velocity.x;
                su.car_vel_int[c][1] = fc.velocity.y;
                su.car_vel_int[c][2] = fc.velocity.z;
                su.car_vel_int[c][3] = fc.wake_intensity;
                su.car_right_hx[c][0] = fc.right.x;
                su.car_right_hx[c][1] = fc.right.y;
                su.car_right_hx[c][2] = fc.right.z;
                su.car_right_hx[c][3] = fc.half_w;
                su.car_up_hy[c][0] = fc.up.x;
                su.car_up_hy[c][1] = fc.up.y;
                su.car_up_hy[c][2] = fc.up.z;
                su.car_up_hy[c][3] = fc.half_h;
                su.car_fwd_hz[c][0] = fc.forward.x;
                su.car_fwd_hz[c][1] = fc.forward.y;
                su.car_fwd_hz[c][2] = fc.forward.z;
                su.car_fwd_hz[c][3] = fc.half_l;
                su.car_meta[c][0] = fc.ground_y;
                su.car_meta[c][1] = fc.surface_kind;
                su.car_meta[c][2] = fc.load_bias;
                su.car_meta[c][3] = 1.0f;
            }
            for (int w = 0; w < n_wheels; ++w) {
                const CinemaFluidWheel& fw = ff.wheels[w];
                su.w_pos_rad[w][0] = fw.contact.x;
                su.w_pos_rad[w][1] = fw.contact.y;
                su.w_pos_rad[w][2] = fw.contact.z;
                su.w_pos_rad[w][3] = fw.tire_radius;
                su.w_prev_spd[w][0] = fw.prev_contact.x;
                su.w_prev_spd[w][1] = fw.prev_contact.y;
                su.w_prev_spd[w][2] = fw.prev_contact.z;
                su.w_prev_spd[w][3] = fw.spin_speed;
                su.w_vel_slip[w][0] = fw.car_vel.x;
                su.w_vel_slip[w][1] = fw.car_vel.y;
                su.w_vel_slip[w][2] = fw.car_vel.z;
                su.w_vel_slip[w][3] = fw.slip_speed;
                su.w_fwd_int[w][0] = fw.wheel_fwd.x;
                su.w_fwd_int[w][1] = fw.wheel_fwd.y;
                su.w_fwd_int[w][2] = fw.wheel_fwd.z;
                su.w_fwd_int[w][3] = fw.intensity;
                su.w_right_load[w][0] = fw.wheel_right.x;
                su.w_right_load[w][1] = fw.wheel_right.y;
                su.w_right_load[w][2] = fw.wheel_right.z;
                su.w_right_load[w][3] = fw.load_factor;
                su.w_col_kind[w][0] = fw.rgb[0];
                su.w_col_kind[w][1] = fw.rgb[1];
                su.w_col_kind[w][2] = fw.rgb[2];
                su.w_col_kind[w][3] = fw.surface_kind + 16.0f * float(std::clamp(fw.car_slot, 0, kMaxFluidCars - 1));
                su.w_extra[w][0] = fw.side_sign;
                su.w_extra[w][1] = fw.is_rear;
                su.w_extra[w][2] = fw.road_light;
                su.w_extra[w][3] = fw.slip_angle;
            }

            FluidPassUBO pu{};
            pu.org[0] = new_ox;
            pu.org[1] = new_oy;
            pu.org[2] = new_oz;
            pu.org[3] = int32_t(fluid_frame_);
            pu.cell_dt[0] = kDx;
            pu.cell_dt[1] = kDy;
            pu.cell_dt[2] = kDz;
            pu.cell_dt[3] = su.cell_dt[3];

            constexpr Uint32 gx = kFluidNx / 8;
            constexpr Uint32 gy = kFluidNy / 8;
            constexpr Uint32 gz = kFluidNz / 8;

            // Advection (semi-Lagrangian, RK2) with the cars as obstacles and the forces from their bodies and tires
            // (vel_a -> vel_b).
            {
                SDL_GPUStorageTextureReadWriteBinding rw{fluid_vel_b_, 0, 0, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                SDL_BindGPUComputePipeline(cp, pipe_fluid_advect_);
                SDL_GPUTextureSamplerBinding tb{fluid_vel_a_, fluid_repeat_};
                SDL_BindGPUComputeSamplers(cp, 0, &tb, 1);
                SDL_PushGPUComputeUniformData(cmd, 0, &su, sizeof(su));
                SDL_DispatchGPUCompute(cp, gx, gy, gz);
                SDL_EndGPUComputePass(cp);
            }

            // Curl (vel_b -> curl).
            {
                SDL_GPUStorageTextureReadWriteBinding rw{fluid_curl_, 0, 0, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                SDL_BindGPUComputePipeline(cp, pipe_fluid_curl_);
                SDL_GPUTexture* ro[1] = {fluid_vel_b_};
                SDL_BindGPUComputeStorageTextures(cp, 0, ro, 1);
                SDL_PushGPUComputeUniformData(cmd, 0, &pu, sizeof(pu));
                SDL_DispatchGPUCompute(cp, gx, gy, gz);
                SDL_EndGPUComputePass(cp);
            }

            // Vorticity confinement (vel_b, curl -> vel_a).
            {
                SDL_GPUStorageTextureReadWriteBinding rw{fluid_vel_a_, 0, 0, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                SDL_BindGPUComputePipeline(cp, pipe_fluid_vort_);
                SDL_GPUTexture* ro[2] = {fluid_vel_b_, fluid_curl_};
                SDL_BindGPUComputeStorageTextures(cp, 0, ro, 2);
                SDL_PushGPUComputeUniformData(cmd, 0, &pu, sizeof(pu));
                SDL_DispatchGPUCompute(cp, gx, gy, gz);
                SDL_EndGPUComputePass(cp);
            }

            // Divergence (vel_a -> div).
            {
                SDL_GPUStorageTextureReadWriteBinding rw{fluid_div_, 0, 0, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                SDL_BindGPUComputePipeline(cp, pipe_fluid_div_);
                SDL_GPUTexture* ro[1] = {fluid_vel_a_};
                SDL_BindGPUComputeStorageTextures(cp, 0, ro, 1);
                SDL_PushGPUComputeUniformData(cmd, 0, &pu, sizeof(pu));
                SDL_DispatchGPUCompute(cp, gx, gy, gz);
                SDL_EndGPUComputePass(cp);
            }

            // Pressure: Jacobi iterations of the Poisson equation on the anisotropic cells (pres_a <-> pres_b).
            constexpr int kJacobiIters = 6;
            for (int it = 0; it < kJacobiIters; ++it) {
                FluidPassUBO jpu = pu;
                if (do_reset && it == 0) jpu.cell_dt[3] = -1.0f; // a reset starts the pressure at zero
                SDL_GPUStorageTextureReadWriteBinding rw{fluid_pres_b_, 0, 0, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                SDL_BindGPUComputePipeline(cp, pipe_fluid_jacobi_);
                SDL_GPUTexture* ro[3] = {fluid_pres_a_, fluid_div_, fluid_vel_a_};
                SDL_BindGPUComputeStorageTextures(cp, 0, ro, 3);
                SDL_PushGPUComputeUniformData(cmd, 0, &jpu, sizeof(jpu));
                SDL_DispatchGPUCompute(cp, gx, gy, gz);
                SDL_EndGPUComputePass(cp);
                std::swap(fluid_pres_a_, fluid_pres_b_);
            }

            // Projection (vel_a, pres_a -> vel_b), then the swap leaves the divergence-free velocity in vel_a.
            {
                SDL_GPUStorageTextureReadWriteBinding rw{fluid_vel_b_, 0, 0, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
                SDL_BindGPUComputePipeline(cp, pipe_fluid_project_);
                SDL_GPUTexture* ro[2] = {fluid_vel_a_, fluid_pres_a_};
                SDL_BindGPUComputeStorageTextures(cp, 0, ro, 2);
                SDL_PushGPUComputeUniformData(cmd, 0, &pu, sizeof(pu));
                SDL_DispatchGPUCompute(cp, gx, gy, gz);
                SDL_EndGPUComputePass(cp);
                std::swap(fluid_vel_a_, fluid_vel_b_);
            }

            // Spawn new particles first; each carries a just-spawned flag (+256 in phys.w), so the step pass lists it
            // without moving it this frame.
            if (spawn_count > 0 && !do_reset) {
                SDL_GPUStorageBufferReadWriteBinding rwb{part_buf_, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, nullptr, 0, &rwb, 1);
                SDL_BindGPUComputePipeline(cp, pipe_part_spawn_);
                SDL_PushGPUComputeUniformData(cmd, 0, &su, sizeof(su));
                SDL_DispatchGPUCompute(cp, (spawn_count + 255u) / 256u, 1, 1);
                SDL_EndGPUComputePass(cp);
                part_cursor_ = (part_cursor_ + spawn_count) % kMaxGpuParticles;
            }

            // Reset the two indirect draws ({6, 0, 0, 0} each: mist, drops) before the step pass counts them.
            if (part_ind_tb_ && part_ind_buf_) {
                SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
                SDL_GPUTransferBufferLocation src{part_ind_tb_, 0};
                SDL_GPUBufferRegion dst{part_ind_buf_, 0, 32u};
                SDL_UploadToGPUBuffer(cp, &src, &dst, false);
                SDL_EndGPUCopyPass(cp);
            }

            // Step every live particle through the grid's velocity and compact the live ones into the mist and drop
            // lists for the indirect draws.
            {
                SDL_GPUStorageBufferReadWriteBinding rwbs[3]{
                    {part_buf_, false, 0, 0, 0},
                    {part_alive_buf_, false, 0, 0, 0},
                    {part_ind_buf_, false, 0, 0, 0},
                };
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, nullptr, 0, rwbs, 3);
                SDL_BindGPUComputePipeline(cp, pipe_part_step_);
                SDL_GPUTextureSamplerBinding tb{fluid_vel_a_, fluid_repeat_};
                SDL_BindGPUComputeSamplers(cp, 0, &tb, 1);
                SDL_PushGPUComputeUniformData(cmd, 0, &su, sizeof(su));
                SDL_DispatchGPUCompute(cp, kMaxGpuParticles / 256u, 1, 1);
                SDL_EndGPUComputePass(cp);
            }
        }

        // The lighting uniforms shared by the mist pass and the drop pass.
        SprayRenderUBO ru{};
        ru.view_proj = cur_vp;
        ru.cam_right[0] = view.at(0, 0);
        ru.cam_right[1] = view.at(0, 1);
        ru.cam_right[2] = view.at(0, 2);
        ru.cam_up[0] = view.at(1, 0);
        ru.cam_up[1] = view.at(1, 1);
        ru.cam_up[2] = view.at(1, 2);
        ru.cam_eye[0] = eye.x;
        ru.cam_eye[1] = eye.y;
        ru.cam_eye[2] = eye.z;
        ru.cam_eye[3] = (sim_dt > 0.0f) ? sim_dt : (1.0f / 60.0f);
        ru.sun_dir[0] = sun_w.x;
        ru.sun_dir[1] = sun_w.y;
        ru.sun_dir[2] = sun_w.z;
        ru.sun_color[0] = std::max(s2l(opt.light_diffuse[0]), 0.14f) * sun_strength;
        ru.sun_color[1] = std::max(s2l(opt.light_diffuse[1]), 0.12f) * sun_strength;
        ru.sun_color[2] = std::max(s2l(opt.light_diffuse[2]), 0.10f) * sun_strength;
        ru.sun_color[3] = spray_time_;
        ru.sky_color[0] = s2l(opt.env_sky[0]);
        ru.sky_color[1] = s2l(opt.env_sky[1]);
        ru.sky_color[2] = s2l(opt.env_sky[2]);
        ru.horizon_col[0] = s2l(opt.env_ground[0]);
        ru.horizon_col[1] = s2l(opt.env_ground[1]);
        ru.horizon_col[2] = s2l(opt.env_ground[2]);
        ru.horizon_col[3] = ci.night_course ? 1.0f : 0.0f;

        int nl = 0;
        if (do_dyn_lights) {
            const int cnt = std::min(int(ci.lights->size()), kMaxSprayLights);
            for (int i = 0; i < cnt; ++i) {
                const CinemaLight& L = (*ci.lights)[size_t(i)];
                ru.light_pos[i][0] = L.pos.x;
                ru.light_pos[i][1] = L.pos.y;
                ru.light_pos[i][2] = L.pos.z;
                ru.light_pos[i][3] = L.range;
                ru.light_dir[i][0] = L.dir.x;
                ru.light_dir[i][1] = L.dir.y;
                ru.light_dir[i][2] = L.dir.z;
                ru.light_dir[i][3] = L.cos_outer;
                ru.light_col[i][0] = L.rgb[0];
                ru.light_col[i][1] = L.rgb[1];
                ru.light_col[i][2] = L.rgb[2];
                ru.light_col[i][3] = L.cos_inner;
            }
            nl = cnt;
        }
        ru.sun_dir[3] = float(nl);

        // The mist, dust, snow and smoke: weighted blended OIT into spray_accum_ and spray_reveal_.
        {
            SDL_GPUColorTargetInfo cts[2]{};
            cts[0].texture = spray_accum_;
            cts[0].clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
            cts[0].load_op = SDL_GPU_LOADOP_CLEAR;
            cts[0].store_op = SDL_GPU_STOREOP_STORE;
            cts[0].cycle = true;
            cts[1].texture = spray_reveal_;
            cts[1].clear_color = {1.0f, 1.0f, 1.0f, 1.0f};
            cts[1].load_op = SDL_GPU_LOADOP_CLEAR;
            cts[1].store_op = SDL_GPU_STOREOP_STORE;
            cts[1].cycle = true;

            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, cts, 2, nullptr);
            set_vp(p, spray_w_, spray_h_);
            SDL_BindGPUGraphicsPipeline(p, pipe_spray_);
            SDL_GPUBuffer* vbufs[2] = {part_buf_, part_alive_buf_};
            SDL_BindGPUVertexStorageBuffers(p, 0, vbufs, 2);
            SDL_GPUTextureSamplerBinding tb{hdepth_b, nearest_clamp_};
            SDL_BindGPUFragmentSamplers(p, 0, &tb, 1);

            ru.cam_right[3] = 1.0f / float(spray_w_);
            ru.cam_up[3] = 1.0f / float(spray_h_);
            ru.sky_color[3] = 0.0f; // pass mode 0: mist, dust, snow and smoke
            SDL_PushGPUVertexUniformData(cmd, 0, &ru, sizeof(ru));

            SprayFragUBO fu{};
            fu.inv_res[0] = 1.0f / float(spray_w_);
            fu.inv_res[1] = 1.0f / float(spray_h_);
            fu.inv_res[2] = 0.1f;
            fu.proj_info[0] = p22;
            fu.proj_info[1] = p23;
            fu.proj_info[2] = 1.0f; // hdepth_b holds linear depth already
            SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));

            SDL_DrawGPUPrimitivesIndirect(p, part_ind_buf_, 0, 1);
            SDL_EndGPURenderPass(p);
        }

        // One render pass onto cur_hdr, blended in place:
        //   the OIT composite of the half-resolution mist and dust (empty pixels are discarded), then
        //   the full-resolution water drops, gravel and snowflakes on top.
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = cur_hdr;
            ct.load_op = SDL_GPU_LOADOP_LOAD;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = false;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, pw, ph);

            // The OIT composite of the mist.
            SDL_BindGPUGraphicsPipeline(p, pipe_spray_comp_);
            SDL_GPUTextureSamplerBinding tbs[2]{{spray_accum_, lin_clamp}, {spray_reveal_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);
            const float comp_p[4] = {1.0f, 0.6f, 0.0f, 0.0f}; // (0.6: the car ahead still shows through its own spray)
            SDL_PushGPUFragmentUniformData(cmd, 0, comp_p, sizeof(comp_p));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);

            // The drops, gravel and snowflakes, in the same render pass.
            if (pipe_spray_drops_) {
                SDL_BindGPUGraphicsPipeline(p, pipe_spray_drops_);
                SDL_GPUBuffer* vbufs[2] = {part_buf_, part_alive_buf_};
                SDL_BindGPUVertexStorageBuffers(p, 0, vbufs, 2);
                SDL_GPUTextureSamplerBinding tb{depth_b, nearest_clamp_};
                SDL_BindGPUFragmentSamplers(p, 0, &tb, 1);

                ru.cam_right[3] = 1.0f / float(pw);
                ru.cam_up[3] = 1.0f / float(ph);
                ru.sky_color[3] = 1.0f; // pass mode 1: drops, gravel and snowflakes
                SDL_PushGPUVertexUniformData(cmd, 0, &ru, sizeof(ru));

                SprayFragUBO fu{};
                fu.inv_res[0] = 1.0f / float(pw);
                fu.inv_res[1] = 1.0f / float(ph);
                fu.inv_res[2] = 0.1f;
                fu.proj_info[0] = p22;
                fu.proj_info[1] = p23;
                SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));

                SDL_DrawGPUPrimitivesIndirect(p, part_ind_buf_, 16, 1);
            }
            SDL_EndGPURenderPass(p);
        }
        spray_T_tex = spray_reveal_;
        } // end if (fluid_active_timer_ > 0.0f)
        gpu_timing::mark(cmd, "spray");
    }

    gpu_timing::mark(cmd, "before upscaler");
    // NVIDIA DLSS in the temporal anti-aliasing's place (CinemaOptions::dlss, render/dlss.h), its picture then cur_hdr.
    // Our own history starts again when DLSS stops (and DLSS's when it starts).
    bool dlss_done = false;
    if (do_taa && ci.dlss && dlss::available() && aux_vm_ && depth_src_ &&
        (!rebuilt || hdr_out_[1]) &&
        encode_dlss(cmd, cur_hdr, pw, ph, out_w, out_h, ci.dlss_mode, view, still_proj, eye, last_vp * inverse(cur_vp),
                    !(dlss_valid_ && use_prev_vp))) {
        // (Drawn smaller: the passes after it go on at the picture's size, as after encode_upscale.)
        alt_hdr = rebuilt ? hdr_out_[1] : cur_hdr, cur_hdr = dlss_out_;
        if (rebuilt) pw = out_w, ph = out_h, hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
        taa_valid_ = false, dlss_done = true;
    }
    dlss_valid_ = dlss_done;
    // AMD FSR in the same place (CinemaOptions::fsr, render/fsr.h), the same way.
    bool fsr_done = false;
    if (!dlss_done && do_taa && ci.fsr && fsr::available() && aux_vm_ && depth_src_ && (!rebuilt || hdr_out_[1]) &&
        encode_fsr(cmd, cur_hdr, pw, ph, out_w, out_h, still_proj, last_vp * inverse(cur_vp), !(fsr_valid_ && use_prev_vp),
                   ci.frame_dt)) {
        alt_hdr = rebuilt ? hdr_out_[1] : cur_hdr, cur_hdr = dlss_out_;
        if (rebuilt) pw = out_w, ph = out_h, hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
        taa_valid_ = false, dlss_done = true, fsr_done = true;
    }
    fsr_valid_ = fsr_done;
    // Arm ASR in the same place (CinemaOptions::asr, render/asr.h), the same way.
    bool asr_done = false;
    if (!dlss_done && do_taa && ci.asr && asr::available() && aux_vm_ && depth_src_ && (!rebuilt || hdr_out_[1]) &&
        encode_asr(cmd, cur_hdr, pw, ph, out_w, out_h, still_proj, last_vp * inverse(cur_vp), !(asr_valid_ && use_prev_vp),
                   ci.frame_dt, ci.asr_preset)) {
        alt_hdr = rebuilt ? hdr_out_[1] : cur_hdr, cur_hdr = dlss_out_;
        if (rebuilt) pw = out_w, ph = out_h, hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
        taa_valid_ = false, dlss_done = true, asr_done = true;
        gpu_timing::mark(cmd, "asr");
    }
    asr_valid_ = asr_done;

    // The temporal anti-aliasing, before the depth of field, the motion blur and the bloom, which then read a steady
    // picture. Into the other HDR target and the history not read.
    // With the scene drawn smaller (CinemaOptions::upscale) the upscaler (encode_upscale) rebuilds the picture at its own
    // size into hdr_out_ in its place, and the passes after it go on at that size.
    if (!dlss_done && rebuilt && do_taa && hdr_out_[0] && hdr_out_[1] && aux_vm_ && depth_src_) {
        UpscaleInput in;
        in.color = cur_hdr, in.depth = depth_src_, in.motion = aux_vm_, in.half_depth = half_depth_;
        in.in_w = pw, in.in_h = ph, in.out_w = out_w, in.out_h = out_h;
        in.jitter_uv[0] = jitter_uv_[0], in.jitter_uv[1] = jitter_uv_[1];
        in.jitter_px[0] = jitter_uv_[0] * float(pw), in.jitter_px[1] = jitter_uv_[1] * float(ph);
        in.reset = !use_prev_vp;
        in.view = view, in.proj = still_proj, in.prev_view = prev_view_for_rt, in.reproject = last_vp * inverse(cur_vp);
        in.exposure = 1.0f;
        in.frame_dt = ci.frame_dt;
        if (encode_upscale(cmd, in, hdr_out_[0], hdr_out_[1])) {
            cur_hdr = hdr_out_[0], alt_hdr = hdr_out_[1];
            pw = out_w, ph = out_h, hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
        }
    } else if (!dlss_done && do_taa && taa_hist_[0] && taa_hist_[1] && aux_vm_ && depth_src_ && !rebuilt) {
        const int next = 1 - taa_last_;
        SDL_GPUColorTargetInfo cts[2]{};
        cts[0].texture = alt_hdr, cts[1].texture = taa_hist_[next];
        for (SDL_GPUColorTargetInfo& ct : cts) ct.load_op = SDL_GPU_LOADOP_DONT_CARE, ct.store_op = SDL_GPU_STOREOP_STORE;
        cts[0].cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, cts, 2, nullptr);
        set_vp(p, pw, ph);
        SDL_BindGPUGraphicsPipeline(p, pipe_taa_);
        const SDL_GPUTextureSamplerBinding tbs[4]{{cur_hdr, nearest_clamp_}, {taa_hist_[taa_last_], lin_clamp},
                                                  {aux_vm_, nearest_clamp_}, {depth_src_, nearest_clamp_}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
        struct {
            Mat4 reproject;
            float size[4], params[4];
        } u;
        u.reproject = last_vp * inverse(cur_vp);
        u.size[0] = 1.0f / float(pw), u.size[1] = 1.0f / float(ph), u.size[2] = float(pw), u.size[3] = float(ph);
        u.params[0] = taa_valid_ && use_prev_vp ? 1.0f : 0.0f, u.params[1] = 0.1f;
        u.params[2] = jitter_uv_[0], u.params[3] = jitter_uv_[1];
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
        swap_hdr();
        taa_last_ = next, taa_valid_ = true;
    }

    gpu_timing::mark(cmd, "temporal aa");
    // tier2's depth of field: five passes at half resolution with a signed circle of confusion (CoC), each a mode of
    // cinema_dof.frag (size_info.w): 0 prefilter and CoC, 3 and 4 the near CoC's separable dilation, 1 the bokeh
    // gather with a slight color fringe, 2 the composite onto cur_hdr.
    if (do_dof && dof_src_ && dof_coc_tmp_ && dof_coc_ && dof_out_ && pipe_dof_coc_) {
        const float dof_focal_mm = opt.dof.on ? opt.dof.focal_mm : 36.0f;
        const float dof_fnum = opt.dof.on ? opt.dof.f_number : ci.auto_dof_fnumber;
        const float dof_focus = opt.dof.on ? opt.dof.focus : ci.auto_dof_focus;
        const float dof_far = opt.dof.on ? opt.dof.far : ci.auto_dof_far;
        const float film_h = 0.001f * dof_focal_mm / std::sqrt(1.0f + 1.333f * 1.333f);
        const float focal_m = film_h * 0.5f * std::abs(proj.at(1, 1));
        const float coc_scale = (focal_m * focal_m) / std::max(dof_fnum * film_h, 1e-5f);
        DofUBO u{};
        u.lens[0] = std::max(dof_focus, 0.2f);
        u.lens[1] = coc_scale;
        u.lens[2] = opt.dof.on ? 0.017f : 0.013f;
        u.lens[3] = std::max(dof_far, 10.0f);
        u.size_info[0] = float(ph) / float(pw);
        u.size_info[1] = 1.0f;
        u.size_info[2] = 1.0f; // linear HDR input
        u.texel[0] = 1.0f / float(pw);
        u.texel[1] = 1.0f / float(ph);
        u.texel[2] = 1.0f / float(hw);
        u.texel[3] = 1.0f / float(hh);
        u.depth_proj[0] = p22;
        u.depth_proj[1] = p23;
        u.depth_proj[2] = 0.0f;
        u.depth_proj[3] = 0.0f;

        // Mode 0: the 2x2 prefilter and the signed CoC -> dof_src_
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = dof_src_;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_dof_);
            SDL_GPUTextureSamplerBinding tbs[4]{
                {cur_hdr, lin_clamp}, {depth_b, nearest_clamp_}, {dummy_black_, lin_clamp}, {dummy_black_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
            u.size_info[3] = 0.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        // Mode 3: the near CoC dilated horizontally -> dof_coc_tmp_
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = dof_coc_tmp_;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_dof_coc_);
            SDL_GPUTextureSamplerBinding tbs[4]{
                {cur_hdr, lin_clamp}, {depth_b, nearest_clamp_}, {dof_src_, lin_clamp}, {dummy_black_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
            u.size_info[3] = 3.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        // Mode 4: the near CoC dilated vertically -> dof_coc_
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = dof_coc_;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_dof_coc_);
            SDL_GPUTextureSamplerBinding tbs[4]{
                {cur_hdr, lin_clamp}, {depth_b, nearest_clamp_}, {dof_src_, lin_clamp}, {dof_coc_tmp_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
            u.size_info[3] = 4.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        // Mode 1: the circular bokeh gather (16 or 24 taps) with a slight color fringe -> dof_out_
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = dof_out_;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_dof_);
            SDL_GPUTextureSamplerBinding tbs[4]{
                {cur_hdr, lin_clamp}, {depth_b, nearest_clamp_}, {dof_src_, lin_clamp}, {dof_coc_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
            u.size_info[3] = 1.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        // Mode 2: a 3x3 tent upsample (4 bilinear taps), alpha-blended onto cur_hdr
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = cur_hdr;
            ct.load_op = SDL_GPU_LOADOP_LOAD;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = false;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, pw, ph);
            SDL_BindGPUGraphicsPipeline(p, pipe_dof_comp_);
            SDL_GPUTextureSamplerBinding tbs[4]{
                {dummy_black_, lin_clamp}, {depth_b, nearest_clamp_}, {dof_out_, lin_clamp}, {dof_coc_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 4);
            u.size_info[3] = 2.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }
        gpu_timing::mark(cmd, "depth of field");
    }

    // tier2's motion blur: the largest velocity per 16x16 tile (one pass over the half-resolution velocities), the
    // largest among each tile's neighbors, the gather at half the picture's size, then its composite over the picture
    // (cinema_mblur_comp.frag), by depth. On-board cameras use a shorter shutter than replay cameras.
    if (do_mblur && mblur_tile_ && mblur_neigh_ && mblur_half_ && pipe_mblur_tile_ && pipe_mblur_half_ && pipe_mblur_comp_) {
        // (The tiles from the scene's half-size velocities, at the scene's size; the gather at the picture's.)
        const int tw = std::max((ipw + 15) / 16, 1);
        const int th = std::max((iph + 15) / 16, 1);
        const float shutter_scale = mblur_shutter_scale;
        const float max_blur_uv = mblur_max_uv;
        const float car_cap_uv = mblur_car_cap_uv;

        auto run_tile = [&](SDL_GPUTexture* src, SDL_GPUTexture* dst, int sw, int sh, int dw, int dh, float mode) {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = dst;
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, dw, dh);
            SDL_BindGPUGraphicsPipeline(p, pipe_mblur_tile_);
            SDL_GPUTextureSamplerBinding tb{src, nearest_clamp_};
            SDL_BindGPUFragmentSamplers(p, 0, &tb, 1);
            MblurTileUBO tu{};
            tu.params[0] = shutter_scale;
            tu.params[1] = max_blur_uv;
            tu.params[2] = mode;
            tu.params[3] = car_cap_uv;
            tu.size_info[0] = float(sw);
            tu.size_info[1] = float(sh);
            tu.size_info[2] = float(dw);
            tu.size_info[3] = float(dh);
            SDL_PushGPUFragmentUniformData(cmd, 0, &tu, sizeof(tu));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        };
        run_tile(hvel_b, mblur_tile_, ihw, ihh, tw, th, 0.0f);
        run_tile(mblur_tile_, mblur_neigh_, tw, th, tw, th, 2.0f);
        gpu_timing::mark(cmd, "motion blur tiles");

        MblurUBO u{};
        u.params[0] = shutter_scale;
        u.params[1] = max_blur_uv;
        u.params[2] = 1.0f;
        u.params[3] = 1.0f / float(pw);
        u.size_info[0] = 1.0f / float(ph);
        u.size_info[1] = car_cap_uv;
        u.size_info[2] = p22;
        u.size_info[3] = p23;
        u.tile_info[0] = 1.0f / float(tw);
        u.tile_info[1] = 1.0f / float(th);
        u.tile_info[2] = 0.0f;
        u.tile_info[3] = 0.0f;
        const SDL_GPUTextureSamplerBinding gather_tbs[6]{
            {cur_hdr, lin_clamp}, {depth_b, nearest_clamp_}, {aux_vm_, lin_clamp},
            {mblur_neigh_, nearest_clamp_}, {hdepth_b, nearest_clamp_}, {hvel_b, nearest_clamp_}};
        {
            // The gather into the half-resolution blur.
            SDL_GPUColorTargetInfo bt{};
            bt.texture = mblur_half_;
            bt.load_op = SDL_GPU_LOADOP_DONT_CARE;
            bt.store_op = SDL_GPU_STOREOP_STORE;
            bt.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &bt, 1, nullptr);
            set_vp(p, hw, hh);
            SDL_BindGPUGraphicsPipeline(p, pipe_mblur_half_);
            SDL_BindGPUFragmentSamplers(p, 0, gather_tbs, 6);
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
            gpu_timing::mark(cmd, "motion blur gather");
            // Its composite, blended onto the picture.
            SDL_GPUColorTargetInfo ct{};
            ct.texture = cur_hdr;
            ct.load_op = SDL_GPU_LOADOP_LOAD;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = false;
            p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, pw, ph);
            SDL_BindGPUGraphicsPipeline(p, pipe_mblur_comp_);
            const SDL_GPUTextureSamplerBinding comp_tbs[3]{
                {mblur_half_, nearest_clamp_}, {hdepth_b, nearest_clamp_}, {depth_b, nearest_clamp_}};
            SDL_BindGPUFragmentSamplers(p, 0, comp_tbs, 3);
            const float cu[4] = {p22, p23, float(pw), float(ph)};
            SDL_PushGPUFragmentUniformData(cmd, 0, cu, sizeof(cu));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }
        gpu_timing::mark(cmd, "motion blur composite");
    }

    // Bloom: up to kBloomMips (7) downsampled mips (stopping at about 18 lines), fireflies compressed in the log
    // domain, then upsampled with a color weight per mip: the inner mips lean blue, the outer ones red.
    SDL_GPUTexture* bloom_tex = dummy_black_;
    int active_mips = 1;
    if (need_bloom_chain) {
        while (active_mips < kBloomMips && bloom_h_[active_mips - 1] > 18) ++active_mips;

        for (int i = 0; i < active_mips; ++i) {
            SDL_GPUTexture* src = (i == 0) ? cur_hdr : bloom_[i - 1];
            const int sw = (i == 0) ? pw : bloom_w_[i - 1];
            const int sh = (i == 0) ? ph : bloom_h_[i - 1];
            SDL_GPUColorTargetInfo ct{};
            ct.texture = bloom_[i];
            ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = true;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, bloom_w_[i], bloom_h_[i]);
            SDL_BindGPUGraphicsPipeline(p, pipe_bloom_down_);
            SDL_GPUTextureSamplerBinding tb{src, lin_clamp};
            SDL_BindGPUFragmentSamplers(p, 0, &tb, 1);
            BloomDownUBO u{};
            u.texel[0] = 1.0f / float(sw);
            u.texel[1] = 1.0f / float(sh);
            u.texel[2] = 1.0f; // cur_hdr is linear HDR
            u.texel[3] = do_tier3 ? 1.0f : 0.0f; // tier3: no Karis average, so lamps keep their energy
            u.params[0] = float(i);
            // The threshold. tier3: at night 0.88, so signs, street lamps and windows bloom; by day 1.45 (knee 0.25,
            // onset 1.20), above sunlit paint and sky, so only lamps and sun glints bloom.
            u.params[1] = do_tier3 ? (ci.night_course ? 0.88f : 1.45f) : (ci.night_course ? 0.78f : 0.96f);
            u.params[2] = do_tier3 ? (ci.night_course ? 0.30f : 0.25f) : 0.22f;
            u.params[3] = do_tier3 ? (ci.night_course ? 0.65f : 0.0f) : (ci.night_course ? 1.8f : 0.45f);
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        gpu_timing::mark(cmd, "bloom down");
        if (active_mips > 1) {
            // The scatter: tighter by day, wider at night.
            const float hdr_scatter = ci.night_course ? 0.86f : 0.68f;
            for (int i = active_mips - 1; i >= 1; --i) {
                SDL_GPUTexture* lo_tex = (i == active_mips - 1) ? bloom_[i] : bloom_up_[i];
                SDL_GPUTexture* hi_tex = bloom_[i - 1];
                SDL_GPUColorTargetInfo ct{};
                ct.texture = bloom_up_[i - 1];
                ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
                ct.store_op = SDL_GPU_STOREOP_STORE;
                ct.cycle = true;
                SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
                set_vp(p, bloom_w_[i - 1], bloom_h_[i - 1]);
                SDL_BindGPUGraphicsPipeline(p, pipe_bloom_up_);
                SDL_GPUTextureSamplerBinding tbs[2]{{lo_tex, lin_clamp}, {hi_tex, lin_clamp}};
                SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);

                // The color weight per mip: blue on the inner mips, red on the outer ones.
                float wr = 1.0f, wg = 1.0f, wb = 1.0f;
                if (i <= 1) {
                    wr = 0.94f, wg = 1.00f, wb = 1.06f;
                } else if (i <= 3) {
                    wr = 1.03f, wg = 1.00f, wb = 0.95f;
                } else {
                    wr = 1.15f, wg = 0.98f, wb = 0.84f;
                }

                BloomUpUBO u{};
                u.texel[0] = 1.0f / float(bloom_w_[i]);
                u.texel[1] = 1.0f / float(bloom_h_[i]);
                u.texel[2] = do_tier3 ? hdr_scatter : 0.66f;
                u.texel[3] = do_tier3 ? 1.0f : 0.0f;
                u.rgb_weight[0] = wr;
                u.rgb_weight[1] = wg;
                u.rgb_weight[2] = wb;
                u.rgb_weight[3] = 0.0f;
                SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
                SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
                SDL_EndGPURenderPass(p);
            }
            bloom_tex = bloom_up_[0];
        } else {
            bloom_tex = bloom_[0];
        }
        gpu_timing::mark(cmd, "bloom up");
    }

    // Auto exposure: one 16x16 compute workgroup, no readback to the CPU. It blends the center-weighted metering of
    // the scene with a reference EV from the course's sun, ambient and sky light, so night stays dark and day stays
    // bright while tunnels adapt.
    SDL_GPUTexture* autoexp_bind = ctx_.white_texture();
    const bool do_autoexp = do_tonemap && ci.auto_exposure && pipe_autoexp_ && autoexp_tex_;
    if (do_autoexp) {
        const float sky_lum = 0.2126f * s2l(opt.env_sky[0]) + 0.7152f * s2l(opt.env_sky[1]) +
                              0.0722f * s2l(opt.env_sky[2]);
        const float expected_lum =
            std::clamp((0.55f * sun_lum + 0.85f * amb_lum + 0.20f * sky_lum) * 0.24f, 0.015f, 0.45f);
        const float ref_ev = std::log2(expected_lum);

        SDL_GPUStorageTextureReadWriteBinding rw{autoexp_tex_, 0, 0, false, 0, 0, 0};
        SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, &rw, 1, nullptr, 0);
        SDL_BindGPUComputePipeline(cp, pipe_autoexp_);
        SDL_GPUTextureSamplerBinding tb{cur_hdr, lin_clamp};
        SDL_BindGPUComputeSamplers(cp, 0, &tb, 1);
        AutoExpUBO aeu{};
        aeu.params[0] = std::clamp(ci.frame_dt, 1.0f / 240.0f, 0.1f);
        aeu.params[1] = ref_ev;
        aeu.params[2] = autoexp_initialized_ ? 0.0f : 1.0f;
        aeu.params[3] = ci.night_course ? 1.0f : 0.0f;
        SDL_PushGPUComputeUniformData(cmd, 0, &aeu, sizeof(aeu));
        SDL_DispatchGPUCompute(cp, 1, 1, 1);
        SDL_EndGPUComputePass(cp);
        autoexp_initialized_ = true;
        autoexp_bind = autoexp_tex_;
        gpu_timing::mark(cmd, "auto exposure");
    }

    // The composite into dst_color: AO, SSGI, bloom and spray applied, then tone mapping (Rec.2020 and ICtCp). With an HDR
    // output (set_output_headroom) into dst_color with the highlights kept, then, when set_sdr_copy asked for it, the SDR
    // picture into that target as well.
    {
        const bool hdr_out = out_headroom_ > 0 && pipe_composite_hdr_; // (an HDR output's target: set_output_headroom)
        // With an HDR source View3D skips post_grade, so its exposure (the grade of mid gray) is applied here.
        float hdr_exposure = 1.00f;
        if (src_is_hdr && opt.post_grade.on) {
            const auto mid = post_grade_pixel(opt.post_grade, 128, 128, 128);
            const float mid_out = (0.2126f * mid[0] + 0.7152f * mid[1] + 0.0722f * mid[2]) / 255.0f;
            const float ratio = s2l(std::max(mid_out, 0.1f)) / s2l(128.0f / 255.0f);
            hdr_exposure *= std::clamp(ratio, 0.70f, 1.85f);
        }

        CompositeUBO u{};
        u.weights[0] = do_ao ? 1.0f : 0.0f;
        u.weights[1] = do_ssgi ? 0.55f : 0.0f;
        // The bloom's weight, divided by the mip count so it does not change with the resolution; stronger at night.
        const float mip_norm = 1.0f / float(std::max(active_mips, 1));
        const float tier3_bloom_gain = ci.night_course ? (do_bloom ? 1.15f : 0.90f) : (do_bloom ? 0.65f : 0.45f);
        u.weights[2] = do_tier3 ? (tier3_bloom_gain * mip_norm) : (do_bloom ? (ci.night_course ? 0.26f : 0.18f) : 0.0f);
        u.weights[3] = do_tonemap ? 1.0f : 0.0f;
        u.params[0] = do_tier3 ? 1.0f : 0.0f;
        u.params[1] = hdr_exposure;
        u.params[3] = 0.0f;
        const auto composite = [&](SDL_GPUTexture* target, bool hdr) {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = target;
            ct.load_op = (pw == cap_w && ph == cap_h) ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_LOAD;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = cycle && (pw == cap_w && ph == cap_h);
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, pw, ph);
            SDL_BindGPUGraphicsPipeline(p, hdr ? pipe_composite_hdr_ : pipe_composite_);
            SDL_GPUTextureSamplerBinding tbs[6]{{cur_hdr, lin_clamp},   {ao_tex, lin_clamp},     {gi_tex, lin_clamp},
                                                {bloom_tex, lin_clamp}, {spray_T_tex, lin_clamp}, {autoexp_bind, nearest_clamp_}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 6);
            u.params[2] = hdr ? std::max(out_headroom_, 1.0001f) : 0.0f;
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        };
        composite(dst_color, hdr_out);
        if (hdr_out && sdr_copy_) composite(sdr_copy_, false);
        gpu_timing::mark(cmd, "composite");
    }
    return true;
}

} // namespace gt3r::render
