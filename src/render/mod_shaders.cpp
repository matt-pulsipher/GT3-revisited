#include "render/mod_shaders.h"

#include "base/file.h"
#include "base/log.h"
#include "render/graphics_pipeline.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace gt3r::render {

namespace {

// A triangle over the whole viewport from the vertex index alone (as gamma.vert): gt_uv 0..1 from the top left.
constexpr const char* kVertex = R"(#version 450
layout(location = 0) out vec2 gt_uv;
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gt_uv = p;
    gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
})";

constexpr const char* kPrelude = R"(#version 450
// Shader mod prelude (GT3 Revisited's render/mod_shaders.h; docs/MODDING.md "Shader mods").
layout(location = 0) in vec2 gt_uv;
layout(location = 0) out vec4 gt_out;
layout(set = 2, binding = 0) uniform sampler2D gt_input_tex;
layout(set = 2, binding = 1) uniform sampler2D gt_scene_tex;
layout(set = 2, binding = 2) uniform sampler2D gt_depth_tex;
layout(set = 2, binding = 3) uniform sampler2D gt_previous_tex;
layout(set = 2, binding = 4) uniform sampler2D gt_history_tex;
layout(set = 2, binding = 5) uniform sampler2D gt_state_tex;
layout(set = 2, binding = 6) uniform sampler2D gt_normal_tex;
layout(set = 2, binding = 7) uniform sampler2D gt_material_tex;
layout(set = 3, binding = 0) uniform GtModUniforms {
    vec4 gt_size_;
    vec4 gt_uv_;
    vec4 gt_time_;
    vec4 gt_depth_;
    vec4 gt_params_[4];
    vec4 gt_in_size_;
    vec4 gt_out_size_;
    vec4 gt_available_;
};
layout(set = 3, binding = 1) uniform GtModView {
    mat4 gt_car_transform;
    float gt_speed_kmh;
    float gt_rpm;
    float gt_gear_;
    float gt_camera_type_;
    float gt_throttle;
    float gt_brake;
    float gt_steering;
    float gt_car_valid_;
    uint gt_track_id;
    uint gt_mode_;
    uint gt_mirror_;
    uint gt_photo_;
    mat4 gt_view_matrix;
    mat4 gt_projection_matrix;
    mat4 gt_inverse_view_projection;
    vec4 gt_eye_;
};
#define gt_car_position (gt_car_transform[3].xyz)
#define gt_camera_position (gt_eye_.xyz)
#define gt_gear (int(gt_gear_))
#define gt_camera_type (int(gt_camera_type_))
#define gt_has_car (gt_car_valid_ != 0.0)
#define gt_is_menu (gt_mode_ == 0u)
#define gt_is_race (gt_mode_ == 1u)
#define gt_is_replay (gt_mode_ == 2u)
#define gt_is_mirror (gt_mirror_ != 0u)
#define gt_is_photo_mode (gt_photo_ != 0u)
#define gt_has_depth (gt_depth_.z != 0.0)
#define gt_input_resolution (gt_in_size_.xy)
#define gt_input_texel_size (1.0 / gt_input_resolution)
#define gt_output_resolution (gt_out_size_.xy)
#define gt_output_texel_size (gt_out_size_.zw)
#define gt_resolution (gt_size_.xy)
#define gt_texel_size (gt_size_.zw)
#define gt_time (gt_time_.x)
#define gt_frame (int(gt_time_.y))
#define gt_frame_seconds (gt_time_.z)
vec2 gt_tex_uv_(vec2 uv) { return clamp(uv * gt_uv_.xy, gt_uv_.zw, gt_uv_.xy - gt_uv_.zw); }
vec4 gt_input(vec2 uv) {
    vec2 edge = gt_in_size_.zw;
    return texture(gt_input_tex, clamp(uv * edge, gt_uv_.zw, edge - gt_uv_.zw));
}
vec4 gt_scene(vec2 uv) { return texture(gt_scene_tex, gt_tex_uv_(uv)); }
#define gt_has_previous_scene (gt_available_.x != 0.0)
#define gt_has_state (gt_available_.z != 0.0)
#define gt_state_is_float (gt_available_.w != 0.0)
vec4 gt_state() { return gt_has_state ? texelFetch(gt_state_tex, ivec2(0), 0) : vec4(0); }
#define gt_has_history (gt_available_.y != 0.0)
vec4 gt_previous_scene(vec2 uv) { return texture(gt_previous_tex, gt_tex_uv_(uv)); }
vec4 gt_history(vec2 uv) { return texture(gt_history_tex, gt_tex_uv_(uv)); }
ivec2 gt_texel_at_(ivec2 p) { return clamp(p, ivec2(0), ivec2(gt_size_.xy) - 1); }
vec4 gt_input_texel(ivec2 p) { return texelFetch(gt_input_tex, clamp(p, ivec2(0), ivec2(gt_input_resolution) - 1), 0); }
vec4 gt_scene_texel(ivec2 p) { return texelFetch(gt_scene_tex, gt_texel_at_(p), 0); }
float gt_depth_raw(vec2 uv) {
    if (!gt_has_depth) return 0.0;
    return texelFetch(gt_depth_tex, gt_texel_at_(ivec2(uv * gt_resolution)), 0).r;
}
float gt_depth(vec2 uv) {
    return gt_depth_.y / max(gt_depth_raw(uv) + gt_depth_.x, 1e-30);
}

