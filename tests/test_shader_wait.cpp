// The "Building shaders" page as the game opens (app/shader_wait.h): when it holds the game, and what ends it.
#include "app/shader_wait.h"
#include "test_framework.h"

using namespace gt3r;
using render::WarmProgress;

namespace {

constexpr double kFrame = 1.0 / 60;

MenuInput pressing(PadButton b) {
    MenuInput m;
    PadState pad;
    pad.connected = true;
    m.update(pad, kFrame);
    pad.buttons = u16(1u << unsigned(b)), pad.pressure[size_t(b)] = 255;
    m.update(pad, kFrame);
    return m;
}

} // namespace

TEST(shader_wait_holds_the_game_while_its_pipelines_build) {
    ShaderWait w;
    const MenuInput none;
    CHECK(!w.frame(false, {0, 1000}, none, kFrame)); // (no disc open yet)
    for (int i = 0; i < 99; ++i) CHECK(w.frame(true, {10 + i, 1000}, none, 0.1)); // (10 a second)
    CHECK(w.active());
    CHECK(!w.frame(true, {1000, 1000}, none, kFrame));
    CHECK(!w.active());
    CHECK(!w.frame(true, {0, 1000}, none, kFrame)); // (a new list, after a change of MSAA: once a run)
}

TEST(shader_wait_lets_a_quick_build_through) {
    const MenuInput none;
    ShaderWait nothing;
    CHECK(!nothing.frame(true, {0, 0}, none, kFrame)); // (nothing is built ahead on OpenGL ES)
    ShaderWait quick; // (500 a second: the rest within 2 s)
    int done = 0, frames = 0;
    while (frames < 100 && quick.frame(true, {done, 1200}, none, 0.1)) done += 50, ++frames;
    CHECK(frames >= 2 && frames <= 5);
    CHECK(!quick.frame(true, {done, 1200}, none, 0.1));
}

TEST(shader_wait_skip) {
    ShaderWait w;
    const MenuInput none, cross = pressing(PadButton::Cross);
    CHECK(cross.pressed(PadButton::Cross));
    CHECK(w.frame(true, {10, 1000}, cross, kFrame)); // (the press that chose the disc)
    CHECK(w.frame(true, {11, 1000}, none, 1.0));
    CHECK(!w.frame(true, {12, 1000}, cross, kFrame));
    CHECK(!w.frame(true, {13, 1000}, none, kFrame));
}

TEST(shader_wait_until_ready_holds_quick_builds_and_rebuilds) {
    ShaderWait w(ShaderWait::Policy::UntilReady);
    CHECK(!w.frame(true, {0, 0}, {}, kFrame));
    CHECK(w.frame(true, {0, 1200}, {}, kFrame));
    CHECK(w.frame(true, {1100, 1200}, {}, 0.5));
    CHECK(w.frame(true, {1199, 1200}, {}, kFrame));
    CHECK(!w.frame(true, {1200, 1200}, {}, kFrame));
    CHECK(w.frame(true, {1, 1800}, {}, kFrame));
    CHECK(!w.frame(true, {1000, 1800}, pressing(PadButton::Cross), 1.0));
    CHECK(!w.frame(true, {1200, 1800}, {}, kFrame)); // Skip lasts until this build completes.
    CHECK(!w.frame(true, {1800, 1800}, {}, kFrame));
    CHECK(w.frame(true, {1, 1200}, {}, kFrame));
}
