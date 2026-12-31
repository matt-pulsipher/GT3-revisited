#pragma once

// The player's car for Lua HUD mods (Hud::car), from a race's own records. GT3's and the later games' engine and
// driveline blocks have the same members at different sizes, so both games fill the sheet here.

#include "overlay/overlay.h"
#include "sim/exact/car_record.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace gt3r::overlay {

// `torque_at(omega)` is the full-throttle torque (N m) at an engine speed (rad/s), under an event's power limit if any.
template <class Engine, class Driveline, class Torque>
std::shared_ptr<const CarSheet> car_sheet(const Engine& e, const Driveline& d, float mass, Torque torque_at) {
    constexpr float kRadPerRpm = 2 * 3.14159265f / 60;
    auto s = std::make_shared<CarSheet>();
    s->mass = mass;
    s->idle = e.idle, s->rev_limit = e.rev_limit, s->upshift = d.up_rpm;
    s->turbo = e.boost_max.host() != 0;
    if (e.torque.n > 0) {
        // Every 100 rpm from the curve's first point, then the limiter itself.
        const int first = int(std::lround(e.torque.x[0].host() / kRadPerRpm / 100)) * 100;
        for (int rpm = first; rpm < e.rev_limit; rpm += 100) s->torque.push_back({float(rpm), torque_at(float(rpm) * kRadPerRpm)});
        s->torque.push_back({float(e.rev_limit), torque_at(float(e.rev_limit) * kRadPerRpm)});
    }
    const int gears = std::min<int>(d.gears, int(d.ratio.size()) - 1);
    // Kinds 1 and 2 keep the later gears as shares of the first. Kind 1 moves freely between the first and the last,
    // kind 2 is an automatic with fixed gears.
    const bool shares = d.kind == 1 || d.kind == 2;
    s->gearbox = d.kind == 1 ? Gearbox::Stepless : d.kind == 3 || d.kind == 4 || gears < 2 ? Gearbox::Single : Gearbox::Stepped;
    for (int g = 1; g <= gears; ++g) s->ratios.push_back(d.ratio[size_t(g)].host() * (shares && g > 1 ? d.ratio[1].host() : 1.f));
    s->reverse = std::fabs(d.ratio[0].host());
    return s;
}

inline void car_lamps(Hud& h, const sim::exact::Car& c) {
    h.clutch_closed = c.clutch == 1;
    h.tcs = c.tcs_status, h.asm_ = c.ascc_status;
}

} // namespace gt3r::overlay
