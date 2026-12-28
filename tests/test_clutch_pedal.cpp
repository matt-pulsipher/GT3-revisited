// Ours: the driver's clutch pedal on the exact core (sim::exact::pedal_clutch, docs/INPUT.md "Clutch pedal"): the request
// from the frame, the clutch's states and torque, and the pedal in the records. Without the pedal, GT3's clutch.

#include "test_framework.h"

#include "base/ee_math.h"
#include "exact_drive.h"
#include "input/input_manager.h"
#include "input/virtual_pad.h"
#include "input/bindings.h"
#include "sim/exact/control_record.h"
#include "sim/exact/race_record.h"
#include "sim/exact/tick.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace gt3r;
namespace ex = gt3r::sim::exact;
using ee::F;

namespace {

// A pad-driven car in the manual gearbox, its engine at `rpm` (idle 800), 300 N m at full throttle.
ex::Car mt_car(s16 rpm) {
    ex::Car c{};
    c.behaviour = {ex::Program::NtscU, 60};
    c.pedal_style = 1, c.control = 0, c.driver_kind = 0;
    c.p.e.idle = 800, c.p.d.launch_rpm = 1300, c.p.d.gears = 5;
    c.rpm = rpm, c.torque_wot = F(300.0f), c.torque_friction = F(20.0f);
    c.gear = 1;
    return c;
}

ex::PadFrame clutch_frame(u8 pedal) {
    ex::PadFrame f;
    f.flags = u8(0x1F | ex::kPadClutch);
    f.kind = 2;
    f.clutch = pedal;
    return f;
}

} // namespace

TEST(clutch_pedal_request) {
    // The frame's pedal is the request: up 1, pressed home 0, half way about half.
    ex::Car c = mt_car(3000);
    c.clutch = 1;
    ex::pad_clutch(c, clutch_frame(0), 1);
    CHECK(c.pedal.on == 1 && c.clutch_req.host() == 1.0f);
    ex::pad_clutch(c, clutch_frame(255), 1);
    CHECK(c.clutch_req.host() == 0.0f);
    ex::pad_clutch(c, clutch_frame(128), 1);
    CHECK(c.clutch_req.host() > 0.49f && c.clutch_req.host() < 0.51f);
    // Below idle, still the pedal's (the clutch slips and holds the engine at idle itself; it never opens and grabs again).
    c.rpm = 799;
    ex::pad_clutch(c, clutch_frame(0), 1);
    CHECK(c.clutch_req.host() == 1.0f);
    // The automatic gearbox (style 0), or a frame without the pedal: GT3's request (engaged and above idle: 1).
    ex::Car at = mt_car(3000);
    at.clutch = 1;
    ex::pad_clutch(at, clutch_frame(255), 0);
    CHECK(at.pedal.on == 0 && at.clutch_req.host() == 1.0f);
    ex::Car plain = mt_car(3000);
    plain.clutch = 1;
    ex::PadFrame f = clutch_frame(255);
    f.flags = 0x1F;
    ex::pad_clutch(plain, f, 1);
    CHECK(plain.pedal.on == 0 && plain.clutch_req.host() == 1.0f);
    // The race's holds win.
    ex::Car held = mt_car(3000);
    held.race_hold = 1;
    ex::pad_clutch(held, clutch_frame(0), 1);
    CHECK(held.clutch_req.host() == 0.0f);
}

TEST(clutch_pedal_states) {
    // Standing, the engine below GT3's launch rpm: GT3's clutch stays open (and clears the request) ...
    ex::Car gt3 = mt_car(1000);
    gt3.clutch = 0, gt3.clutch_req = F(1.0f);
    ex::clutch_engage(gt3);
    CHECK(gt3.clutch == 0 && gt3.clutch_req.host() == 0.0f);
    // ... the pedal's slips as it comes up.
    ex::Car c = mt_car(1000);
    c.pedal.on = 1, c.pedal.engage = F(0.3f), c.clutch_req = c.pedal.engage;
    c.clutch = 0;
    ex::clutch_engage(c);
    CHECK(c.clutch == 2);
    // Pressed home: open, from slipping, locked or a shift.
    for (u8 s : {u8(1), u8(2), u8(3)}) {
        c.clutch = s, c.clutch_req = F();
        ex::clutch_engage(c);
        CHECK(c.clutch == 0);
    }
    // Locked, full throttle (300 N m): the pedal up holds it (capacity 450 N m) ...
    c = mt_car(4000);
    c.pedal.on = 1, c.throttle = F(1.0f), c.clutch = 1;
    c.pedal.engage = c.clutch_req = F(1.0f);
    ex::clutch_engage(c);
    CHECK(c.clutch == 1);
    // ... half way it can't (225 N m): it slips.
    c.pedal.engage = c.clutch_req = F(0.5f);
    ex::clutch_engage(c);
    CHECK(c.clutch == 2);
    // Off the throttle, half way holds the engine's drag.
    c.clutch = 1, c.throttle = F();
    ex::clutch_engage(c);
    CHECK(c.clutch == 1);
    // The automatic gearbox: GT3's (no request opens a slipping clutch).
    c.pedal_style = 0, c.clutch = 2, c.clutch_req = F();
    ex::clutch_engage(c);
    CHECK(c.clutch == 2);
}

