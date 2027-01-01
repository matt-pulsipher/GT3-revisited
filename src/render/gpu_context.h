#pragma once

// SDL_GPU device shared by the 3D renderer and the 2D UI renderer.
//
// Frame structure: the window's swapchain belongs to the 2D SDL_Renderer
// (SDL's "gpu" render driver, created on our device with
// SDL_CreateGPURenderer). 3D views render into offscreen GPU textures in
// their own command buffers, which are submitted before the 2D renderer's;
// the 2D renderer then composites each view as an ordinary SDL_Texture that
// wraps the GPU texture, and draws the UI on top. Screenshots via
// SDL_RenderReadPixels therefore include the 3D layer.
//
// Requires SDL >= 3.4 (SDL_CreateGPURenderer, GPU texture wrapping). Where SDL_GPU
// has no backend for the GPU, the OpenGL ES device takes its place (gpu_gles.h,
// GT3R_GLES builds). With older SDL, or when neither works, create() returns
// nullptr and the app runs 2D-only.

#include "base/bytes.h"
#include "render/block_compress.h"
#include "render/gpu_gles.h" // the OpenGL ES fallback (GT3R_GLES): routes the SDL_GPU calls
#include "xr/xr_session.h"   // VR builds (GT3R_XR)

#include <algorithm>
#include <array>
#include <SDL3/SDL.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gt3r::render {

struct CinemaPipelines;
struct CinemaRtPipelines;
using RtPipelineMaker = SDL_GPUComputePipeline* (*)(SDL_GPUDevice* dev, int index);
class ModShaders;     // render/mod_shaders.h
struct ModShaderPass;

enum class BlendMode : u8 {
    Opaque,
    Alpha,
    Additive,
    MultiplyDest, // dst * src alpha
    DestAlphaAdd, // GS ALPHA 0x58: Cs * Ad + Cd (frame-buffer alpha as the weight)
    DestAlphaLerp, // GS ALPHA 0x54: (Cs - Cd) * Ad + Cd
};
// What a draw does to the frame-buffer alpha (GS semantics: a draw writes its source alpha,
// unblended, unless FBMSK keeps it).
enum class AlphaWrite : u8 {
    Keep,  // never written (the default: the target stays opaque)
    Write, // the fragment's alpha replaces it, colour as the blend mode says
    Only,  // only the alpha is written (GS FBMSK 0x00FFFFFF)
};
enum class CullMode : u8 { None, Back, Front };

