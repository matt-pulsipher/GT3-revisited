#pragma once

// View3D's optional rendering passes (DrawOptions::cinema), in four tiers each switched on by itself:
//   tier1: HDR, bloom and tone mapping: the picture in linear HDR (R11G11B10F where the device renders to it, else
//     RGBA16F), a 7-mip bloom, auto-exposure and ICtCp tone mapping.
//   tier2: ambient occlusion, depth of field and motion blur: three auxiliary targets (normals and depth, motion and
//     material, albedo), GTAO, a bokeh depth of field and motion blur over 16-pixel tiles.
//   tier3: lights, materials, shadows and SSGI: PBR materials (car paint's clear coat, the road), up to 48 point and
//     spot lights, two car shadow maps with a bilateral blur, screen-space global illumination.
//   tier4: volumetric spray: a 128x24x128 Navier-Stokes fluid grid that moves up to 131,072 spray particles.

#include "render/asr.h"
#include "render/dlss.h"
#include "render/fsr.h"
#include "render/math3d.h"

#include <SDL3/SDL_gpu.h>
#include <atomic>
#include <memory>
#include <span>
#include <vector>

namespace gt3r::render {

class GpuContext;
class RtScene;
namespace rt_hw {
class Scene;
}
struct DrawItem;
struct DrawOptions;

struct CinemaLight {
    Vec3 pos;
    float range = 25.0f;
    Vec3 dir{0.0f, -1.0f, 0.0f};       // a spotlight's direction (world, normalized)
    float cos_outer = -2.0f;           // a spotlight's outer cone (cosine); <= -1.5: a point light
    float rgb[3] = {1.0f, 1.0f, 1.0f}; // linear color times intensity
    float cos_inner = 0.90f;           // a spotlight's inner cone (cosine)
    bool volumetric = false;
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
    float road_light = 1.0f;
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
    float motion_blur_amount = 1.0f; // the share of the full shutter and of its longest blur
    bool temporal_aa = false;        // tier3: the frames averaged along the motion vectors (cinema_taa.frag)
    // With temporal_aa: the share of the picture's width and height the scene is drawn at (1: all of it). View3D draws
    // the scene, and the passes up to the temporal anti-aliasing, at that size; cinema_taau.frag rebuilds the whole
    // picture from it and the frames before, and the passes after it run at the picture's own size.
    float upscale = 1.0f;
    // With temporal_aa: NVIDIA DLSS in its place where it runs (render/dlss.h), in this mode, the scene then drawn at
    // dlss::render_share(dlss_mode) of the picture (upscale; DLAA: all of it).
    bool dlss = false;
    dlss::Mode dlss_mode = dlss::Mode::Dlaa;
    // With temporal_aa: AMD FSR 3.1 in its place where it runs (render/fsr.h), in this mode, the scene then drawn at
    // fsr::render_share(fsr_mode) of the picture (upscale; native AA: all of it). (Not with dlss.)
    bool fsr = false;
    fsr::Mode fsr_mode = fsr::Mode::NativeAa;
    // With temporal_aa: Arm ASR in its place where it runs (render/asr.h), in this mode and with this shader preset, the
    // scene then drawn at asr::render_share(asr_mode) of the picture. (Not with dlss or fsr.)
    bool asr = false;
    asr::Mode asr_mode = asr::Mode::NativeAa;
    asr::Preset asr_preset = asr::Preset::Balanced;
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
    SDL_GPUShader* fs_aux_glass_ = nullptr; // cinema_aux.frag at outputs 1..3 (GBUF_SHIFT)
    SDL_GPUShader* vs_emissive_ = nullptr;
    SDL_GPUShader* fs_emissive_ = nullptr;
    SDL_GPUShader* vs_shadow_ = nullptr;
    SDL_GPUShader* fs_shadow_ = nullptr;
    SDL_GPUShader* fs_shadow_eval_ = nullptr;
    SDL_GPUShader* fs_lighting_ = nullptr;
    SDL_GPUShader* fs_lighting_nort_ = nullptr; // (cinema_lighting.frag's NO_RT build)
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
    SDL_GPUShader* fs_mblur_half_ = nullptr; // cinema_mblur.frag: the gather at half the picture's size
    SDL_GPUShader* fs_mblur_comp_ = nullptr;
    SDL_GPUShader* fs_taa_ = nullptr;
    SDL_GPUShader* fs_dlss_mv_ = nullptr;
    SDL_GPUShader* fs_taau_ = nullptr;
    SDL_GPUShader* fs_rcas_ = nullptr;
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
    // The scene's own pass writing the G-buffer (CinemaPass::begin_scene_gbuffer): the cars' glass at its end (the
    // pass's four targets, its picture left as it is, its depth format), and the emissive pass against its depth (null:
    // pipe_emissive_, the same depth format).
    SDL_GPUGraphicsPipeline* pipe_gbuf_glass_back_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_gbuf_glass_none_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_gbuf_glass_front_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_emissive_scene_ = nullptr;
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
    SDL_GPUComputePipeline* pipe_rt_shadow_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_reflect_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_gi_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_temporal_ = nullptr;
    // The RAY_QUERY builds of the three (render/rt_hw.h): made only where the GPU's ray tracing hardware can run.
    SDL_GPUComputePipeline* pipe_rt_shadow_rq_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_reflect_rq_ = nullptr;
    SDL_GPUComputePipeline* pipe_rt_gi_rq_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_half_prep_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_half_hdr_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bilat_ao_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bilat_hdr_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bilat_rgba16f_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dof_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dof_comp_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dof_coc_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_mblur_tile_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_mblur_half_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_mblur_comp_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_taa_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_dlss_mv_ = nullptr; // (none: DLSS does not run)
    SDL_GPUGraphicsPipeline* pipe_taau_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_rcas_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bloom_down_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_bloom_up_ = nullptr;
    SDL_GPUGraphicsPipeline* pipe_composite_ = nullptr;
    // The composite into an RGBA16F target for an HDR output (GpuContext::hdr_output; null otherwise or when it fails).
    SDL_GPUGraphicsPipeline* pipe_composite_hdr_ = nullptr;
    SDL_GPUTextureFormat hdr_rgb_fmt_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT; // the HDR targets' (R11G11B10F where it renders)
    SDL_GPUTextureFormat dn_fmt_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;      // the normal/depth target's
};

// What the upscaler (CinemaPass::encode_upscale) rebuilds the picture from: the scene drawn smaller (CinemaOptions::upscale),
// as the passes before it left it. Every texture is the scene's size (in_w x in_h) but half_depth (half of it).
struct UpscaleInput {
    SDL_GPUTexture* color = nullptr;      // linear HDR (pre-exposed: exposure 1; R11G11B10F or RGBA16F), the scene drawn jittered
    SDL_GPUTexture* depth = nullptr;      // D32F, reversed Z (1 near, 0 far; 0 where nothing was drawn: the sky)
    SDL_GPUTexture* motion = nullptr;     // RGBA16F, xy: a pixel's motion since the last frame in UV units (this frame's
                                          // position minus the last one's, both without the jitter; +y down); zw: not motion
    SDL_GPUTexture* half_depth = nullptr; // R32F linear view depth (metres), half the scene's size (the disocclusion test)
    int in_w = 0, in_h = 0;               // the scene's size
    int out_w = 0, out_h = 0;             // the picture's
    float jitter_uv[2] = {};              // the jitter in UV: a point at uv in the still picture lies at uv + jitter_uv in color
    float jitter_px[2] = {};              // the same in the scene's pixels (+x right, +y down)
    bool reset = false;                   // a camera cut (or the first frame): no history
    Mat4 view, proj;                      // this frame's view and projection, the projection without the jitter
    Mat4 prev_view;                       // the last frame's view
    Mat4 reproject;                       // this frame's clip space -> the last one's (both without the jitter)
    float exposure = 1.0f;                // the colour's exposure (the auto exposure runs after the upscaler)
    float frame_dt = 1.0f / 60.0f;        // the frame's time, seconds
};

// The shaders and pipelines (the base) are copies of GpuContext::cinema_pipelines(), not owned.
class CinemaPass : private CinemaPipelines {
public:
    explicit CinemaPass(GpuContext& ctx);
    ~CinemaPass();
    CinemaPass(const CinemaPass&) = delete;
    CinemaPass& operator=(const CinemaPass&) = delete;

