#pragma once

// Driving a car down the machine tests' straight on the game's own physics (the exact core), for the tests of what reads a
// car's state and telemetry (sounds, mod cars): event M1000's course, a standing start, the automatic gearbox. Needs the
// disc (its program and course). Also the aim of the tests' own drivers (heading_angle) and a driver on the pad path.

#include "base/ee_math.h"
#include "disc/core_image.h"
#include "disc/disc.h"
#include "game/data/car_database.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "sim/exact/car_record.h"
#include "sim/exact/program_data.h"
#include "sim/exact/race.h"
#include "sim/exact/race_inputs.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace gt3r::test {

struct StraightRun {
    std::unique_ptr<Vfs> vfs;
    std::unique_ptr<race::RaceTrack> track;
    std::unique_ptr<race::RaceField> field; // null when the race cannot be set up
    // One step with these inputs (the frame the pad would give: race::exact_inputs_frame).
    void step(const sim::ControlInputs& in) { field->player().step(in, 1.0 / field->tick_hz()); }
};

inline StraightRun straight_run(Disc& disc, const data::CarDatabase& db, const std::string& car) {
    StraightRun r;
    std::optional<Bytes> core = disc.volume().read_program();
    const data::Event* ev = db.event("M1000");
    if (!core || !ev) return r;
    auto data = std::make_shared<const sim::exact::ProgramData>(sim::exact::ProgramData::load(CoreImage::decode(*core)));
    r.vfs = std::make_unique<Vfs>(&disc.volume());
    std::optional<Bytes> file = r.vfs->read(course_file_path(*r.vfs, ev->course));
    if (!file) return r;
    r.track = race::make_track(*r.vfs, *file, ev->course);
    race::FieldConfig cfg;
    cfg.event = "M1000";
    cfg.max_opponents = 0;
    cfg.exact.data = data;
    cfg.exact.course_file = std::make_shared<const Bytes>(*file);
    cfg.exact.course = ev->course;
    cfg.exact.kind = sim::exact::Conductor::MachineTest;
    cfg.exact.player.car = {car};
    std::string err;
    r.field = race::make_exact_field(*r.track, db, cfg, &err);
    if (!r.field) std::printf("    %s: %s\n", car.c_str(), err.c_str());
    return r;
}

// The angle from a car's heading to the direction (x, y), left positive (Z up), in EE arithmetic as the race computes:
// the same bits on every host, so a test driver's pad frames, and the race they drive, do not depend on the platform.
// Host floats would: compilers fuse fx * y - fy * x into multiply-adds on arm64 but not on x86-64, and atan2f differs
// between C libraries; a pad unit of steering apart, two runs part ways. A driver's own sums take EE floats for the same
// reason (a * b + c fuses too).
inline ee::F heading_angle(const sim::exact::Car& c, ee::F x, ee::F y) {
    return ee::atan2(c.fwd.x * y - c.fwd.y * x, c.fwd.x * x + c.fwd.y * y);
}

// The ControlInputs whose frame (race::exact_inputs_frame) is f.
inline sim::ControlInputs inputs_of(const sim::exact::PadFrame& f) {
    sim::ControlInputs in;
    in.steer = -float(f.steer) / 4096.0f;
    in.throttle = float(f.throttle) / 4096.0f;
    in.brake = float(f.brake) / 4096.0f;
    in.controller_kind = 2;
    return in;
}

// A test driver on the pad path: aim at the AI line ahead, full throttle below a speed that falls with the aim's angle,
// the brake above it; `weave` adds a slow steering wave (the inputs keep changing, as a player's do).
inline sim::exact::PadFrame line_driver(const sim::exact::Car& c, const sim::exact::RaceCourse& course, int step, float weave = 0) {
    namespace ex = sim::exact;
    ex::PadFrame f;
    f.flags = 0x1F;
    f.kind = 2;
    ex::F dx, dy;
    const int line = c.ai.line ? c.ai.line : 6;
    ex::ai_target(c, course.ai, line, c.ai.next, ex::F(12.0f) + ex::F(0.6f) * c.speed, dx, dy);
    // (EE floats: the same frames on every platform)
    const ex::F angle = heading_angle(c, dx, dy) + ex::F(weave) * ee::sin(ex::F(float(step) * 0.05f));
    f.steer = s16(std::lround(std::clamp(angle.host() * 2.5f, -1.0f, 1.0f) * 4096.0f));
    // (never below 10 km/h: a car stopped across its line drives on)
    if (c.speed * ex::F(3.6f) < ee::max(ex::F(200.0f) - ex::F(260.0f) * ee::abs(angle), ex::F(10.0f))) f.throttle = 4096;
    else f.brake = 2048;
    return f;
}

// Button `b` down on the pad at `pressure`.
inline void hold(PadState& p, PadButton b, u8 pressure) {
    p.buttons = u16(p.buttons | (1u << unsigned(b)));
    p.pressure[size_t(b)] = pressure;
}

} // namespace gt3r::test
