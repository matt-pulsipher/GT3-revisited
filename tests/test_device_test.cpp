// The device test's search, sampler and result file (render/device_test.h), on invented devices: each a formula for a
// frame's CPU and GPU time from the settings, whose load changes as its race moves on.

#include "test_framework.h"

#include "app/device_test_plan.h"
#include "base/config.h"
#include "render/device_test.h"
#include "render/device_test_run.h"
#include "render/dynamic_scale.h"

#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace gt3r;
using namespace gt3r::render::device_test;

namespace {

Plan plan() { return gt3_plan(0.85f, false); }

std::string value(const Values& v, const std::string& key) {
    for (const auto& [k, val] : v)
        if (k == key) return val;
    return {};
}

// An invented device: GPU time = gpu x the MSAA's and the settings' shares; CPU time = cpu + the settings' own.
struct Device {
    double gpu = 8, cpu = 4;
    double msaa4 = 1.3, msaa2 = 1.1; // GPU time x, against no MSAA
    double detail_cpu = 1, detail_gpu = 0.9, refl_cpu = 1, refl_gpu = 0.85;
    // `load`: the scene's, as it changes along the course.
    Sample operator()(const Values& v, double load = 1) const {
        double g = gpu;
        const std::string m = value(v, "msaa");
        g *= m == "4" ? msaa4 : m == "2" ? msaa2 : 1.0;
        double c = cpu;
        if (value(v, "car_detail") == "full") c += detail_cpu;
        else g *= detail_gpu;
        if (value(v, "car_reflections") == "on") c += refl_cpu;
        else g *= refl_gpu;
        return {c * load, g * load};
    }
};

// Runs the search; `load(n)`: the scene's load at block n.
Result run(Search& search, const Device& d, int* samples = nullptr, const std::function<double(int)>& load = {}) {
    int n = 0;
    while (std::optional<Step> st = search.next()) {
        search.measured(d(st->values, load ? load(n) : 1.0));
        CHECK(++n < 100);
        if (n >= 100) break;
    }
    if (samples) *samples = n;
    return search.result();
}

FrameStats frames(double avg, double p99, double late = 0) {
    FrameStats f;
    f.frames = 100, f.frame_avg = avg, f.frame_p99 = p99, f.late = late;
    f.gpu_avg = avg - 0.5, f.gpu_p99 = p99 - 0.5, f.cpu_avg = avg / 2, f.cpu_p99 = p99 / 2;
    return f;
}

} // namespace

TEST(device_test_fast_device_takes_one_sample) {
    Search s(plan()); // 10.9 ms with every setting at its best
    int n = 0;
    const Result r = run(s, Device{}, &n);
    CHECK(n == 1);
    CHECK(r.values == plan().best);
    CHECK(!r.low_floor);
    CHECK(r.top_scale == plan().scale);
}

TEST(device_test_gpu_bound_device_drops_msaa_first) {
    Device d;
    d.gpu = 11; // 14.3 ms with 4x, 12.1 ms with 2x
    Search s(plan());
    int n = 0;
    const Result r = run(s, d, &n);
    CHECK(value(r.values, "msaa") == "2");
    CHECK(value(r.values, "car_detail") == "full"); // never needed
    CHECK(!r.low_floor);
    CHECK(n == 3); // the best mix, 2x, the best mix again
}

TEST(device_test_cpu_bound_device_keeps_msaa) {
    Device d;
    d.gpu = 3, d.cpu = 11.3; // 13.3 ms of CPU with every setting at its best; the GPU has room
    Search s(plan());
    const Result r = run(s, d);
    CHECK(value(r.values, "msaa") == "4"); // fewer samples would not help
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(!r.low_floor);
}

TEST(device_test_slow_device_lowers_every_setting_that_helps) {
    Device d;
    d.gpu = 40, d.cpu = 13; // over 60 fps's time with every lever
    Search s(plan());
    const Result r = run(s, d);
    CHECK(value(r.values, "msaa") == "1");
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(value(r.values, "car_reflections") == "on");
    CHECK(r.low_floor); // let dynamic resolution try first, even with a slow CPU
    CHECK(s.final_missed());
    CHECK(value(run(s, d).values, "car_reflections") == "off");
    CHECK(!s.final_missed()); // nothing left to lower

    d.msaa2 = 1.3;                      // a GPU whose 2x is its 4x: msaa 2 saves nothing
    d.refl_gpu = 1.0, d.refl_cpu = 0.0; // nor do the reflections
    Search t(plan());
    run(t, d);
    CHECK(t.final_missed());
    const Result k = run(t, d);
    CHECK(value(k.values, "msaa") == "1");
    CHECK(value(k.values, "car_reflections") == "on"); // measured as saving nothing: kept at its best
    CHECK(k.low_floor);
}

TEST(device_test_moving_scene_does_not_pass_for_a_saving) {
    // The load falls by a fiftieth, or rises, from one block to the next: a lever that saves nothing is never kept, and one
    // that saves a tenth always is.
    for (const double change : {-0.02, 0.02}) {
        Device d;
        d.gpu = 40, d.cpu = 13;
        d.msaa2 = 1.3; // (4x for 2x)
        d.refl_gpu = 1.0, d.refl_cpu = 0.0;
        Search s(plan());
        const auto load = [&](int n) { return 1 + change * n; };
        run(s, d, nullptr, load);
        CHECK(s.final_missed());
        const Result r = run(s, d, nullptr, load);
        CHECK(value(r.values, "car_reflections") == "on");
        CHECK(value(r.values, "car_detail") == "high");
        CHECK(value(r.values, "msaa") == "1");
    }
}

