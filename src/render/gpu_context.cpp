#include "render/gpu_context.h"
#include "render/block_cache.h"
#include "render/cinema_pass.h"
#include "render/asr.h"
#include "render/dlss.h"
#include "render/fsr.h"
#include "render/gpu_timing.h"
#include "render/rt_hw.h"
#include "render/vulkan_driver.h"
#include "base/texel_hash.h"

#include "base/flight_recorder.h"
#include "base/log.h"
#include "platform/display_hdr.h"
#include "platform/render_scale.h"
#include "render/guard_band.h"
#include "render/shaders/generated/alpha_fill_frag.h"
#include "render/shaders/generated/alpha_zero_frag.h"
#include "render/shaders/generated/gamma_vert.h"
#include "render/shaders/generated/model_clip_vert.h"
#include "render/shaders/generated/model_frag.h"
#include "render/shaders/generated/model_frag_copy.h"
#include "render/shaders/generated/model_frag_env.h"
#include "render/shaders/generated/model_frag_fast.h"
#include "render/shaders/generated/model_frag_fast_opaque.h"
#include "render/shaders/generated/model_frag_fast_uvr.h"
#include "render/shaders/generated/model_frag_fast_uvr_opaque.h"
#include "render/shaders/generated/model_frag_filter.h"
#include "render/shaders/generated/model_frag_fx.h"
#include "render/shaders/generated/model_frag_half.h"
#include "render/shaders/generated/model_frag_opaque.h"
#include "render/shaders/generated/model_frag_plain.h"
#include "render/shaders/generated/model_frag_post.h"
#include "render/shaders/generated/model_frag_resample.h"
#include "render/shaders/generated/model_vert.h"
#include "render/shaders/generated/model_vert_copy.h"
#include "render/shaders/generated/model_vert_depth.h"
#include "render/shaders/generated/model_vert_fast.h"
#include "render/shaders/generated/no_color_frag.h"
#include "render/shaders/generated/model_vert_gbuf.h"
#include "render/shaders/generated/model_vert_fast_gbuf.h"
#include "render/shaders/generated/model_clip_vert_gbuf.h"
#include "render/shaders/generated/model_vert_copy_gbuf.h"
#include "render/shaders/generated/model_frag_gbuf.h"
#include "render/shaders/generated/model_frag_plain_gbuf.h"
#include "render/shaders/generated/model_frag_opaque_gbuf.h"
#include "render/shaders/generated/model_frag_fast_gbuf.h"
#include "render/shaders/generated/model_frag_fast_opaque_gbuf.h"
#include "render/shaders/generated/model_frag_fast_uvr_gbuf.h"
#include "render/shaders/generated/model_frag_fast_uvr_opaque_gbuf.h"
#include "render/shaders/generated/model_frag_fx_gbuf.h"
#include "render/shaders/generated/model_frag_copy_gbuf.h"
#include "render/shaders/generated/present_grade_frag.h"
#include "render/shaders/generated/srgb_picture_frag.h"
#include "render/shaders/generated/texture_check_frag.h"
#include "scene/model.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_set>
#ifdef __ANDROID__
#include <sys/prctl.h>
#endif

#define GT3R_HAVE_GPU_RENDERER SDL_VERSION_ATLEAST(3, 4, 0)

namespace gt3r::render {

bool gpu_renderer_supported() { return GT3R_HAVE_GPU_RENDERER; }

std::unique_ptr<GpuContext> GpuContext::create(SDL_Window* window, const GpuOptions& options) {
#if GT3R_HAVE_GPU_RENDERER
    std::unique_ptr<GpuContext> ctx(new GpuContext());
    if (!ctx->init(window, options)) return nullptr;
    return ctx;
#else
    (void)window;
    (void)options;
    LOG_WARN("3D renderer disabled: built against SDL %d.%d.%d, needs 3.4 or later", SDL_MAJOR_VERSION,
             SDL_MINOR_VERSION, SDL_MICRO_VERSION);
    return nullptr;
#endif
}

bool GpuContext::open_sdl_gpu(SDL_Window* window, const GpuOptions& options) {
#if GT3R_HAVE_GPU_RENDERER
    // Ask only for the optional Vulkan features the renderer uses. SDL requests clip distances,
    // depth clamping and first-instance indirect draws by default, and rejects every GPU without
    // them, e.g. Mali (Pixel, Galaxy, Tensor phones), which lacks shaderClipDistance. We clip
    // depth normally, draw directly and write no clip distances. Anisotropic filtering is the one
    // we use: a GPU without it gets a second try with it off (anisotropy_ = false).
    // A custom Vulkan driver ([video] gpu_driver, render/vulkan_driver.h): SDL opens it in place of the system's.
    vulkan_driver::prepare(options.gpu_driver, options.gpu_driver_dir);
#if GT3R_XR
    // A headset: through its OpenXR runtime, with the same features as below. One attempt on the
    // Quest (its runtime cannot be set up a second time in a process); desktops try again for a
    // while when the runtime's compositor is still starting (Session::retry_device).
    xr_request_.runtime = options.xr_runtime;
    for (int attempt = 0; options.xr && !device_; ++attempt) {
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, options.debug);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, true);
        const bool prepared = xr::Session::prepare_device(props, xr_request_);
        if (prepared) device_ = SDL_CreateGPUDeviceWithProperties(props);
        SDL_DestroyProperties(props);
        if (device_) {
            xr_ = true;
        } else if (!prepared) {
            LOG_INFO("VR: no headset; using the window");
            break;
        } else if (!xr::Session::retry_device(attempt)) {
            LOG_INFO("VR: no headset (%s); using the window", SDL_GetError());
            break;
        } else {
            SDL_Delay(1000);
        }
    }
    // NVIDIA DLSS (render/dlss.h, GT3R_DLSS builds): the device made through NVIDIA Streamline's Vulkan loader, which
    // adds what DLSS needs, and from the driver's own when it cannot be (DLSS then stays off).
    bool dlss_device = false;
    for (bool aniso : {true, false}) {
        if (device_) break;
#else
    bool dlss_device = false;
    for (bool aniso : {true, false}) {
#endif
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, options.debug);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, aniso);
        if (!options.pipeline_cache.empty())
            SDL_SetStringProperty(props, "SDL.gpu.device.create.vulkan.pipeline_cache_file", options.pipeline_cache.c_str());
        const bool with_dlss = dlss::prepare_device(props);
        // Ray queries on the GPU's ray tracing hardware (render/rt_hw.h, GT3R_VULKAN_EXT builds): asked for too, with
        // Vulkan 1.2 when DLSS asks for no version; SDL turns them on only where the device has them.
        const bool with_options = SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, nullptr) != nullptr;
        rt_hw::prepare_device(props);
        const bool rt_options = !with_options && SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, nullptr);
        // Arm ASR's 16-bit shader arithmetic (render/asr.h, GT3R_ASR builds), taken out again if the device cannot have it.
        const bool asr_options = asr::prepare_device(props);
        device_ = SDL_CreateGPUDeviceWithProperties(props);
        if (!device_ && asr_options) asr::device_failed(props), device_ = SDL_CreateGPUDeviceWithProperties(props);
        if (!device_ && (with_dlss || rt_options)) {
            if (with_dlss) dlss::device_created(nullptr); // (back to the driver's own Vulkan loader)
            if (rt_options) SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, nullptr);
            device_ = SDL_CreateGPUDeviceWithProperties(props);
        } else {
            dlss_device = with_dlss && device_;
        }
        if (!device_ && vulkan_driver::active()) { // (no device on the custom driver: the system's, logged)
            vulkan_driver::use_system();
            device_ = SDL_CreateGPUDeviceWithProperties(props);
        }
        SDL_DestroyProperties(props);
        if (device_) {
            anisotropy_ = aniso;
            if (!aniso) LOG_INFO("3D renderer: anisotropic filtering unavailable on this GPU");
            break;
        }
    }
    if (dlss_device) dlss::device_created(device_);
    fsr::device_created(device_); // (AMD FSR: render/fsr.h, GT3R_FSR builds)
    asr::device_created(device_); // (Arm ASR: render/asr.h, GT3R_ASR builds)
    rt_hw::device_created(device_);
    if (!device_) {
        LOG_WARN("No SDL_GPU device: %s", SDL_GetError());
        return false;
    }
    const SDL_PropertiesID device_props = SDL_GetGPUDeviceProperties(device_);
    const char* gpu_name = SDL_GetStringProperty(device_props, SDL_PROP_GPU_DEVICE_NAME_STRING, "");
    const char* driver = SDL_GetStringProperty(device_props, SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING, nullptr);
    if (!driver) driver = SDL_GetStringProperty(device_props, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, "");
    LOG_INFO("3D renderer: GPU %s%s%s", gpu_name, *driver ? ", driver " : "", driver);
    half_precision_passes_ = std::strstr(gpu_name, "Mali") != nullptr || std::strstr(gpu_name, "Immortalis") != nullptr;
    if (const char* hp = SDL_getenv("GT3R_HALF_PRECISION"); hp && (*hp == '0' || *hp == '1')) half_precision_passes_ = *hp == '1';
    if (half_precision_passes_) LOG_INFO("3D renderer: the passes at the picture's size in half precision");
    // The 2D renderer claims the window and owns the swapchain (a headset: offscreen, it draws
    // into the session's canvases and the headset sets the pace).
    SDL_Window* target = window;
#if GT3R_XR
    if (xr_) target = nullptr;
#endif
    open_renderer(target, options);
    if (!renderer_) {
        LOG_WARN("SDL_CreateGPURenderer failed: %s", SDL_GetError());
        SDL_DestroyGPUDevice(device_);
        device_ = nullptr;
        return false;
    }
    return true;
#else
    (void)window;
    (void)options;
    return false;
#endif
}

#if GT3R_HAVE_GPU_RENDERER
namespace {

const char* composition_name(SDL_GPUSwapchainComposition c) {
    switch (c) {
    case SDL_GPU_SWAPCHAINCOMPOSITION_SDR: return "SDR";
    case SDL_GPU_SWAPCHAINCOMPOSITION_SDR_LINEAR: return "SDR linear";
    case SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR: return "HDR extended linear (scRGB)";
    case SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084: return "HDR10 (PQ)";
    }
    return "?";
}

// SDL's renderer on our device for `window`, composing in `colorspace` (null when SDL takes no such output).
SDL_Renderer* create_renderer(SDL_GPUDevice* device, SDL_Window* window, SDL_Colorspace colorspace) {
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_GPU_DEVICE_POINTER, device);
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, window);
    SDL_SetStringProperty(props, SDL_PROP_RENDERER_CREATE_NAME_STRING, SDL_GPU_RENDERER);
    SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_OUTPUT_COLORSPACE_NUMBER, colorspace);
    SDL_Renderer* r = SDL_CreateRendererWithProperties(props);
    SDL_DestroyProperties(props);
    return r;
}

} // namespace

