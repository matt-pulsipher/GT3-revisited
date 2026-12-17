#include "render/rt_hw.h"

#include "base/log.h"
#include "render/rt_bvh.h"

#include <SDL3/SDL_timer.h>

#if GT3R_VULKAN_EXT
#include <SDL3/SDL_loadso.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <functional>
#include <unordered_map>
#include <vector>

// SDL's Vulkan objects and its ray query switch (cmake/patches/sdl-gt3r-vulkan-interop.patch, sdl-gt3r-ray-query.patch).
extern "C" {
bool SDL_GT3R_GetGPUVulkanDevice(SDL_GPUDevice* device, void** instance, void** physical_device, void** logical_device,
                                 Uint32* queue_family_index, void** queue);
void* SDL_GT3R_GetGPUVulkanCommandBuffer(SDL_GPUCommandBuffer* command_buffer);
bool SDL_GT3R_GPUVulkanHasRayQuery(SDL_GPUDevice* device);
}
#endif

namespace gt3r::render::rt_hw {

namespace {
bool g_device = false;  // the device has ray queries
bool g_enabled = true;  // GT3R_RT_HW=0 turns it off
const char* g_why = "not in this build";
} // namespace

bool built() {
#if GT3R_VULKAN_EXT
    return true;
#else
    return false;
#endif
}

bool available() { return g_device && g_enabled; }
void set_enabled(bool on) { g_enabled = on; }
const char* describe() { return g_device ? (g_enabled ? "the GPU's ray tracing hardware" : "off (GT3R_RT_HW=0)") : g_why; }

#if !GT3R_VULKAN_EXT

void prepare_device(SDL_PropertiesID) {}
void device_created(SDL_GPUDevice*) {}
struct Scene::Impl {};
Scene::Scene(SDL_GPUDevice* device) : device_(device) {}
Scene::~Scene() = default;
bool Scene::update(SDL_GPUCommandBuffer*, const RtScene&) { return false; }

#else

namespace {
SDL_GPUVulkanOptions g_options{};
} // namespace

void prepare_device(SDL_PropertiesID props) {
    // Every platform with Vulkan, phones and tablets too (an Adreno 7xx or 8xx, an Immortalis): SDL turns ray queries on
    // only where the device has them, and a device that cannot be made with these options is made without them.
    SDL_SetBooleanProperty(props, "SDL.gpu.device.create.gt3r.ray_query", true);
    // Ray queries need Vulkan 1.2: asked for here unless the options already ask for a version (DLSS asks for 1.3).
    if (!SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, nullptr)) {
        g_options = {};
        g_options.vulkan_api_version = VK_API_VERSION_1_2;
        SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, &g_options);
    }
}

void device_created(SDL_GPUDevice* device) {
    g_device = false;
    if (!device) return;
    if (std::strcmp(SDL_GetGPUDeviceDriver(device), "vulkan") != 0) {
        g_why = "needs Vulkan";
        return;
    }
    g_device = SDL_GT3R_GPUVulkanHasRayQuery(device);
    if (!g_device) g_why = "this GPU has no ray queries";
    // GT3R_RT_HW=0: the compute traversal even so (to compare the two).
    if (const char* e = SDL_getenv("GT3R_RT_HW"); e && *e == '0') g_enabled = false;
    LOG_INFO("Ray tracing: %s", !g_device ? g_why
                                : g_enabled ? "on the GPU's ray tracing hardware (Vulkan ray queries)"
                                            : "in compute shaders (GT3R_RT_HW=0; the GPU has ray queries)");
}

namespace {

// Device addresses and sizes as the build needs them.
constexpr VkDeviceSize kAsAlign = 256;
constexpr uint32_t kRing = 4; // the frames whose top-level structure may still be read

VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

struct Fn {
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties = nullptr;
    PFN_vkGetPhysicalDeviceProperties2 get_properties2 = nullptr;
    PFN_vkCreateBuffer create_buffer = nullptr;
    PFN_vkDestroyBuffer destroy_buffer = nullptr;
    PFN_vkGetBufferMemoryRequirements memory_requirements = nullptr;
    PFN_vkAllocateMemory allocate_memory = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkBindBufferMemory bind_buffer_memory = nullptr;
    PFN_vkMapMemory map_memory = nullptr;
    PFN_vkGetBufferDeviceAddress buffer_address = nullptr;
    PFN_vkCreateAccelerationStructureKHR create_as = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroy_as = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR build_sizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmd_build = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR as_address = nullptr;
    PFN_vkCmdPipelineBarrier cmd_barrier = nullptr;
};

struct Buf {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
};

} // namespace