struct PipelineKey {
    BlendMode blend = BlendMode::Opaque;
    CullMode cull = CullMode::Back;
    bool depth_write = true;
    bool lines = false; // line list (wireframe overlay)
    // Write the alpha channel as coverage (pictures composited over the 2D frame with a
    // transparent clear); otherwise alpha is never written.
    bool coverage = false;
    // With coverage: the alpha channel is what the pixel lets through of the page instead, each
    // blend multiplying it by its own destination factor (DrawOptions::transmission).
    bool transmission = false;
    AlphaWrite alpha = AlphaWrite::Keep;
    // One sample and no depth target, whatever the MSAA level: View3D's small single-sample
    // passes (the depth of field's downsampled pictures, the post passes' quads when MSAA has no vignette).
    bool single = false;
    // The corners of triangles GT3 clips at the guard band (render/guard_band.h): View3D's
    // ClipVertex layout and model.vert built with CLIPPED.
    bool clipped = false;
    // A modelled rim's turned copies (DrawItem::spin_turn): model.vert's and model.frag's
    // SPIN_COPIES variants.
    bool spin_copy = false;
    // With spin_copy: the copies' mask instead of their colour (View3D::spin_resolve): each covered
    // sample of a target cleared to white is written black, nothing else (no depth writes).
    bool spin_mask = false;
    // A draw that samples its texture in one of the rare ways (DrawItem::wheel_blur, gs_bilinear;
    // the heat haze): model.frag's FX variant. The other draws do without that code, which slows
    // every fragment on phone GPUs even where it does not run.
    bool fx = false;
    // The depth of field's pictures and layers (View3D::encode_resample): model.frag's RESAMPLE
    // variant.
    bool resample = false;
    // The texel, GT3's per-vertex lighting and fog, the road sheen: model.frag's PLAIN variant,
    // most of a race's pixels (View3D's plain_pass).
    bool plain = false;
    // A plain draw of DrawItem::gs_bilinear (the wet road's blur and composite): the texture as
    // the GS filters it, model.frag's PLAIN and GS_FILTER variant.
    bool gs_filter = false;
    // Nothing but the depth is written (scene::kDepthOnly).
    bool depth_only = false;
    // Writes the depth whatever is there and no colour: View3D's depth reset after an item
    // (DrawItem::depth_reset).
    bool depth_reset = false;
    // A small depth bias towards the eye (scene::kCoplanarOverlay): wins over the earlier face it
    // lies on, as GT3's Z buffer lets it.
    bool depth_bias = false;
    // The colour target is GpuContext::accum_format() (View3D's accumulation pass).
    bool accum = false;
    // The color target is kHdrFormat (RGBA16F, linear, past 1.0): View3D's HDR scene targets.
    bool hdr = false;
    // Half of each pixel's samples (DrawItem::half_samples): model.frag's HALF_SAMPLES variant.
    bool half_samples = false;
    // With depth_only: an item's depth pre-pass (DrawItem::depth_prepass), through no_color.frag
    // and a little away from the eye, so that the item's own passes at that depth pass over it.
    bool prepass = false;
    // The frame alpha's full-0x80 bit (1) in the stencil (scene::kFrameAlpha, GpuContext::stencil()): 0 untouched,
    // 1 cleared where the draw passes, 2 set, 3 drawn only where clear (GS TEST.DATE with DATM 0) and set there.
    // (View3D sets the reference: 1, or with `cover` 2 or 3, so that one write sets both bits.)
    // 6: drawn only where bit 0 is set, stencil untouched (WetRoad's masked composite quad).
    u8 stencil = 0;
    // The frame alpha set over the whole viewport (View3D, before the first scene::kFrameAlpha pass): the depth
    // test always passes, nothing else is written.
    bool alpha_fill = false;
    // A picture over a transparent clear (View3D, scene::kFrameAlpha): the pass also sets the stencil's cover bit (2),
    // where the car covers the picture. stencil 4: drawn only where that bit is set, 5: only where it is clear, the
    // stencil untouched.
    bool cover = false;
    // The alpha alone, the glass's coverage again after the frame alpha's passes (View3D, in a picture over a
    // transparent clear or a transmission picture): 1 set to 0 (or 1 with transmission), 2 the source alpha laid over
    // it (As + Ad x (1 - As), or Ad x (1 - As) with transmission).
    u8 cover_alpha = 0;
    // Off-screen particles (DrawOptions::offscreen_particles), one sample with a depth target: 1 the scene's depth alone
    // (no colour target), 2 the particles' colour (from black), 3 their transmittance (from white: the colour times
    // 1 - the source alpha; additive draws are left out); 4 a full-screen quad multiplying the target by its colour
    // (with resample, the view's own sample count: the composite's transmittance); 5 a general 1-sample pass with a
    // depth target in a multisampled view (the reflection cube's faces, View3D::draw_to's one_sample pictures): every
    // other field as in the view's own pass, the stencil included, but no half_samples.
    u8 offscreen = 0;
    // With plain: the primitive cannot discard (no alpha test, no fade, inside the guard band and far plane). Uses
    // model.frag's NO_DISCARD variant so tile GPUs keep hardware Early-Z and LRZ depth updates on.
    bool no_discard = false;
    // The post pass (View3D::encode_post): model.frag's POST variant (gt3_grade only).
    bool post = false;
    // A car reflection pass (params.w == 3, non-HDR, non-fade, GT3 fog): model.frag's ENV_REFL variant.
    bool env_refl = false;
    // With plain: the hot path without uv_region, fade, sheen, tint, forced alpha, 5-bit quantization or HDR:
    // model.frag's FAST variant (1 sampler, 48-byte FastFragmentUniforms).
    bool fast_plain = false;
    // With plain + fast_plain: same lean fast path with region_uv (FAST + FAST_UVR).
    bool fast_uvr = false;
    // Constant alpha 0 write (WetRoad's frame-alpha clear quad): alpha_zero_frag (0 samplers, 0 UBOs).
    bool alpha_zero = false;
    // Alpha-to-coverage (DrawItem::alpha_coverage, with MSAA): the fragment's alpha, from model.frag's coverage_alpha
    // (params.x past 4), the share of the pixel's samples it covers.
    bool alpha_coverage = false;
    auto operator<=>(const PipelineKey&) const = default;
    u64 pack() const {
        return (u64(blend) & 7ull) | ((u64(cull) & 3ull) << 3) | (u64(depth_write) << 5) | (u64(lines) << 6) |
               (u64(coverage) << 7) | (u64(transmission) << 8) | ((u64(alpha) & 3ull) << 9) | (u64(single) << 11) |
               (u64(clipped) << 12) | (u64(spin_copy) << 13) | (u64(spin_mask) << 14) | (u64(fx) << 15) |
               (u64(resample) << 16) | (u64(plain) << 17) | (u64(gs_filter) << 18) | (u64(depth_only) << 19) |
               (u64(depth_reset) << 20) | (u64(depth_bias) << 21) | (u64(accum) << 22) | (u64(hdr) << 23) |
               (u64(half_samples) << 24) | (u64(prepass) << 25) | ((u64(stencil) & 7ull) << 26) |
               (u64(alpha_fill) << 29) | (u64(cover) << 30) | ((u64(cover_alpha) & 3ull) << 31) |
               ((u64(offscreen) & 7ull) << 33) | (u64(no_discard) << 36) | (u64(post) << 37) |
               (u64(env_refl) << 38) | (u64(fast_plain) << 39) | (u64(fast_uvr) << 40) | (u64(alpha_zero) << 41) |
               (u64(alpha_coverage) << 42);
    }
};
// pack() keeps every field, in the values each takes (blend up to 5, stencil up to 6, cull, alpha and cover_alpha up to
// 2, offscreen up to 5): one added to the key needs its bits there too.
static_assert(sizeof(PipelineKey) == 34, "PipelineKey has a new field: give it bits in pack()");

struct WarmDevice; // render/warm_keys.h

// How far warm_pipelines is with its list.
struct WarmProgress {
    int done = 0, total = 0;
    u64 generation = 0; // a sample-count change replaces the list, even if the old one was skipped
    bool ready() const { return done >= total; }
};

// How many shaders or pipelines a device makes at once. Metal on a Mac: half the processor's cores, 6 at most. SDL's Metal
// backend keeps nothing between the two calls and Metal's device takes them from any thread. One at a time on a phone or a
// tablet, and on every other driver (SDL_GetGPUDeviceDriver).
unsigned gpu_build_threads(std::string_view driver, bool mobile, unsigned cores);

