// On-screen touch controls (input/touch_controls.h): layout hit-testing, pad
// output, visibility rules and the merge into InputManager.

#include "test_framework.h"

#include "app/menu_widgets.h"
#include "app/screen_touch_overlay.h"
#include "app/ui.h"
#include "base/config.h"
#include "input/input_manager.h"
#include "input/touch_controls.h"
#include "race/controls.h"
#include "race/interp.h"
#include "render/frame_rate.h"
#include "sim/exact/pad_read.h"

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <cmath>

using namespace gt3r;

namespace {

using Widget = TouchControls::Widget;

const Widget* find_widget(const TouchControls& t, Widget::Kind kind, PadButton b = PadButton::Count) {
    for (const Widget& w : t.widgets())
        if (w.kind == kind && (b == PadButton::Count || w.button == b)) return &w;
    return nullptr;
}

TouchControls driving(TouchConfig cfg = {}) {
    TouchControls t;
    t.configure(cfg);
    t.set_layout(TouchLayout::Driving);
    return t;
}

} // namespace

// The VR controllers' menu layout (B back, Y Circle) on their pad alone: a real pad in the same
// VR build keeps the pad's, and races are the same on both.
TEST(input_vr_pad_menu_layout) {
    auto reads = [](const Profile& p, const char* target) {
        PadTarget t;
        PadTarget::parse(target, t);
        for (const Binding& b : p.bindings)
            if (b.target == t) return b.source.to_string();
        return std::string();
    };
    constexpr DeviceKind Pad = DeviceKind::Pad;
    constexpr BindingSet Ctl = BindingSet::Controller;
    PlayerBindings b;
    CHECK(reads(b.set(Pad, false, Ctl), "Circle") == "pad.east" && reads(b.set(Pad, false, Ctl), "Triangle") == "pad.north");
    const std::string race_circle = reads(b.set(Pad, true, Ctl), "Circle");
    b.vr_pad = true;
    CHECK(reads(b.set(Pad, false, Ctl), "Circle") == "pad.north" && reads(b.set(Pad, false, Ctl), "Triangle") == "pad.east");
    CHECK(reads(b.set(Pad, true, Ctl), "Circle") == race_circle);
    CHECK(reads(b.set(DeviceKind::Wheel, false, Ctl), "R1") == "joy.button4"); // a wheel keeps its own
    b.race_layout = "gt3"; // the race reads the menu pad
    CHECK(reads(b.set(Pad, true, Ctl), "Circle") == "pad.north");
}

TEST(touch_hidden_until_touched) {
    TouchControls t = driving();
    CHECK(!t.visible());
    t.update(0.016, 0);
    CHECK(!t.pad().connected);
    const Widget* gas = find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    CHECK(gas != nullptr);
    // The first touch both shows the controls and acts.
    CHECK(t.finger_down(1, gas->x + gas->w / 2, gas->y + gas->h / 2, 1.0f));
    CHECK(t.visible());
    t.update(0.016, 0);
    CHECK(t.pad().connected);
    CHECK(t.pad().down(PadButton::Cross));
    // Gamepad / keyboard input hides them and releases everything.
    t.note_other_input();
    CHECK(!t.visible());
    t.update(0.016, 0);
    CHECK(!t.pad().down(PadButton::Cross));
    CHECK(!t.pad().connected);
}

// Issue 283: while a replay plays the menu controls fade out after kFadeDelay without a touch;
// a touch then only brings them back, and a finger held on them keeps them shown.
TEST(touch_fade_while_watching) {
    TouchControls t;
    t.configure({});
    t.set_layout(TouchLayout::Menu);
    t.note_touch();
    const Widget* start = find_widget(t, Widget::Kind::Button, PadButton::Start);
    CHECK(start != nullptr);
    const float sx = start->x + (start->shape == Widget::Shape::Rect ? start->w / 2 : 0);
    const float sy = start->y + (start->shape == Widget::Shape::Rect ? start->h / 2 : 0);
    t.set_fade(true);
    auto run = [&](double s) {
        for (double e = 0; e < s; e += 0.05) t.update(0.05, 0);
    };
    run(TouchControls::kFadeDelay - 0.2);
    CHECK(t.alpha() == 1.0f && !t.faded_out()); // shown for a while first
    run(0.2 + TouchControls::kFadeOut + 0.1);
    CHECK(t.alpha() == 0.0f && t.faded_out());
    CHECK(t.visible()); // (still laid out: the HUD keeps its place)
    // Faded out: a tap anywhere is the overlay's and presses nothing.
    CHECK(t.hit(320, 100));
    CHECK(t.finger_down(1, sx, sy, 1.0f));
    t.finger_up(1);
    t.update(0.05, 0);
    CHECK(!t.pad().down(PadButton::Start));
    CHECK(t.alpha() > 0.0f && !t.faded_out());
    run(TouchControls::kFadeIn);
    CHECK(t.alpha() == 1.0f);
    // Shown again: the controls work, and a held finger keeps them from fading.
    CHECK(!t.hit(320, 100));
    CHECK(t.finger_down(2, sx, sy, 1.0f));
    run(TouchControls::kFadeDelay + TouchControls::kFadeOut + 1);
    CHECK(t.pad().down(PadButton::Start));
    CHECK(t.alpha() == 1.0f);
    t.finger_up(2);
    run(TouchControls::kFadeDelay + TouchControls::kFadeOut + 0.1);
    CHECK(t.faded_out());
    // Leaving the replay (its pause menu, the race's results) shows them at once.
    t.set_fade(false);
    CHECK(t.alpha() == 1.0f && !t.faded_out());
}

TEST(touch_modes) {
    TouchConfig cfg;
    cfg.mode = TouchConfig::Mode::On;
    TouchControls on = driving(cfg);
    CHECK(on.visible());
    cfg.mode = TouchConfig::Mode::Off;
    TouchControls off = driving(cfg);
    off.note_touch();
    CHECK(!off.visible());
    CHECK(!off.finger_down(1, 600, 300, 1.0f));
    TouchControls none;
    none.note_touch();
    CHECK(!none.visible()); // TouchLayout::None
}

TEST(touch_pedal_pressure_from_position) {
    TouchControls t = driving();
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    t.finger_down(1, gas.x + gas.w / 2, gas.y + gas.h - 1, 1.0f); // bottom edge
    t.update(0.016, 0);
    u8 low = t.pad().press(PadButton::Cross);
    t.finger_move(1, gas.x + gas.w / 2, gas.y + 2, 1.0f); // top
    t.update(0.016, 0);
    u8 high = t.pad().press(PadButton::Cross);
    CHECK(low > 60 && low < 120); // pedal_min 0.35
    CHECK(high == 255);
    CHECK(t.pad().down(PadButton::Cross));

    TouchConfig full;
    full.pedals = TouchConfig::Pedals::Full;
    TouchControls f = driving(full);
    f.finger_down(1, gas.x + gas.w / 2, gas.y + gas.h - 1, 0.2f);
    f.update(0.016, 0);
    CHECK(f.pad().press(PadButton::Cross) == 255);

    TouchConfig area;
    area.pedals = TouchConfig::Pedals::Area;
    TouchControls a = driving(area);
    a.finger_down(1, gas.x + gas.w / 2, gas.y + 2, 0.6f);
    a.update(0.016, 0);
    CHECK(std::abs(int(a.pad().press(PadButton::Cross)) - 153) <= 1);
}

TEST(touch_slide_between_pedals) {
    TouchControls t = driving();
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    const Widget brake = *find_widget(t, Widget::Kind::Pedal, PadButton::Square);
    t.finger_down(7, brake.x + brake.w / 2, brake.y + brake.h / 2, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Square));
    CHECK(!t.pad().down(PadButton::Cross));
    t.finger_move(7, gas.x + gas.w / 2, gas.y + gas.h / 2, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross));
    CHECK(!t.pad().down(PadButton::Square));
    t.finger_up(7);
    t.update(0.016, 0);
    CHECK(t.pad().buttons == 0);
}

// The app's extra button (set_extra_button): none by default; once set, above shift down, clear of
// the other controls at every size, and held it holds that extra control on player 1's pads.
TEST(touch_extra_button) {
    TouchControls t = driving();
    const auto extra_widget = [](const TouchControls& c) -> const Widget* {
        for (const Widget& w : c.widgets())
            if (std::string_view(w.key) == "drive.extra") return &w;
        return nullptr;
    };
    CHECK(!extra_widget(t) && t.extra_button() == -1);
    const size_t before = t.widgets().size();
    t.set_extra_button(2, "X");
    CHECK(t.widgets().size() == before + 1 && t.extra_button() == 2);
    const Widget ex = *extra_widget(t);
    const Widget down = *find_widget(t, Widget::Kind::Button, PadButton::L2);
    CHECK(ex.extra == 2 && ex.label == "X" && !ex.hidden);
    CHECK(ex.x == down.x && ex.y + ex.w * 1.2f < down.y - down.w * 1.2f); // above shift down, the touch areas apart
    for (float size : {0.6f, 1.0f, 1.4f, 1.6f}) {
        TouchConfig cfg;
        cfg.size = size;
        TouchControls z = driving(cfg);
        z.set_extra_button(2, "X");
        const Widget e = *extra_widget(z);
        CHECK(e.y - e.w >= 14);
        for (const Widget& w : z.widgets()) {
            if (w.kind == Widget::Kind::Steering || &w == extra_widget(z)) continue;
            const float hr = e.w * 1.2f;
            if (w.shape == Widget::Shape::Circle) CHECK(std::hypot(w.x - e.x, w.y - e.y) > hr + w.w * 1.2f);
            else CHECK(e.y + hr < w.y || e.x + hr < w.x || e.x - hr > w.x + w.w || e.y - hr > w.y + w.h);
        }
    }

    CHECK(t.finger_down(1, ex.x, ex.y, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().extra_down(2) && !t.pad().extra_down(0) && t.pad().buttons == 0);
    InputManager input;
    input.set_overlay(0, t.pad());
    input.update(0.016);
    CHECK(input.race_pad(0).extra_down(2) && input.pad(0).extra_down(2));
    // Taken away while held: the finger keeps nothing, and the pad holds nothing.
    t.set_extra_button(-1, "");
    t.update(0.016, 0);
    CHECK(!extra_widget(t) && t.pad().extra == 0 && t.widgets().size() == before);
    // Its placement is kept in config.ini like the rest.
    TouchConfig cfg = TouchConfig::load(IniDocument::parse("[touch]\ndrive.extra = hidden\n"));
    CHECK(cfg.hidden("drive.extra"));
    IniDocument ini;
    cfg.save(ini);
    CHECK(ini.get("touch", "drive.extra") == std::optional<std::string>("hidden"));
}

// The ghost's and the racing line's buttons (set_switches): each there only when asked for, over the steering, the
// line's above the ghost's and one alone in the upper place, on the screen and clear of the other controls' touch areas at every size, hand, screen and
// way to steer; the area left for the race display is the same with them.
TEST(touch_ghost_and_line_buttons) {
    const auto by_key = [](const TouchControls& c, std::string_view key) -> const Widget* {
        for (const Widget& w : c.widgets())
            if (key == w.key) return &w;
        return nullptr;
    };
    for (float size : {0.6f, 1.0f, 1.3f, 1.6f})
        for (bool left_handed : {false, true})
            for (bool drag : {false, true})
                for (float side : {0.0f, 70.0f})
                    for (int extra : {-1, 0}) {
                        TouchConfig cfg;
                        cfg.size = size, cfg.left_handed = left_handed;
                        cfg.steering = drag ? TouchConfig::Steering::Drag : TouchConfig::Steering::Buttons;
                        TouchControls t = driving(cfg);
                        t.set_screen(-side, 0, 640 + side, 360);
                        t.set_extra_button(extra, "X");
                        t.note_touch();
                        CHECK(!by_key(t, "drive.ghost") && !by_key(t, "drive.line"));
                        const TouchRect area = t.safe_area();
                        t.set_switches({.ghost = true});
                        CHECK(by_key(t, "drive.ghost") && !by_key(t, "drive.line"));
                        const Widget alone = *by_key(t, "drive.ghost");
                        t.set_switches({.ghost = true, .line = true});
                        const TouchRect with = t.safe_area();
                        CHECK(with.x == area.x && with.y == area.y && with.w == area.w && with.h == area.h);
                        const Widget *g = by_key(t, "drive.ghost"), *l = by_key(t, "drive.line");
                        CHECK(g && l);
                        if (!g || !l) continue;
                        CHECK(l->x == g->x && l->y < g->y && (left_handed ? l->x > 480 : l->x < 160));
                        CHECK(alone.x == l->x && alone.y == l->y);
                        for (const Widget* b : {g, l}) {
                            const float hr = b->w * 1.2f;
                            CHECK(b->x - b->w >= -side && b->x + b->w <= 640 + side && b->y - b->w >= 0);
                            for (const Widget& w : t.widgets()) {
                                if (w.kind == Widget::Kind::Steering || &w == b) continue;
                                if (w.shape == Widget::Shape::Circle) CHECK(std::hypot(w.x - b->x, w.y - b->y) > hr + w.w * 1.2f);
                                else CHECK(b->y + hr <= w.y || b->y - hr >= w.y + w.h || b->x + hr <= w.x || b->x - hr >= w.x + w.w);
                            }
                        }
                    }

    // Pressed once a tap, and nothing on the pad. A finger sliding onto one presses nothing.
    TouchControls t = driving();
    t.set_switches({.ghost = true, .line = true});
    const Widget ghost = *by_key(t, "drive.ghost"), line = *by_key(t, "drive.line");
    CHECK(t.finger_down(1, ghost.x, ghost.y, 1.0f));
    t.finger_up(1);
    t.update(0.016, 0);
    CHECK(t.action_pressed(TouchAction::Ghost) && !t.action_pressed(TouchAction::Line) && t.pad().buttons == 0);
    t.update(0.016, 0);
    CHECK(!t.action_pressed(TouchAction::Ghost));
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    CHECK(t.finger_down(1, gas.x + 5, gas.y + 5, 1.0f));
    t.finger_move(1, ghost.x, ghost.y, 1.0f);
    t.update(0.016, 0);
    CHECK(!t.action_held(TouchAction::Ghost) && t.pad().down(PadButton::Cross));

    // Gray while what it switches is hidden, with the finger that switched it still on it.
    CHECK(!by_key(t, "drive.ghost")->off && !by_key(t, "drive.line")->off);
    CHECK(t.finger_down(3, ghost.x, ghost.y, 1.0f));
    t.update(0.016, 0);
    t.set_switches({.ghost = true, .line = true, .ghost_off = true});
    t.update(0.016, 0);
    CHECK(by_key(t, "drive.ghost")->off && !by_key(t, "drive.line")->off);
    CHECK(t.action_held(TouchAction::Ghost) && !t.action_pressed(TouchAction::Ghost)); // (not pressed again)
    t.finger_up(3);

    // Buttons that come and go leave the other fingers on theirs; one on the button that went holds nothing.
    t.set_extra_button(2, "X");
    CHECK(t.finger_down(2, line.x, line.y, 1.0f));
    t.set_switches({.line = true});
    t.set_extra_button(-1, "");
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross) && t.action_held(TouchAction::Line));
    t.set_switches({});
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross) && !t.action_held(TouchAction::Line));
}

// The layout editor places each on its own, left-handed too, and config.ini keeps it.
TEST(touch_ghost_and_line_placement) {
    for (bool left_handed : {false, true}) {
        TouchConfig cfg;
        cfg.left_handed = left_handed;
        TouchControls t = driving(cfg);
        t.set_switches({.ghost = true, .line = true});
        const TouchRect line = t.group_bounds("drive.line");
        cfg.set_placement("drive.ghost", t.placement_at("drive.ghost", 250, 150));
        IniDocument ini;
        cfg.save(ini);
        t.configure(TouchConfig::load(ini));
        const TouchRect g = t.group_bounds("drive.ghost"), l = t.group_bounds("drive.line");
        CHECK(std::fabs(g.x + g.w / 2 - 250) <= 1 && std::fabs(g.y + g.h / 2 - 150) <= 1);
        CHECK(l.x == line.x && l.y == line.y);
    }
    const TouchConfig cfg = TouchConfig::load(IniDocument::parse("[touch]\ndrive.ghost = hidden\n"));
    CHECK(cfg.hidden("drive.ghost") && !cfg.hidden("drive.line"));
}