    // Runs the tiers `opt.cinema` turns on over `src_color` (the picture pw x ph in a cap_w x cap_h target) and writes
    // the tone-mapped result to `dst_color` (pw x ph). `src_is_hdr`: View3D left out its grade (tier3), whose exposure
    // the tone mapping then applies. `jitter_x`, `jitter_y`: how far (clip space, at w 1) the projection the scene was
    // drawn with, `proj`, is shifted for the temporal anti-aliasing. `out_w`, `out_h` (> 0, with CinemaOptions::upscale):
    // the picture's own size, which the passes rebuild from the scene drawn at pw x ph (then, of the picture, the same
    // share each way).
    // True when it wrote dst_color (false: not ready yet, or nothing to do).
    bool encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src_color, SDL_GPUTexture* dst_color, bool src_is_hdr,
                int pw, int ph, int cap_w, int cap_h, const Mat4& view, const Mat4& proj, const Vec3& eye,
                std::span<const DrawItem> items, const DrawOptions& opt, bool cycle, float jitter_x = 0, float jitter_y = 0,
                int out_w = 0, int out_h = 0);

    // The scene's own pass writes the G-buffer this frame (View3D::draw: PipelineKey::gbuf): its three targets, made here at
    // pw x ph (the next encode's size), the values each is cleared to, and what that pass's G-buffer draws need as
    // encode_aux has it (the previous frame's view-projection without the jitter, whether it serves, the jitter and the
    // picture's size). The next encode then draws no aux pass and reads `scene_depth` (the scene's own, one sample) as the
    // depth. False (and nothing changed): the pass draws as before, and encode its own aux pass.
    struct SceneGbuffer {
        SDL_GPUTexture* targets[3] = {};
        float clear[3][4] = {};
        Mat4 prev_vp;
        bool has_prev = false;
        float jitter_uv[2] = {};
        float inv_res[2] = {};
        Vec3 view_up{0.0f, 1.0f, 0.0f};
        bool wet_road = false;
    };
    bool begin_scene_gbuffer(int pw, int ph, const Mat4& view, const Mat4& proj, const Vec3& eye, const DrawOptions& opt,
                             float jitter_x, float jitter_y, SDL_GPUTexture* scene_depth, SceneGbuffer& out);
    // The cars' glass into the G-buffer and the depth, at the end of the scene's own pass `pass` (begin_scene_gbuffer's):
    // what encode_aux draws of it, the glass a surface the lighting passes see.
    void encode_scene_glass(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const Mat4& view, const Mat4& proj,
                            const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt);

