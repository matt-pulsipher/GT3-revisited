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
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gt3r::render {

struct CinemaPipelines;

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
    // transparent clear): 1 set to 0, 2 the source alpha laid over it (As + Ad x (1 - As)).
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
    // With plain + fast_plain: same lean fast path with region_uv (FAST + FAST_UVR, 64-byte UBO).
    bool fast_uvr = false;
    // Constant alpha 0 write (WetRoad's frame-alpha clear quad): alpha_zero_frag (0 samplers, 0 UBOs).
    bool alpha_zero = false;
    // Alpha-to-coverage (DrawItem::alpha_coverage, with MSAA): the fragment's alpha, from model.frag's coverage_alpha
    // (params.x past 4), the share of the pixel's samples it covers.
    bool alpha_coverage = false;
    // The scene's own pass writing the lighting passes' G-buffer (View3D::draw, render/cinema_pass.h) at targets 1..3:
    // 1 the pass has those targets and this draw leaves them as they are; 2 it writes them, with model.vert's and
    // model.frag's GBUF variants (a draw whose variants have none leaves them as they are).
    u8 gbuf = 0;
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
               (u64(alpha_coverage) << 42) | ((u64(gbuf) & 3ull) << 43);
    }
};
// pack() keeps every field, in the values each takes (blend up to 5, stencil up to 6, cull, alpha and cover_alpha up to
// 2, offscreen up to 5): one added to the key needs its bits there too.
static_assert(sizeof(PipelineKey) == 35, "PipelineKey has a new field: give it bits in pack()");

struct GpuOptions {
    int msaa = 4;       // 1, 2, 4 or 8; clamped to what the device supports
    bool vsync = true;
    bool debug = false; // backend validation layers
    float render_scale = 1.0f; // 3D resolution relative to the display (0.5..4); the UI stays native
    int anisotropy = 4;        // anisotropic texture filtering: 1 (off), 2, 4, 8 or 16
    bool texture_compression = false; // GPU block-compress static model textures ([video] texture_compression)
    bool gles = false;         // OpenGL ES first, SDL_GPU after ([video] gpu = gles; GT3R_GLES builds)
    bool angle = true;         // Windows: OpenGL ES through ANGLE when bundled (off: gpu = gles_driver)
    // VR builds (GT3R_XR): create the device through the headset's OpenXR runtime when there is
    // one; the 2D renderer then draws offscreen (canvases of xr::Session) instead of the window.
    bool xr = false;
    std::string xr_runtime = "auto"; // [vr] runtime (xr::Session::DeviceRequest::runtime)
    // A file the Vulkan device keeps the pipelines it built in, for the next start (the Android
    // build's SDL: android/sdl-pipeline-cache.patch; other builds' SDL ignores it). Empty: none.
    std::string pipeline_cache;
    // A custom Vulkan driver ([video] gpu_driver; render/vulkan_driver.h, Android arm64): the package it names (its zip's
    // name without .zip, or its meta.json name) in the folder `gpu_driver_dir`. Empty or "system": the system's driver.
    std::string gpu_driver, gpu_driver_dir;
    // A folder for the textures [video] texture_compression encodes in ASTC, for the next start (render/block_cache.h).
    // Empty: none.
    std::string texture_cache;
    // A depth buffer with a stencil, for the car passes on the frame alpha (scene::kFrameAlpha:
    // their destination-alpha test). Not on OpenGL ES. Asked for only while the cars' reflections
    // are per pixel (render/car_reflections.h): D24S8 or D32S8 costs more than depth alone.
    bool stencil = false;
    // HDR output ([video] hdr: render/video_settings.h HdrSettings). Off: the 2D renderer as before. Auto: when the window's
    // display has HDR on (SDL's window properties; Android: GT4Activity/GT3Activity's report) and the swapchain takes a
    // linear HDR composition; on: whenever it takes one. The 2D renderer then composes in linear light (scRGB) and the
    // optional passes' tone mapping keeps the highlights above SDR white (render/cinema_pass.h).
    int hdr_output = 0; // 0 off, 1 auto, 2 on
    float hdr_peak_nits = 0; // the display's peak, 0: as the display reports it
    float hdr_ui_nits = 0;   // SDR white (menus, the picture's 1.0), 0: as the display reports it
};