// The 2D renderer on the window, SDR or, with GpuOptions::hdr_output, composing in linear light on an HDR swapchain.
//
// SDL 3.4's GPU renderer takes an sRGB output (SDR swapchain) or a linear one (SDL_COLORSPACE_SRGB_LINEAR: scRGB on an
// R16G16B16A16_FLOAT HDR_EXTENDED_LINEAR swapchain); its HDR10 output is commented out in 3.4.22 (SDL_render_gpu.c
// GPU_CreateRenderer) and allowed on SDL's main branch, where PQ on 10 bits halves the swapchain's bytes - what a tile
// GPU wants. HDR10 is asked for first on phones and tablets, so a newer SDL takes it; 3.4.22 refuses it and the linear
// output is used. SDL 3.4.22 reports a display's HDR (the window's HDR properties) on Windows and macOS, not on Android:
// there the activity's report is taken (platform/display_hdr.h).
void GpuContext::open_renderer(SDL_Window* window, const GpuOptions& options) {
    hdr_peak_nits_ = std::max(options.hdr_peak_nits, 0.0f), hdr_ui_nits_ = std::max(options.hdr_ui_nits, 0.0f);
    if (const char* probe = SDL_getenv("GT3R_HDR_PROBE")) hdr_probe_ = std::clamp(float(std::atof(probe)), 0.0f, 100.0f);
    const SDL_PropertiesID wp = window ? SDL_GetWindowProperties(window) : 0;
    const platform::DisplayHdr android = platform::query_display_hdr();
    display_hdr_ = window && (SDL_GetBooleanProperty(wp, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false) || android.hdr);
    display_headroom_ = window ? std::max(SDL_GetFloatProperty(wp, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f), 1.0f) : 1.0f;
    // (Android: its HDR / SDR ratio, else the display's peak over BT.2408's 203-nit reference white, as SDR white there is
    // the display's own brightness, not a number of nits.)
    if (android.headroom > display_headroom_) display_headroom_ = android.headroom;
    else if (android.headroom <= 0 && android.peak_nits > 203.0f) display_headroom_ = std::max(display_headroom_, android.peak_nits / 203.0f);
    bool linear_ok = false, hdr10_ok = false;
    if (window && options.hdr_output != 0) {
        // (The renderer claims the window itself: claimed here only to ask, then handed back.)
        if (SDL_ClaimWindowForGPUDevice(device_, window)) {
            linear_ok = SDL_WindowSupportsGPUSwapchainComposition(device_, window, SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR);
            hdr10_ok = SDL_WindowSupportsGPUSwapchainComposition(device_, window, SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084);
            SDL_ReleaseWindowFromGPUDevice(device_, window);
        }
        const bool want = options.hdr_output == 2 || display_hdr_;
        if (want && hdr10_ok && platform::is_mobile()) {
            if ((renderer_ = create_renderer(device_, window, SDL_COLORSPACE_HDR10)))
                hdr_output_ = true;
            else
                LOG_INFO("HDR output: SDL's 2D renderer takes no HDR10 output in SDL %d.%d.%d (%s); linear (scRGB) instead",
                         SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION, SDL_GetError());
        }
        if (!renderer_ && want && linear_ok) {
            if ((renderer_ = create_renderer(device_, window, SDL_COLORSPACE_SRGB_LINEAR))) hdr_output_ = true;
            else LOG_WARN("HDR output: no linear 2D renderer (%s); SDR", SDL_GetError());
        }
    }
    // (a custom driver: a mark in the log before its swapchain, the first thing that driver does with the window)
    if (!renderer_ && vulkan_driver::active()) LOG_INFO("GPU driver: %s: the window's swapchain (SDL_CreateGPURenderer)", vulkan_driver::in_use().c_str());
    if (!renderer_) renderer_ = SDL_CreateGPURenderer(device_, window);
    if (!renderer_ || !window) return;
    // Frames the CPU may run ahead of the display. SDL's 2 make a frame a little over one refresh wait for the next one
    // on a FIFO-only swapchain (a phone's): 9 ms of work at 120 Hz shows at 60.
    if (const char* f = SDL_getenv("GT3R_FRAMES_IN_FLIGHT"); f && *f) {
        const int n = std::clamp(SDL_atoi(f), 1, 3);
        if (!SDL_SetGPUAllowedFramesInFlight(device_, Uint32(n))) LOG_WARN("Frames in flight: %d refused (%s)", n, SDL_GetError());
    }
    LOG_INFO("Present modes: vsync yes, mailbox %s, immediate %s",
             SDL_WindowSupportsGPUPresentMode(device_, window, SDL_GPU_PRESENTMODE_MAILBOX) ? "yes" : "no",
             SDL_WindowSupportsGPUPresentMode(device_, window, SDL_GPU_PRESENTMODE_IMMEDIATE) ? "yes" : "no");
    // The window is the renderer's now: what its swapchain takes, for the settings page whatever was asked.
    if (options.hdr_output == 0) {
        linear_ok = SDL_WindowSupportsGPUSwapchainComposition(device_, window, SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR);
        hdr10_ok = SDL_WindowSupportsGPUSwapchainComposition(device_, window, SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084);
    }
    hdr_capable_ = linear_ok;
    const SDL_PropertiesID rp = SDL_GetRendererProperties(renderer_);
    const float white = SDL_GetFloatProperty(wp, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
    LOG_INFO("HDR output: %s ([video] hdr %s); display HDR %s (SDL %s, Android %s: %.0f nits peak), SDR white %.2f (%.0f nits), "
             "headroom %.2f; swapchain HDR scRGB %s, HDR10 %s; the 2D renderer's swapchain %s, format %d, SDR white point %.2f, headroom %.2f",
             hdr_output_ ? "on" : "off", options.hdr_output == 0 ? "off" : options.hdr_output == 1 ? "auto" : "on",
             display_hdr_ ? "on" : "off", SDL_GetBooleanProperty(wp, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false) ? "on" : "off",
             android.hdr ? "on" : android.known ? "off" : "-", double(android.peak_nits), double(white), double(white * 80.0f),
             double(display_headroom_), linear_ok ? "yes" : "no", hdr10_ok ? "yes" : "no",
             composition_name(hdr_output_ ? (SDL_GetGPUSwapchainTextureFormat(device_, window) == SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM
                                                  ? SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084
                                                  : SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR)
                                            : SDL_GPU_SWAPCHAINCOMPOSITION_SDR),
             int(SDL_GetGPUSwapchainTextureFormat(device_, window)), double(SDL_GetFloatProperty(rp, SDL_PROP_RENDERER_SDR_WHITE_POINT_FLOAT, 1.0f)),
             double(SDL_GetFloatProperty(rp, SDL_PROP_RENDERER_HDR_HEADROOM_FLOAT, 1.0f)));
    if (hdr_output_) {
        // [video] hdr_ui_nits: SDR white at that luminance (SDL scales SDR content by its colour scale times the display's
        // SDR white).
        if (hdr_ui_nits_ > 0 && white > 0) SDL_SetRenderColorScale(renderer_, (hdr_ui_nits_ / 80.0f) / white);
        platform::request_hdr_window(true);
    }
}
#endif

float GpuContext::sdr_white() const {
    if (!hdr_output_ || !renderer_) return 1.0f;
    float scale = 1.0f;
    SDL_GetRenderColorScale(renderer_, &scale);
    return SDL_GetFloatProperty(SDL_GetRendererProperties(renderer_), SDL_PROP_RENDERER_SDR_WHITE_POINT_FLOAT, 1.0f) * scale;
}

float GpuContext::hdr_headroom() const {
    if (hdr_probe_ > 1 && !hdr_output_) return hdr_probe_;
    if (!hdr_output_ || !renderer_) return 1.0f;
    // The display's (the renderer's follows the window as it moves between displays; Android's from the activity), then
    // the overrides: a peak in nits over SDR white in nits.
    const float reported = SDL_GetFloatProperty(SDL_GetRendererProperties(renderer_), SDL_PROP_RENDERER_HDR_HEADROOM_FLOAT, 1.0f);
    float headroom = reported > 1.0f ? reported : display_headroom_;
    const float white_nits = sdr_white() * 80.0f;
    if (hdr_peak_nits_ > 0 && white_nits > 0) headroom = hdr_peak_nits_ / white_nits;
    else if (hdr_ui_nits_ > 0) {
        // (SDR white moved by the override: the display's peak stays where it is.)
        const float display_white = SDL_GetFloatProperty(SDL_GetRendererProperties(renderer_), SDL_PROP_RENDERER_SDR_WHITE_POINT_FLOAT, 1.0f) * 80.0f;
        headroom = headroom * display_white / std::max(white_nits, 1.0f);
    }
    return std::clamp(headroom, 1.0f, 100.0f);
}

SDL_GPURenderState* GpuContext::srgb_picture_state() {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (!hdr_output_ || !renderer_ || srgb_state_failed_) return nullptr;
    if (!srgb_state_) {
        if (!fs_srgb_picture_) fs_srgb_picture_ = create_shader(GT3R_SHADER_CODE(srgb_picture_frag), false, 1, 1);
        SDL_GPURenderStateCreateInfo si{};
        si.fragment_shader = fs_srgb_picture_;
        srgb_state_ = fs_srgb_picture_ ? SDL_CreateGPURenderState(renderer_, &si) : nullptr;
        if (!srgb_state_) {
            LOG_WARN("HDR output: no state for our pictures (%s): they are drawn as they are", SDL_GetError());
            srgb_state_failed_ = true;
            return nullptr;
        }
    }
    const float u[4] = {sdr_white(), 0, 0, 0};
    SDL_SetGPURenderStateFragmentUniforms(srgb_state_, 0, u, sizeof(u));
    return srgb_state_;
#else
    return nullptr;
#endif
}

bool render_picture(SDL_Renderer* r, SDL_Texture* texture, const SDL_FRect* src, const SDL_FRect* dst) {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    auto* ctx = static_cast<GpuContext*>(SDL_GetPointerProperty(SDL_GetRendererProperties(r), kGpuContextProperty, nullptr));
    SDL_GPURenderState* state = ctx ? ctx->srgb_picture_state() : nullptr;
    if (state) SDL_SetGPURenderState(r, state);
    const bool ok = SDL_RenderTexture(r, texture, src, dst);
    if (state) SDL_SetGPURenderState(r, nullptr);
    return ok;
#else
    return SDL_RenderTexture(r, texture, src, dst);
#endif
}

// The OpenGL ES device (gpu_gles.h): its renderer is SDL's GLES2 one, with the context.
bool GpuContext::open_gles(SDL_Window* window, const GpuOptions& options) {
#if GT3R_GLES
    device_ = gles::create_device(options.debug, options.angle);
    renderer_ = SDL_CreateGPURenderer(device_, window);
    if (!renderer_) {
        LOG_WARN("No OpenGL ES renderer: %s", SDL_GetError());
        SDL_DestroyGPUDevice(device_);
        device_ = nullptr;
        return false;
    }
    gles_ = true;
    // The samplers get anisotropy only with GL_EXT_texture_filter_anisotropic, at most its limit.
    aniso_max_ = int(gles::max_anisotropy());
    anisotropy_ = aniso_max_ > 1;
    if (!anisotropy_) LOG_INFO("3D renderer: anisotropic filtering unavailable on this GPU");
    return true;
#else
    (void)window;
    (void)options;
    return false;
#endif
}

namespace {

SDL_GPUTextureFormat sdl_block_format(BlockFormat fmt) {
    switch (fmt) {
    case BlockFormat::BC7: return SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM;
    case BlockFormat::ASTC_4x4: return SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM;
    case BlockFormat::ASTC_6x6: return SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM;
    case BlockFormat::BC3: return SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM;
    case BlockFormat::None: return GpuContext::kColorFormat;
    }
    return GpuContext::kColorFormat;
}

} // namespace

bool GpuContext::init(SDL_Window* window, const GpuOptions& options) {
#if GT3R_HAVE_GPU_RENDERER
    // SDL_GPU first, OpenGL ES when it has no backend for this GPU; [video] gpu = gles turns
    // the order round.
    bool open = false;
#if GT3R_GLES
    if (options.gles) open = open_gles(window, options);
#endif
    if (!open) open = open_sdl_gpu(window, options);
#if GT3R_GLES
    if (!open && !options.gles) open = open_gles(window, options);
#endif
    if (!open) return false;
    if (renderer_ && SDL_GetRenderWindow(renderer_)) SDL_SetRenderVSync(renderer_, options.vsync ? 1 : 0);
    if (renderer_) SDL_SetPointerProperty(SDL_GetRendererProperties(renderer_), kGpuContextProperty, this); // (render_picture)

    vs_ = make_shader(Stage::Vertex);
    vs_clipped_ = make_shader(Stage::ClippedVertex);
    vs_fast_ = make_shader(Stage::FastVertex);
    vs_depth_ = make_shader(Stage::DepthVertex);
    fs_ = make_shader(Stage::Fragment);
    fs_plain_ = make_shader(Stage::PlainFragment);
    fs_opaque_ = make_shader(Stage::OpaqueFragment);
    fs_fast_plain_ = make_shader(Stage::FastPlainFragment);
    fs_fast_opaque_ = make_shader(Stage::FastOpaqueFragment);
    fs_fast_uvr_ = make_shader(Stage::FastUvrFragment);
    fs_fast_uvr_opaque_ = make_shader(Stage::FastUvrOpaqueFragment);
    fs_post_ = make_shader(Stage::PostFragment);
    fs_env_ = make_shader(Stage::EnvReflFragment);
    fs_filter_ = make_shader(Stage::FilterFragment);
    fs_resample_ = make_shader(Stage::ResampleFragment);
    fs_fx_ = make_shader(Stage::FxFragment);
    fs_no_color_ = make_shader(Stage::NoColorFragment);
    fs_alpha_fill_ = make_shader(Stage::AlphaFillFragment);
    fs_alpha_zero_ = make_shader(Stage::AlphaZeroFragment);
    fs_present_grade_ = make_shader(Stage::PresentGradeFragment);
    if (!vs_ || !vs_clipped_ || !vs_fast_ || !vs_depth_ || !fs_ || !fs_plain_ || !fs_opaque_ || !fs_fast_plain_ ||
        !fs_fast_opaque_ || !fs_fast_uvr_ || !fs_fast_uvr_opaque_ || !fs_post_ || !fs_env_ || !fs_filter_ ||
        !fs_resample_ || !fs_fx_ || !fs_no_color_ || !fs_alpha_fill_ || !fs_alpha_zero_ || !fs_present_grade_)
        return false;
    vs_copy_ = make_shader(Stage::CopyVertex);
    fs_copy_ = make_shader(Stage::CopyFragment);
    if (!gles_) fs_half_ = make_shader(Stage::HalfFragment);
    if (!gles_) {
        // (vertex: VertexUniforms, VertexLighting, GbufVertexUniforms; fragment: their own and GbufFragUniforms)
        const ShaderCode vs[4] = {GT3R_SHADER_CODE(model_vert_gbuf), GT3R_SHADER_CODE(model_vert_fast_gbuf),
                                  GT3R_SHADER_CODE(model_clip_vert_gbuf), GT3R_SHADER_CODE(model_vert_copy_gbuf)};
        const ShaderCode fs[9] = {GT3R_SHADER_CODE(model_frag_gbuf), GT3R_SHADER_CODE(model_frag_plain_gbuf),
                                  GT3R_SHADER_CODE(model_frag_opaque_gbuf), GT3R_SHADER_CODE(model_frag_fast_gbuf),
                                  GT3R_SHADER_CODE(model_frag_fast_opaque_gbuf), GT3R_SHADER_CODE(model_frag_fast_uvr_gbuf),
                                  GT3R_SHADER_CODE(model_frag_fast_uvr_opaque_gbuf), GT3R_SHADER_CODE(model_frag_fx_gbuf),
                                  GT3R_SHADER_CODE(model_frag_copy_gbuf)};
        bool all = true;
        for (int i = 0; i < 4; ++i) all = (gbuf_vs_[i] = create_shader(vs[i], true, 0, 3)) && all;
        for (int i = 0; i < 9; ++i) all = (gbuf_fs_[i] = create_shader(fs[i], false, i >= 3 && i <= 6 ? 1 : 3, 2)) && all;
        if (!all) {
            LOG_WARN("3D renderer: no G-buffer shader variants; the lighting passes draw the scene again");
            for (SDL_GPUShader*& s : gbuf_vs_) s = s ? (SDL_ReleaseGPUShader(device_, s), nullptr) : nullptr;
            for (SDL_GPUShader*& s : gbuf_fs_) s = s ? (SDL_ReleaseGPUShader(device_, s), nullptr) : nullptr;
        }
    }

    stencil_ = stencil_supported_ = false;
    if (!gles_)
        for (SDL_GPUTextureFormat f : {SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT})
            if (SDL_GPUTextureSupportsFormat(device_, f, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
                stencil_supported_ = true;
                if (options.stencil) depth_format_ = f, stencil_ = true;
                break;
            }
    if (!stencil_)
        for (SDL_GPUTextureFormat f :
             {SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREFORMAT_D24_UNORM, SDL_GPU_TEXTUREFORMAT_D16_UNORM})
            if (SDL_GPUTextureSupportsFormat(device_, f, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
                depth_format_ = f;
                break;
            }
    gbuf_dn_format_ = SDL_GPUTextureSupportsFormat(device_, SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                                   SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)
                          ? SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM
                          : SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    depth_sampleable_ = !gles_ && SDL_GPUTextureSupportsFormat(device_, depth_format_, SDL_GPU_TEXTURETYPE_2D,
                                                               SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (SDL_GPUTextureSupportsFormat(device_, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                     SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER))
        accum_format_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    next_block_format();
    set_msaa(options.msaa);
    set_render_scale(options.render_scale);
    aniso_level_ = std::clamp(options.anisotropy, 1, 16);
    if (!create_samplers()) return false;

    Uploader up(device_);
    const u32 white = 0xFFFFFFFFu;
    white_ = up.texture_rgba(1, 1, &white, false);
    if (!white_ || !up.submit()) return false;

    set_block_cache_dir(options.texture_cache);
    set_texture_compression(options.texture_compression);
    LOG_INFO("3D renderer: %s%s, MSAA %dx, anisotropy %dx, depth format %d, render scale %.2f, block compression %s (%s)",
             gles_ ? "OpenGL ES" : "SDL_GPU ", gles_ ? "" : driver_name(), msaa(), anisotropy(), int(depth_format_),
             double(render_scale_), block_format_name(hw_compressed_format_), texture_compression() ? "on" : "off");
    return true;
#else
    (void)window;
    (void)options;
    return false;
#endif
}

// The textures block_levels encoded and read from the disk cache, and how long each took (the log at the end).
static std::atomic<u64> g_encoded{0}, g_encode_ns{0}, g_cached{0}, g_cache_ns{0};

GpuContext::~GpuContext() {
    if (g_encoded || g_cached)
        LOG_INFO("Texture compression: %llu textures encoded in %.0f ms (with their disk cache writes), %llu read from the cache in %.0f ms",
                 static_cast<unsigned long long>(g_encoded.load()), double(g_encode_ns.load()) / 1e6,
                 static_cast<unsigned long long>(g_cached.load()), double(g_cache_ns.load()) / 1e6);
    if (device_) {
        stop_cinema();
        SDL_WaitForGPUIdle(device_);
        dlss::shutdown(); // (Streamline's resources, before the device's)
        fsr::shutdown();  // (FSR's context, before the device)
        asr::shutdown();  // (ASR's context, before the device)
        gpu_timing::shutdown();
        release_pipelines();
        release_samplers();
        if (white_) SDL_ReleaseGPUTexture(device_, white_);
        if (kept_staging_.buffer) SDL_ReleaseGPUTransferBuffer(device_, kept_staging_.buffer);
        for (auto& [t, shared] : shared_textures_) SDL_ReleaseGPUTexture(device_, t);
        if (vs_) SDL_ReleaseGPUShader(device_, vs_);
        if (vs_clipped_) SDL_ReleaseGPUShader(device_, vs_clipped_);
        if (vs_fast_) SDL_ReleaseGPUShader(device_, vs_fast_);
        if (vs_depth_) SDL_ReleaseGPUShader(device_, vs_depth_);
        if (vs_copy_) SDL_ReleaseGPUShader(device_, vs_copy_);
        if (fs_copy_) SDL_ReleaseGPUShader(device_, fs_copy_);
        if (fs_half_) SDL_ReleaseGPUShader(device_, fs_half_);
        for (SDL_GPUShader* s : gbuf_vs_)
            if (s) SDL_ReleaseGPUShader(device_, s);
        for (SDL_GPUShader* s : gbuf_fs_)
            if (s) SDL_ReleaseGPUShader(device_, s);
        if (fs_) SDL_ReleaseGPUShader(device_, fs_);
        if (fs_plain_) SDL_ReleaseGPUShader(device_, fs_plain_);
        if (fs_opaque_) SDL_ReleaseGPUShader(device_, fs_opaque_);
        if (fs_fast_plain_) SDL_ReleaseGPUShader(device_, fs_fast_plain_);
        if (fs_fast_opaque_) SDL_ReleaseGPUShader(device_, fs_fast_opaque_);
        if (fs_fast_uvr_) SDL_ReleaseGPUShader(device_, fs_fast_uvr_);
        if (fs_fast_uvr_opaque_) SDL_ReleaseGPUShader(device_, fs_fast_uvr_opaque_);
        if (fs_post_) SDL_ReleaseGPUShader(device_, fs_post_);
        if (fs_env_) SDL_ReleaseGPUShader(device_, fs_env_);
        if (fs_filter_) SDL_ReleaseGPUShader(device_, fs_filter_);
        if (fs_resample_) SDL_ReleaseGPUShader(device_, fs_resample_);
        if (fs_fx_) SDL_ReleaseGPUShader(device_, fs_fx_);
        if (fs_no_color_) SDL_ReleaseGPUShader(device_, fs_no_color_);
        if (fs_alpha_fill_) SDL_ReleaseGPUShader(device_, fs_alpha_fill_);
        if (fs_alpha_zero_) SDL_ReleaseGPUShader(device_, fs_alpha_zero_);
        if (fs_present_grade_) SDL_ReleaseGPUShader(device_, fs_present_grade_);
    }
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (srgb_state_) SDL_DestroyGPURenderState(srgb_state_);
#endif
    if (fs_srgb_picture_) SDL_ReleaseGPUShader(device_, fs_srgb_picture_);
    if (renderer_) SDL_DestroyRenderer(renderer_); // releases the window claim
    if (device_) SDL_DestroyGPUDevice(device_);
}

SDL_GPUShader* GpuContext::make_shader(Stage stage) {
    // Each stage's generated shader (render/shaders/generated), in Stage order.
    static const ShaderCode kCode[] = {GT3R_SHADER_CODE(model_vert),
                                       GT3R_SHADER_CODE(model_clip_vert),
                                       GT3R_SHADER_CODE(model_vert_fast),
                                       GT3R_SHADER_CODE(model_vert_depth),
                                       GT3R_SHADER_CODE(model_frag),
                                       GT3R_SHADER_CODE(model_frag_plain),
                                       GT3R_SHADER_CODE(model_frag_opaque),
                                       GT3R_SHADER_CODE(model_frag_fast),
                                       GT3R_SHADER_CODE(model_frag_fast_opaque),
                                       GT3R_SHADER_CODE(model_frag_fast_uvr),
                                       GT3R_SHADER_CODE(model_frag_fast_uvr_opaque),
                                       GT3R_SHADER_CODE(model_frag_post),
                                       GT3R_SHADER_CODE(model_frag_env),
                                       GT3R_SHADER_CODE(model_frag_filter),
                                       GT3R_SHADER_CODE(model_frag_resample),
                                       GT3R_SHADER_CODE(model_frag_fx),
                                       GT3R_SHADER_CODE(model_vert_copy),
                                       GT3R_SHADER_CODE(model_frag_copy),
                                       GT3R_SHADER_CODE(no_color_frag),
                                       GT3R_SHADER_CODE(alpha_fill_frag),
                                       GT3R_SHADER_CODE(alpha_zero_frag),
                                       GT3R_SHADER_CODE(present_grade_frag),
                                       GT3R_SHADER_CODE(model_frag_half)};
    if (stage == Stage::NoColorFragment || stage == Stage::AlphaFillFragment || stage == Stage::AlphaZeroFragment)
        return create_shader(kCode[size_t(stage)], false, 0, 0);
    if (stage == Stage::DepthVertex)
        return create_shader(kCode[size_t(stage)], true, 0, 1);
    if (stage == Stage::FastPlainFragment || stage == Stage::FastOpaqueFragment || stage == Stage::FastUvrFragment ||
        stage == Stage::FastUvrOpaqueFragment)
        return create_shader(kCode[size_t(stage)], false, 1, 1);
    if (stage == Stage::PresentGradeFragment)
        return create_shader(kCode[size_t(stage)], false, 2, 1);
    const bool vertex = stage == Stage::Vertex || stage == Stage::ClippedVertex || stage == Stage::FastVertex ||
                        stage == Stage::CopyVertex;
    // Vertex: transforms, GT3 per-vertex lighting. Fragment: the texture, the environment cube,
    // the sphere map.
    return create_shader(kCode[size_t(stage)], vertex, vertex ? 0 : 3, vertex ? 2 : 1);
}

SDL_GPUShader* GpuContext::create_shader(const ShaderCode& code, bool vertex, Uint32 samplers,
                                         Uint32 uniform_buffers) {
    SDL_GPUShaderCreateInfo info{};
    SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device_);
    SDL_PropertiesID props = 0;
#if GT3R_GLES
    if (formats & SDL_GPU_SHADERFORMAT_PRIVATE) {
        // OpenGL ES (gpu_gles.h): GLSL ES source, with its block and sampler names.
        props = SDL_CreateProperties();
        SDL_SetStringProperty(props, GT3R_GL_PROP_SHADER_UNIFORM_BLOCKS, code.gles_blocks);
        SDL_SetStringProperty(props, GT3R_GL_PROP_SHADER_SAMPLERS, code.gles_samplers);
        info.props = props;
        info.format = SDL_GPU_SHADERFORMAT_PRIVATE;
        info.code = reinterpret_cast<const Uint8*>(code.gles);
        info.code_size = std::strlen(code.gles);
        info.entrypoint = "main";
    } else
#endif
    if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
        info.format = SDL_GPU_SHADERFORMAT_SPIRV;
        info.code = code.spv;
        info.code_size = code.spv_size;
        info.entrypoint = "main";
    } else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
        info.format = SDL_GPU_SHADERFORMAT_MSL;
        info.code = reinterpret_cast<const Uint8*>(code.msl);
        info.code_size = std::strlen(code.msl);
        info.entrypoint = "main0";
    } else {
        LOG_WARN("GPU driver %s accepts none of our shader formats", driver_name());
        return nullptr;
    }
    info.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
    info.num_samplers = samplers;
    info.num_uniform_buffers = uniform_buffers;
    SDL_GPUShader* s = SDL_CreateGPUShader(device_, &info);
    if (!s) LOG_WARN("Shader creation failed: %s", SDL_GetError());
    if (props) SDL_DestroyProperties(props);
    return s;
}

// Eight samplers: the clamp_u / clamp_v combinations, each with mipmaps (trilinear, anisotropic
// at aniso_level_) or without (the base level only, GS MXL 0).
bool GpuContext::create_samplers() {
    for (int i = 0; i < 8; ++i) {
        const bool no_mips = (i & 4) != 0;
        const bool aniso = anisotropy_ && !no_mips && aniso_level_ > 1;
        SDL_GPUSamplerCreateInfo si{};
        si.min_filter = SDL_GPU_FILTER_LINEAR;
        si.mag_filter = SDL_GPU_FILTER_LINEAR;
        si.mipmap_mode = no_mips ? SDL_GPU_SAMPLERMIPMAPMODE_NEAREST : SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        si.address_mode_u = (i & 1) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.address_mode_v = (i & 2) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.max_lod = no_mips ? 0.0f : 1000.0f;
        si.enable_anisotropy = aniso;
        si.max_anisotropy = aniso ? float(aniso_level_) : 1.0f;
        samplers_[i] = SDL_CreateGPUSampler(device_, &si);
        if (!samplers_[i]) {
            LOG_WARN("Sampler creation failed: %s", SDL_GetError());
            return false;
        }
    }
    return true;
}

void GpuContext::release_samplers() {
    for (SDL_GPUSampler*& s : samplers_) {
        if (s) SDL_ReleaseGPUSampler(device_, s);
        s = nullptr;
    }
    for (SDL_GPUSampler*& s : biased_) {
        if (s) SDL_ReleaseGPUSampler(device_, s);
        s = nullptr;
    }
    lod_bias_ = biased_lod_ = 0.0f;
}

void GpuContext::set_lod_bias(float bias) {
    bias = std::round(std::clamp(bias, -2.0f, 0.0f) * 4.0f) / 4.0f;
    lod_bias_ = bias;
    if (bias == 0.0f || (bias == biased_lod_ && biased_[0])) return;
    for (int i = 0; i < 4; ++i) {
        if (biased_[i]) SDL_ReleaseGPUSampler(device_, biased_[i]); // (the GPU's use of it is SDL's to wait for)
        const bool aniso = anisotropy_ && aniso_level_ > 1;
        SDL_GPUSamplerCreateInfo si{};
        si.min_filter = si.mag_filter = SDL_GPU_FILTER_LINEAR;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        si.address_mode_u = (i & 1) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.address_mode_v = (i & 2) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.max_lod = 1000.0f;
        si.mip_lod_bias = bias;
        si.enable_anisotropy = aniso;
        si.max_anisotropy = aniso ? float(aniso_level_) : 1.0f;
        biased_[i] = SDL_CreateGPUSampler(device_, &si);
    }
    biased_lod_ = bias;
    LOG_INFO("Upscaling: the models' textures sampled %.2f mip levels sharper", double(-bias));
}

bool GpuContext::offers_block_format(BlockFormat format) const {
    return format != BlockFormat::None &&
           SDL_GPUTextureSupportsFormat(device_, sdl_block_format(format), SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
}

void GpuContext::next_block_format() {
    // ASTC 4x4 first: a GPU that reads it reads its textures through a narrow memory bus (phones, tablets, Apple; Adreno
    // reads BC7 as well), and astcenc's blocks are closer to the picture than the BC7 encoder's (48.9 dB against 44.6 on Gran
    // Turismo 4's opaque textures). Desktop GPUs without ASTC take BC7. ASTC 6x6 last: for GT3R_TEXTURE_FORMAT.
    static constexpr BlockFormat kOrder[] = {BlockFormat::ASTC_4x4, BlockFormat::BC7, BlockFormat::BC3, BlockFormat::ASTC_6x6};
    const BlockFormat* at = std::find(std::begin(kOrder), std::end(kOrder), hw_compressed_format_);
    at = at == std::end(kOrder) ? std::begin(kOrder) : at + 1; // (None: from the first)
    const char* only = SDL_getenv("GT3R_TEXTURE_FORMAT"); // (testing: that format or none)
    at = std::find_if(at, std::end(kOrder), [&](BlockFormat f) {
        return offers_block_format(f) && (!only || !*only || SDL_strcasecmp(only, block_format_name(f)) == 0);
    });
    hw_compressed_format_ = at == std::end(kOrder) ? BlockFormat::None : *at;
}

void GpuContext::set_texture_compression(bool on) {
    if (on && !compression_checked_) {
        compression_checked_ = true;
        while (hw_compressed_format_ != BlockFormat::None && !check_block_format(hw_compressed_format_)) next_block_format();
        if (hw_compressed_format_ == BlockFormat::None) LOG_WARN("Texture compression: no format this GPU draws right; textures stay uncompressed");
        else if (is_astc(hw_compressed_format_)) {
            LOG_INFO("Texture compression: %s by astcenc, effort %.0f, from %u x %u up", block_format_name(hw_compressed_format_),
                     double(astc_quality()), Uploader::min_compress_side(hw_compressed_format_), Uploader::min_compress_side(hw_compressed_format_));
            trim_block_cache();
        }
    }
    texture_compression_ = on;
}

bool GpuContext::check_block_format(BlockFormat format) {
    const Uint64 start = SDL_GetTicksNS();
    const std::vector<u32> picture = check_picture();
    std::vector<std::vector<u32>> levels{picture};
    const u32 count = mip_levels(kCheckSide, kCheckSide);
    for (u32 i = 1; i < count; ++i) levels.push_back(half_size(levels.back().data(), kCheckSide >> (i - 1), kCheckSide >> (i - 1)));

    SDL_GPUTexture *texture = nullptr, *target = nullptr;
    SDL_GPUBuffer* indices = nullptr;
    SDL_GPUTransferBuffer* read = nullptr;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    SDL_GPUShader* vs = create_shader(GT3R_SHADER_CODE(gamma_vert), true, 0, 0);
    SDL_GPUShader* fs = create_shader(GT3R_SHADER_CODE(texture_check_frag), false, 1, 1);
    const u32 tw = kCheckTile, th = kCheckTile * count;
    if (vs && fs) {
        SDL_GPUColorTargetDescription color{};
        color.format = kColorFormat;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = vs;
        pi.fragment_shader = fs;
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.target_info.color_target_descriptions = &color;
        pi.target_info.num_color_targets = 1;
        pipeline = SDL_CreateGPUGraphicsPipeline(device_, &pi);
        SDL_GPUTextureCreateInfo ti{};
        ti.type = SDL_GPU_TEXTURETYPE_2D;
        ti.format = kColorFormat;
        ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ti.width = tw, ti.height = th;
        ti.layer_count_or_depth = 1;
        ti.num_levels = 1;
        target = SDL_CreateGPUTexture(device_, &ti);
        SDL_GPUTransferBufferCreateInfo bi{};
        bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        bi.size = tw * th * 4;
        read = SDL_CreateGPUTransferBuffer(device_, &bi);
    }
    std::vector<u32> drawn;
    if (pipeline && target && read) {
        Uploader up(device_, format);
        bool made = false;
        texture = up.texture_rgba(kCheckSide, kCheckSide, picture.data(), true, true, &made); // (as a model's)
        static const Uint16 kTriangle[4] = {0, 1, 2, 0};
        indices = up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, kTriangle, sizeof(kTriangle));
        SDL_GPUCommandBuffer* cmd = up.submit() && texture && made && indices ? SDL_AcquireGPUCommandBuffer(device_) : nullptr;
        if (cmd) {
            SDL_GPUColorTargetInfo ct{};
            ct.texture = target;
            ct.load_op = SDL_GPU_LOADOP_CLEAR;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            if (SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr)) {
                SDL_BindGPUGraphicsPipeline(pass, pipeline);
                const SDL_GPUBufferBinding ib{indices, 0};
                SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_16BIT);
                const SDL_GPUTextureSamplerBinding sb{texture, sampler(true, true)};
                SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
                const float uniforms[4] = {float(count), float(kCheckSide), 0, 0};
                SDL_PushGPUFragmentUniformData(cmd, 0, uniforms, sizeof(uniforms));
                SDL_DrawGPUIndexedPrimitives(pass, 3, 1, 0, 0, 0);
                SDL_EndGPURenderPass(pass);
            }
            SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureRegion src{};
            src.texture = target;
            src.w = tw, src.h = th, src.d = 1;
            SDL_GPUTextureTransferInfo dst{};
            dst.transfer_buffer = read;
            SDL_DownloadFromGPUTexture(cp, &src, &dst);
            SDL_EndGPUCopyPass(cp);
            if (SDL_GPUFence* f = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd)) {
                const bool done = SDL_WaitForGPUFences(device_, true, &f, 1);
                SDL_ReleaseGPUFence(device_, f);
                if (void* p = done ? SDL_MapGPUTransferBuffer(device_, read, false) : nullptr) {
                    drawn.resize(size_t(tw) * th);
                    std::memcpy(drawn.data(), p, drawn.size() * 4);
                    SDL_UnmapGPUTransferBuffer(device_, read);
                }
            }
        }
    }
    if (texture) SDL_ReleaseGPUTexture(device_, texture);
    if (target) SDL_ReleaseGPUTexture(device_, target);
    if (indices) SDL_ReleaseGPUBuffer(device_, indices);
    if (read) SDL_ReleaseGPUTransferBuffer(device_, read);
    if (pipeline) SDL_ReleaseGPUGraphicsPipeline(device_, pipeline);
    if (vs) SDL_ReleaseGPUShader(device_, vs);
    if (fs) SDL_ReleaseGPUShader(device_, fs);
    const double ms = double(SDL_GetTicksNS() - start) / 1e6;
    if (drawn.empty()) {
        LOG_WARN("Texture compression: no %s picture on this GPU", block_format_name(format));
        return false;
    }
    const CheckResult r = check_drawn(drawn, levels);
    if (r.ok) LOG_INFO("Texture compression: %s checked, off by %d at most, %.0f ms", block_format_name(format), r.worst, ms);
    else LOG_WARN("Texture compression: %s drawn wrong by this GPU (off by %d at level %d)", block_format_name(format), r.worst, r.worst_level);
    return r.ok;
}