    // An HDR output's headroom (GpuContext::hdr_headroom) for the next encode, whose dst_color is then an RGBA16F
    // target (GpuContext::kHdrFormat) taking linear light, 1 = SDR white, up to `headroom`; 0 (the default): SDR, the
    // tone-mapped picture sRGB-encoded in an 8-bit target. hdr_output_ready: the HDR composite can run.
    void set_output_headroom(float headroom) { out_headroom_ = headroom; }
    bool hdr_output_ready() const { return pipe_composite_hdr_ != nullptr; }
    // With an HDR output: a target (the colour format, dst_color's size) the next encode also writes the SDR picture to,
    // for what keeps the picture (View3D's last picture, for a dissolve); null (the default): none.
    void set_sdr_copy(SDL_GPUTexture* target) { sdr_copy_ = target; }

    void reset_history() {
        taa_valid_ = false;
        has_prev_ = false;
        autoexp_initialized_ = false;
        rt_refl_hist_valid_ = false;
        rt_gi_hist_valid_ = false;
    }

private:
    float out_headroom_ = 0; // set_output_headroom
    SDL_GPUTexture* sdr_copy_ = nullptr; // set_sdr_copy
    bool ensure_pipelines();
    bool ensure_targets(int pw, int ph, bool need_aux, bool need_csm, bool need_ao, bool need_dof, bool need_mblur,
                        bool need_tier3, bool need_fluid, bool need_bloom, int rt_mode, bool need_taa, int out_w, int out_h);
    void release_rt_targets();
    // dlss_mv_ at the scene's size (in_w x in_h) and dlss_out_ at the picture's (out_w x out_h); false (dlss_ok_) when
    // the HDR format takes no compute writes on this device (storage: only Arm ASR, which draws into it, needs none).
    bool ensure_dlss_targets(int in_w, int in_h, int out_w, int out_h, bool storage = true);
    // NVIDIA DLSS in the temporal anti-aliasing's place (CinemaOptions::dlss): `color`, the scene drawn at in_w x in_h
    // with this frame's jitter (jitter_uv_), its depth and motion (depth_src_, aux_vm_), rebuilt at out_w x out_h into
    // dlss_out_. `reproject`: this frame's clip space -> the last one's; `reset`: no history. False: nothing drawn.
    bool encode_dlss(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* color, int in_w, int in_h, int out_w, int out_h,
                     dlss::Mode mode, const Mat4& view, const Mat4& still_proj, const Vec3& eye, const Mat4& reproject,
                     bool reset);
    // AMD FSR 3.1 in the same place (CinemaOptions::fsr), from the same input and into the same targets as encode_dlss.
    bool encode_fsr(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* color, int in_w, int in_h, int out_w, int out_h,
                    const Mat4& still_proj, const Mat4& reproject, bool reset, float frame_dt);
    // Arm ASR in the same place (CinemaOptions::asr), from the same input and into the same targets as encode_dlss.
    bool encode_asr(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* color, int in_w, int in_h, int out_w, int out_h,
                    const Mat4& still_proj, const Mat4& reproject, bool reset, float frame_dt, asr::Preset preset);
    // The motion DLSS, FSR and ASR read, into dlss_mv_ (made with dlss_out_ by ensure_dlss_targets): aux_vm_'s, and the
    // camera's own where nothing was drawn (cinema_dlss_mv.frag). False: nothing drawn. storage: dlss_out_ written by
    // compute shaders (DLSS, FSR; ASR draws into it).
    bool encode_upscaler_motion(SDL_GPUCommandBuffer* cmd, int in_w, int in_h, int out_w, int out_h, const Mat4& reproject,
                                bool storage = true);
    // The upscaler: the picture rebuilt at in.out_w x in.out_h into `out` (linear HDR, kHdrRgb) from `in` and its own history
    // (cinema_taau.frag, then cinema_rcas.frag through `spare`, the same size and format; both left undefined otherwise).
    // False (nothing drawn) when it cannot run. Another upscaler (DLSS) takes the same input and writes `out` instead.
    bool encode_upscale(SDL_GPUCommandBuffer* cmd, const UpscaleInput& in, SDL_GPUTexture* out, SDL_GPUTexture* spare);
    void release_targets();
    void release_pipelines();

