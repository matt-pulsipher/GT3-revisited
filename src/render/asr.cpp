#if GT3R_ASR
#include "render/asr_vk_loader.h" // (first: Vulkan without its prototypes, as Arm's backend is compiled)
#endif
#include "render/asr.h"

#include "base/log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#if GT3R_ASR
#include <SDL3/SDL_vulkan.h>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas" // (Arm's headers: MSVC's warning pragmas, an unused static)
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include <host/backends/vk/ffxm_vk.h>
#include <host/ffxm_fsr2.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <cstring>
#include <string>
#include <vector>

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

// render/asr_vk_loader.h's pointers, filled in device_created.
PFN_vkGetDeviceProcAddr gt3r_asr_vkGetDeviceProcAddr = nullptr;
PFN_vkEnumerateDeviceExtensionProperties gt3r_asr_vkEnumerateDeviceExtensionProperties = nullptr;
PFN_vkGetPhysicalDeviceMemoryProperties gt3r_asr_vkGetPhysicalDeviceMemoryProperties = nullptr;
PFN_vkGetPhysicalDeviceProperties2 gt3r_asr_vkGetPhysicalDeviceProperties2 = nullptr;
PFN_vkGetPhysicalDeviceFeatures2 gt3r_asr_vkGetPhysicalDeviceFeatures2 = nullptr;
PFN_vkCmdSetViewport gt3r_asr_vkCmdSetViewport = nullptr;
PFN_vkCmdSetScissor gt3r_asr_vkCmdSetScissor = nullptr;
#endif

namespace gt3r::render::asr {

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
constexpr const char* kPresetWords[] = {"quality", "balanced", "performance"};

} // namespace

const char* mode_word(Mode mode) { return kModeWords[int(mode)]; }
const char* preset_word(Preset preset) { return kPresetWords[int(preset)]; }

Setting setting_from_words(std::string_view upscaler, std::string_view upscaling, std::string_view preset) {
    Setting s;
    s.on = same_word(upscaler, "asr");
    for (int i = 0; i < 5; ++i)
        if (same_word(upscaling, kModeWords[i])) s.mode = Mode(i);
    for (int i = 0; i < 3; ++i)
        if (same_word(preset, kPresetWords[i])) s.preset = Preset(i);
    return s;
}

float render_share(Mode mode) {
    // Arm's ratios (FfxmFsr2UpscalingRatio: 1.5, 1.7, 2), each way, and a third for Ultra Performance.
    switch (mode) {
    case Mode::NativeAa: return 1.0f;
    case Mode::Quality: return 1.0f / 1.5f;
    case Mode::Balanced: return 1.0f / 1.7f;
    case Mode::Performance: return 0.5f;
    case Mode::UltraPerformance: return 1.0f / 3.0f;
    }
    return 1.0f;
}

#if !GT3R_ASR

bool built() { return false; }
bool prepare_device(SDL_PropertiesID) { return false; }
void device_failed(SDL_PropertiesID) {}
void device_created(SDL_GPUDevice*) {}
void shutdown() {}
bool available() { return false; }
const char* unavailable_reason() { return "This build of the game has no Arm ASR."; }
bool evaluate(SDL_GPUCommandBuffer*, const Input&, SDL_GPUTexture*) { return false; }

#else