TEST(device_test_close_calls_take_more_comparisons) {
    // A clear saving or none is decided after one comparison, with the margin at its widest...
    CHECK(judge({{0, 0.15}}, false, 0.03) == Verdict::Helps);
    CHECK(judge({{0, -0.10}}, false, 0.03) == Verdict::Not);
    // ... one near the cutoff takes more, until the middle of them is clear of it.
    CHECK(judge({{0, 0.08}}, false, 0.03) == Verdict::Close);
    CHECK(judge({{0, 0.11}, {0, 0.11}}, false, 0.03) == Verdict::Helps);
    CHECK(judge({{0, 0.02}, {0, 0.02}}, false, 0.03) == Verdict::Close);
    CHECK(judge({{0, 0.08}, {0, -0.30}, {0, 0.07}, {0, 0.09}, {0, 0.08}}, false, 0.03) == Verdict::Helps); // (one bad block)
    // At most kMaxPairs: then which side of the cutoff it is on.
    const auto pairs = [](double v) { return std::vector<Sample>(size_t(kMaxPairs), Sample{0, v}); };
    CHECK(judge(pairs(0.065), false, 0.03) == Verdict::Helps);
    CHECK(judge(pairs(0.031), false, 0.03) == Verdict::Helps);
    CHECK(judge(pairs(0.029), false, 0.03) == Verdict::Not);
    // The CPU's saving counts for a lever that has one.
    CHECK(judge({{0.15, 0}}, true, 0.03) == Verdict::Helps);
    CHECK(judge({{0.15, -0.1}}, false, 0.03) == Verdict::Not);
}

TEST(device_test_noise_gives_the_same_choice) {
    // Blocks of the same mix up to 5% apart either way, as a phone's: the same settings every time.
    Device d;
    d.gpu = 26, d.cpu = 9;
    d.msaa2 = 1.2, d.refl_gpu = 1.0, d.refl_cpu = 0;
    for (unsigned seed = 1; seed <= 40; ++seed) {
        unsigned x = seed * 2654435761u;
        Search s(plan());
        const Result r = run(s, d, nullptr, [&](int) {
            x = x * 1664525u + 1013904223u;
            return 1 + 0.05 * (double(x >> 16) / 32768.0 - 1);
        });
        CHECK(value(r.values, "msaa") == "1");
        CHECK(value(r.values, "car_detail") == "high");
    }
}

TEST(device_test_section_starting_over_keeps_the_comparisons) {
    Device d;
    d.gpu = 11;
    Search s(plan());
    s.measured(d(s.next()->values)); // the best mix
    CHECK(value(s.next()->values, "msaa") == "2");
    s.interrupted(); // the race went back: the mix first again, so the block before it is the same place's
    CHECK(value(s.next()->values, "msaa") == "4");
    s.measured(d(s.next()->values));
    CHECK(value(s.next()->values, "msaa") == "2");
    const Result r = run(s, d);
    CHECK(value(r.values, "msaa") == "2");
}

TEST(device_test_final_miss_lowers_one_more_setting) {
    Device d;
    d.gpu = 11;
    Search s(plan());
    Result r = run(s, d);
    CHECK(value(r.values, "car_detail") == "full");
    // The passes missed 60 at the choice: the next lever is tried (the best mix is measured again first)...
    CHECK(s.final_missed());
    CHECK(s.next().has_value());
    r = run(s, d);
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(value(r.values, "msaa") == "2");
    CHECK(!r.low_floor);
    // ... and so on until dynamic resolution may go lower. Only a miss there puts reflections at stake.
    for (int i = 0; i < 4 && !r.low_floor && s.final_missed(); ++i) r = run(s, d);
    CHECK(r.low_floor && value(r.values, "car_reflections") == "on");
    CHECK(s.final_missed());
    r = run(s, d);
    CHECK(value(r.values, "car_reflections") == "off");
    CHECK(!s.final_missed());
}

TEST(device_test_unsafe_values_are_never_used) {
    Device d;
    d.gpu = 30; // needs every GPU lever
    Search s(plan(), {{"msaa", "2"}, {"car_detail", "full"}});
    int n = 0;
    while (std::optional<Step> st = s.next()) {
        CHECK(value(st->values, "msaa") != "2");
        CHECK(value(st->values, "car_detail") != "full");
        s.measured(d(st->values));
        if (++n >= 60) break;
    }
    CHECK(!s.next()); // (finished within the 60 steps)
    const Result r = s.result();
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(value(r.values, "msaa") == "1");
}

TEST(device_test_sampler_drops_and_averages_the_middle) {
    Sampler sm;
    sm.begin(2, 5, 3, 1000);
    CHECK(!sm.frame(100, 100, 1)); // dropped
    CHECK(!sm.frame(100, 100, 1));
    CHECK(!sm.frame(1, 4, 1));
    CHECK(!sm.frame(3, 2, 1));
    CHECK(!sm.frame(2, 9, 1));
    CHECK(!sm.frame(50, 3, 1));
    CHECK(sm.frame(4, 5, 1));
    const Sample s = sm.sample();
    CHECK(std::fabs(s.cpu_ms - 3) < 1e-9); // 2, 3, 4
    CHECK(std::fabs(s.gpu_ms - 4) < 1e-9); // 3, 4, 5
    // A slow device: fewer frames once the time is up.
    sm.begin(0, 30, 3, 100);
    CHECK(!sm.frame(40, 10, 40));
    CHECK(!sm.frame(10, 40, 40));
    CHECK(sm.frame(40, 40, 40));
}

