#pragma once

// View3D's optional rendering passes (DrawOptions::cinema), in four tiers each switched on by itself:
//   tier1: HDR, bloom and tone mapping: the picture in linear HDR (R11G11B10F where the device renders to it, else
//     RGBA16F), a 7-mip bloom, auto-exposure and ICtCp tone mapping.
//   tier2: ambient occlusion, depth of field and motion blur: three auxiliary targets (normals and depth, motion and
//     material, albedo), GTAO, a bokeh depth of field and motion blur over 16-pixel tiles.
//   tier3: lights, materials, shadows and SSGI: PBR materials (car paint's clear coat, the road), up to 48 point and
//     spot lights, two car shadow maps with a bilateral blur, screen-space global illumination.
//   tier4: volumetric spray: a 128x24x128 Navier-Stokes fluid grid that moves up to 131,072 spray particles.

#include "render/math3d.h"

#include <SDL3/SDL_gpu.h>
#include <atomic>
#include <memory>
#include <span>
#include <vector>

namespace gt3r::scene {
struct Primitive;
}

namespace gt3r::render {

class GpuContext;
class RtScene;
struct DrawItem;
struct DrawOptions;

// What the HDR emissive pass adds over a car's normally shaded surface.
struct CarEmission {
    enum Mode { None, Lamp, Glow } mode = None;
    Vec3 rgb{}; // Lamp only. Glow uses the texture and vertex colors.
};
CarEmission car_emission(const DrawItem& item, const scene::Primitive& prim, bool rt_on);

struct CinemaLight {
    Vec3 pos;
    float range = 25.0f;
    Vec3 dir{0.0f, -1.0f, 0.0f};       // a spotlight's direction (world, normalized)
    float cos_outer = -2.0f;           // a spotlight's outer cone (cosine); <= -1.5: a point light
    float rgb[3] = {1.0f, 1.0f, 1.0f}; // linear color times intensity
    float cos_inner = 0.90f;           // a spotlight's inner cone (cosine)
};

// A car in the spray's fluid grid: a moving box the air flows around, with a wake behind it.
struct CinemaFluidCar {
    Vec3 center{0.0f, 0.0f, 0.0f};
    float speed = 0.0f;
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float wake_intensity = 0.0f;
    Vec3 right{1.0f, 0.0f, 0.0f};
    float half_w = 0.92f;
    Vec3 up{0.0f, 1.0f, 0.0f};
    float half_h = 0.65f;
    Vec3 forward{0.0f, 0.0f, 1.0f};
    float half_l = 2.25f;
    float ground_y = 0.0f;
    float surface_kind = 0.0f; // 0 wet, 1 snow, 2 dirt, 3 dry (smoke)
    float load_bias = 0.0f;    // -1..1: the right wheels' share of the load minus the left's
};

// A wheel that throws spray: the fluid grid's tire jets and the particles start from it.
struct CinemaFluidWheel {
    Vec3 contact{0.0f, 0.0f, 0.0f};
    float tire_radius = 0.32f;
    Vec3 prev_contact{0.0f, 0.0f, 0.0f};
    float spin_speed = 0.0f; // |omega| * R (m/s)
    Vec3 car_vel{0.0f, 0.0f, 0.0f};
    float slip_speed = 0.0f; // rim speed - hub speed (+wheelspin, -lockup)
    Vec3 wheel_fwd{0.0f, 0.0f, 1.0f};
    float intensity = 0.0f;
    Vec3 wheel_right{1.0f, 0.0f, 0.0f};
    float load_factor = 1.0f; // the wheel's load from its suspension travel, 0.45..1.65
    float rgb[3] = {0.88f, 0.90f, 0.94f};
    float surface_kind = 0.0f; // 0 wet, 1 snow, 2 dirt, 3 dry (smoke)
    float side_sign = 1.0f;    // -1 left, 1 right
    float is_rear = 1.0f;      // 0 front, 1 rear
    float slip_angle = 0.0f;
    int car_slot = 0; // its car in CinemaFluidFrame::cars (whose box does not push the wheel's spray aside)
};

// One frame's input to the volumetric spray (race/volumetric_spray.h): the cars and wheels near the focus.
struct CinemaFluidFrame {
    static constexpr int kMaxCars = 8;
    static constexpr int kMaxWheels = 32;
    Vec3 focus_pos{0.0f, 0.0f, 0.0f};
    bool has_focus = false;
    bool reset = false;
    float sim_dt = 0.0f; // the physics time since the last frame (0 when paused)
    int car_count = 0;
    CinemaFluidCar cars[kMaxCars]{};
    int wheel_count = 0;
    CinemaFluidWheel wheels[kMaxWheels]{};
};

struct CinemaOptions {
    // The tiers (see the top of this file), each on by itself; all off by default.
    bool tier1 = false; // HDR, bloom, tone mapping
    bool tier2 = false; // ambient occlusion, depth of field, motion blur
    bool tier3 = false; // lights, materials, shadows, SSGI
    bool tier4 = false; // volumetric spray

