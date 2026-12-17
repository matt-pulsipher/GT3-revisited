#include "render/fsr.h"

#include "base/log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#if GT3R_FSR
#include <windows.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <ffx_api/ffx_api.h>
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>

#include <cfloat>
#include <cstring>
#include <string>

// The Vulkan interop SDL is built with in these builds (cmake/patches/sdl-gt3r-vulkan-interop.patch).
extern "C" {
typedef struct SDL_GT3R_GPUVulkanImage {
    Uint64 image, view, memory;
    Uint32 format, layout, usage, flags;
    Uint32 width, height, levels, layers;
} SDL_GT3R_GPUVulkanImage;
bool SDL_GT3R_GetGPUVulkanDevice(SDL_GPUDevice* device, void** instance, void** physical_device, void** logical_device,
                                 Uint32* queue_family_index, void** queue);
void* SDL_GT3R_GetGPUVulkanCommandBuffer(SDL_GPUCommandBuffer* command_buffer);
bool SDL_GT3R_BeginGPUVulkanTextureAccess(SDL_GPUCommandBuffer* command_buffer, SDL_GPUTexture* texture, bool write,
                                          SDL_GT3R_GPUVulkanImage* image);
void SDL_GT3R_EndGPUVulkanTextureAccess(SDL_GPUCommandBuffer* command_buffer, SDL_GPUTexture* texture, bool write);
}
#endif

namespace gt3r::render::fsr {

namespace {

bool same_word(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const char c = a[i] >= 'A' && a[i] <= 'Z' ? char(a[i] - 'A' + 'a') : a[i];
        if (c != b[i]) return false;
    }
    return true;
}

constexpr const char* kModeWords[] = {"off", "quality", "balanced", "performance", "ultra_performance"};

} // namespace

const char* mode_word(Mode mode) { return kModeWords[int(mode)]; }

Setting setting_from_words(std::string_view upscaler, std::string_view upscaling) {
    Setting s;
    s.on = same_word(upscaler, "fsr");
    for (int i = 0; i < 5; ++i)
        if (same_word(upscaling, kModeWords[i])) s.mode = Mode(i);
    return s;
}

float render_share(Mode mode) {
    // AMD's ratios for its quality modes (FfxApiUpscaleQualityMode), each way.
    switch (mode) {
    case Mode::NativeAa: return 1.0f;
    case Mode::Quality: return 1.0f / 1.5f;
    case Mode::Balanced: return 1.0f / 1.7f;
    case Mode::Performance: return 0.5f;
    case Mode::UltraPerformance: return 1.0f / 3.0f;
    }
    return 1.0f;
}

#if !GT3R_FSR

bool built() { return false; }
void device_created(SDL_GPUDevice*) {}
void shutdown() {}
bool available() { return false; }
const char* unavailable_reason() { return "This build of the game has no AMD FSR."; }
const char* version() { return ""; }
bool evaluate(SDL_GPUCommandBuffer*, const Input&, SDL_GPUTexture*) { return false; }

#else