void GpuContext::set_anisotropy(int level) {
    level = level >= 16 ? 16 : level >= 8 ? 8 : level >= 4 ? 4 : level >= 2 ? 2 : 1;
    if (level == aniso_level_) return;
    const int before = aniso_level_;
    aniso_level_ = level;
    if (!anisotropy_) return; // remembered; the samplers have none
    SDL_WaitForGPUIdle(device_);
    release_samplers();
    if (!create_samplers()) { // keep drawing with the previous level
        release_samplers();
        aniso_level_ = before;
        create_samplers();
    }
}

void GpuContext::set_render_scale(float s) {
    const float was = render_scale_;
    render_scale_ = std::isfinite(s) ? std::clamp(s, 0.5f, platform::kMaxRenderScale) : 1.0f;
    flight_recorder::set_render_scale(int(std::lround(render_scale_ * 100)));
    if (render_scale_ != was) flight_recorder::record("gpu", "scale %d%%", int(std::lround(render_scale_ * 100)));
}

void GpuContext::set_render_ceiling(float s) {
    render_ceiling_ = std::isfinite(s) ? std::clamp(s, 0.0f, platform::kMaxRenderScale) : 0.0f;
    flight_recorder::set_render_ceiling(int(std::lround(render_ceiling_ * 100)));
}

