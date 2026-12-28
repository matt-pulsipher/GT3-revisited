// The display settings in the log (render/video_settings.h).

#include "test_framework.h"

#include "render/video_settings.h"

using namespace gt3r;

TEST(video_settings_described_at_defaults) {
    const IniDocument none;
    CHECK(render::describe_video_settings(none, false) ==
          "fullscreen off, vsync on, frame_rate_target unlimited, msaa 4, anisotropy 4, texture_compression off, render_scale auto, dynamic_resolution off, "
          "aspect 16:9, gamma 1.00, car_detail full, generate_mod_lods off, showroom_wheels on, sharp_menu_models on, car_reflections on, car_reflection_method auto, scenery_sort auto, "
          "car_shadows on, heat_haze off, replay_vignette on, replay_trail on, depth_of_field high, super_sampled_ps2 off, "
          "original_res off, original_filter nearest, gpu auto, gpu_debug off, lighting_shading original, tire_spray original, weather_effects auto");
    // A phone's or tablet's defaults: always full screen, 60 fps, 2x MSAA, dynamic resolution, GT3's own
    // car models and wheels far off, no depth of field.
    CHECK(render::describe_video_settings(none, true) ==
          "fullscreen on, vsync on, frame_rate_target 60, msaa 2, anisotropy 4, texture_compression off, render_scale auto, dynamic_resolution on, "
          "aspect 16:9, gamma 1.00, car_detail high, generate_mod_lods off, showroom_wheels off, sharp_menu_models on, car_reflections on, car_reflection_method auto, scenery_sort auto, "
          "car_shadows on, heat_haze off, replay_vignette on, replay_trail on, depth_of_field off, super_sampled_ps2 off, "
          "original_res off, original_filter nearest, gpu auto, gpu_debug off, lighting_shading original, tire_spray original, weather_effects auto");
}

TEST(video_settings_frame_rate_target) {
    using enum render::FrameRateTarget;
    IniDocument c;
    CHECK(render::frame_rate_target_setting(c, true) == Fps60);
    CHECK(render::frame_rate_target_setting(c, false) == Unlimited);
    c.set("video", "limit_60fps", "off");
    CHECK(render::frame_rate_target_setting(c, true) == Unlimited);
    c.set("video", "limit_60fps", "ON");
    CHECK(render::frame_rate_target_setting(c, false) == Fps60);
    for (const auto target : {Fps30, Fps60, Fps90, Fps120, Unlimited}) {
        c.set("video", "frame_rate_target", render::frame_rate_word(target));
        CHECK(render::video_settings_snapshot(c, false).frame_rate_target == target);
        CHECK(render::video_settings_snapshot(c, true).frame_rate_target == target);
    }
    c.set("video", "frame_rate_target", "45");
    CHECK(render::frame_rate_target_setting(c, false) == Unlimited);
    CHECK(render::frame_rate_target_setting(c, true) == Fps60);
}

TEST(frame_rate_limits) {
    using enum render::FrameRateTarget;
    using render::frame_limit_hz;
    for (double hz : {0, 60, 90, 120, 144, 240}) {
        CHECK(frame_limit_hz(Fps30, hz) == 30);
        CHECK(frame_limit_hz(Fps60, hz) == 60);
        CHECK(frame_limit_hz(Unlimited, hz) == 0);
        CHECK(frame_limit_hz(Unlimited, hz, 30) == (hz == 144 ? 28.8 : 30));
    }
    CHECK(frame_limit_hz(Fps60, 119.88) == 59.94);
    CHECK(frame_limit_hz(Fps30, 59.94) == 29.97);
    CHECK(frame_limit_hz(Fps60, 120, 30) == 30);
    CHECK(frame_limit_hz(Fps30, 120, 30) == 30);
}

TEST(frame_rate_update_and_draw_clocks) {
    using enum render::FrameRateTarget;
    using render::frame_rates;
    for (const double hz : {0., 59.94, 60., 90., 120., 144.}) {
        const auto rates = frame_rates(Fps30, hz, 0, false);
        CHECK(rates.update == 2 * rates.draw);
        CHECK(rates.update == frame_rates(Fps60, hz, 0, false).update);
        CHECK(frame_rates(Unlimited, hz, 0, false).update == 0);
        CHECK(frame_rates(Fps30, hz, 0, true).update == rates.draw); // --shot
        const auto film = frame_rates(Fps30, hz, 30, false);
        CHECK(film.update == film.draw);
        render::DrawClock clock;
        int draws = 0;
        for (int i = 0; i < 600; ++i) {
            const auto ns = std::uint64_t(i * 1e9 / rates.update + (i % 2 ? 500000 : 0));
            const auto elapsed = clock.advance(ns, 1 / rates.update, rates);
            CHECK(elapsed.has_value() == (i % 2 == 0));
            if (elapsed && draws++ > 0) CHECK(*elapsed == 1 / rates.draw);
        }
        CHECK(draws == 300);
    }
    const auto hot = frame_rates(Unlimited, 120, 0, false, 40);
    CHECK(hot.draw == 40 && hot.update == 60);
    CHECK(frame_rates(Fps30, 120, 0, false, 45).draw == 30);
    CHECK(frame_rates(Fps60, 120, 30, false, 20).draw == 30);
    // If the device can only update at 30, don't halve the frame rate again.
    render::DrawClock clock;
    const auto rates = frame_rates(Fps30, 60, 0, false);
    for (int i = 0; i < 60; ++i)
        CHECK(clock.advance(i * 1000000000ULL / 30, 1.0 / 30, rates).has_value());
}

