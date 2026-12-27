#pragma once

// The "Building shaders" page as the game opens: while the 3D pipelines races and menus draw with are being built
// (GpuContext::warm_pipelines) and that will take a while, as on the first start after an install or an update of the game or
// the driver, the first screen of an open disc is held and this page shows how many are done. Skip, or any of its buttons,
// opens the game at once; the rest are then built behind it, and those a picture needs first stall a frame each. The default
// lets quick starts finish behind the menus. UntilReady holds even a quick start, and later rebuilds too.

#include "app/ui.h"
#include "render/gpu_context.h"

namespace gt3r {

class ShaderWait {
public:
    enum class Policy { AllowBackground, UntilReady };
    explicit ShaderWait(Policy policy = Policy::AllowBackground) : policy_(policy) {}

    // A frame. `wanted`: a disc's first screen is on top and may be held. True while it is held: the screen gets no update, no
    // drawing and no events. Skip releases the current build.
    bool frame(bool wanted, const render::WarmProgress& progress, const MenuInput& menu, double dt);
    bool active() const { return active_; }
    void on_event(const SDL_Event& e); // (pointer coordinates in UI units)
    void render(Ui& ui);

    // GT3R_SHADER_WAIT (testing): the least milliseconds each pipeline takes, so that the page is seen on a fast computer; a
    // scripted run, which is never held otherwise, shows it too. 0 without it.
    static int test_delay_ms();

private:
    void let_go(const char* why);

    Policy policy_;
    bool active_ = false, over_ = false, shown_ = false, tapped_ = false, pressed_ = false;
    double time_ = 0;    // held so far, seconds
    int done_before_ = 0; // the pipelines built when it began
    render::WarmProgress progress_;
    Gesture gesture_;
    UiRect skip_;
};

} // namespace gt3r