struct GpuOptions {
    int msaa = 4;       // 1, 2, 4 or 8; clamped to what the device supports
    bool vsync = true;
    bool debug = false; // backend validation layers
    float render_scale = 1.0f; // 3D resolution relative to the display (0.5..4); the UI stays native
    int anisotropy = 4;        // anisotropic texture filtering: 1 (off), 2, 4, 8 or 16
    bool texture_compression = false; // GPU block-compress >= 512x512 static model textures ([video] texture_compression)
    // Solid scenery drawn grouped by model, pipeline and texture ([video] scenery_sort, View3D::encode); unset: on for
    // phones and tablets.
    std::optional<bool> scenery_sort;
    bool gles = false;         // OpenGL ES first, SDL_GPU after ([video] gpu = gles; GT3R_GLES builds)
    bool angle = true;         // Windows: OpenGL ES through ANGLE when bundled (off: gpu = gles_driver)
    // VR builds (GT3R_XR): create the device through the headset's OpenXR runtime when there is
    // one; the 2D renderer then draws offscreen (canvases of xr::Session) instead of the window.
    bool xr = false;
    std::string xr_runtime = "auto"; // [vr] runtime (xr::Session::DeviceRequest::runtime)
    // A file the Vulkan device keeps the pipelines it built in, for the next start (the Android
    // build's SDL: android/sdl-pipeline-cache.patch; other builds' SDL ignores it). Empty: none.
    std::string pipeline_cache;
    // A depth buffer with a stencil, for the car passes on the frame alpha (scene::kFrameAlpha:
    // their destination-alpha test). Not on OpenGL ES. Asked for only while the cars' reflections
    // are per pixel (render/car_reflections.h): D24S8 or D32S8 costs more than depth alone.
    bool stencil = false;
};

class Uploader;

// A generated shader (render/shaders/generated/<name>.h, as GT3R_SHADER_CODE(<name>)): SPIR-V,
// MSL, and GLSL ES with its uniform block and sampler names in slot order.
struct ShaderCode {
    const unsigned char* spv;
    size_t spv_size;
    const char *msl, *gles, *gles_blocks, *gles_samplers;
};
#define GT3R_SHADER_CODE(n)                                                                                      \
    ::gt3r::render::ShaderCode {                                                                                 \
        ::gt3r::render::shaders::n##_spv, sizeof(::gt3r::render::shaders::n##_spv),                              \
            ::gt3r::render::shaders::n##_msl, ::gt3r::render::shaders::n##_gles,                                 \
            ::gt3r::render::shaders::n##_gles_blocks, ::gt3r::render::shaders::n##_gles_samplers                 \
    }

// A texture made ready for the GPU off its thread (prepare_texture): whether it is block-compressed and its mip levels, so
// that GpuContext::acquire_prepared only creates the texture and copies them in.
struct PreparedTexture {
    u32 width = 0, height = 0;
    std::array<u64, 2> hash{};                // texel_hash of the width x height texels
    BlockFormat made_for = BlockFormat::None; // the Uploader's block format they were made for
    bool compressed = false;                  // `blocks`: every level's; otherwise `texels`: levels 1 .. (level 0: the picture's own)
    u8 coverage_ref = 0;                      // scene::Texture::coverage_ref: its levels coverage-preserving
    std::vector<std::vector<u8>> blocks;
    std::vector<std::vector<u32>> texels;
};
// What acquire_texture works out for a new texture, on any thread: `rgba` the width x height texels, `compressed` the
// Uploader's block format (GpuContext::compressed_format()), `compress` acquire_texture's, `coverage_ref`
// scene::Texture::coverage_ref (0: plain mipmaps).
PreparedTexture prepare_texture(BlockFormat compressed, u32 width, u32 height, const u32* rgba, const std::array<u64, 2>& hash,
                                bool compress, u8 coverage_ref = 0);

class GpuContext {
public:
    // Creates the device, claims the window and creates the 2D renderer on it.
    static std::unique_ptr<GpuContext> create(SDL_Window* window, const GpuOptions& options);
    ~GpuContext();
    GpuContext(const GpuContext&) = delete;
    GpuContext& operator=(const GpuContext&) = delete;

    SDL_GPUDevice* device() const { return device_; }
    SDL_Renderer* renderer2d() const { return renderer_; }
#if GT3R_XR
    // Set when the device was created for a headset (see GpuOptions::xr).
    bool xr() const { return xr_; }
    const xr::Session::DeviceRequest& xr_request() const { return xr_request_; }
#endif
    const char* driver_name() const { return SDL_GetGPUDeviceDriver(device_); }
    // The OpenGL ES device (gpu_gles.h) rather than SDL_GPU's.
    bool gles() const { return gles_; }
    // The GPU and its driver, as the log's "3D renderer" line names them (the device test's results are kept for it).
    const std::string& device_text() const { return device_text_; }