namespace {

struct Api {
    HMODULE lib = nullptr;
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure configure = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
};

struct State {
    Api api;
    bool ready = false;  // the DLL and the Vulkan device are there
    bool warned = false; // a dispatch failed (logged once)
    std::string reason = "AMD FSR has not started.";
    std::string version;
    SDL_GPUDevice* device = nullptr;
    VkDevice vk_device = VK_NULL_HANDLE;
    VkPhysicalDevice vk_physical = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    // FSR's context, made for these largest sizes (made again when the picture's size changes or the scene grows).
    ffxContext context = nullptr;
    int max_in_w = 0, max_in_h = 0, out_w = 0, out_h = 0;
    bool failed = false; // the context could not be made for these sizes (not tried again until they change)
};

State& state() {
    static State s;
    return s;
}

void ffx_message(uint32_t type, const wchar_t* message) {
    std::string text;
    for (const wchar_t* p = message; p && *p; ++p) text += *p < 128 ? char(*p) : '?';
    if (type == FFX_API_MESSAGE_TYPE_ERROR) LOG_WARN("FSR: %s", text.c_str());
    else LOG_INFO("FSR: %s", text.c_str());
}

// The device's functions as FSR asks for them. FSR's Vulkan backend takes the extensions the GPU offers for the ones the
// device was made with, and asks for some functions by their extension's name (vkGetBufferMemoryRequirements2KHR, when
// the GPU offers VK_KHR_dedicated_allocation): SDL's device has them in core Vulkan 1.1 under the plain name.
PFN_vkVoidFunction VKAPI_PTR device_proc(VkDevice device, const char* name) {
    State& s = state();
    if (PFN_vkVoidFunction f = s.gdpa(device, name)) return f;
    const size_t n = std::strlen(name);
    if (n > 3 && std::strcmp(name + n - 3, "KHR") == 0) return s.gdpa(device, std::string(name, n - 3).c_str());
    return nullptr;
}

void destroy_context() {
    State& s = state();
    if (!s.context) return;
    // (Its resources may still be read by the frames in flight.)
    if (s.device) SDL_WaitForGPUIdle(s.device);
    s.api.destroy(&s.context, nullptr);
    s.context = nullptr;
}

bool make_context(int in_w, int in_h, int out_w, int out_h) {
    State& s = state();
    if (s.context && out_w == s.out_w && out_h == s.out_h && in_w <= s.max_in_w && in_h <= s.max_in_h) return true;
    if (s.failed && out_w == s.out_w && out_h == s.out_h && in_w <= s.max_in_w && in_h <= s.max_in_h) return false;
    destroy_context();
    s.out_w = out_w, s.out_h = out_h;
    // The scene's largest size for this picture: the picture's own (native AA), so that changing modes keeps the context.
    s.max_in_w = std::max(in_w, out_w), s.max_in_h = std::max(in_h, out_h);
    s.failed = false;

    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.vkDevice = s.vk_device;
    backend.vkPhysicalDevice = s.vk_physical;
    backend.vkDeviceProcAddr = device_proc;
    ffxCreateContextDescUpscale desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.header.pNext = &backend.header;
    // Linear HDR colour (pre-exposed by 1: the game's exposure runs after), reversed Z with a far plane, FSR's own
    // exposure (as DLSS's), the scene's size changing with the mode.
    desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE |
                 FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION;
    if (const char* d = SDL_getenv("GT3R_FSR_DEBUG"); d && *d == '1') desc.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
    desc.maxRenderSize = {uint32_t(s.max_in_w), uint32_t(s.max_in_h)};
    desc.maxUpscaleSize = {uint32_t(out_w), uint32_t(out_h)};
    desc.fpMessage = ffx_message;
    const ffxReturnCode_t r = s.api.create(&s.context, &desc.header, nullptr);
    if (r != FFX_API_RETURN_OK || !s.context) {
        LOG_WARN("FSR: no context for %dx%d -> %dx%d (%u)", s.max_in_w, s.max_in_h, out_w, out_h, unsigned(r));
        s.context = nullptr, s.failed = true;
        return false;
    }
    if (s.version.empty()) {
        ffxQueryGetProviderVersion v{};
        v.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (s.api.query(&s.context, &v.header) == FFX_API_RETURN_OK && v.versionName) s.version = std::string("FSR ") + v.versionName;
    }
    LOG_INFO("FSR: context for up to %dx%d -> %dx%d (%s)", s.max_in_w, s.max_in_h, out_w, out_h, s.version.c_str());
    return true;
}

// GT3R_FSR_TIMING=1: the GPU's time in FSR (Vulkan timestamps around each dispatch, read a few frames later), its mean
// logged every 240 frames.
struct GpuTiming {
    static constexpr uint32_t kSlots = 8;
    VkDevice device = VK_NULL_HANDLE;
    VkQueryPool pool = VK_NULL_HANDLE;
    PFN_vkCmdResetQueryPool reset = nullptr;
    PFN_vkCmdWriteTimestamp write = nullptr;
    PFN_vkGetQueryPoolResults results = nullptr;
    PFN_vkDestroyQueryPool destroy = nullptr;
    double period_ms = 0.0;
    bool written[kSlots] = {};
    uint32_t slot = 0;
    double sum = 0.0;
    int count = 0;
    bool tried = false;
};

GpuTiming& timing() {
    static GpuTiming t;
    return t;
}

bool timing_on() {
    GpuTiming& g = timing();
    if (g.pool) return true;
    if (g.tried) return false;
    g.tried = true;
    const char* v = SDL_getenv("GT3R_FSR_TIMING");
    State& s = state();
    if (!v || *v != '1' || !s.device) return false;
    void *instance = nullptr, *physical = nullptr, *logical = nullptr;
    if (!SDL_GT3R_GetGPUVulkanDevice(s.device, &instance, &physical, &logical, nullptr, nullptr)) return false;
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!gipa) return false;
    const auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(VkInstance(instance), "vkGetPhysicalDeviceProperties"));
    if (!props) return false;
    g.device = VkDevice(logical);
    const auto create = reinterpret_cast<PFN_vkCreateQueryPool>(s.gdpa(g.device, "vkCreateQueryPool"));
    g.reset = reinterpret_cast<PFN_vkCmdResetQueryPool>(s.gdpa(g.device, "vkCmdResetQueryPool"));
    g.write = reinterpret_cast<PFN_vkCmdWriteTimestamp>(s.gdpa(g.device, "vkCmdWriteTimestamp"));
    g.results = reinterpret_cast<PFN_vkGetQueryPoolResults>(s.gdpa(g.device, "vkGetQueryPoolResults"));
    g.destroy = reinterpret_cast<PFN_vkDestroyQueryPool>(s.gdpa(g.device, "vkDestroyQueryPool"));
    if (!create || !g.reset || !g.write || !g.results || !g.destroy) return false;
    VkPhysicalDeviceProperties pp{};
    props(VkPhysicalDevice(physical), &pp);
    g.period_ms = double(pp.limits.timestampPeriod) * 1e-6;
    VkQueryPoolCreateInfo qi{};
    qi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = 2 * GpuTiming::kSlots;
    if (create(g.device, &qi, nullptr, &g.pool) != VK_SUCCESS) g.pool = VK_NULL_HANDLE;
    if (g.pool) LOG_INFO("FSR: timing the GPU's dispatches");
    return g.pool != VK_NULL_HANDLE;
}