TEST(device_test_sampler_frame_stats) {
    Sampler sm;
    sm.begin(0, 100, 100, 1e9);
    for (int i = 1; i <= 100; ++i) sm.frame(2, double(i), 1); // GPU 1 .. 100 ms, CPU 2 ms
    const FrameStats f = sm.stats(0.5, 80);
    CHECK(f.frames == 100);
    CHECK(std::fabs(f.gpu_avg - 50.5) < 1e-9);
    CHECK(f.gpu_p99 == 99);
    CHECK(f.cpu_avg == 2 && f.cpu_p99 == 2);
    // a frame: max(CPU, GPU) + the allowance
    CHECK(std::fabs(f.frame_avg - (50.5 + 0.01 + 0.5)) < 1e-9); // (frame 1: CPU 2 over GPU 1, 1 ms more in 100)
    CHECK(f.frame_p99 == 99.5);
    CHECK(std::fabs(f.late - 0.13) < 1e-9); // over 88 ms: 88.5 .. 100.5
}

TEST(device_test_passes_repeat_until_two_agree) {
    using State = Passes::State;
    Passes steady;
    CHECK(steady.add(frames(16.0, 18), 0.6f) == State::More); // one pass says nothing
    CHECK(steady.add(frames(16.1, 18.5), 0.6f) == State::Stable);
    const auto [s, scale] = steady.result();
    CHECK(s.frames == 200 && std::fabs(s.frame_avg - 16.05) < 1e-9); // the two together
    CHECK(s.frame_p99 == 18.5 && scale == 0.6f);

    Passes wobbly; // the average has to agree, and the 99th percentile
    CHECK(wobbly.add(frames(16, 18), 1) == State::More);
    CHECK(wobbly.add(frames(18, 20), 1) == State::More);
    CHECK(wobbly.add(frames(18.1, 26), 1) == State::More);
    CHECK(wobbly.add(frames(18.2, 25), 1) == State::Stable);

    Passes fast; // a few tenths of a fast device's few milliseconds: agreed
    CHECK(fast.add(frames(3.2, 3.8), 1) == State::More);
    CHECK(fast.add(frames(3.35, 4.5), 1) == State::Stable);
}

TEST(device_test_passes_stop_at_the_limit) {
    Passes p;
    for (int i = 1; i < Passes::kMost; ++i) CHECK(p.add(frames(i % 2 ? 16 : 20, 25), 1) == Passes::State::More);
    CHECK(p.add(frames(20, 25), 1) == Passes::State::Varied);
    CHECK(p.count() == Passes::kMost);
    CHECK(p.result().first.frame_avg == 20); // the last ones, the slower
}

TEST(device_test_passes_prefer_the_warm_device) {
    Passes p; // each pass slower than the one before: the phone is getting warm
    p.add(frames(16, 18), 0.6f), p.add(frames(17, 19), 0.55f);
    CHECK(p.add(frames(17.4, 19.5), 0.5f) == Passes::State::Stable);
    const auto [s, scale] = p.result();
    CHECK(s.frame_avg == 17.4 && s.frames == 100 && scale == 0.5f);
}

TEST(device_test_passes_hold_on_average_and_nearly_every_frame) {
    CHECK(Passes::holds(frames(15, 17, 0.02), 1000.0 / 60));
    CHECK(!Passes::holds(frames(17, 18, 0.02), 1000.0 / 60));
    CHECK(!Passes::holds(frames(15, 30, 0.2), 1000.0 / 60));
}

TEST(device_test_file_round_trip) {
    FileState s;
    s.status = FileState::Status::Done;
    s.device = "vulkan: Mali-G57 MC2, driver 1.2";
    s.version = "1.0";
    s.step = 5;
    s.seconds = 9.5;
    s.unsafe = {{"msaa", "1"}};
    Result r;
    r.values = {{"msaa", "2"}, {"car_detail", "high"}};
    r.run = {Mode::Recommend, 2400, 1080, true};
    r.misses_60 = r.low_floor = r.varied = true;
    r.ran_scale = 0.4f;
    r.passes = 6;
    r.frame_ms = 12.5;
    r.stats.frames = 120, r.stats.frame_avg = 12.5, r.stats.frame_p99 = 15.25, r.stats.gpu_avg = 12;
    r.top = {9.5, 40}, r.top_scale = 0.85f;
    s.result = r;
    IniDocument doc;
    write_file(doc, s);
    const FileState back = read_file(IniDocument::parse(doc.serialize()));
    CHECK(back.status == FileState::Status::Done);
    CHECK(back.device == s.device);
    CHECK(back.unsafe.size() == 1 && back.unsafe[0].second == "1");
    CHECK(back.result && back.result->misses_60 && back.result->low_floor && back.result->varied);
    CHECK(back.result->passes == 6);
    CHECK(back.result->run.width == 2400 && back.result->run.height == 1080 && back.result->run.dynamic);
    CHECK(std::fabs(automatic_scale(&*back.result, 2400, 1080, true) - 0.4f) < 1e-4f);
    CHECK(std::fabs(automatic_scale(&*back.result, 1200, 540, true) - 0.8f) < 1e-4f);
    CHECK(automatic_scale(&*back.result, 4800, 2160, true) == 0.35f);
    CHECK(std::fabs(back.result->ran_scale - 0.4f) < 1e-3f);
    CHECK(back.result->stats.frames == 120 && std::fabs(back.result->stats.frame_p99 - 15.25) < 1e-3);
    CHECK(std::fabs(back.result->top.gpu_ms - 40) < 1e-3);
    CHECK(result_value(back, s.device, "msaa") == std::optional<std::string>("2"));
    CHECK(!result_value(back, "vulkan: another GPU", "msaa"));
    CHECK(!result_value(back, s.device, "draw_distance"));
    CHECK(result_low_floor(back, s.device));
    CHECK(!result_low_floor(back, "vulkan: another GPU"));
    // A step that failed names what it changed.
    const Values changed = changed_values({{"msaa", "4"}, {"car_detail", "full"}}, {{"msaa", "2"}, {"car_detail", "full"}});
    CHECK(changed.size() == 1 && changed[0].first == "msaa" && changed[0].second == "2");
}

