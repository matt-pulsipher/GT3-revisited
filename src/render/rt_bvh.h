#pragma once

// Compute-shader BVH ray tracing acceleration structures (BLAS + TLAS) for CinemaPass.
//
// Nothing is made while ray tracing is off: GpuModel takes a compact copy of its triangles only when it loads with ray
// tracing chosen, and a worker thread builds its binned-SAH BLAS from them. RtScene keeps the BLASes of the models it
// has traced in read-only SDL_GPUStorageBuffers (a model's tree uploaded once, when first traced) and uploads a compact
// TLAS each frame for the visible course nodes and the cars.

#include "render/math3d.h"
#include "scene/model.h"

#include <SDL3/SDL_gpu.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace gt3r::render {

class GpuContext;
class GpuModel;
struct DrawItem;

// Triangle material/geometry flags packed into RtGpuTri::flags.
enum RtTriFlags : uint32_t {
    kRtTriDoubleSided = 1u << 0,
    kRtTriTintable    = 1u << 1,
    kRtTriGlass       = 1u << 2,
    kRtTriBrakeLamp   = 1u << 3,
    kRtTriAlphaCutout = 1u << 4,
    kRtTriCarPaint    = 1u << 5,
    kRtTriRoad        = 1u << 6,
    kRtTriUnlitCourse = 1u << 7,
};

// TLAS instance flags packed into RtGpuInstance::flags.
enum RtInstFlags : uint32_t {
    kRtInstIsCar       = 1u << 0,
    kRtInstShadowSun   = 1u << 1, // casts sun shadow (cars; courses already bake static sun shade)
    kRtInstShadowLight = 1u << 2, // casts dynamic headlight / point-light shadow (cars + course)
    kRtInstReflect     = 1u << 3, // visible in reflections and 1-bounce GI
    kRtInstHideGlass   = 1u << 4, // omit kRtTriGlass triangles (in-car cockpit body)
};

// A spotlight's cone, for RtScene::update to leave out the shadow casters it cannot reach.
struct RtShadowLightCone {
    Vec3 pos{0.0f, 0.0f, 0.0f};
    float range = 0.0f;
    Vec3 dir{0.0f, 0.0f, -1.0f};
    float cos_outer = -2.0f;
};

// 64 bytes (4 x vec4), std430-aligned. Matches GLSL struct RtTri.
struct alignas(16) RtGpuTri {
    float v0[3];
    uint32_t albedo_rough; // R8 | G8<<8 | B8<<16 | rough8<<24
    float e1[3];           // v1 - v0
    uint32_t emit_boost;   // eR8 | eG8<<8 | eB8<<16 | boost8<<24 (boost 0..255 -> 0..8.0 linear)
    float e2[3];           // v2 - v0
    uint32_t n0_pack;      // snorm8x3(n0)
    uint32_t n1_pack;      // snorm8x3(n1)
    uint32_t n2_pack;      // snorm8x3(n2)
    uint32_t flags;        // RtTriFlags
    uint32_t reserved;
};
static_assert(sizeof(RtGpuTri) == 64);

// 32 bytes (2 x vec4), std430-aligned. Matches GLSL struct RtNode.
// Internal node: count == 0, left child at left_or_first, right child at left_or_first + 1.
// Leaf node: count > 0, primitives at [left_or_first, left_or_first + count).
struct alignas(16) RtGpuNode {
    float bmin[3];
    uint32_t left_or_first;
    float bmax[3];
    uint32_t count;
};
static_assert(sizeof(RtGpuNode) == 32);

// 160 bytes (10 x vec4), std430-aligned. Matches GLSL struct RtInstance.
struct alignas(16) RtGpuInstance {
    float inv_model[16];      // world -> BLAS local space (column-major)
    float model[16];          // BLAS local -> world space (column-major)
    uint32_t blas_node_offset;
    uint32_t blas_tri_offset;
    uint32_t flags;           // RtInstFlags
    uint32_t car_id;          // 0 = course, 1..N = car
    float tint_lamp[4];       // rgb = tint/light scale, a = live brake lamp factor (0..1)
};
static_assert(sizeof(RtGpuInstance) == 160);

struct RtAabb {
    Vec3 lo{1e30f, 1e30f, 1e30f};
    Vec3 hi{-1e30f, -1e30f, -1e30f};

