#include "render/dlss.h"
#include "render/frame_gen.h"

#include "base/log.h"

#include <algorithm>
#include <cmath>

#if GT3R_DLSS
#include <windows.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

// (DLSSOptions keeps a deprecated member, which its constructor sets; the Vulkan helpers leave members to zero.)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <sl.h>
#include <sl_dlss.h>
#include <sl_dlss_g.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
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
bool SDL_GT3R_GetGPUVulkanTexture(SDL_GPUDevice* device, SDL_GPUTexture* texture, SDL_GT3R_GPUVulkanImage* image);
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
    PFun_slGetNewFrameToken* frame_token = nullptr;
    PFun_slSetConstants* set_constants = nullptr;
    PFun_slSetTagForFrame* set_tags = nullptr;
    PFun_slEvaluateFeature* evaluate = nullptr;
    PFun_slFreeResources* free_resources = nullptr;
    PFun_slGetFeatureFunction* feature_function = nullptr;
    PFun_slDLSSGetOptimalSettings* optimal_settings = nullptr;
    PFun_slDLSSSetOptions* set_options = nullptr;
    // Frame generation, Reflex and its latency markers (PC Latency).
    PFun_slDLSSGSetOptions* fg_set_options = nullptr;
    PFun_slDLSSGGetState* fg_get_state = nullptr;
    PFun_slReflexSetOptions* reflex_set_options = nullptr;
    PFun_slReflexSleep* reflex_sleep = nullptr;
    PFun_slReflexGetState* reflex_get_state = nullptr;
    PFun_slPCLSetMarker* pcl_marker = nullptr;
};

struct State {
    Streamline sl;
    bool started = false; // slInit succeeded
    bool ready = false;   // the device has DLSS
    bool warned = false;  // an evaluation failed (logged once)
    std::string reason = "NVIDIA DLSS has not started.";
    std::string version;
    bool prepared = false;   // prepare_device checked DLSS's requirements
    SDL_GPUDevice* device = nullptr; // device_created's
    std::string interposer;  // sl.interposer.dll's full path (SDL's Vulkan library)
    uint32_t frame = 0;
    sl::DLSSMode mode = sl::DLSSMode::eOff;
    int out_w = 0, out_h = 0;
    // The frame (frame_gen::begin_frame): one token for DLSS, the markers and the presentation.
    sl::FrameToken* token = nullptr;
    bool frame_begun = false;
    uint32_t token_index = 0;
    uint32_t evaluated = UINT32_MAX; // the token's index DLSS last ran with (its constants and tags set)
    // Frame generation.
    bool fg_ready = false, reflex_ready = false, pcl_ready = false;
    std::string fg_reason = "NVIDIA frame generation needs NVIDIA DLSS.";
    bool fg_wanted = false, fg_on = false;
    // The stats' period (frame_gen::stats).
    uint64_t period_start = 0;
    uint32_t period_rendered = 0, period_shown = 0, period_fg = 0;
    frame_gen::Stats last_stats;
    bool have_stats = false;
};

State& state() {
    static State s;
    return s;
}

// GT3R_DLSS_LOG=1: Streamline's own information in the log too (its verbose level), for diagnosis.
bool verbose_log() {
    const char* v = SDL_getenv("GT3R_DLSS_LOG");
    return v && *v == '1';
}