TEST(device_test_file_reads_older_results) {
    // A result with a 3D scale and lowest scale of its own: its settings stay, the scale is Automatic's again.
    FileState f = read_file(IniDocument::parse("[device_test]\nstatus = done\ndevice = d\nscale = 0.650\nfloor = 0.390\n"
                                                "area_lines = 1080\nmisses_60 = 0\nlands = 0.650\ngpu_bound = 1\nframe_ms = 12.5\n"
                                                "[values]\nmsaa = 2\n"));
    CHECK(f.result && !f.result->misses_60 && !f.result->low_floor);
    CHECK(std::fabs(f.result->ran_scale - 0.65f) < 1e-3f);
    CHECK(std::fabs(automatic_scale(&*f.result, 2400, 1080, true) - 900.0f / 1080.0f) < 1e-4f);
    CHECK(result_value(f, "d", "msaa") == std::optional<std::string>("2"));
    // One from before 60 frames a second was the only target: below_60, no lands.
    f = read_file(IniDocument::parse("[device_test]\nstatus = done\ndevice = d\nscale = 0.350\nfloor = 0.350\n"
                                      "below_60 = 1\ngpu_bound = 1\nframe_ms = 30.5\n[values]\nmsaa = 1\n"));
    CHECK(f.result && f.result->misses_60 && f.result->low_floor);
    bool target = false;
    for (const ResultRow& row : measured_rows(f)) target = target || (row.label == "Target" && row.value == "60 fps");
    CHECK(target);
}

TEST(device_test_results_say_what_the_device_reached) {
    FileState f;
    f.status = FileState::Status::Done;
    Result r;
    r.misses_60 = true, r.ran_scale = 0.35f, r.passes = 2;
    r.stats.frames = 34, r.stats.frame_avg = 30.5, r.stats.cpu_avg = 15.4, r.stats.gpu_avg = 30.0;
    f.result = r;
    const auto has = [&](const char* label, const char* text) {
        for (const ResultRow& row : measured_rows(f))
            if (row.label == label && row.value == text) return true;
        return false;
    };
    CHECK(has("Target", "60 fps"));
    CHECK(has("Tested", "33 fps at 35% 3D resolution"));
    CHECK(has("60 fps", "not reached with every setting lowered that helps"));
    CHECK(has("Limited by", "GPU"));
    CHECK(!has("Stability", "the frame rate kept varying"));
    f.result->varied = true, f.result->misses_60 = false;
    CHECK(has("Stability", "the frame rate kept varying"));
    CHECK(!has("60 fps", "not reached with every setting lowered that helps"));
}

namespace {

// The plan with ray tracing's trials: the best mix has no ray tracing; Full lighting with each tier, the highest first.
Plan rt_plan() { return gt3_plan(0.85f, true); }

// A device whose GPU time grows with the ray tracing tier: Full +rt_full ms, Standard +rt_standard, Shadows +rt_shadows.
struct RtDevice : Device {
    double rt_full = 8, rt_standard = 4, rt_shadows = 2;
    Sample operator()(const Values& v) const {
        Sample smp = Device::operator()(v);
        if (value(v, "lighting_shading") == "full") {
            const std::string rt = value(v, "ray_tracing");
            smp.gpu_ms += rt == "full" ? rt_full : rt == "standard" ? rt_standard : rt == "shadows" ? rt_shadows : 0;
        }
        return smp;
    }
};

Result run_rt(Search& search, const RtDevice& d, std::vector<std::string>* order = nullptr) {
    int n = 0;
    while (std::optional<Step> st = search.next()) {
        if (order) order->push_back(st->what);
        search.measured(d(st->values));
        if (++n >= 30) break;
    }
    CHECK(!search.next()); // (finished within the 30 steps)
    return search.result();
}

} // namespace

TEST(device_test_ray_tracing_keeps_the_highest_tier_that_holds) {
    RtDevice d;
    d.gpu = 5, d.cpu = 2; // 6.5 ms at the best mix: Full (+8) misses, Standard (+4) holds
    Search s(rt_plan());
    std::vector<std::string> order;
    const Result r = run_rt(s, d, &order);
    // Stock first, then the tiers from the highest down, stopping at the first that holds.
    CHECK(order.size() == 3);
    CHECK(order[0] == "best");
    CHECK(order[1] == "ray tracing full");
    CHECK(order[2] == "ray tracing standard");
    CHECK(r.trials.size() == 2);
    CHECK(!r.trials[0].held && r.trials[1].held);
    CHECK(r.trial == 1);
    CHECK(value(r.values, "lighting_shading") == "full");
    CHECK(value(r.values, "ray_tracing") == "standard");
    CHECK(value(r.values, "msaa") == "4");
    CHECK(!r.low_floor);
}

TEST(device_test_ray_tracing_off_when_no_tier_holds) {
    RtDevice d;
    d.gpu = 5, d.cpu = 2, d.rt_full = d.rt_standard = d.rt_shadows = 7; // 13.5 ms with any tier
    Search s(rt_plan());
    const Result r = run_rt(s, d);
    CHECK(r.trials.size() == 3);
    CHECK(r.trial == -1);
    // Both left as they were: the best mix's.
    CHECK(value(r.values, "lighting_shading") == "original");
    CHECK(value(r.values, "ray_tracing") == "off");
}

