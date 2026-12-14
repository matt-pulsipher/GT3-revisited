#include "render/cinema_pass.h"

#include "base/log.h"
#include "render/gpu_context.h"
#include "render/gpu_model.h"
#include "render/view3d.h"

#include "render/shaders/generated/cinema_autoexp_comp.h"
#include "render/shaders/generated/cinema_aux_frag.h"
#include "render/shaders/generated/cinema_aux_opaque_frag.h"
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
#include "render/shaders/generated/cinema_mblur_frag.h"
#include "render/shaders/generated/cinema_mblur_tile_frag.h"
#include "render/shaders/generated/cinema_part_spawn_comp.h"
#include "render/shaders/generated/cinema_part_step_comp.h"
#include "render/shaders/generated/cinema_quad_vert.h"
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

struct LightCullUBO {
    Mat4 view;
    float proj_info[4];
    float tile_info[4];
    float light_pos[kMaxLights][4];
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

// Standard Vulkan 0..1 orthographic projection (z_view = -zn -> 0.0, z_view = -zf -> 1.0)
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

void CinemaPass::release_targets() {
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev) return;
    auto rel = [dev](SDL_GPUTexture*& t) {
        if (t) SDL_ReleaseGPUTexture(dev, t), t = nullptr;
    };
    rel(aux_dn_), rel(aux_vm_), rel(aux_alb_), rel(aux_depth_);
    rel(half_dn_), rel(half_depth_), rel(half_vel_), rel(half_hdr_), rel(light_mask_);
    rel(hdr_a_), rel(hdr_b_);
    rel(ao_raw_), rel(ao_tmp_), rel(ao_blur_);
    rel(dof_src_), rel(dof_coc_tmp_), rel(dof_coc_), rel(dof_out_);
    rel(mblur_tile_h_), rel(mblur_tile_), rel(mblur_neigh_);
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
    relp(pipe_csm_back_), relp(pipe_csm_none_), relp(pipe_shadow_eval_);
    relp(pipe_lighting_), relp(pipe_ssgi_);
    relp(pipe_gtao_), relp(pipe_veil_), relp(pipe_spray_), relp(pipe_spray_drops_), relp(pipe_spray_comp_), relp(pipe_bilat_ao_), relp(pipe_bilat_hdr_);
    relp(pipe_half_prep_), relp(pipe_half_hdr_);
    relp(pipe_dof_), relp(pipe_dof_comp_), relp(pipe_dof_coc_), relp(pipe_mblur_tile_), relp(pipe_mblur_);
    relp(pipe_bloom_down_), relp(pipe_bloom_up_), relp(pipe_composite_);
    relc(pipe_fluid_advect_), relc(pipe_fluid_curl_), relc(pipe_fluid_vort_);
    relc(pipe_fluid_div_), relc(pipe_fluid_jacobi_), relc(pipe_fluid_project_);
    relc(pipe_part_spawn_), relc(pipe_part_step_), relc(pipe_autoexp_), relc(pipe_light_cull_);