TEST(frame_rate_unseen_window) {
    using render::UnseenRun;
    const auto with = [](bool UnseenRun::*field, bool value = true) {
        UnseenRun r;
        r.minimized = true, r.shown_again = false;
        r.*field = value;
        return render::unseen(r);
    };
    CHECK(with(&UnseenRun::minimized));
    CHECK(!with(&UnseenRun::minimized, false)); // on the screen, or only covered
    UnseenRun hidden;
    hidden.hidden = true, hidden.shown_again = false;
    CHECK(render::unseen(hidden));
    CHECK(!render::unseen({}));
    // Every kind of run whose pictures count, or are not the display's to hold, and either sign that the window is back.
    for (bool UnseenRun::*field : {&UnseenRun::shown_again, &UnseenRun::focused, &UnseenRun::mobile, &UnseenRun::windowless, &UnseenRun::scripted,
                                   &UnseenRun::fixed_clock, &UnseenRun::benchmark, &UnseenRun::unpaced, &UnseenRun::device_test, &UnseenRun::headset,
                                   &UnseenRun::film, &UnseenRun::loading})
        CHECK(!with(field));
}

TEST(frame_rate_unseen_rates) {
    using enum render::FrameRateTarget;
    for (const double hz : {0., 30., 59.94, 60., 120., 144.})
        for (const auto target : {Fps30, Fps60, Unlimited, Fps90, Fps120}) {
            const auto seen = render::frame_rates(target, hz, 0, false), away = render::unseen_rates(seen, hz);
            CHECK(away.draw == 10);
            CHECK(away.update == (seen.update > 0 ? seen.update : hz > 0 ? hz : 60)); // the updates as before
            // One picture in every tenth of a second, all of the updates, and a picture at once when the window is back.
            render::DrawClock clock;
            int draws = 0;
            const int updates = int(away.update * 10);
            for (int i = 0; i < updates; ++i) draws += clock.advance(std::uint64_t(i * 1e9 / away.update), 1 / away.update, away).has_value();
            CHECK(draws >= 99 && draws <= 101);
            clock = {};
            CHECK(clock.advance(10'000'000'000ULL, 1 / away.update, seen).has_value());
        }
}

TEST(frame_rate_display_link) {
    for (int hz : {60, 90, 120}) {
        for (int target : {30, 60, 0}) {
            render::FrameDeadline pacer;
            int frames = 0;
            for (int i = 0; i < hz * 10; ++i) {
                const std::uint64_t ns = 1000000000ULL * i / hz + (i % 2 ? 500000 : 0);
                if (pacer.due(ns, target)) ++frames;
            }
            CHECK(frames == (target ? target : hz) * 10);
            CHECK(pacer.due(20000000000ULL, target)); // resume without catching up
            CHECK(pacer.due(20001000000ULL, target) == (target == 0));
        }
    }
}

TEST(video_settings_described_as_read) {
    const IniDocument c = IniDocument::parse("[video]\n"
                                             "fullscreen = ON\n"
                                             "vsync = 0\n"
                                             "limit_60fps = on\n"
                                             "msaa = 8\n"
                                             "anisotropy = 16\n"
                                             "texture_compression = on\n"
                                             "render_scale = 0.75\n"
                                             "dynamic_resolution = on\n"
                                             "aspect = fill\n"
                                             "gamma = 1.2\n"
                                             "car_detail = High\n"
                                             "generate_mod_lods = on\n"
                                             "showroom_wheels = off\n"
                                             "sharp_menu_models = off\n"
                                             "car_reflections = off\n"
                                             "scenery_sort = Off\n"
                                             "car_reflection_method = Triangle\n"
                                             "car_shadows = off\n"
                                             "heat_haze = on\n"
                                             "replay_vignette = off\n"
                                             "replay_trail = off\n"
                                             "depth_of_field = Standard\n"
                                             "super_sampled_ps2 = 4k\n"
                                             "original_res = on\n"
                                             "original_filter = bilinear\n"
                                             "gpu = gles\n"
                                             "gpu_debug = 1\n"
                                             "weather_effects = Reduced\n"
                                             "show_fps = on\n"
                                             "dynamic_start = 0.85\n");
    CHECK(render::describe_video_settings(c, false) ==
          "fullscreen on, vsync off, frame_rate_target 60, msaa 8, anisotropy 16, texture_compression on, render_scale 0.75, dynamic_resolution on, "
          "aspect fill, gamma 1.20, car_detail high, generate_mod_lods on, showroom_wheels off, sharp_menu_models off, car_reflections off, car_reflection_method triangle, scenery_sort off, "
          "car_shadows off, heat_haze on, replay_vignette off, replay_trail off, depth_of_field standard, super_sampled_ps2 4k, "
          "original_res on, original_filter bilinear, gpu gles, gpu_debug on, lighting_shading original, tire_spray original, weather_effects reduced");
    // Values the game reads as another: an unknown depth of field is high, a 3D resolution past
    // the range is clamped, an unknown one is auto; the 3D renderer turned off reads "0".
    const IniDocument odd =
        IniDocument::parse("[video]\ndepth_of_field = ultra\nrender_scale = 9\ngpu = off\n");
    const std::string d = render::describe_video_settings(odd, false);
    CHECK(d.find("depth_of_field high,") != std::string::npos);
    CHECK(d.find("render_scale 4.00,") != std::string::npos);
    CHECK(d.find("gpu 0,") != std::string::npos);
    CHECK(render::describe_video_settings(IniDocument::parse("[video]\nrender_scale = fast\n"), false).find("render_scale auto,") !=
          std::string::npos);
}

TEST(video_settings_snapshot_complete_workload_keys) {
    const render::VideoSettings v = render::video_settings_snapshot(
        IniDocument::parse("[video]\nlighting_shading = full\ntire_spray = volumetric\nrender_scale = 1.25\n"), false);
    CHECK(v.lighting_shading == "full" && v.tire_spray == "volumetric");
    CHECK(!v.render_scale_auto && v.render_scale == 1.25f);
    const render::VideoSettings d = render::video_settings_snapshot(IniDocument{}, false);
    CHECK(d.lighting_shading == "original" && d.tire_spray == "original");
}

TEST(video_settings_display_described) {
    CHECK(render::describe_display(2560, 1440, true, 120, 1.0f, true) ==
          "window 2560x1440 pixels (full screen), 120 Hz, 3D at 100% of it (dynamic)");
    CHECK(render::describe_display(1280, 720, false, 59.94, 0.75f, false) == "window 1280x720 pixels, 60 Hz, 3D at 75% of it");
    CHECK(render::describe_display(800, 600, false, 0, 0, false) == "window 800x600 pixels, refresh rate unknown, 3D none");
}

// [video] car_detail, and the key it replaced (full_car_detail = on drew every car in full detail).
TEST(video_settings_car_detail) {
    using render::CarDetail;
    const auto read = [](const char* text, bool mobile) { return render::car_detail_setting(IniDocument::parse(text), mobile); };
    CHECK(read("", false) == CarDetail::Full && read("", true) == CarDetail::High);
    CHECK(read("[video]\ncar_detail = high\n", true) == CarDetail::High);
    CHECK(read("[video]\nfull_car_detail = on\n", true) == CarDetail::Full);
    CHECK(read("[video]\nfull_car_detail = off\n", false) == CarDetail::Original);
    CHECK(read("[video]\nfull_car_detail = on\ncar_detail = original\n", false) == CarDetail::Original);
    CHECK(read("[video]\ncar_detail = ultra\nfull_car_detail = off\n", false) == CarDetail::Original); // (unknown: the old key)
}

// "auto" is the same as a missing key for the settings the performance benchmark chooses, also over car_detail's older key.
TEST(video_settings_automatic_words) {
    for (const bool mobile : {false, true})
        for (const char* key : {"msaa", "car_detail", "car_reflections", "lighting_shading", "ray_tracing"}) {
            const IniDocument c = IniDocument::parse(std::string("[video]\n") + key + " = Auto\n");
            CHECK(render::describe_video_settings(c, mobile) == render::describe_video_settings(IniDocument{}, mobile));
        }
    CHECK(render::msaa_setting(IniDocument::parse("[video]\nmsaa = auto\n"), true) == 2);
    CHECK(render::msaa_setting(IniDocument::parse("[video]\nmsaa = 1\n"), false) == 1);
    CHECK(render::car_detail_setting(IniDocument::parse("[video]\nfull_car_detail = off\ncar_detail = auto\n"), false) == render::CarDetail::Full);
}

TEST(video_settings_texture_compression) {
    CHECK(!render::texture_compression_setting(IniDocument{}));
    CHECK(render::texture_compression_setting(IniDocument::parse("[video]\ntexture_compression = ON\n")));
    CHECK(!render::texture_compression_setting(IniDocument::parse("[video]\ntexture_compression = off\n")));
}

TEST(video_settings_generate_mod_lods) {
    CHECK(!render::generate_mod_lods_setting(IniDocument{}));
    CHECK(render::generate_mod_lods_setting(IniDocument::parse("[video]\ngenerate_mod_lods = ON\n")));
    CHECK(!render::generate_mod_lods_setting(IniDocument::parse("[video]\ngenerate_mod_lods = off\n")));
}

// [video] car_reflection_method (render/car_reflections.h): per pixel where a computer's GPU has a stencil, else per triangle.
TEST(video_settings_car_reflections) {
    using render::CarReflections;
    using render::ReflectionsNow;
    CHECK(render::car_reflections_setting(IniDocument()) == CarReflections::Automatic);
    CHECK(render::car_reflections_setting(IniDocument::parse("[video]\ncar_reflection_method = PIXEL \n")) == CarReflections::PerPixel);
    CHECK(render::car_reflections_setting(IniDocument::parse("[video]\ncar_reflection_method = triangle\n")) == CarReflections::PerTriangle);
    CHECK(render::car_reflections_setting(IniDocument::parse("[video]\ncar_reflection_method = shiny\n")) == CarReflections::Automatic);
    for (CarReflections r : {CarReflections::Automatic, CarReflections::PerPixel, CarReflections::PerTriangle})
        CHECK(render::parse_car_reflections(render::car_reflections_word(r)) == r);
    // The stencil is asked for on a computer, and on a phone only for per pixel.
    CHECK(render::wants_per_pixel(CarReflections::Automatic, false));
    CHECK(!render::wants_per_pixel(CarReflections::Automatic, true));
    CHECK(render::wants_per_pixel(CarReflections::PerPixel, true));
    CHECK(!render::wants_per_pixel(CarReflections::PerTriangle, false));
    CHECK(!render::per_pixel_reflections(CarReflections::PerPixel, false, false));
    CHECK(render::per_pixel_reflections(CarReflections::Automatic, false, true));
    // What each draws: without a stencil per triangle, or per pixel after a restart where the device has one.
    CHECK(render::reflections_now(CarReflections::PerPixel, false, false, false) == ReflectionsNow::PerTriangle);
    CHECK(render::reflections_now(CarReflections::PerPixel, false, false, true) == ReflectionsNow::PerPixelAfterRestart);
    CHECK(render::reflections_now(CarReflections::Automatic, true, true, true) == ReflectionsNow::PerTriangle);
    CHECK(render::car_reflections_choices(false, true, true)[0] == "Automatic (per pixel)");
    CHECK(render::car_reflections_choices(true, true, true)[0] == "Automatic (per triangle)");
    CHECK(render::car_reflections_choices(false, false, false)[0] == "Automatic (per triangle)");
    CHECK(render::car_reflections_choices(false, false, true)[0] == "Automatic (per pixel after a restart)");
    CHECK(render::car_reflections_note(CarReflections::PerPixel, false, false, false) == "drawn per triangle: this GPU has no stencil");
    CHECK(render::car_reflections_note(CarReflections::PerPixel, false, true, true).empty());
    CHECK(render::car_reflections_note(CarReflections::PerTriangle, false, false, false).empty());
}

TEST(video_settings_scenery_sort) {
    using render::ScenerySort;
    CHECK(render::scenery_sort_setting(IniDocument{}) == ScenerySort::Automatic);
    CHECK(render::scenery_sort_setting(IniDocument::parse("[video]\nscenery_sort = on\n")) == ScenerySort::On);
    CHECK(render::scenery_sort_setting(IniDocument::parse("[video]\nscenery_sort = OFF\n")) == ScenerySort::Off);
    CHECK(render::scenery_sort_setting(IniDocument::parse("[video]\nscenery_sort = sideways\n")) == ScenerySort::Automatic);
    // Automatic: grouped on phones and tablets only; a chosen value on every device.
    CHECK(render::scenery_sort_on(ScenerySort::Automatic, true));
    CHECK(!render::scenery_sort_on(ScenerySort::Automatic, false));
    CHECK(render::scenery_sort_on(ScenerySort::On, false));
    CHECK(!render::scenery_sort_on(ScenerySort::Off, true));
    CHECK(std::string(render::scenery_sort_word(ScenerySort::Automatic)) == "auto");
}