TEST(device_test_ray_tracing_not_tried_when_stock_misses) {
    RtDevice d;
    d.gpu = 15; // 19.5 ms at the best mix: the levers, and no trial
    Search s(rt_plan());
    std::vector<std::string> order;
    const Result r = run_rt(s, d, &order);
    for (const std::string& w : order) CHECK(w.find("ray tracing") == std::string::npos);
    CHECK(order.size() >= 2 && order[0] == "best" && order[1] == "msaa 2"); // (the levers after stock)
    CHECK(r.trials.empty());
    CHECK(r.trial == -1);
    CHECK(value(r.values, "ray_tracing") == "off");
    CHECK(value(r.values, "lighting_shading") == "original");
}

TEST(device_test_ray_tracing_passes_over_unsafe_and_undrawn_tiers) {
    RtDevice d;
    d.gpu = 5, d.cpu = 2, d.rt_shadows = 1;
    Search s(rt_plan(), {{"ray_tracing", "full"}}); // Full crashed a test before
    std::optional<Step> st = s.next();
    s.measured(d(st->values)); // stock holds
    st = s.next();
    CHECK(st && st->trial && st->what == "ray tracing standard");
    s.not_drawn(); // its trees never got built in time
    st = s.next();
    CHECK(st && st->what == "ray tracing shadows");
    s.measured(d(st->values));
    CHECK(!s.next());
    const Result r = s.result();
    CHECK(r.trials.size() == 2);
    CHECK(!r.trials[0].drawn && !r.trials[0].held);
    CHECK(r.trial == 1);
    CHECK(value(r.values, "ray_tracing") == "shadows");
}

TEST(device_test_final_miss_lowers_ray_tracing_first) {
    RtDevice d;
    d.gpu = 5, d.cpu = 2;
    Search s(rt_plan());
    Result r = run_rt(s, d);
    CHECK(value(r.values, "ray_tracing") == "standard");
    CHECK(s.final_missed());
    r = run_rt(s, d);
    CHECK(value(r.values, "ray_tracing") == "shadows");
    CHECK(!r.trials[1].held && r.trial == 2);
    CHECK(s.final_missed()); // no tier left: the best mix without ray tracing
    r = run_rt(s, d);
    CHECK(value(r.values, "ray_tracing") == "off");
    CHECK(value(r.values, "msaa") == "4" && !r.low_floor);
}

TEST(device_test_trials_round_trip_and_rows) {
    FileState s;
    s.status = FileState::Status::Done;
    s.device = "metal: Apple M1 Max";
    Result r;
    r.values = {{"msaa", "4"}, {"lighting_shading", "full"}, {"ray_tracing", "standard"}};
    r.top = {2.5, 2.0};
    r.trials = {{"ray tracing full", {4.0, 14.0}, false}, {"ray tracing standard", {3.5, 9.0}, true}};
    r.trial = 1;
    s.result = r;
    IniDocument doc;
    write_file(doc, s);
    const FileState back = read_file(doc);
    CHECK(back.result && back.result->trials.size() == 2);
    CHECK(back.result->trial == 1);
    CHECK(back.result->trials[0].what == "ray tracing full");
    CHECK(std::fabs(back.result->trials[1].sample.gpu_ms - 9.0) < 1e-6);
    CHECK(back.result->trials[1].held && !back.result->trials[0].held);
    bool heading = false, kept = false;
    for (const ResultRow& row : measured_rows(back, "Ray tracing")) {
        heading = heading || (row.heading && row.label == "Ray tracing at 100%");
        kept = kept || (row.label == "Ray tracing standard" && row.value.find("kept") != std::string::npos);
    }
    CHECK(heading && kept);
}

namespace {

// A runner over an invented device on an invented clock: each frame takes its cost, the race steps 60 times a second.
struct RunnerRig {
    std::string file;
    double now = 0, cpu = 3, gpu = 7;
    std::function<double(int)> gpu_at;                // the GPU's time at a final pass (its number), else `gpu`
    std::function<double(const Values&)> gpu_with;    // ... with a mix
    std::function<std::pair<double, double>(uint64_t)> frame_times; // (CPU, GPU) of each frame (its serial), else `cpu`, `gpu`
    std::function<void(double)> advance_scale;        // the game's controller, only during settling and final passes
    Values values;
    bool as_game = false, low_floor = false;
    float scale = 0;
    int place = 0, rewinds = 0, applies = 0;
    std::unique_ptr<Runner> runner;
    explicit RunnerRig(const Plan& p, const char* name) : file(gt3r::test::temp_path(name).string()) {
        runner = std::make_unique<Runner>(Search(p), file, "test gpu", "1.0", Values{}, [this](const Values& v, float size, bool game, bool low) {
            values = v, scale = size, as_game = game, low_floor = low, ++applies;
        });
        runner->set_clock([this] { return now; });
        runner->set_rewind([this] { place = Runner::kLeadSteps, ++rewinds; });
    }
    FileState run() {
        uint64_t serial = 0;
        double behind = 0;
        std::vector<std::pair<uint64_t, double>> in_flight;
        for (int i = 0; i < 200000; ++i) {
            ++serial;
            if (frame_times) std::tie(cpu, gpu) = frame_times(serial);
            const double g = runner->as_game() && gpu_at ? gpu_at(rewinds) : gpu_with ? gpu_with(values) : gpu;
            const double frame = std::max(cpu, g) + 0.5;
            now += frame, behind += frame;
            const int steps = int(behind / (1000.0 / 60));
            behind -= steps * (1000.0 / 60);
            place += steps;
            const bool done = runner->frame(serial, cpu + steps * 0.5, {place, steps, steps * 0.5});
            in_flight.emplace_back(serial, g); // known two frames later
            while (in_flight.size() > 2) {
                const auto [n, ms] = in_flight.front();
                in_flight.erase(in_flight.begin());
                runner->gpu_time(n, ms);
            }
            if (done || runner->done()) break;
            if (runner->as_game() && advance_scale) advance_scale(frame);
        }
        CHECK(runner->done());
        const std::optional<IniDocument> doc = IniDocument::load(file);
        return doc ? read_file(*doc) : FileState{};
    }
};

} // namespace

