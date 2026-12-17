// The device test's search, sampler and result file (render/device_test.h), on invented devices: each a formula for a
// frame's CPU and GPU time from the settings and the 3D scale.

#include "test_framework.h"

#include "base/config.h"
#include "render/device_test.h"
#include "render/device_test_run.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace gt3r;
using namespace gt3r::render::device_test;

namespace {

Plan plan() {
    Plan p;
    p.best = {{"msaa", "4"}, {"car_detail", "full"}, {"car_reflections", "on"}};
    p.levers = {{"msaa", "2", false}, {"car_detail", "high", true}, {"msaa", "1", false}, {"car_reflections", "off", true}};
    p.top_scale = 1.0f;
    p.floor_scale = 0.35f;
    p.preferred_scale = 0.7f;
    p.auto_scale = 0.85f;
    return p;
}

std::string value(const Values& v, const std::string& key) {
    for (const auto& [k, val] : v)
        if (k == key) return val;
    return {};
}

// An invented device: GPU time = (fixed + per_pixel s^2) x the MSAA's and the settings' shares; CPU time = base + the
// settings' own.
struct Device {
    double gpu_fixed = 1, gpu_pixels = 10, cpu = 4;
    double msaa4 = 1.3, msaa2 = 1.1;  // GPU time x, against no MSAA
    double detail_cpu = 1, detail_gpu = 0.9, refl_cpu = 1, refl_gpu = 0.85;
    Sample operator()(const Values& v, float s) const {
        double g = gpu_fixed + gpu_pixels * double(s) * s;
        const std::string m = value(v, "msaa");
        g *= m == "4" ? msaa4 : m == "2" ? msaa2 : 1.0;
        double c = cpu;
        if (value(v, "car_detail") == "full") c += detail_cpu;
        else g *= detail_gpu;
        if (value(v, "car_reflections") == "on") c += refl_cpu;
        else g *= refl_gpu;
        return {c, g};
    }
};

Result run(Search& search, const Device& d, int* samples = nullptr) {
    int n = 0;
    while (std::optional<Step> st = search.next()) {
        search.measured(d(st->values, st->scale));
        CHECK(++n < 30);
        if (n >= 30) break;
    }
    if (samples) *samples = n;
    return search.result();
}

} // namespace

TEST(device_test_fast_device_takes_one_sample) {
    Device d;
    d.gpu_pixels = 4, d.cpu = 2; // 9.8 ms at full quality
    Search s(plan());
    int n = 0;
    const Result r = run(s, d, &n);
    CHECK(n == 1);
    CHECK(r.scale == 1.0f);
    CHECK(value(r.values, "msaa") == "4");
    CHECK(value(r.values, "car_detail") == "full");
    CHECK(!r.misses_60);
    CHECK(r.floor == 0.5f);
    CHECK(r.lands == r.scale);
}

TEST(device_test_gpu_bound_device_lowers_resolution_first) {
    Device d; // 14.3 ms of GPU at 100% with 4x, 6 ms of CPU: 93% holds 60 with every setting at its best
    Search s(plan());
    const Result r = run(s, d);
    CHECK(value(r.values, "msaa") == "4");
    CHECK(r.scale > 0.85f && r.scale < 1.0f);
    CHECK(r.gpu_bound);
}

TEST(device_test_gpu_bound_device_drops_msaa_below_the_preferred_scale) {
    Device d;
    d.gpu_pixels = 20; // with 4x, 60 frames a second only under 70%
    Search s(plan());
    int n = 0;
    const Result r = run(s, d, &n);
    CHECK(value(r.values, "msaa") != "4");
    CHECK(value(r.values, "car_reflections") == "on"); // never needed
    CHECK(r.scale >= 0.7f - 1e-4f);
    CHECK(r.gpu_bound);
    CHECK(!r.misses_60);
    // What it settled on holds the target.
    const Sample at = d(r.values, r.scale);
    CHECK(std::max(at.cpu_ms, at.gpu_ms) + plan().allowance_ms <= plan().target_ms * 1.05);
    CHECK(n <= 6);
}

