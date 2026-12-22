#include "app/shader_wait.h"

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
    if (over_ || !wanted) return active_ = false;
    progress_ = progress;
    if (!active_) active_ = true, done_before_ = progress.done;
    else time_ += dt;
    if (progress.ready()) return let_go("done"), false;
    if (!shown_ && time_ >= kMeasure) {
        const double pace = double(progress.done - done_before_) / time_; // pipelines a second
        if (double(progress.total - progress.done) < pace * kLong) return let_go("left to the background"), false;
        shown_ = true;
    }
    const bool button = menu.pressed(PadButton::Cross) || menu.pressed(PadButton::Circle) || menu.pressed(PadButton::Triangle) ||
                        menu.pressed(PadButton::Start);
    if (tapped_ || (button && time_ > kDeaf)) return let_go("skipped"), false;
    return true;
}

void ShaderWait::on_event(const SDL_Event& e) {
    const PointerEvent p = pointer_event(e);
    if (p.kind == PointerEvent::Kind::Down) pressed_ = skip_.contains(p.x, p.y);
    else if (p.kind == PointerEvent::Kind::Up) tapped_ = tapped_ || (pressed_ && skip_.contains(p.x, p.y)), pressed_ = false;
}

void ShaderWait::render(Ui& ui, bool touch) {
    ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 255});
    if (!shown_) return;
    const float w = std::floor(std::min(ui.width() - 48, 300.0f)), x = std::floor((ui.width() - w) / 2);
    const float bh = touch ? 38.0f : 24.0f, bw = touch ? 120.0f : 90.0f;
    const float title = 2 * Ui::kTitleCap, h = title + 18 + 6 + 12 + Ui::kChar + 24 + bh;
    float y = std::floor((ui.height() - h) / 2);
    const std::string_view name = "Building shaders";
    ui.text_big(std::floor((ui.width() - Ui::text_width(name, 2)) / 2), y, name, 2);
    y += title + 18;
    ui.bar(x, y, w, 6, float(progress_.done) / float(std::max(1, progress_.total)), colors::kAccent);
    y += 6 + 12;
    ui.text_center(y, grouped(progress_.done) + " / " + grouped(progress_.total), colors::kDim);
    y += Ui::kChar + 24;
    skip_ = {std::floor((ui.width() - bw) / 2), y, bw, bh};
    ui.button(skip_, touch ? "Skip" : "{Cross} Skip", false, pressed_);
}

} // namespace gt3r