TEST(device_test_runner_pairs_late_gpu_times) {
    // The GPU's times arrive frames after their frames' CPU times (the frames overlap). Every frame takes the same
    // times here, so the next test checks the pairing.
    RunnerRig rig(plan(), "device_test_runner.ini");
    const FileState st = rig.run();
    CHECK(st.status == FileState::Status::Done && st.result);
    if (!st.result) return;
    CHECK(std::fabs(st.result->top.gpu_ms - 7.0) < 1e-6);
    CHECK(std::fabs(st.result->top.cpu_ms - 3.5) < 1e-3); // one race step a frame, whatever each frame ran
    CHECK(std::fabs(st.result->stats.gpu_avg - 7.0) < 1e-6);
    CHECK(st.result->passes == 2); // a steady device: two passes
    CHECK(!st.result->varied && !st.result->misses_60);
    CHECK(rig.as_game);
    // Two passes of 5 s: the race went back to the section's start before each, and nowhere else.
    CHECK(rig.rewinds == 2);
    CHECK(st.result->stats.frames > 1200 && st.result->stats.frames < 1400);
}

TEST(device_test_runner_pairs_each_frame_with_its_gpu_time) {
    // Frames alternate CPU-bound and GPU-bound, 8.5 ms on the longer side with the race step's 0.5 ms of CPU time:
    // each frame paired with its own GPU time takes 9 ms with the allowance, paired with a neighbor's 3 or 9 ms.
    RunnerRig rig(plan(), "device_test_runner_alternating.ini");
    rig.frame_times = [](uint64_t serial) { return serial % 2 ? std::pair{2.0, 8.5} : std::pair{8.0, 2.0}; };
    const FileState st = rig.run();
    CHECK(st.status == FileState::Status::Done && st.result);
    if (!st.result) return;
    CHECK(std::fabs(st.result->stats.frame_avg - 9.0) < 1e-3);
}

TEST(device_test_result_takes_the_place_of_hand_set_values) {
    IniDocument c = IniDocument::parse("[video]\nray_tracing = full\nlighting_shading = full\nsmoke_picture = auto\nrender_scale = 0.50\n"
                                       "anisotropy = 16\n");
    Result r;
    r.values = {{"msaa", "1"}, {"smoke_picture", "smaller"}, {"lighting_shading", "original"}, {"ray_tracing", "off"}};
    CHECK(set_by_hand(c, "ray_tracing") && !set_by_hand(c, "msaa") && !set_by_hand(c, "smoke_picture"));
    CHECK(hand_set_count(c, r) == 2);
    clear_hand_set(c, r);
    CHECK(hand_set_count(c, r) == 0);
    CHECK(!c.get("video", "ray_tracing") && !c.get("video", "lighting_shading"));
    CHECK(c.get("video", "render_scale").value_or("") == "0.50" && c.get("video", "anisotropy").value_or("") == "16");
}

TEST(device_test_runner_stopped_by_the_player_is_not_a_failure) {
    RunnerRig rig(plan(), "device_test_runner_stopped.ini");
    rig.runner->frame(1, 3, {});
    rig.runner->stop();
    CHECK(rig.runner->done());
    const std::optional<IniDocument> doc = IniDocument::load(rig.file);
    CHECK(doc);
    if (!doc) return;
    const FileState st = read_file(*doc);
    CHECK(st.status == FileState::Status::Stopped);
    CHECK(!st.result && st.step_values.empty() && st.unsafe.empty());
}

TEST(device_test_runner_keeps_searching_into_another_pass) {
    Plan p = plan();
    RunnerRig rig(p, "device_test_runner_passes.ini");
    rig.gpu_with = [](const Values& v) { return Device{60, 4}(v).gpu_ms; }; // a slow GPU: every lever, at 50 ms a frame
    const FileState st = rig.run();
    CHECK(st.result && st.result->misses_60 && st.result->low_floor);
    CHECK(rig.low_floor);
    CHECK(st.result && value(st.result->values, "msaa") == "1");
    CHECK(rig.place <= Runner::kLeadSteps + Runner::kSectionSteps + 15); // (the frames in flight)
}

TEST(device_test_runner_reports_a_device_that_keeps_varying) {
    RunnerRig rig(plan(), "device_test_runner_varies.ini");
    rig.gpu_at = [](int pass) { return pass % 2 ? 8.0 : 10.0; };
    const FileState st = rig.run();
    CHECK(st.result && st.result->varied);
    CHECK(st.result && st.result->passes == Passes::kMost);
}

TEST(device_test_runner_lowers_a_setting_that_did_not_hold) {
    // Every setting at its best holds in the search's blocks, not in the passes: the next is lowered until one does.
    RunnerRig rig(plan(), "device_test_runner_repeat.ini");
    rig.gpu_at = [&rig](int) { return value(rig.values, "msaa") == "4" ? 20.0 : 12.0; };
    rig.gpu_with = [](const Values& v) { return value(v, "msaa") == "4" ? 12.0 : 10.0; };
    const FileState st = rig.run();
    CHECK(st.result && value(st.result->values, "msaa") == "2");
    CHECK(st.result && !st.result->misses_60 && !st.result->low_floor);
}