    // Offscreen 3D formats.
    static constexpr SDL_GPUTextureFormat kColorFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUTextureFormat depth_format() const { return depth_format_; }
    // The depth buffer has a stencil (GpuOptions::stencil, where the device has such a format).
    bool stencil() const { return stencil_; }
    // The device has a depth format with a stencil, which a context asking for one gets (not on OpenGL ES).
    bool stencil_supported() const { return stencil_supported_; }
    // Photo mode's running mean of pictures (View3D, DrawOptions::accumulate): half floats where
    // the device renders to and blends them, else the colour format (the mean then rounds to 8
    // bits at every picture).
    SDL_GPUTextureFormat accum_format() const { return accum_format_; }
    static constexpr SDL_GPUTextureFormat kHdrFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    bool hdr_supported() const;
    // Fused post-grade fragment shader for SDL_GPURenderState (View3D::present).
    SDL_GPUShader* present_grade_shader() const { return fs_present_grade_; }
    // The optional lighting, post-processing and spray passes (render/cinema_pass.h) can run: a device that takes
    // SPIR-V (Vulkan) or MSL (Metal) shaders, not OpenGL ES.
    bool cinema_supported() const;
    // Starts building those passes' shaders and pipelines on a background thread, once (later calls do
    // nothing): when a setting that uses them is on at startup or is switched on, so they are ready
    // before a race needs them. cinema_pipelines(): null until they are built (and when they cannot be).
    // `ray_tracing`: then the ray tracing's as well, on the same thread after them, or alone when they are there.
    void prepare_cinema(bool ray_tracing = false);
    const CinemaPipelines* cinema_pipelines() const {
        return cinema_ready_.load(std::memory_order_acquire) ? cinema_.get() : nullptr;
    }
    bool cinema_ready() const { return cinema_pipelines() != nullptr; }
    // The ray tracing's pipelines: null until they are built. cinema_rt_failed: the device cannot make them (logged; not
    // tried again).
    const CinemaRtPipelines* cinema_rt_pipelines();
    bool cinema_rt_failed() const { return cinema_rt_state_.load(std::memory_order_acquire) == RtState::Failed; }
    // Whether a frame that wants ray tracing waits for its pipelines: a run that records or measures frames needs each of
    // them traced. The game turns it off for a player, whose race goes on with the shadow maps until they are built.
    void wait_for_ray_tracing(bool on) { cinema_rt_wait_ = on; }
    // Tests: what makes each ray tracing pipeline (before prepare_cinema).
    void set_rt_pipeline_maker(RtPipelineMaker make) { cinema_rt_make_ = make; }
    // Ray tracing chosen ([video] ray_tracing with Full lighting): the models loaded while it is on keep the triangles
    // their ray tracing trees are built from (GpuModel::rt_blas); with it off they keep none. Set by the game before it
    // loads a race's models.
    void set_ray_tracing(bool on) { ray_tracing_ = on; }
    bool ray_tracing() const { return ray_tracing_; }
    // Block-compressed textures for large opaque pictures ([video] texture_compression). The format is the first of BC7,
    // ASTC 4x4 and BC3 the device offers and draws right: each is tried with a picture of known texels
    // (check_block_format) the first time the setting is on. Not supported: none left.
    bool texture_compression_supported() const { return hw_compressed_format_ != BlockFormat::None; }
    bool texture_compression() const { return texture_compression_ && hw_compressed_format_ != BlockFormat::None; }
    void set_texture_compression(bool on);
    // [video] scenery_sort: the color pass draws a run of solid scenery grouped (its surfaces without cutouts first,
    // then by model, pipeline and texture) instead of in the model's order. Taken from the next frame.
    bool scenery_sort() const { return scenery_sort_; }
    void set_scenery_sort(bool on) { scenery_sort_ = on; }
    BlockFormat compressed_format() const { return texture_compression_ ? hw_compressed_format_ : BlockFormat::None; }
    SDL_GPUSampleCount sample_count() const { return samples_; }
    // The SPIN_COPIES shader variants were created (PipelineKey::spin_copy).
    bool spin_copies() const { return vs_copy_ && fs_copy_; }
    // The HALF_SAMPLES variant was created and the 3D pass has samples to halve (not OpenGL ES 3.0: no sample masks).
    bool half_samples() const { return fs_half_ && !gles_ && msaa() > 1; }
    int msaa() const { return 1 << int(samples_); }
    // The MSAA levels the GPU draws the 3D pass with (1 = off), lowest first.
    std::vector<int> msaa_levels() const;
    // Changes the MSAA level (the nearest the GPU offers: a missing 2x is 4x, others round down);
    // drops cached pipelines, unless keep_msaa_pipelines is on.
    void set_msaa(int samples);
    // The device test (render/device_test.h) switches the MSAA level between samples: each level's pipelines are kept
    // aside while another is in use, so going back to a level builds nothing again.
    void keep_msaa_pipelines(bool on) { keep_msaa_pipelines_ = on; }
    // Anisotropic filtering of mipmapped textures: 1 (off), 2, 4, 8 or 16 (1 when the GPU has
    // none). set_anisotropy recreates the samplers.
    bool anisotropy_supported() const { return anisotropy_; }
    int anisotropy() const { return anisotropy_ ? aniso_level_ : 1; }
    void set_anisotropy(int level);
    // The anisotropy the mipmapped samplers filter with: anisotropy() within the device's limit
    // (OpenGL ES: GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT). model.frag's region_uv reads it.
    int sampler_anisotropy() const { return std::min(anisotropy(), aniso_max_); }
    // 3D views render at this fraction of their on-screen pixel size and are upscaled when
    // composited (cheaper on high-resolution phones/tablets); above 1 (supersampling) they
    // render larger and are scaled down (View3D::draw).
    float render_scale() const { return render_scale_; }
    void set_render_scale(float s);
    // The largest scale the views size their targets for (0: render_scale), so the dynamic scale
    // can move under it without new targets.
    float render_ceiling() const { return render_ceiling_; }
    void set_render_ceiling(float s);

    // A shader from `code` in a format the device takes (OpenGL ES: its GLSL ES), with
    // `samplers` sampled textures and `uniform_buffers` uniform buffers; null (logged) on failure.
    SDL_GPUShader* create_shader(const ShaderCode& code, bool vertex, Uint32 samplers, Uint32 uniform_buffers);

    SDL_GPUGraphicsPipeline* pipeline(const PipelineKey& key);
    size_t pipeline_count(); // those made at this sample count, on any thread
    u64 pipeline_generation() const { return pipelines_gen_.load(std::memory_order_acquire); }
    // Creates the pipelines races and menus draw with in the background (gpu_build_threads), ahead of their
    // first use: one takes ~65 ms on a Galaxy A15 (Mali), a stutter the first time each blend /
    // cull / write combination appears in a session. Not on OpenGL ES (its objects belong to
    // the context, on the main thread). The list is render/warm_keys.h's. A new sample count builds it again.
    void warm_pipelines();
    // Includes shader mods and the optional rendering passes when requested. Ready when nothing is built ahead.
    WarmProgress warm_progress() const;
    // First-use builds after the 3D list finished, across the run. A sweep checks this on the drawing thread.
    u64 warm_misses() const { return warm_misses_; }
    // Shader mods (render/mod_shaders.h): the passes drawn over each 3D view's finished picture, from now on. They are
    // compiled on a thread (on SDL_GPU their pipelines built there too); the same list again changes nothing.
    void set_mod_shaders(std::vector<ModShaderPass> passes);
    ModShaders* mod_shaders() { return mod_shaders_.get(); }
    static int warm_test_delay_ms(); // GT3R_SHADER_WAIT (testing): each pipeline built ahead takes this long at least
    // no_mips: the full-size image only (GS MXL 0), linear, no anisotropy.
    // How often the samplers were made anew (set_anisotropy): what keeps one makes itself anew with them.
    u64 sampler_generation() const { return sampler_generation_; }
    SDL_GPUSampler* sampler(bool clamp_u, bool clamp_v, bool no_mips = false) const {
        return samplers_[(clamp_u ? 1 : 0) | (clamp_v ? 2 : 0) | (no_mips ? 4 : 0)];
    }
    SDL_GPUTexture* white_texture() const { return white_; }