    rels(vs_quad_), rels(vs_aux_), rels(fs_aux_), rels(fs_aux_opaque_), rels(vs_emissive_), rels(fs_emissive_), rels(vs_shadow_), rels(fs_shadow_), rels(fs_shadow_eval_);
    rels(fs_lighting_), rels(fs_ssgi_), rels(fs_gtao_), rels(fs_veil_), rels(vs_spray_), rels(fs_spray_), rels(fs_spray_drop_), rels(fs_spray_comp_), rels(fs_bilat_);
    rels(fs_half_prep_), rels(fs_half_hdr_);
    rels(fs_dof_), rels(fs_mblur_tile_), rels(fs_mblur_);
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
    vs_emissive_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_emissive_vert), true, 0, 1);
    fs_emissive_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_emissive_frag), false, 1, 1);
    vs_shadow_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_shadow_vert), true, 0, 1);
    fs_shadow_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_shadow_frag), false, 1, 1);
    fs_shadow_eval_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_shadow_eval_frag), false, 5, 1);
    fs_lighting_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_lighting_frag), false, 8, 1);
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
    fs_mblur_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_mblur_frag), false, 6, 1);
    fs_bloom_down_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_bloom_down_frag), false, 1, 1);
    fs_bloom_up_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_bloom_up_frag), false, 2, 1);
    fs_composite_ = ctx.create_shader(GT3R_SHADER_CODE(cinema_composite_frag), false, 6, 1);

    if (!vs_quad_ || !vs_aux_ || !fs_aux_ || !fs_aux_opaque_ || !vs_emissive_ || !fs_emissive_ ||
        !vs_shadow_ || !fs_shadow_ || !fs_shadow_eval_ ||
        !fs_lighting_ || !fs_ssgi_ || !fs_gtao_ || !fs_veil_ || !vs_spray_ || !fs_spray_ || !fs_spray_drop_ ||
        !fs_spray_comp_ || !fs_bilat_ || !fs_half_prep_ || !fs_half_hdr_ || !fs_dof_ || !fs_mblur_tile_ ||
        !fs_mblur_ || !fs_bloom_down_ || !fs_bloom_up_ || !fs_composite_) {
        return fail("shader");
    }
    if (stop) return fail("pipeline");

    constexpr SDL_GPUTextureFormat kHdr = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    constexpr SDL_GPUTextureFormat kCol = GpuContext::kColorFormat;
    const SDL_GPUTextureUsageFlags rt_chk = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    hdr_rgb_fmt_ = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT, SDL_GPU_TEXTURETYPE_2D, rt_chk)
                       ? SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT
                       : kHdr;
    dn_fmt_ = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM, SDL_GPU_TEXTURETYPE_2D, rt_chk)
                  ? SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM
                  : kHdr;
    const SDL_GPUTextureFormat kHdrRgb = hdr_rgb_fmt_;

    // 1. 3-MRT Aux G-Buffer pipelines (dn=R10G10B10A2_UNORM, vm=RGBA16F, alb=RGBA8 + reversed-Z depth)
    //    Opaque variant enables full hardware Early-Z / Hi-Z (no discard!); alpha variant handles foliage & own-car clip.
    auto make_aux_pipe = [&](SDL_GPUCullMode cull, SDL_GPUShader* fs) {
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = sizeof(scene::Vertex);
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, pos))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(scene::Vertex, normal))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(scene::Vertex, uv))};
        attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(scene::Vertex, color))};
        SDL_GPUColorTargetDescription cts[3]{};
        cts[0].format = dn_fmt_;
        cts[1].format = kHdr;
        cts[2].format = kCol;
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
        pi.target_info.color_target_descriptions = cts;
        pi.target_info.num_color_targets = 3;
        pi.target_info.has_depth_stencil_target = true;
        pi.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        return SDL_CreateGPUGraphicsPipeline(dev, &pi);
    };
    pipe_aux_back_ = make_aux_pipe(SDL_GPU_CULLMODE_BACK, fs_aux_);
    pipe_aux_none_ = make_aux_pipe(SDL_GPU_CULLMODE_NONE, fs_aux_);
    pipe_aux_front_ = make_aux_pipe(SDL_GPU_CULLMODE_FRONT, fs_aux_);
    pipe_aux_opaque_back_ = make_aux_pipe(SDL_GPU_CULLMODE_BACK, fs_aux_opaque_);
    pipe_aux_opaque_none_ = make_aux_pipe(SDL_GPU_CULLMODE_NONE, fs_aux_opaque_);
    pipe_aux_opaque_front_ = make_aux_pipe(SDL_GPU_CULLMODE_FRONT, fs_aux_opaque_);

    // 1B. Lightweight additive 3D car HDR emissive pipeline (headlights, taillights, brake rotors, exhaust flames)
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
    }

    // 2. Cascaded Shadow Map depth-only pipelines (D32_FLOAT, standard 0..1 depth, slope bias)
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

    // 2B. Smoke / dust / spray translucent AO veil pipeline (blends ao_blur_ toward 1.0 in front of opaque scenery)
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

    // 2C. Tier 3: Real 3D Toroidal Navier-Stokes Fluid Grid (128x24x128) + 262,144 GPU Particle SSBO + Weighted OIT!
    {
        // 2-MRT Weighted Blended OIT particle render pipeline (vertex-pull from GPU SSBO; zero vertex buffers!)
        SDL_GPUColorTargetDescription cts[2]{};
        // Attachment 0: RGBA16F additive weighted HDR radiance + weight
        cts[0].format = kHdr;
        cts[0].blend_state.enable_blend = true;
        cts[0].blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        cts[0].blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        cts[0].blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        // Attachment 1: RGBA8 exact Beer-Lambert transmittance T = prod(1 - alpha)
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
        // Full-res crisp ballistic droplets/gravel/snowflakes pipeline (tiny 1-3 px streaks directly onto HDR!)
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
        // Direct hardware-blend OIT composite onto cur_hdr: dst.rgb = src.rgb * 1 + dst.rgb * src.a (where src.a = T)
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

    // 8 Compute pipelines for the 3D Navier-Stokes solver + 262,144 GPU particle simulation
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
    if (stop) return fail("pipeline");

    // 3. Fullscreen HDR & Post-Processing pipelines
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
    pipe_ssgi_ = make_quad_pipe(dev, vs_quad_, fs_ssgi_, kHdrRgb);
    pipe_gtao_ = make_quad_pipe(dev, vs_quad_, fs_gtao_, kCol);
    pipe_bilat_ao_ = make_quad_pipe(dev, vs_quad_, fs_bilat_, kCol);
    pipe_bilat_hdr_ = make_quad_pipe(dev, vs_quad_, fs_bilat_, kHdrRgb);
    pipe_dof_ = make_quad_pipe(dev, vs_quad_, fs_dof_, kHdr);
    {
        // Hardware alpha-blend Pass 2 of DoF directly onto cur_hdr (eliminates 4K read+write ping-pong & skips in-focus px!)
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
    pipe_mblur_ = make_quad_pipe(dev, vs_quad_, fs_mblur_, kHdrRgb);
    pipe_bloom_down_ = make_quad_pipe(dev, vs_quad_, fs_bloom_down_, kHdrRgb);
    pipe_bloom_up_ = make_quad_pipe(dev, vs_quad_, fs_bloom_up_, kHdrRgb, false); // energy-conserving mix!
    pipe_composite_ = make_quad_pipe(dev, vs_quad_, fs_composite_, kCol);

    if (stop || !pipe_aux_back_ || !pipe_aux_none_ || !pipe_aux_front_ || !pipe_aux_opaque_back_ || !pipe_aux_opaque_none_ ||
        !pipe_aux_opaque_front_ || !pipe_emissive_ || !pipe_csm_back_ || !pipe_csm_none_ ||
        !pipe_half_prep_ || !pipe_half_hdr_ || !pipe_light_cull_ ||
        !pipe_shadow_eval_ || !pipe_lighting_ || !pipe_ssgi_ || !pipe_gtao_ || !pipe_veil_ || !pipe_spray_ ||
        !pipe_spray_drops_ || !pipe_spray_comp_ || !pipe_bilat_ao_ || !pipe_bilat_hdr_ || !pipe_dof_ ||
        !pipe_dof_comp_ || !pipe_dof_coc_ || !pipe_mblur_tile_ || !pipe_mblur_ || !pipe_bloom_down_ || !pipe_bloom_up_ ||
        !pipe_composite_ || !pipe_autoexp_ ||
        !pipe_fluid_advect_ || !pipe_fluid_curl_ || !pipe_fluid_vort_ || !pipe_fluid_div_ || !pipe_fluid_jacobi_ ||
        !pipe_fluid_project_ || !pipe_part_spawn_ || !pipe_part_step_)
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

    // 3D Toroidal fluid grid textures (128x24x128) + 262,144-particle GPU SSBO (16 MB)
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
        pbi.size = kMaxGpuParticles * 64u; // 8 MB GPU-resident particle SSBO
        part_buf_ = SDL_CreateGPUBuffer(dev, &pbi);

        SDL_GPUBufferCreateInfo abi{};
        abi.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        abi.size = kMaxGpuParticles * 2u * sizeof(uint32_t); // compacted alive mist + drop IDs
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

    // 4. Static dummy textures + persistent 1x1 auto-exposure state + exact nearest clamp sampler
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

bool CinemaPass::ensure_targets(int pw, int ph, bool need_aux, bool need_csm, bool need_ao, bool need_dof,
                                bool need_mblur, bool need_tier3, bool need_fluid, bool need_bloom) {
    SDL_GPUDevice* dev = ctx_.device();
    if (!dev) return false;
    if (pw != w_ || ph != h_) {
        release_targets();
        w_ = pw, h_ = ph;
        has_prev_ = false;
    }

    const int hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);
    const SDL_GPUTextureUsageFlags rt = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    constexpr SDL_GPUTextureFormat kHdr = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    const SDL_GPUTextureFormat kHdrRgb = hdr_rgb_fmt_;
    constexpr SDL_GPUTextureFormat kCol = GpuContext::kColorFormat;

    if (!hdr_a_) hdr_a_ = make_tex(dev, kHdrRgb, rt, pw, ph);
    if (!hdr_b_) hdr_b_ = make_tex(dev, kHdrRgb, rt, pw, ph);

    if (need_aux) {
        const SDL_GPUTextureUsageFlags du = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (!aux_dn_) aux_dn_ = make_tex(dev, dn_fmt_, rt, pw, ph);
        if (!aux_vm_) aux_vm_ = make_tex(dev, kHdr, rt, pw, ph);
        if (!aux_alb_) aux_alb_ = make_tex(dev, kCol, rt, pw, ph);
        if (!aux_depth_) aux_depth_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, du, pw, ph);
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
        if (!dof_src_) dof_src_ = make_tex(dev, kHdr, rt, hw, hh);
        if (!dof_coc_tmp_) dof_coc_tmp_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16_FLOAT, rt, hw, hh);
        if (!dof_coc_) dof_coc_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16_FLOAT, rt, hw, hh);
        if (!dof_out_) dof_out_ = make_tex(dev, kHdr, rt, hw, hh);
    }
    if (need_mblur) {
        const int tw = std::max((pw + 15) / 16, 1);
        const int th = std::max((ph + 15) / 16, 1);
        if (!mblur_tile_h_) mblur_tile_h_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, tw, hh);
        if (!mblur_tile_) mblur_tile_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, tw, th);
        if (!mblur_neigh_) mblur_neigh_ = make_tex(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT, rt, tw, th);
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
        // Soft mist/dust OIT capped <= 1280x720 (mist puffs are 30-80px soft clouds -> 2.25x 4K ROP win; droplets stay native 4K!)
        const float sc = (hh > 720) ? (720.0f / float(hh)) : 1.0f;
        spray_w_ = std::max(int(std::lround(float(hw) * sc)), 1);
        spray_h_ = std::max(int(std::lround(float(hh) * sc)), 1);
        if (!spray_accum_) spray_accum_ = make_tex(dev, kHdr, rt, spray_w_, spray_h_);
        if (!spray_reveal_) spray_reveal_ = make_tex(dev, kCol, rt, spray_w_, spray_h_);
    }
    if (need_bloom) {
        int bw = hw, bh = hh;
        for (int i = 0; i < kBloomMips; ++i) {
            bloom_w_[i] = bw, bloom_h_[i] = bh;
            if (!bloom_[i]) bloom_[i] = make_tex(dev, kHdrRgb, rt, bw, bh);
            if (!bloom_up_[i]) bloom_up_[i] = make_tex(dev, kHdrRgb, rt, bw, bh);
            bw = std::max(bw / 2, 1), bh = std::max(bh / 2, 1);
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
    dt.store_op = SDL_GPU_STOREOP_STORE; // stored exact D32_FLOAT depth eliminates FP16 quantization moire everywhere!
    dt.clear_depth = 0.0f; // reversed-Z
    dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    dt.cycle = true;

    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, cts, 3, &dt);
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
            const bool is_car_glass = allow_car_glass &&
                                      (prim.flags & (scene::kAlphaBlend | scene::kGlass)) &&
                                      !(prim.flags & (scene::kAdditive | scene::kAlphaOnly | scene::kMultiplyDest | scene::kDepthOnly));
            if (prim.flags & (scene::kAlphaBlend | scene::kAdditive | scene::kNoDepthWrite | scene::kAlphaOnly |
                              scene::kMultiplyDest | scene::kDepthOnly)) {
                // Only track scenery (cinema_class == 0) has alpha-tested foliage cutouts; cars NEVER do!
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
                SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                bound_model = item.model;
            }
            const float aref = (prim.flags & scene::kAlphaTest) ? (prim.alpha_ref >= 0.0f ? prim.alpha_ref : opt.alpha_ref)
                                                                : (is_car_glass ? 0.14f : 0.0f);
            const bool use_early_z = (aref <= 0.0f) && !is_own_car && !mesh_near_far_clip;
            SDL_GPUGraphicsPipeline* want_pipe = use_early_z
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
                    mat_class = 2.0f; // car glass: crisp exterior occluder, dark tinted
                    roughness = 0.06f;
                    metal_or_wet = 0.0f;
                } else if (prim.flags & scene::kFullAlphaAll) {
                    // GT4 PS2 hardware (TEST.DATE / DATM=0) skips reflections where frame alpha == 0x80 (1.0):
                    // kFullAlphaAll primitives are matte non-reflective diffusers, plastic trim, tires, and lamp housings!
                    mat_class = 0.85f; // is_car=true (receives scenery-on-car shadows), is_car_paint=false (matte!)
                    roughness = 0.84f;
                    metal_or_wet = 0.0f;
                } else if (prim.flags & scene::kFrameAlpha) {
                    // GT4 painted car bodies store per-pixel clearcoat reflectivity in tex.a * v_color.a
                    // (0 < alpha < 0x80 = glossy paint; alpha == 0 or alpha == 0x80 = matte trim/plates/vents!)
                    mat_class = 1.0f;
                    roughness = 0.22f;
                    metal_or_wet = 0.85f;
                    use_frame_alpha_gloss = 1.0f;
                } else if (prim.flags & (scene::kTintable | scene::kEnvironmentMap)) {
                    mat_class = 1.0f;
                    roughness = 0.22f;
                    metal_or_wet = 0.80f;
                } else {
                    mat_class = 0.85f; // matte plastic diffusers / tires / interior trim (never glossy chrome!)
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
            fu.inv_res[2] = 0.0f;
            fu.inv_res[3] = 0.0f;
            if (is_car_vis && prim.material.valid && !(prim.flags & scene::kUnlit)) {
                // Normalize diffuse tint by its max channel so neutral grey material diffuse (e.g. 0.5, 0.5, 0.5)
                // preserves full paint texture albedo while Pat0-tinted diffuse (e.g. 0.9, 0.1, 0.1) still tints cleanly!
                const float dmax = std::max({prim.material.diffuse[0], prim.material.diffuse[1], prim.material.diffuse[2]});
                if (dmax > 0.02f) {
                    fu.mat_diff[0] = std::clamp(prim.material.diffuse[0] / dmax, 0.0f, 1.0f);
                    fu.mat_diff[1] = std::clamp(prim.material.diffuse[1] / dmax, 0.0f, 1.0f);
                    fu.mat_diff[2] = std::clamp(prim.material.diffuse[2] / dmax, 0.0f, 1.0f);
                } else {
                    fu.mat_diff[0] = fu.mat_diff[1] = fu.mat_diff[2] = 1.0f;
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

    // Draw cars FIRST (front-to-back Early-Z occluders) and track scenery SECOND so hardware Early-Z/Hi-Z
    // skips 25-40% of full-4K course shading hidden behind the racing pack!
    for (int phase = 0; phase < 2; ++phase) {
        for (const DrawItem& item : items) {
            if (!item.model || !item.model->valid() || item.background || item.helper || item.late ||
                item.depth_reset || item.spin_mask_shape || item.alpha < 0.99f || item.cinema_class == 2 ||
                item.cinema_class == 4)
                continue;
            const bool is_car_vis = (item.cinema_class == 1 || item.cinema_class == 3);
            if ((phase == 0) != is_car_vis) continue;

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

    SDL_EndGPURenderPass(pass);
}

void CinemaPass::encode_emissive(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* hdr_target, const Mat4& view,
                                 const Mat4& proj, const Vec3& eye, std::span<const DrawItem> items,
                                 const DrawOptions& opt) {
    if (!pipe_emissive_ || !aux_depth_) return;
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
        dt.texture = aux_depth_;
        dt.load_op = SDL_GPU_LOADOP_LOAD;
        dt.store_op = SDL_GPU_STOREOP_STORE;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.cycle = false;
        pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
        set_vp(pass, w_, h_);
        SDL_BindGPUGraphicsPipeline(pass, pipe_emissive_);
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
                // Car reflection/clearcoat passes use kEnvironmentMap or env_kind != 0 (and/or kDestAlphaAdd): NEVER treat them as emissive!
                if ((prim.flags & (scene::kEnvironmentMap | scene::kDestAlphaAdd | scene::kGlass)) || prim.env_kind != 0) continue;
                // Additive car glows (glowing brake rotors, exhaust flames) live on accessory items (cinema_class == 3), never painted bodies!
                const bool is_add = (item.cinema_class == 3) && (prim.flags & scene::kAdditive) != 0;
                float er = 0.0f, eg = 0.0f, eb = 0.0f;
                if (!is_add && prim.material.valid && !(prim.flags & scene::kUnlit)) {
                    er = prim.material.emission[0] + prim.material.lamp_emission[0] * item.lamp;
                    eg = prim.material.emission[1] + prim.material.lamp_emission[1] * item.lamp;
                    eb = prim.material.emission[2] + prim.material.lamp_emission[2] * item.lamp;
                }
                if (!is_add && std::max({er, eg, eb}) <= 0.45f) continue;

                begin_if_needed();
                if (item.model != bound_model) {
                    SDL_GPUBufferBinding vb{item.model->vertex_buffer(), 0};
                    SDL_GPUBufferBinding ib{item.model->index_buffer(), 0};
                    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                    SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                    bound_model = item.model;
                }
                if (!pushed_vert) {
                    EmissiveVertUBO vu{};
                    vu.mvp = vp * world;
                    vu.model = world;
                    vu.normal_mat = normal_matrix_3x3(world);
                    // Pack car world-space forward direction (-Z column of item.transform) into column 3 of normal_mat
                    // so cinema_emissive.frag can distinguish forward headlights from side/roof backlit race number panels!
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
                fu.params[3] = textured ? 1.0f : 0.0f;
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

    // 2 specialized dynamic car shadow maps (no scenery CSM -> zero Vls0 tree-zone popping + locked 120 Hz!):
    //   [0] Dynamic Cars Focus Pack (r=32m, 1536, 4.17 cm texels) — 64 m diameter covers the racing pack!
    //   [1] Dynamic Cars Distant Pack (r=100m, 1024, 19.5 cm texels) — seamless constant-road-bias handoff!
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

        // Texel-snapped orthographic light view prevents shadow edge swimming as camera/car moves!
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
                    SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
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

void CinemaPass::encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src_color, SDL_GPUTexture* dst_color,
                        bool src_is_hdr, int pw, int ph, int cap_w, int cap_h, const Mat4& view, const Mat4& proj,
                        const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt, bool cycle) {
    const CinemaOptions& ci = opt.cinema;
    if (!ci.any() || pw <= 0 || ph <= 0) return;
    if (!ensure_pipelines()) return;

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

    const Mat4 cur_vp = proj * view;
    const bool eye_jump = has_prev_ && length(eye - prev_eye_) > 8.0f;
    const bool use_prev_vp = has_prev_ && !ci.camera_cut && !eye_jump;
    const bool do_mblur = ci.tier2 && ci.motion_blur && use_prev_vp;

    // Tier 1 solo AND Tier 3 (for real forward-HDR 3D lamps) both use the Fraunhofer diffraction bloom pyramid!
    const bool need_bloom_chain = do_bloom || do_tier3;
    if (!ensure_targets(pw, ph, need_aux, do_shadows, do_ao, do_dof, do_mblur, do_tier3, do_tier4, need_bloom_chain)) return;

    SDL_GPUSampler* lin_clamp = ctx_.sampler(true, true, true);
    SDL_GPUSampler* cube_samp = ctx_.sampler(true, true, false);
    const int hw = std::max(pw / 2, 1), hh = std::max(ph / 2, 1);

    // Initialize static dummy black & cubemap textures once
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

    // 1. Sample src_color directly with exact active-rect UV scaling (eliminates 4K 66 MB full-frame copy!)
    (void)src_is_hdr;
    SDL_GPUTexture* scene_src = src_color;

    // 2. 3-MRT Aux G-Buffer (view normals + depth + screen velocity + roughness/class + albedo + stored reversed-Z depth)
    const float mblur_dt_clamped = std::clamp(ci.frame_dt, 1.0f / 240.0f, 1.0f / 24.0f);
    const float mblur_base_shutter = std::clamp((1.0f / 120.0f) / mblur_dt_clamped, 0.25f, 1.8f);
    const float mblur_shutter_scale = ci.on_board ? (mblur_base_shutter * 0.65f) : mblur_base_shutter;
    const float mblur_max_uv = ci.on_board ? 0.017f : 0.028f;
    const float mblur_car_cap_uv = ci.on_board ? 0.0032f : 0.0045f;
    const float p22_early = proj.at(2, 2);
    const float p23_early = proj.at(2, 3);
    if (need_aux) {
        encode_aux(cmd, view, proj, eye, items, opt, use_prev_vp, prev_vp_);

        // 2B. Single-pass Half-Res G-Buffer & Pre-Decoded Velocity Prep (hw x hh, 3 MRTs: half_dn_, half_depth_, half_vel_)
        //     Feeds all 6 bilateral passes, GTAO, Shadow Eval, SSGI, Tiled Light Cull, TileMax, and MBlur from L2 cache!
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
            SDL_GPUTextureSamplerBinding htbs[3]{{aux_dn_, nearest_clamp_}, {aux_vm_, nearest_clamp_}, {aux_depth_, nearest_clamp_}};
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
        }
    }
    prev_vp_ = cur_vp;
    prev_eye_ = eye;
    has_prev_ = true;

    // Normalize sun direction (prefer GT4's authored Env0 shadow angle for CSM so dynamic tree/car shadows align
    // directly on top of GT4's baked terrain shadows instead of offsetting beside them!)
    Vec3 sun_w = ci.has_shadow_dir && length(ci.shadow_dir) > 1e-4f
                     ? normalize(ci.shadow_dir)
                     : (length(opt.light_dir) > 1e-4f ? normalize(opt.light_dir) : Vec3{0.4f, 0.8f, 0.4f});
    if (sun_w.y < 0.14f) sun_w = normalize(Vec3{sun_w.x, 0.14f, sun_w.z});
    Vec3 sun_v{view.at(0, 0) * sun_w.x + view.at(0, 1) * sun_w.y + view.at(0, 2) * sun_w.z,
               view.at(1, 0) * sun_w.x + view.at(1, 1) * sun_w.y + view.at(1, 2) * sun_w.z,
               view.at(2, 0) * sun_w.x + view.at(2, 1) * sun_w.y + view.at(2, 2) * sun_w.z};
    sun_v = length(sun_v) > 1e-4f ? normalize(sun_v) : Vec3{0.0f, 0.5f, -0.866f};

    // 3. 2 Dynamic Car Shadow Maps (Focus Pack 1536 + Distant Pack 1024, texel-snapped!)
    Mat4 csm_vp[kCsmCount] = {Mat4::identity(), Mat4::identity()};
    float csm_texel[kCsmCount] = {0.04f, 0.19f};
    float csm_inv_z[kCsmCount] = {1.0f / 149.0f, 1.0f / 279.0f};
    if (do_shadows) {
        encode_csm(cmd, view, eye, sun_w, items, opt, csm_vp, csm_texel, csm_inv_z);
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
    SDL_GPUTexture* depth_b = aux_depth_ ? aux_depth_ : dummy_black_;
    SDL_GPUTexture* hdn_b = half_dn_ ? half_dn_ : (aux_dn_ ? aux_dn_ : ctx_.white_texture());
    SDL_GPUTexture* hdepth_b = half_depth_ ? half_depth_ : dummy_black_;
    SDL_GPUTexture* hvel_b = half_vel_ ? half_vel_ : dummy_black_;
    const float bilat_scale = std::clamp(float(ph) / 1080.0f, 1.0f, 2.0f);

    auto run_bilat = [&](SDL_GPUGraphicsPipeline* pipe, SDL_GPUTexture* src, SDL_GPUTexture* dst, float dx, float dy,
                         float depth_sigma, float norm_pow) {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = dst;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, hw, hh);
        SDL_BindGPUGraphicsPipeline(p, pipe);
        SDL_GPUTextureSamplerBinding tbs[2]{{src, lin_clamp}, {hdn_b, lin_clamp}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);
        BilatUBO u{};
        u.dir_step[0] = dx / float(hw);
        u.dir_step[1] = dy / float(hh);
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

    // 3b. Half-Res Car Shadow Evaluation + 9x9 Depth/Normal-Aware Separable Bilateral Blur!
    //     Feathers grazing-angle (5°-12°) road shadows cleanly in screen space while stopping crisply at car bodies.
    SDL_GPUTexture* shadow_tex = ctx_.white_texture();
    if (do_shadows && sh_raw_ && sh_tmp_ && sh_blur_) {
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
    }

    // 3c. 32x32 Tiled Dynamic Light Culling Compute Pass (48 lights -> RG32_UINT tile bitmask in <0.02 ms!)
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
        }
        SDL_PushGPUComputeUniformData(cmd, 0, &lcu, sizeof(lcu));
        SDL_DispatchGPUCompute(cp, ltw, lth, 1);
        SDL_EndGPUComputePass(cp);
        light_mask_b = light_mask_;
    }

    // 4. Deferred Linear HDR PBR Lighting Pass -> writes clean linear RGBA16F into `hdr_a_`!
    {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = hdr_a_;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, pw, ph);
        SDL_BindGPUGraphicsPipeline(p, pipe_lighting_);

        SDL_GPUTexture* dn_b = aux_dn_ ? aux_dn_ : ctx_.white_texture();
        SDL_GPUTexture* vm_b = aux_vm_ ? aux_vm_ : ctx_.white_texture();
        SDL_GPUTexture* alb_b = aux_alb_ ? aux_alb_ : ctx_.white_texture();
        SDL_GPUTexture* env_b = opt.env_cube ? opt.env_cube : dummy_cube_;

        SDL_GPUTextureSamplerBinding tbs[8]{
            {scene_src, lin_clamp}, {dn_b, lin_clamp}, {vm_b, lin_clamp}, {alb_b, lin_clamp},
            {shadow_tex, lin_clamp}, {env_b, cube_samp}, {depth_b, nearest_clamp_}, {light_mask_b, nearest_clamp_}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 8);

        LightingUBO u{};
        u.inv_view = inv_view;
        u.proj = proj;
        const int n_cars_occ = std::clamp(ci.car_shade_count, 0, 6);
        u.sh_info[0] = 1.0f / float(hw);
        u.sh_info[1] = 1.0f / float(hh);
        u.sh_info[2] = float(n_cars_occ);
        u.sh_info[3] = 0.0f;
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
                u.light_dir[i][0] = L.dir.x;
                u.light_dir[i][1] = L.dir.y;
                u.light_dir[i][2] = L.dir.z;
                u.light_dir[i][3] = L.cos_outer;
                u.light_col[i][0] = L.rgb[0];
                u.light_col[i][1] = L.rgb[1];
                u.light_col[i][2] = L.rgb[2];
                u.light_col[i][3] = L.cos_inner;
            }
            nl = cnt;
        }
        u.sky_color[3] = float(nl);

        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
    }

    // 4B. Lightweight 3D HDR Emissive Pass (car headlights, taillights, brake rotors, exhaust flames) onto hdr_a_!
    if (do_tier3) {
        encode_emissive(cmd, hdr_a_, view, proj, eye, items, opt);
    }

    // 6. Tier 2A: Zero-Moire Half-res GTAO (exact 32-bit D32_FLOAT depth!) + resolution-scaled 2-pass bilateral blur
    SDL_GPUTexture* ao_tex = ctx_.white_texture();
    if (do_ao) {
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

        run_bilat(pipe_bilat_ao_, ao_raw_, ao_tmp_, bilat_scale, 0.0f, 0.08f, 8.0f);
        run_bilat(pipe_bilat_ao_, ao_tmp_, ao_blur_, 0.0f, bilat_scale, 0.08f, 8.0f);

        // Smoothly attenuate hidden-background GTAO wherever thick dust / smoke / water spray veils cover scenery!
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
                SDL_BindGPUIndexBuffer(vp_pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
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
    }

    // 7. Tier 3: Half-res Screen-Space Global Illumination (SSGI, L2-resident half_hdr_ + half_dn_ + half_depth_!)
    SDL_GPUTexture* gi_tex = dummy_black_;
    if (do_ssgi) {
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

        run_bilat(pipe_bilat_hdr_, gi_raw_, gi_tmp_, 1.5f * bilat_scale, 0.0f, 0.10f, 6.0f);
        run_bilat(pipe_bilat_hdr_, gi_tmp_, gi_blur_, 0.0f, 1.5f * bilat_scale, 0.10f, 6.0f);
        gi_tex = gi_blur_;
    }

    SDL_GPUTexture* cur_hdr = hdr_a_;
    SDL_GPUTexture* alt_hdr = hdr_b_;
    auto swap_hdr = [&] { std::swap(cur_hdr, alt_hdr); };

    // 7B. F9 (Tier 4): Real 3D Toroidal Navier-Stokes GPU Fluid Grid (128x24x128) + 131,072 GPU-Resident Particles!
    //     - Moving cars act as solid 3D obstacles + diffuser/wingtip vortex generators in an incompressible fluid grid!
    //     - 131,072 GPU particles (heavy bow-wave/tread drops + Weber-atomized fluid motes) advected directly by the grid!
    //     - Split into half-res 2-MRT Weighted Blended OIT mist + full-res crisp ballistic droplets/gravel/snowflakes!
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

        // Focus point anchors the 64 m x 7.68 m x 64 m toroidal 3D fluid volume around the active pack!
        Vec3 anchor = ff.has_focus ? ff.focus_pos : (ci.has_focus_pos ? ci.focus_pos : eye);
        const int new_ox = int(std::floor(anchor.x / kDx)) - kFluidNx / 2;
        // Anchor floor ~1.6 m below anchor car so road lies around layer 5 and plumes have ~6 m headroom above!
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
            // Large teleport/track reload -> clean reset
            if (dmx > kFluidNx / 2 || dmy > kFluidNy / 2 || dmz > kFluidNz / 2) do_reset = true;
        }

        const float sim_dt = (ff.sim_dt > 0.0f) ? std::clamp(ff.sim_dt, 1.0f / 240.0f, 1.0f / 25.0f) : 0.0f;
        const bool step_sim = do_reset || (sim_dt > 1e-5f);

        // Compute total wheel activity to size GPU spawn burst smoothly across 60Hz/120Hz!
        float total_w_act = 0.0f;
        const int n_wheels = std::clamp(ff.wheel_count, 0, kMaxFluidWheels);
        for (int i = 0; i < n_wheels; ++i) {
            total_w_act += ff.wheels[i].intensity * (ff.wheels[i].is_rear > 0.5f ? 1.0f : 0.48f);
        }
        // Dry-track / idle early-out: when no wheels have emitted spray/dust/smoke within the max particle lifetime
        // (4.2 s), skip ALL 16 fluid compute dispatches + 262k particle draws + OIT composite (0.00 ms on dry tracks!).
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
        // Scale spawn rate so 131k pool stays lush for both 2-car rally stages and 6-car wet packs without 4K overdraw!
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

            // Pass 1: RK2 Semi-Lagrangian Velocity Advection + Car Obstacles + Diffuser/Tire Forcing (vel_a -> vel_b)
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

            // Pass 2: 3D Curl / Vorticity (vel_b -> curl)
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

            // Pass 3: Vorticity Confinement (vel_b, curl -> vel_a)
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

            // Pass 4: Divergence (vel_a -> div)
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

            // Pass 5: 6 Anisotropic 3D Poisson Pressure Jacobi Iterations (pres_a <-> pres_b)
            constexpr int kJacobiIters = 6;
            for (int it = 0; it < kJacobiIters; ++it) {
                FluidPassUBO jpu = pu;
                if (do_reset && it == 0) jpu.cell_dt[3] = -1.0f; // cleanly zero pressure field on reset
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

            // Pass 6: Incompressible Projection (vel_a, pres_a -> vel_b, then swap so vel_a holds divergence-free velocity!)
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

            // Pass 7A: Spawn fresh GPU particles FIRST (marked with +256 just-spawned flag so Pass 7B compacts cleanly!)
            if (spawn_count > 0 && !do_reset) {
                SDL_GPUStorageBufferReadWriteBinding rwb{part_buf_, false, 0, 0, 0};
                SDL_GPUComputePass* cp = SDL_BeginGPUComputePass(cmd, nullptr, 0, &rwb, 1);
                SDL_BindGPUComputePipeline(cp, pipe_part_spawn_);
                SDL_PushGPUComputeUniformData(cmd, 0, &su, sizeof(su));
                SDL_DispatchGPUCompute(cp, (spawn_count + 255u) / 256u, 1, 1);
                SDL_EndGPUComputePass(cp);
                part_cursor_ = (part_cursor_ + spawn_count) % kMaxGpuParticles;
            }

            // Reset 32-byte indirect draw counts ({6, 0, 0, 0, 6, 0, 0, 0}) before compaction
            if (part_ind_tb_ && part_ind_buf_) {
                SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
                SDL_GPUTransferBufferLocation src{part_ind_tb_, 0};
                SDL_GPUBufferRegion dst{part_ind_buf_, 0, 32u};
                SDL_UploadToGPUBuffer(cp, &src, &dst, false);
                SDL_EndGPUCopyPass(cp);
            }

            // Pass 7B: Advect all alive GPU particles + workgroup-batched stream compaction into mist/drop indirect lists!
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

        // Shared lighting UBO for both Pass 9A (Half-Res Mist/Dust OIT) and Pass 9C (Full-Res Crisp Droplets/Gravel!)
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

        // Pass 9A: Half-Res (hw x hh) 2-MRT Weighted Blended OIT for Soft Mist / Dust / Snow / Smoke (4x 4K ROP speedup!)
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
            ru.sky_color[3] = 0.0f; // pass_mode = 0 (soft mist/dust/snow/smoke only)
            SDL_PushGPUVertexUniformData(cmd, 0, &ru, sizeof(ru));

            SprayFragUBO fu{};
            fu.inv_res[0] = 1.0f / float(spray_w_);
            fu.inv_res[1] = 1.0f / float(spray_h_);
            fu.inv_res[2] = 0.1f;
            fu.proj_info[0] = p22;
            fu.proj_info[1] = p23;
            fu.proj_info[2] = 1.0f; // hdepth_b is already linearized half-res L2-resident R32F depth!
            SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));

            SDL_DrawGPUPrimitivesIndirect(p, part_ind_buf_, 0, 1);
            SDL_EndGPURenderPass(p);
        }

        // Pass 9B + 9C fused into ONE render pass onto cur_hdr (load_op = LOAD, zero 4K ping-pong, zero cur_hdr read!):
        //   9B: Hardware-blended OIT composite of half-res mist/dust (discards 80%+ empty pixels!)
        //   9C: Full-res crisp ballistic water droplets / gravel / snowflakes directly on top!
        {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = cur_hdr;
            ct.load_op = SDL_GPU_LOADOP_LOAD;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            ct.cycle = false;
            SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            set_vp(p, pw, ph);

            // 9B: Hardware-blended OIT mist composite
            SDL_BindGPUGraphicsPipeline(p, pipe_spray_comp_);
            SDL_GPUTextureSamplerBinding tbs[2]{{spray_accum_, lin_clamp}, {spray_reveal_, lin_clamp}};
            SDL_BindGPUFragmentSamplers(p, 0, tbs, 2);
            const float comp_p[4] = {1.0f, 0.0f, 0.0f, 0.0f};
            SDL_PushGPUFragmentUniformData(cmd, 0, comp_p, sizeof(comp_p));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);

            // 9C: Crisp ballistic droplets/gravel/snowflakes directly in the same render pass!
            if (pipe_spray_drops_) {
                SDL_BindGPUGraphicsPipeline(p, pipe_spray_drops_);
                SDL_GPUBuffer* vbufs[2] = {part_buf_, part_alive_buf_};
                SDL_BindGPUVertexStorageBuffers(p, 0, vbufs, 2);
                SDL_GPUTextureSamplerBinding tb{depth_b, nearest_clamp_};
                SDL_BindGPUFragmentSamplers(p, 0, &tb, 1);

                ru.cam_right[3] = 1.0f / float(pw);
                ru.cam_up[3] = 1.0f / float(ph);
                ru.sky_color[3] = 1.0f; // pass_mode = 1 (crisp ballistic drops/gravel/snowflakes only)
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
    }

    // 8. Circular Bokeh DoF: Zero-Moire 5-Pass Half-Res Signed-CoC Optical Bokeh DoF
    //    Pass 0 (prefilter + CoC) -> Pass 3/4 (separable near-CoC dilation BlurCoC1/2) -> Pass 1 (bokeh + CA) -> Pass 2 (tent up)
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

        // Pass 0: Half-res 2x2 anti-aliased prefilter + signed CoC pack -> dof_src_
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

        // Pass 3: Horizontal separable near-field CoC dilation -> dof_coc_tmp_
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

        // Pass 4: Vertical separable near-field CoC dilation -> dof_coc_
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

        // Pass 1: Half-res 20-32 tap circular bokeh gather + subtle optical chromatic fringe -> dof_out_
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

        // Pass 2: Exact 4-tap bilinear tent bokeh composite hardware-blended directly onto cur_hdr (zero 4K ping-pong!)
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
    }

    // 9. Tile-Based Motion Blur: 1/16-Res Separable TileMaxH -> TileMaxV -> NeighborMaxVel + Adaptive Gather
    //    Uses tighter shutter profile when driving onboard vs. full cinematic replay shutter!
    if (do_mblur && mblur_tile_h_ && mblur_tile_ && mblur_neigh_ && pipe_mblur_tile_) {
        const int tw = std::max((pw + 15) / 16, 1);
        const int th = std::max((ph + 15) / 16, 1);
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
        run_tile(hvel_b, mblur_tile_h_, hw, hh, tw, hh, 0.0f);
        run_tile(mblur_tile_h_, mblur_tile_, tw, hh, tw, th, 1.0f);
        run_tile(mblur_tile_, mblur_neigh_, tw, th, tw, th, 2.0f);

        SDL_GPUColorTargetInfo ct{};
        ct.texture = alt_hdr;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = true;
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, pw, ph);
        SDL_BindGPUGraphicsPipeline(p, pipe_mblur_);
        SDL_GPUTextureSamplerBinding tbs[6]{
            {cur_hdr, lin_clamp}, {depth_b, nearest_clamp_}, {aux_vm_, lin_clamp},
            {mblur_neigh_, nearest_clamp_}, {hdepth_b, nearest_clamp_}, {hvel_b, nearest_clamp_}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 6);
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
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
        swap_hdr();
    }

    // 10. Fraunhofer Diffraction Progressive Bloom Pyramid (7 mips, log-domain firefly clamp + per-mip RGB dispersion)
    //     Longer red wavelengths diffract wider (outer mips warm-weighted) while inner mips stay tight and neutral-crisp!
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
            u.texel[2] = 1.0f; // cur_hdr is always linear RGBA16F
            u.texel[3] = do_tier3 ? 1.0f : 0.0f; // Tier 3: energy-preserving HDR downsample (no Karis headlight crushing!)
            u.params[0] = float(i);
            // Tier 3: at night keep neon signs/streetlamps/windows blooming (0.88+); in daylight stay strictly above
            // sunlit car paint & sky (1.45+, knee 0.25 -> onset 1.20) so only true HDR lamps and crisp sun glints bloom!
            u.params[1] = do_tier3 ? (ci.night_course ? 0.88f : 1.45f) : (ci.night_course ? 0.78f : 0.96f);
            u.params[2] = do_tier3 ? (ci.night_course ? 0.30f : 0.25f) : 0.22f;
            u.params[3] = do_tier3 ? (ci.night_course ? 0.65f : 0.0f) : (ci.night_course ? 1.8f : 0.45f);
            SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
            SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
            SDL_EndGPURenderPass(p);
        }

        if (active_mips > 1) {
            // Day/night scatter tightness: tight subtle photographic PSF in bright daylight, richer veil at night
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

                // Per-mip Fraunhofer RGB wavelength dispersion (blue tighter on inner mips, red wider on outer mips)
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
    }

    // 10B. Dual-Stage Physiological Auto-Exposure
    //      Single 16x16 compute workgroup (<0.005 ms, zero CPU readback): blends center-weighted HDR photometry with
    //      course global sky/sun reference EV so night stays dark and day stays sunlit while tunnels adapt smoothly!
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
    }

    // 11. Final Linear HDR -> Perceptual Rec.2020/ICtCp Tone Mapping Display Composite into `dst_color`!
    {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = dst_color;
        ct.load_op = (pw == cap_w && ph == cap_h) ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_LOAD;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = cycle && (pw == cap_w && ph == cap_h);
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        set_vp(p, pw, ph);
        SDL_BindGPUGraphicsPipeline(p, pipe_composite_);
        SDL_GPUTextureSamplerBinding tbs[6]{{cur_hdr, lin_clamp},   {ao_tex, lin_clamp},     {gi_tex, lin_clamp},
                                            {bloom_tex, lin_clamp}, {spray_T_tex, lin_clamp}, {autoexp_bind, nearest_clamp_}};
        SDL_BindGPUFragmentSamplers(p, 0, tbs, 6);

        // Preserve GT4's authored per-course/per-view post_grade exposure when View3D bypassed 8-bit post_grade for RGBA16F HDR!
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
        // Resolution-invariant physical Fraunhofer glare energy (subtle photographic PSF in daylight, richer at night)
        const float mip_norm = 1.0f / float(std::max(active_mips, 1));
        const float tier3_bloom_gain = ci.night_course ? (do_bloom ? 1.15f : 0.90f) : (do_bloom ? 0.65f : 0.45f);
        u.weights[2] = do_tier3 ? (tier3_bloom_gain * mip_norm) : (do_bloom ? (ci.night_course ? 0.26f : 0.18f) : 0.0f);
        u.weights[3] = do_tonemap ? 1.0f : 0.0f;
        u.params[0] = do_tier3 ? 1.0f : 0.0f;
        u.params[1] = hdr_exposure;
        u.params[2] = 0.0f;
        u.params[3] = 0.0f;
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
    }
}

} // namespace gt3r::render