bool GpuContext::msaa_supported(SDL_GPUSampleCount c) const {
    return SDL_GPUTextureSupportsSampleCount(device_, kColorFormat, c) &&
           SDL_GPUTextureSupportsSampleCount(device_, depth_format_, c);
}

bool GpuContext::hdr_supported() const {
    if (gles_ || !device_) return false;
    const SDL_GPUTextureUsageFlags u = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (!SDL_GPUTextureSupportsFormat(device_, kHdrFormat, SDL_GPU_TEXTURETYPE_2D, u)) return false;
    if (samples_ != SDL_GPU_SAMPLECOUNT_1 && !SDL_GPUTextureSupportsSampleCount(device_, kHdrFormat, samples_))
        return false;
    return true;
}

bool GpuContext::cinema_supported() const {
    return !gles_ && device_ &&
           (SDL_GetGPUShaderFormats(device_) & (SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL)) != 0;
}

void GpuContext::prepare_cinema() {
    if (cinema_supported() && gbuffer_shaders() && gbuffer_merged() && !gbuf_warm_) {
        gbuf_warm_ = true; // (the G-buffer pass's pipelines: warm_pipelines builds them too from now on)
        if (warm_) warm_pipelines();
    }
    if (cinema_ || !cinema_supported()) return;
    cinema_ = std::make_unique<CinemaPipelines>();
    cinema_stop_ = false;
    cinema_thread_ = std::thread([this] {
        const u64 t0 = SDL_GetTicksNS();
        if (cinema_->build(*this, cinema_stop_)) {
            cinema_ready_.store(true, std::memory_order_release);
            LOG_INFO("Optional rendering passes' pipelines built in %.0f ms", double(SDL_GetTicksNS() - t0) / 1e6);
        }
    });
}

void GpuContext::stop_cinema() {
    cinema_stop_ = true;
    if (cinema_thread_.joinable()) cinema_thread_.join();
    cinema_ready_ = false;
    if (cinema_) cinema_->release(device_);
    cinema_.reset();
}

std::vector<int> GpuContext::msaa_levels() const {
    std::vector<int> levels{1};
    for (SDL_GPUSampleCount c : {SDL_GPU_SAMPLECOUNT_2, SDL_GPU_SAMPLECOUNT_4, SDL_GPU_SAMPLECOUNT_8})
        if (msaa_supported(c)) levels.push_back(1 << int(c));
    return levels;
}

void GpuContext::set_msaa(int samples) {
    SDL_GPUSampleCount want = samples >= 8   ? SDL_GPU_SAMPLECOUNT_8
                              : samples >= 4 ? SDL_GPU_SAMPLECOUNT_4
                              : samples >= 2 ? SDL_GPU_SAMPLECOUNT_2
                                             : SDL_GPU_SAMPLECOUNT_1;
    // The nearest count the GPU offers: a missing 2x becomes 4x (Mali GPUs offer 1x, 4x and 8x
    // only, and 4x cost a Galaxy A15 about 5 points of dynamic resolution), others the next lower.
    if (want == SDL_GPU_SAMPLECOUNT_2 && !msaa_supported(want) && msaa_supported(SDL_GPU_SAMPLECOUNT_4))
        want = SDL_GPU_SAMPLECOUNT_4;
    while (want != SDL_GPU_SAMPLECOUNT_1 && !msaa_supported(want)) want = SDL_GPUSampleCount(int(want) - 1);
    if (want != samples_) {
        SDL_WaitForGPUIdle(device_);
        release_pipelines();
        samples_ = want;
        flight_recorder::record("gpu", "msaa %dx", 1 << int(samples_));
        if (warm_) warm_pipelines(); // the sample count is part of every pipeline
    }
}

void GpuContext::stop_warming() {
    warm_stop_ = true;
    if (warm_thread_.joinable()) warm_thread_.join();
}

void GpuContext::release_pipelines() {
    stop_warming();
    std::lock_guard lock(pipelines_mutex_);
    for (auto& [key, p] : pipelines_) SDL_ReleaseGPUGraphicsPipeline(device_, p);
    pipelines_.clear();
    pipelines_gen_.fetch_add(1, std::memory_order_release);
}