TEST(device_test_cpu_bound_device_keeps_msaa) {
    Device d;
    d.gpu_pixels = 3, d.cpu = 11.5; // 13.5 ms of CPU at full quality; the GPU has room
    Search s(plan());
    const Result r = run(s, d);
    CHECK(value(r.values, "msaa") == "4"); // a smaller picture or fewer samples would not help
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(!r.gpu_bound);
    CHECK(r.scale == 1.0f);
}

TEST(device_test_slow_gpu_leaves_the_resolution_to_automatic) {
    Device d;
    d.gpu_pixels = 40, d.gpu_fixed = 12, d.cpu = 9; // over 60 fps's time even at 35% with every lever
    Search s(plan());
    const Result r = run(s, d);
    CHECK(r.misses_60);
    // Every lever saved GPU time: all of them, the furthest of each setting.
    CHECK(value(r.values, "msaa") == "1");
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(value(r.values, "car_reflections") == "off");
    // Automatic's own start, dynamic resolution free down to the lowest, where it settles: the lowest.
    CHECK(r.scale == plan().auto_scale);
    CHECK(r.floor == plan().floor_scale);
    CHECK(std::fabs(r.lands - plan().floor_scale) < 1e-4f);
}

TEST(device_test_slow_cpu_and_gpu_keep_the_levers_that_help) {
    Device d;
    d.cpu = 13, d.gpu_pixels = 60, d.gpu_fixed = 4; // the CPU misses 60 fps even with its levers; the GPU far more
    d.msaa2 = 1.3;                                   // a GPU whose 2x is its 4x: msaa 2 saves nothing
    d.refl_gpu = 1.0, d.refl_cpu = 0.0;              // nor do the reflections
    Search s(plan());
    int n = 0;
    const Result r = run(s, d, &n);
    CHECK(r.misses_60);
    CHECK(value(r.values, "car_detail") == "high");     // the CPU's lever first
    CHECK(value(r.values, "msaa") == "1");              // no anti-aliasing saved GPU time
    CHECK(value(r.values, "car_reflections") == "on");  // measured as saving nothing: kept at its best
    CHECK(r.scale == plan().auto_scale);
    CHECK(r.floor == plan().floor_scale);
    CHECK(n <= 8);
}

TEST(device_test_slow_cpu_with_gpu_room_settles_where_the_gpu_fits) {
    Device d;
    d.cpu = 14, d.gpu_pixels = 12; // the CPU misses 60 fps; the GPU fits it at most scales
    Search s(plan());
    std::vector<float> settles;
    int n = 0;
    while (std::optional<Step> st = s.next()) {
        if (st->what.rfind("settle at ", 0) == 0) settles.push_back(st->scale);
        s.measured(d(st->values, st->scale));
        if (++n >= 30) break;
    }
    const Result r = s.result();
    CHECK(r.misses_60);
    CHECK(!r.gpu_bound || r.lands > plan().floor_scale);
    CHECK(r.lands > 0.5f);
    CHECK(settles.size() <= size_t(Search::kMaxLands));
    // At the scale it settles at, the GPU's time is within 60 fps's.
    const Sample at = d(r.values, r.lands);
    CHECK(at.gpu_ms + plan().allowance_ms <= plan().target_ms * 1.05);
    // dynamic resolution's steps
    CHECK(std::fabs(r.lands * 20 - std::round(r.lands * 20)) < 1e-3f);
}

TEST(device_test_unsafe_values_are_never_used) {
    Device d;
    d.gpu_pixels = 30; // needs every GPU lever
    Search s(plan(), {{"msaa", "2"}, {"car_detail", "full"}});
    int n = 0;
    std::vector<std::string> seen;
    while (std::optional<Step> st = s.next()) {
        CHECK(value(st->values, "msaa") != "2");
        CHECK(value(st->values, "car_detail") != "full");
        s.measured(d(st->values, st->scale));
        if (++n >= 30) break;
    }
    const Result r = s.result();
    CHECK(value(r.values, "car_detail") == "high");
    CHECK(value(r.values, "msaa") != "2");
}