// Reverse: GT3's back input (Triangle, held) on its own button above shift up, away from the thumb
// on the pedals. A finger put down on it reverses; one sliding onto it never does, and one on it can
// slide onto the pedals.
TEST(touch_reverse_button) {
    TouchControls t = driving();
    const Widget rev = *find_widget(t, Widget::Kind::Button, PadButton::Triangle);
    const Widget up = *find_widget(t, Widget::Kind::Button, PadButton::R2);
    const Widget brake = *find_widget(t, Widget::Kind::Pedal, PadButton::Square);
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    CHECK(std::string_view(rev.key) == "drive.reverse" && !rev.hidden);
    CHECK(rev.x == up.x && rev.y + rev.w * 1.2f < up.y - up.w * 1.2f); // above shift up, the touch areas apart
    CHECK(rev.y - rev.w > 100); // under the race's lap list (its last line ends at 120.5: left to cover it)
    // 20:9: in the side bar, beside the HUD's corner block.
    t.set_screen(-70, 0, 710, 360);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::Triangle)->x - rev.w >= 640);
    t.set_screen(0, 0, 640, 360);
    // Every control size: inside the screen and clear of the other controls' touch areas (above shift
    // up while it fits; on a 360-unit screen up to size 1.44, then above the handbrake).
    for (float size : {0.6f, 1.0f, 1.4f, 1.44f, 1.45f, 1.5f, 1.6f}) {
        TouchConfig cfg;
        cfg.size = size;
        TouchControls z = driving(cfg);
        const Widget rz = *find_widget(z, Widget::Kind::Button, PadButton::Triangle);
        CHECK(rz.y - rz.w >= 14 && rz.x + rz.w <= 626);
        CHECK(rz.x == find_widget(z, Widget::Kind::Button, size <= 1.44f ? PadButton::R2 : PadButton::Circle)->x);
        const float hr = rz.w * 1.2f; // touch radius
        for (const Widget& w : z.widgets()) {
            if (w.kind == Widget::Kind::Steering || w.button == PadButton::Triangle) continue;
            if (w.shape == Widget::Shape::Circle) CHECK(std::hypot(w.x - rz.x, w.y - rz.y) > hr + w.w * 1.2f);
            else CHECK(rz.y + hr < w.y || rz.x + hr < w.x || rz.x - hr > w.x + w.w); // above, left or right of it
        }
    }

    CHECK(t.finger_down(1, rev.x, rev.y, 0.3f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Triangle) && t.pad().press(PadButton::Triangle) == 255);
    CHECK(!t.pad().down(PadButton::Cross) && !t.pad().down(PadButton::Square));
    // Player 1's race pad gets it in any race layout, and the race asks for reverse.
    InputManager input;
    input.set_overlay(0, t.pad());
    input.update(0.016);
    const PadState& race = input.race_pad(0);
    CHECK(race.down(PadButton::Triangle) && race.press(PadButton::Triangle) == 255);
    race::ControlMapper mapper;
    mapper.update(race, 1.0 / 60);
    CHECK(mapper.reverse());
    // Done reversing: the thumb slides on to the gas.
    t.finger_move(1, gas.x + gas.w / 2, gas.y + gas.h / 2, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross) && !t.pad().down(PadButton::Triangle));
    t.finger_up(1);

    // A thumb sliding up off the brake over shift up onto reverse: it shifts, and never reverses.
    t.finger_down(2, brake.x + brake.w / 2, brake.y + brake.h / 2, 1.0f);
    t.update(0.016, 0);
    t.finger_move(2, up.x, up.y, 1.0f);
    t.update(0.016, 0);
    t.finger_move(2, rev.x, rev.y, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::R2) && !t.pad().down(PadButton::Triangle));
    t.finger_up(2);
    t.update(0.016, 0);
    CHECK(t.pad().buttons == 0);

    // A layout key of its own: moved, resized or hidden like the others.
    TouchConfig cfg = TouchConfig::load(IniDocument::parse("[touch]\ndrive.reverse = hidden\n"));
    CHECK(cfg.hidden("drive.reverse"));
    TouchControls h = driving(cfg);
    h.note_touch();
    CHECK(find_widget(h, Widget::Kind::Button, PadButton::Triangle)->hidden);
    h.finger_down(5, rev.x, rev.y, 1.0f); // takes no touches (where it was is open screen: it looks around)
    h.update(0.016, 0);
    CHECK(h.pad().buttons == 0);
    IniDocument ini;
    cfg.save(ini);
    CHECK(ini.get("touch", "drive.reverse") == std::optional<std::string>("hidden"));
}

// Look back: L1 held (race::look_back_held) on its own button in the top row, right of the camera (left of the song
// buttons' places at the largest sizes), its touch area clear of every other control's (the song buttons, the ghost and
// the racing line shown too). Player 1's race pad gets it in either race layout, and the race looks back while it is held.
TEST(touch_look_back_button) {
    TouchControls t = driving();
    t.note_touch();
    const Widget look = *find_widget(t, Widget::Kind::Button, PadButton::L1);
    const Widget cam = *find_widget(t, Widget::Kind::Button, PadButton::R1);
    CHECK(std::string_view(look.key) == "drive.look" && !look.hidden);
    CHECK(look.y == cam.y && look.x - look.w * 1.2f > cam.x + cam.w * 1.2f);
    for (float size : {0.6f, 1.0f, 1.4f, 1.6f}) { // inside the screen and clear of every other control's touch area
        TouchConfig cfg;
        cfg.size = size;
        cfg.set_placement("drive.music", TouchPlacement::parse("shown"));
        TouchControls z = driving(cfg);
        z.set_switches({.ghost = true, .line = true});
        const Widget lz = *find_widget(z, Widget::Kind::Button, PadButton::L1);
        const float hr = lz.w * 1.2f;
        CHECK(lz.y - lz.w >= 0 && lz.x + lz.w <= 640);
        for (const Widget& w : z.widgets()) {
            if (w.kind == Widget::Kind::Steering || w.button == PadButton::L1) continue;
            if (w.shape == Widget::Shape::Circle) CHECK(std::hypot(w.x - lz.x, w.y - lz.y) > hr + w.w * 1.2f);
            else CHECK(lz.y + hr < w.y || lz.x + hr < w.x || lz.x - hr > w.x + w.w);
        }
    }
    CHECK(t.finger_down(1, look.x, look.y, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::L1) && t.pad().buttons == (1u << unsigned(PadButton::L1)));
    for (const char* layout : {"modern", "gt3"}) {
        InputManager input;
        input.set_race_layout(0, layout);
        input.set_overlay(0, t.pad());
        input.update(0.016);
        CHECK(race::look_back_held(input.race_pad(0), input.race_uses_menu_pad(0)));
    }
    t.finger_up(1);
    t.update(0.016, 0);
    CHECK(t.pad().buttons == 0);

    // A layout key of its own: hidden in the editor, it takes no touches.
    TouchConfig cfg = TouchConfig::load(IniDocument::parse("[touch]\ndrive.look = hidden\n"));
    CHECK(cfg.hidden("drive.look"));
    TouchControls h = driving(cfg);
    h.note_touch();
    CHECK(find_widget(h, Widget::Kind::Button, PadButton::L1)->hidden);
    h.finger_down(2, look.x, look.y, 1.0f);
    h.update(0.016, 0);
    CHECK(!h.pad().down(PadButton::L1));
}

TEST(touch_drag_steering_and_multitouch) {
    TouchConfig cfg;
    cfg.steering = TouchConfig::Steering::Drag;
    TouchControls t = driving(cfg);
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    const float range = cfg.steer_range * 640.0f;
    CHECK(t.finger_down(1, 120, 260, 1.0f)); // steering zone (left half)
    CHECK(t.finger_down(2, gas.x + 5, gas.y + 5, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().axis(PadAxis::LX) == 128); // origin = centre
    t.finger_move(1, 120 + range * 0.5f, 250, 1.0f);
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_f(PadAxis::LX) - 0.5f) < 0.02f);
    CHECK(t.pad().down(PadButton::Cross)); // other finger still on the gas
    t.finger_move(1, 120 - range * 3, 250, 1.0f); // past full lock
    t.update(0.016, 0);
    CHECK(t.pad().axis(PadAxis::LX) == 0);
    // The steering finger never turns into a button press.
    t.finger_move(1, gas.x + 5, gas.y + 5, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().axis(PadAxis::LX) == 255);
    t.finger_up(1);
    t.update(0.016, 0);
    CHECK(t.pad().axis(PadAxis::LX) == 128);
}

// Ours: a finger on the open screen looks around. Dragged sideways it points the race pad's right
// stick that way (90 degrees per kLookRange, behind at twice that); lifted, the stick lets go. Not
// within kLookClear of a control or on the drag steering zone (with tilt steering the zone is open
// screen), never in the menu layout, and [touch] look = off turns it off.
TEST(touch_look_around) {
    constexpr float kRange = TouchControls::kLookRange;
    TouchConfig drag;
    drag.steering = TouchConfig::Steering::Drag;
    TouchControls t = driving(drag);
    // Between the steering zone and the pedals: open screen.
    CHECK(t.opens_look(400, 200));
    CHECK(t.finger_down(1, 400, 200, 1.0f));
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::RX)) < 0.01f && t.pad().axis_fine(PadAxis::RY) < -0.99f); // ahead
    t.finger_move(1, 400 + kRange, 230, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().axis_fine(PadAxis::RX) > 0.99f && std::fabs(t.pad().axis_fine(PadAxis::RY)) < 0.01f); // right
    t.finger_move(1, 400 - kRange * 2.5f, 200, 1.0f); // past behind: behind
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::RX)) < 0.01f && t.pad().axis_fine(PadAxis::RY) > 0.99f);
    // It presses nothing, even dragged over the gas; a second finger drives as usual.
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    t.finger_move(1, gas.x + 5, gas.y + 5, 1.0f);
    CHECK(t.finger_down(2, 120, 260, 1.0f)); // the steering zone: steers
    t.finger_move(2, 160, 260, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().buttons == 0 && t.pad().axis_f(PadAxis::LX) > 0.2f);
    t.finger_up(1);
    t.update(0.016, 0);
    CHECK(t.pad().axis(PadAxis::RX) == 128 && t.pad().axis(PadAxis::RY) == 128); // let go
    // Near a control (the brake's side, the steering zone's edge): nothing.
    const Widget brake = *find_widget(t, Widget::Kind::Pedal, PadButton::Square);
    CHECK(!t.opens_look(brake.x - TouchControls::kLookClear / 2, brake.y + brake.h / 2));
    CHECK(!t.finger_down(3, brake.x - TouchControls::kLookClear / 2, brake.y + brake.h / 2, 1.0f));
    CHECK(!t.opens_look(330, 200) && !t.opens_look(120, 260));
    // Tilt steering: the zone is open screen.
    TouchConfig tilt;
    tilt.steering = TouchConfig::Steering::Tilt;
    TouchControls tt = driving(tilt);
    CHECK(tt.opens_look(120, 260));
    CHECK(tt.finger_down(1, 120, 260, 1.0f));
    tt.finger_move(1, 120 - kRange, 260, 1.0f);
    tt.update(0.016, 0);
    CHECK(tt.pad().axis_fine(PadAxis::RX) < -0.99f); // left
    // Off, and the menus.
    TouchConfig off;
    off.look = false;
    TouchControls to = driving(off);
    CHECK(!to.opens_look(400, 200) && !to.finger_down(1, 400, 200, 1.0f));
    TouchControls menu;
    menu.set_layout(TouchLayout::Menu);
    CHECK(!menu.opens_look(320, 180));
}

TEST(touch_tilt_steering) {
    TouchConfig cfg;
    cfg.steering = TouchConfig::Steering::Tilt;
    cfg.mode = TouchConfig::Mode::On;
    TouchControls t = driving(cfg);
    t.update(0.016, 0.02f); // ~1 degree of roll: inside the deadzone
    CHECK(t.pad().axis(PadAxis::LX) == 128);
    t.update(0.016, -1.0f); // past the 45-degree range: full lock
    CHECK(t.pad().axis(PadAxis::LX) == 0);
    t.update(0.016, 0.52f * 0.785398f); // 0.52 of the range: half lock
    CHECK(std::fabs(t.pad().axis_f(PadAxis::LX) - 0.5f) < 0.02f);
    // A finger in the (unused) steering zone does nothing in tilt mode.
    t.finger_down(1, 100, 300, 1.0f);
    t.update(0.016, 0.0f);
    CHECK(t.pad().axis(PadAxis::LX) == 128);

    // The range is adjustable: 22.5 degrees reaches full lock at half the roll.
    TouchConfig narrow = cfg;
    narrow.tilt_range = 22.5f;
    TouchControls n = driving(narrow);
    n.update(0.016, 0.3f); // ~17 degrees of the 22.5-degree range
    CHECK(n.pad().axis_f(PadAxis::LX) > 0.7f);
    n.update(0.016, 0.4f); // ~23 degrees: full lock
    CHECK(n.pad().axis(PadAxis::LX) == 255);
    // Wider: 90 degrees needs twice the roll.
    TouchConfig wide = cfg;
    wide.tilt_range = 90.0f;
    TouchControls w = driving(wide);
    w.update(0.016, 0.785398f); // 45 degrees: half of the range
    CHECK(std::fabs(w.pad().axis_f(PadAxis::LX) - 0.5f) < 0.05f);
}

// Button steering: Left / Right press the race pad's d-pad at full pressure, which GT3's pad read
// turns into its digital steering (kind 3, full lock).
TEST(touch_button_steering) {
    TouchConfig cfg;
    cfg.steering = TouchConfig::Steering::Buttons;
    TouchControls t = driving(cfg);
    CHECK(find_widget(t, Widget::Kind::Steering) == nullptr); // no drag zone
    const Widget left = *find_widget(t, Widget::Kind::Button, PadButton::Left);
    const Widget right = *find_widget(t, Widget::Kind::Button, PadButton::Right);
    CHECK(left.x + left.w <= right.x && right.x + right.w < 320 && left.y + left.h > 300); // side by side, bottom left
    CHECK(t.opens_look(160, 120)); // the rest of the left half isn't a control: open screen, it looks around
    CHECK(t.finger_down(1, left.x + left.w / 2, left.y + left.h / 2, 1.0f));
    t.update(0.016, 0.5f); // tilt is ignored
    CHECK(t.pad().down(PadButton::Left) && t.pad().press(PadButton::Left) == 255);
    CHECK(!t.pad().down(PadButton::Right) && t.pad().axis(PadAxis::LX) == 128);

    InputManager input;
    input.set_overlay(0, t.pad());
    input.update(0.016);
    const PadState& race = input.race_pad(0);
    CHECK(race.down(PadButton::Left) && race.press(PadButton::Left) == 255 && race.axis(PadAxis::LX) == 128);
    namespace ex = gt3r::sim::exact;
    ex::PadReading r;
    r.channel[5] = race.press(PadButton::Left), r.channel[4] = race.press(PadButton::Right);
    ex::PadFrame f;
    ex::pad_dpad_pressure(f, r);
    CHECK(f.kind == 3 && f.steer == 4096 && (f.flags & 1)); // full lock to the left

    // The thumb rocks over to Right, then lets go.
    t.finger_move(1, right.x + right.w / 2, right.y + right.h / 2, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Right) && !t.pad().down(PadButton::Left));
    t.finger_up(1);
    t.update(0.016, 0);
    CHECK(t.pad().buttons == 0);

    // Left-handed: on the right, Left still on the left; one placement moves both.
    cfg.left_handed = true;
    TouchControls m = driving(cfg);
    const Widget ml = *find_widget(m, Widget::Kind::Button, PadButton::Left);
    const Widget mr = *find_widget(m, Widget::Kind::Button, PadButton::Right);
    CHECK(ml.x > 320 && ml.x + ml.w <= mr.x && mr.x == 640 - left.x - left.w); // mirrored, the pair swapped
    cfg.left_handed = false;
    cfg.set_placement("drive.steer", TouchPlacement::parse("center 0 bottom 60 size 1.5"));
    TouchControls p = driving(cfg);
    const TouchRect b = p.group_bounds("drive.steer");
    CHECK(std::fabs(b.x + b.w / 2 - 320) < 0.5f && std::fabs(b.w - (left.w * 2 + 10) * 1.5f) < 0.5f);

    IniDocument ini;
    cfg.save(ini);
    CHECK(ini.get("touch", "steering") == std::optional<std::string>("buttons"));
    CHECK(TouchConfig::load(ini).steering == TouchConfig::Steering::Buttons);
    CHECK(TouchConfig::load(ini).placement("drive.steer").scale == 1.5f);
}

TEST(touch_layout_switch_releases) {
    TouchControls t = driving();
    const Widget* start = find_widget(t, Widget::Kind::Button, PadButton::Start);
    CHECK(start != nullptr);
    t.finger_down(3, start->x, start->y, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Start));
    t.set_layout(TouchLayout::Menu); // pause menu opened
    t.update(0.016, 0);
    CHECK(!t.pad().down(PadButton::Start));
    t.finger_up(3); // the late "up" is harmless
}

TEST(touch_menu_dpad_and_face_buttons) {
    TouchControls t;
    t.set_layout(TouchLayout::Menu);
    const Widget pad = *find_widget(t, Widget::Kind::DPad);
    const float cx = pad.x + pad.w / 2, cy = pad.y + pad.h / 2;
    CHECK(t.finger_down(1, cx, cy - pad.h * 0.4f, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Up));
    t.finger_move(1, cx + pad.w * 0.4f, cy + 2, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Right));
    CHECK(!t.pad().down(PadButton::Up));
    t.finger_move(1, cx, cy, 1.0f); // centre: dead zone
    t.update(0.016, 0);
    CHECK(t.pad().buttons == 0);
    t.finger_up(1);

    const Widget cross = *find_widget(t, Widget::Kind::Button, PadButton::Cross);
    CHECK(t.hit(cross.x, cross.y));
    CHECK(t.finger_down(2, cross.x, cross.y, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross));
    CHECK(t.pad().press(PadButton::Cross) == 255);
    // Taps away from the controls go to the screen underneath.
    CHECK(!t.hit(320, 180));
    CHECK(!t.finger_down(3, 320, 180, 1.0f));
}

// A footer action ("back" at the bottom right) under the menu layout's Cross, as on 16:9 screens: a finger on the
// button is the screen's, a finger on the rest of the Cross still the Cross.
TEST(touch_footer_action_before_controls) {
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    CHECK(renderer != nullptr);
    if (!renderer) return;
    TouchOverlay overlay;
    overlay.controls().set_layout(TouchLayout::Menu);
    overlay.controls().finger_down(9, 320, 180, 1.0f); // shown from the first touch on
    overlay.controls().finger_up(9);
    const Widget cross = *find_widget(overlay.controls(), Widget::Kind::Button, PadButton::Cross);
    std::vector<UiRect> first;
    UiRect back{};
    {
        Ui ui(renderer);
        ui.clear();
        HitList hits;
        footer_actions(ui, "", {{"Triangle: back", 1}}, hits, 7, PointerInput{});
        first = ui.touch_first();
        CHECK(first.size() == 1);
        if (first.empty()) return;
        back = first[0];
        ui.clear();
        CHECK(ui.touch_first().empty()); // kept for one frame
    }
    // A point of the button inside the Cross's touch zone (larger than the circle drawn).
    const float r = cross.w; // (a circle: w is its radius)
    float px = -1, py = -1;
    for (float y = back.y; y < back.y + back.h && px < 0; y += 0.5f)
        for (float x = back.x; x < back.x + back.w; x += 0.5f)
            if (overlay.controls().hit(x, y)) {
                px = x, py = y;
                break;
            }
    CHECK(px >= 0); // they overlap on the 640x360 game area
    auto finger = [&](u64 id, float x, float y) {
        SDL_Event e{};
        e.type = SDL_EVENT_FINGER_DOWN;
        e.tfinger.touchID = 1;
        e.tfinger.fingerID = id;
        e.tfinger.x = x, e.tfinger.y = y, e.tfinger.pressure = 1;
        return overlay.event(e, first);
    };
    auto mouse = [&](float x, float y) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.which = SDL_TOUCH_MOUSEID;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = x, e.button.y = y;
        return overlay.event(e, first);
    };
    if (px >= 0) {
        CHECK(!finger(1, px, py)); // the screen's
        CHECK(!mouse(px, py));     // its click reaches the screen
        CHECK(!overlay.controls().pad().down(PadButton::Cross));
    }
    CHECK(finger(2, cross.x, cross.y - r * 0.8f)); // the Cross above the footer
    CHECK(mouse(cross.x, cross.y - r * 0.8f));
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
}

