// The thermal governor (render/thermal_governor.h): its ladder of frame rates, and its moves on simulated thermal readings
// and frame times.

#include "test_framework.h"

#include "render/detail_budget.h"
#include "render/dynamic_scale.h"
#include "render/thermal_governor.h"

#include <algorithm>
#include <cmath>
#include <vector>

using gt3r::render::display_for_rate;
using gt3r::render::thermal_ladder;
using gt3r::render::thermal_paced_rate;
using gt3r::render::ThermalGovernor;
using gt3r::render::ThermalStep;

namespace {

bool close_to(float a, float b) { return std::abs(a - b) < 0.01f; }

const float kNone = std::nanf("");

// A OnePlus 10T's ladder (60, 90 and 120 Hz): 120, 90, 60 and 45.
std::vector<ThermalStep> phone_ladder() { return thermal_ladder({60, 90, 120}, 120); }

// A race's frames for `seconds` from `t`, from a game that could draw `capable` a second, held to the step's rate; the
// thermal reading every 2 s. Returns the time after.
double run(ThermalGovernor& g, double t, double seconds, double capable, float headroom, int status) {
    const double end = t + seconds;
    double next_poll = t;
    while (t < end) {
        const double fps = std::min(capable, double(g.current().fps));
        t += 1.0 / fps;
        g.frame(t, 1000.0 / fps, true);
        if (t >= next_poll) g.thermal(t, headroom, status), next_poll = t + 2;
    }
    return t;
}

} // namespace

TEST(thermal_ladder_steps) {
    const std::vector<ThermalStep> l = phone_ladder();
    CHECK(l.size() == 4);
    CHECK(close_to(l[0].fps, 120) && close_to(l[0].display_hz, 120));
    CHECK(close_to(l[1].fps, 90) && close_to(l[1].display_hz, 90));
    CHECK(close_to(l[2].fps, 60) && close_to(l[2].display_hz, 120)); // (every second 120 Hz refresh: a late frame waits 8 ms more, not 17)
    CHECK(close_to(l[3].fps, 45) && close_to(l[3].display_hz, 90));  // (the dynamic resolution's own target on 90 Hz)
    // Capped at the rate the game draws without the governor: Limit to 60 fps on 120 Hz.
    const std::vector<ThermalStep> limited = thermal_ladder({60, 90, 120}, 60);
    CHECK(limited.size() == 2 && close_to(limited[0].fps, 60) && close_to(limited[1].fps, 45));
    // Without the display's modes: the refresh it has, every second one.
    const std::vector<ThermalStep> one = thermal_ladder({}, 120);
    CHECK(one.size() == 2 && close_to(one[0].fps, 120) && close_to(one[1].fps, 60) && close_to(one[1].display_hz, 120));
    // A 144 Hz screen alone: 144, 72 and 48 (three refreshes a frame, the dynamic resolution's target there).
    const std::vector<ThermalStep> pc = thermal_ladder({144}, 144);
    CHECK(pc.size() == 3 && close_to(pc[1].fps, 72) && close_to(pc[2].fps, 48) && close_to(pc[2].display_hz, 144));
    // A 60 Hz phone: nothing to step to.
    CHECK(thermal_ladder({60}, 60).size() == 1);
    CHECK(gt3r::render::describe(l[3]) == "45 fps on 90 Hz");
}

TEST(thermal_display_for_rate_is_a_multiple) {
    // A OnePlus Pad 4's modes (as Android gives them, a little over the round numbers).
    const std::vector<float> pad = {144.00002f, 120.00001f, 90.0f, 60.000004f, 50.0f, 48.000004f, 30.000002f};
    CHECK(close_to(display_for_rate(pad, 60), 120)); // (not 144: 13.9 and 20.8 ms in turn; not 60 Hz: a late frame a 60th)
    CHECK(close_to(display_for_rate(pad, 45), 90));
    CHECK(close_to(display_for_rate(pad, 72), 144));
    CHECK(close_to(display_for_rate(pad, 144), 144) && close_to(display_for_rate(pad, 90), 90) && close_to(display_for_rate(pad, 120), 120));
    CHECK(display_for_rate({144}, 60) == 0); // (none)
    for (const ThermalStep& s : thermal_ladder(pad, 0)) {
        const int k = int(std::lround(s.display_hz / s.fps));
        CHECK(k >= 1 && std::abs(s.display_hz - float(k) * s.fps) < 0.01f * s.display_hz && s.display_hz >= 55);
    }
}