class Uploader;
class GpuContext;

// The renderer property that points at its GpuContext (render_picture).
inline constexpr const char* kGpuContextProperty = "gt3r.gpu_context";
// Draws `texture`, one of our wrapped GPU pictures (wrap_texture: sRGB-encoded 8 bits), with SDL's 2D renderer, as
// SDL_RenderTexture does: decoded to linear light and scaled to SDR white on an HDR output (GpuContext::hdr_output),
// which takes a texture SDL did not create as linear; as it is otherwise.
bool render_picture(SDL_Renderer* r, SDL_Texture* texture, const SDL_FRect* src, const SDL_FRect* dst);

// The memory of small uploads made every frame (animated textures), kept from one to the next: a transfer buffer created
// and freed for each took the CPU longer than the data in it. SDL cycles it while the GPU still reads the last one.
struct KeptStaging {
    std::vector<u8> bytes;
    SDL_GPUTransferBuffer* buffer = nullptr;
    u32 capacity = 0;
    static constexpr u32 kMost = 4u << 20; // (larger uploads take a buffer of their own)
};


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
    std::vector<std::vector<u8>> blocks;
    std::vector<std::vector<u32>> texels;
};
// What acquire_texture works out for a new texture, on any thread: `rgba` the width x height texels, `compressed` the
// Uploader's block format (GpuContext::compressed_format()), `compress` acquire_texture's.
// `pack`: a texture pack's picture (scene::Texture::pack; block_encodable).
PreparedTexture prepare_texture(BlockFormat compressed, u32 width, u32 height, const u32* rgba, const std::array<u64, 2>& hash,
                                bool compress, bool pack = false);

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
    // HDR output (GpuOptions::hdr_output): the 2D renderer composes in linear light (scRGB, 1.0 = 80 nits) on an HDR
    // swapchain. hdr_output_supported: the swapchain takes such a composition on this window (known at start whatever
    // the setting, for the settings page); display_hdr: the display reports HDR on.
    bool hdr_output() const { return hdr_output_; }
    // A test of the HDR picture on any display (GT3R_HDR_PROBE=<headroom>): the 3D views tone-map into their HDR target
    // with that headroom though the output stays SDR (SDL draws it clipped to SDR white), and View3D writes the target's
    // values to GT3R_HDR_PROBE_DUMP when it is set. 0 otherwise.
    float hdr_probe() const { return hdr_probe_; }
    bool hdr_output_supported() const { return hdr_capable_; }
    bool display_hdr() const { return display_hdr_; }
    // With hdr_output: the brightest the picture may go, in multiples of SDR white (the display's peak over its SDR white,
    // after the [video] overrides; at least 1), for the tone mapping. 1 otherwise.
    float hdr_headroom() const;
    // With hdr_output: SDR white in scRGB units, as the 2D renderer scales SDR content (its SDR white point times its
    // colour scale). 1 otherwise.
    float sdr_white() const;
    // With hdr_output: the state SDL's renderer draws our 8-bit pictures with (render_picture); null otherwise.
    SDL_GPURenderState* srgb_picture_state();
    // Fused post-grade fragment shader for SDL_GPURenderState (View3D::present).
    SDL_GPUShader* present_grade_shader() const { return fs_present_grade_; }
    // The optional lighting, post-processing and spray passes (render/cinema_pass.h) can run: a device that takes
    // SPIR-V (Vulkan) or MSL (Metal) shaders, not OpenGL ES.
    bool cinema_supported() const;
    // Starts building those passes' shaders and pipelines on a background thread, once (later calls do
    // nothing): when a setting that uses them is on at startup or is switched on, so they are ready
    // before a race needs them. cinema_pipelines(): null until they are built (and when they cannot be).
    void prepare_cinema();
    const CinemaPipelines* cinema_pipelines() const {
        return cinema_ready_.load(std::memory_order_acquire) ? cinema_.get() : nullptr;
    }
    bool cinema_ready() const { return cinema_pipelines() != nullptr; }
    // The scene's own pass can write the lighting passes' G-buffer (PipelineKey::gbuf): the GBUF shader variants were
    // created (not OpenGL ES). The G-buffer's normal target's format (R10G10B10A2 where the device renders to it and
    // samples it, else RGBA16F; CinemaPass's too), its velocity's and its albedo's.
    bool gbuffer_shaders() const { return gbuf_vs_[0] != nullptr; }
    // Arm's Mali and Immortalis GPUs run half precision (mediump, SPIR-V RelaxedPrecision) at twice the rate and with half
    // the registers; CinemaPass then takes the half-precision builds of its passes at the picture's size (the upscaler,
    // the sharpening, the bloom, the motion blur's gather and composite). Elsewhere the full-precision ones (other drivers
    // do not narrow, or narrow differently). GT3R_HALF_PRECISION=0 / 1 forces either way.
    bool half_precision_passes() const { return half_precision_passes_; }
    // Whether View3D writes the lighting G-buffer in the scene's own pass (phones and tablets; GT3R_GBUF_MERGED /
    // GT3R_GBUF_SEPARATE force it): see View3D::draw.
    static bool gbuffer_merged();
    SDL_GPUTextureFormat gbuf_dn_format() const { return gbuf_dn_format_; }
    // (The G-buffer's formats are these alone: CinemaPass's targets and every pipeline that draws into them take them from
    // here. With the scene's colour that is 160 bits a pixel, past the 128 Arm advises for a tile GPU's pass; the
    // velocity could go to RG16F with the roughness and the class elsewhere, a change of the lighting passes too.)
    static constexpr SDL_GPUTextureFormat kGbufVmFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    static constexpr SDL_GPUTextureFormat kGbufAlbFormat = kColorFormat;
    // The depth format is sampled too, one sample per pixel: the lighting passes read the scene's own depth then.
    bool depth_sampleable() const { return depth_sampleable_; }
    // Block-compressed textures for opaque pictures ([video] texture_compression). The format is the first of ASTC 4x4,
    // BC7 and BC3 the device offers and draws right: each is tried with a picture of known texels
    // (check_block_format) the first time the setting is on. Not supported: none left.
    bool texture_compression_supported() const { return hw_compressed_format_ != BlockFormat::None; }
    bool texture_compression() const { return texture_compression_ && hw_compressed_format_ != BlockFormat::None; }
    void set_texture_compression(bool on);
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
    // drops cached pipelines.
    void set_msaa(int samples);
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
    u64 pipeline_generation() const { return pipelines_gen_.load(std::memory_order_acquire); }
    // Creates the pipelines races and menus draw with on a background thread, ahead of their
    // first use: one takes ~65 ms on a Galaxy A15 (Mali), a stutter the first time each blend /
    // cull / write combination appears in a session. Not on OpenGL ES (its objects belong to
    // the context, on the main thread).
    void warm_pipelines();
    // The models' textures sampled with this many mip levels added (negative: sharper), for a scene drawn smaller than the
    // picture it is rebuilt into (CinemaOptions::upscale): the picture's pixels then pick the level, not the scene's.
    // Rounded to quarters (each value one set of samplers, made once); 0 by default. Samplers without mips are left as they are.
    // (SDL's Metal backend ignores a sampler's mip_lod_bias: on macOS and iOS the textures keep the scene's own levels.)
    void set_lod_bias(float bias);
    // no_mips: the full-size image only (GS MXL 0), linear, no anisotropy.
    SDL_GPUSampler* sampler(bool clamp_u, bool clamp_v, bool no_mips = false) const {
        if (lod_bias_ != 0.0f && !no_mips && biased_[(clamp_u ? 1 : 0) | (clamp_v ? 2 : 0)])
            return biased_[(clamp_u ? 1 : 0) | (clamp_v ? 2 : 0)];
        return samplers_[(clamp_u ? 1 : 0) | (clamp_v ? 2 : 0) | (no_mips ? 4 : 0)];
    }
    SDL_GPUTexture* white_texture() const { return white_; }
    KeptStaging& kept_staging() { return kept_staging_; } // (Uploader)
    // A frame's small uploads (animated textures, moving models) in one command buffer rather than one each: while
    // gather_uploads is on they are recorded there, and go before whatever View3D submits next (flush_uploads). Every
    // upload takes new backing memory (cycled), so draws already recorded keep what they were given. Off, or on OpenGL ES:
    // upload_pass is null and each upload is submitted by itself.
    void gather_uploads(bool on);
    SDL_GPUCopyPass* upload_pass();
    void flush_uploads();

    // Mipmapped RGBA8 textures shared by content: identical texels are one GPU texture,
    // counted per holder (GpuModel). GT3 repeats most textures across LOD sets and models (a
    // race: 3,674 uploads, 839 distinct), and the Galaxy A15's Mali driver spends ~185 KB of
    // memory on every texture object besides its texels. New ones upload with `up`.
    // `hash` (when known): texel_hash of the width x height texels. `pack`: a texture pack's picture (block_encodable).
    SDL_GPUTexture* acquire_texture(Uploader& up, u32 width, u32 height, const u32* rgba,
                                    const std::array<u64, 2>* hash = nullptr, bool compress = false,
                                    bool* out_compressed = nullptr, bool pack = false);
    // acquire_texture of a texture prepare_texture made (`rgba`: its texels; `compress`, `pack`: as made with). One made for
    // another block format than `up`'s is made here as acquire_texture makes it.
    SDL_GPUTexture* acquire_prepared(Uploader& up, const PreparedTexture& prepared, const u32* rgba, bool compress,
                                     bool* out_compressed = nullptr, bool pack = false);
    // Drops a hold from acquire_texture; other textures are released outright.
    void release_texture(SDL_GPUTexture* texture);
    // Before rewriting a texture's texels: takes it out of the sharing when the caller is its
    // only holder (true; it is then the caller's own, released with release_texture as before).
    // False when others hold it too: the caller needs a texture of its own.
    bool take_texture(SDL_GPUTexture* texture);

    // After each presented frame: SDL has recycled the finished GPU work (see PendingGpuWork).
    void frame_presented();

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
    bool build_pipeline(const PipelineKey& key); // into pipelines_ unless there; true when built
    void stop_warming();
    void release_pipelines();

    bool open_sdl_gpu(SDL_Window* window, const GpuOptions& options);
    bool open_gles(SDL_Window* window, const GpuOptions& options);

    SDL_GPUDevice* device_ = nullptr;
    bool gles_ = false;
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
    // HDR output (hdr_output()): what the window and display offered at start, the overrides, and srgb_picture's state.
    bool hdr_output_ = false, hdr_capable_ = false, display_hdr_ = false;
    float hdr_peak_nits_ = 0, hdr_ui_nits_ = 0, display_headroom_ = 1.0f, hdr_probe_ = 0;
    SDL_GPUShader* fs_srgb_picture_ = nullptr;
    SDL_GPURenderState* srgb_state_ = nullptr;
    bool srgb_state_failed_ = false;
    void open_renderer(SDL_Window* window, const GpuOptions& options);
    // model.vert's and model.frag's SPIN_COPIES variants (null: spin_turn items drawn plain)
    SDL_GPUShader *vs_copy_ = nullptr, *fs_copy_ = nullptr;
    SDL_GPUShader* fs_half_ = nullptr; // model.frag's HALF_SAMPLES variant (PipelineKey::half_samples)
    // The GBUF variants (PipelineKey::gbuf 2): model.vert's plain, FAST_VERT, CLIPPED and SPIN_COPIES; model.frag's
    // full, PLAIN, PLAIN NO_DISCARD, FAST, FAST NO_DISCARD, FAST FAST_UVR, FAST FAST_UVR NO_DISCARD, FX and SPIN_COPIES.
    SDL_GPUShader* gbuf_vs_[4] = {};
    SDL_GPUShader* gbuf_fs_[9] = {};
    SDL_GPUTextureFormat gbuf_dn_format_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    bool depth_sampleable_ = false;
    bool half_precision_passes_ = false;
    bool gbuf_warm_ = false; // the lighting passes were asked for: warm_pipelines builds the G-buffer pass's keys too
    SDL_GPUSampler* samplers_[8] = {};
    SDL_GPUSampler* biased_[4] = {}; // (set_lod_bias: the mipped samplers at biased_lod_)
    float lod_bias_ = 0.0f, biased_lod_ = 0.0f;
    SDL_GPUTexture* white_ = nullptr;
    KeptStaging kept_staging_;
    bool gather_ = false;
    SDL_GPUCommandBuffer* gather_cmd_ = nullptr;
    SDL_GPUCopyPass* gather_pass_ = nullptr;
    SDL_GPUTextureFormat depth_format_ = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    bool stencil_ = false, stencil_supported_ = false;
    SDL_GPUTextureFormat accum_format_ = kColorFormat;
    BlockFormat hw_compressed_format_ = BlockFormat::None;
    bool texture_compression_ = false, compression_checked_ = false;
    SDL_GPUSampleCount samples_ = SDL_GPU_SAMPLECOUNT_1;
    bool msaa_supported(SDL_GPUSampleCount c) const; // both the color and the depth target
    std::unordered_map<u64, SDL_GPUGraphicsPipeline*> pipelines_;
    std::mutex pipelines_mutex_; // pipelines_ (warm_pipelines' thread adds to it)
    std::atomic<u64> pipelines_gen_{1};
    std::thread warm_thread_;
    std::atomic<bool> warm_stop_{false};
    bool warm_ = false; // warm_pipelines was asked for (again after an MSAA change)
    std::unique_ptr<CinemaPipelines> cinema_; // prepare_cinema's, built by cinema_thread_
    std::thread cinema_thread_;
    std::atomic<bool> cinema_ready_{false}, cinema_stop_{false};
    void stop_cinema(); // waits for cinema_thread_ (stopping it) and releases cinema_
    struct TextureKey {
        u32 width, height;
        u64 hash[2]; // two independent 64-bit hashes of the texels
        bool compressed = false;
        auto operator<=>(const TextureKey&) const = default;
    };
    struct SharedTexture {
        TextureKey key;
        u32 holders;
    };
    std::map<TextureKey, SDL_GPUTexture*> textures_by_key_;
    std::map<SDL_GPUTexture*, SharedTexture> shared_textures_;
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