TEST(clutch_pedal_torque) {
    // The capacity: 1.5 x the full-throttle torque with the pedal up, half that half way, at any speed.
    ex::Car c = mt_car(1800);
    c.pedal.on = 1, c.pedal.engage = F(1.0f);
    CHECK(ex::pedal_clutch(c));
    auto near = [](F v, float want) { return std::fabs(v.host() - want) < 0.1f; };
    CHECK(near(ex::pedal_clutch_capacity(c), 450));
    c.pedal.engage = F(0.5f);
    CHECK(near(ex::pedal_clutch_capacity(c), 225));
    // The ease (0.15 s, J 0.2 kg m^2: J / 0.15 = 1.33 N m per rad/s left to go). Pulled up by the wheels 50 rad/s faster, off
    // the throttle (the engine's drag 20 N m): 50 x 1.33 + 20.
    c.p.d.inv_engine_inertia = F(1 / 0.2f);
    const float idle = 800 * 6.2831853f / 60;
    c.omega = F(idle), c.clutch_engine = F(idle), c.clutch_wheel = F(idle + 50);
    CHECK(near(ex::pedal_clutch_torque(c, F(-20.0f)), 86.7f));
    // Driving the wheels with the engine at idle: the engine's own torque (it holds at idle, never stalls) ...
    c.clutch_wheel = F(0.0f);
    CHECK(near(ex::pedal_clutch_torque(c, F(100.0f)), 100));
    CHECK(ex::pedal_clutch_torque(c, F(-20.0f)).host() == 0.0f);
    // ... 1 rad/s above it, 1.33 more; far above it, the capacity.
    c.omega = F(idle + 1), c.clutch_engine = c.omega;
    CHECK(near(ex::pedal_clutch_torque(c, F(100.0f)), 101.3f));
    c.omega = F(idle + 300), c.clutch_engine = c.omega;
    CHECK(near(ex::pedal_clutch_torque(c, F(100.0f)), 225));
    // Near the wheel side (2 rad/s to go, the wheels above idle): eased the same way.
    c.clutch_wheel = F(idle + 298);
    CHECK(near(ex::pedal_clutch_torque(c, F(100.0f)), 102.7f));
    // Not for an electric car (its motor is never disconnected), the automatic gearbox, nor a car the AI drives.
    c.ev.on = true;
    CHECK(!ex::pedal_clutch(c));
    c.ev.on = false, c.pedal_style = 0;
    CHECK(!ex::pedal_clutch(c));
    c.pedal_style = 1, c.driver_kind = 1;
    CHECK(!ex::pedal_clutch(c));
}

// The pedal in a race record: frames with it read back as written. Every record is the newest version.
TEST(clutch_pedal_race_record) {
    ex::RaceRecord r;
    r.entries.resize(1);
    r.frames = 6;
    std::vector<ex::PadFrame> p(6);
    for (ex::PadFrame& f : p) f.flags = 0x1F, f.kind = 2, f.throttle = 4096;
    r.pads = {p};
    CHECK(r.serialize()[4] == ex::RaceRecord::kVersion); // (no pedal: the same version)
    p[1] = clutch_frame(255);
    p[2] = clutch_frame(255);
    p[3] = clutch_frame(100); // (only the pedal changed)
    p[4] = clutch_frame(0);
    r.pads = {p};
    const Bytes file = r.serialize();
    CHECK(file[4] == ex::RaceRecord::kVersion);
    const ex::RaceRecord back = ex::RaceRecord::parse(file);
    CHECK(back.pads.size() == 1 && back.pads[0].size() == 6);
    for (size_t t = 0; t < 6 && back.pads.size() == 1 && back.pads[0].size() == 6; ++t) {
        const ex::PadFrame& a = back.pads[0][t];
        CHECK(a.flags == p[t].flags && a.clutch == p[t].clutch && a.throttle == p[t].throttle);
    }
}