void timing_begin(VkCommandBuffer cb) {
    GpuTiming& g = timing();
    const uint32_t k = g.slot;
    if (g.written[k]) {
        uint64_t stamps[2] = {};
        if (g.results(g.device, g.pool, 2 * k, 2, sizeof(stamps), stamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            g.sum += double(stamps[1] - stamps[0]) * g.period_ms, ++g.count;
            if (g.count == 240) {
                LOG_INFO("FSR: the GPU's time in FSR, %.2f ms (mean of 240 frames)", g.sum / g.count);
                g.sum = 0.0, g.count = 0;
            }
        }
    }
    g.reset(cb, g.pool, 2 * k, 2);
    g.write(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.pool, 2 * k);
}

void timing_end(VkCommandBuffer cb) {
    GpuTiming& g = timing();
    g.write(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.pool, 2 * g.slot + 1);
    g.written[g.slot] = true;
    g.slot = (g.slot + 1) % GpuTiming::kSlots;
}

// A texture SDL handed over, as FSR's description of it: its state follows the layout SDL left it in (sampled:
// SHADER_READ_ONLY_OPTIMAL, FSR's compute read; written: GENERAL, its unordered access).
FfxApiResource ffx_resource(const SDL_GT3R_GPUVulkanImage& im) {
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VkFormat(im.format);
    ci.extent = {im.width, im.height, 1};
    ci.mipLevels = im.levels;
    ci.arrayLayers = im.layers;
    ci.usage = im.usage;
    ci.flags = im.flags;
    const uint32_t state = im.layout == VK_IMAGE_LAYOUT_GENERAL ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS
                                                                 : FFX_API_RESOURCE_STATE_COMPUTE_READ;
    return ffxApiGetResourceVK(reinterpret_cast<void*>(uintptr_t(im.image)),
                               ffxApiGetImageResourceDescriptionVK(VkImage(uintptr_t(im.image)), ci, 0), state);
}

} // namespace

bool built() { return true; }

void device_created(SDL_GPUDevice* device) {
    State& s = state();
    s.ready = false;
    if (!device) return;
    void *instance = nullptr, *physical = nullptr, *logical = nullptr;
    if (!SDL_GT3R_GetGPUVulkanDevice(device, &instance, &physical, &logical, nullptr, nullptr)) {
        s.reason = "AMD FSR needs the Vulkan renderer.";
        LOG_INFO("FSR: off, not on Vulkan");
        return;
    }
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    s.gdpa = gipa ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(VkInstance(instance), "vkGetDeviceProcAddr")) : nullptr;
    if (!s.gdpa) {
        s.reason = "AMD FSR needs the Vulkan renderer.";
        return;
    }
    if (!s.api.lib) {
        // AMD's signed DLL beside the game, not one found elsewhere on the search path.
        const char* base = SDL_GetBasePath();
        const std::string path = std::string(base ? base : "") + "amd_fidelityfx_vk.dll";
        s.api.lib = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!s.api.lib) {
            s.reason = "AMD FSR's files are missing (amd_fidelityfx_vk.dll beside the game).";
            LOG_INFO("FSR: off, no %s", path.c_str());
            return;
        }
        const auto get = [&](const char* name) { return reinterpret_cast<void*>(GetProcAddress(s.api.lib, name)); };
        s.api.create = reinterpret_cast<PfnFfxCreateContext>(get("ffxCreateContext"));
        s.api.destroy = reinterpret_cast<PfnFfxDestroyContext>(get("ffxDestroyContext"));
        s.api.configure = reinterpret_cast<PfnFfxConfigure>(get("ffxConfigure"));
        s.api.query = reinterpret_cast<PfnFfxQuery>(get("ffxQuery"));
        s.api.dispatch = reinterpret_cast<PfnFfxDispatch>(get("ffxDispatch"));
        if (!s.api.create || !s.api.destroy || !s.api.configure || !s.api.query || !s.api.dispatch) {
            FreeLibrary(s.api.lib);
            s.api = {};
            s.reason = "AMD FSR's files are damaged (amd_fidelityfx_vk.dll).";
            LOG_WARN("FSR: off, amd_fidelityfx_vk.dll lacks the FidelityFX API");
            return;
        }
    }
    s.device = device;
    s.vk_device = VkDevice(logical), s.vk_physical = VkPhysicalDevice(physical);
    s.ready = true;
    s.reason.clear();
    LOG_INFO("FSR: ready (AMD FidelityFX SDK 1.1.4, amd_fidelityfx_vk.dll)");
}