TEST(device_test_sampler_drops_and_takes_the_median) {
    Sampler sm;
    sm.begin(2, 5, 3, 1000);
    CHECK(!sm.frame(100, 100)); // dropped
    CHECK(!sm.frame(100, 100));
    CHECK(!sm.frame(1, 4));
    CHECK(!sm.frame(3, 2));
    CHECK(!sm.frame(2, 9));
    CHECK(!sm.frame(50, 3));
    CHECK(sm.frame(2, 3));
    const Sample s = sm.sample();
    CHECK(s.cpu_ms == 2);
    CHECK(s.gpu_ms == 3);
    // A slow device: fewer frames once the time is up (a frame's time: the larger of its CPU's and GPU's, which overlap).
    sm.begin(0, 30, 3, 100);
    CHECK(!sm.frame(40, 10));
    CHECK(!sm.frame(10, 40));
    CHECK(sm.frame(40, 40));
}

TEST(device_test_sampler_frame_stats) {
    Sampler sm;
    sm.begin(0, 100, 100, 1e9);
    for (int i = 1; i <= 100; ++i) sm.frame(2, double(i)); // GPU 1 .. 100 ms, CPU 2 ms
    const FrameStats f = sm.stats(0.5);
    CHECK(f.frames == 100);
    CHECK(std::fabs(f.gpu_avg - 50.5) < 1e-9);
    CHECK(f.gpu_p99 == 99);
    CHECK(f.cpu_avg == 2 && f.cpu_p99 == 2);
    // a frame: max(CPU, GPU) + the allowance
    CHECK(std::fabs(f.frame_avg - (50.5 + 0.01 + 0.5)) < 1e-9); // (frame 1: CPU 2 over GPU 1, 1 ms more in 100)
    CHECK(f.frame_p99 == 99.5);
}

TEST(device_test_file_round_trip) {
    FileState s;
    s.status = FileState::Status::Done;
    s.device = "vulkan: Mali-G57 MC2, driver 1.2";
    s.version = "1.0";
    s.step = 5;
    s.seconds = 9.5;
    s.area_lines = 1080;
    s.unsafe = {{"msaa", "1"}};
    Result r;
    r.values = {{"msaa", "2"}, {"car_detail", "high"}};
    r.scale = 0.65f;
    r.floor = 0.39f;
    r.misses_60 = true;
    r.lands = 0.4f;
    r.frame_ms = 12.5;
    r.stats.frames = 120, r.stats.frame_avg = 12.5, r.stats.frame_p99 = 15.25, r.stats.gpu_avg = 12;
    r.top = {9.5, 40}, r.top_scale = 1;
    s.result = r;
    IniDocument doc;
    write_file(doc, s);
    const FileState back = read_file(IniDocument::parse(doc.serialize()));
    CHECK(back.status == FileState::Status::Done);
    CHECK(back.device == s.device);
    CHECK(back.area_lines == 1080);
    CHECK(back.unsafe.size() == 1 && back.unsafe[0].second == "1");
    CHECK(back.result && back.result->misses_60);
    CHECK(std::fabs(back.result->lands - 0.4f) < 1e-3f);
    CHECK(std::fabs(back.result->scale - 0.65f) < 1e-3f);
    CHECK(back.result->stats.frames == 120 && std::fabs(back.result->stats.frame_p99 - 15.25) < 1e-3);
    CHECK(std::fabs(back.result->top.gpu_ms - 40) < 1e-3);
    CHECK(result_value(back, s.device, "msaa") == std::optional<std::string>("2"));
    CHECK(!result_value(back, "vulkan: another GPU", "msaa"));
    CHECK(!result_value(back, s.device, "draw_distance"));
    // The same lines of the game area in a window of another size: 702 of 1080 lines is 0.4875 of 1440.
    const auto scales = result_scales(back, s.device, 2560, 1440);
    CHECK(scales && std::fabs(scales->first - 702.0f / 1440.0f) < 2e-3f);
    // A step that failed names what it changed.
    const Values changed = changed_values({{"msaa", "4"}, {"car_detail", "full"}}, {{"msaa", "2"}, {"car_detail", "full"}});
    CHECK(changed.size() == 1 && changed[0].first == "msaa" && changed[0].second == "2");
}

