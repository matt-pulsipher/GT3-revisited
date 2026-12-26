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
    if (thermal_vote_hz_) thermal_vote(std::nullopt);
    // A player can turn pacing off and still report a slowdown.
    if (thermal_allowed_) thermal_monitor_.open();
    if (!thermal_allowed_ || !thermal_control_setting(config_)) {
        thermal_.reset();
        LOG_INFO("Thermal governor: off");
        return;
    }
    if (!thermal_) thermal_.emplace();
    reset_thermal_steps(refresh_hz(window_));
}

void App::reset_thermal_steps(float hz) {
    // The requested mode can arrive immediately after opening the monitor. Android rate-limits the forecast.
    const double now = double(SDL_GetTicksNS()) / 1e9;
    float headroom = thermal_->headroom();
    if (now >= thermal_poll_s_) {
        headroom = thermal_monitor_.headroom(kForecastS);
        thermal_poll_s_ = now + kPollS;
    }
    thermal_top_hz_ = hz;
    thermal_->reset(thermal_steps(platform::display_refresh_rates(), hz, frame_rate_target()));
    std::string steps;
    for (const auto& s : thermal_->ladder()) steps += (steps.empty() ? "" : " | ") + render::describe(s);
    LOG_INFO("Thermal governor: on, steps: %s", steps.c_str());
    thermal_->thermal(now, headroom, thermal_monitor_.status());
    thermal_trace_s_ = now + kTraceS;
}

void App::thermal_vote(std::optional<float> hz) {
    void* surface = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    const bool resumed = thermal_resumed_.exchange(false);
    if (hz == thermal_vote_hz_ && (!hz || (!resumed && surface == thermal_surface_))) return;
    if (hz || thermal_vote_hz_.value_or(0) > 0) platform::prefer_refresh_hz(hz.value_or(0), surface);
    if (!hz) platform::prefer_refresh_rate(frame_rate_target() != render::FrameRateTarget::Unlimited);
    thermal_vote_hz_ = hz;
    thermal_surface_ = surface;
}

double App::thermal_limit(float hz) {
    // The mode requested by a fixed frame rate can arrive well after startup. Keep the original ladder when it is
    // the governor that asked for a change, so cooling down can take it back to the player's rate.
    const bool limit = frame_rate_target() != render::FrameRateTarget::Unlimited;
    const bool selected_60 = limit && std::abs(hz - 60) <= 1 && thermal_top_hz_ > 61;
    if (selected_60 || (thermal_->step() == 0 && hz > 1 && hz > thermal_top_hz_ + 0.5f))
        reset_thermal_steps(hz);
    int vsync = 0;
    SDL_GetRenderVSync(renderer_, &vsync);
    const ThermalPacing pace = thermal_pacing(*thermal_, thermal_top_hz_, hz, limit, vsync != 0);
    thermal_vote(pace.preferred_hz);
    return limit && thermal_->step() == 0 ? 0 : pace.limit;
}

std::string App::race_perf_details() {
    if (!thermal_allowed_) return {};
    return race_diagnostics_.finish(gpu_.get(), thermal_monitor_, thermal_ ? &*thermal_ : nullptr);
}

void App::thermal_frame(double now, double frame_ms) {
    const bool race = std::exchange(thermal_race_frame_, false);
    if (hold_thermal_control(*thermal_, now, frame_cap_, unpaced_)) return;
    const float hz = refresh_hz(window_);
    thermal_->frame(now, frame_ms, race, hz);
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
                 double(render::thermal_paced_rate(thermal_->current().fps, hz)), fps_shown_, double(hz));
    }
}

} // namespace gt3r