// A page that never reads L1 / R1 / SELECT / START leaves the menu layout's top row out; its lists end above the
// d-pad and face buttons while they show, and run to the bottom while they are hidden.
TEST(touch_menu_top_row_and_list_rows) {
    TouchOverlay overlay;
    TouchControls& t = overlay.controls();
    t.set_layout(TouchLayout::Menu);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::L1) != nullptr);
    CHECK(overlay.fit_rows(4, 636, 26, 12, 24) == 24); // hidden until touched: every row
    t.finger_down(9, 320, 180, 1.0f);
    t.finger_up(9);
    const Widget l1 = *find_widget(t, Widget::Kind::Button, PadButton::L1);
    CHECK(t.hit(l1.x + l1.w / 2, l1.y + l1.h / 2));
    t.set_menu_top_row(false);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::L1) == nullptr);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::Start) == nullptr);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::Cross) != nullptr);
    CHECK(!t.hit(l1.x + l1.w / 2, l1.y + l1.h / 2));
    const Widget pad = *find_widget(t, Widget::Kind::DPad);
    const int rows = overlay.fit_rows(4, 636, 26, 12, 24);
    CHECK(rows < 24 && rows > 10);
    CHECK(26 + rows * 12.0f <= pad.y); // the last row ends above the d-pad
    CHECK(overlay.fit_rows(250, 400, 26, 12, 24) == 24); // a column between the controls keeps them all
    t.set_menu_top_row(true);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::L1) != nullptr);
}

TEST(touch_left_handed_mirrors) {
    TouchConfig cfg;
    cfg.steering = TouchConfig::Steering::Drag;
    cfg.left_handed = true;
    TouchControls t = driving(cfg);
    const Widget* gas = find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    const Widget* steer = find_widget(t, Widget::Kind::Steering);
    CHECK(gas->x < 200);
    CHECK(steer->x >= 319);
}

TEST(touch_config_roundtrip) {
    IniDocument ini = IniDocument::parse(
        "[touch]\nmode = on\nsteering = tilt\npedals = area\npedal_min = 0.2\nsteer_range = 9\ntilt_range = 30\n"
        "opacity = 0.8\nsize = 1.2\nleft_handed = on\nlook = off\n");
    TouchConfig c = TouchConfig::load(ini);
    CHECK(!c.look && TouchConfig::load(IniDocument{}).look);
    CHECK(c.mode == TouchConfig::Mode::On);
    CHECK(c.steering == TouchConfig::Steering::Tilt);
    CHECK(c.pedals == TouchConfig::Pedals::Area);
    CHECK(std::fabs(c.pedal_min - 0.2f) < 1e-6f);
    CHECK(c.steer_range == 0.5f); // clamped
    CHECK(std::fabs(c.tilt_range - 30.0f) < 1e-6f);
    CHECK(c.left_handed);
    IniDocument out;
    c.save(out);
    TouchConfig d = TouchConfig::load(out);
    CHECK(d.mode == c.mode && d.steering == c.steering && d.pedals == c.pedals && d.left_handed && !d.look);
    CHECK(std::fabs(d.size - 1.2f) < 1e-3f && std::fabs(d.opacity - 0.8f) < 1e-3f);
    CHECK(std::fabs(d.tilt_range - 30.0f) < 1e-3f && std::fabs(TouchConfig{}.tilt_range - 45.0f) < 1e-6f);
    TouchConfig def = TouchConfig::load(IniDocument{});
    CHECK(def.mode == TouchConfig::Mode::Auto && def.steering == TouchConfig::Steering::Buttons);
}

TEST(touch_overlay_merges_into_player_pad) {
    InputManager input;
    PadState ov;
    ov.connected = true;
    ov.buttons = u16(1u << unsigned(PadButton::Cross));
    ov.pressure[size_t(PadButton::Cross)] = 100;
    ov.axes[size_t(PadAxis::LX)] = 0;
    input.set_overlay(0, ov);
    input.update(0.016);
    const PadState& p = input.pad(0);
    CHECK(p.down(PadButton::Cross));
    CHECK(p.press(PadButton::Cross) == 100);
    CHECK(p.axis(PadAxis::LX) == 0);
    CHECK(!input.pad(1).down(PadButton::Cross));
    input.set_overlay(0, PadState{}); // disconnected overlay: ignored
    input.update(0.016);
    CHECK(!input.pad(0).down(PadButton::Cross));
    CHECK(input.pad(0).axis(PadAxis::LX) == 128);
}

// Race controls per player: the layout and custom race bindings survive a save / load, and
// the overlay (GT3 meaning) reaches the race pad too.
TEST(input_race_layout_per_player) {
    IniDocument cfg = IniDocument::parse("[race]\nbuttons = ours\n[player2]\npreset = classic\n");
    InputManager input;
    input.load(cfg);
    CHECK(input.race_layout(0) == "modern" && input.race_layout(1) == "modern"); // [race] buttons = ours
    input.set_race_layout(1, "gt3");
    CHECK(input.race_uses_menu_pad(1) && !input.race_uses_menu_pad(0));
    CHECK(&input.race_profile(1) == &input.profile(1));
    PadTarget view;
    view.kind = PadTarget::Kind::Button;
    view.button = PadButton::R1;
    InputSource c_key, v_key;
    CHECK(InputSource::parse("key.C", c_key) && InputSource::parse("key.V", v_key));
    input.bind_race(0, view, v_key, true); // player 1 only (no device here: the keyboard's set)
    CHECK(input.is_race_custom(0) && !input.is_race_custom(1));
    IniDocument out;
    input.save(out);
    CHECK(out.get("player1", "race") == "modern" && out.get("player2", "race") == "gt3");
    CHECK(out.get("player1.keyboard.race", "R1") == "key.V");
    CHECK(!out.find("player2.keyboard.race") && !out.find("player1.race"));
    InputManager again;
    again.load(out);
    CHECK(again.is_race_custom(0) && again.race_layout(1) == "gt3" && again.race_uses_menu_pad(1));
    bool c_view = false;
    for (const Binding& b : again.race_profile(0).bindings) c_view |= b.source == c_key && b.target == view;
    CHECK(!c_view); // replaced
    // Old configs: [race] buttons = auto picks GT3's layout for the classic preset.
    InputManager old;
    old.load(IniDocument::parse("[player1]\npreset = classic\n"));
    CHECK(old.race_layout(0) == "gt3" && old.race_layout(1) == "modern");

    PadState ov;
    ov.connected = true;
    ov.buttons = u16(1u << unsigned(PadButton::Cross));
    ov.pressure[size_t(PadButton::Cross)] = 90;
    input.set_overlay(0, ov);
    input.update(0.016);
    CHECK(input.race_pad(0).press(PadButton::Cross) == 90);
}

// A throttle tap that starts and ends between pictures must drive one simulation tick.
TEST(input_30_fps_between_draws) {
    const auto rates = render::frame_rates(render::FrameRateTarget::Fps30, 60, 0, false);
    render::DrawClock clock;
    race::FixedStep step;
    InputManager input;
    input.load(IniDocument{});
    int ticks = 0, pressed = 0, drawn = 0;
    for (int i = 0; i < 60; ++i) {
        const double dt = 1.0 / rates.update;
        PadState pad;
        pad.connected = true;
        if (i == 15) {
            pad.buttons = u16(1u << unsigned(PadButton::Cross));
            pad.pressure[size_t(PadButton::Cross)] = 255;
        }
        input.set_overlay(0, pad);
        input.update(dt);
        const int n = step.advance(dt);
        ticks += n;
        if (input.race_pad(0).down(PadButton::Cross)) pressed += n;
        if (clock.advance(i * 1000000000ULL / 60, dt, rates)) {
            ++drawn;
            CHECK(!input.race_pad(0).down(PadButton::Cross));
        }
    }
    CHECK(ticks == 60 && pressed == 1 && drawn == 30);
}

// Keyboard only: no controller drives the player and the keyboard does, whatever the Keyboard
// toggle says (Settings hides it). Auto with nothing connected drives with the keyboard's bindings
// too, and keeps player 1's keyboard live even with the toggle off.
TEST(input_keyboard_only) {
    CHECK(make_preset("keyboard").keyboard_only());
    CHECK(!make_preset("pad").keyboard_only() && !make_preset("wheel").keyboard_only());
    InputManager input;
    input.load(IniDocument::parse("[player1]\ncontroller = keyboard\nkeyboard = off\n[player2]\ncontroller = keyboard\n"));
    CHECK(input.keyboard_only(0) && input.kind(0) == DeviceKind::Keyboard && input.device_name(0) == "Keyboard");
    CHECK(!input.keyboard_enabled(0) && input.keyboard_active(0));
    CHECK(input.keyboard_only(1) && input.keyboard_active(1)); // player 2 too, when chosen
    auto press = [&](int player, SDL_Scancode key) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = key;
        input.handle_event(e);
        input.update(0.016);
        return input.pad(player).down(PadButton::Cross);
    };
    auto press_return = [&](int player) { return press(player, SDL_SCANCODE_RETURN); };
    CHECK(press_return(0) && !press_return(1));  // Return = Cross for player 1
    CHECK(press(1, SDL_SCANCODE_O) && !press(0, SDL_SCANCODE_O)); // O = Cross for player 2
    IniDocument out;
    input.save(out);
    CHECK(out.get("player1", "controller") == "keyboard" && out.get("player1", "keyboard") == "off");
    CHECK(out.get("player1", "preset") == "keyboard" && out.get("player1", "device") == "auto"); // older builds
    // Auto with nothing connected: the keyboard's bindings; player 1 keeps the keyboard, player 2
    // (keyboard off) has nothing.
    input.set_device_filter(0, "auto");
    input.set_device_filter(1, "auto");
    CHECK(!input.keyboard_only(0) && input.kind(0) == DeviceKind::Keyboard && input.keyboard_fallback(0));
    CHECK(!input.keyboard_active(1));
    CHECK(press_return(0) && !press_return(1));
}

// Player 1 with the keyboard off on a wheel SDL doesn't list: the wheel layout's button numbers are
// a guess, so the keyboard stays until the wheel has menu bindings of its own (issue 134: the
// intro couldn't be skipped). A wheel SDL lists keeps the setting. Both on SDL's virtual joystick:
// the named wheel stands in for one found by its forces, which a virtual device doesn't have.
TEST(input_keyboard_stays_on_unlisted_wheel) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    PadTarget cross;
    CHECK(PadTarget::parse("Cross", cross));
    InputSource button;
    CHECK(InputSource::parse("joy.button0", button));
    for (SDL_JoystickType type : {SDL_JOYSTICK_TYPE_UNKNOWN, SDL_JOYSTICK_TYPE_WHEEL}) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = type;
        desc.name = "Test Hub";
        desc.naxes = 3;
        desc.nbuttons = 10;
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        CHECK(id != 0);
        const bool listed = type == SDL_JOYSTICK_TYPE_WHEEL;
        InputManager in;
        in.load(IniDocument::parse("[player1]\ncontroller = Test Hub\nwheel_device = Test Hub\nkeyboard = off\n"));
        SDL_UpdateJoysticks();
        for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
        in.update(1.0 / 60);
        CHECK(in.kind(0) == DeviceKind::Wheel && !in.keyboard_enabled(0));
        CHECK(in.keyboard_active(0) == !listed);
        CHECK(in.bind(0, cross, button, true));
        CHECK(!in.keyboard_active(0)); // its own buttons: the setting holds
        SDL_Event key{};
        key.type = SDL_EVENT_KEY_DOWN;
        key.key.scancode = SDL_SCANCODE_RETURN;
        in.handle_event(key);
        in.update(0.016);
        CHECK(!in.pad(0).down(PadButton::Cross) && in.any_device_pad().down(PadButton::Cross)); // Settings still works
        in.reset_bindings(0);
        CHECK(in.keyboard_active(0) == !listed);
        in.set_keyboard(0, true);
        CHECK(in.keyboard_active(0) && !in.keyboard_fallback(0));
        if (id) SDL_DetachVirtualJoystick(id);
    }
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// Auto takes a device SDL identifies as a wheel, otherwise the first free gamepad, otherwise any
// other joystick: an odd HID device SDL lists as a joystick (flight stick, macro pad) never takes
// a player's gamepad. The kind of device then picks the buttons. With none connected nothing
// is pressed: the wheel's pedals are never read without a wheel (issue 23: they read as half-held
// Cross and Square).
TEST(input_auto_prefers_a_wheel) {
    // Free devices in connection order.
    using R = AutoRank;
    CHECK(pick_auto_device({R::Gamepad}) == 0);
    CHECK(pick_auto_device({R::Gamepad, R::Wheel}) == 1); // a wheel connects: it takes over
    CHECK(pick_auto_device({R::Wheel, R::Gamepad}) == 0);
    CHECK(pick_auto_device({R::Other, R::Gamepad}) == 1); // an unknown joystick never beats a gamepad
    CHECK(pick_auto_device({R::VrControllers, R::Gamepad}) == 1); // a real pad, then the VR controllers
    CHECK(pick_auto_device({R::VrControllers, R::Wheel}) == 1);
    CHECK(pick_auto_device({R::Other, R::VrControllers}) == 1);
    CHECK(pick_auto_device({R::Gamepad, R::Other}) == 0);
    CHECK(pick_auto_device({R::Other, R::Wheel}) == 1);
    CHECK(pick_auto_device({R::LikelyWheel, R::Wheel}) == 1); // a Link Hub with pedals, then the wheel
    CHECK(pick_auto_device({R::Gamepad, R::LikelyWheel}) == 1);
    CHECK(pick_auto_device({R::Gamepad, R::Gamepad}) == 0);
    CHECK(pick_auto_device({R::Other}) == 0); // nothing better: still a controller
    CHECK(pick_auto_device({}) == -1);
    CHECK(pick_auto_device({R::Gamepad, R::Gamepad}, 1) == 1); // the player's own pad, back after it dropped out
    CHECK(pick_auto_device({R::Wheel, R::Gamepad}, 1) == 0); // a wheel still takes over
    CHECK(device_kind_preset(DeviceKind::Pad) == pad_preset() && device_kind_preset(DeviceKind::Wheel) == "wheel" &&
          device_kind_preset(DeviceKind::Keyboard) == "keyboard");
    // The kind: only a wheel SDL knows (or the 0.3 wheel the player named) gets the wheel layout;
    // any other joystick (an arcade stick, its axes resting at 0) has no default bindings, so its
    // axes never read as the wheel's pedals half pressed.
    CHECK(device_kind(false, false, false, false) == DeviceKind::Keyboard);
    CHECK(device_kind(true, true, false, false) == DeviceKind::Pad);
    CHECK(device_kind(true, true, true, false) == DeviceKind::Pad); // a wheel SDL maps as a gamepad
    CHECK(device_kind(true, false, true, false) == DeviceKind::Wheel);
    CHECK(device_kind(true, false, false, true) == DeviceKind::Wheel);
    CHECK(device_kind(true, false, false, false) == DeviceKind::Joystick);
    PlayerBindings b;
    for (bool race : {false, true}) {
        CHECK(b.set(DeviceKind::Joystick, race, BindingSet::Controller).bindings.empty());
        for (const Binding& x : b.combined(DeviceKind::Joystick, race).bindings)
            CHECK(binding_set(x.source) == BindingSet::Keyboard);
    }
    // What the player binds on it is kept, in its own sections.
    PadTarget cross;
    InputSource button0;
    CHECK(PadTarget::parse("Cross", cross) && InputSource::parse("joy.button0", button0));
    CHECK(b.bind(DeviceKind::Joystick, false, cross, button0, true));
    IniDocument out;
    b.save(out, "player1");
    CHECK(out.get("player1.joystick.bindings", "Cross") == "joy.button0" && !out.find("player1.wheel.bindings"));
    PlayerBindings again;
    again.load(out, "player1");
    CHECK(again.set(DeviceKind::Joystick, false, BindingSet::Controller).bindings.size() == 1);
    InputManager input;
    input.load(IniDocument::parse("[player1]\npreset = wheel\n"));
    input.update(0.016);
    CHECK(input.device_filter(0) == "auto" && input.kind(0) == DeviceKind::Keyboard);
    CHECK(input.device_name(0) == "Keyboard");
    for (const PadState* s : {&input.pad(0), &input.race_pad(0)}) {
        CHECK(s->buttons == 0);
        CHECK(s->press(PadButton::Cross) == 0 && s->press(PadButton::Square) == 0);
    }
}