namespace {

// The combinations five courses and the menus drew with: opaque and alpha blending with every
// cull, depth write and frame-alpha mode; the other blends without depth or alpha writes. Then
// the same for transparent pictures (coverage, no frame alpha): car models on the race's gap
// pop-ups and results bar, the online pickers' cars. A pop-up's first car built three of these
// mid-race, a 0.5 s stall on a Moto G Power 2024. Others are still created on first use.
std::vector<PipelineKey> warm_keys() {
    // The blends and frame-alpha modes first; then, of each, the variants that draw with it.
    std::vector<PipelineKey> grid;
    for (bool coverage : {false, true}) {
        const std::vector<AlphaWrite> alphas = coverage ? std::vector<AlphaWrite>{AlphaWrite::Keep}
                                                        : std::vector<AlphaWrite>{AlphaWrite::Keep, AlphaWrite::Write,
                                                                                  AlphaWrite::Only};
        for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha})
            for (bool depth_write : {true, false})
                for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front})
                    for (AlphaWrite a : alphas) {
                        PipelineKey k;
                        k.blend = b, k.depth_write = depth_write, k.cull = c, k.alpha = a, k.coverage = coverage;
                        grid.push_back(k);
                    }
        for (BlendMode b :
             {BlendMode::Additive, BlendMode::DestAlphaAdd, BlendMode::MultiplyDest, BlendMode::DestAlphaLerp})
            for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front}) {
                PipelineKey k;
                k.blend = b, k.depth_write = false, k.cull = c, k.coverage = coverage;
                grid.push_back(k);
            }
    }
    // The GT Mode screens' models (DrawOptions::transmission): the transparent pictures' blends.
    const size_t pictures = grid.size();
    for (size_t i = 0; i < pictures; ++i) {
        PipelineKey k = grid[i];
        if (!k.coverage || k.blend == BlendMode::DestAlphaAdd || k.blend == BlendMode::DestAlphaLerp) continue;
        k.transmission = true;
        grid.push_back(k);
    }
    // Most draws are model.frag's PLAIN variant (PipelineKey::plain). The general one draws the
    // cars' reflection and alpha-only passes, the post passes and the sphere-mapped prize scenes.
    std::vector<PipelineKey> keys;
    auto add = [&keys](PipelineKey k) {
        const bool blended = k.blend != BlendMode::Opaque && k.blend != BlendMode::Alpha;
        if (k.alpha == AlphaWrite::Only && k.blend != BlendMode::Opaque) return;
        if (k.alpha == AlphaWrite::Only ||
            blended || (!k.clipped && k.alpha == AlphaWrite::Keep && k.cull != CullMode::Front &&
                        (k.depth_write || k.cull == CullMode::None)))
            keys.push_back(k);
        if (k.blend != BlendMode::MultiplyDest && k.blend != BlendMode::DestAlphaLerp) {
            k.plain = true;
            keys.push_back(k);
        }
    };
    for (const PipelineKey& k : grid) add(k);
    // The course's triangles GT3 clips at the guard band (PipelineKey::clipped): the main views'
    // blends and frame-alpha modes, back faces culled or none.
    for (PipelineKey k : grid)
        if (!k.coverage && k.cull != CullMode::Front) {
            k.clipped = true;
            add(k);
        }
    // The coplanar overlays (PipelineKey::depth_bias), drawn plain: the main views' blends, culls
    // and depth and frame-alpha writes, as they are and clipped at the guard band; the frame-alpha
    // weighted ones also in the general variant. Courses drew 7-17 of these on first use in a
    // race's first seconds.
    for (PipelineKey k : grid) {
        if (k.coverage || k.blend == BlendMode::MultiplyDest || k.blend == BlendMode::DestAlphaLerp ||
            (k.alpha == AlphaWrite::Only && k.blend != BlendMode::Opaque))
            continue;
        k.depth_bias = k.plain = true;
        keys.push_back(k);
        if (k.blend == BlendMode::DestAlphaAdd) {
            PipelineKey general = k;
            general.plain = false;
            keys.push_back(general);
        }
        k.clipped = true;
        keys.push_back(k);
    }
    // The rare sampling (PipelineKey::fx): the wheels' spin blurs in the main views' blends and
    // frame-alpha modes.
    for (PipelineKey k : grid) {
        if (k.coverage || k.cull == CullMode::Front || k.alpha == AlphaWrite::Only || k.blend == BlendMode::MultiplyDest)
            continue;
        k.fx = true;
        keys.push_back(k);
    }
    // The wet road's blur into its own picture and its composite (PipelineKey::gs_filter).
    PipelineKey wet;
    wet.cull = CullMode::None, wet.depth_write = false, wet.plain = wet.gs_filter = true;
    wet.coverage = true;
    keys.push_back(wet);
    wet.coverage = false;
    for (BlendMode b : {BlendMode::DestAlphaLerp, BlendMode::DestAlphaAdd}) {
        wet.blend = b;
        wet.stencil = 0;
        keys.push_back(wet);
        wet.stencil = 6;
        keys.push_back(wet);
    }
    // Wet-road frame-alpha clear quad (alpha_zero_frag).
    for (u8 st : {u8(0), u8(1)}) {
        PipelineKey k;
        k.cull = CullMode::None, k.depth_write = false, k.alpha = AlphaWrite::Only, k.alpha_zero = true, k.stencil = st;
        keys.push_back(k);
    }
    // The showroom rims' turned copies (DrawItem::spin_turn): their opaque and blended passes.
    for (bool picture : {false, true})
        for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha, BlendMode::Additive})
            for (CullMode c : {CullMode::Back, CullMode::None}) {
                PipelineKey k;
                k.blend = b, k.depth_write = b != BlendMode::Additive, k.cull = c, k.spin_copy = true;
                k.coverage = k.transmission = picture;
                keys.push_back(k);
            }
    // Their mask (View3D::spin_resolve).
    for (CullMode c : {CullMode::Back, CullMode::None}) {
        PipelineKey k;
        k.depth_write = false, k.cull = c, k.spin_copy = k.spin_mask = true;
        keys.push_back(k);
    }
    // The cars' depth-only passes (scene::kDepthOnly), in the main views and the pictures.
    for (bool coverage : {false, true})
        for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front}) {
            PipelineKey k;
            k.cull = c, k.coverage = coverage, k.depth_only = true;
            keys.push_back(k);
            k.no_discard = true;
            keys.push_back(k);
        }
    // The cars' depth pre-pass (DrawItem::depth_prepass).
    for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front}) {
        PipelineKey k;
        k.cull = c, k.depth_write = true, k.depth_only = k.prepass = true;
        keys.push_back(k);
    }
    // The depth reset after the course backdrop (DrawItem::depth_reset).
    PipelineKey reset;
    reset.cull = CullMode::None, reset.depth_write = false, reset.depth_reset = true;
    keys.push_back(reset);
    // The post passes' full-screen quads (View3D::encode_post, PipelineKey::post).
    for (bool one_sample : {true, false})
        for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha}) {
            PipelineKey k;
            k.blend = b, k.cull = CullMode::None, k.depth_write = false, k.single = one_sample, k.post = true;
            keys.push_back(k);
        }
    // Frame-alpha fill quads (View3D::alpha_quad, PipelineKey::alpha_fill).
    for (u8 st : {u8(2), u8(4)}) {
        PipelineKey k;
        k.cull = CullMode::None, k.depth_write = false, k.alpha = AlphaWrite::Only, k.alpha_fill = true, k.stencil = st;
        keys.push_back(k);
    }
    // Car reflection passes (PipelineKey::env_refl).
    for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front}) {
        for (u8 st : {u8(0), u8(2), u8(3)}) {
            PipelineKey k;
            k.blend = BlendMode::DestAlphaAdd, k.cull = c, k.depth_write = false, k.env_refl = true, k.stencil = st;
            if (st) k.alpha = AlphaWrite::Write;
            keys.push_back(k);
            k.alpha = AlphaWrite::Keep;
            if (st) keys.push_back(k);
        }
        PipelineKey add;
        add.blend = BlendMode::Additive, add.cull = c, add.depth_write = false, add.env_refl = true;
        keys.push_back(add);
    }
    // The replay depth of field's downsampled pictures and layers (View3D::encode_dof), and the
    // spin copies' filter (View3D::spin_resolve).
    for (bool one_sample : {true, false})
        for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha}) {
            PipelineKey k;
            k.blend = b, k.cull = CullMode::None, k.depth_write = false;
            k.single = one_sample, k.resample = true;
            keys.push_back(k);
        }
    // Plain draws without discard (PipelineKey::no_discard) and hot-path fast_plain / fast_uvr draws.
    for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front}) {
        // Plain (non-fast_plain) no_discard variants (metallic sheen, tinted/fading, or HDR-excluded draws).
        for (AlphaWrite a : {AlphaWrite::Keep, AlphaWrite::Write}) {
            for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha, BlendMode::Additive, BlendMode::DestAlphaAdd}) {
                if (a == AlphaWrite::Write && (b == BlendMode::Additive || b == BlendMode::DestAlphaAdd)) continue;
                for (bool dw : {true, false}) {
                    if (dw && (b == BlendMode::Additive || b == BlendMode::DestAlphaAdd)) continue;
                    if (!dw && b == BlendMode::Opaque && a == AlphaWrite::Write) continue;
                    PipelineKey k;
                    k.blend = b, k.depth_write = dw, k.cull = c, k.alpha = a, k.plain = true, k.no_discard = true;
                    keys.push_back(k);
                    if (b == BlendMode::Opaque && dw) {
                        k.depth_bias = true;
                        keys.push_back(k);
                    } else if (b == BlendMode::Alpha && c != CullMode::Front) {
                        k.depth_bias = true;
                        keys.push_back(k);
                    }
                }
            }
        }
        // Hot-path fast_plain (mode 0) and fast_plain + fast_uvr (mode 1) draws.
        for (int mode = 0; mode < 2; ++mode) {
            const bool fu = mode == 1;
            for (AlphaWrite a : {AlphaWrite::Keep, AlphaWrite::Write}) {
                // Opaque (dw=true, plus dw=false Keep for sky/backdrop) and Alpha (dw=true/false).
                for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha}) {
                    for (bool dw : {true, false}) {
                        if (!dw && b == BlendMode::Opaque && a == AlphaWrite::Write) continue;
                        PipelineKey k;
                        k.blend = b, k.depth_write = dw, k.cull = c, k.alpha = a;
                        k.plain = true, k.fast_plain = true, k.fast_uvr = fu;
                        keys.push_back(k);
                        k.no_discard = true;
                        keys.push_back(k);
                        // Coplanar overlays (depth_bias): Opaque dw=true and Alpha; fast_uvr skips Front cull and Alpha+Write.
                        if ((b == BlendMode::Alpha || dw) && !(fu && (c == CullMode::Front || (b == BlendMode::Alpha && a == AlphaWrite::Write)))) {
                            PipelineKey db = k;
                            db.depth_bias = true;
                            keys.push_back(db);
                            db.no_discard = false;
                            keys.push_back(db);
                        }
                        // Guard-band clipped triangles (main views: Back / None cull; always discard-enabled).
                        if (c != CullMode::Front && (b == BlendMode::Alpha || dw) && !(fu && b == BlendMode::Alpha && a == AlphaWrite::Write)) {
                            PipelineKey cl = k;
                            cl.no_discard = false, cl.clipped = true;
                            keys.push_back(cl);
                            if (!fu || (b == BlendMode::Opaque && dw)) {
                                cl.depth_bias = true;
                                keys.push_back(cl);
                            }
                        }
                    }
                }
            }
            // Additive particles/glows (never write frame alpha, never depth_write).
            {
                PipelineKey add;
                add.blend = BlendMode::Additive, add.depth_write = false, add.cull = c;
                add.plain = true, add.fast_plain = true, add.fast_uvr = fu;
                keys.push_back(add);
                add.no_discard = true;
                keys.push_back(add);
                if (!fu && c != CullMode::Front) {
                    add.no_discard = false, add.clipped = true;
                    keys.push_back(add);
                }
            }
            // DestAlphaAdd plain glints (fast_plain only; env reflections use env_refl).
            if (!fu) {
                PipelineKey da;
                da.blend = BlendMode::DestAlphaAdd, da.depth_write = false, da.cull = c;
                da.plain = true, da.fast_plain = true;
                keys.push_back(da);
                da.no_discard = true;
                keys.push_back(da);
            }
            // AlphaWrite::Only passes (car/scenery frame-alpha masks; never no_discard).
            if (c != CullMode::Front) {
                PipelineKey ao;
                ao.blend = BlendMode::Opaque, ao.depth_write = false, ao.cull = c, ao.alpha = AlphaWrite::Only;
                ao.plain = true, ao.fast_plain = true, ao.fast_uvr = fu;
                keys.push_back(ao);
            }
        }
        // The cars' opaque passes writing the frame alpha set or clear its full bit in the stencil.
        for (u8 s : {u8(1), u8(2)}) {
            for (int mode = 0; mode < 3; ++mode) {
                const bool fp = mode >= 1, fu = mode == 2;
                if (fu && c == CullMode::Front) continue;
                PipelineKey k;
                k.blend = BlendMode::Opaque, k.depth_write = true, k.cull = c, k.alpha = AlphaWrite::Write, k.stencil = s;
                k.plain = true, k.fast_plain = fp, k.fast_uvr = fu, k.no_discard = true;
                keys.push_back(k);
                if (fp) {
                    k.no_discard = false;
                    keys.push_back(k);
                }
            }
        }
        // Coverage / menu car-icon passes (plain no_discard + fast_plain / fast_uvr).
        PipelineKey cov;
        cov.blend = BlendMode::Opaque, cov.depth_write = true, cov.cull = c, cov.coverage = true;
        cov.plain = cov.no_discard = true;
        keys.push_back(cov);
        cov.transmission = true;
        keys.push_back(cov);
        if (c != CullMode::Front) {
            for (bool dw : {true, false}) {
                PipelineKey ca;
                ca.blend = BlendMode::Alpha, ca.depth_write = dw, ca.cull = c, ca.coverage = true;
                ca.plain = ca.no_discard = true;
                keys.push_back(ca);
            }
            for (bool fu : {false, true}) {
                for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha}) {
                    for (bool dw : {true, false}) {
                        if (!dw && b == BlendMode::Opaque) continue;
                        PipelineKey mc;
                        mc.blend = b, mc.depth_write = dw, mc.cull = c, mc.coverage = true;
                        mc.plain = true, mc.fast_plain = true, mc.fast_uvr = fu, mc.no_discard = true;
                        keys.push_back(mc);
                        mc.no_discard = false;
                        keys.push_back(mc);
                        if (!fu && b == BlendMode::Alpha) {
                            mc.cover = true;
                            keys.push_back(mc);
                            mc.no_discard = true;
                            keys.push_back(mc);
                        }
                    }
                }
            }
        }
    }
    return keys;
}

} // namespace

