// The device test's search, sampler and result file (render/device_test.h), on invented devices: each a formula for a
// frame's CPU and GPU time from the settings and the 3D scale.

#include "test_framework.h"

#include "base/config.h"
#include "render/device_test.h"

#include <cmath>
#include <functional>
#include <string>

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
    CHECK(!r.below_60);
    CHECK(r.floor == 0.5f);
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
    CHECK(!r.below_60);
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

TEST(device_test_slow_device_settles_for_30) {
    Device d;
    d.gpu_pixels = 40, d.gpu_fixed = 12, d.cpu = 9; // under 35% even with every lever
    Search s(plan());
    const Result r = run(s, d);
    CHECK(r.below_60);
    CHECK(r.scale >= plan().floor_scale - 1e-4f);
    const Sample at = d(r.values, r.scale);
    CHECK(std::max(at.cpu_ms, at.gpu_ms) + plan().allowance_ms <= plan().slow_target_ms * 1.05);
    CHECK(r.floor <= r.scale);
}

TEST(device_test_slow_cpu_and_gpu_lower_gpu_settings_too) {
    Device d;
    d.cpu = 13, d.gpu_pixels = 60, d.gpu_fixed = 4; // the CPU misses 60 fps even with its levers; the GPU far more
    Search s(plan());
    const Result r = run(s, d);
    CHECK(r.below_60);
    CHECK(value(r.values, "car_detail") == "high");   // the CPU's lever first
    CHECK(value(r.values, "msaa") != "4");            // then the GPU's, for a larger picture at 30 fps
    CHECK(r.scale > plan().floor_scale + 0.05f);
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
    // A slow device: fewer frames once the time is up.
    sm.begin(0, 30, 3, 100);
    CHECK(!sm.frame(20, 20));
    CHECK(!sm.frame(20, 20));
    CHECK(sm.frame(20, 20));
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
    r.below_60 = true;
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
    CHECK(back.result && back.result->below_60);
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