// GT3's recorder (ghosts, the free run's laps) keeps the pedal; without it, its stream is GT3's.
TEST(clutch_pedal_control_record) {
    auto record = [](const std::vector<ex::PadFrame>& frames, std::vector<u8>& mem) {
        mem.assign(4096, 0);
        ex::ControlRecorder w;
        w.bind(0, 4096);
        w.rewind();
        for (const ex::PadFrame& f : frames) w.write(mem, ex::raw_pad(f));
        w.close(mem);
        ex::ControlRecorder r;
        r.bind(0, 4096);
        r.rewind();
        std::vector<ex::PadFrame> out;
        for (size_t i = 0; i + 1 < frames.size(); ++i) out.push_back(ex::pad_of(r.read(mem))); // (every frame but the last)
        return out;
    };
    std::vector<ex::PadFrame> plain(5);
    for (size_t i = 0; i < plain.size(); ++i) plain[i].flags = 0x1F, plain[i].kind = 2, plain[i].steer = s16(100 * i);
    std::vector<ex::PadFrame> pedal = plain;
    for (size_t i = 0; i < pedal.size(); ++i) pedal[i].flags = u8(0x1F | ex::kPadClutch), pedal[i].clutch = u8(60 * i);
    std::vector<u8> m1, m2;
    const std::vector<ex::PadFrame> a = record(plain, m1), b = record(pedal, m2);
    CHECK(a.size() == 4 && b.size() == 4);
    for (size_t i = 0; i < 4 && a.size() == 4 && b.size() == 4; ++i) {
        CHECK(a[i].steer == plain[i].steer && a[i].clutch == 0);
        CHECK(b[i].steer == pedal[i].steer && b[i].clutch == pedal[i].clutch && b[i].flags == pedal[i].flags);
    }
}

TEST(clutch_pedal_binding) {
    PadTarget t;
    CHECK(PadTarget::parse("Clutch", t) && t == clutch_target() && t.to_string() == "Clutch");
    CHECK(race_action_name(clutch_target()) == "Clutch");
    const std::vector<Binding> b = Binding::parse_line("Clutch", "joy.axis3 pedal invert | key.Z");
    CHECK(b.size() == 2 && b[0].target == clutch_target() && b[0].options.pedal && b[0].options.invert);
}

// Driving with the pedal (the machine tests' straight, the game's own physics; needs the disc). GT3R_CLUTCH_LOG=1 prints every
// step. A launch: the revs held with the pedal down, then the pedal let out over `release` seconds; then a shift to 2nd with the
// pedal. What counts against a smooth release: the clutch going back and forth between locked and slipping, and jolts (the
// car's acceleration jumping from one step to the next).
namespace {

struct DriveLog {
    int lock_flips = 0;     // the clutch letting go of its lock with the pedal up
    int grabs = 0;          // open -> slipping while the pedal is off home (more than one: it grabs and lets go)
    float worst_jolt = 0;   // the largest step-to-step change of the acceleration (m/s^2)
    float launch_kmh = 0;   // the speed 3 s after the release began
    int gear_before = 0, gear_after = 0; // the gear at 6 s (before the shift's R2) and at 6.5 s
};

DriveLog drive_clutch(Disc& disc, const data::CarDatabase& db, const char* car, float release, float revs, bool log) {
    DriveLog out;
    test::StraightRun run = test::straight_run(disc, db, car);
    CHECK(run.field != nullptr);
    if (!run.field) return out;
    race::RaceVehicle& v = run.field->player();
    const ex::ExactRace* race = race::exact_race_of(*run.field);
    sim::ControlInputs in;
    in.automatic = false;
    PadState pad;
    pad.connected = true, pad.has_clutch = true;
    auto press = [&](PadButton b, float x) {
        const u8 p = u8(std::lround(std::clamp(x, 0.0f, 1.0f) * 255));
        pad.pressure[size_t(b)] = p;
        pad.buttons = p ? u16(pad.buttons | (1u << unsigned(b))) : u16(pad.buttons & ~(1u << unsigned(b)));
    };
    const float hz = float(run.field->tick_hz());
    int t0 = -1, prev_state = -1;
    float prev_v = 0, prev_a = 0;
    for (int i = 0; i < int(hz * 14); ++i) {
        const bool racing = run.field->race_time() > 0;
        if (racing && t0 < 0) t0 = i;
        const float t = t0 < 0 ? -1 : float(i - t0) / hz;
        // 0-1 s: pedal down, revs; then the release; at 6 s the shift to 2nd (pedal down 0.1 s, R2, out over 0.4 s).
        float pedal = 1, throttle = t < 0 ? 0 : revs;
        if (t >= 1) pedal = std::max(0.0f, 1 - (t - 1) / release);
        if (t >= 6 && t < 6.1f) pedal = 1, throttle = 0;
        else if (t >= 6.1f) pedal = std::max(0.0f, 1 - (t - 6.1f) / 0.4f), throttle = 0.8f;
        press(PadButton::Cross, throttle);
        press(PadButton::R2, t >= 6.05f && t < 6.08f ? 1.0f : 0.0f);
        pad.clutch = u8(std::lround(pedal * 255));
        v.set_pad(&pad);
        run.step(in);
        const ex::Car& c = race->cars()[0];
        const float speed = c.speed.host(), a = (speed - prev_v) * hz;
        if (t > 1 && t < 9) {
            if (prev_state == 1 && c.clutch != 1 && pedal == 0) ++out.lock_flips; // (letting go with the pedal up: chatter)
            if (prev_state == 0 && c.clutch == 2 && pedal < 1) ++out.grabs; // (the clutch biting again while the pedal comes up)
            if (t > 1.05f) out.worst_jolt = std::max(out.worst_jolt, std::fabs(a - prev_a));
        }
        if (t >= 4 && t < 4 + 1 / hz) out.launch_kmh = speed * 3.6f;
        if (t >= 6 && t < 6 + 1 / hz) out.gear_before = int(c.gear);
        if (t >= 6.5f && t < 6.5f + 1 / hz) out.gear_after = int(c.gear);
        if (log && t >= 0 && t < 9)
            std::printf("    %5.2f pedal %.2f thr %.2f gear %d clutch %d rpm %5d %6.1f km/h a %6.2f tc %7.1f\n", t, pedal, throttle,
                        int(c.gear), int(c.clutch), int(c.rpm), speed * 3.6f, a, c.clutch_torque.host());
        prev_state = c.clutch, prev_v = speed, prev_a = a;
    }
    return out;
}

} // namespace

