#include "render/dlss.h"

#include "base/log.h"

#include <algorithm>
#include <cmath>

#if GT3R_DLSS
#include <windows.h>
#include <SDL3/SDL_filesystem.h>
#include <vulkan/vulkan.h>

// (DLSSOptions keeps a deprecated member, which its constructor sets; the Vulkan helpers leave members to zero.)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <sl.h>
#include <sl_dlss.h>
#include <sl_helpers_vk.h>
#pragma GCC diagnostic pop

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
#endif

namespace gt3r::render::dlss {

namespace {

// DLSS's own shares of the picture each way, for sizes before Streamline answers (and other builds' menus).
float default_share(Mode mode) {
    switch (mode) {
    case Mode::Dlaa: return 1.0f;
    case Mode::Quality: return 2.0f / 3.0f;
    case Mode::Balanced: return 0.58f;
    case Mode::Performance: return 0.5f;
    case Mode::UltraPerformance: return 1.0f / 3.0f;
    }
    return 1.0f;
}

} // namespace

float render_share(Mode mode) { return default_share(mode); }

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

const char* unavailable_tag() {
    const std::string_view why = unavailable_reason();
    if (why.empty()) return "";
    if (why.find("RTX") != why.npos) return "needs an NVIDIA RTX card";
    if (why.find("driver") != why.npos) return "needs a newer driver";
    if (why.find("files") != why.npos) return "DLSS files missing";
    if (why.find("Vulkan renderer") != why.npos) return "needs Vulkan";
    if (why.find("build") != why.npos) return "not in this build";
    return "unavailable";
}

Setting setting_from_words(std::string_view upscaler, std::string_view upscaling) {
    Setting s;
    s.on = same_word(upscaler, "dlss") || same_word(upscaler, "dlaa");
    for (int i = 0; i < 5; ++i)
        if (same_word(upscaling, kModeWords[i])) s.mode = Mode(i);
    if (same_word(upscaler, "dlaa")) s.mode = Mode::Dlaa;
    return s;
}

#if !GT3R_DLSS

bool built() { return false; }
bool prepare_device(SDL_PropertiesID) { return false; }
void device_created(SDL_GPUDevice*) {}
void shutdown() {}
bool available() { return false; }
const char* unavailable_reason() { return "This build of the game has no NVIDIA DLSS."; }
const char* version() { return ""; }
void render_size(Mode mode, int out_w, int out_h, int& in_w, int& in_h) {
    in_w = std::max(1, int(std::lround(float(out_w) * default_share(mode))));
    in_h = std::max(1, int(std::lround(float(out_h) * default_share(mode))));
}
bool evaluate(SDL_GPUCommandBuffer*, const Input&, SDL_GPUTexture*) { return false; }

#else

namespace {

// The game's own project id for NVIDIA's NGX (a custom engine has one instead of an application id from NVIDIA).
constexpr const char* kProjectId = "6f3c9e2a-41d7-4b8e-9c55-2a7d0e8b13f4";

struct Streamline {
    HMODULE lib = nullptr;
    PFun_slInit* init = nullptr;
    PFun_slShutdown* shutdown = nullptr;
    PFun_slIsFeatureSupported* is_supported = nullptr;
    PFun_slGetFeatureRequirements* requirements = nullptr;
    PFun_slGetFeatureVersion* feature_version = nullptr;
    PFun_slSetVulkanInfo* set_vulkan_info = nullptr;
    PFun_slGetNewFrameToken* frame_token = nullptr;
    PFun_slSetConstants* set_constants = nullptr;
    PFun_slSetTagForFrame* set_tags = nullptr;
    PFun_slEvaluateFeature* evaluate = nullptr;
    PFun_slFreeResources* free_resources = nullptr;
    PFun_slGetFeatureFunction* feature_function = nullptr;
    PFun_slDLSSGetOptimalSettings* optimal_settings = nullptr;
    PFun_slDLSSSetOptions* set_options = nullptr;
};

struct State {
    Streamline sl;
    bool started = false; // slInit succeeded
    bool ready = false;   // the device has DLSS
    bool warned = false;  // an evaluation failed (logged once)
    std::string reason = "NVIDIA DLSS has not started.";
    std::string version;
    // The Vulkan options SDL reads when it creates the device (prepare_device's).
    std::vector<std::string> names;
    std::vector<const char*> instance_extensions, device_extensions;
    VkPhysicalDeviceVulkan12Features features12{};
    VkPhysicalDeviceVulkan13Features features13{};
    SDL_GPUVulkanOptions options{};
    bool have_options = false;
    uint32_t frame = 0;
    sl::DLSSMode mode = sl::DLSSMode::eOff;
    int out_w = 0, out_h = 0;
};

State& state() {
    static State s;
    return s;
}

void sl_log(sl::LogType type, const char* msg) {
    std::string text = msg ? msg : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (type == sl::LogType::eError) LOG_WARN("DLSS (Streamline): %s", text.c_str());
    else if (type == sl::LogType::eWarn) LOG_INFO("DLSS (Streamline): %s", text.c_str());
}

std::wstring widen(const std::string& s) {
    std::wstring w(s.size() + 1, L'\0');
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), int(w.size()));
    w.resize(size_t(std::max(n, 0)));
    return w;
}

