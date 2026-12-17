#include "render/gpu_timing.h"

#include "base/log.h"

#if GT3R_GPU_TIMING
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// SDL's Vulkan objects (cmake/patches/sdl-gt3r-vulkan-interop.patch).
extern "C" {
bool SDL_GT3R_GetGPUVulkanDevice(SDL_GPUDevice* device, void** instance, void** physical_device, void** logical_device,
                                 Uint32* queue_family_index, void** queue);
void* SDL_GT3R_GetGPUVulkanCommandBuffer(SDL_GPUCommandBuffer* command_buffer);
}

namespace gt3r::render::gpu_timing {

namespace {

constexpr uint32_t kSlots = 6;   // frames whose stamps are kept (more than SDL's frames in flight)
constexpr uint32_t kMarks = 47;  // marks a frame, after its first stamp
constexpr uint32_t kPerSlot = kMarks + 1;
constexpr int kLabels = 64;      // labels over the run

struct Timing {
    VkDevice device = VK_NULL_HANDLE;
    VkQueryPool pool = VK_NULL_HANDLE;
    PFN_vkCmdResetQueryPool reset = nullptr;
    PFN_vkCmdWriteTimestamp write = nullptr;
    PFN_vkGetQueryPoolResults results = nullptr;
    PFN_vkDestroyQueryPool destroy = nullptr;
    double period_ms = 0.0;
    uint64_t valid_mask = ~0ull; // the stamps' valid bits
    bool tried = false, ok = false;
    // Each slot's marks: their labels and count, written once the frame's commands are recorded.
    const char* slot_labels[kSlots][kMarks] = {};
    uint32_t slot_count[kSlots] = {};
    bool slot_used[kSlots] = {};
    uint32_t slot = 0;   // this frame's slot
    bool open = false;   // a frame begun
    // The means: per label, and the frame's span (first to last stamp) and period (first stamp to the next frame's).
    const char* labels[kLabels] = {};
    double sums[kLabels] = {};
    int nlabels = 0;
    double span_sum = 0.0, period_sum = 0.0;
    int frames = 0, periods = 0, every = 300;
    uint64_t last_first = 0;
    bool have_last_first = false;
};

Timing& timing() {
    static Timing t;
    return t;
}

int label_index(Timing& g, const char* label) {
    for (int i = 0; i < g.nlabels; ++i)
        if (g.labels[i] == label || std::strcmp(g.labels[i], label) == 0) return i;
    if (g.nlabels == kLabels) return -1;
    g.labels[g.nlabels] = label;
    return g.nlabels++;
}

// The slot's stamps added to the means (when the GPU has written them all), then logged every `every` frames.
void collect(Timing& g, uint32_t k) {
    if (!g.slot_used[k]) return;
    g.slot_used[k] = false;
    const uint32_t n = g.slot_count[k] + 1;
    uint64_t stamps[kPerSlot] = {};
    if (g.results(g.device, g.pool, k * kPerSlot, n, sizeof(stamps), stamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        g.have_last_first = false;
        return;
    }
    const auto ms = [&](uint64_t a, uint64_t b) { return double((b - a) & g.valid_mask) * g.period_ms; };
    for (uint32_t i = 1; i < n; ++i)
        if (const int li = label_index(g, g.slot_labels[k][i - 1]); li >= 0) g.sums[li] += ms(stamps[i - 1], stamps[i]);
    g.span_sum += ms(stamps[0], stamps[n - 1]);
    if (g.have_last_first) g.period_sum += ms(g.last_first, stamps[0]), ++g.periods;
    g.last_first = stamps[0], g.have_last_first = true;
    if (++g.frames < g.every) return;
    std::string line;
    char buf[96];
    for (int i = 0; i < g.nlabels; ++i) {
        std::snprintf(buf, sizeof(buf), "%s%s %.2f", i ? ", " : "", g.labels[i], g.sums[i] / g.frames);
        line += buf;
        g.sums[i] = 0.0;
    }
    LOG_INFO("GPU timing (ms, mean of %d frames): %s; marked %.2f, frame to frame %.2f", g.frames, line.c_str(),
             g.span_sum / g.frames, g.periods ? g.period_sum / g.periods : 0.0);
    g.span_sum = g.period_sum = 0.0, g.frames = g.periods = 0;
}

} // namespace

bool on(SDL_GPUDevice* device) {
    Timing& g = timing();
    if (g.tried) return g.ok;
    if (!device) return false;
    g.tried = true;
    const char* v = SDL_getenv("GT3R_GPU_TIMING");
    if (!v || *v != '1') return false;
    if (const char* e = SDL_getenv("GT3R_GPU_TIMING_FRAMES"); e && std::atoi(e) > 0) g.every = std::atoi(e);
    void *instance = nullptr, *physical = nullptr, *logical = nullptr;
    if (!SDL_GT3R_GetGPUVulkanDevice(device, &instance, &physical, &logical, nullptr, nullptr)) {
        LOG_WARN("GPU timing: not a Vulkan device");
        return false;
    }
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!gipa) return false;
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(VkInstance(instance), "vkGetDeviceProcAddr"));
    const auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(VkInstance(instance), "vkGetPhysicalDeviceProperties"));
    const auto qprops = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(VkInstance(instance), "vkGetPhysicalDeviceQueueFamilyProperties"));
    if (!gdpa || !props || !qprops) return false;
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
    // (The graphics queue's valid bits: SDL's queue is its first family with graphics.)
    uint32_t nq = 0;
    qprops(VkPhysicalDevice(physical), &nq, nullptr);
    VkQueueFamilyProperties qf[16]{};
    nq = std::min<uint32_t>(nq, 16);
    qprops(VkPhysicalDevice(physical), &nq, qf);
    for (uint32_t i = 0; i < nq; ++i)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            const uint32_t bits = qf[i].timestampValidBits;
            if (bits == 0) {
                LOG_WARN("GPU timing: the queue has no timestamps");
                return false;
            }
            g.valid_mask = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
            break;
        }
    VkQueryPoolCreateInfo qi{};
    qi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = kSlots * kPerSlot;
    if (create(g.device, &qi, nullptr, &g.pool) != VK_SUCCESS) g.pool = VK_NULL_HANDLE;
    g.ok = g.pool != VK_NULL_HANDLE;
    if (g.ok) LOG_INFO("GPU timing: on (%s, a tick %.3f ns), the means every %d frames", pp.deviceName, pp.limits.timestampPeriod, g.every);
    return g.ok;
}