TEST(device_test_msaa_levels_not_offered_are_not_tried) {
    Plan p = plan();
    keep_offered(p, "msaa", {"1", "4", "8"}); // Mali: no 2x
    CHECK(p.levers.size() == 3);
    for (const Lever& l : p.levers) CHECK(!(l.key == "msaa" && l.value == "2"));
    Plan q = plan();
    keep_offered(q, "msaa", {"1", "2", "4", "8"});
    CHECK(q.levers.size() == 4);
}

TEST(device_test_reflections_must_save_frame_time) {
    // At the lower scale, dropping the map saves 10% CPU but only 1% GPU. The GPU still sets the pace.
    Device d;
    d.cpu = 30, d.refl_cpu = 3.5, d.gpu = 60, d.refl_gpu = 0.99;
    Search s(plan());
    CHECK(run(s, d).low_floor);
    CHECK(s.final_missed());
    CHECK(value(run(s, d).values, "car_reflections") == "on");
    CHECK(!s.final_missed());

    // When the CPU really is the limit at that scale, saving the same work helps the whole frame.
    d.gpu = 5;
    Search t(plan());
    CHECK(run(t, d).low_floor);
    CHECK(t.final_missed());
    CHECK(value(run(t, d).values, "car_reflections") == "off");
    CHECK(!t.final_missed());
}

TEST(device_test_reflection_decision_ignores_one_fast_block) {
    Search s(plan());
    run(s, Device{40, 4});
    CHECK(s.final_missed());
    // One anomalously cheap draw without reflections, then no saving on any adjacent pair.
    int pairs = 0;
    while (auto st = s.next()) {
        const bool off = value(st->values, "car_reflections") == "off";
        s.measured({5, off && ++pairs == 1 ? 13.0 : 25.0});
        if (pairs > kMaxPairs) break;
    }
    CHECK(pairs >= 5 && pairs <= kMaxPairs);
    CHECK(value(s.result().values, "car_reflections") == "on");
}

TEST(device_test_lower_resolution_keeps_reflections) {
    // A GPU-bound phone drawing a 900-line picture at about 17.5 fps. Let the real controller find the size.
    Plan p = gt3_plan(900.0f / 1080, false);
    keep_offered(p, "msaa", {"1", "4", "8"});
    p.run = {Mode::Recommend, 2400, 1080, true};
    RunnerRig rig(p, "device_test_resolution.ini");
    render::DynamicScale dyn;
    dyn.reset(1, 0, p.scale, 0.35f);
    rig.runner->set_dynamic_scale([&] { return dyn.scale(); });
    rig.advance_scale = [&](double ms) { dyn.frame(ms * Runner::kNoVsyncShare, ms * 0.8); };
    rig.gpu_with = [](const Values& v) {
        CHECK(value(v, "car_reflections") == "on");
        return 56.75;
    };
    rig.gpu_at = [&](int) {
        CHECK(value(rig.values, "car_reflections") == "on");
        const double ratio = dyn.scale() / p.scale;
        return 56.75 * ratio * ratio;
    };
    const FileState st = rig.run();
    CHECK(st.result && !st.result->misses_60 && st.result->low_floor);
    CHECK(st.result && value(st.result->values, "car_reflections") == "on");
    CHECK(st.result && st.result->ran_scale >= 0.35f && st.result->ran_scale < 0.5f);
    CHECK(st.result && automatic_scale(&*st.result, 2400, 1080, true) == st.result->ran_scale);
}

TEST(device_test_resolution_probe_is_not_a_settled_size) {
    Plan p = current_plan(0.8f, render::video_settings_snapshot(IniDocument{}, true), 0);
    p.run.dynamic = true;
    RunnerRig rig(p, "device_test_probe.ini");
    // A CPU-bound device tries its floor for one second and restores the previous size.
    double start = 0;
    rig.runner->set_dynamic_scale([&] {
        if (!start) start = rig.now;
        return rig.now - start < 1000 ? 0.5f : 0.8f;
    });
    const FileState st = rig.run();
    CHECK(st.result && st.result->ran_scale == 0.8f);
    CHECK(rig.now >= start + 1000 + Runner::kSettledMs + 10000);
}

TEST(device_test_last_resort_compared_at_settled_scale) {
    Plan p = plan();
    p.run = {Mode::Recommend, 2400, 1080, true};
    RunnerRig rig(p, "device_test_last_resort.ini");
    rig.runner->set_dynamic_scale([] { return 0.35f; });
    bool reached_passes = false, compared_on = false, compared_off = false;
    rig.gpu_at = [&](int) {
        reached_passes = true;
        return value(rig.values, "car_reflections") == "off" ? 12.0 : 20.0;
    };
    rig.gpu_with = [&](const Values& v) {
        if (!reached_passes) return Device{40, 4}(v).gpu_ms;
        CHECK(rig.scale == 0.35f);
        if (value(v, "car_reflections") == "off") {
            compared_off = true;
            return 12.0;
        }
        compared_on = true;
        return 20.0;
    };
    const FileState st = rig.run();
    CHECK(compared_on && compared_off);
    CHECK(st.result && value(st.result->values, "car_reflections") == "off");
    CHECK(st.result && !st.result->misses_60 && st.result->low_floor);
}