    void expand(const Vec3& p);
    void expand(const RtAabb& o);
    bool valid() const { return lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z; }
    Vec3 centroid() const { return (lo + hi) * 0.5f; }
    float surface_area() const;
};

struct RtSubBlas {
    uint32_t node_offset = 0;
    uint32_t node_count = 0;
    uint32_t tri_offset = 0;
    uint32_t tri_count = 0;
    RtAabb bounds;
    bool valid() const { return node_count > 0 && tri_count > 0; }
};

// Lightweight raw triangle collection extracted once from scene::Model while textures are in RAM.
struct RtModelSource {
    struct NodeRange {
        uint32_t first = 0;
        uint32_t count = 0;
    };
    std::vector<RtGpuTri> tris;
    // Non-empty when meshes carry GTM1 node IDs (course models). Triangles are bucketed by node
    // so DrawItem::nodes can build per-node BLASes and submit only active PVS nodes into the TLAS.
    std::vector<NodeRange> node_ranges;
    bool has_nodes = false;
};

// Built bottom-level acceleration structure for one GpuModel (built on a worker thread when the model loads with ray
// tracing chosen; uploaded when first traced).
struct RtModelBlas {
    uint64_t id = 0;
    std::vector<RtGpuNode> nodes;
    std::vector<RtGpuTri> tris;
    RtSubBlas whole;
    std::vector<RtSubBlas> by_node; // indexed by mesh.node when source had nodes
    bool empty() const { return nodes.empty() || tris.empty(); }
};

// Pack/unpack helpers (shared with CPU reference tracer and tests).
uint32_t rt_pack_snorm8x3(const Vec3& n);
Vec3 rt_unpack_snorm8x3(uint32_t p);
uint32_t rt_pack_rgba8(float r, float g, float b, float a);

// Extracts compact RT triangles (with sampled texture albedo, smooth normals, and material flags)
// from a scene::Model. Skips non-LOD0 meshes and non-occluding overlay/decal passes.
std::unique_ptr<RtModelSource> build_rt_source(const scene::Model& model);

// Builds a binned-SAH BVH2 BLAS from an RtModelSource.
std::unique_ptr<RtModelBlas> build_rt_blas(const RtModelSource& src);

// One model's tree built away from the render thread: `blas` is set (and `source` freed) before `done`.
struct RtBlasBuild {
    std::unique_ptr<RtModelSource> source;
    std::unique_ptr<RtModelBlas> blas;
    std::atomic<bool> done{false};
};

// Queues `build` for the tree-building worker thread (one for the program, the builds in the order queued). A build
// whose last other owner lets go before the worker reaches it is skipped.
void build_rt_blas_async(const std::shared_ptr<RtBlasBuild>& build);

// Builds a binned-SAH BVH2 over `inst_bounds` (reordering `instances` in place to match leaf order).
void build_rt_tlas(std::vector<RtGpuInstance>& instances, const std::vector<RtAabb>& inst_bounds,
                   std::vector<RtGpuNode>& out_nodes);

// Transforms a local AABB by an affine matrix into a tight world-space AABB.
RtAabb transform_rt_aabb(const RtAabb& box, const Mat4& m);

// CPU reference ray tracing against the exact GPU buffer layout (for unit tests and validation).
struct RtCpuHit {
    bool hit = false;
    float t = 1e30f;
    float u = 0.0f, v = 0.0f;
    uint32_t inst_index = 0;
    uint32_t tri_index = 0;
    Vec3 normal_world{0.0f, 1.0f, 0.0f};
};

bool rt_trace_cpu_any(const Vec3& orig, const Vec3& dir, float t_min, float t_max, uint32_t inst_mask,
                      std::span<const RtGpuNode> tlas_nodes, std::span<const RtGpuInstance> instances,
                      std::span<const RtGpuNode> blas_nodes, std::span<const RtGpuTri> blas_tris);

RtCpuHit rt_trace_cpu_closest(const Vec3& orig, const Vec3& dir, float t_min, float t_max, uint32_t inst_mask,
                              std::span<const RtGpuNode> tlas_nodes, std::span<const RtGpuInstance> instances,
                              std::span<const RtGpuNode> blas_nodes, std::span<const RtGpuTri> blas_tris);

// Manages concatenated GPU BLAS storage buffers (static per race) and per-frame TLAS upload.
class RtScene {
public:
    explicit RtScene(GpuContext& ctx);
    ~RtScene();
    RtScene(const RtScene&) = delete;
    RtScene& operator=(const RtScene&) = delete;

