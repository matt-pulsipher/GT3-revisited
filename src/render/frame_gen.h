#pragma once

// NVIDIA DLSS Frame Generation (DLSS 3) with NVIDIA Reflex, in GT3R_DLSS builds (render/dlss.h), on GPUs that have it
// (GeForce RTX 40 and later, RTX Ada and later): Streamline makes a picture between two of the game's at their
// presentation, from the game's pictures, their depth and motion. Off everywhere else, and outside the races.
//
// The game's part, each frame:
//   - begin_frame() first (Reflex's sleep and the frame's markers; the same frame for DLSS and the presentation), and
//     marker() at the simulation's end, around the submission of the rendering and around SDL_RenderPresent;
//   - FramePass::begin() after the 2D renderer's target is chosen: the frame is drawn into a target of the window's size;
//     View3D puts its picture into a second one, without the interface (draw_scene); FramePass::end() draws the frame
//     onto the window and works out where the interface is (shaders/frame_gen_ui.frag: where the two pictures differ),
//     so that Streamline leaves it as drawn instead of moving it between frames;
//   - DLSS's own tags of the scene's depth and motion serve it too (dlss::evaluate): frame generation needs the
//     Upscaler at NVIDIA DLSS (DLAA counts).
// A frame without the race's picture (menus, loading pages) turns frame generation off.

#include <SDL3/SDL.h>

#include <string>

struct SDL_GPURenderState;

namespace gt3r::render {

class GpuContext;

namespace frame_gen {

// [video] frame_generation = off | on (default off).
bool setting_from_word(const std::string& word);

// The GPU and its driver can generate frames (and DLSS runs: render/dlss.h).
bool available();
// Why not ("" when it can), as a sentence and in a few words.
const char* unavailable_reason();
const char* unavailable_tag();

// The player's choice this session (App: from the settings); it acts while a race's picture is drawn.
void set_wanted(bool on);
bool wanted();

// The frame's beginning: a new frame for Streamline, Reflex's sleep, the simulation's start.
void begin_frame();
enum class Marker { SimulationEnd, RenderSubmitStart, RenderSubmitEnd, PresentStart, PresentEnd };
void marker(Marker m);

// View3D: its picture, just drawn into the frame at `dst` (the renderer's coordinates), drawn the same way into the
// picture without the interface. Nothing when no FramePass is on.
void draw_scene(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_FRect& src, const SDL_FRect& dst);

// FramePass::end's: the frame's picture without the interface and the interface's mask (w x h, the window's pixels,
// both in their default layouts), and where the scene lies in them (null: no race picture this frame, nothing to
// generate from).
void present(SDL_GPUTexture* hudless, SDL_GPUTexture* ui, int w, int h, const SDL_Rect* scene);

// What Streamline shows, for the log and the stats: the pictures presented and the latency Reflex measures.
struct Stats {
    double shown_per_second = 0;    // the pictures on the display (the game's and the generated ones)
    double rendered_per_second = 0; // the game's own
    double latency_ms = 0;          // Reflex: from the simulation's start to the end of the GPU's rendering, mean
    bool on = false;                // frame generation ran over the period
};
// The last period's (about two seconds), false before the first.
bool stats(Stats& out);

// The frame drawn through two targets of the window's size (see above).
class FramePass {
public:
    explicit FramePass(GpuContext& ctx);
    ~FramePass();
    FramePass(const FramePass&) = delete;
    FramePass& operator=(const FramePass&) = delete;

    // Points the 2D renderer at the frame target (w x h, the window's pixels), with the current target's logical
    // presentation. False when frame generation is not wanted or cannot run: the frame goes on as usual.
    bool begin(int w, int h);
    // Back to the target begin() found: the frame drawn onto it, the interface's mask made, and Streamline told what
    // to generate from (or, without the race's picture this frame, to generate nothing).
    void end();

    // (draw_scene's)
    SDL_Texture* hudless_target() const { return hudless_tex_; }
    int width() const { return w_; }
    int height() const { return h_; }

private:
    bool ensure(int w, int h);
    void release();

    GpuContext& ctx_;
    SDL_Renderer* renderer_;
    int w_ = 0, h_ = 0;
    bool failed_ = false;
    SDL_GPUTexture *frame_ = nullptr, *hudless_ = nullptr, *ui_ = nullptr;
    SDL_Texture *frame_tex_ = nullptr, *hudless_tex_ = nullptr, *ui_tex_ = nullptr;
    SDL_GPUShader* fs_ = nullptr;
    SDL_GPURenderState* state_ = nullptr;
    SDL_Texture* outer_ = nullptr;     // the target begin() found (the window, or the gamma pass's)
    void* outer_window_ = nullptr;     // render/gamma_pass.h's kWindowTargetProperty when begin() came
};

} // namespace frame_gen
} // namespace gt3r::render