sl::DLSSMode sl_mode(Mode mode) {
    switch (mode) {
    case Mode::Dlaa: return sl::DLSSMode::eDLAA;
    case Mode::Quality: return sl::DLSSMode::eMaxQuality;
    case Mode::Balanced: return sl::DLSSMode::eBalanced;
    case Mode::Performance: return sl::DLSSMode::eMaxPerformance;
    case Mode::UltraPerformance: return sl::DLSSMode::eUltraPerformance;
    }
    return sl::DLSSMode::eDLAA;
}

template <class F> bool find(HMODULE lib, F*& f, const char* name) {
    f = reinterpret_cast<F*>(reinterpret_cast<void*>(GetProcAddress(lib, name)));
    return f != nullptr;
}

// Loads sl.interposer.dll from the game's folder and starts Streamline with DLSS. False: reason set.
bool start() {
    State& s = state();
    const char* base = SDL_GetBasePath();
    const std::string dir = base ? base : "";
    for (const char* f : {"sl.interposer.dll", "sl.common.dll", "sl.dlss.dll", "nvngx_dlss.dll"}) {
        if (GetFileAttributesW(widen(dir + f).c_str()) == INVALID_FILE_ATTRIBUTES) {
            s.reason = std::string("NVIDIA DLSS's files are not next to the game (") + f + ").";
            LOG_INFO("DLSS: off, %s missing", f);
            return false;
        }
    }
    // The full path: never a DLL of that name found elsewhere.
    s.sl.lib = LoadLibraryExW(widen(dir + "sl.interposer.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!s.sl.lib) {
        s.reason = "NVIDIA Streamline (sl.interposer.dll) would not load.";
        LOG_WARN("DLSS: off, sl.interposer.dll would not load (error %lu)", GetLastError());
        return false;
    }
    Streamline& sl = s.sl;
    if (!find(sl.lib, sl.init, "slInit") || !find(sl.lib, sl.shutdown, "slShutdown") ||
        !find(sl.lib, sl.is_supported, "slIsFeatureSupported") || !find(sl.lib, sl.requirements, "slGetFeatureRequirements") ||
        !find(sl.lib, sl.feature_version, "slGetFeatureVersion") || !find(sl.lib, sl.set_vulkan_info, "slSetVulkanInfo") ||
        !find(sl.lib, sl.frame_token, "slGetNewFrameToken") || !find(sl.lib, sl.set_constants, "slSetConstants") ||
        !find(sl.lib, sl.set_tags, "slSetTagForFrame") || !find(sl.lib, sl.evaluate, "slEvaluateFeature") ||
        !find(sl.lib, sl.free_resources, "slFreeResources") || !find(sl.lib, sl.feature_function, "slGetFeatureFunction")) {
        s.reason = "NVIDIA Streamline (sl.interposer.dll) is not the version the game was built for.";
        LOG_WARN("DLSS: off, sl.interposer.dll lacks a function");
        FreeLibrary(sl.lib);
        sl = {};
        return false;
    }

    const std::wstring plugins = widen(dir);
    const wchar_t* paths[] = {plugins.c_str()};
    const sl::Feature features[] = {sl::kFeatureDLSS};
    sl::Preferences pref;
    pref.showConsole = false;
    pref.logLevel = sl::LogLevel::eDefault;
    pref.pathsToPlugins = paths;
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = nullptr;
    pref.logMessageCallback = sl_log;
    // The application records Vulkan itself (manual hooking: no interposed vkCreateDevice or command buffers), restores
    // nothing it needs after an evaluation (SDL binds anew in every pass), and tags its resources for each frame. No
    // updates downloaded over the air: the DLL next to the game is the one that runs.
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking |
                 sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = 1;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "GT3R";
    pref.projectId = kProjectId;
    pref.renderAPI = sl::RenderAPI::eVulkan;
    const sl::Result r = sl.init(pref, sl::kSDKVersion);
    if (r != sl::Result::eOk) {
        s.reason = "NVIDIA Streamline did not start (" + std::to_string(int(r)) + ").";
        LOG_WARN("DLSS: off, slInit failed (%d)", int(r));
        FreeLibrary(sl.lib);
        sl = {};
        return false;
    }
    s.started = true;
    return true;
}

} // namespace