void GpuContext::warm_pipelines() {
    if (gles_) return;
    stop_warming();
    warm_ = true;
    warm_stop_ = false;
    std::vector<PipelineKey> keys = warm_keys();
    // The ghost car's passes in half of each pixel's samples (DrawItem::half_samples; without MSAA it draws by the
    // dither, in the keys above): the opaque body, its blended passes with and without depth writes (glass, lamps,
    // reflections), the additive glows; culled, double-sided and mirrored (the rear-view mirror). Built on the
    // ghost's first frame otherwise (40-85 ms each on Metal).
    if (half_samples()) {
        struct Pass {
            BlendMode blend;
            bool depth_write;
        };
        for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front})
            for (Pass p : {Pass{BlendMode::Opaque, true}, Pass{BlendMode::Alpha, true}, Pass{BlendMode::Alpha, false},
                           Pass{BlendMode::Additive, false}}) {
                PipelineKey k;
                k.blend = p.blend, k.depth_write = p.depth_write, k.cull = c, k.half_samples = true;
                keys.push_back(k);
            }
    }
    // Off-screen particle depth-only no_discard pipelines (osp_pass_ == 1).
    for (CullMode c : {CullMode::Back, CullMode::None}) {
        PipelineKey k;
        k.blend = BlendMode::Opaque, k.cull = c, k.depth_write = true, k.depth_only = true, k.no_discard = true, k.offscreen = 1;
        keys.push_back(k);
        k.depth_bias = true;
        keys.push_back(k);
    }
    // Single-sample offscreen passes with depth (PipelineKey::offscreen == 5): the reflection cubemap faces and
    // half-resolution menu passes when MSAA is enabled.
    if (samples_ != SDL_GPU_SAMPLECOUNT_1) {
        for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front}) {
            for (int mode = 0; mode < 3; ++mode) {
                const bool fp = mode >= 1, fu = mode == 2;
                for (bool dw : {true, false}) {
                    if (!dw && fu) continue;
                    PipelineKey o;
                    o.blend = BlendMode::Opaque, o.cull = c, o.depth_write = dw, o.plain = true, o.fast_plain = fp, o.fast_uvr = fu, o.offscreen = 5;
                    if (dw || !fp) keys.push_back(o);
                    o.no_discard = true;
                    if (dw || !fu) keys.push_back(o);
                    if (dw) {
                        o.depth_bias = true;
                        if (!fu) keys.push_back(o);
                        if (!fp) {
                            o.depth_bias = false, o.alpha = AlphaWrite::Write;
                            for (u8 s : {u8(1), u8(2)}) {
                                o.stencil = s;
                                keys.push_back(o);
                            }
                        }
                    }
                    if (fu && c == CullMode::Front) continue;
                    PipelineKey a;
                    a.blend = BlendMode::Alpha, a.cull = c, a.depth_write = dw, a.plain = true, a.fast_plain = fp, a.fast_uvr = fu, a.offscreen = 5;
                    keys.push_back(a);
                    a.no_discard = true;
                    keys.push_back(a);
                    if (dw && !fu) {
                        a.depth_bias = true;
                        keys.push_back(a);
                        a.no_discard = false;
                        keys.push_back(a);
                    }
                }
            }
            PipelineKey add;
            add.blend = BlendMode::Additive, add.cull = c, add.depth_write = false, add.plain = true, add.offscreen = 5;
            keys.push_back(add);
            add.fast_plain = true;
            keys.push_back(add);
            add.no_discard = true;
            keys.push_back(add);
            add.plain = add.fast_plain = add.no_discard = false;
            keys.push_back(add);
            PipelineKey refl;
            refl.blend = BlendMode::DestAlphaAdd, refl.cull = c, refl.depth_write = false, refl.plain = false, refl.offscreen = 5;
            keys.push_back(refl);
            PipelineKey dep;
            dep.blend = BlendMode::Opaque, dep.cull = c, dep.depth_write = true, dep.depth_only = true, dep.offscreen = 5;
            keys.push_back(dep);
            dep.no_discard = true;
            keys.push_back(dep);
            PipelineKey cov_a;
            cov_a.blend = BlendMode::Alpha, cov_a.cull = c, cov_a.depth_write = false, cov_a.coverage = true, cov_a.plain = true, cov_a.offscreen = 5;
            keys.push_back(cov_a);
            PipelineKey cov_dep = dep;
            cov_dep.coverage = true, cov_dep.no_discard = false;
            keys.push_back(cov_dep);
        }
        PipelineKey dr;
        dr.cull = CullMode::None, dr.depth_write = false, dr.depth_reset = true, dr.offscreen = 5;
        keys.push_back(dr);
    }
    // The lighting passes were asked for (prepare_cinema) and the scene's pass has one sample: that pass draws with the
    // G-buffer's targets (PipelineKey::gbuf, View3D::draw), every one of its keys with them, the G-buffer's own draws
    // writing them. (Not the off-screen, the single-sample nor the depth of field's or post passes' keys: other passes.)
    if (gbuf_warm_ && gbuffer_shaders() && samples_ == SDL_GPU_SAMPLECOUNT_1) {
        const size_t n = keys.size();
        for (size_t i = 0; i < n; ++i) {
            PipelineKey k = keys[i];
            if (k.single || k.offscreen || k.resample || k.post || k.accum || k.half_samples) continue;
            k.gbuf = 1;
            keys.push_back(k);
            const bool writes = !k.depth_only && !k.depth_reset && !k.prepass && !k.alpha_fill && !k.alpha_zero && !k.env_refl &&
                                !k.gs_filter && !k.lines && k.alpha != AlphaWrite::Only && !k.cover_alpha &&
                                (k.blend == BlendMode::Opaque || k.blend == BlendMode::Alpha);
            if (writes) k.gbuf = 2, keys.push_back(k);
        }
    }
    // Filter keys skipped on this device (stencil/spin_copy) and deduplicate before logging and warming.
    {
        std::unordered_set<u64> seen;
        std::vector<PipelineKey> unique;
        unique.reserve(keys.size());
        for (const PipelineKey& k : keys) {
            if (k.spin_copy && !spin_copies()) continue;
            if (k.stencil && !stencil_) continue;
            if (seen.insert(k.pack()).second) unique.push_back(k);
        }
        keys = std::move(unique);
    }
    LOG_INFO("3D pipelines to warm: %zu", keys.size());
    warm_thread_ = std::thread([this, keys = std::move(keys)] {
        const u64 t0 = SDL_GetTicksNS();
        int made = 0;
        for (const PipelineKey& k : keys) {
            if (warm_stop_) return;
            made += build_pipeline(k);
        }
        LOG_INFO("3D pipelines warmed: %d in %.0f ms", made, double(SDL_GetTicksNS() - t0) / 1e6);
    });
}

bool GpuContext::build_pipeline(const PipelineKey& key) {
    const u64 packed = key.pack();
    {
        std::lock_guard lock(pipelines_mutex_);
        if (pipelines_.count(packed)) return false;
    }
    SDL_GPUGraphicsPipeline* p = create_pipeline(key);
    std::lock_guard lock(pipelines_mutex_);
    if (!pipelines_.emplace(packed, p).second && p) SDL_ReleaseGPUGraphicsPipeline(device_, p); // built meanwhile
    return true;
}

SDL_GPUGraphicsPipeline* GpuContext::pipeline(const PipelineKey& key) {
    const u64 packed = key.pack();
    {
        std::lock_guard lock(pipelines_mutex_);
        auto it = pipelines_.find(packed);
        if (it != pipelines_.end()) return it->second;
    }
    // Not warmed: built here, on the render thread, which stalls the frame (~200 ms per
    // pipeline on some phone GPUs).
    const u64 t0 = SDL_GetTicksNS();
    SDL_GPUGraphicsPipeline* p = create_pipeline(key);
    LOG_INFO("3D pipeline built on first use in %.0f ms: blend %d, cull %d, depth write %d, lines %d, coverage %d, "
             "alpha %d, spin copy %d, spin mask %d, depth only %d, depth reset %d, fx %d, plain %d, fast plain %d, fast uvr %d, "
             "no discard %d, post %d, env refl %d, gs filter %d, resample %d, single %d, clipped %d, depth bias %d, "
             "half samples %d, prepass %d, transmission %d, stencil %d, cover %d, cover alpha %d, alpha fill %d, offscreen %d, gbuf %d",
             double(SDL_GetTicksNS() - t0) / 1e6, int(key.blend), int(key.cull), int(key.depth_write), int(key.lines),
             int(key.coverage), int(key.alpha), int(key.spin_copy), int(key.spin_mask), int(key.depth_only), int(key.depth_reset),
             int(key.fx), int(key.plain), int(key.fast_plain), int(key.fast_uvr), int(key.no_discard), int(key.post), int(key.env_refl),
             int(key.gs_filter), int(key.resample), int(key.single),
             int(key.clipped), int(key.depth_bias), int(key.half_samples), int(key.prepass), int(key.transmission),
             int(key.stencil), int(key.cover), int(key.cover_alpha), int(key.alpha_fill), int(key.offscreen), int(key.gbuf));
    std::lock_guard lock(pipelines_mutex_);
    auto [it, added] = pipelines_.emplace(packed, p); // failures too, so we don't retry every frame
    if (!added && p) SDL_ReleaseGPUGraphicsPipeline(device_, p); // the warm-up made it meanwhile
    return it->second;
}

SDL_GPUGraphicsPipeline* GpuContext::create_pipeline(const PipelineKey& key) {
    SDL_GPUVertexBufferDescription vb{};
    vb.slot = 0;
    vb.pitch = key.clipped ? sizeof(ClipVertex) : sizeof(scene::Vertex);
    vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    // A scene::Vertex; clipped: ClipVertex's three of them, then the weights.
    SDL_GPUVertexAttribute attrs[13];
    const int vertices = key.clipped ? 3 : 1;
    for (int k = 0; k < vertices; ++k) {
        const u32 at = u32(k * sizeof(scene::Vertex)), loc = u32(4 * k);
        SDL_GPUVertexAttribute* a = attrs + 4 * k;
        a[0] = {loc + 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, at + u32(offsetof(scene::Vertex, pos))};
        a[1] = {loc + 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, at + u32(offsetof(scene::Vertex, normal))};
        a[2] = {loc + 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, at + u32(offsetof(scene::Vertex, uv))};
        a[3] = {loc + 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, at + u32(offsetof(scene::Vertex, color))};
    }
    if (key.clipped) attrs[12] = {12, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, u32(offsetof(ClipVertex, b))};

    SDL_GPUColorTargetDescription color{};
    color.format = key.hdr ? kHdrFormat : (key.accum ? accum_format_ : kColorFormat);
    SDL_GPUColorTargetBlendState& b = color.blend_state;
    // Never write alpha: the target is cleared to opaque and must stay opaque, otherwise
    // translucent texels (e.g. car paint layers, alpha-tested foliage) leak into the
    // composited view and into screenshots.
    b.enable_color_write_mask = true;
    b.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    if (key.coverage) b.color_write_mask |= SDL_GPU_COLORCOMPONENT_A;
    switch (key.blend) {
    case BlendMode::Opaque:
        break;
    case BlendMode::Alpha:
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        break;
    case BlendMode::Additive:
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        break;
    case BlendMode::MultiplyDest:
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        break;
    case BlendMode::DestAlphaAdd:
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        break;
    case BlendMode::DestAlphaLerp:
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
        b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        break;
    }
    // Transmission (DrawOptions::transmission): the alpha is multiplied by the blend's own factor
    // on the destination colour, so it ends as what the pixel lets through of what is behind.
    if (key.transmission) {
        if (!b.enable_blend) { // opaque: the colour as is, nothing let through
            b.enable_blend = true;
            b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        }
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        switch (key.blend) {
        case BlendMode::Opaque: b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO; break;
        case BlendMode::Alpha: b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA; break;
        case BlendMode::MultiplyDest: b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA; break;
        // The additive blends (frame alpha is off in these pictures, so the destination-alpha
        // blends never come here).
        default: b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE; break;
        }
        b.color_write_mask |= SDL_GPU_COLORCOMPONENT_A;
    }
    // GS-style frame alpha: the source alpha replaces the destination's (the GS never blends
    // the alpha channel), with the colour channels written or masked off.
    if (key.alpha != AlphaWrite::Keep) {
        if (!b.enable_blend) { // opaque: the colour as is
            b.enable_blend = true;
            b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            b.color_blend_op = SDL_GPU_BLENDOP_ADD;
        }
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        b.color_write_mask = key.alpha == AlphaWrite::Only
                                 ? SDL_GPU_COLORCOMPONENT_A
                                 : SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B |
                                       SDL_GPU_COLORCOMPONENT_A;
    }
    if (key.cover_alpha) {
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO, b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.src_alpha_blendfactor = key.cover_alpha == 1 ? SDL_GPU_BLENDFACTOR_ZERO : SDL_GPU_BLENDFACTOR_ONE;
        b.dst_alpha_blendfactor = key.cover_alpha == 1 ? SDL_GPU_BLENDFACTOR_ZERO : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        b.color_blend_op = b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        b.color_write_mask = SDL_GPU_COLORCOMPONENT_A;
    }
    if (key.offscreen == 3) { // the transmittance: the colour times 1 - the source alpha (from white)
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO, b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.color_blend_op = b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    } else if (key.offscreen == 4) { // the target times the quad's colour
        b.enable_blend = true;
        b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
        b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO, b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b.color_blend_op = b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    }
    if (key.depth_only || key.offscreen == 1) b.color_write_mask = 0; // (the off-screen particles' depth: no colour)
    if (key.spin_mask) { // black where the copies cover, whatever their colour
        b.enable_blend = true;
        b.src_color_blendfactor = b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.src_alpha_blendfactor = b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        b.color_blend_op = b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        b.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    }
    if (key.depth_reset) { // the depth alone, whatever is there (GT3's Z resets)
        b.enable_blend = false;
        b.enable_color_write_mask = true;
        b.color_write_mask = 0;
    }

    SDL_GPUGraphicsPipelineCreateInfo info{};
    const bool depth_vs = !key.clipped && !key.spin_copy &&
                          (key.depth_reset || key.prepass || key.alpha_fill || key.alpha_zero ||
                           (key.depth_only && key.no_discard));
    const bool fast_vs = !key.clipped && !key.spin_copy && !depth_vs && !key.post && !key.env_refl &&
                         !key.resample && !key.half_samples && !key.fx && !key.gs_filter &&
                         key.plain && key.fast_plain;
    info.vertex_shader = key.clipped     ? vs_clipped_
                         : key.spin_copy ? vs_copy_
                         : depth_vs      ? vs_depth_
                         : fast_vs       ? vs_fast_
                                         : vs_;
    info.fragment_shader = key.depth_reset || key.prepass || (key.depth_only && key.no_discard) ? fs_no_color_
                           : key.alpha_fill                                                     ? fs_alpha_fill_
                           : key.alpha_zero                                                     ? fs_alpha_zero_
                           : key.post                                                           ? fs_post_
                           : key.env_refl                                                       ? fs_env_
                           : key.spin_copy                                                      ? fs_copy_
                           : key.resample                                                       ? fs_resample_
                           : key.half_samples                                                   ? fs_half_
                           : key.fx                                                             ? fs_fx_
                           : key.gs_filter                                                      ? fs_filter_
                           : key.plain && key.fast_plain && key.fast_uvr && key.no_discard      ? fs_fast_uvr_opaque_
                           : key.plain && key.fast_plain && key.fast_uvr                        ? fs_fast_uvr_
                           : key.plain && key.fast_plain && key.no_discard                      ? fs_fast_opaque_
                           : key.plain && key.fast_plain                                        ? fs_fast_plain_
                           : key.plain && key.no_discard                                        ? fs_opaque_
                           : key.plain                                                          ? fs_plain_
                                                                                                : fs_;
    // The G-buffer's targets (PipelineKey::gbuf): written with the GBUF variants of the shaders chosen above, where they
    // have them; left as they are by every other draw of that pass.
    bool gbuf_write = false;
    if (key.gbuf == 2 && gbuffer_shaders()) {
        SDL_GPUShader* const v = info.vertex_shader;
        SDL_GPUShader* const f = info.fragment_shader;
        SDL_GPUShader* const gv = v == vs_ ? gbuf_vs_[0] : v == vs_fast_ ? gbuf_vs_[1] : v == vs_clipped_ ? gbuf_vs_[2]
                                  : v == vs_copy_ ? gbuf_vs_[3] : nullptr;
        SDL_GPUShader* const gf = f == fs_ ? gbuf_fs_[0] : f == fs_plain_ ? gbuf_fs_[1] : f == fs_opaque_ ? gbuf_fs_[2]
                                  : f == fs_fast_plain_ ? gbuf_fs_[3] : f == fs_fast_opaque_ ? gbuf_fs_[4]
                                  : f == fs_fast_uvr_ ? gbuf_fs_[5] : f == fs_fast_uvr_opaque_ ? gbuf_fs_[6]
                                  : f == fs_fx_ ? gbuf_fs_[7] : f == fs_copy_ ? gbuf_fs_[8] : nullptr;
        if (gv && gf) info.vertex_shader = gv, info.fragment_shader = gf, gbuf_write = true;
    }
    SDL_GPUColorTargetDescription targets[4] = {color};
    if (key.gbuf) {
        const SDL_GPUTextureFormat formats[3] = {gbuf_dn_format_, kGbufVmFormat, kGbufAlbFormat};
        for (int i = 1; i < 4; ++i) {
            targets[i].format = formats[i - 1];
            targets[i].blend_state.enable_color_write_mask = true;
            targets[i].blend_state.color_write_mask =
                gbuf_write ? SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A
                           : 0;
        }
    }
    info.vertex_input_state.vertex_buffer_descriptions = &vb;
    info.vertex_input_state.num_vertex_buffers = 1;
    info.vertex_input_state.vertex_attributes = attrs;
    info.vertex_input_state.num_vertex_attributes = key.clipped ? 13 : depth_vs ? 1 : 4;
    info.primitive_type = key.lines ? SDL_GPU_PRIMITIVETYPE_LINELIST : SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = key.lines || key.cull == CullMode::None ? SDL_GPU_CULLMODE_NONE
                                      : key.cull == CullMode::Back          ? SDL_GPU_CULLMODE_BACK
                                                                            : SDL_GPU_CULLMODE_FRONT;
    info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    info.rasterizer_state.enable_depth_clip = true;
    const bool float_depth =
        depth_format_ == SDL_GPU_TEXTUREFORMAT_D32_FLOAT || depth_format_ == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
    if (key.prepass) {
        // Away from the eye on the reversed depth: the item's own passes compute their depth in
        // other pipelines, which may round it differently.
        info.rasterizer_state.enable_depth_bias = true;
        info.rasterizer_state.depth_bias_constant_factor = float_depth ? -16.0f : -2.0f;
    } else if (key.depth_bias) {
        // Towards the eye on the reversed depth. A float buffer's unit is 2^-23 of the face's
        // depth: 64 of them are about 0.5 mm at 60 m, more than the faces' differences and well
        // under GT3's Z step there (~3 mm). The fixed-point fallbacks' unit is absolute and larger.
        info.rasterizer_state.enable_depth_bias = true;
        info.rasterizer_state.depth_bias_constant_factor =
            float_depth ? 64.0f
            : depth_format_ == SDL_GPU_TEXTUREFORMAT_D24_UNORM || depth_format_ == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT ? 2.0f
                                                                                                                  : 1.0f;
        // At a grazing angle, a sixteenth of a pixel's depth change: covers the rounding of two
        // triangulations of one plane. Not more: a whole pixel's worth in a small or low-resolution
        // view is centimetres of road, and the face lifted that far hid the start line painted
        // 1 cm above it (A-4's preview box, issue 429) and faces other models draw over it later.
        info.rasterizer_state.depth_bias_slope_factor = 1.0f / 16.0f;
    }
    const bool particles = key.offscreen >= 1 && key.offscreen <= 3; // (the off-screen particles' passes: no stencil)
    info.multisample_state.sample_count = key.single || particles || key.offscreen == 5 ? SDL_GPU_SAMPLECOUNT_1 : samples_;
    info.multisample_state.enable_alpha_to_coverage = key.alpha_coverage && info.multisample_state.sample_count != SDL_GPU_SAMPLECOUNT_1;
    info.depth_stencil_state.enable_depth_test = !key.single;
    info.depth_stencil_state.enable_depth_write = (key.depth_write || key.depth_reset) && !key.spin_mask;
    // GT3's depth test, for every pass with or without depth writes: GEQUAL on a reversed depth
    // (render::perspective: 1 near, 0 far), so second passes over the same vertices (decals,
    // reflections) pass on equal depth.
    info.depth_stencil_state.compare_op =
        key.depth_reset || key.alpha_fill ? SDL_GPU_COMPAREOP_ALWAYS : SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
    info.target_info.color_target_descriptions = targets;
    info.target_info.num_color_targets = key.gbuf ? 4 : 1;
    // (The reference: 1, or with cover 2 where the full bit is cleared or untouched and 3 where it is set; stencil 4's 2,
    // 5's 0.)
    if ((key.stencil || key.cover) && stencil_ && !key.single && !particles) {
        SDL_GPUStencilOpState& s = info.depth_stencil_state.front_stencil_state;
        s.fail_op = s.depth_fail_op = SDL_GPU_STENCILOP_KEEP;
        s.pass_op = key.stencil >= 4 ? SDL_GPU_STENCILOP_KEEP
                    : key.stencil == 1 && !key.cover ? SDL_GPU_STENCILOP_ZERO : SDL_GPU_STENCILOP_REPLACE;
        s.compare_op = key.stencil == 3 ? SDL_GPU_COMPAREOP_NOT_EQUAL
                       : key.stencil >= 4 ? SDL_GPU_COMPAREOP_EQUAL : SDL_GPU_COMPAREOP_ALWAYS;
        info.depth_stencil_state.back_stencil_state = s;
        info.depth_stencil_state.compare_mask = (key.stencil == 4 || key.stencil == 5) ? 2 : 1;
        info.depth_stencil_state.write_mask = key.stencil >= 4 ? 0 : key.cover ? (key.stencil ? 3 : 2) : 1;
        info.depth_stencil_state.enable_stencil_test = true;
    }
    info.target_info.depth_stencil_format = depth_format_;
    info.target_info.has_depth_stencil_target = !key.single;

#ifdef __ANDROID__
    // Android's crash reports name the crashing thread: while the driver compiles, the thread is
    // named after the key, in the order of the first-use log (blend, cull, depth write, lines,
    // coverage, alpha), then the MSAA level, e.g. "pipe100000x4".
    char thread_name[16] = {}, key_name[16];
    prctl(PR_GET_NAME, thread_name);
    std::snprintf(key_name, sizeof key_name, "pipe%d%d%d%d%d%dx%d", int(key.blend), int(key.cull),
                  int(key.depth_write), int(key.lines), int(key.coverage), int(key.alpha), key.single ? 1 : msaa());
    prctl(PR_SET_NAME, key_name);
#endif
    SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(device_, &info);
#ifdef __ANDROID__
    prctl(PR_SET_NAME, thread_name);
#endif
    if (!p) LOG_WARN("Pipeline creation failed: %s", SDL_GetError());
    return p;
}

