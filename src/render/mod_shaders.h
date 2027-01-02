#pragma once

// Shader mods (docs/MODDING.md "Shader mods"): the players' own post-process passes over each 3D view's finished picture,
// written in GLSL and compiled when the game loads them (render/shader_compiler.h).
//
// A pass is a fragment shader body. The prelude before it (mod_shader_prelude) declares what it reads and writes: gt_uv
// (0..1 over the picture, from the top left), gt_out (the colour it writes; its alpha is not used), gt_input() and
// gt_scene() (the picture the pass before left, and the view's own picture: the same for the first pass, sampled
// linearly and clamped to the picture), gt_depth() and gt_depth_raw() (view depth and reversed Z, nearest,
// gt_has_depth when available), gt_input_texel() and gt_scene_texel() (one texel, clamped), gt_resolution,
// gt_texel_size, gt_time, gt_frame, gt_frame_seconds, and the mod's parameters by their names. The passes run in order,
// each mod's own in the order it lists them, the mods from the lowest priority up, at full size unless scaled.
//
// set() compiles them on a thread, and on SDL_GPU creates their pipelines there too. On OpenGL ES, whose objects belong
// to the context on the main thread, ready() creates them the first time it is asked. A pass that does not compile is
// left out (its messages logged and kept: errors()), the others are drawn.

#include "render/gpu_context.h"
#include "render/math3d.h"
#include "render/mod_shader_source.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gt3r::render {

// Borrowed from this view. Linear depth = p23 / (reversed Z + p22).
struct ModShaderDepth {
    SDL_GPUTexture* texture = nullptr;
    float p22 = 0, p23 = 0;
    SDL_GPUTexture *normals = nullptr, *materials = nullptr;
};

struct ModShaderGame {
    Mat4 car;
    float speed = 0, rpm = 0, gear = 0, camera = -1;
    float throttle = 0, brake = 0, steering = 0, has_car = 0;
    u32 track = 0, mode = 0, mirror = 0, photo = 0;
    bool operator==(const ModShaderGame&) const = default;
};

struct ModShaderView {
    ModShaderGame game;
    Mat4 view, projection, inverse_vp;
    float eye[4]{};
};

// Per View3D. Two banks keep a repeated draw in one frame from feeding itself.
struct ModShaderHistory {
    struct Pair {
        SDL_GPUTexture* bank[2]{};
        u64 written[2]{~0ull, ~0ull};
    };
    std::vector<Pair> images, states;
    u64 generation = 0, cut = 0;
    int width = 0, height = 0;
    void release(SDL_GPUDevice* device);
};

// The uniforms of a pass (the prelude's GtModUniforms).
struct ModShaderUniforms {
    float size[4];      // picture width, height, 1 / width, 1 / height (pixels)
    float uv[4];        // the picture's corner of its texture: u and v at its far edge, half a texel in u and v
    float time[4];      // seconds since the passes were loaded, frames since then, the last frame's seconds, final pass Alpha
    float depth[4];     // projection p22, p23, depth available, surface data available
    float params[kModShaderMaxParams];
    float input[4]; // input size and its far UV edge, computed once per pass
    float output[4]; // viewport size and reciprocal
    float availability[4];
};

class ModShaders {
public:
    explicit ModShaders(GpuContext& ctx);
    ~ModShaders();
    ModShaders(const ModShaders&) = delete;
    ModShaders& operator=(const ModShaders&) = delete;

    // The passes to draw, replacing those before (none: nothing drawn). The same list again changes nothing.
    void set(std::vector<ModShaderPass> passes);
    // How far the work on them is: a pass counts once compiled (and on SDL_GPU, its pipeline built).
    WarmProgress progress() const;
    // Main thread: the passes are ready to draw (none: false). On OpenGL ES the first call after they compiled creates them.
    bool ready();
    // The passes drawn (after ready()).
    // Bit positions follow GtModView declarations. Reflection ignores unreachable helpers.
    enum ViewInput : u32 {
        Car = 1u << 0, Speed = 1u << 1, Rpm = 1u << 2, Gear = 1u << 3, Camera = 1u << 4,
        Throttle = 1u << 5, Brake = 1u << 6, Steering = 1u << 7, HasCar = 1u << 8,
        Track = 1u << 9, Mode = 1u << 10, Mirror = 1u << 11, Photo = 1u << 12,
        View = 1u << 13, Projection = 1u << 14, Inverse = 1u << 15, Eye = 1u << 16,
        Controls = Throttle | Brake | Steering, Vehicle = Speed | Rpm | Gear,
        Game = Car | Vehicle | Camera | Controls | HasCar | Track | Mode | Mirror | Photo
    };
    u32 view_inputs() const { return view_inputs_; }
    bool needs_continuity() const { return history_count_ || state_count_ || needs_surfaces_; }
    bool needs_surfaces() const { return needs_surfaces_; }
    bool needs_depth() const { return needs_depth_; }
    size_t chain_size() const { return chain_.size(); }
    // The passes that are not drawn: they do not compile, or the GPU did not take them.
    struct Error {
        std::string mod, path; // ModShaderPass's
        std::string message;   // the compiler's messages, or why the GPU did not take it
    };
    std::vector<Error> errors() const;

    // Draws the passes over `src` (its top-left w x h texels of a tex_w x tex_h texture) into `a` and `b` (textures as
    // large), in turn, and returns the one holding the last pass's picture (null: nothing drawn). `cycle`: as the view's
    // targets. Call only when ready().
    enum class Alpha { Ignore = 0, Coverage = 1, Transmission = 2 };
    SDL_GPUTexture* encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src, SDL_GPUTexture* a, SDL_GPUTexture* b, int w,
                           int h, int tex_w, int tex_h, bool cycle, Alpha alpha, const ModShaderDepth& depth, const ModShaderView& context,
                                   ModShaderHistory& history, u64 cut);

private:
    struct Pass {
        ModShaderPass source;
        int history = -1, state = -1;
        bool last_in_mod = false;
        CompiledShader compiled;
        SDL_GPUShader* fs = nullptr;
        SDL_GPUGraphicsPipeline* pipeline = nullptr;
    };
    void stop();
    void release();
    bool create_objects(Pass& p);   // the pass's shader and pipeline (vs_ and indices_ made first)
    bool create_common();           // vs_, indices_

    GpuContext& ctx_;
    std::vector<ModShaderPass> wanted_;
    std::vector<Pass> passes_;          // filled by the thread; the main thread reads them once built_
    std::thread thread_;
    std::atomic<bool> stop_{false}, built_{false};
    std::atomic<int> done_{0}, total_{0};
    bool objects_ = false;              // OpenGL ES: created on the main thread
    CompiledShader vs_code_;
    bool needs_depth_ = false, needs_surfaces_ = false;
    u32 view_inputs_ = 0;
    u64 generation_ = 0;
    int history_count_ = 0, state_count_ = 0;
    int scene_history_ = -1;
    SDL_GPUSampler* nearest_ = nullptr;
    SDL_GPUShader* vs_ = nullptr;
    SDL_GPUBuffer* indices_ = nullptr;
    std::vector<SDL_GPUGraphicsPipeline*> chain_; // the pipelines to draw, in order
    mutable std::mutex errors_mutex_;
    std::vector<Error> errors_;
    u64 start_ns_ = 0, last_ns_ = 0, frames_ = 0;
    u64 frame_serial_ = ~0ull; // GpuContext::frame_serial() of the last frame drawn
    float frame_seconds_ = 0;
};

} // namespace gt3r::render