namespace {

// The device's options as prepare_device left them, to take its additions out again (device_failed).
struct Options {
    SDL_GPUVulkanOptions own{};                  // set when no options were there
    VkPhysicalDeviceVulkan12Features vk12{};     // shaderFloat16, at the head of the options' feature list
    VkPhysicalDeviceFeatures vk10{};             // shaderInt16, when the options had no 1.0 features
    SDL_GPUVulkanOptions* options = nullptr;     // the options changed (own or another's)
    void* old_list = nullptr;                    // their feature list before
    void* old_vk10 = nullptr;                    // their 1.0 features before
    bool old_int16 = false;                      // shaderInt16 in them before (theirs kept, the flag added)
    Uint32 old_version = 0;                      // their version before (raised to 1.2 for vk12)
    bool asked = false;                          // the last device was made with these
};

Options& options() {
    static Options o;
    return o;
}

struct State {
    bool ready = false;  // the Vulkan device is there with 16-bit arithmetic
    bool warned = false; // a dispatch failed (logged once)
    std::string reason = "Arm ASR has not started.";
    SDL_GPUDevice* device = nullptr;
    VkDevice vk_device = VK_NULL_HANDLE;
    VkPhysicalDevice vk_physical = VK_NULL_HANDLE;
    PFN_vkCmdPipelineBarrier cmd_barrier = nullptr;
    // The context, made for these largest sizes and this preset (made again when the picture's size or the preset
    // changes, or the scene grows), with its backend's scratch memory.
    arm::FfxmFsr2Context context{};
    bool has_context = false;
    std::vector<unsigned char> scratch;
    int max_in_w = 0, max_in_h = 0, out_w = 0, out_h = 0;
    Preset preset = Preset::Balanced;
    bool failed = false; // the context could not be made for these sizes (not tried again until they change)
};

State& state() {
    static State s;
    return s;
}

void asr_message(arm::FfxmMsgType type, const wchar_t* message) {
    std::string text;
    for (const wchar_t* p = message; p && *p; ++p) text += *p < 128 ? char(*p) : '?';
    if (type == arm::FFXM_MESSAGE_TYPE_ERROR) LOG_WARN("ASR: %s", text.c_str());
    else LOG_INFO("ASR: %s", text.c_str());
}

void destroy_context() {
    State& s = state();
    if (!s.has_context) return;
    // (Its resources may still be read by the frames in flight.)
    if (s.device) SDL_WaitForGPUIdle(s.device);
    arm::ffxmFsr2ContextDestroy(&s.context);
    s.has_context = false;
    s.scratch.clear();
    s.scratch.shrink_to_fit();
}

arm::FfxmFsr2ShaderQualityMode quality_mode(Preset p) {
    switch (p) {
    case Preset::Quality: return arm::FFXM_FSR2_SHADER_QUALITY_MODE_QUALITY;
    case Preset::Balanced: return arm::FFXM_FSR2_SHADER_QUALITY_MODE_BALANCED;
    case Preset::Performance: return arm::FFXM_FSR2_SHADER_QUALITY_MODE_PERFORMANCE;
    }
    return arm::FFXM_FSR2_SHADER_QUALITY_MODE_BALANCED;
}

bool make_context(int in_w, int in_h, int out_w, int out_h, Preset preset) {
    State& s = state();
    const bool same = out_w == s.out_w && out_h == s.out_h && in_w == s.max_in_w && in_h == s.max_in_h && preset == s.preset;
    if (s.has_context && same) return true;
    if (s.failed && same) return false;
    destroy_context();
    s.out_w = out_w, s.out_h = out_h, s.preset = preset;
    // The scene's size exactly: Arm's passes read their scene-sized targets as if they were that size (a larger maximum
    // leaves the picture misplaced and dotted), so a new mode makes a new context.
    s.max_in_w = in_w, s.max_in_h = in_h;
    s.failed = true;

    // Arm's Vulkan backend on SDL's device, its state in our scratch memory (one context).
    arm::VkDeviceContext dc{};
    dc.vkDevice = s.vk_device;
    dc.vkPhysicalDevice = s.vk_physical;
    dc.vkDeviceProcAddr = gt3r_asr_vkGetDeviceProcAddr;
    s.scratch.assign(arm::ffxmGetScratchMemorySizeVK(s.vk_physical, 1), 0);
    arm::FfxmFsr2ContextDescription desc{};
    if (arm::ffxmGetInterfaceVK(&desc.backendInterface, arm::ffxmGetDeviceVK(&dc), s.scratch.data(), s.scratch.size(), 1) !=
        arm::FFXM_OK) {
        LOG_WARN("ASR: no Vulkan backend");
        return false;
    }
    desc.qualityMode = quality_mode(preset);
    // Linear HDR colour (pre-exposed by 1: the game's exposure runs after), reversed Z with a far plane, and an exposure of
    // 1 (Arm's default), not its own: its auto exposure, worked out in 16 bits from a luminance pyramid, went wild on
    // Qualcomm's driver when the light changed (out of a tunnel: the picture black, then saturated, for a few frames,
    // through the game's exposure that reads it). It still tracks the luminance for its locks.
    desc.flags = arm::FFXM_FSR2_ENABLE_HIGH_DYNAMIC_RANGE | arm::FFXM_FSR2_ENABLE_DEPTH_INVERTED;
    if (const char* d = SDL_getenv("GT3R_ASR_DEBUG"); d && *d == '1') desc.flags |= arm::FFXM_FSR2_ENABLE_DEBUG_CHECKING;
    desc.maxRenderSize = {uint32_t(s.max_in_w), uint32_t(s.max_in_h)};
    desc.displaySize = {uint32_t(out_w), uint32_t(out_h)};
    desc.fpMessage = asr_message;
    const arm::FfxmErrorCode r = arm::ffxmFsr2ContextCreate(&s.context, &desc);
    if (r != arm::FFXM_OK) {
        LOG_WARN("ASR: no context for %dx%d -> %dx%d (%d)", s.max_in_w, s.max_in_h, out_w, out_h, int(r));
        s.scratch.clear();
        return false;
    }
    s.has_context = true, s.failed = false;
    LOG_INFO("ASR: context for up to %dx%d -> %dx%d, preset %s", s.max_in_w, s.max_in_h, out_w, out_h, preset_word(preset));
    return true;
}

// A texture SDL handed over, as Arm's description of it.
arm::FfxmSurfaceFormat surface_format(uint32_t vk_format) {
    switch (VkFormat(vk_format)) {
    case VK_FORMAT_R16G16B16A16_SFLOAT: return arm::FFXM_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return arm::FFXM_SURFACE_FORMAT_R11G11B10_FLOAT;
    case VK_FORMAT_R16G16_SFLOAT: return arm::FFXM_SURFACE_FORMAT_R16G16_FLOAT;
    case VK_FORMAT_R32G32_SFLOAT: return arm::FFXM_SURFACE_FORMAT_R32G32_FLOAT;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return arm::FFXM_SURFACE_FORMAT_R32G32B32A32_FLOAT;
    case VK_FORMAT_R8G8B8A8_UNORM: return arm::FFXM_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_R32_SFLOAT: return arm::FFXM_SURFACE_FORMAT_R32_FLOAT;
    default: return arm::FFXM_SURFACE_FORMAT_UNKNOWN;
    }
}

arm::FfxmResource asr_resource(const SDL_GT3R_GPUVulkanImage& im, uint32_t usage) {
    arm::FfxmResourceDescription d{};
    d.type = arm::FFXM_RESOURCE_TYPE_TEXTURE2D;
    d.format = surface_format(im.format);
    d.width = im.width, d.height = im.height, d.depth = 1, d.mipCount = 1;
    d.flags = arm::FFXM_RESOURCE_FLAGS_NONE;
    d.usage = arm::FfxmResourceUsage(usage);
    // Every texture is in SHADER_READ_ONLY_OPTIMAL as SDL hands it over (sampled); the depth is moved to
    // DEPTH_STENCIL_READ_ONLY_OPTIMAL around the dispatch, as Arm's backend has a depth texture.
    return arm::ffxmGetResourceVK(reinterpret_cast<void*>(uintptr_t(im.image)), d, nullptr,
                                  arm::FFXM_RESOURCE_STATE_PIXEL_COMPUTE_READ);
}

// Every earlier write seen by every later access (around ASR's passes, whose own barriers name compute stages only, and
// around the depth's layout change).
void full_barrier(VkCommandBuffer cb, VkImage depth, VkImageLayout from, VkImageLayout to) {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkImageMemoryBarrier ib{};
    ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    ib.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    ib.oldLayout = from, ib.newLayout = to;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = depth;
    ib.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    state().cmd_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 1,
                        &ib);
}

} // namespace