#define gt_has_masks (gt_depth_.w != 0.0)
#define gt_has_normals gt_has_masks
#define gt_has_motion_vectors gt_has_masks
vec3 gt_normal(vec2 uv) {
    if (!gt_has_normals) return vec3(0);
    return texelFetch(gt_normal_tex, gt_texel_at_(ivec2(uv * gt_resolution)), 0).xyz * 2.0 - 1.0;
}
vec4 gt_surface_(vec2 uv) {
    if (!gt_has_masks) return vec4(0);
    return texelFetch(gt_material_tex, gt_texel_at_(ivec2(uv * gt_resolution)), 0);
}
vec2 gt_motion_vector(vec2 uv) { return gt_surface_(uv).xy; }
float gt_material_class(vec2 uv) { return gt_surface_(uv).w; }
float gt_car_mask(vec2 uv) { return float(gt_material_class(uv) > 0.65); }
float gt_glass_mask(vec2 uv) { return float(gt_material_class(uv) > 1.5); }
float gt_road_mask(vec2 uv) {
    float m = gt_material_class(uv);
    return float(m > 0.25 && m < 0.65);
}
float gt_sky_mask(vec2 uv) { return float(gt_has_depth && gt_depth_raw(uv) == 0.0); }
float gt_scenery_mask(vec2 uv) {
    return float(gt_has_masks && gt_material_class(uv) < 0.25 && gt_depth_raw(uv) > 0.0);
}

// Only the last pass on a menu car restores the original mask. Transmission
// pictures add their colour directly, so let the page through at clear pixels
// and scale the change by coverage at the edges.
void gt_pass_();
void main() {
    gt_pass_();
    if (gt_time_.w != 0.0) {
        vec4 scene = gt_scene_texel(ivec2(gt_uv * gt_resolution));
        if (gt_time_.w == 2.0) gt_out.rgb = mix(gt_out.rgb, scene.rgb, scene.a);
        gt_out.a = scene.a;
    }
}
#define main gt_pass_
)";

} // namespace