TEST(thermal_restart_forgets_the_previous_drop) {
    ThermalGovernor g;
    g.reset(thermal_ladder({120, 90, 60}, 60));
    g.thermal(0, 0.96f, 3);
    CHECK(g.current().fps == 45);

    // The player chooses Match display while the phone is still warm.
    g.reset(phone_ladder());
    CHECK(g.heat() == ThermalGovernor::Heat::Unknown && g.status() == -1 && std::isnan(g.headroom()));
    g.thermal(10, 0.86f, 2);
    CHECK(g.current().fps == 90);
    g.thermal(30, 0.86f, 2);
    CHECK(g.current().fps == 60);

    // The first forecast on the new setting can be missing even when the last one was recent.
    g.reset(phone_ladder());
    g.thermal(31, kNone, 0);
    CHECK(g.current().fps == 120 && g.heat() == ThermalGovernor::Heat::Cool);
}

TEST(thermal_display_keeps_its_own_mode) {
    CHECK(thermal_paced_rate(120, 60) == 60);
    CHECK(thermal_paced_rate(90, 120) == 60);
    CHECK(thermal_paced_rate(45, 120) == 40);
    CHECK(thermal_paced_rate(45, 90) == 45);
    CHECK(thermal_paced_rate(45, 0) == 45);
    CHECK(close_to(thermal_paced_rate(60, 119.88f), 59.94f));
    CHECK(close_to(thermal_paced_rate(59.94f, 120), 60));

    ThermalGovernor g;
    g.reset(phone_ladder());
    // Android stays at 60 Hz. Meeting that rate is fine. Slowing down well below it is still judged.
    for (int i = 1; i <= 1200; ++i) g.frame(i / 60.0, 1000.0 / 60, true, 60);
    CHECK(g.current().fps == 120);
    for (int i = 1; i <= 700; ++i) g.frame(20 + i / 35.0, 1000.0 / 35, true, 60);
    CHECK(g.current().fps == 45);
}

TEST(thermal_delayed_switch_keeps_the_new_rate) {
    ThermalGovernor g;
    g.reset(phone_ladder());
    g.thermal(0, 0.86f, 2);
    // Android takes longer than grace_s to grant 90 Hz. The game keeps both rates exactly.
    for (int i = 1; i <= 300; ++i) g.frame(i / 60.0, 1000.0 / 60, true, 120);
    for (int i = 1; i <= 360; ++i) g.frame(5 + i / 90.0, 1000.0 / 90, true, 90);
    CHECK(g.current().fps == 90);
}

TEST(thermal_frame_cap_keeps_resolution_and_detail) {
    gt3r::render::DynamicScale scale;
    gt3r::render::DetailBudget detail;
    scale.reset(1, 120);
    detail.reset(120);
    for (int i = 0; i < 600; ++i) {
        detail.room(120000);
        detail.planned(0, true);
        detail.frame(1000.0 / 120);
    }
    const size_t budget = detail.budget();
    CHECK(budget > 0);
    // The 90 Hz mode never arrives. Count three 120 Hz refreshes per frame instead.
    const float cap = thermal_paced_rate(45, 120);
    scale.set_refresh(120, cap);
    detail.set_refresh(120, cap);
    CHECK(detail.budget() == budget);
    CHECK(scale.target_ms() == 25 && detail.target_ms() == 25);
    for (int i = 0; i < 480; ++i) scale.frame(25, 8);
    CHECK(scale.scale() == 1);
    // Lift the cap partway through a sample. Those 25 ms frames were on time and should cost no detail or resolution.
    const auto frame = [&](double ms) {
        scale.frame(ms, 8);
        detail.room(120000);
        detail.planned(12000, false);
        detail.frame(ms);
    };
    for (int i = 0; i < 35; ++i) frame(25);
    scale.set_refresh(120);
    detail.set_refresh(120);
    for (int i = 0; i < 23; ++i) frame(1000.0 / 120);
    CHECK(scale.scale() == 1 && detail.budget() == budget);
    scale.set_refresh(90, 45);
    detail.set_refresh(90, 45);
    CHECK(std::abs(scale.target_ms() - 1000.0 / 45) < 0.01 && scale.target_ms() == detail.target_ms());
    scale.set_refresh(120);
    detail.set_refresh(120);
    CHECK(std::abs(scale.target_ms() - 1000.0 / 60) < 0.01 && scale.target_ms() == detail.target_ms());
    // Between surfaces the refresh can be unknown. Keep the last refresh and still honor the frame limit.
    scale.set_refresh(0, 40);
    detail.set_refresh(0, 40);
    CHECK(scale.target_ms() == 25 && detail.target_ms() == 25);
}