    // Mipmapped RGBA8 textures shared by content: identical texels are one GPU texture,
    // counted per holder (GpuModel). GT3 repeats most textures across LOD sets and models (a
    // race: 3,674 uploads, 839 distinct), and the Galaxy A15's Mali driver spends ~185 KB of
    // memory on every texture object besides its texels. New ones upload with `up`.
    // `hash` (when known): texel_hash of the width x height texels.
    // `coverage_ref`: scene::Texture::coverage_ref (0: plain mipmaps).
    SDL_GPUTexture* acquire_texture(Uploader& up, u32 width, u32 height, const u32* rgba,
                                    const std::array<u64, 2>* hash = nullptr, bool compress = false,
                                    bool* out_compressed = nullptr, u8 coverage_ref = 0);
    // acquire_texture of a texture prepare_texture made (`rgba`: its texels; `compress`: as made with). One made for another
    // block format than `up`'s is made here as acquire_texture makes it.
    SDL_GPUTexture* acquire_prepared(Uploader& up, const PreparedTexture& prepared, const u32* rgba, bool compress,
                                     bool* out_compressed = nullptr);
    // Drops a hold from acquire_texture; other textures are released outright.
    void release_texture(SDL_GPUTexture* texture);
    // Before rewriting a texture's texels: takes it out of the sharing when the caller is its
    // only holder (true; it is then the caller's own, released with release_texture as before).
    // False when others hold it too: the caller needs a texture of its own.
    bool take_texture(SDL_GPUTexture* texture);

    // For a windowless frame, after readback and before frame_presented().
    void release_unpresented_memory();

    // After each presented frame: SDL has recycled the finished GPU work (see PendingGpuWork). With time_frames on, a
    // fence follows the frame's work.
    // A sparse timing run skips the fence on frames outside its sample.
    void frame_presented(bool measure = true);
    // The frames presented so far: the last one's serial.
    u64 frame_serial() const { return frame_serial_; }

    // The game says that its 3D scene stands still (a paused race): for the frame being drawn, so it says so again each
    // frame. Each View3D then keeps what it drew its pictures from and, while all of it stays the same, shows the last
    // picture again without drawing it (View3D::unchanged). Off unless the game asks.
    // Every kStillNs one frame is drawn and uploaded as if the game had not asked, whatever is the same: a change that
    // nothing here saw is in the picture by then. Never in a headset (the head moves), on OpenGL ES or with shader mods.
    static constexpr u64 kStillNs = 500'000'000;
    void set_scene_still(u64 now_ns = SDL_GetTicksNS());
    bool scene_still() const { return scene_still_; }
    // A View3D showed its last picture again. shown_again: the last presented frame had one.
    void note_shown_again() { showing_again_ = true; }
    bool shown_again() const { return shown_again_; }
    // From the first picture shown again until the frame after the game stops asking: the frames' times say nothing of
    // what the scene costs to draw, so the game's dynamic resolution and car detail do not judge them.
    bool holding_scene() const { return holding_scene_; }
    // The pictures that View3Ds draw for other passes to sample (reflection cubes, offscreen buffers): each drawing has a
    // number of its own. 0: not such a picture.
    void note_target_drawn(SDL_GPUTexture* t) { target_drawings_[t] = ++target_drawing_; }
    void forget_target(SDL_GPUTexture* t) { target_drawings_.erase(t); }
    u64 target_drawing(SDL_GPUTexture* t) const {
        const auto it = target_drawings_.find(t);
        return it != target_drawings_.end() ? it->second : 0;
    }

    // GPU frame times without waiting for the GPU (the device test, render/device_test_run.h): the frames overlap as in
    // the game, the CPU working on the next while the GPU draws the ones before. A fence follows each presented frame's
    // work; a thread notes when each signals. A frame's GPU time runs from when the GPU could start it (the frame before
    // finished, or the frame's first submission when the GPU was idle by then) to its fence. Needs SDL_GPU's fences:
    // not OpenGL ES (frame_timing_supported).
    bool frame_timing_supported() const { return device_ && !gles_; }
    void time_frames(bool on);
    bool timing_frames() const { return timing_; }
    struct GpuFrameTime {
        u64 serial = 0; // frame_serial() as it was presented
        double ms = 0;
    };
    // The frames the GPU finished since the last call, in order.
    std::vector<GpuFrameTime> gpu_frame_times();
    // A frame's GPU work submitted (View3D, the gamma pass): the first one of a frame marks when its GPU work can start.
    void note_submit() {
        flush_uploads();
        if (timing_ && !frame_first_submit_ns_) frame_first_submit_ns_ = SDL_GetTicksNS();
    }