bool mod_shader_param_name_ok(std::string_view name) {
    if (name.empty() || name.size() > 64) return false;
    if (std::isdigit(static_cast<unsigned char>(name[0]))) return false;
    for (char c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    const std::string lower = [&] {
        std::string s(name.substr(0, 3));
        for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }();
    return lower != "gl_" && lower != "gt_";
}

std::string mod_shader_prelude(const ModShaderParams& params) {
    std::string s = kPrelude;
    const size_t n = std::min(params.size(), size_t(kModShaderMaxParams));
    for (size_t i = 0; i < n; ++i) {
        if (!mod_shader_param_name_ok(params[i].first)) continue;
        char line[160];
        std::snprintf(line, sizeof(line), "#define %s (gt_params_[%zu].%c)\n", params[i].first.c_str(), i / 4, "xyzw"[i % 4]);
        s += line;
    }
    return s;
}

std::string mod_shader_body(std::string_view text) {
    std::string s(text);
    // (a UTF-8 byte order mark first: not GLSL)
    if (s.size() >= 3 && u8(s[0]) == 0xEF && u8(s[1]) == 0xBB && u8(s[2]) == 0xBF) s.erase(0, 3);
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        if (end == std::string::npos) end = s.size();
        size_t p = at;
        while (p < end && (s[p] == ' ' || s[p] == '\t')) ++p;
        if (s.compare(p, 1, "#") == 0) {
            size_t q = p + 1;
            while (q < end && (s[q] == ' ' || s[q] == '\t')) ++q;
            if (s.compare(q, 7, "version") == 0) {
                s.replace(at, end - at, std::string(end - at, ' ')); // (blank: the lines keep their numbers)
                break;
            }
        }
        if (p < end && s.compare(p, 2, "//") != 0) break; // (#version comes first, after comments and blank lines alone)
        at = end + 1;
    }
    return s;
}

CompiledShader compile_mod_pass(const ModShaderPass& pass) {
    const size_t slash = pass.path.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? pass.path : pass.path.substr(slash + 1);
    const std::optional<Bytes> data = read_host_file(pass.path);
    if (!data) {
        CompiledShader out;
        out.error = "cannot read " + pass.path;
        return out;
    }
    const std::string_view text(reinterpret_cast<const char*>(data->data()), data->size());
    auto out = compile_glsl(mod_shader_prelude(pass.params), mod_shader_body(text), ShaderStage::Fragment, name);
    if (out.ok() && out.samplers > 8) out.error = "only the built-in samplers can be used";
    return out;
}

ModShaders::ModShaders(GpuContext& ctx) : ctx_(ctx) {}

ModShaders::~ModShaders() {
    stop();
    release();
}

void ModShaders::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    stop_ = false;
}

void ModShaders::release() {
    SDL_GPUDevice* dev = ctx_.device();
    for (Pass& p : passes_) {
        if (p.pipeline) SDL_ReleaseGPUGraphicsPipeline(dev, p.pipeline);
        if (p.fs) SDL_ReleaseGPUShader(dev, p.fs);
    }
    passes_.clear();
    chain_.clear();
    view_inputs_ = 0;
    needs_depth_ = needs_surfaces_ = false;
    if (nearest_) SDL_ReleaseGPUSampler(dev, nearest_), nearest_ = nullptr;
    if (vs_) SDL_ReleaseGPUShader(dev, vs_), vs_ = nullptr;
    if (indices_) SDL_ReleaseGPUBuffer(dev, indices_), indices_ = nullptr;
    objects_ = false;
    built_ = false;
    done_ = 0, total_ = 0;
    std::lock_guard lock(errors_mutex_);
    errors_.clear();
}

bool ModShaders::create_common() {
    if (vs_ && indices_) return true;
    if (!vs_code_.ok()) return false;
    if (!vs_) vs_ = ctx_.create_shader(vs_code_.code(), true, 0, 0);
    if (!indices_) {
        Uploader up(ctx_.device());
        static const Uint16 kTriangle[4] = {0, 1, 2, 0}; // (a multiple of 4 bytes)
        indices_ = up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, kTriangle, sizeof(kTriangle));
        if (!up.submit() && indices_) SDL_ReleaseGPUBuffer(ctx_.device(), indices_), indices_ = nullptr;
    }
    if (!vs_ || !indices_) LOG_WARN("Shader mods: no vertex shader or index buffer: %s", SDL_GetError());
    return vs_ && indices_;
}

