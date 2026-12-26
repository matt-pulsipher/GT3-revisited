// GT3's use of the thermal governor, independent of the Android window and thermal service.

#include "test_framework.h"

#include "app/thermal_pacing.h"
#include "render/video_settings.h"

using namespace gt3r;
using enum gt3r::render::FrameRateTarget;

TEST(thermal_control_is_separate_from_limit_60fps) {
    IniDocument config;
    CHECK(thermal_control_setting(config));
    CHECK(render::frame_rate_target_setting(config, true) == Fps60);
    config.set("video", "thermal", "off");
    CHECK(!thermal_control_setting(IniDocument::parse(config.serialize())));
    CHECK(render::frame_rate_target_setting(config, true) == Fps60);
    config.set("video", "limit_60fps", "off");
    config.set("video", "thermal", "auto");
    CHECK(thermal_control_setting(IniDocument::parse(config.serialize())));
    CHECK(render::frame_rate_target_setting(config, true) == Unlimited);
}

TEST(thermal_control_skips_measurements_even_when_visible) {
    const auto race = [](const char* n) { return std::string_view(n) == "GT3R_RACE" ? "course=trialmt" : nullptr; };
    CHECK(thermal_control_allowed({}, {}, false));
    CHECK(!thermal_control_allowed({"--headless"}, {}, false));
    CHECK(!thermal_control_allowed({"--screen", "race"}, race, false));
    CHECK(thermal_control_allowed({"--screen", "race", "--visible"}, race, false));
    CHECK(!thermal_control_allowed({"--visible", "--shot", "frame.png"}, {}, false));
    CHECK(!thermal_control_allowed({"--visible", "--benchmark", "race.gt3replay"}, {}, false));
    CHECK(!thermal_control_allowed({"--visible", "--pace", "off", "--device-test", "test.ini"}, race, true));
}

TEST(thermal_control_respects_the_selected_refresh) {
    render::ThermalGovernor g;
    const std::vector<float> rates{120, 90, 60};
    g.reset(thermal_steps(rates, 60, Fps60));
    CHECK(g.ladder().size() == 1);
    g.thermal(0, 0.97f, 3);
    CHECK(g.current().fps == 60);
    CHECK(!thermal_pacing(g, 60, 60, true, true).preferred_hz);
    // Android has stayed at 120 Hz despite the 60 Hz request. Keep the usual every-other-refresh limit.
    g.reset(thermal_steps(rates, 120, Fps60));
    CHECK(g.current().fps == 60 && thermal_pacing(g, 120, 120, true, true).limit == 60);
    CHECK(!thermal_pacing(g, 120, 120, true, true).preferred_hz);
    g.thermal(0, 0.97f, 3);
    CHECK(g.current().fps == 45);
    const auto hot = thermal_pacing(g, 120, 120, true, true);
    CHECK(!hot.preferred_hz && hot.limit == 40); // leave the 60 Hz request in place even when hot
    CHECK(thermal_steps({}, 144, Fps60).front().fps == 60);
    CHECK(thermal_steps(rates, 120, Fps30).front().fps == 30);
    CHECK(thermal_steps({}, 0, Unlimited).front().fps == 60);
    CHECK(thermal_steps({60}, 120, Unlimited).front().fps == 120);
}

TEST(thermal_control_paces_the_actual_mode_and_restores_the_player_request) {
    render::ThermalGovernor g;
    g.reset(thermal_steps({120, 90, 60}, 120, Unlimited));
    CHECK(!thermal_pacing(g, 120, 120, false, true).preferred_hz);
    g.thermal(0, 0.83f, 2);
    const auto pending = thermal_pacing(g, 120, 120, false, true);
    CHECK(pending.preferred_hz == 90 && pending.limit == 60);
    CHECK(thermal_pacing(g, 120, 90, false, true).limit == 0);
    CHECK(thermal_pacing(g, 120, 90, false, false).limit == 90);
    CHECK(thermal_pacing(g, 120, 60, false, false).preferred_hz == 0);
    g.thermal(2, 0.4f, 0);
    g.thermal(22, 0.4f, 0);
    CHECK(g.current().fps == 120);
    CHECK(!thermal_pacing(g, 120, 90, false, true).preferred_hz);
    g.thermal(24, 0.97f, 3);
    g.thermal(28, 0.97f, 3);
    CHECK(thermal_pacing(g, 120, 120, false, true).limit == 40);
    CHECK(thermal_pacing(g, 120, 90, false, true).limit == 45);
}

TEST(thermal_control_does_not_request_fastest_on_a_second_step_down) {
    render::ThermalGovernor g;
    g.reset(thermal_steps({120, 90, 60}, 120, Unlimited));
    g.thermal(0, 0.83f, 2);
    CHECK(thermal_pacing(g, 120, 120, false, true).preferred_hz == 90);
    g.thermal(20, 0.83f, 2);
    CHECK(g.current().fps == 60);
    const auto warm = thermal_pacing(g, 120, 90, false, true);
    CHECK(warm.preferred_hz == 0 && warm.limit == 45);
    CHECK(thermal_pacing(g, 120, 60, false, true).limit == 0);
}

TEST(thermal_control_ignores_film_replays_and_video_export) {
    render::ThermalGovernor g;
    g.reset(thermal_steps({120, 90, 60}, 120, Unlimited));
    double now = 0;
    auto frame = [&](double cap, bool exporting) {
        now += 1.0 / 30;
        if (!hold_thermal_control(g, now, cap, exporting)) g.frame(now, 1000.0 / 30, true, 120);
    };
    for (int i = 0; i < 60; ++i) frame(0, false); // partial sample before Film
    for (int i = 0; i < 450; ++i) frame(30, false);
    for (int i = 0; i < 450; ++i) frame(0, true);
    for (int i = 0; i < 120; ++i) frame(0, false); // settling, then a fresh sample
    CHECK(g.current().fps == 120);
    for (int i = 0; i < 100; ++i) frame(0, false);
    CHECK(g.current().fps == 45); // the same pace in a live race really is slow
}
