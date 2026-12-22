#pragma once

// The "Building shaders" page as the game opens: while the 3D pipelines races and menus draw with are being built
// (GpuContext::warm_pipelines) and that will take a while, as on the first start after an install or an update of the game or
// the driver, the first screen of an open disc is held and this page shows how many are done. Skip, or any of its buttons,
// opens the game at once; the rest are then built behind it, and those a picture needs first stall a frame each. A start whose
// pipelines the driver kept is let through, the rest built while the menus play. Once a run.

#include "app/ui.h"
#include "render/gpu_context.h"

namespace gt3r {

class ShaderWait {
public:
    // A frame. `wanted`: a disc's first screen is on top and may be held. True while it is held: the screen gets no update, no
    // drawing and no events. Once it is let go, false from then on.
    bool frame(bool wanted, const render::WarmProgress& progress, const MenuInput& menu, double dt);
    bool active() const { return active_; }
    void on_event(const SDL_Event& e); // (pointer coordinates in UI units)
    void render(Ui& ui, bool touch); // `touch`: played by finger (a larger button, without a prompt)

    // GT3R_SHADER_WAIT (testing): the least milliseconds each pipeline takes, so that the page is seen on a fast computer; a
    // scripted run, which is never held otherwise, shows it too. 0 without it.
    static int test_delay_ms();

private:
    void let_go(const char* why);

    bool active_ = false, over_ = false, shown_ = false, tapped_ = false, pressed_ = false;
    double time_ = 0;    // held so far, seconds
    int done_before_ = 0; // the pipelines built when it began
    render::WarmProgress progress_;
    UiRect skip_;
};

} // namespace gt3r