    // A frame's small uploads (moving models, animated textures) in one command buffer instead of one submission each.
    // From gather_uploads() to the end of the frame, those made on its thread are recorded together, and go ahead of the
    // next drawing submitted (note_submit). Every one of them takes new backing memory (cycled), so what is recorded or
    // submitted already keeps the contents it was given. Not on OpenGL ES or for a headset.
    void gather_uploads();
    void flush_uploads() {
        if (gather_cmd_) submit_gathered();
    }
    // Where to record an upload now; null: submitted by itself.
    SDL_GPUCopyPass* upload_pass();
    // The memory of the animated textures' uploads, kept from one to the next: a transfer buffer made and freed for each
    // took the CPU longer than the texels in it. (Mapped with cycling: one the GPU still reads is set aside.)
    struct KeptStaging {
        std::vector<u8> bytes;
        SDL_GPUTransferBuffer* buffer = nullptr;
        u32 capacity = 0;
        static constexpr u32 kMost = 1u << 20; // (a larger upload takes a buffer of its own)
    };
    KeptStaging& kept_staging() { return kept_staging_; } // (Uploader)
    // Frames whose optional passes traced rays (CinemaPass; its trees built): the device test's ray tracing trial waits
    // for one.
    u64 ray_traced_frames() const { return ray_traced_frames_; }
    void note_ray_traced() { ++ray_traced_frames_; }

private:
    GpuContext() = default;
    bool init(SDL_Window* window, const GpuOptions& options);
    enum class Stage : u8 {
        Vertex,
        ClippedVertex,
        FastVertex,
        DepthVertex,
        Fragment,
        PlainFragment,
        OpaqueFragment,
        FastPlainFragment,
        FastOpaqueFragment,
        FastUvrFragment,
        FastUvrOpaqueFragment,
        PostFragment,
        EnvReflFragment,
        FilterFragment,
        ResampleFragment,
        FxFragment,
        CopyVertex,
        CopyFragment,
        NoColorFragment,
        AlphaFillFragment,
        AlphaZeroFragment,
        PresentGradeFragment,
        HalfFragment
    };
    SDL_GPUShader* make_shader(Stage stage);
    bool create_samplers();
    // Draws every mip level of a compressed picture and reads it back: whether the GPU shows the texels that went in.
    bool check_block_format(BlockFormat format);
    bool offers_block_format(BlockFormat format) const;
    void next_block_format(); // hw_compressed_format_: the next one offered after it, or None
    void release_samplers();
    SDL_GPUGraphicsPipeline* create_pipeline(const PipelineKey& key);
    enum class Built { Made, There, Failed };
    // Into pipelines_ unless there. A failure is kept too when `last`; otherwise it is Failed, to be made again.
    Built build_pipeline(const PipelineKey& key, bool last);
    WarmDevice warm_device() const;
    // work(i, last), which makes a shader or a pipeline, for every i < n: on this thread as long as the driver has them kept,
    // then on gpu_build_threads from the first it has to compile. One that fails there (false) is made once more on this
    // thread, alone; `last`: no more tries follow. Returns when all are done.
    template <class Work> void build_each(size_t n, const Work& work) const;
    void stop_warming();
    void release_pipelines();

    bool open_sdl_gpu(SDL_Window* window, const GpuOptions& options);
    bool open_gles(SDL_Window* window, const GpuOptions& options);