SDL_GPUTexture* GpuContext::acquire_texture(Uploader& up, u32 w, u32 h, const u32* rgba, const std::array<u64, 2>* known,
                                            bool compress, bool* out_compressed, bool pack) {
    if (w == 0 || h == 0) return nullptr;
    const bool use_comp = up.will_compress(w, h, true, compress) && block_encodable(up.block_format(), rgba, size_t(w) * h, pack);
    if (out_compressed) *out_compressed = use_comp;
    // A 128-bit content key over the texels.
    const std::array<u64, 2> hash = known ? *known : texel_hash(rgba, size_t(w) * h);
    TextureKey key{w, h, {hash[0], hash[1]}, use_comp};
    if (auto it = textures_by_key_.find(key); it != textures_by_key_.end()) {
        ++shared_textures_[it->second].holders;
        return it->second;
    }
    SDL_GPUTexture* t = up.texture_rgba(w, h, rgba, true, use_comp, out_compressed, &hash);
    if (t) {
        textures_by_key_[key] = t;
        shared_textures_[t] = {key, 1};
    }
    return t;
}

SDL_GPUTexture* GpuContext::acquire_prepared(Uploader& up, const PreparedTexture& p, const u32* rgba, bool compress, bool* out_compressed,
                                             bool pack) {
    if (p.made_for != up.block_format()) return acquire_texture(up, p.width, p.height, rgba, &p.hash, compress, out_compressed, pack);
    if (p.width == 0 || p.height == 0) return nullptr;
    if (out_compressed) *out_compressed = p.compressed;
    TextureKey key{p.width, p.height, {p.hash[0], p.hash[1]}, p.compressed};
    if (auto it = textures_by_key_.find(key); it != textures_by_key_.end()) {
        ++shared_textures_[it->second].holders;
        return it->second;
    }
    SDL_GPUTexture* t = up.texture_prepared(p, rgba, out_compressed);
    if (t) {
        textures_by_key_[key] = t;
        shared_textures_[t] = {key, 1};
    }
    return t;
}

// Coverage-preserving mipmaps (I. Castano, "Computing alpha mipmaps"): a cut-out's texture, its alpha nothing but 0 and 255
// (the alpha test's own, scene::Texture "_cut"), keeps in every level the share of its texels that pass the test (alpha
// 128 and up: View3D's threshold of 0.5). The plain mean of a fence's wires and gaps falls under it a level or two down, and
// a distant fence went hollow. Other textures (a car's alpha its reflectivity, a blend's) are left as they are.
struct CutCoverage {
    bool on = false;
    size_t pass = 0, count = 0; // level 0's texels that pass, of all
};
static CutCoverage cut_coverage(const u32* rgba, size_t n) {
    CutCoverage c;
    for (size_t i = 0; i < n; ++i) {
        const u32 a = rgba[i] >> 24;
        if (a != 0 && a != 255) return {};
        c.pass += a == 255;
    }
    c.count = n, c.on = c.pass > 0 && c.pass < n;
    return c;
}
constexpr float kCoverageCap = 2.0f;
// `level` (n texels) scaled in alpha towards level 0's share of its texels reaching 128.
static void keep_coverage(std::vector<u32>& level, const CutCoverage& c) {
    if (!c.on || level.empty()) return;
    const size_t n = level.size(), want = std::max<size_t>(1, size_t(double(c.pass) * double(n) / double(c.count) + 0.5));
    std::array<size_t, 256> hist{};
    for (u32 t : level) ++hist[t >> 24];
    // The lowest alpha `low` with at least `want` texels at or above it (none: the lowest above 0).
    size_t above = 0;
    u32 low = 0;
    for (u32 a = 255; a >= 1; --a) {
        if (hist[a] == 0) continue;
        low = a, above += hist[a];
        if (above >= want) break;
    }
    if (low == 0 || low >= 128) return;
    // Half the way there (in scale, geometrically) and at most twice: at a glancing angle the filter's footprint spreads
    // across many texels of a level, and the full scale made a distant fence there denser than its wires (kCoverageCap).
    const float scale = std::min(std::sqrt(128.0f / float(low)), kCoverageCap);
    for (u32& t : level) {
        const u32 a = std::min(255u, u32(float(t >> 24) * scale + 0.5f));
        t = (t & 0x00FFFFFFu) | (a << 24);
    }
}

// Every mip level of a w x h picture in `format`'s blocks (level 0 first), each level the plain mean of the one above:
// the disk cache's when it has them (`hash`: the texels'; none, not kept), encoded and kept there otherwise.
static std::vector<std::vector<u8>> block_levels(BlockFormat format, u32 w, u32 h, const u32* rgba, const std::array<u64, 2>* hash) {
    std::vector<std::vector<u8>> levels;
    const Uint64 start = SDL_GetTicksNS();
    if (hash && load_cached_blocks(format, w, h, *hash, levels)) {
        ++g_cached, g_cache_ns += SDL_GetTicksNS() - start;
        return levels;
    }
    levels.resize(mip_levels(w, h));
    compress_rgba_blocks(format, rgba, w, h, levels[0]);
    std::vector<u32> level;
    const u32* above = rgba;
    u32 mw = w, mh = h;
    for (size_t i = 1; i < levels.size(); ++i) {
        level = half_size(above, mw, mh);
        mw = std::max(1u, mw / 2), mh = std::max(1u, mh / 2);
        compress_rgba_blocks(format, level.data(), mw, mh, levels[i]);
        above = level.data();
    }
    if (hash) store_cached_blocks(format, w, h, *hash, levels);
    ++g_encoded, g_encode_ns += SDL_GetTicksNS() - start;
    return levels;
}

PreparedTexture prepare_texture(BlockFormat compressed, u32 w, u32 h, const u32* rgba, const std::array<u64, 2>& hash, bool compress,
                                bool pack) {
    PreparedTexture p;
    p.width = w, p.height = h, p.hash = hash, p.made_for = compressed;
    if (w == 0 || h == 0) return p;
    p.compressed = Uploader::compresses(compressed, w, h, true, compress) && block_encodable(compressed, rgba, size_t(w) * h, pack);
    const u32 n = mip_levels(w, h);
    const u32* above = rgba;
    u32 mw = w, mh = h;
    if (p.compressed) {
        p.blocks = block_levels(compressed, w, h, rgba, &hash);
        return p;
    }
    p.texels.resize(n - 1);
    const CutCoverage cut = cut_coverage(rgba, size_t(w) * h);
    std::vector<u32> plain; // (the levels' plain means, each from the one above: the scaled ones are not averaged again)
    for (u32 i = 1; i < n; ++i) {
        std::vector<u32> level = half_size(above, mw, mh);
        mw = std::max(1u, mw / 2), mh = std::max(1u, mh / 2);
        if (cut.on) plain = level, keep_coverage(level, cut);
        p.texels[i - 1] = std::move(level);
        above = cut.on ? plain.data() : p.texels[i - 1].data();
    }
    return p;
}

void GpuContext::release_texture(SDL_GPUTexture* t) {
    if (!t) return;
    auto it = shared_textures_.find(t);
    if (it != shared_textures_.end()) {
        if (--it->second.holders > 0) return;
        textures_by_key_.erase(it->second.key);
        shared_textures_.erase(it);
    }
    SDL_ReleaseGPUTexture(device_, t);
}

bool GpuContext::take_texture(SDL_GPUTexture* t) {
    auto it = shared_textures_.find(t);
    if (it == shared_textures_.end()) return true;
    if (it->second.holders > 1) return false;
    textures_by_key_.erase(it->second.key);
    shared_textures_.erase(it);
    return true;
}

// ---------------------------------------------------------------------------

bool PendingGpuWork::add(u32 submits, u64 bytes) {
    submits_ += submits;
    bytes_ += bytes;
    if (submits_ < kMaxSubmits && bytes_ < kMaxBytes) return false;
    frame_presented();
    return true;
}