    void encode_aux(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Mat4& proj, const Vec3& eye,
                    std::span<const DrawItem> items, const DrawOptions& opt, bool has_prev_vp, const Mat4& prev_vp);
    // encode_aux's draws into `pass` (all of them, or the cars' glass alone with the scene pass's pipelines).
    void draw_aux_items(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const Mat4& view, const Mat4& proj, const Vec3& eye,
                        std::span<const DrawItem> items, const DrawOptions& opt, bool has_prev_vp, const Mat4& prev_vp,
                        bool glass_only);
    void encode_emissive(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* hdr_target, const Mat4& view, const Mat4& proj,
                         const Vec3& eye, std::span<const DrawItem> items, const DrawOptions& opt);
    void encode_csm(SDL_GPUCommandBuffer* cmd, const Mat4& view, const Vec3& eye, const Vec3& sun_dir,
                    std::span<const DrawItem> items, const DrawOptions& opt, Mat4 out_vp[2],
                    float out_texel[2], float out_inv_z[2]);

    GpuContext& ctx_;
    int w_ = 0, h_ = 0;

    // The previous frame's camera, for motion vectors (an eye that moved more than 8 m counts as a cut).
    bool has_prev_ = false;
    Mat4 prev_vp_;
    Mat4 prev_view_;
    Vec3 prev_eye_;
    // The temporal anti-aliasing: this frame's jitter (UV) and the last two histories in turn.
    float jitter_uv_[2] = {};
    SDL_GPUTexture* taa_hist_[2] = {}; // (the picture's own size)
    // NVIDIA DLSS (CinemaOptions::dlss): the motion it reads (RG16F, cinema_dlss_mv.frag) and the picture it writes (the
    // HDR targets' format, with storage), which then takes alt_hdr's turn. False dlss_ok_: the format cannot be written
    // by a compute shader here.
    SDL_GPUTexture* dlss_mv_ = nullptr;
    SDL_GPUTexture* dlss_out_ = nullptr;
    int dlss_size_[4] = {}; // their sizes: in_w, in_h, out_w, out_h
    bool dlss_ok_ = false;
    bool dlss_valid_ = false; // DLSS's own history follows on from the last frame
    bool fsr_valid_ = false;  // FSR's own history follows on from the last frame
    bool asr_valid_ = false;  // ASR's own history follows on from the last frame
    bool dlss_storage_ = false; // dlss_out_ made with the compute storage usage
    // The rebuilt picture and the one the passes after it write, at the picture's own size (out_w_ x out_h_), when the
    // scene is drawn smaller (CinemaOptions::upscale).
    SDL_GPUTexture* hdr_out_[2] = {};
    SDL_GPUTexture* taa_prev_depth_ = nullptr; // the last frame's half_depth_ (cinema_taau.frag's disocclusion test)
    int out_w_ = 0, out_h_ = 0;
    int taa_last_ = 0;
    bool taa_valid_ = false;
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
    float spray_time_ = 0.0f;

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
    SDL_GPUTexture* aux_dn_ = nullptr;    // dn_fmt_: view_normal.xyz + linear_depth
    SDL_GPUTexture* aux_vm_ = nullptr;    // RGBA16F: velocity.xy + roughness + mat_class
    SDL_GPUTexture* aux_alb_ = nullptr;   // RGBA8: surface albedo + metallic/road mask
    SDL_GPUTexture* aux_depth_ = nullptr;  // D32F, one sample per pixel, reversed Z
    // begin_scene_gbuffer's frame: the scene's pass writes the G-buffer, its depth stands for aux_depth_ (scene_depth_);
    // depth_src_: the depth this encode reads, one or the other.
    bool scene_gbuf_ = false;
    SDL_GPUTexture* scene_depth_ = nullptr;
    SDL_GPUTexture* depth_src_ = nullptr;
    bool scene_has_prev_ = false;
    Mat4 scene_prev_vp_;
    SDL_GPUTexture* half_dn_ = nullptr;    // half-res RGBA16F: view_normal.xyz + linear_depth
    SDL_GPUTexture* half_depth_ = nullptr; // half-res R32F: linear depth (16 bits would band)
    SDL_GPUTexture* half_vel_ = nullptr;   // half-res RG16F: each 2x2's longest motion, the cars' capped
    SDL_GPUTexture* half_hdr_ = nullptr;   // half-res: the HDR picture averaged over 2x2 (SSGI's input)
    SDL_GPUTexture* light_mask_ = nullptr; // RG32_UINT, one per 32x32 pixels: the lights that reach the tile (bits)
    SDL_GPUTexture* hdr_a_ = nullptr;      // full-res linear HDR (hdr_rgb_fmt_), ping-pong
    SDL_GPUTexture* hdr_b_ = nullptr;      // full-res linear HDR (hdr_rgb_fmt_), ping-pong

    SDL_GPUTexture* ao_raw_ = nullptr;  // half-res RGBA8
    SDL_GPUTexture* ao_tmp_ = nullptr;  // half-res RGBA8
    SDL_GPUTexture* ao_blur_ = nullptr; // half-res RGBA8

    SDL_GPUTexture* dof_src_ = nullptr;     // half-res RGBA16F prefiltered HDR + signed CoC
    SDL_GPUTexture* dof_coc_tmp_ = nullptr; // half-res R16F: the near CoC spread across
    SDL_GPUTexture* dof_coc_ = nullptr;     // half-res R16F: the near CoC spread across and down
    SDL_GPUTexture* dof_out_ = nullptr;     // half-res RGBA16F: the gathered bokeh

    SDL_GPUTexture* mblur_tile_ = nullptr;   // tw x th RG16F: the longest motion in each 16x16 tile
    SDL_GPUTexture* mblur_half_ = nullptr;   // half the picture's size, RGBA16F: the blur, a its share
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
    std::unique_ptr<rt_hw::Scene> rt_hw_; // its acceleration structures on the GPU's ray tracing hardware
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
