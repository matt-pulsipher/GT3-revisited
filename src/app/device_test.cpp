// The device test, GT3's side (render/device_test.h; docs/dev/RENDERING.md "Device test"): the scene, the settings it
// may lower and how they change live, the copy of the game that runs it, and the Automatic settings its result sets.

#include "app/app.h"
#include "app/screen_registry.h"

#include "base/app_identity.h"
#include "base/log.h"
#include "platform/render_scale.h"
#include "platform/windowless.h"
#include "render/device_test.h"
#include "render/video_settings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gt3r {

namespace {

namespace dt = render::device_test;

// The scene: a six-car race on the heaviest course measured, the computer driving, held a few seconds after the start
// with the field ahead in the chase view; no HUD, music or sound.
constexpr const char* kScene = "event=ANST0001,course=route5,auto=1,warp=16,cam=1,hold=1,hud=0,music=0,ghost=0";

std::string result_path(const std::string& data_dir) { return data_dir + "device_test.ini"; }

// GT3's settings, best first, and the order they come down in: anti-aliasing costs the GPU most for the least
// difference, then car detail (the game's own LODs: CPU and GPU), then no anti-aliasing, then the cars' reflection map.
// `ray_tracing`: the device runs the optional passes (Vulkan, Metal): the best mix has the default lighting and no ray
// tracing, and when it holds 60 frames a second, Full lighting with each ray tracing tier is tried, the highest first.
dt::Plan gt3_plan(float top_scale, float preferred_scale, float auto_scale, bool ray_tracing) {
    dt::Plan p;
    p.best = {{"msaa", "4"}, {"car_detail", "full"}, {"car_reflections", "on"}};
    p.levers = {{"msaa", "2", false}, {"car_detail", "high", true}, {"msaa", "1", false}, {"car_reflections", "off", true}};
    if (ray_tracing) {
        p.best.emplace_back("lighting_shading", "original");
        p.best.emplace_back("ray_tracing", "off");
        for (const char* tier : {"full", "standard", "shadows"})
            p.trials.push_back({std::string("ray tracing ") + tier, {{"lighting_shading", "full"}, {"ray_tracing", tier}}});
    }
    p.top_scale = top_scale;
    p.floor_scale = platform::kMinRenderScale;
    p.preferred_scale = preferred_scale;
    p.auto_scale = auto_scale;
    return p;
}

int area_lines(int pw, int ph) { return int(std::lround(std::min(double(ph), pw * 9.0 / 16.0))); }

} // namespace

bool App::device_test_args(const std::vector<std::string>& args) {
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--device-test") device_test_file_ = args[i + 1];
        if (args[i] == "--device-test-size") std::sscanf(args[i + 1].c_str(), "%dx%d", &device_test_w_, &device_test_h_);
        if (args[i] == "--device-test-at")
            device_test_at_ = std::sscanf(args[i + 1].c_str(), "%d,%d", &device_test_x_, &device_test_y_) == 2;
    }
    if (device_test_file_.empty()) return false;
    // The scene, unless a run asks for another (GT3R_RACE in the environment, for measuring other courses).
    if (const char* env = SDL_getenv("GT3R_RACE"); !env || !*env)
        SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "GT3R_RACE", kScene, true);
    return true;
}

void App::device_test_setup() {
    if (!gpu_) {
        LOG_WARN("Device test: no 3D renderer");
        quit_ = true;
        return;
    }
    // The game's window size: the picture's cost depends on it (desktop; a phone's test fills the screen as the game).
    // A shown copy's window covers the game's.
    if (device_test_w_ > 0 && device_test_h_ > 0 && !platform::is_mobile()) {
        const float d = SDL_GetWindowPixelDensity(window_);
        SDL_SetWindowSize(window_, int(std::lround(device_test_w_ / std::max(d, 0.1f))),
                          int(std::lround(device_test_h_ / std::max(d, 0.1f))));
        if (device_test_at_) SDL_SetWindowPosition(window_, device_test_x_, device_test_y_);
        SDL_SyncWindow(window_);
    }
    SDL_SetWindowTitle(window_, "GT3 Revisited: performance benchmark");
    gpu_->keep_msaa_pipelines(true);
    // Ray tracing is tried where the passes run (Vulkan, Metal): the race's models keep their triangles for it, and the
    // passes' pipelines are built from the start (GT3R_DEVICE_TEST_RT=0 leaves it out).
    const char* rt = SDL_getenv("GT3R_DEVICE_TEST_RT");
    device_test_rt_ = gpu_->cinema_supported() && !(rt && std::string_view(rt) == "0");
    if (device_test_rt_) gpu_->prepare_cinema();
    render_scale_arg_ = true; // a fixed 3D scale: the test sets it
    for (const ScreenEntry& entry : screen_registry())
        if (std::string_view(entry.id) == "race") push(entry.factory());
}