void sl_log(sl::LogType type, const char* msg) {
    std::string text = msg ? msg : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (type == sl::LogType::eError) LOG_WARN("DLSS (Streamline): %s", text.c_str());
    else if (type == sl::LogType::eWarn || verbose_log()) LOG_INFO("DLSS (Streamline): %s", text.c_str());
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
    s.interposer = dir + "sl.interposer.dll";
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
        !find(sl.lib, sl.feature_version, "slGetFeatureVersion") ||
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
    // DLSS, and frame generation with Reflex and its markers where their plugins are there (a GPU without them is told
    // so after the device is made).
    const sl::Feature features[] = {sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    sl::Preferences pref;
    pref.showConsole = false;
    pref.logLevel = verbose_log() ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    pref.pathsToPlugins = paths;
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = nullptr;
    pref.logMessageCallback = sl_log;
    // Vulkan comes through Streamline's loader (prepare_device). No command buffer state is tracked (SDL binds anew in
    // every pass, so nothing needs restoring after an evaluation); the resources are tagged for each frame. No updates
    // downloaded over the air: the DLL next to the game is the one that runs.
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = 4;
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

bool prepare_device(SDL_PropertiesID) {
    State& s = state();
    if (!s.prepared) {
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
        std::string list;
        for (uint32_t i = 0; i < req.vkNumInstanceExtensions; ++i) list += std::string(list.empty() ? "" : " ") + req.vkInstanceExtensions[i];
        for (uint32_t i = 0; i < req.vkNumDeviceExtensions; ++i) list += std::string(list.empty() ? "" : " ") + req.vkDeviceExtensions[i];
        LOG_INFO("DLSS: Vulkan through Streamline's loader, which adds %s and %u + %u features", list.c_str(),
                 req.vkNumFeatures12, req.vkNumFeatures13);
        s.prepared = true;
    }
    // SDL loads Vulkan from Streamline's interposer, whose vkGetInstanceProcAddr hands out the driver's functions but for
    // the few it wraps: the instance and device creation (DLSS's extensions, features and queues added) and the
    // swapchain's and the presentation's, which Streamline needs to see every frame.
    SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, s.interposer.c_str());
    return true;
}

void device_created(SDL_GPUDevice* device) {
    State& s = state();
    if (!s.started) return;
    if (!device) {
        // (The caller makes the device again from the driver's own loader.)
        SDL_ResetHint(SDL_HINT_VULKAN_LIBRARY);
        s.reason = "This graphics card's Vulkan driver lacks what NVIDIA DLSS needs.";
        LOG_INFO("DLSS: off, no Vulkan device through Streamline");
        return;
    }
    void *instance = nullptr, *physical = nullptr, *logical = nullptr, *queue = nullptr;
    Uint32 family = 0;
    if (!SDL_GT3R_GetGPUVulkanDevice(device, &instance, &physical, &logical, &family, &queue)) {
        s.reason = "NVIDIA DLSS needs the Vulkan renderer.";
        LOG_INFO("DLSS: off, not on Vulkan (%s)", SDL_GetError());
        return;
    }
    sl::Result r;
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
    s.device = device;
    s.reason.clear();
    LOG_INFO("DLSS: ready, %s", s.version.c_str());

    // Reflex and its markers, then frame generation (GeForce RTX 40 and later), which needs them.
    if (s.sl.is_supported(sl::kFeatureReflex, adapter) == sl::Result::eOk &&
        s.sl.feature_function(sl::kFeatureReflex, "slReflexSetOptions", f) == sl::Result::eOk && f) {
        s.sl.reflex_set_options = reinterpret_cast<PFun_slReflexSetOptions*>(f);
        if (s.sl.feature_function(sl::kFeatureReflex, "slReflexSleep", f) == sl::Result::eOk && f)
            s.sl.reflex_sleep = reinterpret_cast<PFun_slReflexSleep*>(f);
        if (s.sl.feature_function(sl::kFeatureReflex, "slReflexGetState", f) == sl::Result::eOk && f)
            s.sl.reflex_get_state = reinterpret_cast<PFun_slReflexGetState*>(f);
        s.reflex_ready = s.sl.reflex_sleep && s.sl.reflex_get_state;
    }
    if (s.sl.is_supported(sl::kFeaturePCL, adapter) == sl::Result::eOk &&
        s.sl.feature_function(sl::kFeaturePCL, "slPCLSetMarker", f) == sl::Result::eOk && f) {
        s.sl.pcl_marker = reinterpret_cast<PFun_slPCLSetMarker*>(f);
        s.pcl_ready = true;
    }
    r = s.sl.is_supported(sl::kFeatureDLSS_G, adapter);
    if (r != sl::Result::eOk) {
        s.fg_reason = r == sl::Result::eErrorOSDisabledHWS
                          ? "NVIDIA frame generation needs Windows' hardware-accelerated GPU scheduling."
                      : r == sl::Result::eErrorDriverOutOfDate ? "NVIDIA frame generation needs a newer NVIDIA graphics driver."
                                                               : "NVIDIA frame generation needs a GeForce RTX 40 series card or later.";
        LOG_INFO("DLSS: no frame generation on this GPU (%d)", int(r));
    } else if (!s.reflex_ready || !s.pcl_ready) {
        s.fg_reason = "NVIDIA frame generation needs NVIDIA Reflex (sl.reflex.dll, sl.pcl.dll, NvLowLatencyVk.dll).";
        LOG_INFO("DLSS: no frame generation without Reflex");
    } else if (s.sl.feature_function(sl::kFeatureDLSS_G, "slDLSSGSetOptions", f) == sl::Result::eOk && f) {
        s.sl.fg_set_options = reinterpret_cast<PFun_slDLSSGSetOptions*>(f);
        if (s.sl.feature_function(sl::kFeatureDLSS_G, "slDLSSGGetState", f) == sl::Result::eOk && f)
            s.sl.fg_get_state = reinterpret_cast<PFun_slDLSSGGetState*>(f);
        s.fg_ready = s.sl.fg_get_state != nullptr;
        if (s.fg_ready) {
            s.fg_reason.clear();
            sl::FeatureVersion g;
            if (s.sl.feature_version(sl::kFeatureDLSS_G, g) == sl::Result::eOk)
                LOG_INFO("DLSS: frame generation ready, DLSS-G %s", g.versionNGX.toStr().c_str());
        }
    }
    if (!s.fg_ready && s.fg_reason.empty()) s.fg_reason = "NVIDIA frame generation did not start.";
}

namespace {

// GT3R_DLSS_TIMING=1: the GPU's time in DLSS (Vulkan timestamps around each evaluation, read a few frames later), its mean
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

bool timing_on(SDL_GPUDevice* device) {
    GpuTiming& g = timing();
    if (g.pool) return true;
    if (g.tried) return false;
    g.tried = true;
    const char* v = SDL_getenv("GT3R_DLSS_TIMING");
    if (!v || *v != '1' || !device) return false;
    void *instance = nullptr, *physical = nullptr, *logical = nullptr;
    if (!SDL_GT3R_GetGPUVulkanDevice(device, &instance, &physical, &logical, nullptr, nullptr)) return false;
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!gipa) return false;
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(VkInstance(instance), "vkGetDeviceProcAddr"));
    const auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(VkInstance(instance), "vkGetPhysicalDeviceProperties"));
    if (!gdpa || !props) return false;
    g.device = VkDevice(logical);
    const auto create = reinterpret_cast<PFN_vkCreateQueryPool>(gdpa(g.device, "vkCreateQueryPool"));
    g.reset = reinterpret_cast<PFN_vkCmdResetQueryPool>(gdpa(g.device, "vkCmdResetQueryPool"));
    g.write = reinterpret_cast<PFN_vkCmdWriteTimestamp>(gdpa(g.device, "vkCmdWriteTimestamp"));
    g.results = reinterpret_cast<PFN_vkGetQueryPoolResults>(gdpa(g.device, "vkGetQueryPoolResults"));
    g.destroy = reinterpret_cast<PFN_vkDestroyQueryPool>(gdpa(g.device, "vkDestroyQueryPool"));
    if (!create || !g.reset || !g.write || !g.results || !g.destroy) return false;
    VkPhysicalDeviceProperties pp{};
    props(VkPhysicalDevice(physical), &pp);
    g.period_ms = double(pp.limits.timestampPeriod) * 1e-6;
    VkQueryPoolCreateInfo qi{};
    qi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = 2 * GpuTiming::kSlots;
    if (create(g.device, &qi, nullptr, &g.pool) != VK_SUCCESS) g.pool = VK_NULL_HANDLE;
    if (g.pool) LOG_INFO("DLSS: timing the GPU's evaluations");
    return g.pool != VK_NULL_HANDLE;
}