TEST(device_test_file_reads_an_older_30_fps_result) {
    // A result from before 60 frames a second was the only target: below_60, no lands.
    const FileState f = read_file(IniDocument::parse("[device_test]\nstatus = done\ndevice = d\nscale = 0.350\nfloor = 0.350\n"
                                                      "below_60 = 1\ngpu_bound = 1\nframe_ms = 30.5\n[values]\nmsaa = 1\n"));
    CHECK(f.result && f.result->misses_60);
    CHECK(std::fabs(f.result->lands - 0.35f) < 1e-3f);
    // The results page: the target, 60 fps.
    bool target = false;
    for (const ResultRow& row : measured_rows(f)) target = target || (row.label == "Target" && row.value == "60 fps");
    CHECK(target);
}

TEST(device_test_settling_brackets_the_answer) {
    // A GPU whose time does not follow the model's split (fixed work that grows at low scales): the guesses refit from
    // the samples, and the answer is the largest 5% step that fits, one step under one that misses.
    for (double fixed : {2.0, 6.0, 9.0}) {
        Device d;
        d.cpu = 14, d.gpu_fixed = fixed, d.gpu_pixels = 14;
        Search s(plan());
        int n = 0;
        while (std::optional<Step> st = s.next()) {
            Sample smp = d(st->values, st->scale);
            if (st->scale < 0.6f) smp.gpu_ms *= 1.15; // (worse than the model below 60%)
            s.measured(smp);
            if (++n >= 30) break;
        }
        const Result r = s.result();
        CHECK(r.misses_60);
        const auto gpu = [&](float sc) {
            double g = d(r.values, sc).gpu_ms;
            return sc < 0.6f ? g * 1.15 : g;
        };
        const double room = plan().target_ms - plan().allowance_ms;
        if (r.lands > plan().floor_scale + 1e-4f) CHECK(gpu(r.lands) <= room * 1.02);
        if (r.lands < 0.999f) CHECK(gpu(r.lands + 0.05f) > room * 0.98);
    }
}

TEST(device_test_settling_stops_when_the_scale_does_not_help) {
    // Below 70% this GPU's time stops falling with the scale: no walk down a step at a time, the lowest scale at once.
    Device d;
    d.cpu = 14, d.gpu_fixed = 1, d.gpu_pixels = 40;
    Search s(plan());
    int settles = 0, n = 0;
    while (std::optional<Step> st = s.next()) {
        Sample smp = d(st->values, st->scale);
        if (st->scale < 0.69f) smp.gpu_ms = d(st->values, 0.7f).gpu_ms + 0.1 * (0.7 - st->scale);
        if (st->what.rfind("settle at ", 0) == 0) ++settles;
        s.measured(smp);
        if (++n >= 30) break;
    }
    const Result r = s.result();
    CHECK(r.misses_60);
    CHECK(settles == 1);
    CHECK(std::fabs(r.lands - plan().floor_scale) < 1e-4f);
}

