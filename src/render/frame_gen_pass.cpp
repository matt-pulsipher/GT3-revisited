#include "render/frame_gen.h"

#include "base/log.h"
#include "render/gamma_pass.h"
#include "render/gpu_context.h"
#include "render/shaders/generated/frame_gen_ui_frag.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace gt3r::render::frame_gen {

namespace {

// The pass between begin() and end(), for draw_scene.
FramePass* g_current = nullptr;
// What draw_scene did this frame: the picture without the interface drawn, and where (the targets' pixels).
bool g_scene = false;
SDL_Rect g_scene_rect{};

SDL_GPUTexture* make_target(SDL_GPUDevice* dev, int w, int h) {
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.format = GpuContext::kColorFormat;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = Uint32(w), ti.height = Uint32(h);
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    return SDL_CreateGPUTexture(dev, &ti);
}

} // namespace

bool setting_from_word(const std::string& word) {
    std::string w = word;
    for (char& c : w) c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return w == "on";
}

FramePass::FramePass(GpuContext& ctx) : ctx_(ctx), renderer_(ctx.renderer2d()) {}

FramePass::~FramePass() {
    if (g_current == this) g_current = nullptr;
    release();
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (state_) SDL_DestroyGPURenderState(state_);
#endif
    if (fs_) SDL_ReleaseGPUShader(ctx_.device(), fs_);
}

void FramePass::release() {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (state_) SDL_DestroyGPURenderState(state_); // (it holds hudless_ as its second sampler)
    state_ = nullptr;
#endif
    for (SDL_Texture** t : {&frame_tex_, &hudless_tex_, &ui_tex_})
        if (*t) SDL_DestroyTexture(*t), *t = nullptr;
    for (SDL_GPUTexture** t : {&frame_, &hudless_, &ui_})
        if (*t) SDL_ReleaseGPUTexture(ctx_.device(), *t), *t = nullptr;
    w_ = h_ = 0;
}

bool FramePass::ensure(int w, int h) {
    if (frame_tex_ && w == w_ && h == h_) return true;
    release();
#if SDL_VERSION_ATLEAST(3, 4, 0)
    SDL_GPUDevice* dev = ctx_.device();
    if (!fs_) fs_ = ctx_.create_shader(GT3R_SHADER_CODE(frame_gen_ui_frag), false, 2, 0);
    frame_ = make_target(dev, w, h), hudless_ = make_target(dev, w, h), ui_ = make_target(dev, w, h);
    if (frame_) frame_tex_ = wrap_texture(renderer_, frame_, w, h, SDL_TEXTUREACCESS_TARGET);
    if (hudless_) hudless_tex_ = wrap_texture(renderer_, hudless_, w, h, SDL_TEXTUREACCESS_TARGET);
    if (ui_) ui_tex_ = wrap_texture(renderer_, ui_, w, h, SDL_TEXTUREACCESS_TARGET);
    if (fs_ && hudless_) {
        const SDL_GPUTextureSamplerBinding scene{hudless_, ctx_.sampler(true, true, true)};
        SDL_GPURenderStateCreateInfo si{};
        si.fragment_shader = fs_;
        si.num_sampler_bindings = 1;
        si.sampler_bindings = &scene;
        state_ = SDL_CreateGPURenderState(renderer_, &si);
    }
    if (frame_tex_ && hudless_tex_ && ui_tex_ && state_) {
        for (SDL_Texture* t : {frame_tex_, hudless_tex_, ui_tex_}) SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
        w_ = w, h_ = h;
        return true;
    }
    LOG_WARN("Frame generation: no %dx%d targets: %s", w, h, SDL_GetError());
#endif
    release();
    failed_ = true; // (no frame generation this session)
    return false;
}

bool FramePass::begin(int w, int h) {
    g_scene = false;
    if (failed_ || ctx_.gles() || w <= 0 || h <= 0 || !wanted() || !available() || !ensure(w, h)) return false;
    outer_ = SDL_GetRenderTarget(renderer_);
    SDL_PropertiesID props = SDL_GetRendererProperties(renderer_);
    outer_window_ = SDL_GetPointerProperty(props, kWindowTargetProperty, nullptr);
    int lw = 0, lh = 0, tw = 0, th = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED, tmode = mode;
    SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode);
    // The picture without the interface starts black each frame; View3D draws into it (draw_scene).
    for (SDL_Texture* t : {hudless_tex_, frame_tex_}) {
        SDL_SetRenderTarget(renderer_, t);
        SDL_GetRenderLogicalPresentation(renderer_, &tw, &th, &tmode); // (each target keeps its own)
        if (tw != lw || th != lh || tmode != mode) SDL_SetRenderLogicalPresentation(renderer_, lw, lh, mode);
    }
    SDL_SetRenderTarget(renderer_, hudless_tex_);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    SDL_SetRenderTarget(renderer_, frame_tex_);
    SDL_SetPointerProperty(props, kWindowTargetProperty, frame_tex_);
    g_current = this;
    return true;
}

