// The H-pattern shifter's gates on GT3's sequential gearbox (race/h_shifter.h), and their bindings.

#include "test_framework.h"

#include "input/bindings.h"
#include "race/h_shifter.h"

using namespace gt3r;
using namespace gt3r::race;

namespace {

PadState gates(std::initializer_list<int> slots) {
    PadState p;
    p.connected = true;
    for (int s : slots) p.gears = u8(p.gears | (1u << s));
    return p;
}

void press(PadState& p, PadButton b, u8 pressure) {
    p.buttons = u16(p.buttons | (1u << unsigned(b)));
    p.pressure[size_t(b)] = pressure;
}

// GT3's MT gearbox as the pad drives it (tick_gear.cpp shift_manual): a shift request moves one
// gear and holds the lock-out while the request is held, so the next shift takes a release first.
// Reverse (the back input) puts it in reverse; out of reverse, the throttle picks 1st.
struct Box {
    int gear = 1, gears = 6;
    bool lockout = false;
    void step(const PadState& p) {
        const bool up = p.down(PadButton::R2), down = p.down(PadButton::L2);
        if (p.down(PadButton::Triangle)) {
            gear = -1;
            return;
        }
        if (gear == -1 && p.down(PadButton::Cross)) gear = 1;
        if (lockout) {
            lockout = up || down;
            return;
        }
        if (up && gear < gears) gear = gear == -1 ? 1 : gear + 1, lockout = true;
        else if (down && gear > 1) --gear, lockout = true;
    }
};

// Steps until the box is in `gear` (or `limit` steps), the shifter between the pad and the box.
int run(HShifter& h, Box& box, const PadState& pad, int gear, int limit = 40) {
    for (int n = 0; n < limit; ++n) {
        if (box.gear == gear) return n;
        box.step(h.apply(pad, box.gear, box.gears, false));
    }
    return -1;
}

} // namespace

TEST(h_shifter_gear_gates) {
    HShifter h;
    Box box;
    // 1st to 5th: four up-shifts, a release between each (GT3's lock-out).
    CHECK(run(h, box, gates({5}), 5) == 7);
    // Held in 5th: no more presses.
    for (int i = 0; i < 5; ++i) {
        const PadState p = h.apply(gates({5}), box.gear, box.gears, false);
        CHECK(!p.down(PadButton::R2) && !p.down(PadButton::L2));
        box.step(p);
    }
    CHECK(box.gear == 5);
    // 5th to 2nd: down-shifts.
    CHECK(run(h, box, gates({2}), 2) > 0 && box.gear == 2);
    // A gate past the car's top gear: the top gear.
    CHECK(run(h, box, gates({7}), 6) > 0 && box.gear == 6);
    for (int i = 0; i < 6; ++i) box.step(h.apply(gates({7}), box.gear, box.gears, false));
    CHECK(box.gear == 6);
}

TEST(h_shifter_neutral_and_taps) {
    HShifter h;
    Box box;
    // Neutral with no gate used: the pad as it is, R2 / L2 still shift.
    PadState r2;
    press(r2, PadButton::R2, 255);
    CHECK(h.apply(r2, 1, 6, false).down(PadButton::R2));
    // A gate tapped for one step: its gear is still reached after it is let go.
    box.step(h.apply(gates({4}), box.gear, box.gears, false));
    CHECK(h.target() == 4);
    CHECK(run(h, box, PadState{}, 4) > 0 && box.gear == 4);
    // In neutral after that (the next step sees the gear reached), the gear stays and the player's own R2 shifts again.
    box.step(h.apply(PadState{}, box.gear, box.gears, false));
    CHECK(box.gear == 4 && h.target() == 0);
    CHECK(h.apply(r2, box.gear, box.gears, false).down(PadButton::R2));
    // While a gate is held, the player's own R2 / L2 don't fight it.
    PadState held = gates({4});
    press(held, PadButton::R2, 255);
    CHECK(!h.apply(held, 4, 6, false).down(PadButton::R2));
}

TEST(h_shifter_reverse) {
    HShifter h;
    Box box;
    // Reverse's gate: the throttle becomes the back input (GT3's reverse in MT).
    PadState r = gates({0});
    press(r, PadButton::Cross, 200);
    PadState out = h.apply(r, box.gear, box.gears, false);
    CHECK(out.down(PadButton::Triangle) && out.press(PadButton::Triangle) == 200 && !out.down(PadButton::Cross));
    box.step(out);
    CHECK(box.gear == -1);
    // No throttle: no back input.
    CHECK(!h.apply(gates({0}), box.gear, box.gears, false).down(PadButton::Triangle));
    // Out of reverse into 1st's gate: up into 1st.
    CHECK(run(h, box, gates({1}), 1) > 0 && box.gear == 1);
    // Reverse lasts only while its gate is held.
    h.apply(gates({0}), box.gear, box.gears, false);
    CHECK(h.target() == -1);
    PadState throttle;
    press(throttle, PadButton::Cross, 255);
    out = h.apply(throttle, box.gear, box.gears, false);
    CHECK(h.target() == 0 && out.down(PadButton::Cross) && !out.down(PadButton::Triangle));
}

TEST(h_shifter_automatic) {
    // Under AT the gates do nothing.
    HShifter h;
    PadState p = gates({3});
    const PadState out = h.apply(p, 1, 6, true);
    CHECK(!out.down(PadButton::R2) && h.target() == 0);
}

TEST(h_shifter_bindings) {
    PadTarget t;
    CHECK(PadTarget::parse("GearR", t) && t == gear_slot(0) && t.to_string() == "GearR");
    CHECK(PadTarget::parse("Gear1", t) && t == gear_slot(1) && t.to_string() == "Gear1");
    CHECK(PadTarget::parse("Gear7", t) && t == gear_slot(7));
    CHECK(!PadTarget::parse("Gear8", t) && !PadTarget::parse("Gear0", t));
    CHECK(race_action_name(gear_slot(0)) == "Gear R" && race_action_name(gear_slot(3)) == "Gear 3");
    // A config line onto a gate, read back.
    const std::vector<Binding> b = Binding::parse_line("Gear3", "pad.dpup | key.3");
    CHECK(b.size() == 2 && b[0].target == gear_slot(3) && b[1].target == gear_slot(3));
}