TEST(device_test_settling_starts_from_the_mix_kept) {
    // The last lever (no anti-aliasing) is slower on this GPU: left out, and the scale predicted from the mix kept.
    Device d;
    d.cpu = 14, d.gpu_pixels = 12;
    Search s(plan());
    int n = 0;
    while (std::optional<Step> st = s.next()) {
        Sample smp = d(st->values, st->scale);
        if (value(st->values, "msaa") == "1") smp.gpu_ms *= 3;
        s.measured(smp);
        if (++n >= 30) break;
    }
    const Result r = s.result();
    CHECK(r.misses_60);
    CHECK(value(r.values, "msaa") == "2");
    CHECK(r.lands > 0.7f);
    const double room = plan().target_ms - plan().allowance_ms;
    CHECK(d(r.values, r.lands).gpu_ms <= room * 1.02);
}

TEST(device_test_results_give_the_target_and_the_tested_rate) {
    FileState f;
    f.status = FileState::Status::Done;
    Result r;
    r.misses_60 = true, r.lands = 0.35f;
    r.stats.frames = 34, r.stats.frame_avg = 30.5, r.stats.cpu_avg = 15.4, r.stats.gpu_avg = 30.0;
    f.result = r;
    const std::vector<ResultRow> rows = measured_rows(f);
    CHECK(rows.size() >= 2);
    CHECK(rows[0].label == "Target" && rows[0].value == "60 fps");
    CHECK(rows[1].label == "Tested" && rows[1].value == "33 fps at 35% 3D resolution");
    int limited = 0;
    for (const ResultRow& row : rows) limited += row.label == "Limited by" && row.value == "GPU";
    CHECK(limited == 1);
}

namespace {

// The plan with ray tracing's trials: the best mix has no ray tracing; Full lighting with each tier, the highest first.
Plan rt_plan() {
    Plan p = plan();
    p.best.emplace_back("lighting_shading", "original");
    p.best.emplace_back("ray_tracing", "off");
    for (const char* tier : {"full", "standard", "shadows"})
        p.trials.push_back({std::string("ray tracing ") + tier, {{"lighting_shading", "full"}, {"ray_tracing", tier}}});
    return p;
}

// A device whose GPU time grows with the ray tracing tier: Full +rt_full ms, Standard +rt_standard, Shadows +rt_shadows.
struct RtDevice : Device {
    double rt_full = 8, rt_standard = 4, rt_shadows = 2;
    Sample operator()(const Values& v, float s) const {
        Sample smp = Device::operator()(v, s);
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
        search.measured(d(st->values, st->scale));
        if (++n >= 30) break;
    }
    return search.result();
}

} // namespace

TEST(device_test_ray_tracing_keeps_the_highest_tier_that_holds) {
    RtDevice d;
    d.gpu_pixels = 4, d.cpu = 2; // 7 ms at the best mix: Full (+8) misses, Standard (+4) holds
    Search s(rt_plan());
    std::vector<std::string> order;
    const Result r = run_rt(s, d, &order);
    // Stock first, then the tiers from the highest down, stopping at the first that holds.
    CHECK(order.size() == 3);
    CHECK(order[0] == "best at 100%");
    CHECK(order[1] == "ray tracing full");
    CHECK(order[2] == "ray tracing standard");
    CHECK(r.trials.size() == 2);
    CHECK(!r.trials[0].held && r.trials[1].held);
    CHECK(r.trial == 1);
    CHECK(value(r.values, "lighting_shading") == "full");
    CHECK(value(r.values, "ray_tracing") == "standard");
    CHECK(value(r.values, "msaa") == "4");
    CHECK(r.scale == 1.0f && !r.misses_60);
}

TEST(device_test_ray_tracing_off_when_no_tier_holds) {
    RtDevice d;
    d.gpu_pixels = 4, d.cpu = 2, d.rt_full = d.rt_standard = d.rt_shadows = 7; // 14 ms with any tier
    Search s(rt_plan());
    const Result r = run_rt(s, d);
    CHECK(r.trials.size() == 3);
    CHECK(r.trial == -1);
    // Both left as they were: the best mix's.
    CHECK(value(r.values, "lighting_shading") == "original");
    CHECK(value(r.values, "ray_tracing") == "off");
    CHECK(r.scale == 1.0f);
}