// Configs from before the Controller choice: `preset` chose the buttons. racing and classic are
// the pad, wheel is Auto (which prefers a wheel), keyboard is Keyboard only (unless its bindings
// had controller inputs: its device stays), and a named device stays. Their one custom profile per
// player splits by input type: pad inputs to the pad's set, raw joystick inputs to the wheel's,
// keys, mouse buttons and tilt to the keyboard's; a part that is just the layout's isn't kept.
TEST(input_old_preset_migration) {
    struct Case {
        const char* preset;
        const char* controller;
        const char* base; // where the pad inputs go
    };
    for (const Case& c : {Case{"racing", "auto", "player1"}, Case{"classic", "auto", "player1"},
                          Case{"wheel", "auto", "player1"}, Case{"keyboard", "auto", "player1"}}) {
        InputManager input;
        input.load(IniDocument::parse(std::string("[player1]\npreset = ") + c.preset +
                                      "\n[player1.bindings]\nCircle = pad.north | key.K\n"
                                      "[player1.race]\nR1 = pad.west | key.V\n"));
        CHECK(input.device_filter(0) == c.controller);
        CHECK(input.is_custom(0) && input.is_race_custom(0)); // no device here: the keyboard's set
        IniDocument out;
        input.save(out);
        CHECK(out.get("player1", "controller") == c.controller);
        CHECK(out.get(std::string(c.base) + ".bindings", "Circle") == "pad.north");
        CHECK(out.get(std::string(c.base) + ".race", "R1") == "pad.west");
        CHECK(out.get("player1.keyboard.bindings", "Circle") == "key.K");
        CHECK(out.get("player1.keyboard.race", "R1") == "key.V");
        InputManager again; // read back as a new config: the same
        again.load(out);
        IniDocument out2;
        again.save(out2);
        CHECK(out2.serialize() == out.serialize());
    }
    // keyboard with keys only: Keyboard only.
    InputManager keys_only;
    keys_only.load(IniDocument::parse("[player1]\npreset = keyboard\n[player1.bindings]\nCross = key.K\n"));
    CHECK(keys_only.keyboard_only(0));
    // A wheel's input under another preset goes to the wheel's set (a G29 named with racing).
    InputManager g29;
    g29.load(IniDocument::parse("[player1]\npreset = racing\ndevice = G29\n[player1.bindings]\n"
                                "Cross = joy.axis2 pedal invert | pad.east\n"));
    IniDocument g29_out;
    g29.save(g29_out);
    CHECK(g29.device_filter(0) == "G29" && !g29_out.get("player1", "wheel_device"));
    const std::string wheel_cross = g29_out.get("player1.wheel.bindings", "Cross").value_or("");
    CHECK(wheel_cross.rfind("joy.axis2", 0) == 0 && wheel_cross.find("pad.") == std::string::npos);
    CHECK(g29_out.get("player1.bindings", "Cross") == "pad.east");
    // wheel with a named device: that device keeps the wheel layout whatever SDL makes of it.
    InputManager named_wheel;
    named_wheel.load(IniDocument::parse("[player1]\npreset = wheel\ndevice = Thrustmaster\n"));
    IniDocument wheel_out;
    named_wheel.save(wheel_out);
    CHECK(wheel_out.get("player1", "controller") == "Thrustmaster");
    CHECK(wheel_out.get("player1", "wheel_device") == "Thrustmaster");
    InputManager wheel_again;
    wheel_again.load(wheel_out);
    IniDocument wheel_out2;
    wheel_again.save(wheel_out2);
    CHECK(wheel_out2.get("player1", "wheel_device") == "Thrustmaster");
    // Only controller inputs: no keyboard set of its own (the layout's stays).
    InputManager pad_only;
    pad_only.load(IniDocument::parse("[player1]\npreset = racing\n[player1.bindings]\nCross = pad.east\n"));
    IniDocument out;
    pad_only.save(out);
    CHECK(out.get("player1.bindings", "Cross") == "pad.east" && !out.find("player1.keyboard.bindings"));
    CHECK(!pad_only.is_custom(0));
    // A named device stays; classic's race layout was GT3's ([race] buttons = auto).
    InputManager named;
    named.load(IniDocument::parse("[player1]\npreset = classic\ndevice = DualSense\n"));
    CHECK(named.device_filter(0) == "DualSense" && named.race_layout(0) == "gt3");
    // A new config's controller wins over the preset it keeps for older builds.
    InputManager both;
    both.load(IniDocument::parse("[player1]\ncontroller = auto\npreset = keyboard\n"));
    CHECK(!both.keyboard_only(0));
}

// A player's keyboard and controller are separate sets of bindings: capturing a key replaces only
// the action's keyboard input, a controller input only its controller input, and clearing works
// per set. The keyboard's set is one per player, the same whatever controller is in use (Keyboard
// only too); the controller's is per kind (pad, wheel).
TEST(input_binding_sets) {
    auto src = [](const char* s) {
        InputSource out;
        CHECK((InputSource::parse(s, out)));
        return out;
    };
    auto target = [](const char* s) {
        PadTarget out;
        CHECK((PadTarget::parse(s, out)));
        return out;
    };
    auto sources = [](const Profile& p, const PadTarget& t) {
        std::vector<InputSource> out;
        for (const Binding& b : p.bindings)
            if (b.target == t) out.push_back(b.source);
        return out;
    };
    using V = std::vector<InputSource>;
    constexpr DeviceKind Pad = DeviceKind::Pad, Wheel = DeviceKind::Wheel, Alone = DeviceKind::Keyboard;
    constexpr BindingSet Ctl = BindingSet::Controller, Keys = BindingSet::Keyboard;
    const PadTarget accel = target("Cross"), cross = target("Cross"), circle = target("Circle");
    PlayerBindings b;
    CHECK((sources(b.set(Pad, true, Ctl), accel) == V{src("pad.righttrigger")}));
    CHECK((sources(b.set(Pad, true, Keys), accel) == V{src("key.W"), src("key.Up")}));
    b.bind(Pad, true, accel, src("pad.east"), true); // a controller input: the controller's only
    CHECK((sources(b.set(Pad, true, Ctl), accel) == V{src("pad.east")}));
    CHECK((sources(b.set(Pad, true, Keys), accel) == V{src("key.W"), src("key.Up")}));
    b.bind(Pad, true, accel, src("key.K"), true); // a key: the keyboard's only
    CHECK((sources(b.set(Pad, true, Ctl), accel) == V{src("pad.east")}));
    CHECK((sources(b.set(Pad, true, Keys), accel) == V{src("key.K")}));
    b.clear(Pad, true, accel, Keys);
    CHECK((sources(b.set(Pad, true, Keys), accel).empty() && sources(b.set(Pad, true, Ctl), accel) == V{src("pad.east")}));
    // The wheel keeps its own controller set, and shares the keyboard's.
    CHECK((sources(b.set(Wheel, true, Ctl), accel) == V{src("joy.axis1")}));
    CHECK((sources(b.set(Wheel, true, Keys), accel).empty() && b.custom(Wheel, true)));
    // Menus: a key bound with the pad in use drives the player with a wheel or the keyboard alone.
    b.bind(Pad, false, cross, src("key.K"), true);
    CHECK((sources(b.set(Wheel, false, Keys), cross) == V{src("key.K")}));
    CHECK((sources(b.set(Alone, false, Keys), cross) == V{src("key.K")}));
    CHECK((sources(b.combined(Pad, false), cross) == (V{src("pad.south"), src("key.K")})));
    CHECK((b.set(Alone, false, Ctl).bindings.empty())); // no controller with the keyboard alone
    // A controller input with no controller in use goes to the pad's set.
    b.bind(Alone, false, circle, src("pad.north"), true);
    CHECK((sources(b.set(Pad, false, Ctl), circle) == V{src("pad.north")}));
    // Saved and read back; each section holds its own set's inputs.
    IniDocument out;
    b.save(out, "player1");
    CHECK((out.get("player1.keyboard.bindings", "Cross") == "key.K" && out.get("player1.race", "Cross") == "pad.east"));
    PlayerBindings again;
    again.load(out, "player1");
    for (DeviceKind k : {Pad, Wheel, Alone})
        for (bool race : {false, true})
            for (BindingSet s : {Ctl, Keys})
                CHECK((sources(again.set(k, race, s), cross) == sources(b.set(k, race, s), cross)));
    // Choosing the layout again resets both sets.
    b.reset(Pad, true);
    CHECK((!b.custom(Pad, true) && sources(b.set(Pad, true, Keys), accel) == V{src("key.W"), src("key.Up")}));
}

// Ours: the look around's race controls. The right stick by default (the modern layout's; Home /
// End / Page Up / Page Down on the keyboard); the stick axes are Look left / right and Look ahead /
// behind, the RX halves Look left and Look right, which take buttons and keys (the whole axes refuse
// them). Replacing the stick on Look left / right keeps them.
TEST(input_look_around_controls) {
    auto src = [](const char* s) {
        InputSource out;
        CHECK((InputSource::parse(s, out)));
        return out;
    };
    auto target = [](const char* s) {
        PadTarget out;
        CHECK((PadTarget::parse(s, out)));
        return out;
    };
    auto sources = [](const Profile& p, const PadTarget& t) {
        std::vector<InputSource> out;
        for (const Binding& b : p.bindings)
            if (b.target == t) out.push_back(b.source);
        return out;
    };
    using V = std::vector<InputSource>;
    constexpr DeviceKind Pad = DeviceKind::Pad;
    constexpr BindingSet Ctl = BindingSet::Controller, Keys = BindingSet::Keyboard;
    const PadTarget rx = target("RX"), ry = target("RY"), left = target("RX-"), right = target("RX+");
    CHECK(race_action_name(rx) == "Look left / right" && race_action_name(ry) == "Look ahead / behind");
    CHECK(race_action_name(left) == "Look left" && race_action_name(right) == "Look right");
    CHECK(race_action_name(target("RY+")).empty());
    PlayerBindings b;
    CHECK((sources(b.set(Pad, true, Ctl), rx) == V{src("pad.rightx")} && sources(b.set(Pad, true, Ctl), ry) == V{src("pad.righty")}));
    CHECK((sources(b.set(Pad, true, Keys), left) == V{src("key.Home")} && sources(b.set(Pad, true, Keys), right) == V{src("key.End")}));
    CHECK((sources(b.set(Pad, true, Keys), target("RY+")) == V{src("key.PageDown")}));
    CHECK(!b.bind(Pad, true, rx, src("pad.leftshoulder"), true)); // a button can't look both ways
    CHECK(b.bind(Pad, true, left, src("pad.leftshoulder"), true));
    CHECK(b.bind(Pad, true, right, src("pad.rightshoulder"), true));
    CHECK(b.bind(Pad, true, rx, src("pad.leftx"), true)); // the left stick instead
    const Profile& ctl = b.set(Pad, true, Ctl);
    CHECK((sources(ctl, rx) == V{src("pad.leftx")}));
    CHECK((sources(ctl, left) == V{src("pad.leftshoulder")} && sources(ctl, right) == V{src("pad.rightshoulder")}));
    // A stick direction on a half reads as that direction's push.
    CHECK(b.bind(Pad, true, left, src("pad.lefty-"), false));
    CHECK((sources(b.set(Pad, true, Ctl), left) == V{src("pad.leftshoulder"), src("pad.lefty-")}));
    // GT3 original reads the menu pad, whose R3 looks back (race::look_back_held): a custom set made
    // from it keeps R3's inputs on Look back, never on the performance overlay.
    PlayerBindings g;
    g.set_race_layout(Pad, "gt3");
    CHECK(g.race_reads_menu(Pad));
    CHECK(g.bind(Pad, true, target("Cross"), src("pad.east"), true));
    CHECK(!g.race_reads_menu(Pad));
    const PadTarget l1 = target("L1"), r3 = target("R3");
    CHECK((sources(g.set(Pad, true, Ctl), l1) == V{src("pad.leftshoulder"), src("pad.rightstick")}));
    CHECK((sources(g.set(Pad, true, Keys), l1) == V{src("key.Q"), src("key.G")}));
    CHECK(sources(g.set(Pad, true, Ctl), r3).empty() && sources(g.set(Pad, true, Keys), r3).empty());
    // An app's own copy (set_menu_race_copy): here R1's inputs move to Down and Select's are dropped;
    // an empty one puts GT3's back.
    set_menu_race_copy([](const Binding& m) -> std::vector<Binding> {
        if (m.target.kind == PadTarget::Kind::Button && m.target.button == PadButton::Select) return {};
        Binding b = m;
        if (b.target.kind == PadTarget::Kind::Button && b.target.button == PadButton::R1) b.target.button = PadButton::Down;
        return {b};
    });
    PlayerBindings a;
    a.set_race_layout(Pad, "gt3");
    CHECK(a.bind(Pad, true, target("Cross"), src("pad.east"), true));
    const PadTarget r1 = target("R1"), sel = target("Select"), dn = target("Down");
    CHECK(sources(a.set(Pad, true, Ctl), r1).empty() && sources(a.set(Pad, true, Ctl), sel).empty());
    CHECK((sources(a.set(Pad, true, Ctl), dn) == V{src("pad.dpdown"), src("pad.rightshoulder")}));
    CHECK((sources(a.set(Pad, true, Ctl), r3) == sources(a.set(Pad, false, Ctl), r3))); // (R3 as it is, not on L1)
    set_menu_race_copy({});
    PlayerBindings h;
    h.set_race_layout(Pad, "gt3");
    CHECK(h.bind(Pad, true, target("Cross"), src("pad.east"), true));
    CHECK(sources(h.set(Pad, true, Ctl), r3).empty());
}

// The back paddles shift by default (right up, left down) in both race layouts: the modern one
// binds them, and under GT3 original the race reads the menu pad, whose paddles press R2 / L2.
// Each is its own control: bound to another action it stops shifting. They read as "Right paddle".
TEST(input_paddles) {
    InputSource right, left, right2, left2, south;
    CHECK(InputSource::parse("pad.paddle1", right) && InputSource::parse("pad.paddle2", left));
    CHECK(InputSource::parse("pad.paddle3", right2) && InputSource::parse("pad.paddle4", left2));
    CHECK(InputSource::parse("pad.south", south));
    CHECK(right.paddle_name() == "Right paddle" && left.paddle_name() == "Left paddle");
    CHECK(right2.paddle_name() == "Right paddle 2" && left2.paddle_name() == "Left paddle 2");
    CHECK(south.paddle_name().empty());
    InputManager input;
    CHECK(input.describe(0, right) == "Right paddle" && input.describe(0, left2) == "Left paddle 2");

    PadTarget reverse, up, down;
    CHECK(PadTarget::parse("Triangle", reverse) && PadTarget::parse("R2", up) && PadTarget::parse("L2", down));
    auto targets = [](const Profile& p, const InputSource& s) {
        std::vector<PadTarget> out;
        for (const Binding& b : p.bindings)
            if (b.source == s) out.push_back(b.target);
        return out;
    };
    using T = std::vector<PadTarget>;
    for (const Profile& layout : {make_race_preset("modern", "pad"), make_preset("pad")}) {
        CHECK(targets(layout, right) == T{up} && targets(layout, left) == T{down});
        Profile p = layout;
        p.bind(reverse, right, true); // Reverse on the right paddle: it no longer shifts up
        CHECK(targets(p, right) == T{reverse} && targets(p, left) == T{down});
        CHECK(std::any_of(p.bindings.begin(), p.bindings.end(),
                          [&](const Binding& b) { return b.target == up; })); // shift up keeps its button
        p.bind(reverse, left, false); // added: the left paddle too
        CHECK(targets(p, left) == T{reverse} && targets(p, right) == T{reverse});
    }
    // A player's race controls under GT3 original start from the menu buttons, paddles included.
    PlayerBindings b;
    b.race_layout = "gt3";
    CHECK(b.race_reads_menu(DeviceKind::Pad));
    b.bind(DeviceKind::Pad, true, reverse, right2, true);
    CHECK(!b.race_reads_menu(DeviceKind::Pad));
    const Profile& race = b.set(DeviceKind::Pad, true, BindingSet::Controller);
    CHECK(targets(race, right2) == T{reverse} && targets(race, right) == T{up});
}

// Player 1 must always have a way through the menus: when nothing they have can confirm (Cross)
// and move (Up / Down or the left stick's Y), the menus outside races read every device
// (InputManager::menu_pad).
TEST(input_menus_drivable) {
    const Profile pad = make_preset("pad"), keys = make_preset("keyboard"), wheel = make_preset("wheel");
    CHECK(menus_drivable(pad, true, false, false));   // the gamepad
    CHECK(menus_drivable(pad, false, false, true));   // its layout's keys
    CHECK(!menus_drivable(pad, false, false, false)); // nothing connected, no keyboard
    CHECK(menus_drivable(keys, false, false, true));
    CHECK(!menus_drivable(keys, true, true, false));  // Keyboard only without a keyboard
    CHECK(menus_drivable(wheel, false, true, false)); // a wheel's buttons and hat
    CHECK(!menus_drivable(Profile{}, true, true, true)); // a joystick nothing is bound to yet
    Profile no_cross = pad;
    PadTarget cross;
    CHECK(PadTarget::parse("Cross", cross));
    no_cross.remove_target(cross);
    CHECK(!menus_drivable(no_cross, true, false, true));
}

// A capture is cancelled by Esc and Android Back (they are never bound), so a key meant for the
// game's back button can't take Cross's place by accident.
TEST(input_capture_cancel) {
    InputManager input;
    auto key = [&](SDL_Scancode k) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = k;
        input.handle_event(e);
    };
    for (SDL_Scancode cancel : {SDL_SCANCODE_ESCAPE, SDL_SCANCODE_AC_BACK}) {
        input.begin_capture();
        CHECK(input.capturing());
        key(cancel);
        CHECK(!input.capturing() && !input.poll_capture());
    }
    input.begin_capture();
    key(SDL_SCANCODE_K);
    InputSource k;
    CHECK(InputSource::parse("key.K", k));
    const std::optional<InputManager::CapturedInput> c = input.poll_capture();
    CHECK(!input.capturing() && c && c->source == k && c->rest == 0);
}