void App::device_test_ready(double sim_ms) {
    if (!device_testing() || device_runner_) return;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    // The top: the screen's full resolution (on phones and tablets up to dynamic resolution's ceiling); the levers are
    // pulled until the scale reaches 720 lines of the game area or 70% of the top.
    const float top = platform::is_mobile() ? platform::dynamic_ceiling(pw, ph) : 1.0f;
    const float preferred = std::min(top, std::max(dt::lines_to_scale(720, pw, ph), 0.7f * top));
    dt::Values unsafe;
    if (std::optional<IniDocument> doc = IniDocument::load(device_test_file_)) {
        const dt::FileState old = dt::read_file(*doc);
        if (old.device == device_text_) unsafe = old.unsafe;
    }
    gpu_->set_render_ceiling(top); // targets sized once for every scale tried
    // (where Automatic 3D resolution starts without a result: a device that misses 60 frames a second keeps it)
    dt::Plan plan = gt3_plan(top, preferred, platform::auto_render_scale(pw, ph, platform::is_mobile()), device_test_rt_);
    // (an MSAA level the GPU does not offer is not tried: Mali's 2x is its 4x)
    std::vector<std::string> levels;
    for (int l : gpu_->msaa_levels()) levels.push_back(std::to_string(l));
    dt::keep_offered(plan, "msaa", levels);
    // GT3R_DEVICE_TEST_TARGET=<ms> (testing): another frame time to aim for, so a fast computer goes through the whole
    // search.
    if (const char* t = SDL_getenv("GT3R_DEVICE_TEST_TARGET"); t && std::atof(t) > 0) plan.target_ms = std::atof(t);
    dt::Search search(std::move(plan), unsafe);
    device_runner_ = std::make_unique<dt::Runner>(
        std::move(search), device_test_file_, device_text_, app_identity().version, unsafe, area_lines(pw, ph),
        [this](const dt::Values& values, float scale) {
            for (const auto& [k, v] : values) {
                if (k == "msaa") gpu_->set_msaa(std::atoi(v.c_str()));
                else config_.set("video", k, v); // (never saved in the test's copy)
            }
            gpu_->set_render_scale(scale);
            if (!screens_.empty()) screens_.back()->video_settings_changed(*this);
        });
    // The held race leaves out its simulation: one step a frame at 60 frames a second.
    device_runner_->set_extra_cpu_ms(sim_ms);
    // A ray tracing trial's frames: those the passes traced (their trees built).
    device_rt_seen_ = gpu_->ray_traced_frames();
    device_runner_->set_drawn([this] {
        const u64 n = gpu_->ray_traced_frames();
        const bool traced = n != device_rt_seen_;
        device_rt_seen_ = n;
        return traced;
    });
    // The frames overlap as in the game; their GPU times come from fences (GpuContext::time_frames; not OpenGL ES).
    // GT3R_DEVICE_TEST_WAIT=1 (checks): each frame waited for instead, as OpenGL ES does.
    const char* wait = SDL_getenv("GT3R_DEVICE_TEST_WAIT");
    gpu_->time_frames(!(wait && std::string_view(wait) == "1"));
    LOG_INFO("Device test: scene ready (%dx%d pixels, race step %.2f ms); top %d%%, preferred %d%%", pw, ph, sim_ms,
             int(std::lround(top * 100)), int(std::lround(preferred * 100)));
}

void App::device_test_frame(double cpu_ms, double gpu_ms) {
    if (!device_runner_ || !gpu_) return;
    const u64 serial = gpu_->frame_serial();
    bool done = device_runner_->frame(serial, cpu_ms);
    if (gpu_->timing_frames())
        for (const render::GpuContext::GpuFrameTime& t : gpu_->gpu_frame_times()) device_runner_->gpu_time(t.serial, t.ms);
    else device_runner_->gpu_time(serial, gpu_ms); // (waited for before it was shown)
    if (done || device_runner_->done()) quit_ = true;
}

bool SDLCALL App::on_device_test_event(void* app, SDL_Event* e) {
    if (e->type == SDL_EVENT_KEY_DOWN && (e->key.scancode == SDL_SCANCODE_ESCAPE || e->key.scancode == SDL_SCANCODE_AC_BACK))
        static_cast<App*>(app)->device_test_stop_ = true;
    return !platform::is_real_input(e->type);
}

void App::start_device_test() {
    if (!disc_ || device_launcher_.state() == dt::Launcher::State::Running) return;
    // The copy is shown (over the game's window on a computer), unless the game itself has no window.
    std::vector<std::string> args{config_.get("game", "disc").value_or(""), windowless_ ? "--headless" : "--visible",
                                  "--pace", "off"};
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    args.push_back("--device-test-size");
    args.push_back(std::to_string(pw) + "x" + std::to_string(ph));
    if (int x = 0, y = 0; !platform::is_mobile() && SDL_GetWindowPosition(window_, &x, &y)) {
        args.push_back("--device-test-at");
        args.push_back(std::to_string(x) + "," + std::to_string(y));
    }
    device_launcher_.start(std::move(args), result_path(data_dir_));
}

