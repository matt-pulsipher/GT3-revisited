#include "app/shader_wait.h"

#include "app/landscape.h"
#include "base/log.h"

#include <algorithm>

namespace gt3r {

namespace {

constexpr double kMeasure = 0.4; // black until then, while the pipelines' pace tells how long they will take
constexpr double kLong = 5;      // seconds left that the page is worth; less is built behind the opening and the menus
constexpr double kDeaf = 0.8;    // the press that chose the disc does not skip the page

std::string grouped(int n) { // 1,204
    std::string s = std::to_string(n);
    for (int at = int(s.size()) - 3; at > 0; at -= 3) s.insert(size_t(at), ",");
    return s;
}

} // namespace

int ShaderWait::test_delay_ms() { return render::GpuContext::warm_test_delay_ms(); }

void ShaderWait::let_go(const char* why) {
    active_ = false, over_ = true;
    LOG_INFO("Building shaders: %s after %.1f s, %d of %d built", why, time_, progress_.done, progress_.total);
}

bool ShaderWait::frame(bool wanted, const render::WarmProgress& progress, const MenuInput& menu, double dt) {
    if (policy_ == Policy::UntilReady) {
        // Skip applies only to this list. An MSAA change can replace it before we ever see it finish.
        if ((active_ || over_) && progress.generation != progress_.generation) *this = ShaderWait(policy_);
        if (over_ && (progress_.ready() || progress.ready())) *this = ShaderWait(policy_);
        if (!active_ && progress.ready()) return false;
    }
    if (over_ || !wanted) return active_ = false;
    progress_ = progress;
    if (!active_) active_ = true, done_before_ = progress.done;
    else time_ += dt;
    if (progress.ready()) return let_go("done"), false;
    if (!shown_ && time_ >= kMeasure) {
        const double pace = double(progress.done - done_before_) / time_; // pipelines a second
        if (policy_ == Policy::AllowBackground && double(progress.total - progress.done) < pace * kLong) return let_go("left to the background"), false;
        shown_ = true;
    }
    const bool button = menu.pressed(PadButton::Cross) || menu.pressed(PadButton::Circle) || menu.pressed(PadButton::Triangle) ||
                        menu.pressed(PadButton::Start);
    if (shown_ && (tapped_ || (button && time_ > kDeaf))) return let_go("skipped"), false;
    return true;
}

void ShaderWait::on_event(const SDL_Event& e) {
    switch (gesture_.feed(e)) {
    case Gesture::Result::Down:
        pressed_ = skip_.contains(gesture_.x(), gesture_.y());
        break;
    case Gesture::Result::Tap:
        if (pressed_ && skip_.contains(gesture_.x(), gesture_.y())) tapped_ = true;
        [[fallthrough]];
    case Gesture::Result::DragStart:
    case Gesture::Result::Up:
        pressed_ = false;
        break;
    default: break;
    }
}

void ShaderWait::render(Ui& ui) {
    if (!shown_) {
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 255});
        return;
    }
    const auto& p = ui.palette();
    const UiRect safe = ui.safe();
    const float w = std::min(safe.w - 32, 360.0f);
    const float cx = std::floor(safe.x + safe.w / 2);
    const float x = std::floor(cx - w / 2), y = std::floor(safe.y + safe.h / 2);
    ui.gradient({0, 0, ui.width(), ui.height()}, p.deep, p.dark);
    ui.label({x, y - 68, w, 34}, "Building shaders", 24, p.ink, .5f, FontFace::Title);
    ui.fill(x, y - 20, w, 6, p.panel);
    const float progress = std::clamp(float(progress_.done) / float(std::max(1, progress_.total)), 0.f, 1.f);
    ui.fill(x, y - 20, std::round(w * progress), 6, p.bright);
    ui.label({x, y - 10, w, 30}, grouped(progress_.done) + " / " + grouped(progress_.total), 17, p.muted, .5f);
    skip_ = {cx - 72, y + 30, 144, ui.touch() ? 48.0f : 38.0f};
    menu_button(ui, skip_, ui.touch() ? "Skip" : "{Cross}  Skip", pressed_);
}

} // namespace gt3r