namespace {
PendingGpuWork& pending_gpu_work() {
    static PendingGpuWork work;
    return work;
}
} // namespace

void note_gpu_submits(SDL_GPUDevice* device, u32 submits, u64 bytes) {
    if (pending_gpu_work().add(submits, bytes)) SDL_WaitForGPUIdle(device);
}

bool GpuContext::gbuffer_merged() {
    static const bool merged = SDL_getenv("GT3R_GBUF_MERGED") ? true : SDL_getenv("GT3R_GBUF_SEPARATE") ? false : platform::is_mobile();
    return merged;
}

void GpuContext::gather_uploads(bool on) {
    if (!on) flush_uploads();
    gather_ = on && !gles_;
}

SDL_GPUCopyPass* GpuContext::upload_pass() {
    if (!gather_) return nullptr;
    if (!gather_cmd_) {
        gather_cmd_ = SDL_AcquireGPUCommandBuffer(device_);
        if (!gather_cmd_) return nullptr;
        gather_pass_ = SDL_BeginGPUCopyPass(gather_cmd_);
    }
    return gather_pass_;
}

void GpuContext::flush_uploads() {
    if (!gather_cmd_) return;
    SDL_EndGPUCopyPass(gather_pass_);
    if (SDL_SubmitGPUCommandBuffer(gather_cmd_)) note_gpu_submits(device_, 1);
    gather_cmd_ = nullptr, gather_pass_ = nullptr;
}

void GpuContext::frame_presented() {
    pending_gpu_work().frame_presented();
    vulkan_driver::frame_presented(); // (a custom driver that got this far: render/vulkan_driver.h)
}

Uploader::Uploader(SDL_GPUDevice* device, BlockFormat compressed) : device_(device), compressed_(compressed) {}

u32 Uploader::min_compress_side(BlockFormat format) {
    static const u32 forced = [] {
        const char* e = SDL_getenv("GT3R_TEXTURE_MIN_SIDE");
        return e && *e ? u32(SDL_atoi(e)) : 0u;
    }();
    return forced ? forced : is_astc(format) ? kMinAstcDim : kMinCompressDim;
}

void Uploader::flush_if_full(size_t incoming) {
    if (!pending_.empty() && staging_.size() + incoming > kFlushBytes && !submit()) flush_failed_ = true;
}

u32 Uploader::stage(const void* data, u32 size) {
    // Each upload at a 512-byte boundary: D3D12 places texture data that way (SDL copies
    // anything else through a temporary buffer).
    size_t at = (staging_.size() + 511) & ~size_t(511);
    staging_.resize(at + size);
    std::memcpy(staging_.data() + at, data, size);
    return u32(at);
}

SDL_GPUBuffer* Uploader::buffer(SDL_GPUBufferUsageFlags usage, const void* data, u32 size) {
    if (size == 0) return nullptr;
    flush_if_full(size);
    SDL_GPUBufferCreateInfo bi{};
    bi.usage = usage;
    bi.size = size;
    SDL_GPUBuffer* b = SDL_CreateGPUBuffer(device_, &bi);
    if (!b) return nullptr;
    pending_.push_back({b, nullptr, stage(data, size), size, 0, 0, 0, false, false});
    return b;
}

SDL_Texture* wrap_texture(SDL_Renderer* renderer, SDL_GPUTexture* texture, int w, int h, SDL_TextureAccess access) {
    SDL_Texture* t = nullptr;
#if GT3R_HAVE_GPU_RENDERER
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, access);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
#if GT3R_GLES
    if (gles::active()) // SDL's GLES2 renderer takes the GL texture
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_OPENGLES2_TEXTURE_NUMBER, gt3r_gl_texture_name(texture));
    else
#endif
        SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, texture);
    t = SDL_CreateTextureWithProperties(renderer, props);
    SDL_DestroyProperties(props);
#else
    (void)renderer, (void)texture, (void)w, (void)h, (void)access;
#endif
    if (!t) {
        LOG_WARN("Could not wrap a %dx%d GPU texture for the 2D renderer: %s", w, h, SDL_GetError());
        return nullptr;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    return t;
}

u32 mip_levels(u32 w, u32 h) {
    u32 levels = 1;
    while ((std::max(w, h) >> levels) > 0) ++levels;
    return levels;
}

void half_size_into(const u32* rgba, u32 w, u32 h, std::vector<u32>& out) {
    const u32 hw = std::max(1u, w / 2), hh = std::max(1u, h / 2);
    out.resize(size_t(hw) * hh);
    // Bit-exact SWAR 2x2 average: (a + b + c + d + 2) >> 2 for all four RGBA8 lanes in parallel.
    auto avg4 = [](u32 p0, u32 p1, u32 p2, u32 p3) -> u32 {
        const u32 rb = (((p0 & 0x00FF00FFu) + (p1 & 0x00FF00FFu) + (p2 & 0x00FF00FFu) + (p3 & 0x00FF00FFu) + 0x00020002u) >> 2) &
                       0x00FF00FFu;
        const u32 ga = ((((p0 >> 8) & 0x00FF00FFu) + ((p1 >> 8) & 0x00FF00FFu) + ((p2 >> 8) & 0x00FF00FFu) +
                         ((p3 >> 8) & 0x00FF00FFu) + 0x00020002u) >>
                        2) &
                       0x00FF00FFu;
        return rb | (ga << 8);
    };
    if (w >= 2 && h >= 2 && (w & 1u) == 0 && (h & 1u) == 0) {
        for (u32 y = 0; y < hh; ++y) {
            const u32* r0 = rgba + size_t(2 * y) * w;
            const u32* r1 = r0 + w;
            u32* dst = out.data() + size_t(y) * hw;
            for (u32 x = 0; x < hw; ++x) dst[x] = avg4(r0[2 * x], r0[2 * x + 1], r1[2 * x], r1[2 * x + 1]);
        }
        return;
    }
    for (u32 y = 0; y < hh; ++y) {
        const u32 y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
        const u32* r0 = rgba + size_t(y0) * w;
        const u32* r1 = rgba + size_t(y1) * w;
        u32* dst = out.data() + size_t(y) * hw;
        for (u32 x = 0; x < hw; ++x) {
            const u32 x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
            dst[x] = avg4(r0[x0], r0[x1], r1[x0], r1[x1]);
        }
    }
}

std::vector<u32> half_size(const u32* rgba, u32 w, u32 h) {
    std::vector<u32> out;
    half_size_into(rgba, w, h, out);
    return out;
}

SDL_GPUTexture* Uploader::texture_rgba(u32 w, u32 h, const u32* rgba, bool mipmaps, bool compress, bool* compressed,
                                       const std::array<u64, 2>* hash) {
    if (compressed) *compressed = false;
    if (w == 0 || h == 0) return nullptr;
    const bool use_comp = will_compress(w, h, mipmaps, compress);
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.format = use_comp ? sdl_block_format(compressed_) : GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = w;
    ti.height = h;
    ti.layer_count_or_depth = 1;
    ti.num_levels = mipmaps ? mip_levels(w, h) : 1;
    SDL_GPUTexture* tex = SDL_CreateGPUTexture(device_, &ti);
    if (!tex && use_comp) {
        LOG_WARN("%ux%u %s texture: %s; uncompressed", w, h, block_format_name(compressed_), SDL_GetError());
        return texture_rgba(w, h, rgba, mipmaps, false);
    }
    if (!tex) return nullptr;
    note_gpu_submits(device_, 1); // Vulkan: a submit that sets the texture's layout
    if (use_comp) {
        if (compressed) *compressed = true;
        const std::vector<std::vector<u8>> levels = block_levels(compressed_, w, h, rgba, hash);
        u32 mw = w, mh = h;
        for (u32 i = 0; i < u32(levels.size()); ++i) {
            flush_if_full(levels[i].size());
            pending_.push_back({nullptr, tex, stage(levels[i].data(), u32(levels[i].size())), u32(levels[i].size()), mw, mh, i, false, true});
            mw = std::max(1u, mw / 2), mh = std::max(1u, mh / 2);
        }
        return tex;
    }
    update_rgba(tex, w, h, rgba, mipmaps, false);
    return tex;
}

SDL_GPUTexture* Uploader::texture_prepared(const PreparedTexture& p, const u32* rgba, bool* compressed) {
    if (compressed) *compressed = false;
    const u32 w = p.width, h = p.height;
    if (w == 0 || h == 0) return nullptr;
    const u32 n = mip_levels(w, h);
    if (p.made_for != compressed_ || (p.compressed ? p.blocks.size() != n : p.texels.size() + 1 != n))
        return texture_rgba(w, h, rgba, true, p.compressed, compressed, &p.hash); // (not made for this one)
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.format = p.compressed ? sdl_block_format(compressed_) : GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = w;
    ti.height = h;
    ti.layer_count_or_depth = 1;
    ti.num_levels = n;
    SDL_GPUTexture* tex = SDL_CreateGPUTexture(device_, &ti);
    if (!tex && p.compressed) {
        LOG_WARN("%ux%u %s texture: %s; uncompressed", w, h, block_format_name(compressed_), SDL_GetError());
        return texture_rgba(w, h, rgba, true, false);
    }
    if (!tex) return nullptr;
    note_gpu_submits(device_, 1); // Vulkan: a submit that sets the texture's layout
    if (compressed) *compressed = p.compressed;
    u32 mw = w, mh = h;
    for (u32 i = 0; i < n; ++i) {
        const void* data = p.compressed ? static_cast<const void*>(p.blocks[i].data()) : i == 0 ? static_cast<const void*>(rgba) : p.texels[i - 1].data();
        const u32 bytes = p.compressed ? u32(p.blocks[i].size()) : u32(size_t(mw) * mh * 4);
        flush_if_full(bytes);
        pending_.push_back({nullptr, tex, stage(data, bytes), bytes, mw, mh, i, false, p.compressed});
        mw = std::max(1u, mw / 2), mh = std::max(1u, mh / 2);
    }
    return tex;
}

void Uploader::update_rgba(SDL_GPUTexture* tex, u32 w, u32 h, const u32* rgba, bool mipmaps, bool cycle) {
    const size_t base_bytes = size_t(w) * h * 4;
    flush_if_full(mipmaps ? base_bytes + base_bytes / 3 : base_bytes);
    pending_.push_back({nullptr, tex, stage(rgba, u32(base_bytes)), u32(base_bytes), w, h, 0, cycle, false});
    if (!mipmaps) return;
    std::vector<u32> level_a, level_b, scaled;
    const CutCoverage cut = cut_coverage(rgba, size_t(w) * h); // (coverage-preserving: prepare_texture's)
    const u32* above = rgba;
    for (u32 i = 1, n = mip_levels(w, h); i < n; ++i) {
        std::vector<u32>& cur = (i & 1u) ? level_a : level_b;
        half_size_into(above, w, h, cur);
        w = std::max(1u, w / 2), h = std::max(1u, h / 2);
        const u32 bytes = u32(size_t(w) * h * 4);
        flush_if_full(bytes);
        if (cut.on) scaled = cur, keep_coverage(scaled, cut);
        pending_.push_back({nullptr, tex, stage(cut.on ? scaled.data() : cur.data(), bytes), bytes, w, h, i, false, false});
        above = cur.data();
    }
}

bool Uploader::submit() {
    if (pending_.empty()) {
        const bool ok = !flush_failed_;
        flush_failed_ = false;
        return ok;
    }
    SDL_GPUTransferBufferCreateInfo ti{};
    ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    ti.size = u32(staging_.size());
    const bool keep = kept_ && ti.size <= KeptStaging::kMost;
    bool in_batch = false;
    if (keep && kept_->capacity < ti.size) {
        if (kept_->buffer) SDL_ReleaseGPUTransferBuffer(device_, kept_->buffer);
        ti.size = std::max(ti.size, 64u << 10);
        kept_->buffer = SDL_CreateGPUTransferBuffer(device_, &ti);
        kept_->capacity = kept_->buffer ? ti.size : 0;
    }
    SDL_GPUTransferBuffer* t = keep ? kept_->buffer : SDL_CreateGPUTransferBuffer(device_, &ti);
    void* mapped = t ? SDL_MapGPUTransferBuffer(device_, t, keep) : nullptr;
    bool ok = false;
    if (mapped) {
        std::memcpy(mapped, staging_.data(), staging_.size());
        SDL_UnmapGPUTransferBuffer(device_, t);
        SDL_GPUCopyPass* const gathered = keep && ctx_ ? ctx_->upload_pass() : nullptr;
        SDL_GPUCommandBuffer* const cmd = gathered ? nullptr : SDL_AcquireGPUCommandBuffer(device_);
        if (gathered || cmd) {
            SDL_GPUCopyPass* copy = gathered ? gathered : SDL_BeginGPUCopyPass(cmd);
            for (const Pending& p : pending_) {
                if (p.buffer) {
                    SDL_GPUTransferBufferLocation src{t, p.offset};
                    SDL_GPUBufferRegion dst{p.buffer, 0, p.size};
                    SDL_UploadToGPUBuffer(copy, &src, &dst, false);
                } else {
                    SDL_GPUTextureTransferInfo src{};
                    src.transfer_buffer = t;
                    src.offset = p.offset;
                    src.pixels_per_row = p.compressed ? 0u : p.width;
                    src.rows_per_layer = p.compressed ? 0u : p.height;
                    SDL_GPUTextureRegion dst{};
                    dst.texture = p.texture;
                    dst.mip_level = p.level;
                    dst.w = p.width;
                    dst.h = p.height;
                    dst.d = 1;
                    SDL_UploadToGPUTexture(copy, &src, &dst, p.cycle);
                }
            }
            if (!gathered) SDL_EndGPUCopyPass(copy);
            ok = gathered || SDL_SubmitGPUCommandBuffer(cmd);
            in_batch = gathered != nullptr;
        }
    }
    if (t && !keep) SDL_ReleaseGPUTransferBuffer(device_, t); // deferred until the GPU is done
    if (ok && !in_batch) note_gpu_submits(device_, 1, keep ? 0 : staging_.size());
    pending_.clear();
    if (keep) staging_.clear();
    else staging_ = {};
    // An earlier flush of this batch that failed fails the whole batch.
    ok = ok && !flush_failed_;
    flush_failed_ = false;
    return ok;
}

} // namespace gt3r::render