TEST(thermal_governor_warm_steps_down_with_holds) {
    ThermalGovernor g;
    g.reset(phone_ladder());
    g.thermal(0, 0.84f, 1);
    CHECK(g.step() == 1 && g.heat() == ThermalGovernor::Heat::Warm);
    ThermalGovernor::Change c;
    CHECK(g.take_change(c) && c.why == "warm" && c.from == 0 && c.to == 1);
    // Still warm 10 s later: the step is given time to work.
    g.thermal(10, 0.85f, 1);
    CHECK(g.step() == 1);
    // 20 s after the step, the forecast not falling: one more.
    g.thermal(21, 0.85f, 1);
    CHECK(g.step() == 2);
    // Warm alone never goes under 60.
    g.thermal(60, 0.90f, 2);
    CHECK(g.step() == 2);
    // The thermal status alone (no forecast): moderate is warm.
    ThermalGovernor s;
    s.reset(phone_ladder());
    s.thermal(0, kNone, 2);
    CHECK(s.step() == 1);
    // Falling since the last step: held, even past 20 s.
    ThermalGovernor f;
    f.reset(phone_ladder());
    f.thermal(0, 0.86f, 1);
    f.thermal(30, 0.82f, 1);
    CHECK(f.step() == 1);
}

TEST(thermal_governor_hot_steps_down_two) {
    ThermalGovernor g;
    g.reset(phone_ladder());
    g.thermal(0, 0.5f, 3); // severe
    CHECK(g.step() == 2 && g.heat() == ThermalGovernor::Heat::Hot);
    g.thermal(2, 0.97f, 1); // (within 4 s of the last)
    CHECK(g.step() == 2);
    g.thermal(4, 0.97f, 1);
    CHECK(g.step() == 3); // (45: the bottom)
    g.thermal(8, 0.99f, 4);
    CHECK(g.step() == 3);
}

TEST(thermal_governor_cool_steps_up_without_see_saw) {
    ThermalGovernor g;
    g.reset(phone_ladder());
    g.thermal(0, 0.97f, 2); // hot: 60
    CHECK(g.step() == 2);
    // Cool for 20 s: one step up; not two.
    for (double t = 2; t <= 20; t += 2) g.thermal(t, 0.5f, 0);
    CHECK(g.step() == 2);
    g.thermal(22, 0.5f, 0);
    CHECK(g.step() == 1);
    ThermalGovernor::Change c;
    while (g.take_change(c)) {}
    CHECK(c.why == "cool" && c.from == 2 && c.to == 1);
    // Warm within 90 s of the step up: down again, and the next step up waits twice as long (40 s).
    g.thermal(60, 0.82f, 1);
    CHECK(g.step() == 2);
    for (double t = 62; t <= 98; t += 2) g.thermal(t, 0.5f, 0);
    CHECK(g.step() == 2);
    g.thermal(102, 0.5f, 0);
    CHECK(g.step() == 1);
    // Neither cool nor warm (0.65 to 0.80): no step either way. A OnePlus 10T says moderate for hours at 0.60 to 0.76.
    ThermalGovernor m;
    m.reset(phone_ladder());
    double t = run(m, 0, 600, 200, 0.74f, 2);
    CHECK(m.step() == 0);
    m.thermal(t, 0.97f, 2);
    CHECK(m.step() == 2);
    t = run(m, t + 4, 300, 200, 0.70f, 2); // (moderate is not cool)
    CHECK(m.step() == 2);
    run(m, t, 50, 200, 0.60f, 1); // light again: up
    CHECK(m.step() == 0);
}

TEST(thermal_governor_slow_rate_gives_way) {
    // 74 fps under the 120 limit, cool: 60, the highest rate kept, within a few seconds.
    ThermalGovernor g;
    g.reset(phone_ladder());
    double t = run(g, 0, 8, 74, 0.3f, 0);
    CHECK(g.step() == 2);
    ThermalGovernor::Change c;
    CHECK(g.take_change(c) && c.from == 0 && c.to == 2 && c.why == "slow" && c.fps > 70 && c.fps < 78);
    // Cool: no step up into the rates it did not keep while they are blocked (a minute).
    t = run(g, t, 45, 74, 0.3f, 0);
    CHECK(g.step() == 2 && !g.take_change(c));
    // After the block one try (90); 74 fps again: back, and that rate not tried for 20 minutes.
    t = run(g, t, 40, 74, 0.3f, 0);
    CHECK(g.step() == 2);
    CHECK(g.take_change(c) && c.from == 1 && c.to == 2 && c.why == "slow");
    t = run(g, t, 1000, 74, 0.3f, 0);
    CHECK(g.step() == 2 && !g.take_change(c));
    run(g, t, 300, 74, 0.3f, 0); // (past 20 minutes: tried once more)
    CHECK(g.take_change(c) && c.why == "slow");
    // 85 fps under 90 (over 92% of it): kept.
    ThermalGovernor h;
    h.reset(thermal_ladder({60, 90}, 90));
    run(h, 0, 30, 85, 0.3f, 0);
    CHECK(h.step() == 0);
}