struct Scene::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    Fn fn;
    VkPhysicalDeviceMemoryProperties memory{};
    VkDeviceSize scratch_align = 256;
    SDL_SharedObject* loader = nullptr; // (opened only when SDL's video driver hands no entry point over)
    bool ok = false;
    bool warned = false;
    bool logged = false;
    size_t logged_blas = 0;

    // The BLAS pool's triangles (three positions each) and the bottom-level structures by their sub-BLAS's root node (not
    // by first triangle: a model's whole BLAS and its first node's start at the same triangle with other counts).
    struct Blas {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        VkDeviceAddress address = 0;
    };
    uint32_t pool_version = ~0u;
    Buf vertices;
    std::unordered_map<uint32_t, Blas> blas;
    std::vector<Buf> blas_memory; // a buffer for each batch of builds

    struct Frame {
        Buf instances, storage, scratch;
        VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
        VkDeviceAddress address = 0;
        uint32_t capacity = 0;
    };
    Frame frames[kRing];
    uint32_t frame = 0;
    uint64_t frame_count = 0;

    // What a later frame frees, once no frame in flight can read it.
    std::deque<std::pair<uint64_t, std::function<void()>>> retired;

    std::vector<VkAccelerationStructureInstanceKHR> instances;

    template <class F>
    bool load(F& f, PFN_vkGetDeviceProcAddr gdpa, const char* name) {
        f = reinterpret_cast<F>(gdpa(device, name));
        return f != nullptr;
    }

    explicit Impl(SDL_GPUDevice* sdl_device) {
        void *instance = nullptr, *phys = nullptr, *dev = nullptr;
        Uint32 family = 0;
        void* queue = nullptr;
        if (!available() || !SDL_GT3R_GetGPUVulkanDevice(sdl_device, &instance, &phys, &dev, &family, &queue)) return;
        device = static_cast<VkDevice>(dev);
        physical = static_cast<VkPhysicalDevice>(phys);
        // (SDL's video driver hands its loader's entry point over; without a window, as with --headless, it may not, so
        // the loader is opened here too: SDL_GPU's device came from the same one.)
        auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
        if (!gipa) {
#if defined(_WIN32)
            const char* loader_name = "vulkan-1.dll";
#elif defined(__APPLE__)
            const char* loader_name = "libvulkan.1.dylib";
#else
            const char* loader_name = "libvulkan.so.1";
#endif
            loader = SDL_LoadObject(loader_name);
            if (loader) gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_LoadFunction(loader, "vkGetInstanceProcAddr"));
        }
        if (!gipa) {
            LOG_WARN("Ray tracing hardware: no Vulkan loader entry point; the compute traversal traces instead");
            return;
        }
        const auto vk_instance = static_cast<VkInstance>(instance);
        const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(vk_instance, "vkGetDeviceProcAddr"));
        fn.get_memory_properties =
            reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(vk_instance, "vkGetPhysicalDeviceMemoryProperties"));
        fn.get_properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(vk_instance, "vkGetPhysicalDeviceProperties2"));
        if (!gdpa || !fn.get_memory_properties || !fn.get_properties2) return;
        ok = load(fn.create_buffer, gdpa, "vkCreateBuffer") && load(fn.destroy_buffer, gdpa, "vkDestroyBuffer") &&
             load(fn.memory_requirements, gdpa, "vkGetBufferMemoryRequirements") &&
             load(fn.allocate_memory, gdpa, "vkAllocateMemory") && load(fn.free_memory, gdpa, "vkFreeMemory") &&
             load(fn.bind_buffer_memory, gdpa, "vkBindBufferMemory") && load(fn.map_memory, gdpa, "vkMapMemory") &&
             load(fn.buffer_address, gdpa, "vkGetBufferDeviceAddress") &&
             load(fn.create_as, gdpa, "vkCreateAccelerationStructureKHR") &&
             load(fn.destroy_as, gdpa, "vkDestroyAccelerationStructureKHR") &&
             load(fn.build_sizes, gdpa, "vkGetAccelerationStructureBuildSizesKHR") &&
             load(fn.cmd_build, gdpa, "vkCmdBuildAccelerationStructuresKHR") &&
             load(fn.as_address, gdpa, "vkGetAccelerationStructureDeviceAddressKHR") &&
             load(fn.cmd_barrier, gdpa, "vkCmdPipelineBarrier");
        if (!ok) {
            LOG_WARN("Ray tracing hardware: Vulkan functions missing; the compute traversal traces instead");
            return;
        }
        fn.get_memory_properties(physical, &memory);
        VkPhysicalDeviceAccelerationStructurePropertiesKHR as_props{};
        as_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props.pNext = &as_props;
        fn.get_properties2(physical, &props);
        scratch_align = std::max<VkDeviceSize>(as_props.minAccelerationStructureScratchOffsetAlignment, 1);
    }

    ~Impl() {
        // (the caller waited for the GPU: CinemaPass's release)
        for (auto& r : retired) r.second();
        retired.clear();
        if (ok) {
            drop_pool(false);
            for (Frame& f : frames) {
                if (f.tlas) fn.destroy_as(device, f.tlas, nullptr);
                free(f.instances), free(f.storage), free(f.scratch);
            }
        }
        if (loader) SDL_UnloadObject(loader);
    }

    int memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) return int(i);
        return -1;
    }

    bool make(Buf& b, VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
        b = {};
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = std::max<VkDeviceSize>(size, 16);
        bi.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (fn.create_buffer(device, &bi, nullptr, &b.buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        fn.memory_requirements(device, b.buffer, &req);
        int type = memory_type(req.memoryTypeBits, host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                                                         : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0 && host) type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (type < 0) {
            free(b);
            return false;
        }
        VkMemoryAllocateFlagsInfo flags{};
        flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.pNext = &flags;
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = uint32_t(type);
        if (fn.allocate_memory(device, &ai, nullptr, &b.memory) != VK_SUCCESS ||
            fn.bind_buffer_memory(device, b.buffer, b.memory, 0) != VK_SUCCESS ||
            (host && fn.map_memory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped) != VK_SUCCESS)) {
            free(b);
            return false;
        }
        VkBufferDeviceAddressInfo addr{};
        addr.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        addr.buffer = b.buffer;
        b.address = fn.buffer_address(device, &addr);
        b.size = bi.size;
        return true;
    }

    void free(Buf& b) {
        if (b.buffer) fn.destroy_buffer(device, b.buffer, nullptr);
        if (b.memory) fn.free_memory(device, b.memory, nullptr); // (unmaps it)
        b = {};
    }

    // Frees `what` once the frames in flight are done with it.
    void retire(std::function<void()> what) { retired.emplace_back(frame_count, std::move(what)); }

    void drop_pool(bool later) {
        std::vector<VkAccelerationStructureKHR> old;
        for (auto& [k, b] : blas) old.push_back(b.as);
        blas.clear();
        std::vector<Buf> mem = std::move(blas_memory);
        blas_memory.clear();
        Buf v = vertices;
        vertices = {};
        auto drop = [this, old = std::move(old), mem = std::move(mem), v]() mutable {
            for (VkAccelerationStructureKHR a : old) fn.destroy_as(device, a, nullptr);
            for (Buf& b : mem) free(b);
            free(v);
        };
        if (later) retire(std::move(drop));
        else drop();
    }

    // The triangles a sub-BLAS's leaves reach, from its root node: [lo, hi) after its first triangle.
    static bool leaf_range(std::span<const RtGpuNode> nodes, uint32_t root, uint32_t& lo, uint32_t& hi) {
        lo = ~0u, hi = 0;
        uint32_t stack[64];
        int sp = 0;
        uint32_t cur = 0;
        for (;;) {
            if (size_t(root) + cur >= nodes.size()) return false;
            const RtGpuNode& n = nodes[root + cur];
            if (n.count > 0) {
                lo = std::min(lo, n.left_or_first), hi = std::max(hi, n.left_or_first + n.count);
                if (sp == 0) break;
                cur = stack[--sp];
            } else {
                if (sp >= 63) return false;
                stack[sp++] = n.left_or_first + 1;
                cur = n.left_or_first;
            }
        }
        return lo != ~0u;
    }

    // A sub-BLAS to build: its root node (the key), first triangle and count.
    struct Sub {
        uint32_t node, first, count;
    };
    // Builds the bottom-level structures of `keys` into cmd.
    bool build_blas(VkCommandBuffer cmd, const std::vector<Sub>& keys) {
        const size_t n = keys.size();
        std::vector<VkAccelerationStructureGeometryKHR> geo(n);
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> info(n);
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> range(n);
        std::vector<VkAccelerationStructureBuildSizesInfoKHR> sizes(n);
        VkDeviceSize storage_total = 0, scratch_total = 0;
        std::vector<VkDeviceSize> storage_at(n), scratch_at(n);
        for (size_t i = 0; i < n; ++i) {
            auto& g = geo[i];
            g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            auto& t = g.geometry.triangles;
            t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            t.vertexData.deviceAddress = vertices.address + VkDeviceAddress(keys[i].first) * 36u;
            t.vertexStride = 12;
            t.maxVertex = keys[i].count * 3u - 1u;
            t.indexType = VK_INDEX_TYPE_NONE_KHR;
            auto& b = info[i];
            b.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            b.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            b.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            b.geometryCount = 1;
            b.pGeometries = &geo[i];
            sizes[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
            const uint32_t prims = keys[i].count;
            fn.build_sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b, &prims, &sizes[i]);
            storage_at[i] = storage_total;
            storage_total += align_up(sizes[i].accelerationStructureSize, kAsAlign);
            scratch_at[i] = scratch_total;
            scratch_total += align_up(sizes[i].buildScratchSize, scratch_align);
            range[i].primitiveCount = prims;
        }
        Buf storage, scratch;
        if (!make(storage, storage_total, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false) ||
            !make(scratch, scratch_total + scratch_align, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)) {
            free(storage);
            return false;
        }
        const VkDeviceAddress scratch_base = align_up(scratch.address, scratch_align);
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges(n);
        for (size_t i = 0; i < n; ++i) {
            VkAccelerationStructureCreateInfoKHR ci{};
            ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
            ci.buffer = storage.buffer;
            ci.offset = storage_at[i];
            ci.size = sizes[i].accelerationStructureSize;
            ci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            Blas made;
            if (fn.create_as(device, &ci, nullptr, &made.as) != VK_SUCCESS) {
                // (the ones made so far stay in `blas`, their memory in blas_memory below)
                blas_memory.push_back(storage);
                retire([this, scratch]() mutable { free(scratch); });
                return false;
            }
            VkAccelerationStructureDeviceAddressInfoKHR ai{};
            ai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
            ai.accelerationStructure = made.as;
            made.address = fn.as_address(device, &ai);
            blas[keys[i].node] = made;
            info[i].dstAccelerationStructure = made.as;
            info[i].scratchData.deviceAddress = scratch_base + scratch_at[i];
            ranges[i] = &range[i];
        }
        fn.cmd_build(cmd, uint32_t(n), info.data(), ranges.data());
        blas_memory.push_back(storage);
        retire([this, scratch]() mutable { free(scratch); });
        return true;
    }
};