void begin_frame(SDL_GPUDevice* device, SDL_GPUCommandBuffer* cmd) {
    if (!on(device) || !cmd) return;
    Timing& g = timing();
    auto* vk = static_cast<VkCommandBuffer>(SDL_GT3R_GetGPUVulkanCommandBuffer(cmd));
    if (!vk) return;
    if (g.open) g.slot_used[g.slot] = true, g.slot = (g.slot + 1) % kSlots;
    collect(g, g.slot);
    g.slot_count[g.slot] = 0;
    g.reset(vk, g.pool, g.slot * kPerSlot, kPerSlot);
    g.write(vk, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.pool, g.slot * kPerSlot);
    g.open = true;
}

void mark(SDL_GPUCommandBuffer* cmd, const char* label) {
    Timing& g = timing();
    if (!g.ok || !g.open || !cmd || g.slot_count[g.slot] >= kMarks) return;
    auto* vk = static_cast<VkCommandBuffer>(SDL_GT3R_GetGPUVulkanCommandBuffer(cmd));
    if (!vk) return;
    const uint32_t i = g.slot_count[g.slot]++;
    g.slot_labels[g.slot][i] = label;
    g.write(vk, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.pool, g.slot * kPerSlot + 1 + i);
}

void shutdown() {
    Timing& g = timing();
    if (g.pool) g.destroy(g.device, g.pool, nullptr);
    g = Timing{};
}

} // namespace gt3r::render::gpu_timing

#else

#include <SDL3/SDL_stdinc.h>

namespace gt3r::render::gpu_timing {
bool on(SDL_GPUDevice*) {
    static bool told = false;
    if (!told && SDL_getenv("GT3R_GPU_TIMING")) told = true, LOG_WARN("GPU timing: not in this build (SDL without its Vulkan interop)");
    return false;
}
void begin_frame(SDL_GPUDevice*, SDL_GPUCommandBuffer*) {}
void mark(SDL_GPUCommandBuffer*, const char*) {}
void shutdown() {}
} // namespace gt3r::render::gpu_timing

#endif