TEST(device_test_ray_tracing_not_tried_when_stock_misses) {
    RtDevice d; // 18.6 ms at the best mix: the levers, and no trial
    Search s(rt_plan());
    std::vector<std::string> order;
    const Result r = run_rt(s, d, &order);
    for (const std::string& w : order) CHECK(w.find("ray tracing") == std::string::npos);
    CHECK(r.trials.empty());
    CHECK(r.trial == -1);
    CHECK(value(r.values, "ray_tracing") == "off");
    CHECK(value(r.values, "lighting_shading") == "original");
}

TEST(device_test_ray_tracing_passes_over_unsafe_and_undrawn_tiers) {
    RtDevice d;
    d.gpu_pixels = 4, d.cpu = 2, d.rt_shadows = 1;
    Search s(rt_plan(), {{"ray_tracing", "full"}}); // Full crashed a test before
    std::optional<Step> st = s.next();
    s.measured(d(st->values, st->scale)); // stock holds
    st = s.next();
    CHECK(st && st->trial && st->what == "ray tracing standard");
    s.not_drawn(); // its trees never got built in time
    st = s.next();
    CHECK(st && st->what == "ray tracing shadows");
    s.measured(d(st->values, st->scale));
    CHECK(!s.next());
    const Result r = s.result();
    CHECK(r.trials.size() == 2);
    CHECK(!r.trials[0].drawn && !r.trials[0].held);
    CHECK(r.trial == 1);
    CHECK(value(r.values, "ray_tracing") == "shadows");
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

TEST(device_test_msaa_levels_not_offered_are_not_tried) {
    Plan p = plan();
    keep_offered(p, "msaa", {"1", "4", "8"}); // Mali: no 2x
    CHECK(p.levers.size() == 3);
    for (const Lever& l : p.levers) CHECK(!(l.key == "msaa" && l.value == "2"));
    Plan q = plan();
    keep_offered(q, "msaa", {"1", "2", "4", "8"});
    CHECK(q.levers.size() == 4);
}

TEST(device_test_runner_pairs_late_gpu_times) {
    // The GPU's times arrive frames after their frames' CPU times (the frames overlap): each sample still pairs a
    // frame's two, and frames of the step before are left out.
    Plan p = plan();
    p.target_ms = 1000; // one sample: the best mix holds
    const std::string file = gt3r::test::temp_path("device_test_runner.ini").string();
    std::vector<float> scales;
    Runner runner(Search(p), file, "test gpu", "1.0", {}, 1080, [&](const Values&, float s) { scales.push_back(s); });
    uint64_t serial = 0;
    std::vector<std::pair<uint64_t, double>> in_flight;
    bool done = false;
    for (int i = 0; i < 2000 && !done; ++i) {
        ++serial;
        // CPU 3 ms; GPU 7 ms, known two frames later.
        done = runner.frame(serial, 3.0);
        in_flight.emplace_back(serial, 7.0);
        while (in_flight.size() > 2) {
            runner.gpu_time(in_flight.front().first, in_flight.front().second);
            in_flight.erase(in_flight.begin());
        }
        SDL_DelayNS(1000000); // (the clock phase's half second)
    }
    CHECK(runner.done());
    const std::optional<IniDocument> doc = IniDocument::load(file);
    CHECK(doc.has_value());
    if (doc) {
        const FileState st = read_file(*doc);
        CHECK(st.status == FileState::Status::Done && st.result);
        if (st.result) {
            CHECK(std::fabs(st.result->top.cpu_ms - 3.0) < 1e-6);
            CHECK(std::fabs(st.result->top.gpu_ms - 7.0) < 1e-6);
            CHECK(std::fabs(st.result->stats.gpu_avg - 7.0) < 1e-6);
            CHECK(st.result->stats.frames >= Runner::kFinalMinFrames);
        }
    }
}