    SDL_GPUDevice* device_ = nullptr;
    bool gles_ = false;
    bool ray_tracing_ = false;
    bool anisotropy_ = true; // the device was created with anisotropic filtering
    int aniso_level_ = 4;    // the samplers' anisotropy (when anisotropy_)
    int aniso_max_ = 16;     // the device's limit (SDL_GPU: 16 wherever it has anisotropy)
#if GT3R_XR
    bool xr_ = false;
    xr::Session::DeviceRequest xr_request_;
#endif
    float render_scale_ = 1.0f;
    float render_ceiling_ = 0.0f;
    SDL_Renderer* renderer_ = nullptr;
    SDL_GPUShader* vs_ = nullptr;
    SDL_GPUShader* vs_clipped_ = nullptr;
    SDL_GPUShader* vs_fast_ = nullptr;            // model.vert with FAST_VERT (no v_normal / v_world)
    SDL_GPUShader* vs_depth_ = nullptr;           // model.vert with DEPTH_ONLY (gl_Position only, 0 varyings)
    SDL_GPUShader* fs_ = nullptr;
    SDL_GPUShader* fs_plain_ = nullptr;       // model.frag's PLAIN variant (PipelineKey::plain)
    SDL_GPUShader* fs_opaque_ = nullptr;      // ... with NO_DISCARD (PipelineKey::no_discard: Early-Z / LRZ)
    SDL_GPUShader* fs_fast_plain_ = nullptr;      // ... with FAST (PipelineKey::fast_plain)
    SDL_GPUShader* fs_fast_opaque_ = nullptr;     // ... with FAST and NO_DISCARD
    SDL_GPUShader* fs_fast_uvr_ = nullptr;        // ... with FAST and FAST_UVR (PipelineKey::fast_uvr)
    SDL_GPUShader* fs_fast_uvr_opaque_ = nullptr; // ... with FAST, FAST_UVR and NO_DISCARD
    SDL_GPUShader* fs_post_ = nullptr;            // model.frag's POST variant (PipelineKey::post)
    SDL_GPUShader* fs_env_ = nullptr;             // model.frag's ENV_REFL variant (PipelineKey::env_refl)
    SDL_GPUShader* fs_filter_ = nullptr;          // ... with GS_FILTER (PipelineKey::gs_filter)
    SDL_GPUShader* fs_resample_ = nullptr;        // model.frag's RESAMPLE variant (PipelineKey::resample)
    SDL_GPUShader* fs_fx_ = nullptr;              // model.frag's FX variant (PipelineKey::fx)
    SDL_GPUShader* fs_no_color_ = nullptr;        // PipelineKey::depth_reset / prepass / opaque depth_only
    SDL_GPUShader* fs_alpha_fill_ = nullptr;      // PipelineKey::alpha_fill (alpha 1 only)
    SDL_GPUShader* fs_alpha_zero_ = nullptr;      // PipelineKey::alpha_zero (alpha 0 only)
    SDL_GPUShader* fs_present_grade_ = nullptr;   // fused post_grade shader for SDL_GPURenderState
    // model.vert's and model.frag's SPIN_COPIES variants (null: spin_turn items drawn plain)
    SDL_GPUShader *vs_copy_ = nullptr, *fs_copy_ = nullptr;
    SDL_GPUShader* fs_half_ = nullptr; // model.frag's HALF_SAMPLES variant (PipelineKey::half_samples)
    SDL_GPUSampler* samplers_[8] = {};
    SDL_GPUTexture* white_ = nullptr;
    void submit_gathered();
    bool gathering_ = false;          // gather_uploads, until the frame's end
    SDL_ThreadID gather_thread_ = 0;
    SDL_GPUCommandBuffer* gather_cmd_ = nullptr;
    SDL_GPUCopyPass* gather_pass_ = nullptr;
    KeptStaging kept_staging_;
    SDL_GPUTextureFormat depth_format_ = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    bool stencil_ = false, stencil_supported_ = false;
    SDL_GPUTextureFormat accum_format_ = kColorFormat;
    BlockFormat hw_compressed_format_ = BlockFormat::None;
    bool texture_compression_ = false, compression_checked_ = false;
    bool scenery_sort_ = false;
    SDL_GPUSampleCount samples_ = SDL_GPU_SAMPLECOUNT_1;
    bool msaa_supported(SDL_GPUSampleCount c) const; // both the color and the depth target
    std::unordered_map<u64, SDL_GPUGraphicsPipeline*> pipelines_;
    bool keep_msaa_pipelines_ = false;
    u64 frame_serial_ = 0, frame_first_submit_ns_ = 0, ray_traced_frames_ = 0;
    bool scene_still_ = false, showing_again_ = false, shown_again_ = false;
    bool still_asked_ = false, still_asked_before_ = false, holding_scene_ = false; // (this frame, the one before)
    u64 sampler_generation_ = 0;
    u64 still_drawn_ns_ = 0; // set_scene_still's last frame drawn whatever is the same
    std::unordered_map<SDL_GPUTexture*, u64> target_drawings_; // note_target_drawn
    u64 target_drawing_ = 0;
    // time_frames: the fences waited on by timing_thread_, and the frames it timed.
    struct FrameFence {
        u64 serial = 0, start_ns = 0, done_ns = 0;
        SDL_GPUFence* fence = nullptr;
    };
    bool timing_ = false;
    std::thread timing_thread_;
    std::mutex timing_mutex_;
    std::condition_variable timing_wake_;
    std::deque<FrameFence> timing_waiting_, timing_done_;
    bool timing_stop_ = false;
    u64 timing_last_done_ns_ = 0; // (the thread's: the frame before's fence)
    std::string device_text_;
    std::unordered_map<int, std::unordered_map<u64, SDL_GPUGraphicsPipeline*>> msaa_pipelines_; // by SDL_GPUSampleCount
    std::mutex pipelines_mutex_; // pipelines_ (warm_pipelines' threads add to it)
    std::atomic<u64> pipelines_gen_{1};
    std::thread warm_thread_;
    std::atomic<bool> warm_stop_{false};
    std::atomic<int> warm_done_{0}, warm_total_{0}; // warm_progress
    u64 warm_misses_ = 0;
    bool warm_ = false; // warm_pipelines was asked for (again after an MSAA change)
    std::unique_ptr<CinemaPipelines> cinema_; // prepare_cinema's, built by cinema_thread_
    std::unique_ptr<ModShaders> mod_shaders_; // set_mod_shaders
    std::thread cinema_thread_;
    std::atomic<bool> cinema_ready_{false}, cinema_stop_{false};
    void stop_cinema(); // waits for cinema_thread_ (stopping it) and releases cinema_
    enum class RtState { None, Ready, Failed };
    std::unique_ptr<CinemaRtPipelines> cinema_rt_; // cinema_thread_'s until Ready
    RtPipelineMaker cinema_rt_make_ = nullptr;     // (null: CinemaRtPipelines::make)
    std::atomic<RtState> cinema_rt_state_{RtState::None};
    bool cinema_rt_wait_ = true;
    std::mutex cinema_mutex_; // the two below
    bool cinema_rt_asked_ = false; // guarded by cinema_mutex_
    std::atomic<bool> cinema_building_{false}; // includes requested ray tracing, even when started later
    void build_cinema(bool passes); // cinema_thread_: the passes' pipelines, then the ray tracing's when asked for
    struct TextureKey {
        u32 width, height;
        u64 hash[2]; // two independent 64-bit hashes of the texels
        bool compressed = false;
        u8 coverage_ref = 0; // (the same texels with coverage-preserving levels are another texture)
        auto operator<=>(const TextureKey&) const = default;
    };
    struct SharedTexture {
        TextureKey key;
        u32 holders;
    };
    std::map<TextureKey, SDL_GPUTexture*> textures_by_key_;
    std::map<SDL_GPUTexture*, SharedTexture> shared_textures_;
    // The texture of `key`: the shared one (with one more holder), else make()'s, shared when made.
    SDL_GPUTexture* shared_texture(const TextureKey& key, auto make);
};

// `texture` (w x h, GpuContext::kColorFormat) as a texture of the context's 2D renderer, drawn
// replacing what is behind and scaled linearly; with SDL_TEXTUREACCESS_TARGET the 2D renderer
// can also draw into it. Null (logged) on failure.
SDL_Texture* wrap_texture(SDL_Renderer* renderer, SDL_GPUTexture* texture, int w, int h,
                          SDL_TextureAccess access = SDL_TEXTUREACCESS_STATIC);

// Mip chain of a w x h texture: levels down to 1 x 1, each side halving to no less than 1.
u32 mip_levels(u32 w, u32 h);
// The next mip level of RGBA8 texels: max(1, w / 2) x max(1, h / 2), each texel the rounded
// mean of its 2 x 2 block (what a linear blit of the level above gives).
std::vector<u32> half_size(const u32* rgba, u32 w, u32 h);

