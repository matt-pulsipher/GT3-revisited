// Mouse steering (InputManager::MouseSteering, the mouse.x / mouse.y sources): parsed and written
// back, kept with the player's settings, and never steering without the game's window.

#include "test_framework.h"

#include "base/config.h"
#include "input/bindings.h"
#include "input/input_manager.h"

#include <cmath>

using namespace gt3r;

TEST(input_mouse_axis_source) {
    InputSource s;
    CHECK(InputSource::parse("mouse.x", s) && s.kind == InputSource::Kind::MouseAxis && s.code == 0);
    CHECK(s.to_string() == "mouse.x" && s.is_analog() && binding_set(s) == BindingSet::Keyboard);
    CHECK(InputSource::parse("mouse.y-", s) && s.code == 1 && s.half == InputSource::Half::Negative);
    CHECK(s.to_string() == "mouse.y-");
    CHECK(InputSource::parse("mouse.left", s) && s.kind == InputSource::Kind::Mouse);
    CHECK(!InputSource::parse("mouse.z", s) && !InputSource::parse("mouse.xx", s));
    // A whole stick axis takes it (it steers both ways), and it is the keyboard set's.
    std::vector<Binding> b = Binding::parse_line("LX", "mouse.x saturation=0.5");
    CHECK(b.size() == 1 && b[0].source.kind == InputSource::Kind::MouseAxis && b[0].options.saturation == 0.5f);
    Profile p;
    p.add("LX", "mouse.x");
    CHECK(p.keyboard_only());
}

TEST(input_mouse_steering_settings) {
    InputManager in;
    CHECK(in.mouse_steering(0) == InputManager::MouseSteering::Off && !in.any_mouse_steering());
    in.set_mouse_steering(0, InputManager::MouseSteering::Pedals);
    in.set_mouse_steering_width(0, 0.333f);
    CHECK(in.any_mouse_steering() && in.mouse_steering_width(0) == 0.33f);
    in.set_mouse_steering_width(0, 5.0f);
    CHECK(in.mouse_steering_width(0) == InputManager::kMouseWidthMax);
    in.set_mouse_steering_width(0, 0.4f);
    IniDocument cfg;
    in.save(cfg);
    CHECK(cfg.get("player1", "mouse_steering").value_or("") == "pedals");
    CHECK(cfg.get("player2", "mouse_steering").value_or("") == "off");
    InputManager again;
    again.load(cfg);
    CHECK(again.mouse_steering(0) == InputManager::MouseSteering::Pedals && again.mouse_steering_width(0) == 0.4f);
    CHECK(again.mouse_steering(1) == InputManager::MouseSteering::Off);
    // No window has the focus here: the mouse doesn't steer (straight ahead, no gas or brake).
    again.set_device_filter(0, InputManager::kKeyboardOnly);
    again.update(1.0 / 60);
    CHECK(std::fabs(again.race_pad(0).axis_fine(PadAxis::LX)) < 0.01f);
    CHECK(!again.race_pad(0).down(PadButton::Cross) && !again.race_pad(0).down(PadButton::Square));
    // "on" (hand-written) is Steer.
    IniDocument hand;
    hand.set("player1", "mouse_steering", "on");
    InputManager third;
    third.load(hand);
    CHECK(third.mouse_steering(0) == InputManager::MouseSteering::Steer && third.mouse_steering_width(0) == 0.5f);
}