// A wheel has no dead zone around its centre (public issue 134): its axes bound in the binding
// editor get none (a stick's get kStickDeadzone), and the wheel's saved sets drop the stick dead
// zone they were given before. The pad keeps each axis at its full resolution next to its byte.
TEST(input_wheel_axes_no_deadzone) {
    auto src = [](const char* s) {
        InputSource out;
        CHECK(InputSource::parse(s, out));
        return out;
    };
    auto deadzone = [](const Profile& p, const char* target) {
        PadTarget t;
        CHECK(PadTarget::parse(target, t));
        for (const Binding& b : p.bindings)
            if (b.target == t) return b.options.deadzone;
        return -1.0f;
    };
    PadTarget steer;
    CHECK(PadTarget::parse("LX", steer));
    PlayerBindings b;
    CHECK(b.bind(DeviceKind::Wheel, true, steer, src("joy.axis0"), true, AxisInfo{true}));
    CHECK(deadzone(b.set(DeviceKind::Wheel, true, BindingSet::Controller), "LX") == 0);
    CHECK(b.bind(DeviceKind::Joystick, true, steer, src("joy.axis0"), true));
    CHECK(deadzone(b.set(DeviceKind::Joystick, true, BindingSet::Controller), "LX") == kStickDeadzone);
    CHECK(b.bind(DeviceKind::Pad, true, steer, src("pad.leftx"), true));
    CHECK(deadzone(b.set(DeviceKind::Pad, true, BindingSet::Controller), "LX") == kStickDeadzone);
    PlayerBindings old;
    old.load(IniDocument::parse("[player1.wheel.race]\nLX = joy.axis0 deadzone=0.08\nCross = joy.axis1 pedal invert\n"
                                "[player1.wheel.bindings]\nLX = joy.axis0 deadzone=0.08\nLY = joy.axis3 deadzone=0.2\n"
                                "[player1.joystick.race]\nLX = joy.axis0 deadzone=0.08\n"),
             "player1");
    CHECK(deadzone(old.set(DeviceKind::Wheel, true, BindingSet::Controller), "LX") == 0);
    CHECK(deadzone(old.set(DeviceKind::Wheel, false, BindingSet::Controller), "LX") == 0);
    CHECK(deadzone(old.set(DeviceKind::Wheel, false, BindingSet::Controller), "LY") == 0.2f); // chosen: kept
    CHECK(deadzone(old.set(DeviceKind::Joystick, true, BindingSet::Controller), "LX") == kStickDeadzone);

    // The fine axis: what set_axis set, while the byte is still its byte; a byte set alone reads as
    // itself (every byte back to the same byte). A merge keeps the axis furthest from rest, fine
    // value with it.
    PadState p;
    p.set_axis(PadAxis::LX, 1.0f / 450.0f); // a degree on a 900-degree wheel
    CHECK(p.axis(PadAxis::LX) == 128 && p.axis_fine(PadAxis::LX) == 1.0f / 450.0f);
    p.set_axis(PadAxis::LX, -2.0f);
    CHECK(p.axis(PadAxis::LX) == 0 && p.axis_fine(PadAxis::LX) == -1.0f);
    for (int v = 0; v < 256; ++v) {
        p.axes[size_t(PadAxis::LX)] = u8(v);
        CHECK(int(PadState::axis_byte(p.axis_fine(PadAxis::LX))) == v);
    }
    PadState rest, nudged;
    nudged.set_axis(PadAxis::LX, -0.001f);
    const PadState m = merge_pads({rest, nudged});
    CHECK(m.axis(PadAxis::LX) == nudged.axis(PadAxis::LX) && m.axis_fine(PadAxis::LX) == -0.001f);
}

// A pedal bound in the binding editor reads over its whole travel (public issue 134): the axis
// rests at an end, so the capture's half (past the middle) would leave the first half of the
// travel dead. An axis resting in the middle (combined pedals, a stick) keeps its half.
TEST(input_pedal_whole_travel) {
    auto src = [](const char* s) {
        InputSource out;
        CHECK(InputSource::parse(s, out));
        return out;
    };
    auto find = [](const Profile& p, const char* target) {
        PadTarget t;
        CHECK(PadTarget::parse(target, t));
        for (const Binding& b : p.bindings)
            if (b.target == t) return b;
        return Binding{};
    };
    PadTarget gas, brake, steer, look;
    CHECK(PadTarget::parse("Cross", gas) && PadTarget::parse("Square", brake) && PadTarget::parse("LX", steer) &&
          PadTarget::parse("RY+", look));
    Profile p;
    p.bind(gas, src("joy.axis1+"), true, AxisInfo{true, -1.0f}); // rests at -1
    p.bind(brake, src("joy.axis2-"), true, AxisInfo{true, 0.98f}); // rests at +1
    Binding g = find(p, "Cross"), b = find(p, "Square");
    CHECK(g.source.half == InputSource::Half::Full && g.options.pedal && !g.options.invert);
    CHECK(b.source.half == InputSource::Half::Full && b.options.pedal && b.options.invert);
    CHECK(g.source_with_options() == "joy.axis1 pedal" && b.source_with_options() == "joy.axis2 invert pedal");
    p.bind(look, src("joy.axis3+"), true, AxisInfo{false, -1.0f}); // a half axis too, no dead zone
    Binding l = find(p, "RY+");
    CHECK(l.options.pedal && l.options.deadzone == 0);
    p.bind(gas, src("joy.axis1+"), true, AxisInfo{true, 0.0f}); // combined pedals: the half
    g = find(p, "Cross");
    CHECK(g.source.half == InputSource::Half::Positive && !g.options.pedal);
    p.bind(steer, src("joy.axis0-"), true, AxisInfo{true, -1.0f}); // a whole axis: as it reads
    CHECK(!find(p, "LX").options.pedal);
}

TEST(input_steering_curve_shape) {
    // Ends kept, sign kept, rising, and at most ~3.7 times linear at the centre (no power curve's infinite slope:
    // the force feedback oscillated around it, issue 134).
    for (float c = InputManager::kSteeringCurveMin; c <= InputManager::kSteeringCurveMax + 0.001f; c += 0.1f) {
        CHECK(InputManager::curved_steering(0.0f, c) == 0.0f);
        CHECK(InputManager::curved_steering(1.0f, c) == 1.0f && InputManager::curved_steering(-1.0f, c) == -1.0f);
        CHECK(InputManager::curved_steering(-0.3f, c) == -InputManager::curved_steering(0.3f, c));
        CHECK(InputManager::curved_steering(1e-4f, c) / 1e-4f < 3.75f);
        float prev = 0.0f;
        for (int i = 1; i <= 100; ++i) {
            const float y = InputManager::curved_steering(float(i) / 100.0f, c);
            CHECK(y > prev);
            prev = y;
        }
    }
    CHECK(InputManager::curved_steering(0.37f, 1.0f) == 0.37f);
    CHECK(InputManager::curved_steering(0.3f, 0.1f) > 0.5f); // quicker off the centre
    CHECK(InputManager::curved_steering(0.3f, 2.5f) < 0.15f); // finer near it
}

// SDL only lists the wheels it knows: a wheel it doesn't read as a stick, with a stick's dead zone
// over 36 degrees of a 900-degree turn (public issue 134). A wheel's forces tell it from a stick,
// and a gamepad SDL maps never is one.
TEST(input_wheel_identified) {
    CHECK(is_wheel(SDL_JOYSTICK_TYPE_WHEEL, false) && is_wheel(SDL_JOYSTICK_TYPE_WHEEL, true));
    CHECK(is_wheel(SDL_JOYSTICK_TYPE_UNKNOWN, true));
    CHECK(!is_wheel(SDL_JOYSTICK_TYPE_UNKNOWN, false));
    CHECK(!is_wheel(SDL_JOYSTICK_TYPE_GAMEPAD, true) && !is_wheel(SDL_JOYSTICK_TYPE_FLIGHT_STICK, true));
}

// SDL's Logitech driver (macOS, Linux, Android) sends a G29's, G27's or G25's pedals as axes 2 gas,
// 3 brake, 1 clutch; the wheel layout's are 1 gas, 2 brake, as on Windows, where SDL leaves the
// wheel to DirectInput. Read through that driver, the clutch accelerated and the gas braked.
TEST(input_logitech_driver_pedals) {
    CHECK(logitech_driver_pedals(0x046d, 0xc24f, 'h')); // G29
    CHECK(logitech_driver_pedals(0x046d, 0xc29b, 'h') && logitech_driver_pedals(0x046d, 0xc299, 'h')); // G27, G25
    CHECK(!logitech_driver_pedals(0x046d, 0xc24f, 0));     // the same wheel through the system's input
    CHECK(!logitech_driver_pedals(0x046d, 0xc29a, 'h'));   // Driving Force GT: gas 1, brake 2 already
    CHECK(!logitech_driver_pedals(0x346e, 0xc24f, 'h'));   // another maker
    CHECK(logitech_driver_axis(0) == 0);                   // steering
    CHECK(logitech_driver_axis(1) == 2 && logitech_driver_axis(2) == 3 && logitech_driver_axis(3) == 1);
    CHECK(logitech_driver_axis(4) == 4);
}

// A wheel earlier versions took for a joystick keeps what was bound on it, without the stick's dead
// zone; one that already has wheel bindings keeps those.
TEST(input_wheel_adopts_joystick_sets) {
    const char* joystick = "[player1.joystick.race]\nLX = joy.axis0 deadzone=0.08\nCross = joy.axis5 pedal invert\n"
                           "[player1.joystick.bindings]\nCross = joy.button3\n";
    auto line = [](const Profile& p, const char* target) {
        PadTarget t;
        CHECK(PadTarget::parse(target, t));
        for (const Binding& b : p.bindings)
            if (b.target == t) return b.source_with_options();
        return std::string();
    };
    PlayerBindings b;
    b.load(IniDocument::parse(joystick), "player1");
    b.adopt_joystick_sets();
    const Profile& race = b.set(DeviceKind::Wheel, true, BindingSet::Controller);
    CHECK(line(race, "LX") == "joy.axis0" && line(race, "Cross") == "joy.axis5 invert pedal");
    CHECK(line(b.set(DeviceKind::Wheel, false, BindingSet::Controller), "Cross") == "joy.button3");
    PlayerBindings set_up;
    set_up.load(IniDocument::parse(std::string(joystick) + "[player1.wheel.race]\nLX = joy.axis3\n"), "player1");
    set_up.adopt_joystick_sets();
    CHECK(line(set_up.set(DeviceKind::Wheel, true, BindingSet::Controller), "LX") == "joy.axis3");
}

// A controller that drops out and comes back (a bad USB connection) is its player's again under Auto,
// though another gamepad (a second pad, a virtual one) took its place meanwhile.
TEST(input_auto_returns_to_own_pad) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    int real = 0;
    SDL_free(SDL_GetJoysticks(&real));
    if (real) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        SKIP("a real controller is connected");
    }
    auto attach = [](const char* name) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.name = name;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        return SDL_AttachVirtualJoystick(&desc);
    };
    SDL_JoystickID own = attach("Own Pad");
    const SDL_JoystickID other = attach("Other Pad");
    CHECK(own && other);
    {
        InputManager in;
        auto events = [&] {
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
        };
        auto pad_of = [&](int player) { return in.gamepad(player) ? SDL_GetGamepadID(in.gamepad(player)) : 0; };
        events();
        CHECK(pad_of(0) == own && pad_of(1) == other);
        for (int i = 0; i < 2; ++i) { // and again the next time
            SDL_DetachVirtualJoystick(own);
            events();
            CHECK(pad_of(0) == other && pad_of(1) == 0);
            own = attach("Own Pad");
            events();
            CHECK(pad_of(0) == own && pad_of(1) == other);
        }
    }
    SDL_DetachVirtualJoystick(own);
    SDL_DetachVirtualJoystick(other);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// The race's steering dead zone, on SDL's virtual joystick (a device with no type: read as a stick,