    // Compute-shader BVH ray tracing tier (requires tier3; 0 = off, zero cost):
    //   1: Shadows only (half-res RT sun + headlight shadows)
    //   2: Standard (RT shadows + half-res glossy/wet RT reflections)
    //   3: Full (full-res RT shadows + reflections + half-res 1-bounce RTGI & RTAO)
    int rt_mode = 0;

    // The passes within the tiers: each runs when its tier is on and its flag is set (all are by default).
    bool bloom = true;
    bool tonemap = true;
    bool auto_exposure = true;
    bool gtao = true;
    bool motion_blur = true;
    bool bokeh_dof = true;
    bool pbr = true;
    bool shadows = true;
    bool dyn_lights = true;
    bool volumetrics = true;
    bool ssgi = true;
    bool glare = true;
    bool atmo = true;
    bool volumetric_spray = true;

    // Scene metadata
    bool wet_road = false;
    bool night_course = false;
    SDL_GPUTexture* road_sun = nullptr; // race-owned RoadSunMap, daylight only
    float road_sun_x = 0, road_sun_z = 0; // world corner
    float road_sun_scale = 1; // texels per metre
    bool on_board = false; // an on-board camera: motion blur's shutter shorter and its streaks capped lower
    bool has_shadow_dir = false;
    Vec3 shadow_dir{0.4f, 0.8f, 0.4f}; // toward the sun, from the course's own shadows, so the cars' fall the same way
    bool has_focus_pos = false;
    Vec3 focus_pos{0.0f, 0.0f, 0.0f};  // the followed car (world): the shadow maps are centered on it within 240 m

    // Up to six cars' shade from the course: xyz the car's position (world), w its shade, 0..1.
    int car_shade_count = 0;
    float car_shade[6][4] = {};

    // The depth of field on the followed car when DrawOptions::dof is off: its distance (m; 0.5 or less: none), f-number
    // and far plane.
    float auto_dof_focus = 0.0f;
    float auto_dof_fnumber = 3.2f;
    float auto_dof_far = 2000.0f;

    // The displayed frame's time (seconds): motion blur's shutter (taken as 1/240 to 1/24 s), the auto-exposure's pace.
    float frame_dt = 1.0f / 60.0f;

    // A camera cut this frame: no motion blur from the previous frame's camera.
    bool camera_cut = false;

    // This frame's lights (tier3), not owned.
    const std::vector<CinemaLight>* lights = nullptr;
    // This frame's spray input (tier4), not owned.
    const CinemaFluidFrame* fluid = nullptr;

