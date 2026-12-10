#include "race/h_shifter.h"

#include <algorithm>

namespace gt3r::race {

namespace {

void set_button(PadState& p, PadButton b, u8 pressure) {
    const u16 bit = u16(1u << static_cast<unsigned>(b));
    p.buttons = pressure != 0 ? u16(p.buttons | bit) : u16(p.buttons & ~bit);
    p.pressure[static_cast<size_t>(b)] = pressure;
}

} // namespace

void HShifter::reset() {
    target_ = 0;
    pressed_ = false;
}

PadState HShifter::apply(const PadState& pad, int gear, int forward_gears, bool automatic) {
    if (automatic) {
        reset();
        return pad;
    }
    // The engaged gate (a forward gear before reverse, should two read as engaged at once).
    int gate = 0;
    for (int g = 1; g < 8 && gate == 0; ++g)
        if (pad.gear_down(g)) gate = std::min(g, std::max(1, forward_gears));
    if (gate == 0 && pad.gear_down(0)) gate = -1;

    if (gate != 0) target_ = gate;
    else if (target_ == -1) target_ = 0; // out of reverse's gate: reverse ends with it
    if (target_ > 0 && gear == target_ && gate == 0) target_ = 0; // a tapped gate's gear reached
    if (target_ == 0) {
        pressed_ = false;
        return pad;
    }

    PadState out = pad;
    set_button(out, PadButton::R2, 0);
    set_button(out, PadButton::L2, 0);
    if (target_ == -1) {
        // GT3's reverse in MT: the back input, at least the throttle's, drives the car backwards.
        const u8 throttle = pad.down(PadButton::Cross) ? std::max<u8>(1, pad.press(PadButton::Cross)) : 0;
        const u8 back = pad.down(PadButton::Triangle) ? std::max<u8>(1, pad.press(PadButton::Triangle)) : 0;
        set_button(out, PadButton::Triangle, std::max(throttle, back));
        set_button(out, PadButton::Cross, 0);
        pressed_ = false;
        return out;
    }
    if (gear == target_ || pressed_) {
        pressed_ = false; // in gear, or the release GT3's lock-out takes between two shifts
        return out;
    }
    set_button(out, gear < target_ ? PadButton::R2 : PadButton::L2, 255); // (from reverse, -1: up into 1st)
    pressed_ = true;
    return out;
}

} // namespace gt3r::race