TEST(thermal_governor_vendor_cap) {
    // A warm OnePlus 10T (moderate, 0.80): 120 -> 90, then the vendor holds it to 55 fps: 45, the highest rate it keeps, and
    // it stays there while it is warm. Light again: back up.
    ThermalGovernor g;
    g.reset(phone_ladder());
    double t = run(g, 0, 2, 200, 0.80f, 2);
    CHECK(close_to(g.current().fps, 90));
    t = run(g, t, 30, 55, 0.76f, 2);
    CHECK(close_to(g.current().fps, 45));
    ThermalGovernor::Change c;
    while (g.take_change(c)) {}
    CHECK(c.why == "slow");
    t = run(g, t, 600, 55, 0.72f, 2);
    CHECK(close_to(g.current().fps, 45) && !g.take_change(c));
    run(g, t, 400, 200, 0.5f, 1);
    CHECK(close_to(g.current().fps, 120));
}

TEST(thermal_governor_passages_and_loads) {
    // A rate kept for a while: a heavy passage of a few seconds is held; longer is its pace.
    ThermalGovernor g;
    g.reset(phone_ladder());
    double t = run(g, 0, 30, 200, 0.3f, 0);
    t = run(g, t, 4, 80, 0.3f, 0);
    t = run(g, t, 10, 200, 0.3f, 0);
    CHECK(g.step() == 0);
    run(g, t, 13, 80, 0.3f, 0);
    CHECK(g.step() == 2);
    // Slow frames that are not a race's (menus), or broken by loads (over 250 ms): never judged.
    ThermalGovernor h;
    h.reset(phone_ladder());
    double s = 0;
    for (int i = 0; i < 300; ++i) s += 0.02, h.frame(s, 20, false);
    for (int k = 0; k < 10; ++k) {
        for (int i = 0; i < 100; ++i) s += 0.02, h.frame(s, 20, true);
        s += 0.5, h.frame(s, 500, true);
    }
    CHECK(h.step() == 0);
}

TEST(thermal_governor_failed_try_left_alone) {
    // A OnePlus Pad 4 that draws 121 at the most under 144 Hz: 120 at once, one try at 144 a minute later, then none for 20
    // minutes (it tried every few minutes and fell back each time).
    ThermalGovernor g;
    g.reset(thermal_ladder({144, 120, 90, 60}, 144));
    ThermalGovernor::Change c;
    double t = run(g, 0, 30, 121, 0.1f, 0);
    CHECK(close_to(g.current().fps, 120) && g.take_change(c) && c.why == "slow" && c.from == 0);
    t = run(g, t, 90, 121, 0.1f, 0);
    CHECK(close_to(g.current().fps, 120) && g.take_change(c) && c.why == "slow");
    int changes = 0;
    for (const double end = t + 1000; t < end;) {
        t = run(g, t, 10, 121, 0.1f, 0);
        while (g.take_change(c)) ++changes;
    }
    CHECK(close_to(g.current().fps, 120) && changes == 0);
}

TEST(thermal_governor_no_see_saw) {
    // Twelve minutes of a race on devices of every pace, at a steady temperature: after the first two minutes, two changes at
    // the most (a try up that does not hold), never a back and forth.
    for (const std::vector<float>& rates : {std::vector<float>{60, 90, 120}, std::vector<float>{60, 90, 120, 144}, std::vector<float>{60, 120}})
        for (const double capable : {40.0, 55.0, 74.0, 100.0, 130.0, 200.0})
            for (const float headroom : {0.3f, 0.7f, 0.85f, kNone})
                for (const int status : {-1, 0, 2}) {
                    ThermalGovernor g;
                    g.reset(thermal_ladder(rates, rates.back()));
                    double t = run(g, 0, 120, capable, headroom, status);
                    ThermalGovernor::Change c;
                    while (g.take_change(c)) {}
                    int changes = 0;
                    for (const double end = t + 600; t < end;) {
                        t = run(g, t, 5, capable, headroom, status);
                        while (g.take_change(c)) ++changes;
                    }
                    CHECK(changes <= 2);
                }
}