// as a wheel without force feedback SDL doesn't list would be): the setting takes the place of the
// bindings' own on Steer and its halves in races and nowhere else, and a wheel keeps its own.
TEST(input_steering_deadzone) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_UNKNOWN;
    desc.name = "Test Joystick";
    desc.naxes = 2;
    desc.nbuttons = 4;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* joy = id ? SDL_OpenJoystick(id) : nullptr;
    CHECK(joy != nullptr);
    if (joy) {
        InputManager in;
        in.set_device_filter(0, desc.name); // player 1 on it, whatever else is connected or connects
        in.set_background(true); // no window has the focus here
        auto axis = [&](Sint16 v) {
            SDL_SetJoystickVirtualAxis(joy, 0, v);
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
            in.update(1.0 / 60);
        };
        axis(0);
        CHECK(in.kind(0) == DeviceKind::Joystick && !in.wheel_steering(0));
        CHECK(in.steering_deadzone(0) == kStickDeadzone);
        InputSource src;
        PadTarget steer;
        CHECK(InputSource::parse("joy.axis0", src) && PadTarget::parse("LX", steer));
        CHECK(in.bind_race(0, steer, src, true));
        CHECK(in.bind(0, steer, src, true));
        const Sint16 five = 1638; // 5 % of the way to full lock
        axis(five);
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == 0 && in.pad(0).axis_fine(PadAxis::LX) == 0); // both inside 8 %
        axis(32767);
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == 1.0f); // full lock stays full lock

        in.set_steering_deadzone(0, 0);
        axis(five);
        CHECK(std::fabs(in.race_pad(0).axis_fine(PadAxis::LX) - 0.05f) < 0.001f);
        CHECK(in.pad(0).axis_fine(PadAxis::LX) == 0); // the menus: the binding's own

        in.set_steering_deadzone(0, 0.2f); // from 20 %, full lock kept
        axis(5000);
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == 0);
        axis(16384);
        CHECK(std::fabs(in.race_pad(0).axis_fine(PadAxis::LX) - 0.375f) < 0.001f); // (0.5 - 0.2) / 0.8
        axis(32767);
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == 1.0f);

        PadTarget left; // Steer left and Steer right read it too
        InputSource half;
        CHECK(PadTarget::parse("LX-", left) && InputSource::parse("joy.axis0-", half));
        CHECK(in.bind_race(0, left, half, true));
        axis(-5000);
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == 0);
        in.set_steering_deadzone(0, 0);
        axis(-5000);
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) < -0.1f);

        in.set_steering_deadzone(0, 9.0f); // clamped
        CHECK(in.steering_deadzone(0) == InputManager::kSteeringDeadzoneMax);
        in.set_steering_deadzone(0, 0.11f);
        IniDocument cfg;
        in.save(cfg);
        CHECK(cfg.get("player1", "steering_deadzone") == "0.11" && cfg.get("player1", "wheel_steering_deadzone") == "0.00");
        cfg.set("player1", "wheel_steering_deadzone", "nonsense");
        InputManager again;
        again.load(cfg);
        CHECK(again.steering_deadzone(0) == 0.11f);
        cfg.set("player1", "steering_deadzone", "9");
        again.load(cfg);
        CHECK(again.steering_deadzone(0) == InputManager::kSteeringDeadzoneMax);
        in.set_background(false);
        SDL_CloseJoystick(joy);
    }
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// The wheel layout's pedals on axes that aren't: an axis idling at the centre since it connected (a
// Simucube's Y axis) doesn't hold gas and Cross half way, in races or menus. One that moves is an
// axis like any other (some pedals report the middle until first pressed).
TEST(input_pedal_on_idle_centred_axis) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_WHEEL;
    desc.name = "Test Wheel";
    desc.naxes = 3;
    desc.nbuttons = 10;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* wheel = id ? SDL_OpenJoystick(id) : nullptr;
    CHECK(wheel != nullptr);
    if (wheel) {
        InputManager in;
        in.set_device_filter(0, desc.name); // player 1 on it, whatever else is connected or connects
        in.set_background(true); // no window has the focus here
        auto frame = [&] {
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
            in.update(1.0 / 60);
        };
        SDL_SetJoystickVirtualAxis(wheel, 1, 0); // reports the middle; axis 2 hasn't reported at all
        frame();
        CHECK(in.kind(0) == DeviceKind::Wheel);
        Sint16 rest = 1;
        CHECK(SDL_GetJoystickAxisInitialState(wheel, 1, &rest) && rest == 0);
        for (int i = 0; i < 3; ++i) frame();
        CHECK(!in.race_pad(0).down(PadButton::Cross) && !in.race_pad(0).down(PadButton::Square));
        CHECK(!in.pad(0).down(PadButton::Cross) && !in.pad(0).down(PadButton::Square));
        SDL_SetJoystickVirtualAxis(wheel, 1, 32767); // released, as the pedal it turns out to be
        frame();
        CHECK(!in.race_pad(0).down(PadButton::Cross));
        SDL_SetJoystickVirtualAxis(wheel, 1, 0); // half way down
        frame();
        CHECK(in.race_pad(0).down(PadButton::Cross) && in.race_pad(0).press(PadButton::Cross) == 128);
        CHECK(!in.race_pad(0).down(PadButton::Square)); // the other still idle
        in.set_background(false);
        SDL_CloseJoystick(wheel);
    }
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// A wheel's pedals captured in Settings and the steering curve, on SDL's virtual wheel: half a
// pedal's travel is half pressure, and the race (not the menus) steers through the wheel's curve,
// kept apart from other controllers' and saved per player.
TEST(input_virtual_wheel_pedals_and_steering_curve) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_WHEEL;
    desc.name = "Test Wheel";
    desc.naxes = 3;
    desc.nbuttons = 10;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* wheel = id ? SDL_OpenJoystick(id) : nullptr;
    CHECK(wheel != nullptr);
    if (wheel) {
        InputManager in;
        in.set_device_filter(0, desc.name); // player 1 on it, whatever else is connected or connects
        in.set_background(true); // no window has the focus here
        auto axis = [&](int a, Sint16 v) { SDL_SetJoystickVirtualAxis(wheel, a, v); };
        auto frame = [&] {
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
            in.update(1.0 / 60);
        };
        axis(1, -32768), axis(2, 32767); // gas rests at -1, brake at +1
        frame();
        CHECK(in.kind(0) == DeviceKind::Wheel && in.wheel_steering(0));
        auto capture = [&](int a, Sint16 to, const char* target) {
            in.begin_capture(0);
            axis(a, to);
            frame();
            std::optional<InputManager::CapturedInput> c = in.poll_capture();
            CHECK(c && c->source.kind == InputSource::Kind::JoyAxis && c->source.code == a);
            PadTarget t;
            CHECK(PadTarget::parse(target, t));
            if (c) CHECK(in.bind_race(0, t, c->source, true, c->rest));
        };
        capture(1, 32767, "Cross");
        capture(2, -32768, "Square");
        axis(1, 0), axis(2, 0); // both half way down
        frame();
        CHECK(in.race_pad(0).press(PadButton::Cross) == 128 && in.race_pad(0).press(PadButton::Square) == 128);
        axis(1, -32768), axis(2, 32767);
        frame();
        CHECK(!in.race_pad(0).down(PadButton::Cross) && !in.race_pad(0).down(PadButton::Square));
        axis(1, -29491), axis(2, 29491); // 5 % down: pressed (the race's pedal threshold, not 12 %)
        frame();
        CHECK(in.race_pad(0).press(PadButton::Cross) == 13 && in.race_pad(0).press(PadButton::Square) == 13);
        axis(1, -32440), axis(2, 32440); // 1 %: the rest's noise
        frame();
        CHECK(!in.race_pad(0).down(PadButton::Cross) && !in.race_pad(0).down(PadButton::Square));
        axis(1, -32768), axis(2, 32767);

        CHECK(in.steering_deadzone(0) == 0); // a wheel's own
        axis(0, 328); // 1 % of the way to full lock
        frame();
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) > 0.009f);
        in.set_steering_deadzone(0, 0.02f);
        frame();
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == 0);
        in.set_steering_deadzone(0, 0);
        axis(0, 0);

        CHECK(in.steering_curve(0) == 1.0f);
        in.set_steering_curve(0, 2.0f);
        axis(0, 16384); // half lock to the right
        frame();
        CHECK(std::fabs(in.race_pad(0).axis_fine(PadAxis::LX) - 0.35f / 1.2f) < 0.001f); // (0.6^2 - 0.1^2) / (1.1^2 - 0.1^2)
        CHECK(std::fabs(in.pad(0).axis_fine(PadAxis::LX) - 0.5f) < 0.001f); // the menus: as it is
        axis(0, -32768);
        frame();
        CHECK(in.race_pad(0).axis_fine(PadAxis::LX) == -1.0f); // full lock stays full lock
        IniDocument cfg;
        in.save(cfg);
        CHECK(cfg.get("player1", "wheel_steering_curve") == "2.00" && cfg.get("player1", "steering_curve") == "1.00");
        cfg.set("player1", "steering_curve", "9");
        InputManager again;
        again.load(cfg);
        CHECK(again.steering_curve(0) == 2.0f);
        again.set_device_filter(0, InputManager::kKeyboardOnly); // not the wheel: the other curve
        CHECK(again.steering_curve(0) == InputManager::kSteeringCurveMax);
        in.set_background(false);
        SDL_CloseJoystick(wheel);
    }
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// A controller's triggers on the race's accelerator and brake (the modern layout's) press from the
// race's pedal threshold, as a wheel's pedals do: the first 12 % of their travel did nothing, then
// the throttle jumped to 12 %. The menus and a shift on a trigger keep the 12 %.
TEST(input_triggers_race_pedal_threshold) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.name = "Trigger Pad";
    desc.nbuttons = 1;
    desc.button_mask = 1u << SDL_GAMEPAD_BUTTON_SOUTH;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* pad = id ? SDL_OpenJoystick(id) : nullptr;
    SDL_Gamepad* gp = id ? SDL_OpenGamepad(id) : nullptr;
    CHECK(pad != nullptr && gp != nullptr);
    if (pad && gp) {
        InputManager in;
        in.set_device_filter(0, desc.name);
        in.set_background(true);
        auto frame = [&] {
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
            in.update(1.0 / 60);
        };
        // A trigger at `t` (0..1) of its travel, as the gamepad reads it.
        auto triggers = [&](float t) {
            for (SDL_GamepadAxis a : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) {
                Sint16 raw = -32768;
                while (raw < 32767 && SDL_GetGamepadAxis(gp, a) < Sint16(t * 32767.0f)) {
                    SDL_SetJoystickVirtualAxis(pad, a, raw = Sint16(std::min(32767, raw + 64)));
                    SDL_UpdateJoysticks();
                }
            }
        };
        triggers(0.0f);
        frame();
        CHECK(in.kind(0) == DeviceKind::Pad);
        CHECK(!in.race_pad(0).down(PadButton::Cross) && !in.race_pad(0).down(PadButton::Square));
        triggers(0.05f); // 5 %: gas and brake, at their pressure
        frame();
        const PadState& race = in.race_pad(0);
        CHECK(race.down(PadButton::Cross) && race.down(PadButton::Square));
        CHECK(race.press(PadButton::Cross) >= 12 && race.press(PadButton::Cross) <= 14);
        CHECK(race.press(PadButton::Square) >= 12 && race.press(PadButton::Square) <= 14);
        CHECK(!in.pad(0).down(PadButton::L2) && !in.pad(0).down(PadButton::R2)); // the menus: not yet
        triggers(0.2f);
        frame();
        CHECK(in.pad(0).down(PadButton::L2) && in.pad(0).down(PadButton::R2));
        in.set_background(false);
    }
    if (gp) SDL_CloseGamepad(gp);
    if (pad) SDL_CloseJoystick(pad);
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// A button or key on a whole stick axis (Steer, the menu sticks) could push it only one way: it is
// refused, and the axis keeps its inputs (the keyboard's A / D halves included). Tilt sits in the
// keyboard's set, so it is read whatever the controller, a phone with no pad included.
TEST(input_full_axis_and_tilt) {
    auto src = [](const char* s) {
        InputSource out;
        CHECK(InputSource::parse(s, out));
        return out;
    };
    PadTarget steer;
    CHECK(PadTarget::parse("LX", steer));
    PlayerBindings b;
    const std::string before = b.combined(DeviceKind::Pad, true).name;
    CHECK(!b.bind(DeviceKind::Pad, true, steer, src("key.K"), true));
    CHECK(!b.bind(DeviceKind::Pad, true, steer, src("pad.south"), true));
    CHECK(!b.custom(DeviceKind::Pad, true) && b.combined(DeviceKind::Pad, true).name == before);
    CHECK(b.bind(DeviceKind::Pad, true, steer, src("pad.rightx"), true)); // an analog input is fine
    // Tilt.
    CHECK(binding_set(src("tilt")) == BindingSet::Keyboard);
    InputManager phone;
    phone.load(IniDocument::parse("[player1]\npreset = racing\n[player1.bindings]\nLX = pad.leftx | tilt curve=1.5\n"));
    CHECK(phone.kind(0) == DeviceKind::Keyboard); // no pad
    bool tilt = false;
    for (const Binding& x : phone.profile(0).bindings) tilt |= x.source.kind == InputSource::Kind::Tilt;
    CHECK(tilt);
}

// A config with no custom sections shows no Custom row, whatever the kind in use (a playtest config
// with a DualSense showed Race controls = Custom).
TEST(input_no_false_custom) {
    // An old version's config set to Modern with no custom sections, and the same after a save.
    for (const char* controller : {"", "controller = auto\n"}) {
    const IniDocument cfg = IniDocument::parse(
        std::string("[player1]\npreset = racing\ndevice = auto\nkeyboard = on\nrace = modern\nphone_vibration = off\n") +
        controller + "[player2]\npreset = racing\ndevice = auto\nkeyboard = off\nrace = modern\n" + controller);
    InputManager input;
    input.load(cfg);
    for (int p = 0; p < InputManager::kMaxPlayers; ++p) {
        CHECK(!input.is_custom(p) && !input.is_race_custom(p) && input.race_layout(p) == "modern");
        IniDocument out;
        input.save(out);
        for (const char* s : {".bindings", ".race", ".wheel.bindings", ".keyboard.race"})
            CHECK(!out.find("player" + std::to_string(p + 1) + s));
    }
    for (const char* sec : {"player1", "player2"}) {
        PlayerBindings b;
        if (*controller) b.load(cfg, sec);
        else b.load_old(cfg, sec);
        for (DeviceKind k : {DeviceKind::Pad, DeviceKind::Wheel, DeviceKind::Joystick, DeviceKind::Keyboard})
            CHECK(!b.has_custom(k, false) && !b.has_custom(k, true) && !b.custom(k, true));
    }
    }
}

// Choosing a layout keeps the custom set: it stays saved and comes back with Custom, for the race
// controls and the menu buttons alike.
TEST(input_custom_kept) {
    PadTarget view, circle;
    InputSource rb, k;
    CHECK(PadTarget::parse("R1", view) && PadTarget::parse("Circle", circle));
    CHECK(InputSource::parse("pad.rightshoulder", rb) && InputSource::parse("key.K", k));
    auto has = [](const Profile& p, const PadTarget& t, const InputSource& src) {
        return std::any_of(p.bindings.begin(), p.bindings.end(), [&](const Binding& b) { return b.target == t && b.source == src; });
    };
    PlayerBindings b;
    CHECK(b.bind(DeviceKind::Pad, true, view, rb, true) && b.bind(DeviceKind::Pad, false, circle, k, true));
    CHECK(b.custom(DeviceKind::Pad, true) && b.custom(DeviceKind::Pad, false));
    b.set_race_layout(DeviceKind::Pad, "modern"); // Modern chosen
    b.reset(DeviceKind::Pad, false);              // the menu layout chosen
    CHECK(!b.custom(DeviceKind::Pad, true) && b.has_custom(DeviceKind::Pad, true));
    CHECK(!b.custom(DeviceKind::Pad, false) && b.has_custom(DeviceKind::Pad, false));
    CHECK(!has(b.combined(DeviceKind::Pad, true), view, rb) && !has(b.combined(DeviceKind::Pad, false), circle, k));
    IniDocument out;
    b.save(out, "player1");
    CHECK(out.get("player1.race", "R1") == "pad.rightshoulder" && out.get("player1", "race_custom") == "off");
    CHECK(out.find("player1.keyboard.bindings") && out.get("player1", "menu_custom") == "off");
    PlayerBindings again;
    again.load(out, "player1");
    CHECK(again.has_custom(DeviceKind::Pad, true) && !again.custom(DeviceKind::Pad, true));
    again.use_custom(true); // Custom chosen again
    again.use_custom(false);
    CHECK(has(again.combined(DeviceKind::Pad, true), view, rb) && has(again.combined(DeviceKind::Pad, false), circle, k));
    // Through InputManager (no device here: the keyboard's set).
    InputManager input;
    CHECK(input.bind_race(0, view, k, true) && input.is_race_custom(0));
    input.set_race_layout(0, "gt3");
    CHECK(!input.is_race_custom(0) && input.has_custom(0, true) && input.race_uses_menu_pad(0));
    input.use_custom(0, true);
    CHECK(input.is_race_custom(0) && !input.race_uses_menu_pad(0) && has(input.race_profile(0), view, k));
}

// GT3 original is a starting point: editing a race control under it makes custom race controls
// from its mapping (the menu buttons' inputs, both sets) plus the edit, replacing a kept custom set
// (Settings asks first).
TEST(input_gt3_start_custom) {
    PadTarget view, accel;
    InputSource rb, south, ret, east;
    CHECK(PadTarget::parse("R1", view) && PadTarget::parse("Cross", accel));
    CHECK(InputSource::parse("pad.rightshoulder", rb) && InputSource::parse("pad.south", south));
    CHECK(InputSource::parse("key.Return", ret) && InputSource::parse("pad.east", east));
    auto has = [](const Profile& p, const PadTarget& t, const InputSource& src) {
        return std::any_of(p.bindings.begin(), p.bindings.end(), [&](const Binding& b) { return b.target == t && b.source == src; });
    };
    PlayerBindings b;
    CHECK(b.bind(DeviceKind::Pad, true, accel, east, true)); // a custom set made under Modern
    b.set_race_layout(DeviceKind::Pad, "gt3");
    CHECK(b.race_reads_menu(DeviceKind::Pad) && b.has_custom(DeviceKind::Pad, true));
    CHECK(b.bind(DeviceKind::Pad, true, view, rb, true)); // edited under GT3 original
    CHECK(b.custom(DeviceKind::Pad, true) && !b.race_reads_menu(DeviceKind::Pad));
    const Profile race = b.combined(DeviceKind::Pad, true);
    CHECK(has(race, view, rb));                                // the edit
    CHECK(has(race, accel, south) && has(race, accel, ret));   // GT3's Cross, from the menu buttons
    CHECK(!has(race, accel, east));                            // the old custom set replaced
}

// Player 2's default keys sit around I / J / K / L, apart from player 1's: no key is in both
// players' defaults (race and menu buttons), and player 1's right stick is off that cluster.
TEST(input_player_keys_apart) {
    auto keys = [](const Profile& p) {
        std::vector<int> out;
        for (const Binding& b : p.bindings)
            if (b.source.kind == InputSource::Kind::Key) out.push_back(b.source.code);
        return out;
    };
    PlayerBindings p1, p2;
    p2.player2 = true;
    std::vector<int> one, two;
    for (bool race : {false, true}) {
        for (int c : keys(p1.set(DeviceKind::Keyboard, race, BindingSet::Keyboard))) one.push_back(c);
        for (int c : keys(p2.set(DeviceKind::Keyboard, race, BindingSet::Keyboard))) two.push_back(c);
    }
    for (int c : two) CHECK(std::find(one.begin(), one.end(), c) == one.end());
    // Every one of player 2's keys parsed: 14 menu buttons, 11 race controls.
    CHECK(keys(p2.set(DeviceKind::Keyboard, false, BindingSet::Keyboard)).size() == 14);
    CHECK(keys(p2.set(DeviceKind::Keyboard, true, BindingSet::Keyboard)).size() == 11);
    // Race: I accelerates, K brakes, J / L steer.
    InputSource i, k, j;
    CHECK(InputSource::parse("key.I", i) && InputSource::parse("key.K", k) && InputSource::parse("key.J", j));
    PadTarget accel, brake, left;
    CHECK(PadTarget::parse("Cross", accel) && PadTarget::parse("Square", brake) && PadTarget::parse("LX-", left));
    const Profile& race = p2.set(DeviceKind::Keyboard, true, BindingSet::Keyboard);
    auto on = [&](const PadTarget& t, const InputSource& s) {
        return std::any_of(race.bindings.begin(), race.bindings.end(), [&](const Binding& b) { return b.target == t && b.source == s; });
    };
    CHECK(on(accel, i) && on(brake, k) && on(left, j));
    // Player 1's right stick: Home / End / Page Up / Page Down.
    InputSource home;
    CHECK(InputSource::parse("key.Home", home));
    PadTarget rx;
    CHECK(PadTarget::parse("RX-", rx));
    const Profile& menu1 = p1.set(DeviceKind::Keyboard, false, BindingSet::Keyboard);
    CHECK(std::any_of(menu1.bindings.begin(), menu1.bindings.end(), [&](const Binding& b) { return b.target == rx && b.source == home; }));
    // InputManager gives player 2 their own set.
    InputManager input;
    CHECK(input.bindings(1, true, BindingSet::Keyboard).bindings.size() == race.bindings.size());
}