// GPU work submitted since the last presented frame. With a window, SDL's Vulkan backend
// recycles finished command buffers (their fences, transfer buffers and the resources released
// meanwhile) only when a frame is presented, and every texture it creates is a submit of its
// own. A load presents nothing: a 6-car race load kept ~1,800 command buffers and fences in
// flight at once (RTX 3080), and a Linux NVIDIA laptop failed race loads with vkCreateFence
// VK_ERROR_OUT_OF_HOST_MEMORY. Past either limit the uploads wait for the GPU, which recycles
// it all (SDL_WaitForGPUIdle).
class PendingGpuWork {
public:
    static constexpr u32 kMaxSubmits = 128;
    static constexpr u64 kMaxBytes = 64ull << 20; // staged upload data
    // True when the caller should wait for the GPU now (the count starts again).
    bool add(u32 submits, u64 bytes);
    void frame_presented() { submits_ = 0, bytes_ = 0; }

private:
    u32 submits_ = 0;
    u64 bytes_ = 0;
};

// After submits besides the frame's own (uploads, texture creation): waits for the GPU when
// the process's PendingGpuWork says so (one GPU device per process).
void note_gpu_submits(SDL_GPUDevice* device, u32 submits, u64 bytes = 0);

// Counts the changes to what models and textures hold on the GPU: every Uploader's copies and every GpuModel update that
// is not the same contents again. The game calls note_gpu_change() when the GPU's contents are in doubt (the app back
// from the background). While gpu_changes() stands still, so do they (View3D::unchanged).
void note_gpu_change();
u64 gpu_changes();

// Batches buffer/texture uploads into one command buffer and one transfer buffer:
//   Uploader up(device); auto* vb = up.buffer(VERTEX, data, size); ...; up.submit();
// Created resources are owned by the caller. Mipmaps are built on the CPU, never with
// SDL_GenerateMipmapsForGPUTexture: its Vulkan blits go zero-sized on non-square textures,
// a GPU fault that loses the device on Mali (e.g. Galaxy A15).
class Uploader {
public:
    explicit Uploader(SDL_GPUDevice* device, BlockFormat compressed = BlockFormat::None);
    // For the small uploads of a frame, on the thread that draws, one Uploader at a time: in the context's kept memory
    // (GpuContext::KeptStaging) and among the frame's gathered uploads.
    explicit Uploader(GpuContext& ctx) : device_(ctx.device()), ctx_(&ctx), staging_(std::move(ctx.kept_staging().bytes)) {
        staging_.clear();
    }
    // Minimum texture dimension eligible for automatic GPU block compression (leaves small PS2
    // native textures bit-exact uncompressed RGBA8 while compressing 512px-4K mod/HD textures).
    static constexpr u32 kMinCompressDim = 512;
    // A picture whose texels are all opaque (opaque_texels) is the caller's to see to: GpuContext::acquire_texture.
    bool will_compress(u32 width, u32 height, bool mipmaps, bool compress) const { return compresses(compressed_, width, height, mipmaps, compress); }
    // The same for an Uploader of block format `format`.
    static bool compresses(BlockFormat format, u32 width, u32 height, bool mipmaps, bool compress) {
        return compress && format != BlockFormat::None && mipmaps && width >= kMinCompressDim && height >= kMinCompressDim &&
               (width & 3u) == 0 && (height & 3u) == 0;
    }
    BlockFormat block_format() const { return compressed_; }
    // The bytes staged for the next submit().
    size_t staged_bytes() const { return staging_.size(); }
    // A mipmapped texture of the levels prepare_texture made (`rgba`: the picture's texels, level 0 of one not compressed).
    SDL_GPUTexture* texture_prepared(const PreparedTexture& prepared, const u32* rgba, bool* compressed = nullptr);
    SDL_GPUBuffer* buffer(SDL_GPUBufferUsageFlags usage, const void* data, u32 size);
    // `compress`: in the Uploader's block format, uncompressed where the device cannot make that one; `compressed` tells.
    // `coverage_ref`: scene::Texture::coverage_ref (0: plain mipmaps).
    SDL_GPUTexture* texture_rgba(u32 width, u32 height, const u32* rgba, bool mipmaps, bool compress = false,
                                 bool* compressed = nullptr, u8 coverage_ref = 0);
    // New texels for a texture made by texture_rgba (same size and mipmaps). cycle: frames
    // still drawing keep the old texels.
    void update_rgba(SDL_GPUTexture* texture, u32 width, u32 height, const u32* rgba, bool mipmaps, bool cycle,
                     u8 coverage_ref = 0);
    bool submit();

private:
    struct Pending {
        SDL_GPUBuffer* buffer;
        SDL_GPUTexture* texture;
        u32 offset, size; // in staging_
        u32 width, height, level;
        bool cycle;
        bool compressed;
    };
    u32 stage(const void* data, u32 size);
    void flush_if_full(size_t incoming);
    // A sampled 2D texture of `compressed_`'s block format (else kColorFormat); null when it could not be made.
    SDL_GPUTexture* new_texture(u32 width, u32 height, u32 levels, bool compressed);
    // Flush staged uploads before a single transfer buffer grows unboundedly (e.g. multi-2K/4K
    // mod car textures), while still batching normal models into one submit.
    static constexpr size_t kFlushBytes = 32u << 20;
    bool flush_failed_ = false; // a flush_if_full() submit failed: the next submit() reports it
    SDL_GPUDevice* device_;
    BlockFormat compressed_ = BlockFormat::None;
    GpuContext* ctx_ = nullptr; // (the constructor for a frame's small uploads)
    std::vector<Pending> pending_;
    // Staged upload data copied into a single transfer buffer per submit(): SDL's Vulkan
    // backend gives each transfer buffer its own device memory allocation.
    std::vector<u8> staging_;
};

// True when this build's SDL supports the shared GPU device path.
bool gpu_renderer_supported();

} // namespace gt3r::render