bool built() { return true; }

bool prepare_device(SDL_PropertiesID props) {
    State& s = state();
    if (!s.have_options) {
        if (!s.started && !start()) return false;
        sl::FeatureRequirements req;
        const sl::Result r = s.sl.requirements(sl::kFeatureDLSS, req);
        if (r != sl::Result::eOk || !(req.flags & sl::FeatureRequirementFlags::eVulkanSupported)) {
            // No NVIDIA RTX GPU, or its driver is too old.
            s.reason = r == sl::Result::eErrorDriverOutOfDate ? "NVIDIA DLSS needs a newer NVIDIA graphics driver."
                                                               : "NVIDIA DLSS needs an NVIDIA RTX graphics card.";
            LOG_INFO("DLSS: off, no requirements for Vulkan (%d)", int(r));
            return false;
        }
        if (req.vkNumComputeQueuesRequired || req.vkNumGraphicsQueuesRequired || req.vkNumOpticalFlowQueuesRequired)
            LOG_INFO("DLSS: Streamline asks for queues of its own (%u compute, %u graphics), which SDL does not make",
                     req.vkNumComputeQueuesRequired, req.vkNumGraphicsQueuesRequired);
        s.names.clear();
        for (uint32_t i = 0; i < req.vkNumInstanceExtensions; ++i) s.names.emplace_back(req.vkInstanceExtensions[i]);
        const size_t n_instance = s.names.size();
        for (uint32_t i = 0; i < req.vkNumDeviceExtensions; ++i) s.names.emplace_back(req.vkDeviceExtensions[i]);
        s.instance_extensions.clear(), s.device_extensions.clear();
        for (size_t i = 0; i < s.names.size(); ++i)
            (i < n_instance ? s.instance_extensions : s.device_extensions).push_back(s.names[i].c_str());
        s.features12 = sl::getVkPhysicalDeviceVulkan12Features(req.vkNumFeatures12, req.vkFeatures12);
        s.features13 = sl::getVkPhysicalDeviceVulkan13Features(req.vkNumFeatures13, req.vkFeatures13);
        s.features12.pNext = &s.features13;
        s.features13.pNext = nullptr;
        s.options = {};
        s.options.vulkan_api_version = VK_API_VERSION_1_3;
        s.options.feature_list = &s.features12;
        s.options.instance_extension_count = Uint32(s.instance_extensions.size());
        s.options.instance_extension_names = s.instance_extensions.data();
        s.options.device_extension_count = Uint32(s.device_extensions.size());
        s.options.device_extension_names = s.device_extensions.data();
        s.have_options = true;
        std::string list;
        for (const std::string& name : s.names) list += (list.empty() ? "" : " ") + name;
        LOG_INFO("DLSS: Vulkan 1.3 with %zu instance and %zu device extensions (%s), %u + %u features",
                 s.instance_extensions.size(), s.device_extensions.size(), list.c_str(), req.vkNumFeatures12,
                 req.vkNumFeatures13);
    }
    SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, &s.options);
    return true;
}