// Before the evaluation: the slot's last result (from kSlots frames ago) taken, the slot reset and its first stamp.
void timing_begin(VkCommandBuffer cb) {
    GpuTiming& g = timing();
    const uint32_t k = g.slot;
    if (g.written[k]) {
        uint64_t stamps[2] = {};
        if (g.results(g.device, g.pool, 2 * k, 2, sizeof(stamps), stamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            g.sum += double(stamps[1] - stamps[0]) * g.period_ms, ++g.count;
            if (g.count == 240) {
                LOG_INFO("DLSS: the GPU's time in DLSS, %.2f ms (mean of 240 frames)", g.sum / g.count);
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

} // namespace

void shutdown() {
    State& s = state();
    if (s.started) {
        if (s.ready) s.sl.free_resources(sl::kFeatureDLSS, sl::ViewportHandle(0));
        s.sl.shutdown();
    }
    if (GpuTiming& g = timing(); g.pool) g.destroy(g.device, g.pool, nullptr);
    timing() = {};
    if (s.sl.lib) FreeLibrary(s.sl.lib);
    s.sl = {};
    s.started = s.ready = s.prepared = false;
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
    // GT3R_DLSS_PRESET=<letter>: one of DLSS's models for every mode, for comparisons (otherwise NVIDIA's choice).
    if (const char* p = SDL_getenv("GT3R_DLSS_PRESET"); p && *p >= 'A' && *p <= 'O') {
        const sl::DLSSPreset preset = sl::DLSSPreset(*p - 'A' + 1);
        o.dlaaPreset = o.qualityPreset = o.balancedPreset = o.performancePreset = o.ultraPerformancePreset = preset;
    }
    if (const sl::Result r = s.sl.set_options(viewport, o); r != sl::Result::eOk) {
        if (!s.warned) LOG_WARN("DLSS: its options were refused (%d)", int(r));
        s.warned = true;
        return false;
    }
    if (o.mode != s.mode || in.out_w != s.out_w || in.out_h != s.out_h) {
        LOG_INFO("DLSS: mode %d, %dx%d -> %dx%d", int(o.mode), in.in_w, in.in_h, in.out_w, in.out_h);
        s.mode = o.mode, s.out_w = in.out_w, s.out_h = in.out_h;
    }

    // The frame's token (frame_gen::begin_frame), or one of DLSS's own where the game does not mark its frames.
    sl::FrameToken* token = s.frame_begun ? s.token : nullptr;
    uint32_t index = s.token_index;
    if (!token) {
        index = s.frame++;
        if (s.sl.frame_token(token, &index) != sl::Result::eOk || !token) return false;
    }

    sl::Constants c;
    c.cameraViewToClip = sl_matrix(in.proj);
    c.clipToCameraView = sl_matrix(inverse(in.proj));
    c.clipToLensClip = sl_matrix(Mat4::identity());
    c.clipToPrevClip = sl_matrix(in.clip_to_prev_clip);
    c.prevClipToClip = sl_matrix(inverse(in.clip_to_prev_clip));
    // DLSS's jitter: how far the scene was moved in its own pixels (the sign found by comparing the four: the others
    // leave the picture soft one frame and jagged the next).
    c.jitterOffset = sl::float2(in.jitter_px[0], in.jitter_px[1]);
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
    if (s.evaluated != index) {
        if (const sl::Result r = s.sl.set_constants(c, *token, viewport); r != sl::Result::eOk) {
            if (!s.warned) LOG_WARN("DLSS: the camera was refused (%d)", int(r));
            s.warned = true;
            return false;
        }
    }
    s.evaluated = index;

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
            const bool timed = timing_on(s.device);
            if (timed) timing_begin(VkCommandBuffer(vk));
            const sl::BaseStructure* inputs[] = {&viewport};
            r = s.sl.evaluate(sl::kFeatureDLSS, *token, inputs, 1, static_cast<sl::CommandBuffer*>(vk));
            if (timed) timing_end(VkCommandBuffer(vk));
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

namespace gt3r::render::frame_gen {

namespace {
bool g_wanted = false; // the player's choice (set_wanted)
} // namespace

void set_wanted(bool on) { g_wanted = on; }
bool wanted() { return g_wanted; }

#if !GT3R_DLSS

bool available() { return false; }
const char* unavailable_reason() { return "This build of the game has no NVIDIA DLSS."; }
const char* unavailable_tag() { return "not in this build"; }
void begin_frame() {}
void marker(Marker) {}
void present(SDL_GPUTexture*, SDL_GPUTexture*, int, int, const SDL_Rect*) {}
bool stats(Stats&) { return false; }

#else

bool available() { return dlss::state().ready && dlss::state().fg_ready; }

const char* unavailable_reason() {
    const dlss::State& s = dlss::state();
    if (!s.ready) return s.reason.c_str();
    return s.fg_ready ? "" : s.fg_reason.c_str();
}

const char* unavailable_tag() {
    const dlss::State& s = dlss::state();
    if (!s.ready) return dlss::unavailable_tag();
    if (s.fg_ready) return "";
    if (s.fg_reason.find("RTX 40") != std::string::npos) return "needs an RTX 40 or later";
    if (s.fg_reason.find("scheduling") != std::string::npos) return "needs GPU scheduling on";
    if (s.fg_reason.find("driver") != std::string::npos) return "needs a newer driver";
    if (s.fg_reason.find("Reflex") != std::string::npos) return "Reflex files missing";
    return "unavailable";
}

namespace {

sl::PCLMarker pcl(Marker m) {
    switch (m) {
    case Marker::SimulationEnd: return sl::PCLMarker::eSimulationEnd;
    case Marker::RenderSubmitStart: return sl::PCLMarker::eRenderSubmitStart;
    case Marker::RenderSubmitEnd: return sl::PCLMarker::eRenderSubmitEnd;
    case Marker::PresentStart: return sl::PCLMarker::ePresentStart;
    case Marker::PresentEnd: return sl::PCLMarker::ePresentEnd;
    }
    return sl::PCLMarker::eSimulationEnd;
}

// GT3R_DLSS_STATS=1: frame_gen::stats logged each period.
bool log_stats() {
    const char* v = SDL_getenv("GT3R_DLSS_STATS");
    return v && *v == '1';
}

// After each presentation: the pictures shown (Streamline's count while it generates), and every two seconds the
// period's rates and Reflex's latency.
void count_presentation(dlss::State& s) {
    const uint64_t now = SDL_GetTicksNS();
    if (!s.period_start) s.period_start = now;
    ++s.period_rendered;
    uint32_t shown = 1;
    if (s.fg_on) {
        sl::DLSSGState st;
        if (s.sl.fg_get_state(sl::ViewportHandle(0), st, nullptr) == sl::Result::eOk) {
            shown = st.numFramesActuallyPresented;
            if (st.status != sl::DLSSGStatus::eOk) {
                static uint32_t warned = 0;
                if (uint32_t(st.status) != warned) LOG_WARN("DLSS: frame generation's status %u", uint32_t(st.status));
                warned = uint32_t(st.status);
            }
        }
        ++s.period_fg;
    }
    s.period_shown += shown;
    const double seconds = double(now - s.period_start) / 1e9;
    if (seconds < 2.0) return;
    frame_gen::Stats st;
    st.shown_per_second = s.period_shown / seconds;
    st.rendered_per_second = s.period_rendered / seconds;
    st.on = s.period_fg * 2 > s.period_rendered;
    sl::ReflexState rs;
    double sum = 0;
    int n = 0;
    if (s.reflex_ready && s.sl.reflex_get_state(rs) == sl::Result::eOk && rs.latencyReportAvailable)
        for (const sl::ReflexReport& r : rs.frameReport)
            if (r.simStartTime && r.gpuRenderEndTime > r.simStartTime) sum += double(r.gpuRenderEndTime - r.simStartTime) / 1e3, ++n;
    st.latency_ms = n ? sum / n : 0.0;
    s.last_stats = st, s.have_stats = true;
    if (log_stats())
        LOG_INFO("DLSS: %.1f pictures a second shown, %.1f rendered, frame generation %s, latency %.2f ms (Reflex, %d frames)",
                 st.shown_per_second, st.rendered_per_second, st.on ? "on" : "off", st.latency_ms, n);
    s.period_start = now, s.period_rendered = s.period_shown = s.period_fg = 0;
}

void set_frame_gen(dlss::State& s, bool on) {
    if (on == s.fg_on) return;
    sl::DLSSGOptions o;
    o.mode = on ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
    o.numFramesToGenerate = 1;
    if (s.sl.fg_set_options(sl::ViewportHandle(0), o) != sl::Result::eOk) {
        LOG_WARN("DLSS: frame generation would not turn %s", on ? "on" : "off");
        return;
    }
    // Reflex's low latency goes with frame generation (Streamline needs it); its sleep and markers run always.
    sl::ReflexOptions ro;
    ro.mode = on ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
    s.sl.reflex_set_options(ro);
    if (!on) {
        // No inputs left behind for a presentation without them.
        const sl::Extent none{};
        const sl::ResourceTag tags[3] = {
            sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &none),
            sl::ResourceTag(nullptr, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent, &none),
            sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &none)};
        if (s.token) s.sl.set_tags(*s.token, sl::ViewportHandle(0), tags, 3, nullptr);
    }
    s.fg_on = on;
    LOG_INFO("DLSS: frame generation %s", on ? "on" : "off");
}

} // namespace

void begin_frame() {
    dlss::State& s = dlss::state();
    s.frame_begun = false;
    if (!s.ready) return;
    uint32_t index = s.frame++;
    if (s.sl.frame_token(s.token, &index) != sl::Result::eOk || !s.token) return;
    s.token_index = index;
    s.frame_begun = true;
    if (s.reflex_ready) s.sl.reflex_sleep(*s.token);
    if (s.pcl_ready) s.sl.pcl_marker(sl::PCLMarker::eSimulationStart, *s.token);
}

void marker(Marker m) {
    dlss::State& s = dlss::state();
    if (!s.frame_begun) return;
    if (s.pcl_ready) s.sl.pcl_marker(pcl(m), *s.token);
    if (m == Marker::PresentEnd) {
        count_presentation(s);
        s.frame_begun = false;
    }
}

void present(SDL_GPUTexture* hudless, SDL_GPUTexture* ui, int w, int h, const SDL_Rect* scene) {
    dlss::State& s = dlss::state();
    if (!s.fg_ready || !s.frame_begun) return;
    // Generated only from a frame whose race picture DLSS has just made (its depth, motion and camera are this frame's).
    const bool on = g_wanted && scene && s.evaluated == s.token_index && hudless && ui;
    if (on != s.fg_on && SDL_getenv("GT3R_DLSS_LOG")) LOG_INFO("DLSS: frame %u: scene %d, DLSS this frame %d", s.token_index, scene ? 1 : 0, s.evaluated == s.token_index ? 1 : 0);
    set_frame_gen(s, on);
    if (!on) return;
    SDL_GT3R_GPUVulkanImage hi, ui_image;
    if (!SDL_GT3R_GetGPUVulkanTexture(s.device, hudless, &hi) || !SDL_GT3R_GetGPUVulkanTexture(s.device, ui, &ui_image)) return;
    sl::Resource hr = dlss::sl_resource(hi), ur = dlss::sl_resource(ui_image);
    const sl::Extent area{uint32_t(scene->y), uint32_t(scene->x), uint32_t(scene->w), uint32_t(scene->h)};
    (void)w, (void)h;
    const sl::ResourceTag tags[3] = {
        sl::ResourceTag(&hr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &area),
        sl::ResourceTag(&ur, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent, &area),
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &area)};
    const sl::Result r = s.sl.set_tags(*s.token, sl::ViewportHandle(0), tags, 3, nullptr);
    if (r != sl::Result::eOk) {
        static bool warned = false;
        if (!warned) LOG_WARN("DLSS: frame generation's inputs were refused (%d)", int(r));
        warned = true;
    }
}

bool stats(Stats& out) {
    const dlss::State& s = dlss::state();
    if (!s.have_stats) return false;
    out = s.last_stats;
    return true;
}

#endif

} // namespace gt3r::render::frame_gen
