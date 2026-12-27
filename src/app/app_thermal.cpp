// Android phones and tablets. GT3 asks for the player's display mode at startup and only overrides that request
// while the thermal governor needs a slower mode. The display can decline or delay any request.

#include "app/app.h"
#include "app/thermal_pacing.h"

#include "base/log.h"
#include "platform/display_rate.h"

#include <utility>

namespace gt3r {

namespace {

constexpr double kPollS = 2;
constexpr int kForecastS = 10;
constexpr double kTraceS = 30;

float refresh_hz(SDL_Window* window) {
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    return mode ? mode->refresh_rate : 0;
}

} // namespace

void App::set_thermal_control(bool on) {
    config_.set("video", "thermal", on ? "auto" : "off");
    save_config();
    start_thermal_control();
    apply_frame_limit();
}

void App::start_thermal_control() {
    thermal_race_frame_ = false;
    if (!thermal_allowed_) return;
    auto modes = platform::display_refresh_rates();
    thermal_top_hz_ = render::preferred_refresh_hz(modes, frame_rate_target());
    // A player can turn pacing off and still report a slowdown.
    thermal_monitor_.open();
    if (!thermal_control_setting(config_)) {
        thermal_vote(thermal_top_hz_);
        thermal_.reset();
        LOG_INFO("Thermal governor: off");
        return;
    }
    if (!thermal_) thermal_.emplace();
    // The requested mode can arrive immediately after opening the monitor. Android rate-limits the forecast.
    const double now = double(SDL_GetTicksNS()) / 1e9;
    float headroom = thermal_->headroom();
    if (now >= thermal_poll_s_) {
        headroom = thermal_monitor_.headroom(kForecastS);
        thermal_poll_s_ = now + kPollS;
    }
    const float top = thermal_top_hz_ > 0 ? thermal_top_hz_ : refresh_hz(window_);
    thermal_->reset(thermal_steps(std::move(modes), top, frame_rate_target()));
    std::string steps;
    for (const auto& s : thermal_->ladder()) steps += (steps.empty() ? "" : " | ") + render::describe(s);
    LOG_INFO("Thermal governor: on, steps: %s", steps.c_str());
    thermal_->thermal(now, headroom, thermal_monitor_.status());
    thermal_trace_s_ = now + kTraceS;
}

void App::thermal_vote(float hz) {
    void* surface = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    const bool resumed = thermal_resumed_.exchange(false);
    if (hz == thermal_vote_hz_ && !resumed && surface == thermal_surface_) return;
    platform::prefer_refresh_hz(hz, surface);
    thermal_vote_hz_ = hz;
    thermal_surface_ = surface;
}

double App::thermal_limit(float hz) {
    int vsync = 0;
    SDL_GetRenderVSync(renderer_, &vsync);
    const auto pace = thermal_pacing(*thermal_, thermal_top_hz_, hz, vsync != 0);
    thermal_vote(pace.preferred_hz);
    return pace.limit;
}

std::string App::race_perf_details() {
    if (!thermal_allowed_) return {};
    return race_diagnostics_.finish(gpu_.get(), thermal_monitor_, thermal_ ? &*thermal_ : nullptr);
}

void App::thermal_frame(double now, double frame_ms) {
    const bool race = std::exchange(thermal_race_frame_, false);
    if (hold_thermal_control(*thermal_, now, frame_cap_, unpaced_)) return;
    const float hz = refresh_hz(window_);
    thermal_->frame(now, frame_ms, race && judge_thermal_frames(*thermal_), hz);
    const bool poll = now >= thermal_poll_s_;
    if (poll) {
        thermal_poll_s_ = now + kPollS;
        thermal_->thermal(now, thermal_monitor_.headroom(kForecastS), thermal_monitor_.status());
    }
    render::ThermalGovernor::Change c;
    const bool changed = thermal_->take_change(c);
    if (changed)
        LOG_INFO("Thermal: %s -> %s (%s, headroom %.2f, status %d, %.1f fps shown)", render::describe(thermal_->ladder()[c.from]).c_str(),
                 render::describe(thermal_->ladder()[c.to]).c_str(), c.why.c_str(), double(thermal_->headroom()), thermal_->status(), fps_shown_);
    if (changed || poll || thermal_resumed_.load()) apply_frame_limit();
    if (race && now >= thermal_trace_s_) {
        thermal_trace_s_ = now + kTraceS;
        LOG_INFO("Thermal: headroom %.2f, status %d (%s), %.1f fps target, %.1f fps shown, display at %.1f Hz",
                 double(thermal_->headroom()), thermal_->status(), render::heat_word(thermal_->heat()),
                 rates_.draw > 0 ? rates_.draw : double(hz), fps_shown_, double(hz));
    }
}

} // namespace gt3r