    bool operator==(const CinemaOptions&) const = default;
    bool any() const { return tier1 || tier2 || tier3 || tier4; }
    // Blend GT3's tyre puffs once, after all effects which depend on the surface behind them.
    bool late_smoke() const { return tier3 || (tier2 && gtao); }
    bool needs_aux() const { return (tier2 && (gtao || motion_blur || bokeh_dof)) || tier3 || (tier4 && volumetric_spray); }
};

// The passes' shaders and pipelines: they depend on the device only, so one set serves every
// CinemaPass. GpuContext::prepare_cinema builds it on a background thread (on a Mac, Metal
// compiles its 39 pipelines, ~25 s the first time and quick once the system has cached them).
struct CinemaPipelines {
    // false (and nothing kept) when a shader or pipeline fails, or `stop` is set meanwhile.
    bool build(GpuContext& ctx, const std::atomic<bool>& stop);
    void release(SDL_GPUDevice* dev);

    // Shaders
    SDL_GPUShader* vs_quad_ = nullptr;
    SDL_GPUShader* vs_aux_ = nullptr;
    SDL_GPUShader* fs_aux_ = nullptr;
    SDL_GPUShader* fs_aux_opaque_ = nullptr;
    SDL_GPUShader* vs_emissive_ = nullptr;
    SDL_GPUShader* fs_emissive_ = nullptr;
    SDL_GPUShader* vs_shadow_ = nullptr;
    SDL_GPUShader* fs_shadow_ = nullptr;
    SDL_GPUShader* fs_shadow_eval_ = nullptr;
    SDL_GPUShader* fs_lighting_ = nullptr;
    SDL_GPUShader* fs_lighting_nort_ = nullptr; // (for frames without ray tracing)
    SDL_GPUShader* fs_ssgi_ = nullptr;
    SDL_GPUShader* fs_gtao_ = nullptr;
    SDL_GPUShader* vs_veil_ = nullptr;
    SDL_GPUShader* fs_veil_ = nullptr;
    SDL_GPUShader* vs_spray_ = nullptr;
    SDL_GPUShader* fs_spray_ = nullptr;
    SDL_GPUShader* fs_spray_drop_ = nullptr;
    SDL_GPUShader* fs_spray_comp_ = nullptr;
    SDL_GPUShader* fs_bilat_ = nullptr;
    SDL_GPUShader* fs_dof_ = nullptr;
    SDL_GPUShader* fs_mblur_tile_ = nullptr;
    SDL_GPUShader* fs_mblur_ = nullptr;
    SDL_GPUShader* fs_bloom_down_ = nullptr;
    SDL_GPUShader* fs_bloom_up_ = nullptr;
    SDL_GPUShader* fs_composite_ = nullptr;
    SDL_GPUShader* fs_half_prep_ = nullptr;
    SDL_GPUShader* fs_half_hdr_ = nullptr;

    // Pipelines
    SDL_GPUGraphicsPipeline* pipe_aux_back_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_aux_none_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_aux_front_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_aux_opaque_back_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_aux_opaque_none_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_aux_opaque_front_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_emissive_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_csm_back_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_csm_none_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_shadow_eval_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_lighting_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_lighting_nort_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_ssgi_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_gtao_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_veil_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_spray_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_spray_drops_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_spray_comp_ = nullptr;
    SDL_GPUComputePipeline* pipe_fluid_advect_ = nullptr;
    SDL_GPUComputePipeline* pipe_fluid_curl_ = nullptr;
    SDL_GPUComputePipeline* pipe_fluid_vort_ = nullptr;
    SDL_GPUComputePipeline* pipe_fluid_div_ = nullptr;
    SDL_GPUComputePipeline* pipe_fluid_jacobi_ = nullptr;
    SDL_GPUComputePipeline* pipe_fluid_project_ = nullptr;
    SDL_GPUComputePipeline* pipe_part_spawn_ = nullptr;
    SDL_GPUComputePipeline* pipe_part_step_ = nullptr;
    SDL_GPUComputePipeline* pipe_autoexp_ = nullptr;
    SDL_GPUComputePipeline* pipe_light_cull_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_half_prep_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_half_hdr_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bilat_ao_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bilat_hdr_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bilat_rgba16f_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dof_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dof_comp_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dof_coc_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_mblur_tile_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_mblur_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bloom_down_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bloom_up_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_composite_ = nullptr;
    SDL_GPUTextureFormat hdr_rgb_fmt_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT; // the HDR targets' (R11G11B10F where it renders)
    SDL_GPUTextureFormat dn_fmt_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;      // the normal/depth target's
};

// The ray tracing's compute pipelines, one set for the device like the passes' own. GpuContext::prepare_cinema builds them
// on the same thread when ray tracing is chosen (on a Mac, Metal compiles them for seconds the first time).
struct CinemaRtPipelines {
    static SDL_GPUComputePipeline* make(SDL_GPUDevice* dev, int index); // 0 to 3, in the order below