bool ModShaders::create_objects(Pass& p) {
    if (!p.compiled.ok() || !create_common()) return false;
    p.fs = ctx_.create_shader(p.compiled.code(), false, p.compiled.samplers, p.compiled.uniform_buffers);
    if (!p.fs) return false;
    SDL_GPUColorTargetDescription target{};
    target.format = p.source.state ? ctx_.accum_format() : GpuContext::kColorFormat;
    auto pi = triangle_pipeline_info(vs_, p.fs);
    pi.target_info.color_target_descriptions = &target;
    pi.target_info.num_color_targets = 1;
    p.pipeline = SDL_CreateGPUGraphicsPipeline(ctx_.device(), &pi);
    if (!p.pipeline) {
        LOG_WARN("Shader mod '%s' (%s): no pipeline: %s", p.source.mod.c_str(), p.source.path.c_str(), SDL_GetError());
        std::lock_guard lock(errors_mutex_);
        errors_.push_back({p.source.mod, p.source.path, std::string("the GPU did not take it: ") + SDL_GetError()});
    }
    return p.pipeline != nullptr;
}

void ModShaders::set(std::vector<ModShaderPass> passes) {
    if (passes == wanted_) return;
    stop();
    release();
    ++generation_;
    history_count_ = state_count_ = 0;
    scene_history_ = -1;
    wanted_ = passes;
    if (passes.empty()) return;
    if (!shader_compiler_available()) {
        LOG_WARN("Shader mods: this build has no shader compiler; %zu passes not drawn", passes.size());
        std::lock_guard lock(errors_mutex_);
        for (const ModShaderPass& pass : passes) errors_.push_back({pass.mod, pass.path, "this build has no shader compiler"});
        return;
    }
    total_ = int(passes.size());
    const bool on_thread = !ctx_.gles(); // (OpenGL ES: its objects on the main thread, in ready())
    thread_ = std::thread([this, passes = std::move(passes), on_thread] {
        const u64 t0 = SDL_GetTicksNS();
        if (!vs_code_.ok()) vs_code_ = compile_glsl(kVertex, "", ShaderStage::Vertex, "mod pass vertex shader");
        if (!vs_code_.ok()) LOG_WARN("Shader mods: the vertex shader does not compile: %s", vs_code_.error.c_str());
        std::vector<Pass> built;
        for (const ModShaderPass& source : passes) {
            if (stop_) return;
            Pass p;
            p.source = source;
            p.compiled = compile_mod_pass(source);
            if (!p.compiled.ok()) {
                LOG_WARN("Shader mod '%s': %s does not compile:\n%s", source.mod.c_str(), source.path.c_str(),
                         p.compiled.error.c_str());
                std::lock_guard lock(errors_mutex_);
                errors_.push_back({source.mod, source.path, p.compiled.error});
            } else if (on_thread) {
                create_objects(p);
            }
            if (const int ms = GpuContext::warm_test_delay_ms()) SDL_Delay(Uint32(ms));
            built.push_back(std::move(p));
            ++done_;
        }
        passes_ = std::move(built);
        LOG_INFO("Shader mods: %zu passes compiled in %.0f ms", passes_.size(), double(SDL_GetTicksNS() - t0) / 1e6);
        built_.store(true, std::memory_order_release);
    });
}

WarmProgress ModShaders::progress() const { return {std::min(done_.load(), total_.load()), total_.load()}; }