TEST(clutch_pedal_drive) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    const bool log = std::getenv("GT3R_CLUTCH_LOG") != nullptr;
    for (const char* car : {"legacy_gtb_96", "r34_gtr_v_99"})
        for (float release : {0.3f, 1.0f, 2.0f}) {
            if (log) std::printf("  %s, the pedal out over %.1f s at 40%% throttle\n", car, release);
            const DriveLog d = drive_clutch(*disc, db, car, release, 0.4f, log);
            std::printf("  %s release %.1f s: %d grabs, %d lock flips, worst jolt %.1f m/s^2, %.0f km/h at 4 s\n", car, release,
                        d.grabs, d.lock_flips, d.worst_jolt, d.launch_kmh);
            CHECK(d.grabs <= 2); // (the launch's, and the shift's)
            CHECK(d.launch_kmh > 0 && d.gear_before == 1 && d.gear_after == 2);
            CHECK(d.lock_flips == 0 && d.worst_jolt < 2.5f);
        }
}

// The two ends of the take-up: by default the pedal as it is; fully engaged up to one, open from the other, slipping
// between; setting one past the other pushes it along.
TEST(clutch_pedal_take_up_ends) {
    auto near = [](float v, float want) { return std::fabs(v - want) < 0.001f; };
    for (float x : {0.0f, 0.3f, 0.5f, 1.0f}) CHECK(near(InputManager::clutch_travel(x, 0.0f, 1.0f), x));
    // Fully engaged up to 20% pulled in, starts to grip at 70%.
    CHECK(near(InputManager::clutch_travel(0.1f, 0.2f, 0.7f), 0));
    CHECK(near(InputManager::clutch_travel(0.2f, 0.2f, 0.7f), 0));
    CHECK(near(InputManager::clutch_travel(0.45f, 0.2f, 0.7f), 0.5f));
    CHECK(near(InputManager::clutch_travel(0.7f, 0.2f, 0.7f), 1));
    CHECK(near(InputManager::clutch_travel(0.9f, 0.2f, 0.7f), 1));
    InputManager in;
    in.set_clutch_grip(0, 0.7f);
    in.set_clutch_engaged(0, 0.2f);
    CHECK(near(in.clutch_grip(0), 0.7f) && near(in.clutch_engaged(0), 0.2f));
    in.set_clutch_engaged(0, 0.8f); // (past the grip: pushes it to 85%)
    CHECK(near(in.clutch_engaged(0), 0.8f) && near(in.clutch_grip(0), 0.85f));
    in.set_clutch_grip(0, 0.3f); // (below the engaged end: pushes it to 25%)
    CHECK(near(in.clutch_grip(0), 0.3f) && near(in.clutch_engaged(0), 0.25f));
    in.set_clutch_engaged(0, 1.0f); // (kept short of the end)
    CHECK(near(in.clutch_engaged(0), 0.95f) && near(in.clutch_grip(0), 1.0f));
}
