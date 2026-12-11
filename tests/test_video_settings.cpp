// The display settings in the log (render/video_settings.h).

#include "test_framework.h"

#include "render/video_settings.h"

using namespace gt3r;

TEST(video_settings_described_at_defaults) {
    const IniDocument none;
    CHECK(render::describe_video_settings(none, false) ==
          "fullscreen off, vsync on, limit_60fps off, msaa 4, anisotropy 4, texture_compression off, render_scale auto, dynamic_resolution off, "
          "aspect 16:9, gamma 1.00, car_detail full, generate_mod_lods off, reflections high, showroom_wheels on, sharp_menu_models on, car_reflections on, "
          "car_shadows on, heat_haze off, replay_vignette on, replay_trail on, depth_of_field high, super_sampled_ps2 off, "
          "original_res off, original_filter nearest, gpu auto, gpu_debug off");
    // A phone's or tablet's defaults: always full screen, 2x MSAA, dynamic resolution, GT3's own
    // car models and wheels far off, no depth of field.
    CHECK(render::describe_video_settings(none, true) ==
          "fullscreen on, vsync on, limit_60fps off, msaa 2, anisotropy 4, texture_compression off, render_scale auto, dynamic_resolution on, "
          "aspect 16:9, gamma 1.00, car_detail high, generate_mod_lods off, reflections original, showroom_wheels off, sharp_menu_models on, car_reflections on, "
          "car_shadows on, heat_haze off, replay_vignette on, replay_trail on, depth_of_field off, super_sampled_ps2 off, "
          "original_res off, original_filter nearest, gpu auto, gpu_debug off");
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
                                             "reflections = Original\n"
                                             "showroom_wheels = off\n"
                                             "sharp_menu_models = off\n"
                                             "car_reflections = off\n"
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
                                             "show_fps = on\n"
                                             "dynamic_start = 0.85\n");
    CHECK(render::describe_video_settings(c, false) ==
          "fullscreen on, vsync off, limit_60fps on, msaa 8, anisotropy 16, texture_compression on, render_scale 0.75, dynamic_resolution on, "
          "aspect fill, gamma 1.20, car_detail high, generate_mod_lods on, reflections original, showroom_wheels off, sharp_menu_models off, car_reflections off, "
          "car_shadows off, heat_haze on, replay_vignette off, replay_trail off, depth_of_field standard, super_sampled_ps2 4k, "
          "original_res on, original_filter bilinear, gpu gles, gpu_debug on");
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
