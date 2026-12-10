#pragma once

// Ours: an H-pattern shifter (a wheel's gated shifter, or any buttons bound to its gates) on GT3's
// gearbox, which only ever shifts one gear up or down (physics §2.6: the frame's shift request, R2 /
// L2 on the race pad) and has no neutral.
//
// The race bindings "GearR", "Gear1" .. "Gear7" (Settings -> Controls, the race controls' Gear rows;
// none by default) set the race pad's gates (PadState::gears). Each step, before the race reads the
// pad, HShifter rewrites it into what a player on a DualShock 2 would press to reach the gate's gear:
// - a gear's gate: R2 or L2 pressed every other step (GT3's shift lock-out takes a release between
//   shifts) until the car is in that gear, so 2nd to 5th is three up-shifts over six steps (0.1 s).
//   A gate above the car's top gear selects the top gear. The player's own R2 / L2 are ignored while
//   a gate drives the gearbox.
// - the reverse gate: the throttle (Cross) becomes the reverse input (Triangle), GT3's reverse in MT,
//   so the throttle drives the car backwards.
// - neutral (no gate): the car keeps its gear (GT3 has no neutral). A gear chosen with a gate is
//   still reached after the gate is let go, so a button tapped once selects its gear (a pad standing
//   in for a shifter); reverse lasts only while its gate is held. R2 / L2 shift as ever.
// Nothing changes under AT, nor while no gate has been used. The race records the frame it read,
// so replays play the shifts back as made.

#include "input/virtual_pad.h"

namespace gt3r::race {

class HShifter {
public:
    // The pad the race reads this step: `pad` (the race pad) as the gates change it. `gear` is the
    // car's gear after the last step (sim::VehicleState::gear: -1 reverse, 1..N), `forward_gears` its
    // count (sim::VehicleSetup), `automatic` the AT / MT setting.
    PadState apply(const PadState& pad, int gear, int forward_gears, bool automatic);
    void reset();

    // The gear a gate asked for that the car has yet to reach (or reverse, -1, while its gate is held);
    // 0 for none.
    int target() const { return target_; }

private:
    int target_ = 0;
    bool pressed_ = false; // a shift was pressed last step (the next one releases it)
};

} // namespace gt3r::race