bool built() { return true; }

bool prepare_device(SDL_PropertiesID props) {
    Options& o = options();
    o = Options{};
    // Arm's shaders use 16-bit floats and integers: shaderFloat16 (Vulkan 1.2) and shaderInt16 asked for, beside the
    // options already there (DLSS's, the ray queries'), or in options of our own at Vulkan 1.2.
    auto* opt = static_cast<SDL_GPUVulkanOptions*>(SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, nullptr));
    if (!opt) {
        o.own.vulkan_api_version = VK_API_VERSION_1_2;
        opt = &o.own;
        SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, opt);
    }
    o.options = opt;
    o.old_list = opt->feature_list, o.old_vk10 = opt->vulkan_10_physical_device_features, o.old_version = opt->vulkan_api_version;
    if (VK_API_VERSION_MINOR(opt->vulkan_api_version) < 2 && VK_API_VERSION_MAJOR(opt->vulkan_api_version) == 1)
        opt->vulkan_api_version = VK_API_VERSION_1_2;
    o.vk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    o.vk12.pNext = opt->feature_list;
    o.vk12.shaderFloat16 = VK_TRUE;
    opt->feature_list = &o.vk12;
    if (auto* f = static_cast<VkPhysicalDeviceFeatures*>(opt->vulkan_10_physical_device_features)) {
        o.old_int16 = f->shaderInt16 != VK_FALSE;
        f->shaderInt16 = VK_TRUE;
    } else {
        o.vk10.shaderInt16 = VK_TRUE;
        opt->vulkan_10_physical_device_features = &o.vk10;
    }
    o.asked = true;
    return true;
}