void shutdown() {
    State& s = state();
    destroy_context();
    if (GpuTiming& g = timing(); g.pool) g.destroy(g.device, g.pool, nullptr);
    timing() = {};
    if (s.api.lib) FreeLibrary(s.api.lib);
    s = State{};
    s.reason = "AMD FSR has stopped.";
}

bool available() { return state().ready; }
const char* unavailable_reason() { return state().ready ? "" : state().reason.c_str(); }
const char* version() { return state().version.c_str(); }

bool evaluate(SDL_GPUCommandBuffer* cmd, const Input& in, SDL_GPUTexture* out) {
    State& s = state();
    if (!s.ready || !cmd || !in.color || !in.depth || !in.motion || !out || in.in_w <= 0 || in.out_w <= 0) return false;
    void* vk = SDL_GT3R_GetGPUVulkanCommandBuffer(cmd);
    if (!vk || !make_context(in.in_w, in.in_h, in.out_w, in.out_h)) return false;

    ffxDispatchDescUpscale d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = vk;
    // FSR's jitter: how far the scene was moved in its own pixels (+y down), as the game's (the sign found by comparing
    // the four with a still picture against the native one: the others come out softer).
    d.jitterOffset = {in.jitter_px[0], in.jitter_px[1]};
    // The motion is this frame's position minus the last one's in UV; FSR's points back to the last frame, in the
    // scene's pixels.
    d.motionVectorScale = {-float(in.in_w), -float(in.in_h)};
    d.renderSize = {uint32_t(in.in_w), uint32_t(in.in_h)};
    d.upscaleSize = {uint32_t(in.out_w), uint32_t(in.out_h)};
    // GT3R_FSR_SHARPNESS=<0..1>: FSR's own sharpening (RCAS) after it, for comparisons (off otherwise).
    if (const char* sh = SDL_getenv("GT3R_FSR_SHARPNESS"); sh && *sh) {
        d.sharpness = std::clamp(float(std::atof(sh)), 0.0f, 1.0f);
        d.enableSharpening = d.sharpness > 0.0f;
    }
    d.frameTimeDelta = std::clamp(in.frame_dt, 0.0f, 0.25f) * 1000.0f;
    d.preExposure = 1.0f;
    d.reset = in.reset;
    // The planes from the projection (reversed depth: z/w = 1 at the near plane, 0 at the far one; math3d's perspective),
    // given far first as FSR has them with reversed depth.
    const float a = in.proj.at(2, 2), b = in.proj.at(2, 3);
    const float zf = a > 0.0f ? b / a : 10000.0f, zn = a > 0.0f ? b / (1.0f + a) : 0.1f;
    d.cameraNear = zf, d.cameraFar = zn;
    d.cameraFovAngleVertical = 2.0f * std::atan(1.0f / std::max(std::abs(in.proj.at(1, 1)), 1e-6f));
    d.viewSpaceToMetersFactor = 1.0f; // (the game's units are metres)

    // The textures out of SDL's layouts for the dispatch, and back after it (SDL's barriers both ways).
    SDL_GT3R_GPUVulkanImage im[4];
    SDL_GPUTexture* const textures[4] = {in.color, in.depth, in.motion, out};
    int begun = 0;
    for (; begun < 4; ++begun)
        if (!SDL_GT3R_BeginGPUVulkanTextureAccess(cmd, textures[begun], begun == 3, &im[begun])) break;
    bool ok = begun == 4;
    if (ok) {
        d.color = ffx_resource(im[0]);
        d.depth = ffx_resource(im[1]);
        d.motionVectors = ffx_resource(im[2]);
        d.output = ffx_resource(im[3]);
        const bool timed = timing_on();
        if (timed) timing_begin(VkCommandBuffer(vk));
        const ffxReturnCode_t r = s.api.dispatch(&s.context, &d.header);
        if (timed) timing_end(VkCommandBuffer(vk));
        if (r != FFX_API_RETURN_OK) {
            ok = false;
            if (!s.warned) LOG_WARN("FSR: the dispatch failed (%u)", unsigned(r));
            s.warned = true;
        }
    }
    for (int i = 0; i < begun; ++i) SDL_GT3R_EndGPUVulkanTextureAccess(cmd, textures[i], i == 3);
    return ok;
}

#endif

} // namespace gt3r::render::fsr