    // Collects the DrawItems to trace, adds the trees of models not traced before to the GPU BLAS pool, builds the
    // frame's TLAS, and uploads through `cmd`. Returns true when at least one TLAS instance is ready to trace on the
    // GPU; false while the scene's trees are still being built (GpuModel::rt_blas_pending).
    bool update(SDL_GPUCommandBuffer* cmd, std::span<const DrawItem> items, const Vec3& eye,
                float course_max_dist = 240.0f, bool do_sun_shadows = true,
                std::span<const RtShadowLightCone> headlights = {}, bool need_full_tlas = true);

    void release();

    bool valid() const {
        return tlas_node_count_ > 0 && tlas_inst_count_ > 0 && blas_nodes_buf_ && blas_tris_buf_ &&
               tlas_nodes_buf_ && tlas_insts_buf_;
    }

    SDL_GPUBuffer* blas_nodes_buffer() const { return blas_nodes_buf_; }
    SDL_GPUBuffer* blas_tris_buffer() const { return blas_tris_buf_; }
    SDL_GPUBuffer* tlas_nodes_buffer() const { return tlas_nodes_buf_; }
    SDL_GPUBuffer* tlas_insts_buffer() const { return tlas_insts_buf_; }
    uint32_t tlas_node_count() const { return tlas_node_count_; }
    uint32_t tlas_inst_count() const { return tlas_inst_count_; }
    uint32_t car_tlas_root() const { return car_tlas_root_; }
    uint32_t shadow_tlas_root() const { return shadow_tlas_root_; }

private:
    // A model's tree in the pool.
    struct BlasSlot {
        uint64_t blas_id = 0;
        uint32_t node_offset = 0, node_count = 0;
        uint32_t tri_offset = 0, tri_count = 0;
        uint64_t last_used = 0; // the update that last traced it
    };
    // The updates a tree not traced stays in the pool when the pool is written again (10 s at 60 frames a second).
    static constexpr uint64_t kKeepUnusedUpdates = 600;

    bool ensure_storage_buf(SDL_GPUBuffer*& buf, uint32_t& cap, uint32_t needed_bytes);
    // Uploads the pool from these nodes and triangles to its end.
    bool upload_blas(SDL_GPUCommandBuffer* cmd, size_t node_first, size_t tri_first);

    GpuContext& ctx_;

    // GPU BLAS pool: the trees of the models traced, each added when first traced (cpu_blas_* is its contents).
    std::unordered_map<const GpuModel*, BlasSlot> slots_;
    std::vector<const GpuModel*> active_models_;
    std::vector<const GpuModel*> new_models_;
    uint64_t update_count_ = 0;
    std::vector<RtGpuNode> cpu_blas_nodes_;
    std::vector<RtGpuTri> cpu_blas_tris_;

    SDL_GPUBuffer* blas_nodes_buf_ = nullptr;
    uint32_t blas_nodes_cap_ = 0;
    SDL_GPUBuffer* blas_tris_buf_ = nullptr;
    uint32_t blas_tris_cap_ = 0;
    SDL_GPUTransferBuffer* blas_tb_ = nullptr;
    uint32_t blas_tb_cap_ = 0;

    // Per-frame TLAS scratch & GPU buffers.
    std::vector<RtGpuInstance> cpu_insts_;
    std::vector<RtAabb> cpu_inst_bounds_;
    std::vector<RtGpuInstance> cpu_car_insts_;
    std::vector<RtAabb> cpu_car_bounds_;
    std::vector<RtGpuInstance> cpu_shadow_insts_;
    std::vector<RtAabb> cpu_shadow_bounds_;
    std::vector<RtGpuNode> cpu_tlas_nodes_;

    SDL_GPUBuffer* tlas_nodes_buf_ = nullptr;
    uint32_t tlas_nodes_cap_ = 0;
    SDL_GPUBuffer* tlas_insts_buf_ = nullptr;
    uint32_t tlas_insts_cap_ = 0;
    SDL_GPUTransferBuffer* tlas_tb_ = nullptr;
    uint32_t tlas_tb_cap_ = 0;

    uint32_t tlas_node_count_ = 0;
    uint32_t tlas_inst_count_ = 0;
    uint32_t car_tlas_root_ = ~0u;
    uint32_t shadow_tlas_root_ = ~0u;
};

} // namespace gt3r::render