void device_failed(SDL_PropertiesID props) {
    Options& o = options();
    if (!o.asked || !o.options) return;
    SDL_GPUVulkanOptions* opt = o.options;
    if (opt == &o.own) {
        SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, nullptr);
    } else {
        opt->feature_list = o.old_list, opt->vulkan_api_version = o.old_version;
        if (o.old_vk10) static_cast<VkPhysicalDeviceFeatures*>(o.old_vk10)->shaderInt16 = o.old_int16 ? VK_TRUE : VK_FALSE;
        opt->vulkan_10_physical_device_features = o.old_vk10;
    }
    o.asked = false;
    LOG_INFO("ASR: the device could not be made with 16-bit shader arithmetic; made without (Arm ASR off)");
}

void device_created(SDL_GPUDevice* device) {
    State& s = state();
    s.ready = false;
    if (!device) return;
    void *instance = nullptr, *physical = nullptr, *logical = nullptr;
    if (!SDL_GT3R_GetGPUVulkanDevice(device, &instance, &physical, &logical, nullptr, nullptr)) {
        s.reason = "Arm ASR needs the Vulkan renderer.";
        LOG_INFO("ASR: off, not on Vulkan");
        return;
    }
    if (!options().asked) {
        s.reason = "Arm ASR needs 16-bit shader arithmetic, which this graphics chip lacks.";
        LOG_INFO("ASR: off, no 16-bit shader arithmetic");
        return;
    }
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    const VkInstance vi = VkInstance(instance);
    const auto get = [&](const char* name) { return gipa ? gipa(vi, name) : nullptr; };
    gt3r_asr_vkGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get("vkGetDeviceProcAddr"));
    gt3r_asr_vkEnumerateDeviceExtensionProperties =
        reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(get("vkEnumerateDeviceExtensionProperties"));
    gt3r_asr_vkGetPhysicalDeviceMemoryProperties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(get("vkGetPhysicalDeviceMemoryProperties"));
    gt3r_asr_vkGetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(get("vkGetPhysicalDeviceProperties2"));
    gt3r_asr_vkGetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get("vkGetPhysicalDeviceFeatures2"));
    s.vk_device = VkDevice(logical), s.vk_physical = VkPhysicalDevice(physical);
    const auto device_fn = [&](const char* name) {
        return gt3r_asr_vkGetDeviceProcAddr ? gt3r_asr_vkGetDeviceProcAddr(s.vk_device, name) : nullptr;
    };
    s.cmd_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(device_fn("vkCmdPipelineBarrier"));
    gt3r_asr_vkCmdSetViewport = reinterpret_cast<PFN_vkCmdSetViewport>(device_fn("vkCmdSetViewport"));
    gt3r_asr_vkCmdSetScissor = reinterpret_cast<PFN_vkCmdSetScissor>(device_fn("vkCmdSetScissor"));
    if (!gt3r_asr_vkGetDeviceProcAddr || !gt3r_asr_vkEnumerateDeviceExtensionProperties ||
        !gt3r_asr_vkGetPhysicalDeviceMemoryProperties || !gt3r_asr_vkGetPhysicalDeviceProperties2 ||
        !gt3r_asr_vkGetPhysicalDeviceFeatures2 || !s.cmd_barrier || !gt3r_asr_vkCmdSetViewport || !gt3r_asr_vkCmdSetScissor) {
        s.reason = "Arm ASR needs Vulkan 1.2.";
        LOG_INFO("ASR: off, Vulkan's functions missing");
        return;
    }
    // The 16-bit arithmetic was asked for and the device made: SDL turns on only what the GPU has, and fails otherwise.
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f12;
    gt3r_asr_vkGetPhysicalDeviceFeatures2(s.vk_physical, &f2);
    if (!f12.shaderFloat16 || !f2.features.shaderInt16) {
        s.reason = "Arm ASR needs 16-bit shader arithmetic, which this graphics chip lacks.";
        LOG_INFO("ASR: off, no 16-bit shader arithmetic");
        return;
    }
    s.device = device;
    s.ready = true;
    s.reason.clear();
    LOG_INFO("ASR: ready (Arm ASR generic library 25.06, built in)");
}

void shutdown() {
    State& s = state();
    destroy_context();
    s = State{};
    s.reason = "Arm ASR has stopped.";
}

bool available() { return state().ready; }
const char* unavailable_reason() { return state().ready ? "" : state().reason.c_str(); }