TEST(device_test_reflections_only_dropped_when_full_passes_confirm_a_gain) {
    for (const bool short_gain : {false, true}) {
        RunnerRig rig(plan(), "device_test_check_saving.ini");
        rig.runner->set_dynamic_scale([] { return 0.4f; });
        bool checked_without = false;
        int final_runs = 0;
        rig.gpu_at = [&](int pass) {
            if (value(rig.values, "car_reflections") == "off") checked_without = true;
            final_runs = std::max(final_runs, pass);
            return checked_without ? 19.9 : 20.0;
        };
        rig.gpu_with = [&](const Values& v) {
            if (!final_runs) return Device{40, 4}(v).gpu_ms;
            return short_gain && value(v, "car_reflections") == "off" ? 14.0 : 20.0;
        };
        const FileState st = rig.run();
        CHECK(checked_without == short_gain);
        CHECK(st.result && st.result->misses_60 && st.result->low_floor);
        CHECK(st.result && value(st.result->values, "car_reflections") == "on");
        CHECK(st.result && st.result->stats.gpu_avg == 20 && st.result->ran_scale == 0.4f);
    }
}

TEST(device_test_tuning_ignores_overrides_from_the_start) {
    IniDocument c = IniDocument::parse("[video]\nrender_scale = 0.5\ndynamic_resolution = off\ndynamic_start = 0.70\n"
                                       "car_detail = original\nfull_car_detail = on\ncar_reflections = off\nmsaa = 8\n"
                                       "lighting_shading = full\nray_tracing = full\ncar_reflection_method = triangle\nanisotropy = 16\n");
    prepare_recommendations(c, true);
    CHECK(!c.get("video", "render_scale") && !c.get("video", "dynamic_start"));
    CHECK(c.get("video", "dynamic_resolution") == "on");
    CHECK(!c.get("video", "full_car_detail"));
    for (const auto& [key, val] : gt3_plan(1, true).best) CHECK(!c.get("video", key));
    CHECK(c.get("video", "car_reflection_method") == "triangle" && c.get("video", "anisotropy") == "16");
}

TEST(device_test_current_settings_measure_only) {
    IniDocument c = IniDocument::parse("[video]\nrender_scale = 0.5\ndynamic_resolution = off\ncar_detail = original\n"
                                       "car_reflections = on\nmsaa = 4\nlighting_shading = original\nray_tracing = full\n");
    const auto before = c.serialize();
    const auto settings = render::video_settings_snapshot(c, true);
    Plan p = current_plan(settings.render_scale, settings, 0);
    p.run.width = 2400, p.run.height = 1080;
    RunnerRig rig(p, "device_test_current.ini");
    rig.gpu = 57;
    const FileState st = rig.run();
    CHECK(st.result && st.result->run.mode == Mode::Current);
    if (!st.result) return;
    const Result& r = *st.result;
    CHECK(r.misses_60 && !r.low_floor && !r.run.dynamic);
    CHECK(r.ran_scale == 0.5f && r.passes == 2 && r.samples == 0);
    CHECK(r.values == p.best && value(r.values, "ray_tracing") == "off");
    CHECK(value(r.values, "car_reflections") == "on");
    CHECK(r.trials.empty() && r.top.cpu_ms == 0);
    CHECK(!result_value(st, st.device, "car_reflections"));
    CHECK(!device_override_count(c, r));
    apply_recommendation(c, r);
    CHECK(c.serialize() == before);
    CHECK(automatic_scale(&r, 2400, 1080, true) > 0.8f);
}

TEST(device_test_current_does_not_report_unready_effects) {
    Plan p = current_plan(1, render::video_settings_snapshot(IniDocument::parse("[video]\nlighting_shading = full\n"), false), 3);
    RunnerRig rig(p, "device_test_wait_for_effects.ini");
    rig.runner->set_drawn([] { return false; });
    const FileState st = rig.run();
    CHECK(st.status == FileState::Status::Failed && !st.result && st.unsafe.empty());
    RunnerRig ready(p, "device_test_effects_ready.ini");
    ready.runner->set_drawn([&] { return ready.now >= 3500; });
    const FileState finished = ready.run();
    CHECK(finished.result && value(finished.result->values, "ray_tracing") == "full");
    CHECK(ready.now > 13500);
}

TEST(device_test_apply_recommendation_only_replaces_tuned_keys) {
    IniDocument c = IniDocument::parse("[video]\nrender_scale = 0.50\ndynamic_resolution = off\ncar_detail = original\n"
                                       "car_reflections = on\ncar_reflection_method = triangle\nmsaa = auto\nanisotropy = 16\n");
    Result r;
    r.values = gt3_plan(0.83f, true).best;
    r.stats.frames = 200;
    // A previous-version result has no calibrated size. It can still supply Automatic values, but cannot replace
    // manual choices through Apply. A current-settings measurement cannot enable Apply either.
    const auto before = c.serialize();
    CHECK(!device_override_count(c, r));
    apply_recommendation(c, r);
    CHECK(c.serialize() == before);
    r.run = {Mode::Current, 2400, 1080, true};
    CHECK(!device_override_count(c, r));
    apply_recommendation(c, r);
    CHECK(c.serialize() == before);
    r.run = {Mode::Recommend, 2400, 1080, true};
    CHECK(!device_override_count(IniDocument{}, r));
    CHECK(device_override_count(c, r) == 4);
    apply_recommendation(c, r);
    CHECK(!device_override_count(c, r));
    CHECK(!c.get("video", "car_reflections") && !c.get("video", "render_scale"));
    CHECK(c.get("video", "dynamic_resolution") == "on");
    CHECK(c.get("video", "car_reflection_method") == "triangle");
    CHECK(c.get("video", "anisotropy") == "16");
}