void device_created(SDL_GPUDevice* device) {
    State& s = state();
    if (!s.started) return;
    if (!device) {
        s.reason = "This graphics card's Vulkan driver lacks what NVIDIA DLSS needs.";
        LOG_INFO("DLSS: off, no Vulkan device with its extensions and features");
        return;
    }
    void *instance = nullptr, *physical = nullptr, *logical = nullptr, *queue = nullptr;
    Uint32 family = 0;
    if (!SDL_GT3R_GetGPUVulkanDevice(device, &instance, &physical, &logical, &family, &queue)) {
        s.reason = "NVIDIA DLSS needs the Vulkan renderer.";
        LOG_INFO("DLSS: off, not on Vulkan (%s)", SDL_GetError());
        return;
    }
    sl::VulkanInfo info;
    info.device = VkDevice(logical);
    info.instance = VkInstance(instance);
    info.physicalDevice = VkPhysicalDevice(physical);
    // SDL makes one queue of the family; Streamline's own (none for DLSS) would start after it.
    info.graphicsQueueFamily = family, info.graphicsQueueIndex = 1;
    info.computeQueueFamily = family, info.computeQueueIndex = 1;
    sl::Result r = s.sl.set_vulkan_info(info);
    if (r != sl::Result::eOk) {
        s.reason = "NVIDIA Streamline did not take the Vulkan device (" + std::to_string(int(r)) + ").";
        LOG_WARN("DLSS: off, slSetVulkanInfo failed (%d)", int(r));
        return;
    }
    sl::AdapterInfo adapter;
    adapter.vkPhysicalDevice = physical;
    r = s.sl.is_supported(sl::kFeatureDLSS, adapter);
    if (r != sl::Result::eOk) {
        s.reason = r == sl::Result::eErrorDriverOutOfDate ? "NVIDIA DLSS needs a newer NVIDIA graphics driver."
                   : r == sl::Result::eErrorOSOutOfDate   ? "NVIDIA DLSS needs a newer Windows."
                                                          : "NVIDIA DLSS needs an NVIDIA RTX graphics card.";
        LOG_INFO("DLSS: off, not supported on this GPU (%d)", int(r));
        return;
    }
    void* f = nullptr;
    if (s.sl.feature_function(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", f) != sl::Result::eOk || !f) return;
    s.sl.optimal_settings = reinterpret_cast<PFun_slDLSSGetOptimalSettings*>(f);
    if (s.sl.feature_function(sl::kFeatureDLSS, "slDLSSSetOptions", f) != sl::Result::eOk || !f) return;
    s.sl.set_options = reinterpret_cast<PFun_slDLSSSetOptions*>(f);
    sl::FeatureVersion v;
    if (s.sl.feature_version(sl::kFeatureDLSS, v) == sl::Result::eOk)
        s.version = "DLSS " + v.versionNGX.toStr() + " (Streamline " + v.versionSL.toStr() + ")";
    s.ready = true;
    s.reason.clear();
    LOG_INFO("DLSS: ready, %s", s.version.c_str());
}

void shutdown() {
    State& s = state();
    if (s.started) {
        if (s.ready) s.sl.free_resources(sl::kFeatureDLSS, sl::ViewportHandle(0));
        s.sl.shutdown();
    }
    if (s.sl.lib) FreeLibrary(s.sl.lib);
    s.sl = {};
    s.started = s.ready = s.have_options = false;
    s.reason = "NVIDIA DLSS has stopped.";
}

bool available() { return state().ready; }
const char* unavailable_reason() { return state().ready ? "" : state().reason.c_str(); }
const char* version() { return state().version.c_str(); }

void render_size(Mode mode, int out_w, int out_h, int& in_w, int& in_h) {
    State& s = state();
    in_w = std::max(1, int(std::lround(float(out_w) * default_share(mode))));
    in_h = std::max(1, int(std::lround(float(out_h) * default_share(mode))));
    if (!s.ready || mode == Mode::Dlaa) return;
    sl::DLSSOptions o;
    o.mode = sl_mode(mode);
    o.outputWidth = uint32_t(out_w), o.outputHeight = uint32_t(out_h);
    sl::DLSSOptimalSettings best;
    if (s.sl.optimal_settings(o, best) == sl::Result::eOk && best.optimalRenderWidth && best.optimalRenderHeight)
        in_w = int(best.optimalRenderWidth), in_h = int(best.optimalRenderHeight);
}

namespace {

// Streamline's matrices are row-major for row vectors (v' = v M): ours (column vectors, M v), transposed.
sl::float4x4 sl_matrix(const Mat4& m) {
    sl::float4x4 r;
    for (int i = 0; i < 4; ++i) r[i] = sl::float4(m.at(0, i), m.at(1, i), m.at(2, i), m.at(3, i));
    return r;
}

sl::Resource sl_resource(const SDL_GT3R_GPUVulkanImage& im) {
    sl::Resource r(sl::ResourceType::eTex2d, reinterpret_cast<void*>(uintptr_t(im.image)),
                   reinterpret_cast<void*>(uintptr_t(im.memory)), reinterpret_cast<void*>(uintptr_t(im.view)), im.layout);
    r.width = im.width, r.height = im.height, r.nativeFormat = im.format;
    r.mipLevels = im.levels, r.arrayLayers = im.layers;
    r.flags = im.flags, r.usage = im.usage;
    return r;
}

} // namespace

bool evaluate(SDL_GPUCommandBuffer* cmd, const Input& in, SDL_GPUTexture* out) {
    State& s = state();
    if (!s.ready || !cmd || !in.color || !in.depth || !in.motion || !out || in.in_w <= 0 || in.out_w <= 0) return false;
    void* vk = SDL_GT3R_GetGPUVulkanCommandBuffer(cmd);
    if (!vk) return false;
    const sl::ViewportHandle viewport(0);

    // The options each frame (Streamline makes DLSS anew only when they change).
    sl::DLSSOptions o;
    o.mode = sl_mode(in.mode);
    o.outputWidth = uint32_t(in.out_w), o.outputHeight = uint32_t(in.out_h);
    o.colorBuffersHDR = sl::Boolean::eTrue;
    o.useAutoExposure = sl::Boolean::eTrue; // (the exposure is applied after: DLSS works out its own)
    if (s.sl.set_options(viewport, o) != sl::Result::eOk) return false;
    if (o.mode != s.mode || in.out_w != s.out_w || in.out_h != s.out_h) {
        LOG_INFO("DLSS: mode %d, %dx%d -> %dx%d", int(o.mode), in.in_w, in.in_h, in.out_w, in.out_h);
        s.mode = o.mode, s.out_w = in.out_w, s.out_h = in.out_h;
    }

    sl::FrameToken* token = nullptr;
    const uint32_t index = s.frame++;
    if (s.sl.frame_token(token, &index) != sl::Result::eOk || !token) return false;

    sl::Constants c;
    c.cameraViewToClip = sl_matrix(in.proj);
    c.clipToCameraView = sl_matrix(inverse(in.proj));
    c.clipToLensClip = sl_matrix(Mat4::identity());
    c.clipToPrevClip = sl_matrix(in.clip_to_prev_clip);
    c.prevClipToClip = sl_matrix(inverse(in.clip_to_prev_clip));
    // DLSS's jitter is where the pixel's sample lies from its centre: the opposite of how far the scene moved.
    c.jitterOffset = sl::float2(-in.jitter_px[0], -in.jitter_px[1]);
    // The motion is this frame's position minus the last one's in UV; DLSS's points back to the last frame.
    c.mvecScale = sl::float2(-1.0f, -1.0f);
    c.cameraPinholeOffset = sl::float2(0.0f, 0.0f);
    const Mat4 to_world = inverse(in.view);
    c.cameraPos = sl::float3(in.eye.x, in.eye.y, in.eye.z);
    c.cameraRight = sl::float3(to_world.at(0, 0), to_world.at(1, 0), to_world.at(2, 0));
    c.cameraUp = sl::float3(to_world.at(0, 1), to_world.at(1, 1), to_world.at(2, 1));
    c.cameraFwd = sl::float3(-to_world.at(0, 2), -to_world.at(1, 2), -to_world.at(2, 2));
    c.cameraNear = in.near_z, c.cameraFar = in.far_z;
    c.cameraFOV = in.fov_y;
    c.cameraAspectRatio = float(in.out_w) / float(in.out_h);
    c.motionVectorsInvalidValue = 0.0f;
    c.depthInverted = sl::Boolean::eTrue;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = in.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.motionVectorsJittered = sl::Boolean::eFalse;
    if (s.sl.set_constants(c, *token, viewport) != sl::Result::eOk) return false;

    // The textures out of SDL's layouts for the evaluation, and back after it (SDL's barriers both ways).
    SDL_GT3R_GPUVulkanImage im[4];
    SDL_GPUTexture* const textures[4] = {in.color, in.depth, in.motion, out};
    int begun = 0;
    for (; begun < 4; ++begun)
        if (!SDL_GT3R_BeginGPUVulkanTextureAccess(cmd, textures[begun], begun == 3, &im[begun])) break;
    bool ok = begun == 4;
    if (ok) {
        sl::Resource color = sl_resource(im[0]), depth = sl_resource(im[1]), motion = sl_resource(im[2]),
                     output = sl_resource(im[3]);
        const sl::Extent in_extent{0, 0, uint32_t(in.in_w), uint32_t(in.in_h)}, out_extent{0, 0, uint32_t(in.out_w), uint32_t(in.out_h)};
        const sl::ResourceTag tags[4] = {
            sl::ResourceTag(&color, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eOnlyValidNow, &in_extent),
            sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &in_extent),
            sl::ResourceTag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &in_extent),
            sl::ResourceTag(&output, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eOnlyValidNow, &out_extent)};
        sl::Result r = s.sl.set_tags(*token, viewport, tags, 4, static_cast<sl::CommandBuffer*>(vk));
        if (r == sl::Result::eOk) {
            const sl::BaseStructure* inputs[] = {&viewport};
            r = s.sl.evaluate(sl::kFeatureDLSS, *token, inputs, 1, static_cast<sl::CommandBuffer*>(vk));
        }
        if (r != sl::Result::eOk) {
            ok = false;
            if (!s.warned) LOG_WARN("DLSS: the evaluation failed (%d)", int(r));
            s.warned = true;
        }
    }
    for (int i = 0; i < begun; ++i) SDL_GT3R_EndGPUVulkanTextureAccess(cmd, textures[i], i == 3);
    return ok;
}

#endif

} // namespace gt3r::render::dlss