    // false (and nothing kept) when one fails, or `stop` is set meanwhile.
    bool build(SDL_GPUDevice* dev, const std::atomic<bool>& stop, SDL_GPUComputePipeline* (*make_one)(SDL_GPUDevice*, int));
    void release(SDL_GPUDevice* dev);

    SDL_GPUComputePipeline* pipe_rt_shadow_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_reflect_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_gi_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_temporal_ = nullptr;
};

// Bindings for the optional passes. Follow View3D's decision for the whole view, including the
// half-resolution targets: cycling them at supersampled sizes can cost several GiB per frame in flight.
// A pass that loads the previous contents must always use the same backing texture.
struct CinemaTargets {
    bool cycle;

    SDL_GPUColorTargetInfo color(SDL_GPUTexture* texture, SDL_GPULoadOp load = SDL_GPU_LOADOP_DONT_CARE,
                                 SDL_FColor clear = {}) const {
        SDL_GPUColorTargetInfo ct{};
        ct.texture = texture;
        ct.load_op = load;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.clear_color = clear;
        ct.cycle = cycle && load != SDL_GPU_LOADOP_LOAD;
        return ct;
    }

    SDL_GPUDepthStencilTargetInfo depth(SDL_GPUTexture* texture, float clear) const {
        SDL_GPUDepthStencilTargetInfo dt{};
        dt.texture = texture;
        dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_STORE;
        dt.clear_depth = clear;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.cycle = cycle;
        return dt;
    }

    SDL_GPUStorageTextureReadWriteBinding storage(SDL_GPUTexture* texture) const {
        return {texture, 0, 0, cycle, 0, 0, 0};
    }
};

// The shaders and pipelines (the bases) are copies of GpuContext::cinema_pipelines() and cinema_rt_pipelines(), not owned.
class CinemaPass : private CinemaPipelines, private CinemaRtPipelines {
public:
    explicit CinemaPass(GpuContext& ctx);
    ~CinemaPass();
    CinemaPass(const CinemaPass&) = delete;
    CinemaPass& operator=(const CinemaPass&) = delete;

    // Runs the tiers `opt.cinema` turns on over `src_color` (the picture pw x ph in a cap_w x cap_h target) and writes
    // the tone-mapped result to `dst_color` (pw x ph). `src_is_hdr`: View3D left out its grade (tier3), whose exposure
    // the tone mapping then applies. Returns the full-size depth written by this call, or null
    // when the auxiliary pass did not run. Owned by CinemaPass until the next encode.
    SDL_GPUTexture* encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src_color, SDL_GPUTexture* dst_color, bool src_is_hdr,
                           int pw, int ph, int cap_w, int cap_h, const Mat4& view, const Mat4& proj, const Vec3& eye,
                           std::span<const DrawItem> items, const DrawOptions& opt, bool cycle, bool mod_surfaces = false);

    // Valid only with a successful auxiliary depth result from this view.
    SDL_GPUTexture* normals() const { return aux_dn_; }
    SDL_GPUTexture* materials() const { return aux_vm_; }