Scene::Scene(SDL_GPUDevice* device) : impl_(std::make_unique<Impl>(device)), device_(device) {}
Scene::~Scene() {
    // (its structures may still be read by frames in flight)
    if (impl_ && impl_->ok && device_) SDL_WaitForGPUIdle(device_);
}

bool Scene::update(SDL_GPUCommandBuffer* cmd, const RtScene& scene) {
    Impl& m = *impl_;
    if (!m.ok || !available() || !scene.valid()) return false;
    const uint64_t t0 = SDL_GetTicksNS();
    ++m.frame_count;
    while (!m.retired.empty() && m.frame_count - m.retired.front().first > kRing + 1) {
        m.retired.front().second();
        m.retired.pop_front();
    }
    auto* vk_cmd = static_cast<VkCommandBuffer>(SDL_GT3R_GetGPUVulkanCommandBuffer(cmd));
    if (!vk_cmd) return false;

    const std::span<const RtGpuTri> tris = scene.blas_tris();
    const std::span<const RtGpuNode> blas_nodes = scene.blas_nodes();
    const std::span<const RtGpuInstance> insts = scene.tlas_instances();
    const std::span<const RtGpuNode> tlas_nodes = scene.tlas_nodes();
    if (tris.empty() || insts.empty()) return false;

    // A new BLAS pool: its triangles' positions, and no bottom-level structures yet.
    if (scene.pool_version() != m.pool_version || !m.vertices.buffer) {
        m.drop_pool(true);
        m.pool_version = scene.pool_version();
        if (!m.make(m.vertices, VkDeviceSize(tris.size()) * 36u,
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true)) {
            return false;
        }
        auto* p = static_cast<float*>(m.vertices.mapped);
        for (const RtGpuTri& t : tris) {
            const float v[9] = {t.v0[0], t.v0[1], t.v0[2], t.v0[0] + t.e1[0], t.v0[1] + t.e1[1], t.v0[2] + t.e1[2],
                                t.v0[0] + t.e2[0], t.v0[1] + t.e2[1], t.v0[2] + t.e2[2]};
            std::memcpy(p, v, sizeof(v));
            p += 9;
        }
    }

    // The sub-BLASes this frame's instances reach that are not built yet.
    std::vector<Impl::Sub> missing;
    for (const RtGpuInstance& in : insts) {
        if (m.blas.count(in.blas_node_offset)) continue;
        if (std::any_of(missing.begin(), missing.end(), [&](const Impl::Sub& k) { return k.node == in.blas_node_offset; })) continue;
        uint32_t lo = 0, hi = 0;
        if (!Impl::leaf_range(blas_nodes, in.blas_node_offset, lo, hi) || lo != 0 ||
            size_t(in.blas_tri_offset) + hi > tris.size()) {
            if (!m.warned) LOG_WARN("Ray tracing hardware: a BLAS it cannot map; the compute traversal traces instead");
            m.warned = true;
            return false;
        }
        missing.push_back({in.blas_node_offset, in.blas_tri_offset, hi});
    }
    if (!missing.empty()) {
        uint64_t tri_total = 0;
        for (const Impl::Sub& k : missing) tri_total += k.count;
        if (!m.logged || m.blas.size() + missing.size() >= m.logged_blas * 2)
            LOG_INFO("Ray tracing hardware: %zu bottom-level structures more (%llu triangles), %zu in all; %zu instances",
                     missing.size(), (unsigned long long)tri_total, m.blas.size() + missing.size(), insts.size());
        m.logged = true, m.logged_blas = std::max<size_t>(m.blas.size() + missing.size(), 1);
    }
    if (!missing.empty() && !m.build_blas(vk_cmd, missing)) {
        if (!m.warned) LOG_WARN("Ray tracing hardware: a bottom-level build failed; the compute traversal traces instead");
        m.warned = true;
        return false;
    }

    // Each instance's masks, by the TLAS root it sits under (its leaves' instances): 2 the cars', 4 the shadow casters',
    // else the full TLAS's (1, and 8 when seen in reflections).
    const uint32_t car_root = scene.car_tlas_root(), shadow_root = scene.shadow_tlas_root();
    auto inst_range = [&](uint32_t root, uint32_t& lo, uint32_t& hi) {
        lo = ~0u, hi = 0;
        if (root == ~0u || root >= tlas_nodes.size()) return;
        uint32_t stack[64];
        int sp = 0;
        uint32_t cur = root;
        for (;;) {
            const RtGpuNode& n = tlas_nodes[cur];
            if (n.count > 0) {
                lo = std::min(lo, n.left_or_first), hi = std::max(hi, n.left_or_first + n.count);
                if (sp == 0) break;
                cur = stack[--sp];
            } else {
                if (sp >= 63) break;
                stack[sp++] = root + n.left_or_first + 1;
                cur = root + n.left_or_first;
            }
        }
    };
    uint32_t car_lo, car_hi, sh_lo = ~0u, sh_hi = 0;
    inst_range(car_root, car_lo, car_hi);
    const bool shadow_own = shadow_root != car_root && shadow_root != 0u && shadow_root != ~0u;
    if (shadow_own) inst_range(shadow_root, sh_lo, sh_hi);

    Impl::Frame& f = m.frames[m.frame];
    m.frame = (m.frame + 1) % kRing;
    const uint32_t n = uint32_t(insts.size());
    if (f.capacity < n) {
        if (f.tlas) m.fn.destroy_as(m.device, f.tlas, nullptr), f.tlas = VK_NULL_HANDLE;
        m.free(f.instances), m.free(f.storage), m.free(f.scratch);
        f.capacity = std::max(n + n / 2, 64u);
    }
    VkAccelerationStructureGeometryKHR geo{};
    geo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geo.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geo.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR build{};
    build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = 1;
    build.pGeometries = &geo;
    if (!f.tlas) {
        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        m.fn.build_sizes(m.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &f.capacity, &sizes);
        if (!m.make(f.instances, VkDeviceSize(f.capacity) * sizeof(VkAccelerationStructureInstanceKHR),
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true) ||
            !m.make(f.storage, sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false) ||
            !m.make(f.scratch, sizes.buildScratchSize + m.scratch_align, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)) {
            m.free(f.instances), m.free(f.storage), m.free(f.scratch);
            f.capacity = 0;
            return false;
        }
        VkAccelerationStructureCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        ci.buffer = f.storage.buffer;
        ci.size = sizes.accelerationStructureSize;
        ci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (m.fn.create_as(m.device, &ci, nullptr, &f.tlas) != VK_SUCCESS) {
            f.tlas = VK_NULL_HANDLE;
            return false;
        }
        VkAccelerationStructureDeviceAddressInfoKHR ai{};
        ai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        ai.accelerationStructure = f.tlas;
        f.address = m.fn.as_address(m.device, &ai);
    }

    auto* out = static_cast<VkAccelerationStructureInstanceKHR*>(f.instances.mapped);
    for (uint32_t i = 0; i < n; ++i) {
        const RtGpuInstance& in = insts[i];
        VkAccelerationStructureInstanceKHR vi{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) vi.transform.matrix[r][c] = in.model[c * 4 + r];
        uint32_t mask;
        if (i >= car_lo && i < car_hi) mask = 2u;
        else if (shadow_own && i >= sh_lo && i < sh_hi) mask = 4u;
        else mask = 1u | ((in.flags & kRtInstReflect) ? 8u : 0u);
        vi.instanceCustomIndex = i & 0xFFFFFFu;
        vi.mask = mask & 0xFFu;
        vi.instanceShaderBindingTableRecordOffset = 0;
        vi.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                   ((in.flags & kRtInstHideGlass) ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR);
        vi.accelerationStructureReference = m.blas[in.blas_node_offset].address;
        out[i] = vi;
    }

    // The bottom-level builds before the top-level one, and the top-level one before the compute passes.
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    if (!missing.empty())
        m.fn.cmd_barrier(vk_cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    geo.geometry.instances.data.deviceAddress = f.instances.address;
    build.dstAccelerationStructure = f.tlas;
    build.scratchData.deviceAddress = align_up(f.scratch.address, m.scratch_align);
    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = n;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    m.fn.cmd_build(vk_cmd, 1, &build, &ranges);
    m.fn.cmd_barrier(vk_cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                     &barrier, 0, nullptr, 0, nullptr);

    uniforms_ = {};
    uniforms_.tlas[0] = uint32_t(f.address & 0xFFFFFFFFu);
    uniforms_.tlas[1] = uint32_t(f.address >> 32);
    uniforms_.roots[0] = car_root;
    uniforms_.roots[1] = shadow_root;
    // The shadow root's mask: its own (4), the cars' when it is theirs, the full TLAS's when it is that (root 0).
    uniforms_.roots[2] = shadow_own ? 4u : (shadow_root == car_root ? 2u : 1u);
    uniforms_.roots[3] = 2u;
    last_ms_ = double(SDL_GetTicksNS() - t0) / 1e6;
    return true;
}

#endif

} // namespace gt3r::render::rt_hw