bool ModShaders::ready() {
    if (!built_.load(std::memory_order_acquire)) return false;
    if (!objects_) {
        objects_ = true;
        if (thread_.joinable()) thread_.join();
        for (Pass& p : passes_) {
            if (ctx_.gles() && p.compiled.ok()) create_objects(p);
        }
        // A declared state pass has no visible output unless a colour pass consumes it.
        for (auto first = passes_.begin(); first != passes_.end();) {
            auto end = std::find_if(first, passes_.end(), [&](const Pass& p) { return p.source.id != first->source.id; });
            Pass* last = nullptr;
            bool reads_state = false;
            for (auto it = first; it != end; ++it) {
                if (!it->pipeline || it->source.state) continue;
                last = &*it;
                reads_state |= (it->compiled.active_samplers & (1u << 5)) != 0;
            }
            if (last) last->last_in_mod = true;
            if (reads_state && first->source.state && first->pipeline) {
                for (auto it = first; it != end; ++it) it->state = state_count_;
                ++state_count_;
            }
            first = end;
        }
        for (Pass& p : passes_) {
            if (!p.pipeline || (p.source.state && p.state < 0)) continue;
            view_inputs_ |= p.compiled.view_members;
            if (!p.source.state) chain_.push_back(p.pipeline);
            needs_surfaces_ |= (p.compiled.active_samplers & ((1u << 6) | (1u << 7))) != 0;
            needs_depth_ |= (p.compiled.active_samplers & (1u << 2)) != 0;
            if ((p.compiled.active_samplers & (1u << 3)) && scene_history_ < 0) scene_history_ = history_count_++;
        }
        for (auto first = passes_.begin(); first != passes_.end();) {
            auto end = std::find_if(first, passes_.end(), [&](const Pass& p) { return p.source.id != first->source.id; });
            if (std::any_of(first, end, [](const Pass& p) { return p.pipeline && (!p.source.state || p.state >= 0) && (p.compiled.active_samplers & (1u << 4)); })) {
                for (auto it = first; it != end; ++it) it->history = history_count_;
                ++history_count_;
            }
            first = end;
        }
        if (needs_depth_ || needs_surfaces_) {
            SDL_GPUSamplerCreateInfo si{};
            si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;
            si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
            si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
            nearest_ = SDL_CreateGPUSampler(ctx_.device(), &si);
            if (!nearest_) {
                LOG_WARN("Shader mods: depth sampler unavailable: %s", SDL_GetError());
                needs_depth_ = needs_surfaces_ = false;
            }
        }
        start_ns_ = last_ns_ = SDL_GetTicksNS();
        frames_ = 0;
        frame_serial_ = ~0ull;
        frame_seconds_ = 0;
        if (!chain_.empty()) LOG_INFO("Shader mods: drawing %zu of %zu passes", chain_.size(), passes_.size());
    }
    return !chain_.empty();
}

std::vector<ModShaders::Error> ModShaders::errors() const {
    std::lock_guard lock(errors_mutex_);
    return errors_;
}

void ModShaderHistory::release(SDL_GPUDevice* device) {
    for (auto* slots : {&images, &states})
        for (auto& pair : *slots)
            for (auto* texture : pair.bank)
                if (texture) SDL_ReleaseGPUTexture(device, texture);
    *this = {};
}