    void reset_history() {
        has_prev_ = false;
        autoexp_initialized_ = false;
        rt_refl_hist_valid_ = false;
        rt_gi_hist_valid_ = false;
    }

private:
    bool ensure_aux_targets(int pw, int ph);
    bool ensure_pipelines();
    bool ensure_targets(int pw, int ph, bool need_aux, bool need_csm, bool need_ao, bool need_dof, bool need_mblur,
                        bool need_tier3, bool need_fluid, bool need_bloom, int rt_mode);
    // The spray's grid and particles, made on the first frame with it on (false: the device could not make them, and
    // this view draws without the spray).
    bool ensure_spray();
    void release_spray();
    void release_rt_targets();
    // Asks for the ray tracing pipelines and takes them once they are built. false: the device cannot make them, and
    // the view draws without ray tracing.
    bool ensure_rt_pipelines();
    void release_targets();
    void release_pipelines();

    void encode_aux(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                    std::span<const DrawItem> items, const DrawOptions& opt, bool has_prev_vp,
                    const Mat4& prev_vp, CinemaTargets targets);
    void encode_emissive(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* hdr_target, const Mat4& view, const Mat4& proj,
                         const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt);
    void encode_csm(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Vec3& eye, const Vec3& sun_dir,
                    std::span<const DrawItem> items, const DrawOptions& opt, Mat4 out_vp[2],
                    float out_texel[2], float out_inv_z[2], CinemaTargets targets);

    GpuContext& ctx_;
    int w_ = 0, h_ = 0;

    // The previous frame's camera, for motion vectors (an eye that moved more than 8 m counts as a cut).
    bool has_prev_ = false;
    Mat4 prev_vp_;
    Mat4 prev_view_;
    Vec3 prev_eye_;
    bool dummies_valid_ = false;
    bool autoexp_initialized_ = false;
    bool fluid_initialized_ = false;
    float fluid_active_timer_ = 0.0f; // > 0 while particles may be alive; 0: the spray's passes are skipped
    int fluid_org_[3] = {0, 0, 0};
    uint32_t fluid_frame_ = 0;
    uint32_t part_cursor_ = 0;

    // Stand-ins for unbound inputs (a 1x1 cube map, a 1x1 black picture) and a nearest, clamped sampler (depth).
    SDL_GPUTexture* dummy_cube_ = nullptr;
    SDL_GPUTexture* dummy_black_ = nullptr;
    SDL_GPUTexture* dummy_u32_ = nullptr;   // 1x1 RG32_UINT stand-in for light_mask_
    SDL_GPUTexture* autoexp_tex_ = nullptr; // 1x1 RGBA32F: the auto-exposure's state, kept between frames
    SDL_GPUSampler* nearest_clamp_ = nullptr;

    // The spray: a fluid grid that wraps around at its edges, the particles (on the GPU only), the mist drawn at
    // half resolution or less with weighted blended transparency, the droplets at full resolution.
    static constexpr int kFluidNx = 128;
    static constexpr int kFluidNy = 24;
    static constexpr int kFluidNz = 128;
    static constexpr uint32_t kMaxGpuParticles = 131072u;
    SDL_GPUTexture* fluid_vel_a_ = nullptr;   // 3D RGBA16F: velocity.xyz + solid.w
    SDL_GPUTexture* fluid_vel_b_ = nullptr;   // 3D RGBA16F: ping-pong velocity
    SDL_GPUTexture* fluid_curl_ = nullptr;    // 3D RGBA16F: vorticity.xyz + |omega|.w
    SDL_GPUTexture* fluid_div_ = nullptr;     // 3D R32F: velocity divergence
    SDL_GPUTexture* fluid_pres_a_ = nullptr;  // 3D R32F: pressure ping-pong
    SDL_GPUTexture* fluid_pres_b_ = nullptr;  // 3D R32F: pressure ping-pong
    SDL_GPUSampler* fluid_repeat_ = nullptr;  // linear, repeating: the grid's wrapping in the sampler
    SDL_GPUBuffer* part_buf_ = nullptr;         // the particles, 64 bytes each (8 MB)
    SDL_GPUBuffer* part_alive_buf_ = nullptr;   // the live mist and drop particles' indices (2 x 4 bytes each, 1 MB)
    SDL_GPUBuffer* part_ind_buf_ = nullptr;     // the mist's and the drops' indirect draws (2 SDL_GPUIndirectDrawCommand)
    SDL_GPUTransferBuffer* part_ind_tb_ = nullptr; // the two draws' starting values ({6,0,0,0, 6,0,0,0}), 32 bytes
    SDL_GPUTexture* spray_accum_ = nullptr;   // the mist's weighted colors (RGBA16F), at most 720 rows high
    SDL_GPUTexture* spray_reveal_ = nullptr;  // the mist's transmittance (RGBA8), the product of (1 - alpha)
    int spray_w_ = 0, spray_h_ = 0;
    bool spray_failed_ = false;