bool evaluate(SDL_GPUCommandBuffer* cmd, const Input& in, SDL_GPUTexture* out) {
    State& s = state();
    if (!s.ready || !cmd || !in.color || !in.depth || !in.motion || !out || in.in_w <= 0 || in.out_w <= 0) return false;
    void* vk = SDL_GT3R_GetGPUVulkanCommandBuffer(cmd);
    if (!vk || !make_context(in.in_w, in.in_h, in.out_w, in.out_h, in.preset)) return false;
    const VkCommandBuffer cb = VkCommandBuffer(vk);

    arm::FfxmFsr2DispatchDescription d{};
    d.commandList = arm::ffxmGetCommandListVK(cb);
    // As FSR 3.1 has them (render/fsr.cpp: its jitter's sign checked against the native picture; FSR 2 and ASR share
    // FSR 3.1's conventions): the jitter in the scene's pixels, the motion pointing back to the last frame in them.
    d.jitterOffset = {in.jitter_px[0], in.jitter_px[1]};
    d.motionVectorScale = {-float(in.in_w), -float(in.in_h)};
    d.renderSize = {uint32_t(in.in_w), uint32_t(in.in_h)};
    // GT3R_ASR_SHARPNESS=<0..1>: its own sharpening (RCAS) after it, for comparisons (off otherwise).
    if (const char* sh = SDL_getenv("GT3R_ASR_SHARPNESS"); sh && *sh) {
        d.sharpness = std::clamp(float(std::atof(sh)), 0.0f, 1.0f);
        d.enableSharpening = d.sharpness > 0.0f;
    }
    d.frameTimeDelta = std::clamp(in.frame_dt, 0.0f, 0.25f) * 1000.0f;
    d.preExposure = 1.0f;
    d.reset = in.reset;
    // The planes from the projection (reversed depth: z/w = 1 at the near plane, 0 at the far one; math3d's perspective),
    // given far first as FSR 2 has them with reversed depth.
    const float a = in.proj.at(2, 2), b = in.proj.at(2, 3);
    const float zf = a > 0.0f ? b / a : 10000.0f, zn = a > 0.0f ? b / (1.0f + a) : 0.1f;
    d.cameraNear = zf, d.cameraFar = zn;
    d.cameraFovAngleVertical = 2.0f * std::atan(1.0f / std::max(std::abs(in.proj.at(1, 1)), 1e-6f));
    d.viewSpaceToMetersFactor = 1.0f; // (the game's units are metres)

    // The textures out of SDL's layouts for the passes, all as sampled (SHADER_READ_ONLY_OPTIMAL; the output too: ASR
    // draws into it in its last pass and leaves it as it found it), and back after them (SDL's barriers both ways).
    SDL_GT3R_GPUVulkanImage im[4];
    SDL_GPUTexture* const textures[4] = {in.color, in.depth, in.motion, out};
    int begun = 0;
    for (; begun < 4; ++begun)
        if (!SDL_GT3R_BeginGPUVulkanTextureAccess(cmd, textures[begun], false, &im[begun])) break;
    bool ok = begun == 4 && im[1].layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && im[1].format == VK_FORMAT_D32_SFLOAT &&
              im[3].layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && surface_format(im[0].format) != arm::FFXM_SURFACE_FORMAT_UNKNOWN &&
              surface_format(im[2].format) != arm::FFXM_SURFACE_FORMAT_UNKNOWN && surface_format(im[3].format) != arm::FFXM_SURFACE_FORMAT_UNKNOWN;
    if (ok) {
        const VkImage depth = VkImage(uintptr_t(im[1].image));
        full_barrier(cb, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        d.color = asr_resource(im[0], arm::FFXM_RESOURCE_USAGE_READ_ONLY);
        d.depth = asr_resource(im[1], arm::FFXM_RESOURCE_USAGE_DEPTHTARGET);
        d.motionVectors = asr_resource(im[2], arm::FFXM_RESOURCE_USAGE_READ_ONLY);
        d.output = asr_resource(im[3], arm::FFXM_RESOURCE_USAGE_RENDERTARGET);
        const arm::FfxmErrorCode r = arm::ffxmFsr2ContextDispatch(&s.context, &d);
        full_barrier(cb, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (r != arm::FFXM_OK) {
            ok = false;
            if (!s.warned) LOG_WARN("ASR: the dispatch failed (%d)", int(r));
            s.warned = true;
        }
    } else if (begun == 4 && !s.warned) {
        LOG_WARN("ASR: the textures are not as it reads them (formats %u %u %u %u)", im[0].format, im[1].format, im[2].format,
                 im[3].format);
        s.warned = true;
    }
    for (int i = 0; i < begun; ++i) SDL_GT3R_EndGPUVulkanTextureAccess(cmd, textures[i], false);
    return ok;
}

#endif

} // namespace gt3r::render::asr