// Any binding can come from any connected device: an input captured from another device than the
// player's Controller names it (InputSource::device), and reads only that device; untagged ones read
// the Controller. Two devices of one name are told apart ("#2"), a named device that isn't connected
// presses nothing, and Auto never hands the other player a device someone's bindings name.
TEST(input_binding_devices) {
    // No serial or port path reported: the name, and the order among devices of that name.
    const std::vector<DeviceId> names = {{"Wireless Controller", "", ""}, {"G29 Pedals", "", ""},
                                         {"Wireless Controller", "", ""}};
    CHECK(device_tag(names, 0) == "Wireless Controller" && device_tag(names, 1) == "G29 Pedals");
    CHECK(device_tag(names, 2) == "Wireless Controller#2");
    CHECK(find_device_tag(names, "Wireless Controller#2") == 2 && find_device_tag(names, "Wireless Controller") == 0);
    CHECK(find_device_tag(names, "G29 Pedals") == 1);
    CHECK(find_device_tag(names, "Wireless Controller#3") == -1 && find_device_tag(names, "Missing") == -1); // not connected
    CHECK(find_device_tag({}, "G29 Pedals") == -1);
    CHECK(device_tag_label(names, "Wireless Controller#2") == "Wireless Controller 2");
    CHECK(device_tag_label(names, "G29 Pedals") == "G29 Pedals" && device_tag_label({}, "Pad#2") == "Pad 2");
    // Serials: two identical pads keep their bindings whichever connects first.
    const std::vector<DeviceId> first = {{"DualSense Wireless Controller", "aa:01", "p1"},
                                         {"DualSense Wireless Controller", "bb:02", "p2"}};
    const std::vector<DeviceId> reversed = {first[1], first[0]};
    const std::string second_pad = device_tag(first, 1);
    CHECK(second_pad == "DualSense Wireless Controller@s:bb:02");
    CHECK(find_device_tag(first, second_pad) == 1 && find_device_tag(reversed, second_pad) == 0);
    CHECK(device_tag_label(first, second_pad) == "DualSense Wireless Controller 2"); // never the serial
    CHECK(device_tag_label(reversed, second_pad) == "DualSense Wireless Controller");
    // The name first: a serial on a device of another name doesn't match.
    CHECK(find_device_tag({{"Other Pad", "bb:02", ""}}, second_pad) == -1);
    // Pad B switched off: its binding reads nothing, never the look-alike pad A (whose R2 may
    // accelerate). The same for a port path.
    CHECK(find_device_tag({first[0]}, second_pad) == -1);
    CHECK(find_device_tag({{"Pad", "", "usb-1"}}, "Pad@p:usb-2") == -1);
    // Never the player's own Controller: its inputs are untagged, so a tag landing on it reads nothing.
    CHECK(resolve_device_tag(first, second_pad, 0) == 1 && resolve_device_tag(first, second_pad, 1) == -1);
    CHECK(resolve_device_tag(names, "Wireless Controller#2", 2) == -1 && resolve_device_tag(names, "G29 Pedals", -1) == 1);
    // Port paths when there's no serial, or the serial doesn't tell them apart.
    const std::vector<DeviceId> ports = {{"Pad", "", "usb-1"}, {"Pad", "", "usb-2"}};
    CHECK(device_tag(ports, 1) == "Pad@p:usb-2");
    CHECK(find_device_tag({ports[1], ports[0]}, "Pad@p:usb-2") == 0);
    const std::vector<DeviceId> same_serial = {{"Pad", "000", ""}, {"Pad", "000", ""}};
    CHECK(device_tag(same_serial, 1) == "Pad#2" && find_device_tag(same_serial, "Pad#2") == 1);
    // A tag saved before a serial was known still finds its device by name and order.
    CHECK(find_device_tag(first, "DualSense Wireless Controller#2") == 1);
    // Auto: a device the other player's bindings name is reserved.
    CHECK((reserved_devices(names, {"Wireless Controller#2"}) == std::vector<bool>{false, false, true}));
    CHECK((reserved_devices(names, {"Missing"}) == std::vector<bool>{false, false, false}));
    CHECK((reserved_devices(reversed, {second_pad}) == std::vector<bool>{true, false}));
    // Saved as the binding's device option, and read back.
    auto bindings = Binding::parse_line("Square", "pad.lefttrigger device=Wireless%20Controller#2 | pad.lefttrigger");
    CHECK(bindings.size() == 2);
    if (bindings.size() != 2) return;
    CHECK(bindings[0].source.device == "Wireless Controller#2" && bindings[1].source.device.empty());
    CHECK(!(bindings[0].source == bindings[1].source)); // a tagged input is another input
    CHECK(bindings[0].source_with_options() == "pad.lefttrigger device=Wireless%20Controller#2");
    auto again = Binding::parse_line("Square", bindings[0].source_with_options());
    CHECK(again.size() == 1 && again[0].source == bindings[0].source);
    // Brake on a second pad's trigger, added (Square) beside the player's own trigger.
    PlayerBindings b;
    PadTarget brake;
    CHECK(PadTarget::parse("Square", brake));
    CHECK(b.bind(DeviceKind::Pad, true, brake, bindings[0].source, false));
    std::vector<InputSource> on_brake;
    for (const Binding& x : b.set(DeviceKind::Pad, true, BindingSet::Controller).bindings)
        if (x.target == brake) on_brake.push_back(x.source);
    CHECK(on_brake.size() == 2 && on_brake[0] == bindings[1].source && on_brake[1] == bindings[0].source);
    CHECK(b.devices() == std::vector<std::string>{"Wireless Controller#2"});
    IniDocument out;
    b.save(out, "player1");
    CHECK(out.get("player1.race", "Square") == "pad.lefttrigger | pad.lefttrigger device=Wireless%20Controller#2");
    PlayerBindings loaded;
    loaded.load(out, "player1");
    CHECK(loaded.devices() == b.devices());
    // Shown with the device's name; with no such device connected it reads nothing (no device here).
    InputManager input;
    CHECK(input.describe(0, bindings[0].source) == "Wireless Controller 2: Left trigger");
    CHECK(input.describe(0, bindings[1].source) == "Left trigger");
    InputSource axis2;
    CHECK(InputSource::parse("joy.axis2", axis2));
    axis2.device = "G29 Pedals";
    CHECK(input.describe(0, axis2) == "G29 Pedals: Axis 2");
    CHECK(!input.wheel_steering(0));
}

// Settings reads every controller and the keyboard with the default buttons as well as player 1's
// pad, so a controller choice or bindings that leave player 1's controller dead (Keyboard only,
// custom bindings, the keyboard switched off) can always be changed back. Player 1's pad, which the
// game's menus and races read, is unchanged.
TEST(input_settings_menu_any_device) {
    auto bit = [](PadButton b) { return u16(1u << unsigned(b)); };
    PadState a, b;
    a.connected = true;
    a.buttons = bit(PadButton::Cross);
    a.pressure[size_t(PadButton::Cross)] = 40;
    a.axes[size_t(PadAxis::LY)] = 0; // stick up
    b.connected = true;
    b.buttons = bit(PadButton::Down) | bit(PadButton::Cross);
    b.pressure[size_t(PadButton::Cross)] = 200;
    b.axes[size_t(PadAxis::LY)] = 200; // less far from rest
    b.axes[size_t(PadAxis::LX)] = 250;
    PadState m = merge_pads({a, b, PadState{}});
    CHECK(m.connected && m.down(PadButton::Cross) && m.down(PadButton::Down) && !m.down(PadButton::Up));
    CHECK(m.press(PadButton::Cross) == 200);
    CHECK(m.axis(PadAxis::LY) == 0 && m.axis(PadAxis::LX) == 250 && m.axis(PadAxis::RX) == 128); // no cancelling
    CHECK(!merge_pads({}).connected && merge_pads({}).buttons == 0);

    auto press = [](InputManager& in, SDL_Scancode key) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = key;
        in.handle_event(e);
        in.update(0.016);
    };
    // Custom bindings: player 1's own (K = Cross) and the default keys both work there.
    InputManager custom;
    custom.load(IniDocument::parse("[player1]\ncontroller = auto\n[player1.keyboard.bindings]\nCross = key.K\n"));
    press(custom, SDL_SCANCODE_K);
    CHECK(custom.pad(0).down(PadButton::Cross) && custom.any_device_pad().down(PadButton::Cross));
    press(custom, SDL_SCANCODE_DOWN);
    CHECK(custom.any_device_pad().down(PadButton::Down) && !custom.pad(0).down(PadButton::Down));
    press(custom, SDL_SCANCODE_ESCAPE);
    CHECK(custom.any_device_pad().down(PadButton::Triangle) && !custom.pad(0).down(PadButton::Triangle));
    custom.update(0.016);
    CHECK(custom.any_device_pad().buttons == 0);
    // Player 1's touch controls are part of player 1's pad.
    PadState ov;
    ov.connected = true;
    ov.buttons = bit(PadButton::Circle);
    custom.set_overlay(0, ov);
    custom.update(0.016);
    CHECK(custom.any_device_pad().down(PadButton::Circle));
}

// Without a bound Cross, even a host that lists a keyboard takes the same menu fallback
// as Android when it delivers key events without listing the keyboard.
TEST(input_menu_fallback_respects_remapped_keys) {
    InputManager in;
    in.load(IniDocument::parse("[player1]\ncontroller = keyboard\n[player1.keyboard.bindings]\n"
                               "Up = key.W\nDown = key.S\nLeft = key.A\nRight = key.D\n"));
    auto press = [&](SDL_Scancode key) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = key;
        in.handle_event(e);
        in.update(0.016);
    };
    auto direction = [&](SDL_Scancode key, PadButton button) {
        press(key);
        CHECK(in.pad(0).down(button));
        CHECK(in.menu_pad().buttons == in.pad(0).buttons);
        CHECK(in.any_device_pad().buttons == in.pad(0).buttons);
        CHECK(in.any_device_pad().axis(PadAxis::LX) == 128);
    };
    direction(SDL_SCANCODE_S, PadButton::Down);
    CHECK(in.race_pad(0).down(PadButton::Square)); // modern race brake
    direction(SDL_SCANCODE_W, PadButton::Up);
    CHECK(in.race_pad(0).down(PadButton::Cross)); // accelerator
    direction(SDL_SCANCODE_A, PadButton::Left);
    direction(SDL_SCANCODE_D, PadButton::Right);
    press(SDL_SCANCODE_RETURN); // an unused default can still get us back into Settings
    CHECK(in.menu_pad().down(PadButton::Cross) && !in.pad(0).down(PadButton::Cross));
    in.reset_bindings(0);
    press(SDL_SCANCODE_W);
    CHECK(in.any_device_pad().down(PadButton::Cross) && !in.any_device_pad().down(PadButton::Up));
}

// [input] background: off by default, read and saved. With the game's window unfocused a
// controller's press reaches the game only while it is on, or held on (a macOS file dialog);
// with the focus it always does. SDL's dummy video driver gives a shown window the focus and a
// hidden one none.
TEST(input_background_controllers) {
    IniDocument out;
    InputManager off;
    off.load(IniDocument::parse("[player1]\ncontroller = auto\n"));
    off.save(out);
    CHECK(!off.background() && out.get("input", "background") == "off");
    InputManager on;
    on.load(IniDocument::parse("[input]\nbackground = on\n"));
    on.save(out);
    CHECK(on.background() && out.get("input", "background") == "on");
    on.set_background(false); // SDL's default again
#if GT3R_XR
    SKIP("VR builds always read controllers in the background");
#endif

    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    const bool init = SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    if (!init) SKIP("no SDL dummy video driver");
    SDL_Window* window = SDL_CreateWindow("unfocused", 64, 64, SDL_WINDOW_HIDDEN);
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = 1;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* pad = id ? SDL_OpenJoystick(id) : nullptr;
    CHECK(window && pad && !SDL_GetKeyboardFocus());
    if (window && pad) {
        auto press = [pad] { // the button's state after a press, released again
            SDL_SetJoystickVirtualButton(pad, 0, true);
            SDL_UpdateJoysticks();
            const bool down = SDL_GetJoystickButton(pad, 0);
            SDL_SetJoystickVirtualButton(pad, 0, false);
            SDL_UpdateJoysticks();
            return down;
        };
        InputManager in;
        CHECK(!press());
        in.set_background(true);
        CHECK(press());
        in.set_background(false);
        CHECK(!press());
        in.hold_background(true); // the dialog's hold, the setting off
        CHECK(press());
        in.hold_background(false);
        CHECK(!press());
        in.set_background(true); // the setting on: the hold's end keeps it
        in.hold_background(true);
        in.hold_background(false);
        CHECK(press());
        in.set_background(false);
        SDL_ShowWindow(window); // the window in front
        CHECK(SDL_GetKeyboardFocus() == window && press());
    }
    if (pad) SDL_CloseJoystick(pad);
    if (id) SDL_DetachVirtualJoystick(id);
    if (window) SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK);
}

TEST(touch_tap_shorter_than_a_frame) {
    TouchControls t;
    t.set_layout(TouchLayout::Menu);
    const Widget cross = *find_widget(t, Widget::Kind::Button, PadButton::Cross);
    t.finger_down(1, cross.x, cross.y, 1.0f);
    t.finger_up(1); // down and up between two frames
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross)); // reported once...
    t.update(0.016, 0);
    CHECK(!t.pad().down(PadButton::Cross)); // ...then released
}

TEST(touch_controls_use_side_bars) {
    // 20:9 phone: the 16:9 game area leaves ~80 UI units on each side.
    TouchConfig drag;
    drag.steering = TouchConfig::Steering::Drag;
    TouchControls t = driving(drag);
    t.set_screen(-80, 0, 720, 360);
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    CHECK(gas.x + gas.w > 690); // anchored to the right edge of the screen
    const Widget steer = *find_widget(t, Widget::Kind::Steering);
    CHECK(steer.x == -80.0f);
    CHECK(t.finger_down(1, -60, 300, 1.0f)); // a touch in the left bar steers
    t.finger_move(1, -60 + 0.14f * 640 * 0.5f, 300, 1.0f);
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_f(PadAxis::LX) - 0.5f) < 0.02f);
    // A smaller "screen" than the game area is ignored.
    t.set_screen(10, 10, 600, 300);
    CHECK(find_widget(t, Widget::Kind::Pedal, PadButton::Cross)->x + gas.w <= 640.0f);
}

TEST(touch_controls_avoid_cutout_insets) {
    // Phone with a display cutout on the left (27 UI units) and small
    // rounded-corner insets elsewhere.
    TouchControls t;
    t.set_layout(TouchLayout::Menu);
    t.set_screen(-70, 0, 710, 360);
    const float pad_x = find_widget(t, Widget::Kind::DPad)->x;
    t.set_insets(27, 11, 11, 11);
    CHECK(find_widget(t, Widget::Kind::DPad)->x >= -70 + 27 + 4 - 0.01f); // clear of the cutout
    CHECK(find_widget(t, Widget::Kind::DPad)->x > pad_x);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::L1)->x >= -70 + 31 - 0.01f);
    // Left-handed: the pedals move to the cutout side and keep clear of it.
    TouchConfig lh;
    lh.left_handed = true;
    TouchControls d = driving(lh);
    d.set_screen(-70, 0, 710, 360);
    d.set_insets(27, 11, 11, 11);
    const Widget gas = *find_widget(d, Widget::Kind::Pedal, PadButton::Cross);
    CHECK(gas.x >= -70 + 31 - 0.01f && gas.x < 0);
    // Right-handed: the pedals keep their normal margin from the right edge.
    TouchControls r = driving();
    r.set_screen(-70, 0, 710, 360);
    const float gx = find_widget(r, Widget::Kind::Pedal, PadButton::Cross)->x;
    r.set_insets(27, 11, 11, 11);
    CHECK(std::fabs(find_widget(r, Widget::Kind::Pedal, PadButton::Cross)->x - (gx - 1)) < 0.01f); // 11 + 4 vs 14
}

TEST(touch_safe_area) {
    TouchConfig drag; // the drag zone
    drag.steering = TouchConfig::Steering::Drag;
    TouchControls t = driving(drag);
    TouchRect hidden = t.safe_area();
    CHECK(hidden.x == 0 && hidden.y == 0 && hidden.w == 640 && hidden.h == 360);
    t.note_touch();
    TouchRect a = t.safe_area();
    const Widget brake = *find_widget(t, Widget::Kind::Pedal, PadButton::Square);
    CHECK(a.x == 0);                      // the steering zone doesn't count
    CHECK(a.x + a.w < brake.x);           // right edge clear of the pedal cluster (incl. handbrake)
    CHECK(a.y > 30 && a.y < 60);          // below the pause/camera row
    CHECK(a.y + a.h == 360);
    // With wide side bars most of the cluster leaves the game area.
    t.set_screen(-80, 0, 720, 360);
    TouchRect wide = t.safe_area();
    CHECK(wide.x + wide.w > a.x + a.w + 60);
    // Menu layout: D-pad on the left, face buttons on the right.
    t.set_layout(TouchLayout::Menu);
    t.set_screen(0, 0, 640, 360);
    TouchRect m = t.safe_area();
    CHECK(m.x > 100 && m.x + m.w < 540);
}

TEST(touch_game_area_sizes) {
    // Settings -> Display -> Aspect ratio: the game area 800 wide (fill on a 20:9 phone) or
    // 480 (4:3, with the window's bars beside it).
    TouchControls t = driving();
    t.set_game_area(800, 360);
    TouchRect hidden = t.safe_area();
    CHECK(hidden.x == 0 && hidden.w == 800 && hidden.h == 360);
    CHECK(t.screen().w == 800); // the screen is never smaller than the game area
    t.note_touch();
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    CHECK(gas.x + gas.w > 760); // at the game area's right edge
    TouchRect a = t.safe_area();
    CHECK(a.x + a.w <= find_widget(t, Widget::Kind::Pedal, PadButton::Square)->x);
    CHECK(a.x + a.w > 400 && a.y + a.h == 360);
    // 4:3 on a 20:9 phone: the window reaches 160 units past each side; the controls sit there.
    t.set_game_area(480, 360);
    t.set_screen(-160, 0, 640, 360);
    TouchRect c = t.safe_area();
    CHECK(c.x >= 0 && c.x + c.w <= 480);
    CHECK(c.w > 400); // the pedals are mostly in the right-hand bar
}

TEST(touch_control_bounds) {
    TouchConfig drag; // the drag zone
    drag.steering = TouchConfig::Steering::Drag;
    TouchControls t = driving(drag);
    CHECK(t.control_bounds().empty()); // hidden
    t.note_touch();
    const std::vector<TouchRect> b = t.control_bounds();
    // All but the steering zone and the song buttons (hidden without custom music).
    CHECK(b.size() + 3 == t.widgets().size());
    const Widget gas = *find_widget(t, Widget::Kind::Pedal, PadButton::Cross);
    const Widget up = *find_widget(t, Widget::Kind::Button, PadButton::R2);
    bool gas_seen = false, up_seen = false;
    for (const TouchRect& r : b) {
        gas_seen |= r.x == gas.x && r.y == gas.y && r.w == gas.w && r.h == gas.h;
        up_seen |= r.x == up.x - up.w && r.y == up.y - up.w && r.w == 2 * up.w && r.h == 2 * up.w; // circle's box
    }
    CHECK(gas_seen && up_seen);
    // The race HUD's corner blocks keep their places beside the driving layout at its normal
    // size (16:9 and 20:9): the top corners hold no control down to the shift buttons but reverse,
    // which comes up under the lap list's last line (112.5..120.5: left to cover it), and on 20:9
    // stays in the side bar.
    for (float x1 : {640.0f, 710.0f}) {
        t.set_screen(640 - x1, 0, x1, 360);
        const Widget rev = *find_widget(t, Widget::Kind::Button, PadButton::Triangle);
        for (const TouchRect& r : t.control_bounds()) {
            const bool top_left = r.x < 200 && r.y < 150, top_right = r.x + r.w > 500 && r.y < 150;
            if (r.x == rev.x - rev.w && r.y == rev.y - rev.w) CHECK(r.y > 120.5f - 24 && (x1 == 640 || r.x >= 640));
            else CHECK(!top_left && !top_right);
        }
    }
}

