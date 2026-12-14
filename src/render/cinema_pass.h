#pragma once

// Cinema Modern Rendering & GPU Fluid Engine for View3D (independently toggleable F6-F9):
//   Stage 1 (tier1): Color Pipeline & Exposure — Linear R11G11B10F HDR, 7-mip Fraunhofer Bloom, Dual-Stage Auto-Exposure & ICtCp Tone Mapping
//   F7 (tier2): Surface Metadata, Self-Shading & Camera Optics — 3-MRT Aux G-Buffer, GTAO, Circular Bokeh DoF, Tile-Based Motion Blur
//   F8 (tier3): Materials, Real-Time Lighting & Shadows — PBR Clearcoat/Asphalt, 48 3D Lights, 2-Cascade CSM + Bilat, SSGI
//   F9 (tier4): 3D Fluid Simulation & GPU Particle Engine — 128x24x128 Navier-Stokes Fluid Grid + 131,072 Spray Particles

#include "render/math3d.h"

#include <SDL3/SDL_gpu.h>
#include <atomic>
#include <span>
#include <vector>

namespace gt3r::render {

class GpuContext;
struct DrawItem;
struct DrawOptions;

struct CinemaLight {
    Vec3 pos;
    float range = 25.0f;
    Vec3 dir{0.0f, -1.0f, 0.0f};       // world-space spotlight aim direction (normalized)
    float cos_outer = -2.0f;           // <= -1.5 = omnidirectional point light; > -1.5 = spotlight outer cone cos
    float rgb[3] = {1.0f, 1.0f, 1.0f}; // linear HDR color * intensity
    float cos_inner = 0.90f;           // spotlight inner cone cos
    bool volumetric = false;
};

// Moving car OBB solid obstacle + rear aerodynamic diffuser/vortex generator for the 3D Navier-Stokes fluid grid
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
    float surface_kind = 0.0f; // 0=wet, 1=snow, 2=dirt, 3=dry_smoke
    float load_bias = 0.0f;    // -1..1 cornering outside-tire load bias
};

// Real GT4 WheelState spray emitter feeding both the 3D fluid grid tire-jets and the 262,144 GPU particle emitter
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
    float load_factor = 1.0f; // suspension compression / vertical load [0.4..1.7]
    float rgb[3] = {0.88f, 0.90f, 0.94f};
    float surface_kind = 0.0f; // 0=wet, 1=snow, 2=dirt, 3=dry_smoke
    float side_sign = 1.0f;    // -1=left, +1=right
    float is_rear = 1.0f;      // 0=front, 1=rear
    float road_light = 1.0f;
    float slip_angle = 0.0f;
    int car_slot = 0; // index into CinemaFluidFrame::cars[] (prevents own-OBB lateral ejection!)
};

// Per-frame telemetry bundle for the 3D Navier-Stokes GPU Fluid Grid + 262,144 GPU Particle Spray system
struct CinemaFluidFrame {
    static constexpr int kMaxCars = 8;
    static constexpr int kMaxWheels = 32;
    Vec3 focus_pos{0.0f, 0.0f, 0.0f};
    bool has_focus = false;
    bool reset = false;
    float sim_dt = 0.0f; // > 0 when simulation is advancing (0 when paused)
    int car_count = 0;
    CinemaFluidCar cars[kMaxCars]{};
    int wheel_count = 0;
    CinemaFluidWheel wheels[kMaxWheels]{};
};

struct CinemaOptions {
    // Master stage switches (independently toggleable in-race via F6/F7/F8/F9; default all off!)
    bool tier1 = false; // Color Pipeline & Exposure (Linear HDR, 7-mip Bloom, ICtCp Tone Mapping)
    bool tier2 = false; // F7: Surface Metadata, Self-Shading & Camera Optics (Aux G-Buffer, GTAO, Bokeh DoF, Motion Blur)
    bool tier3 = false; // F8: Materials, Real-Time Lighting & Shadows (PBR Clearcoat/Asphalt, 48 Lights, CSM+Bilat, SSGI)
    bool tier4 = false; // F9: 3D Fluid Simulation & GPU Particle Engine (128x24x128 Navier-Stokes Grid + 131k Particles)

    // Fine-grained sub-feature overrides (all on when their tier is enabled)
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
    bool on_board = false; // true on driving/onboard cams -> tighter onboard motion-blur shutter
    bool has_shadow_dir = false;
    Vec3 shadow_dir{0.4f, 0.8f, 0.4f}; // GT4's authored Env0 shadow sun direction (aligns CSM with baked terrain shadows!)
    bool has_focus_pos = false;
    Vec3 focus_pos{0.0f, 0.0f, 0.0f};  // world position of the followed car (anchors razor-sharp CSM0 even in telephoto TV cams!)

    // Per-car baked course tree-shade factor (xyz = car world pos, w = GT4 CarLight::shadow in [0..1])
    int car_shade_count = 0;
    float car_shade[6][4] = {};