    // The cars' shadow maps (D32_FLOAT), around the followed car, and the half-resolution shadow picture they give,
    // blurred bilaterally:
    //   [0] 1536x1536 over 64 m (32 m around it, 4.17 cm texels): the cars near it.
    //   [1] 1024x1024 over 200 m (100 m around it, 19.5 cm texels): the cars farther away.
    static constexpr int kCsmCount = 2;
    static constexpr int kCsmRes[kCsmCount] = {1536, 1024};
    SDL_GPUTexture* csm_[kCsmCount] = {};
    SDL_GPUTexture* sh_raw_ = nullptr;  // half-res RGBA8 (sun_vis, contact, sun_atten)
    SDL_GPUTexture* sh_tmp_ = nullptr;  // half-res RGBA8, blurred across
    SDL_GPUTexture* sh_blur_ = nullptr; // half-res RGBA8, blurred across and down

    // Per-resolution render targets
    Uint64 surface_frame_ = ~0ull, surface_cut_ = 0;
    SDL_GPUTexture* aux_dn_ = nullptr;    // dn_fmt_: view_normal.xyz (* 0.5 + 0.5), w 1 (depth: aux_depth_)
    SDL_GPUTexture* aux_vm_ = nullptr;    // RGBA16F: velocity.xy + roughness + mat_class
    SDL_GPUTexture* aux_alb_ = nullptr;   // RGBA8: surface albedo + metallic/road mask
    SDL_GPUTexture* aux_depth_ = nullptr;  // D32F, one sample per pixel, reversed Z
    SDL_GPUTexture* half_dn_ = nullptr;    // half-res RGBA16F: view_normal.xyz + linear_depth
    SDL_GPUTexture* half_depth_ = nullptr; // half-res R32F: linear depth (16 bits would band)
    SDL_GPUTexture* half_vel_ = nullptr;   // half-res RG16F: each 2x2's longest motion, the cars' capped
    SDL_GPUTexture* half_hdr_ = nullptr;   // half-res: the HDR picture averaged over 2x2 (SSGI's input)
    SDL_GPUTexture* light_mask_ = nullptr; // RG32_UINT, one per 32x32 pixels: the lights that reach the tile (bits)
    SDL_GPUTexture* hdr_a_ = nullptr;      // full-res linear HDR (hdr_rgb_fmt_), ping-pong
    SDL_GPUTexture* hdr_b_ = nullptr;      // the same, what the motion blur writes to (made with its first frame)

    SDL_GPUTexture* ao_raw_ = nullptr;  // half-res RGBA8
    SDL_GPUTexture* ao_tmp_ = nullptr;  // half-res RGBA8
    SDL_GPUTexture* ao_blur_ = nullptr; // half-res RGBA8

    SDL_GPUTexture* dof_src_ = nullptr;     // half-res RGBA16F prefiltered HDR + signed CoC
    SDL_GPUTexture* dof_coc_tmp_ = nullptr; // half-res R16F: the near CoC spread across
    SDL_GPUTexture* dof_coc_ = nullptr;     // half-res R16F: the near CoC spread across and down
    SDL_GPUTexture* dof_out_ = nullptr;     // half-res RGBA16F: the gathered bokeh