TEST(touch_clear_above_moves_buttons_off_controls) {
    // The title menu's "GT3R menu" button, bottom of the left bar, on a 20:9 phone.
    const TouchRect button{6, 314, 68, 22};
    for (bool left_handed : {false, true}) {
        TouchConfig cfg;
        cfg.left_handed = left_handed; // face buttons in that corner instead of the D-pad
        for (float size : {0.6f, 1.0f, 1.6f}) {
            cfg.size = size;
            TouchControls t;
            t.configure(cfg);
            t.set_layout(TouchLayout::Menu);
            t.set_screen(-70, 0, 710, 360);
            TouchRect hidden = t.clear_above(button);
            CHECK(hidden.x == button.x && hidden.y == button.y); // hidden controls: left alone
            t.note_touch();
            TouchRect r = t.clear_above(button);
            CHECK(r.x == button.x && r.w == button.w && r.h == button.h);
            CHECK(r.y < button.y && r.y > 50); // above the corner cluster, below L1
            // Nowhere on it is a touch taken by the controls.
            for (float x = r.x; x <= r.x + r.w; x += 2)
                for (float y = r.y; y <= r.y + r.h; y += 2) CHECK(!t.hit(x, y));
        }
    }
    // Already clear: unchanged.
    TouchControls t;
    t.set_layout(TouchLayout::Menu);
    t.note_touch();
    TouchRect mid = t.clear_above({300, 150, 40, 20});
    CHECK(mid.x == 300 && mid.y == 150);
}

TEST(touch_gt3_race_buttons) {
    // The driving layout presses the race pad's buttons in GT3's meaning.
    TouchControls t = driving();
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::R2)->label == "UP");
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::L2)->label == "DOWN");
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::R1)->label == "CAM");
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::Select) == nullptr); // no respawn, as in GT3
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::Triangle)->label == "REV"); // GT3's reverse ("back")
}

namespace {

float cx(const TouchRect& r) { return r.x + r.w / 2; }
float cy(const TouchRect& r) { return r.y + r.h / 2; }

} // namespace

TEST(touch_placement_parse_and_format) {
    TouchPlacement p = TouchPlacement::parse("right 40 bottom 66 size 1.2");
    CHECK(p.ax == TouchPlacement::AnchorX::Right && p.ay == TouchPlacement::AnchorY::Bottom);
    CHECK(p.x == 40 && p.y == 66 && std::fabs(p.scale - 1.2f) < 1e-6f && !p.hidden);
    CHECK(TouchPlacement::parse(p.to_string()) == p);
    TouchPlacement q = TouchPlacement::parse("Centre -12.5, Top 20, hidden");
    CHECK(q.ax == TouchPlacement::AnchorX::Centre && q.x == -12.5f && q.ay == TouchPlacement::AnchorY::Top && q.hidden);
    CHECK(q.to_string() == "center -12.5 top 20 hidden");
    // Half a position, junk, out-of-range sizes.
    TouchPlacement h = TouchPlacement::parse("left 30 size 9 banana");
    CHECK(!h.moved() && h.scale == TouchPlacement::kMaxScale);
    CHECK(TouchPlacement::parse("").is_default());
    CHECK(TouchPlacement::parse("hidden").to_string() == "hidden");
}

TEST(touch_placement_config_roundtrip) {
    IniDocument ini = IniDocument::parse("[touch]\nsize = 1.0\ndrive.gas = left 30 bottom 40\ndrive.camera = hidden\n"
                                         "menu.buttons = size 1.5\nmenu.unknown = left 1 top 1\ndrive.brake = \n");
    TouchConfig c = TouchConfig::load(ini);
    CHECK(c.placements.size() == 3); // unknown keys and default placements are dropped
    CHECK(c.placement("drive.gas").ax == TouchPlacement::AnchorX::Left);
    CHECK(c.placement("drive.camera").hidden);
    CHECK(c.customized(TouchLayout::Driving) && c.customized(TouchLayout::Menu));
    c.set_placement("drive.camera", TouchPlacement{}); // back to default: dropped
    c.reset_placements(TouchLayout::Menu);
    CHECK(!c.customized(TouchLayout::Menu) && c.placements.size() == 1);
    c.save(ini);
    CHECK(ini.get("touch", "drive.gas") == std::optional<std::string>("left 30 bottom 40"));
    CHECK(!ini.get("touch", "drive.camera") && !ini.get("touch", "menu.buttons") && !ini.get("touch", "drive.brake"));
    CHECK(ini.get("touch", "menu.unknown")); // not ours: left alone
    TouchConfig d = TouchConfig::load(ini);
    CHECK(d.placements == c.placements);
}

TEST(touch_placement_moves_and_resizes) {
    TouchConfig cfg;
    TouchControls def = driving(cfg);
    const TouchRect gas0 = def.group_bounds("drive.gas");
    // The gas pedal 60 units in from the left edge, 120 up from the bottom, half again as big.
    cfg.set_placement("drive.gas", TouchPlacement::parse("left 60 bottom 120 size 1.5"));
    TouchControls t = driving(cfg);
    const TouchRect gas = t.group_bounds("drive.gas");
    CHECK(std::fabs(gas.w - gas0.w * 1.5f) < 0.01f && std::fabs(gas.h - gas0.h * 1.5f) < 0.01f);
    CHECK(std::fabs(cx(gas) - (14 + 60)) < 0.01f && std::fabs(cy(gas) - (346 - 120)) < 0.01f);
    // Everything else stays where the layout puts it.
    CHECK(t.group_bounds("drive.brake").x == def.group_bounds("drive.brake").x);
    // It still drives, over the steering zone (controls take touches first).
    t.note_touch();
    CHECK(t.finger_down(1, cx(gas), cy(gas), 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Cross));
    CHECK(t.pad().axis_f(PadAxis::LX) == 0.0f);
    // Too big to fit where it was put: pushed back onto the screen (a moved control may
    // reach past the margin, right up to the edges).
    cfg.set_placement("drive.gas", TouchPlacement::parse("left 0 bottom 0 size 2"));
    TouchControls big = driving(cfg);
    const TouchRect g2 = big.group_bounds("drive.gas");
    CHECK(std::fabs(g2.x) < 0.01f && std::fabs(g2.y + g2.h - 360) < 0.01f);
}

TEST(touch_placement_follows_screen_edges) {
    // A control placed 50 units in from the right edge and 30 from the top keeps those
    // distances on screens of other shapes (16:9, 20:9 phone, 4:3 tablet).
    TouchConfig cfg;
    cfg.set_placement("drive.camera", TouchPlacement::parse("right 50 top 30"));
    for (TouchRect s : {TouchRect{0, 0, 640, 360}, TouchRect{-80, 0, 800, 360}, TouchRect{0, -60, 640, 480}}) {
        TouchControls t = driving(cfg);
        t.set_screen(s.x, s.y, s.x + s.w, s.y + s.h);
        const TouchRect b = t.group_bounds("drive.camera");
        CHECK(std::fabs(cx(b) - (s.x + s.w - 14 - 50)) < 0.01f);
        CHECK(std::fabs(cy(b) - (s.y + 14 + 30)) < 0.01f);
    }
}

TEST(touch_placement_at_roundtrip) {
    // What the editor does: drop a control at a point, save, rebuild; it is there.
    for (bool left_handed : {false, true}) {
        TouchConfig cfg;
        cfg.left_handed = left_handed;
        TouchControls t = driving(cfg);
        t.set_screen(-70, 0, 710, 360);
        t.set_insets(27, 11, 11, 11);
        for (auto [x, y] : {std::pair{100.0f, 200.0f}, std::pair{330.0f, 60.0f}, std::pair{600.0f, 300.0f}}) {
            TouchPlacement p = t.placement_at("drive.handbrake", x, y);
            CHECK(p.moved());
            cfg.set_placement("drive.handbrake", p);
            t.configure(cfg);
            const TouchRect b = t.group_bounds("drive.handbrake");
            CHECK(std::fabs(cx(b) - x) <= 0.5f && std::fabs(cy(b) - y) <= 0.5f);
        }
        // Off the screen: kept on it, right up to its corner (past the margin and the cutout).
        cfg.set_placement("drive.handbrake", t.placement_at("drive.handbrake", -200, 500));
        t.configure(cfg);
        const TouchRect b = t.group_bounds("drive.handbrake");
        CHECK(std::fabs(b.x + 70) <= 0.5f && std::fabs(b.y + b.h - 360) <= 0.5f);
    }
}

TEST(touch_placement_reaches_cutout_edge) {
    // Issue 468: a phone with a punch-hole camera on the left. The default layout keeps
    // clear of the cutout's whole strip, but the player can drag the steering buttons (or
    // any control) into it, up to the screen's edge, and the layout keeps them there.
    TouchConfig cfg;
    cfg.steering = TouchConfig::Steering::Buttons;
    TouchControls t = driving(cfg);
    t.set_screen(-70, 0, 710, 360);
    t.set_insets(27, 11, 11, 11);
    const TouchRect def = t.group_bounds("drive.steer");
    CHECK(def.x >= -70 + 31 - 0.01f); // default: clear of the cutout
    const TouchPlacement p = t.placement_at("drive.steer", -70 + def.w / 2, 360 - def.h / 2);
    CHECK(p.ax == TouchPlacement::AnchorX::Left && p.x < def.w / 2); // centre nearer the edge than the area
    cfg.set_placement("drive.steer", TouchPlacement::parse(p.to_string()));
    t.configure(cfg);
    const TouchRect b = t.group_bounds("drive.steer");
    CHECK(std::fabs(b.x + 70) <= 0.5f && std::fabs(b.y + b.h - 360) <= 0.5f);
    // The moved buttons still steer.
    t.note_touch();
    CHECK(t.finger_down(1, b.x + 2, b.y + b.h - 2, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::Left));
}

TEST(touch_placement_groups_and_hidden) {
    // The face buttons move and resize as one; hidden controls draw nothing and take no touches.
    TouchConfig cfg;
    TouchControls def;
    def.configure(cfg);
    def.set_layout(TouchLayout::Menu);
    const TouchRect g0 = def.group_bounds("menu.buttons");
    cfg.set_placement("menu.buttons", TouchPlacement::parse("left 60 top 60 size 0.8"));
    cfg.set_placement("menu.select", TouchPlacement::parse("hidden"));
    TouchControls t;
    t.configure(cfg);
    t.set_layout(TouchLayout::Menu);
    t.note_touch();
    const TouchRect g = t.group_bounds("menu.buttons");
    CHECK(std::fabs(g.w - g0.w * 0.8f) < 0.01f);
    CHECK(std::fabs(cx(g) - (14 + 60)) < 0.01f && std::fabs(cy(g) - (14 + 60)) < 0.01f);
    const Widget cross = *find_widget(t, Widget::Kind::Button, PadButton::Cross);
    const Widget tri = *find_widget(t, Widget::Kind::Button, PadButton::Triangle);
    CHECK(cross.y > tri.y && std::fabs(cross.x - tri.x) < 0.01f); // still a diamond
    const Widget sel = *find_widget(t, Widget::Kind::Button, PadButton::Select);
    CHECK(sel.hidden && !t.hit(sel.x + sel.w / 2, sel.y + sel.h / 2));
    CHECK(t.key_at(sel.x + sel.w / 2, sel.y + sel.h / 2) == "menu.select"); // the editor still finds it
    CHECK(t.control_bounds().size() + 1 == t.widgets().size());            // all but the hidden one
    CHECK(!t.finger_down(1, sel.x + sel.w / 2, sel.y + sel.h / 2, 1.0f));
    CHECK(t.key_at(320, 200).empty());
}

// Photo mode's layout: the left stick, UP / DOWN, SAVE / BACK, no D-pad; the open screen's drag
// and pinch (TouchGesture).
TEST(touch_photo_layout) {
    TouchControls t;
    t.set_layout(TouchLayout::Photo);
    CHECK(!find_widget(t, Widget::Kind::DPad));
    const Widget stick = *find_widget(t, Widget::Kind::Stick);
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::L2) && find_widget(t, Widget::Kind::Button, PadButton::R2));
    CHECK(find_widget(t, Widget::Kind::Button, PadButton::Cross) && find_widget(t, Widget::Kind::Button, PadButton::Circle));
    // The stick: as far as the knob is pushed, out to the rim (up = the stick's up).
    CHECK(t.finger_down(1, stick.x, stick.y, 1.0f));
    t.finger_move(1, stick.x + stick.w * 0.5f, stick.y, 1.0f);
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::LX) - 0.5f) < 0.02f);
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::LY)) < 0.02f);
    t.finger_move(1, stick.x, stick.y - stick.w * 3, 1.0f); // past the rim, and sliding off it
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::LY) + 1.0f) < 0.02f);
    CHECK(t.widgets()[0].active);
    t.finger_up(1);
    t.update(0.016, 0);
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::LY)) < 0.02f);
    // DOWN holds L2.
    const Widget down = *find_widget(t, Widget::Kind::Button, PadButton::L2);
    t.finger_down(2, down.x, down.y, 1.0f);
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::L2) && !t.pad().down(PadButton::R2));
    t.finger_up(2);
    t.update(0.016, 0);
    // One finger on the open screen drags, and takes the touch (nothing reaches the screen).
    const float cx = 320, cy = 150;
    CHECK(t.finger_down(3, cx, cy, 1.0f));
    CHECK(t.hit(cx, cy));
    t.finger_move(3, cx + 30, cy - 10, 1.0f);
    t.update(0.016, 0);
    TouchGesture g = t.take_gesture();
    CHECK(std::fabs(g.drag_x - 30) < 1e-3f && std::fabs(g.drag_y + 10) < 1e-3f && g.pinch == 1);
    CHECK(!t.take_gesture().any()); // (taken)
    CHECK(std::fabs(t.pad().axis_fine(PadAxis::LX)) < 0.02f); // (no stick)
    // A second finger: the pair pinches instead (spread to twice the distance).
    CHECK(t.finger_down(4, cx + 30 + 40, cy - 10, 1.0f));
    t.update(0.016, 0);
    t.finger_move(4, cx + 30 + 80, cy - 10, 1.0f);
    g = t.take_gesture();
    CHECK(std::fabs(g.pinch - 2.0f) < 1e-3f && g.drag_x == 0);
    t.finger_up(4);
    t.update(0.016, 0);
    t.finger_move(3, cx + 40, cy - 10, 1.0f); // one again: a drag
    g = t.take_gesture();
    CHECK(std::fabs(g.drag_x - 10) < 1e-3f && g.pinch == 1);
}

// Photo mode's touch: the crosshair's focus button in the game area's centre, the roll buttons
// (held), MENU and the camera menu's rows (< and >) while it is shown.
TEST(touch_photo_menu_focus_roll) {
    TouchControls t;
    t.set_game_area(640, 360);
    t.set_layout(TouchLayout::Photo);
    auto action = [&](TouchAction a) -> const Widget* {
        for (const Widget& w : t.widgets())
            if (w.kind == Widget::Kind::Action && w.action == a) return &w;
        return nullptr;
    };
    const Widget* focus = action(TouchAction::Focus);
    CHECK(focus && std::fabs(focus->x - 320) < 1e-3f && std::fabs(focus->y - 180) < 1e-3f);
    t.finger_down(1, 320, 180, 1.0f);
    t.update(0.016, 0);
    CHECK(t.action_pressed(TouchAction::Focus));
    CHECK(!t.take_gesture().any()); // (a tap on the crosshair is no aim)
    t.finger_up(1);
    t.update(0.016, 0);
    const Widget roll = *action(TouchAction::RollLeft);
    t.finger_down(2, roll.x, roll.y, 1.0f);
    t.update(0.016, 0);
    t.update(0.016, 0);
    CHECK(t.action_held(TouchAction::RollLeft) && !t.action_pressed(TouchAction::RollLeft)); // (held: pressed once)
    t.finger_up(2);
    t.update(0.016, 0);
    CHECK(!action(TouchAction::FollowNext)); // the menu hidden
    t.set_photo_menu(true, {"Roadside", "1/60 s", "f/5.6", "16:9", "Landscape", "Off"});
    const Widget* next = action(TouchAction::ShutterNext);
    CHECK(next && action(TouchAction::FollowPrev) && action(TouchAction::ShutterPrev));
    CHECK(action(TouchAction::AspectNext) && action(TouchAction::GridPrev) && action(TouchAction::ApertureNext) &&
          action(TouchAction::OrientationPrev));
    t.finger_down(3, next->x + next->w / 2, next->y + next->h / 2, 1.0f);
    t.update(0.016, 0);
    CHECK(t.action_pressed(TouchAction::ShutterNext));
    t.set_photo_menu(true, {"Roadside", "1/30 s", "f/5.6", "16:9", "Landscape", "Off"}); // (a new value, the finger still on it)
    t.update(0.016, 0);
    CHECK(t.action_held(TouchAction::ShutterNext) && !t.action_pressed(TouchAction::ShutterNext));
    t.set_photo_menu(false, {"Roadside", "1/30 s", "f/5.6", "16:9", "Landscape", "Off"}); // hidden under the finger: it lets go
    t.update(0.016, 0);
    CHECK(!t.action_held(TouchAction::ShutterNext));
    CHECK(!action(TouchAction::ShutterNext));
}

TEST(touch_driving_top_row_apart) {
    TouchControls t;
    t.set_layout(TouchLayout::Driving);
    const auto by_key = [&](std::string_view key) -> const Widget* {
        for (const Widget& w : t.widgets())
            if (key == w.key) return &w;
        return nullptr;
    };
    const Widget* pause = by_key("drive.pause");
    const Widget* cam = by_key("drive.camera");
    CHECK(pause && cam);
    if (!pause || !cam) return;
    // Their touch areas (1.2 x the radius) are apart: a tap at the camera's near edge changes the view
    // and never pauses.
    CHECK(cam->x - cam->w * 1.2f > pause->x + pause->w * 1.2f);
    const float edge = cam->x - cam->w * 1.2f + 0.5f;
    CHECK(t.finger_down(1, edge, cam->y, 1.0f));
    t.update(0.016, 0);
    CHECK(t.pad().down(PadButton::R1) && !t.pad().down(PadButton::Start));
    t.finger_up(1);
    t.update(0.016, 0);
    // A tap that misses the camera by a third of its radius (a finger's width off) still doesn't pause.
    const float miss = cam->x - cam->w * 1.2f - cam->w / 3;
    t.finger_down(2, miss, cam->y, 1.0f);
    t.update(0.016, 0);
    CHECK(!t.pad().down(PadButton::Start) && !t.pad().down(PadButton::R1));
    t.finger_up(2);
    t.update(0.016, 0);
}