    // Automatic broadcast optical bokeh focus (meters) locked onto the followed car
    float auto_dof_focus = 0.0f;
    float auto_dof_fnumber = 3.2f;
    float auto_dof_far = 2000.0f;

    // Real display frame delta (seconds) for frame-rate-independent motion blur
    float frame_dt = 1.0f / 60.0f;

    // Reset temporal history (set automatically on TV camera cuts)
    bool camera_cut = false;

    // Non-owning pointer to per-frame dynamic 3D lights
    const std::vector<CinemaLight>* lights = nullptr;
    // Non-owning pointer to 3D Navier-Stokes fluid grid + 262,144 GPU particle telemetry (Tier 3)
    const CinemaFluidFrame* fluid = nullptr;

    bool any() const { return tier1 || tier2 || tier3 || tier4; }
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
    SDL_GPUShader* fs_ssgi_ = nullptr;
    SDL_GPUShader* fs_gtao_ = nullptr;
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

// The shaders and pipelines (the base) are copies of GpuContext::cinema_pipelines(), not owned.
class CinemaPass : private CinemaPipelines {
public:
    explicit CinemaPass(GpuContext& ctx);
    ~CinemaPass();
    CinemaPass(const CinemaPass&) = delete;
    CinemaPass& operator=(const CinemaPass&) = delete;

    // Runs all enabled Cinema tiers on `src_color` (active area pw x ph inside cap_w x cap_h;
    // RGBA16F when `src_is_hdr` is true, else RGBA8), writing the final tone-mapped result into `dst_color` (pw x ph).
    void encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src_color, SDL_GPUTexture* dst_color, bool src_is_hdr,
                int pw, int ph, int cap_w, int cap_h, const Mat4& view, const Mat4& proj, const Vec3& eye,
                std::span<const DrawItem> items, const DrawOptions& opt, bool cycle);

    void reset_history() {
        has_prev_ = false;
        autoexp_initialized_ = false;
    }

private:
    bool ensure_pipelines();
    bool ensure_targets(int pw, int ph, bool need_aux, bool need_csm, bool need_ao, bool need_dof, bool need_mblur,
                        bool need_tier3, bool need_fluid, bool need_bloom);
    void release_targets();
    void release_pipelines();

    void encode_aux(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                    std::span<const DrawItem> items, const DrawOptions& opt, bool has_prev_vp, const Mat4& prev_vp);
    void encode_emissive(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* hdr_target, const Mat4& view, const Mat4& proj,
                         const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt);
    void encode_csm(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Vec3& eye, const Vec3& sun_dir,
                    std::span<const DrawItem> items, const DrawOptions& opt, Mat4 out_vp[2],
                    float out_texel[2], float out_inv_z[2]);

    GpuContext& ctx_;
    int w_ = 0, h_ = 0;

    // Previous-frame camera state for exact velocity + automatic TV camera-cut detection
    bool has_prev_ = false;
    Mat4 prev_vp_;
    Vec3 prev_eye_;
    bool dummies_valid_ = false;
    bool autoexp_initialized_ = false;
    bool fluid_initialized_ = false;
    float fluid_active_timer_ = 0.0f; // >0 while particles may still be alive; 0 skips all F9 GPU passes on dry tracks!
    int fluid_org_[3] = {0, 0, 0};
    uint32_t fluid_frame_ = 0;
    uint32_t part_cursor_ = 0;

    // Static fallback resources (valid 1x1x6 cubemap + 1x1 black dummy + nearest clamp sampler for D32F depth)
    SDL_GPUTexture* dummy_cube_ = nullptr;
    SDL_GPUTexture* dummy_black_ = nullptr;
    SDL_GPUTexture* dummy_u32_ = nullptr;   // 1x1 RG32_UINT fallback for tiled light mask
    SDL_GPUTexture* autoexp_tex_ = nullptr; // 1x1 RGBA32F persistent dual-stage auto-exposure state
    SDL_GPUSampler* nearest_clamp_ = nullptr;

    // 3D Toroidal Navier-Stokes Fluid Grid (128x24x128) + 131,072 GPU-Resident Particles + Half-Res Mist OIT / Full-Res Droplets!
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
    SDL_GPUSampler* fluid_repeat_ = nullptr;  // linear REPEAT 3D sampler for exact toroidal hardware trilinear lookup!
    SDL_GPUBuffer* part_buf_ = nullptr;         // 131,072 * 64B = 8 MB GPU-resident particle SSBO
    SDL_GPUBuffer* part_alive_buf_ = nullptr;   // 2 * 131,072 * 4B = 1 MB compacted alive mist & drop IDs
    SDL_GPUBuffer* part_ind_buf_ = nullptr;     // 2 * SDL_GPUIndirectDrawCommand (32 B) for mist & drop indirect draw
    SDL_GPUTransferBuffer* part_ind_tb_ = nullptr; // 32 B pre-filled reset transfer buffer ({6,0,0,0, 6,0,0,0})
    SDL_GPUTexture* spray_accum_ = nullptr;   // soft mist OIT RGBA16F (capped <= 1280x720 at 4K; droplets stay full 4K!)
    SDL_GPUTexture* spray_reveal_ = nullptr;  // soft mist OIT RGBA8 exact transmittance T = prod(1 - alpha)
    int spray_w_ = 0, spray_h_ = 0;
    float spray_time_ = 0.0f;