    SDL_GPUTexture* mblur_tile_h_ = nullptr; // tw x (ph / 2) RG16F: the longest motion over 16 pixels across
    SDL_GPUTexture* mblur_tile_ = nullptr;   // tw x th RG16F: the longest motion in each 16x16 tile
    SDL_GPUTexture* mblur_neigh_ = nullptr;  // tw x th RG16F: the longest of each tile's 3x3 neighbors

    SDL_GPUTexture* gi_raw_ = nullptr;  // half-res SSGI (hdr_rgb_fmt_)
    SDL_GPUTexture* gi_tmp_ = nullptr;  // half-res, blurred across
    SDL_GPUTexture* gi_blur_ = nullptr; // half-res, blurred across and down

    static constexpr int kBloomMips = 7;        // from half resolution, each half the last
    SDL_GPUTexture* bloom_[kBloomMips] = {};    // the downsampled pyramid (hdr_rgb_fmt_)
    SDL_GPUTexture* bloom_up_[kBloomMips] = {}; // the tent-filtered upsampled pyramid (hdr_rgb_fmt_)
    int bloom_w_[kBloomMips] = {};
    int bloom_h_[kBloomMips] = {};

    // Ray tracing scene and lazy targets (allocated only when rt_mode > 0).
    std::unique_ptr<RtScene> rt_scene_;
    int last_rt_mode_ = 0;
    bool rt_was_active_ = false; // the last frame traced (rt_scene_ and the pipelines ready); until then the shadow maps draw
    int rt_w_ = 0, rt_h_ = 0;
    int rt_gi_w_ = 0, rt_gi_h_ = 0;
    uint32_t rt_frame_ = 0;
    int rt_hist_idx_ = 0;
    bool rt_refl_hist_valid_ = false;
    bool rt_gi_hist_valid_ = false;
    SDL_GPUTexture* rt_sh_raw_ = nullptr;       // rt_w x rt_h RGBA8: sun_vis, contact, sun_atten
    SDL_GPUTexture* rt_sh_tmp_ = nullptr;       // rt_w x rt_h RGBA8, blurred across
    SDL_GPUTexture* rt_sh_blur_ = nullptr;      // rt_w x rt_h RGBA8, blurred across and down
    SDL_GPUTexture* rt_light_vis_ = nullptr;    // rt_w x rt_h RG32_UINT: 48-bit per-light visibility mask
    SDL_GPUTexture* rt_refl_raw_ = nullptr;     // rt_w x rt_h RGBA16F: HDR reflection + hit confidence
    SDL_GPUTexture* rt_refl_tmp_ = nullptr;     // rt_w x rt_h RGBA16F, blurred across
    SDL_GPUTexture* rt_refl_blur_ = nullptr;    // rt_w x rt_h RGBA16F, blurred across and down
    SDL_GPUTexture* rt_refl_hist_[2] = {};      // rt_w x rt_h RGBA16F: wet-road temporal history ping-pong
    SDL_GPUTexture* rt_ao_raw_ = nullptr;       // rt_gi_w x rt_gi_h RGBA8: RTAO (Full tier)
    SDL_GPUTexture* rt_gi_raw_ = nullptr;       // rt_gi_w x rt_gi_h RGBA16F: 1-bounce RTGI (Full tier)
    SDL_GPUTexture* rt_ao_hist_[2] = {};        // rt_gi_w x rt_gi_h RGBA16F: RTAO temporal history ping-pong
    SDL_GPUTexture* rt_gi_hist_[2] = {};        // rt_gi_w x rt_gi_h RGBA16F: RTGI temporal history ping-pong
    SDL_GPUTexture* rt_prev_dn_ = nullptr;      // hw x hh RGBA16F: previous frame half_dn_ for disocclusion
};

} // namespace gt3r::render