// Batches buffer/texture uploads into one command buffer and one transfer buffer:
//   Uploader up(device); auto* vb = up.buffer(VERTEX, data, size); ...; up.submit();
// Created resources are owned by the caller. Mipmaps are built on the CPU, never with
// SDL_GenerateMipmapsForGPUTexture: its Vulkan blits go zero-sized on non-square textures,
// a GPU fault that loses the device on Mali (e.g. Galaxy A15).
class Uploader {
public:
    explicit Uploader(SDL_GPUDevice* device, BlockFormat compressed = BlockFormat::None);
    // For small uploads made every frame: with the context's kept memory, and among its gathered uploads (one such Uploader
    // at a time, on the thread that draws).
    explicit Uploader(GpuContext& ctx) : device_(ctx.device()), kept_(&ctx.kept_staging()), ctx_(&ctx) {
        staging_ = std::move(kept_->bytes);
        staging_.clear();
    }
    ~Uploader() {
        if (kept_) kept_->bytes = std::move(staging_);
    }
    Uploader(Uploader&& o) noexcept = default;
    Uploader& operator=(Uploader&&) = delete;
    // Minimum texture dimension eligible for automatic GPU block compression (leaves small PS2
    // native textures bit-exact uncompressed RGBA8 while compressing 512px-4K mod/HD textures).
    static constexpr u32 kMinCompressDim = 512;
    // ASTC's (phones and tablets, whose texture reads cost most): the disc's own textures too, from this side up.
    static constexpr u32 kMinAstcDim = 64;
    // The smallest side `format` compresses (GT3R_TEXTURE_MIN_SIDE: another, testing).
    static u32 min_compress_side(BlockFormat format);
    // Which pictures may be (block_encodable: opaque ones, a texture pack's in ASTC) is the caller's to see to:
    // GpuContext::acquire_texture.
    bool will_compress(u32 width, u32 height, bool mipmaps, bool compress) const { return compresses(compressed_, width, height, mipmaps, compress); }
    // The same for an Uploader of block format `format`. A BC format's sides are fours (Direct3D's rule for them, kept);
    // ASTC's need not be sixes (Vulkan and OpenGL ES take partial blocks at the edges).
    static bool compresses(BlockFormat format, u32 width, u32 height, bool mipmaps, bool compress) {
        const u32 min_side = min_compress_side(format);
        return compress && format != BlockFormat::None && mipmaps && width >= min_side && height >= min_side &&
               (is_astc(format) || ((width & 3u) == 0 && (height & 3u) == 0));
    }
    BlockFormat block_format() const { return compressed_; }
    // The bytes staged for the next submit().
    size_t staged_bytes() const { return staging_.size(); }
    // A mipmapped texture of the levels prepare_texture made (`rgba`: the picture's texels, level 0 of one not compressed).
    SDL_GPUTexture* texture_prepared(const PreparedTexture& prepared, const u32* rgba, bool* compressed = nullptr);
    SDL_GPUBuffer* buffer(SDL_GPUBufferUsageFlags usage, const void* data, u32 size);
    // `compress`: in the Uploader's block format, uncompressed where the device cannot make that one; `compressed` tells.
    // `hash`: the texels' texel_hash, for the disk cache of encoded blocks (render/block_cache.h); none, not kept.
    SDL_GPUTexture* texture_rgba(u32 width, u32 height, const u32* rgba, bool mipmaps, bool compress = false,
                                 bool* compressed = nullptr, const std::array<u64, 2>* hash = nullptr);
    // New texels for a texture made by texture_rgba (same size and mipmaps). cycle: frames
    // still drawing keep the old texels.
    void update_rgba(SDL_GPUTexture* texture, u32 width, u32 height, const u32* rgba, bool mipmaps, bool cycle);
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
    // Flush staged uploads before a single transfer buffer grows unboundedly (e.g. multi-2K/4K
    // mod car textures), while still batching normal models into one submit.
    static constexpr size_t kFlushBytes = 32u << 20;
    bool flush_failed_ = false; // a flush_if_full() submit failed: the next submit() reports it
    SDL_GPUDevice* device_;
    BlockFormat compressed_ = BlockFormat::None;
    KeptStaging* kept_ = nullptr;
    GpuContext* ctx_ = nullptr;
    std::vector<Pending> pending_;
    // Staged upload data copied into a single transfer buffer per submit(): SDL's Vulkan
    // backend gives each transfer buffer its own device memory allocation.
    std::vector<u8> staging_;
};

// True when this build's SDL supports the shared GPU device path.
bool gpu_renderer_supported();

} // namespace gt3r::render