void draw_scene(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_FRect& src, const SDL_FRect& dst) {
    FramePass* pass = g_current;
    if (!pass || !texture) return;
    // Into the picture without the interface, as into the frame: the same target size, presentation and scaling.
    SDL_Texture* target = SDL_GetRenderTarget(renderer);
    SDL_Rect clip{};
    const bool clipped = SDL_RenderClipEnabled(renderer) && SDL_GetRenderClipRect(renderer, &clip);
    SDL_SetRenderTarget(renderer, pass->hudless_target());
    if (clipped) SDL_SetRenderClipRect(renderer, &clip);
    SDL_RenderTexture(renderer, texture, &src, &dst);
    if (clipped) SDL_SetRenderClipRect(renderer, nullptr);
    // Where it lies in the targets' pixels: the logical presentation's rectangle and scale.
    SDL_FRect area{};
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode);
    float sx = 1.0f, sy = 1.0f;
    if (mode != SDL_LOGICAL_PRESENTATION_DISABLED && lw > 0 && lh > 0 && SDL_GetRenderLogicalPresentationRect(renderer, &area))
        sx = area.w / float(lw), sy = area.h / float(lh);
    SDL_SetRenderTarget(renderer, target);
    const int x0 = int(std::floor(area.x + dst.x * sx)), y0 = int(std::floor(area.y + dst.y * sy));
    const int x1 = int(std::ceil(area.x + (dst.x + dst.w) * sx)), y1 = int(std::ceil(area.y + (dst.y + dst.h) * sy));
    const SDL_Rect r{std::max(x0, 0), std::max(y0, 0), 0, 0};
    g_scene_rect = {r.x, r.y, std::min(x1, pass->width()) - r.x, std::min(y1, pass->height()) - r.y};
    g_scene = g_scene_rect.w > 0 && g_scene_rect.h > 0;
}

void FramePass::end() {
    if (g_current != this) return;
    g_current = nullptr;
    SDL_PropertiesID props = SDL_GetRendererProperties(renderer_);
    SDL_SetPointerProperty(props, kWindowTargetProperty, outer_window_);
    // The interface's mask: the frame, one to one, through frame_gen_ui.frag.
    SDL_SetRenderTarget(renderer_, ui_tex_);
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_SetRenderLogicalPresentation(renderer_, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    const SDL_Rect whole{0, 0, w_, h_};
    SDL_SetRenderClipRect(renderer_, &whole);
    SDL_SetTextureBlendMode(frame_tex_, SDL_BLENDMODE_NONE);
#if SDL_VERSION_ATLEAST(3, 4, 0)
    SDL_SetGPURenderState(renderer_, state_);
    SDL_RenderTexture(renderer_, frame_tex_, nullptr, nullptr);
    SDL_SetGPURenderState(renderer_, nullptr);
#endif
    SDL_SetRenderClipRect(renderer_, nullptr);
    // The frame onto the target begin() found, over all of it in pixels.
    SDL_SetRenderTarget(renderer_, outer_);
    SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode);
    SDL_SetRenderLogicalPresentation(renderer_, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderClipRect(renderer_, &whole);
    // GT3R_FRAME_GEN_SHOW=ui | scene: the interface's mask or the picture without the interface shown instead, for checks.
    static const char* const show = SDL_getenv("GT3R_FRAME_GEN_SHOW");
    SDL_Texture* shown = frame_tex_;
    if (show && std::string(show) == "ui") shown = ui_tex_;
    else if (show && std::string(show) == "scene") shown = hudless_tex_;
    SDL_SetTextureBlendMode(shown, SDL_BLENDMODE_NONE);
    SDL_RenderTexture(renderer_, shown, nullptr, nullptr);
    SDL_SetRenderClipRect(renderer_, nullptr);
    SDL_SetRenderLogicalPresentation(renderer_, lw, lh, mode);
    present(hudless_, ui_, w_, h_, g_scene ? &g_scene_rect : nullptr);
}

} // namespace gt3r::render::frame_gen