    // 2 Specialized Car Shadow Maps (D32_FLOAT) + Bilateral-Smoothed Half-Res Shadow Buffer:
    //   [0] 1536x1536 Focus Pack Cars (r=32m, 4.17 cm texels — covers entire 64 m racing pack!)
    //   [1] 1024x1024 Distant Pack Cars (r=100m, 19.5 cm texels — seamless handoff with constant road bias!)
    static constexpr int kCsmCount = 2;
    static constexpr int kCsmRes[kCsmCount] = {1536, 1024};
    SDL_GPUTexture* csm_[kCsmCount] = {};
    SDL_GPUTexture* sh_raw_ = nullptr;  // half-res RGBA8 (sun_vis, contact, sun_atten)
    SDL_GPUTexture* sh_tmp_ = nullptr;  // half-res RGBA8 bilateral H
    SDL_GPUTexture* sh_blur_ = nullptr; // half-res RGBA8 bilateral V

    // Per-resolution render targets
    SDL_GPUTexture* aux_dn_ = nullptr;    // RGBA16F: view_normal.xyz + linear_depth
    SDL_GPUTexture* aux_vm_ = nullptr;    // RGBA16F: velocity.xy + roughness + mat_class
    SDL_GPUTexture* aux_alb_ = nullptr;   // RGBA8: surface albedo + metallic/road mask
    SDL_GPUTexture* aux_depth_ = nullptr;  // 1x depth (reversed-Z, stored for emitter depth test)
    SDL_GPUTexture* half_dn_ = nullptr;    // half-res RGBA16F: view_normal.xyz + linear_depth (L2-resident!)
    SDL_GPUTexture* half_depth_ = nullptr; // half-res R32F: exact 32-bit linearized depth (zero FP16 moire!)
    SDL_GPUTexture* half_vel_ = nullptr;   // half-res RG16F: 2x2 max-magnitude pre-decoded & car-capped velocity
    SDL_GPUTexture* half_hdr_ = nullptr;   // half-res RGBA16F: 2x2 downsampled HDR (feeds SSGI)
    SDL_GPUTexture* light_mask_ = nullptr; // 32x32 tiled RG32_UINT 48-light bitmask (64 KB at 4K!)
    SDL_GPUTexture* hdr_a_ = nullptr;      // full-res RGBA16F linear HDR ping-pong
    SDL_GPUTexture* hdr_b_ = nullptr;      // full-res RGBA16F linear HDR ping-pong

    SDL_GPUTexture* ao_raw_ = nullptr;  // half-res RGBA8
    SDL_GPUTexture* ao_tmp_ = nullptr;  // half-res RGBA8
    SDL_GPUTexture* ao_blur_ = nullptr; // half-res RGBA8

    SDL_GPUTexture* dof_src_ = nullptr;     // half-res RGBA16F prefiltered HDR + signed CoC
    SDL_GPUTexture* dof_coc_tmp_ = nullptr; // half-res R16F horizontal separable near-CoC dilation
    SDL_GPUTexture* dof_coc_ = nullptr;     // half-res R16F vertical separable near-CoC dilation
    SDL_GPUTexture* dof_out_ = nullptr;     // half-res RGBA16F gathered optical bokeh

    SDL_GPUTexture* mblur_tile_h_ = nullptr; // tw x ph RG16F horizontal 16px TileMax velocity
    SDL_GPUTexture* mblur_tile_ = nullptr;   // tw x th RG16F vertical 16px TileMax velocity
    SDL_GPUTexture* mblur_neigh_ = nullptr;  // tw x th RG16F 3x3 NeighborMax dominant tile velocity

    SDL_GPUTexture* gi_raw_ = nullptr;  // half-res RGBA16F SSGI
    SDL_GPUTexture* gi_tmp_ = nullptr;  // half-res RGBA16F bilateral tmp
    SDL_GPUTexture* gi_blur_ = nullptr; // half-res RGBA16F bilateral out

    static constexpr int kBloomMips = 7;        // 7 progressive mips -> resolution-invariant bloom from 720p to 4K!
    SDL_GPUTexture* bloom_[kBloomMips] = {};    // downsample pyramid (RGBA16F)
    SDL_GPUTexture* bloom_up_[kBloomMips] = {}; // energy-conserving 2-texture tent upsample pyramid (RGBA16F)
    int bloom_w_[kBloomMips] = {};
    int bloom_h_[kBloomMips] = {};
};

} // namespace gt3r::render