void App::poll_device_test() {
    using S = dt::Launcher::State;
    const S before = device_launcher_.state();
    if (before != S::Running) return;
    const S now = device_launcher_.poll();
    if (now == S::Failed) {
        std::string unsafe;
        for (const auto& [k, v] : device_launcher_.file_state().unsafe) unsafe += (unsafe.empty() ? "" : ", ") + k + " " + v;
        LOG_WARN("Performance benchmark: could not finish (%d restarts)%s%s", device_launcher_.restarts(),
                 unsafe.empty() ? "" : "; unsafe: ", unsafe.c_str());
    }
    if (now != S::Done) return;
    load_device_result();
    apply_device_result();
    // The result in the game's log (the copy's own log, gt3r-device-test.log, has every sample).
    if (const dt::FileState* f = device_test_result()) {
        const dt::Result& r = *f->result;
        std::string values;
        for (const auto& [k, v] : r.values)
            values += (values.empty() ? "" : ", ") + k + " " + v + (config_.get("video", k) ? " (set by hand: kept)" : "");
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        const auto scales = dt::result_scales(*f, device_text_, pw, ph);
        char reach[64] = "";
        if (r.misses_60) std::snprintf(reach, sizeof reach, ", 60 fps out of reach (settles at %d%%)", int(std::lround(r.lands * 100)));
        LOG_INFO("Performance benchmark: %s, %.1f s, %d samples; %.1f ms a frame (%s-bound)%s; %s; 3D %d%%, dynamic "
                 "resolution's lowest %d%%",
                 device_text_.c_str(), f->seconds, r.samples, r.frame_ms, r.gpu_bound ? "GPU" : "CPU", reach,
                 values.c_str(), int(std::lround((scales ? scales->first : r.scale) * 100)),
                 int(std::lround((scales ? scales->second : r.floor) * 100)));
    }
}

App::DeviceTestStatus App::device_test_status() const {
    DeviceTestStatus s;
    using S = dt::Launcher::State;
    const dt::FileState& f = device_launcher_.state() == S::Idle ? device_result_ : device_launcher_.file_state();
    switch (device_launcher_.state()) {
    case S::Running:
        s.running = true;
        break;
    case S::Failed: s.failed = true, s.text = "The benchmark could not finish."; break;
    case S::Done:
    case S::Idle:
        if (f.status == dt::FileState::Status::Done && f.result && f.device == device_text_) {
            s.done = true;
            char b[160];
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(window_, &pw, &ph);
            const auto scales = dt::result_scales(f, device_text_, pw, ph);
            if (f.result->misses_60)
                std::snprintf(b, sizeof b, "Tested %d fps", int(std::lround(1000.0 / std::max(f.result->stats.frame_avg, 1e-3))));
            else std::snprintf(b, sizeof b, "3D resolution %d%%", scales ? int(std::lround(scales->first * 100)) : 100);
            s.text = b;
        }
        break;
    }
    return s;
}

const dt::FileState* App::device_test_result() const {
    const dt::FileState& f = device_result_;
    return f.status == dt::FileState::Status::Done && f.result && f.device == device_text_ ? &f : nullptr;
}

std::string App::device_test_gpu() const {
    const size_t colon = device_text_.find(": ");
    return colon == std::string::npos ? device_text_ : device_text_.substr(colon + 2);
}

void App::load_device_result() {
    device_result_ = {};
    if (std::optional<IniDocument> doc = IniDocument::load(result_path(data_dir_))) device_result_ = dt::read_file(*doc);
}

std::optional<std::string> App::device_value(const std::string& key) const {
    if (config_.get("video", key)) return std::nullopt; // chosen by hand
    if (key == "car_detail" && config_.get("video", "full_car_detail")) return std::nullopt;
    return dt::result_value(device_result_, device_text_, key);
}

race::RenderingPasses App::rendering_passes() const {
    race::RenderingPasses p = race::RenderingPasses::load(config_);
    if (const auto v = device_value("lighting_shading")) p.lighting = race::RenderingPasses::lighting_from(*v);
    if (const auto v = device_value("ray_tracing")) p.ray_tracing = race::RenderingPasses::ray_tracing_from(*v);
    return p;
}

bool App::car_reflections_on() const {
    if (const auto v = device_value("car_reflections")) return *v != "off";
    return config_.get("video", "car_reflections").value_or("on") != "off";
}

// After a test: its choices take effect now (MSAA, the 3D scale; car detail, reflections, lighting and ray tracing as
// the next race starts).
void App::apply_device_result() {
    if (!gpu_ || device_testing()) return;
    prepare_rendering_passes();
    if (const auto v = device_value("msaa")) gpu_->set_msaa(std::atoi(v->c_str()));
    config_.set("video", "dynamic_start", ""), race_scale_ = 0; // the test's start, not the last race's
    save_config();
    reset_dynamic_scale();
    log_display();
}

} // namespace gt3r