SDL_GPUTexture* ModShaders::encode(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* src, SDL_GPUTexture* a, SDL_GPUTexture* b,
                                   int w, int h, int tex_w, int tex_h, bool cycle, Alpha alpha,
                                   const ModShaderDepth& depth, const ModShaderView& context,
                                   ModShaderHistory& history, u64 cut) {
    if (chain_.empty() || !cmd || !src || !a || w <= 0 || h <= 0 || tex_w <= 0 || tex_h <= 0) return nullptr;
    if (chain_.size() > 1 && !b) return nullptr;
    const u64 now = SDL_GetTicksNS();
    const u64 serial = ctx_.frame_serial();
    if (serial != frame_serial_) { // (several views a frame: one frame)
        if (frame_serial_ != ~0ull) ++frames_, frame_seconds_ = float(double(now - last_ns_) / 1e9);
        frame_serial_ = serial;
        last_ns_ = now;
    }
    if (history.generation != generation_ || history.width != w || history.height != h) {
        history.release(ctx_.device());
        history.generation = generation_;
        history.width = w;
        history.height = h;
        // Bound retained pictures across all packages in a view, including both banks.
        const u64 limit = (256ull << 20) / (8ull * u64(tex_w) * u64(tex_h));
        history.states.resize(size_t(state_count_));
        history.images.resize(size_t(std::min(u64(history_count_), limit)));
    }
    if (history.cut != cut) {
        for (auto* slots : {&history.images, &history.states})
            for (auto& pair : *slots) pair.written[0] = pair.written[1] = ~0ull;
        history.cut = cut;
    }
    const int bank = int(serial & 1);
    auto previous = [&](int slot) -> SDL_GPUTexture* {
        if (size_t(slot) >= history.images.size() || !serial) return nullptr;
        auto& pair = history.images[size_t(slot)];
        return pair.written[1 - bank] == serial - 1 ? pair.bank[1 - bank] : nullptr;
    };
    auto target = [&](ModShaderHistory::Pair& pair, bool state) {
        auto*& texture = pair.bank[bank];
        if (!texture) {
            SDL_GPUTextureCreateInfo info{};
            info.type = SDL_GPU_TEXTURETYPE_2D;
            info.format = state ? ctx_.accum_format() : GpuContext::kColorFormat;
            info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            info.width = state ? 1 : u32(tex_w), info.height = state ? 1 : u32(tex_h);
            info.layer_count_or_depth = info.num_levels = 1;
            info.sample_count = SDL_GPU_SAMPLECOUNT_1;
            texture = SDL_CreateGPUTexture(ctx_.device(), &info);
        }
        return texture;
    };
    auto save = [&](int slot, SDL_GPUTexture* picture) {
        if (size_t(slot) >= history.images.size()) return;
        auto& pair = history.images[size_t(slot)];
        auto* texture = target(pair, false);
        if (!texture) return;
        auto* copy = SDL_BeginGPUCopyPass(cmd);
        if (!copy) return;
        SDL_GPUTextureLocation from{}, to{};
        from.texture = picture, to.texture = texture;
        SDL_CopyGPUTextureToTexture(copy, &from, &to, u32(w), u32(h), 1, false);
        SDL_EndGPUCopyPass(copy);
        pair.written[bank] = serial;
    };
    static_assert(sizeof(ModShaderUniforms) == 176 && sizeof(ModShaderView) == 320);
    ModShaderUniforms u{};
    auto* scene = previous(scene_history_);
    u.availability[0] = scene ? 1.f : 0.f;
    u.size[0] = float(w), u.size[1] = float(h), u.size[2] = 1.0f / float(w), u.size[3] = 1.0f / float(h);
    u.uv[0] = float(w) / float(tex_w), u.uv[1] = float(h) / float(tex_h);
    u.uv[2] = 0.5f / float(tex_w), u.uv[3] = 0.5f / float(tex_h);
    u.time[0] = float(double(now - start_ns_) / 1e9);
    u.time[1] = float(frames_);
    u.time[2] = frame_seconds_;
    std::copy_n(u.size, 2, u.input);
    std::copy_n(u.uv, 2, u.input + 2);
    SDL_GPUSampler* sampler = ctx_.sampler(true, true, true);
    SDL_GPUTexture* in = src;
    const bool have_depth = depth.texture && nearest_;
    u.depth[0] = depth.p22;
    u.depth[1] = depth.p23;
    u.depth[2] = have_depth ? 1.0f : 0.0f;
    const bool surfaces = depth.normals && depth.materials && nearest_;
    u.depth[3] = surfaces ? 1.f : 0.f;
    size_t k = 0;
    for (const Pass& p : passes_) {
        if (!p.pipeline || (p.source.state && p.state < 0)) continue;
        const int div = p.last_in_mod ? 1 : std::max(1, p.source.divisor);
        const bool update = p.source.state;
        auto* values = p.state >= 0 ? &history.states[size_t(p.state)] : nullptr;
        const int read = update ? 1 - bank : bank;
        const bool valid = values && (!update || serial > 0) && values->written[read] == serial - u64(update);
        auto* state = valid ? values->bank[read] : nullptr;
        u.availability[2] = state ? 1.f : 0.f;
        u.availability[3] = ctx_.accum_format() == GpuContext::kHdrFormat ? 1.f : 0.f;
        const int pw = update ? 1 : (w + div - 1) / div, ph = update ? 1 : (h + div - 1) / div;
        const SDL_GPUViewport viewport{0, 0, float(pw), float(ph), 0, 1};
        const SDL_Rect scissor{0, 0, pw, ph};
        u.output[0] = float(pw), u.output[1] = float(ph);
        u.output[2] = 1.f / float(pw), u.output[3] = 1.f / float(ph);
        SDL_GPUTexture* out = update ? target(*values, true) : ((k++ & 1) ? b : a);
        if (!out) continue;
        u.time[3] = !update && k == chain_.size() ? float(alpha) : 0.0f;
        // (the pass's own parameters: each mod gives its own)
        std::fill(std::begin(u.params), std::end(u.params), 0.0f);
        for (size_t i = 0; i < p.source.params.size() && i < size_t(kModShaderMaxParams); ++i) u.params[i] = p.source.params[i].second;
        SDL_GPUColorTargetInfo ct{};
        ct.texture = out;
        ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        ct.cycle = !update && cycle;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        if (!pass) return nullptr;
        SDL_SetGPUViewport(pass, &viewport);
        SDL_SetGPUScissor(pass, &scissor);
        SDL_BindGPUGraphicsPipeline(pass, p.pipeline);
        const SDL_GPUBufferBinding ib{indices_, 0};
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_16BIT);
        auto* prior = previous(p.history);
        u.availability[1] = prior ? 1.f : 0.f;
        // SDL requires contiguous slots. Fill gaps with the already-bound scene so a
        // high binding cannot pull unrelated textures into this pass.
        SDL_GPUTextureSamplerBinding sb[8];
        for (u32 i = 0; i < p.compiled.samplers; ++i) sb[i] = {src, sampler};
        const u32 reads = p.compiled.active_samplers;
        if (reads & 1u) sb[0] = {in, sampler};
        if ((reads & (1u << 2)) && have_depth) sb[2] = {depth.texture, nearest_};
        if ((reads & (1u << 3)) && scene) sb[3] = {scene, sampler};
        if ((reads & (1u << 4)) && prior) sb[4] = {prior, sampler};
        if ((reads & (1u << 5)) && state) sb[5] = {state, sampler};
        if ((reads & (1u << 6)) && surfaces) sb[6] = {depth.normals, nearest_};
        if ((reads & (1u << 7)) && surfaces) sb[7] = {depth.materials, nearest_};
        if (p.compiled.samplers) SDL_BindGPUFragmentSamplers(pass, 0, sb, p.compiled.samplers);
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
        if (p.compiled.view_members) SDL_PushGPUFragmentUniformData(cmd, 1, &context, sizeof(context));
        SDL_DrawGPUIndexedPrimitives(pass, 3, 1, 0, 0, 0);
        SDL_EndGPURenderPass(pass);
        if (update) {
            values->written[bank] = serial;
            continue; // preserve the preceding colour input
        }
        std::copy_n(u.output, 2, u.input);
        u.input[2] = div == 1 ? u.uv[0] : float(pw) / float(tex_w);
        u.input[3] = div == 1 ? u.uv[1] : float(ph) / float(tex_h);
        in = out;
        if (p.history >= 0 && p.last_in_mod) save(p.history, out);
    }
    if (scene_history_ >= 0) save(scene_history_, src);
    return in == src ? nullptr : in;
}

} // namespace gt3r::render
