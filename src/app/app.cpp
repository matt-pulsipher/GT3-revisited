#include "app/app.h"

#include "app/achievements_ui.h"
#include "game/gt3_achievements.h"
#include "app/shot_frames.h"
#include "net/join_link.h"
#include "base/hitch.h"
#include "base/profiler.h"
#include "app/button_prompts.h"
#include "app/device_test_plan.h"
#include "app/online_lobby.h"
#include "app/screen_registry.h"
#include "app/thermal_pacing.h"
#include "base/app_identity.h"
#include "app/presence.h"
#include "app/updates.h"
#include "app/screen_race.h"

#include "base/flight_recorder.h"
#include "base/frame_clock.h"
#include "base/log.h"
#include "base/log_file.h"
#include "base/screen_stack.h"
#include "platform/crash_handlers.h"
#include "disc/region.h"
#include "gt3r_version.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "formats/texture_pack.h"
#include "game/gt_mode.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"
#include "game/save_folder.h"
#include "menu/flow/game_hooks.h"
#include "platform/document_tree.h"
#include "platform/file_window.h"
#include "platform/aspect.h"
#include "platform/ios_files.h"
#include "platform/launcher.h"
#include "platform/music_folder.h"
#include "platform/recent_discs.h"
#include "platform/render_scale.h"
#include "platform/mac_layer.h"
#include "platform/windowless.h"
#include "race/cinema_scene.h"
#include "race/course_ahead.h"
#include "race/custom_paints.h"
#include "race/exact_setup.h"
#include "race/replay_library.h"
#include "render/mod_shader_source.h"
#include "render/video_settings.h"

#include "vfs/mod_archive.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <optional>

namespace gt3r {

#ifdef GT3R_WINDOW_ICON
namespace icon_data {
extern const unsigned char kWindowIcon[]; // packaging/icon_256.png (cmake/Packaging.cmake)
extern const std::size_t kWindowIcon_size;
} // namespace icon_data
#endif

namespace {

// The window's icon where the system takes none from the package (Linux: an extracted archive registers no
// .desktop file). Windows, macOS and the phones show the package's icon.
void set_window_icon(SDL_Window* window) {
#ifdef GT3R_WINDOW_ICON
    try {
        PngImage png = decode_png(ByteSpan(icon_data::kWindowIcon, icon_data::kWindowIcon_size), 1024);
        SDL_Surface* s = SDL_CreateSurfaceFrom(int(png.width), int(png.height), SDL_PIXELFORMAT_RGBA32, png.rgba.data(),
                                               int(png.width * 4));
        if (!s || !SDL_SetWindowIcon(window, s)) LOG_WARN("Window icon: %s", SDL_GetError());
        SDL_DestroySurface(s);
    } catch (const std::exception& e) {
        LOG_WARN("Window icon: %s", e.what());
    }
#else
    (void)window;
#endif
}

#if !defined(SDL_PLATFORM_ANDROID)
const SDL_DialogFileFilter kDiscFilters[] = {
    {"PS2 disc images", "iso;chd"},
    {"All files", "*"},
};
#endif

// Saved disc paths must survive launches from a different working directory
// (e.g. the app icon), so a relative path is made absolute. URIs such as
// Android's content:// are kept as they are.
std::string absolute_disc_path(const std::string& path) {
    if (path.empty() || path.find("://") != std::string::npos) return path;
    std::error_code ec;
    std::filesystem::path p(std::u8string(path.begin(), path.end())); // UTF-8 on every platform
    if (p.is_absolute()) return path;
    std::filesystem::path abs = std::filesystem::absolute(p, ec);
    if (ec) return path;
    const std::u8string out = abs.lexically_normal().u8string();
    return std::string(out.begin(), out.end());
}


} // namespace

bool App::init(int argc, char** argv) {
    SDL_SetAppMetadata("GT3 Revisited", GT3R_VERSION, "org.gt3revisited.gt3r");
    // The log file first, so it holds everything after it (gt3r.log; base/log_file.h).
    {
        // The device test's copy keeps its own log (the game's stays as it is).
        for (int i = 1; i < argc; ++i)
            if (std::string_view(argv[i]) == "--device-test") set_app_identity({"", "", app_identity().file_stem + "-device-test"});
        const std::string dir = game::user_data_dir();
        SDL_CreateDirectory(dir.c_str());
        log_file::open(dir);
    }
    flight_recorder::record("app", "init %s", GT3R_VERSION);
    if (const char* c = SDL_getenv("GT3R_CRASH_TEST")) platform::crash_test(c); // platform/crash_handlers.h
    // gt3r [disc.iso] [--browse <path in GT3.VOL>] [--screen <name>] [--shot <out.png>]
    // Platforms without a command line (Android) can put one argument per line
    // in <user data>/args.txt. --env NAME=value sets the testing variables where there are none.
    std::vector<std::string> args(argv + 1, argv + argc);
    bool device_test_copy = false; // (its arguments are its own: not args.txt's)
    for (int i = 1; i < argc; ++i) device_test_copy = device_test_copy || std::string_view(argv[i]) == "--device-test";
    if (auto extra = device_test_copy ? std::nullopt : read_host_file(game::user_data_dir() + "args.txt")) {
        std::string_view text(reinterpret_cast<const char*>(extra->data()), extra->size());
        for (std::string_view line : split(text, '\n'))
            if (!trim(line).empty()) args.emplace_back(trim(line));
    }
    std::optional<BenchmarkSession::Config> benchmark_config;
    try {
        benchmark_config = BenchmarkSession::parse(args);
    } catch (const std::exception& e) {
        LOG_ERROR("%s", e.what());
        return false;
    }
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--shot" || args[i] == "--benchmark") frame_clock::set_fixed(); // frame N: the same picture on every run
        if (args[i] != "--env") continue;
        const std::string& kv = args[++i];
        size_t eq = kv.find('=');
        if (eq != std::string::npos && eq > 0)
            SDL_SetEnvironmentVariable(SDL_GetEnvironment(), kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str(), true);
    }
    const bool device_test = device_test_args(args); // (app/device_test.cpp)
    {
        Profiler& prof = global_profiler();
        prof.bind_current_thread();
        if (const char* e = SDL_getenv("GT3R_PROFILE"); e && *e && std::strcmp(e, "0") != 0) {
            prof.set_enabled(true);
            profile_report_on_exit_ = true;
        }
    }
    // Scripted runs without a window (platform/windowless.h; desktop, not VR): decided before SDL starts.
#if !GT3R_XR
    windowless_ = !platform::is_mobile() && platform::windowless_run(args, [](const char* n) { return SDL_getenv(n); });
#endif
    scripted_ = platform::scripted_run(args, [](const char* n) { return SDL_getenv(n); }) || std::find(args.begin(), args.end(), "--browse") != args.end();
    platform::set_windowless(windowless_);
    if (windowless_) {
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");       // macOS: never made the active app
        platform::run_without_dock_icon();                   // macOS: no Dock icon or menu bar
        SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");  // no keep-the-display-awake assertion
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");         // silent (SDL_AUDIO_DRIVER in the environment wins)
        LOG_INFO("Windowless run (--visible shows the window)");
    }
    if (device_test) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy"); // the benchmark's copy is silent (a phone's too)
    // (and shown without a Dock icon of its own, never asking to reopen windows after a copy that crashed)
    if (device_test && !windowless_) platform::run_without_dock_icon();
#if GT3R_XR
    // In a headset the window doesn't have keyboard focus (on the Quest it is invisible, on a PC
    // the headset's software may take it), and SDL drops joystick input without it: the
    // controllers' virtual gamepad, pads and wheels alike.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // Nor does Android's screen keyboard open over an immersive app: text is typed on the game's
    // own (app/text_keyboard.h), so SDL doesn't ask for it.
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");
#endif
    // iOS: the audio session games have (the system's default for apps): silent with the Ring /
    // Silent switch, and other apps' music paused while the game plays. SDL's own default there
    // (Playback, mixed with others) played on with the switch on silent.
    SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "AVAudioSessionCategorySoloAmbient");
#ifdef SDL_PLATFORM_ANDROID
    // Logitech wheels' force feedback (G29 in PS3 mode, G27, G25, Driving Force GT): Android plays none
    // for them, so SDL's Logitech driver talks to the wheel over USB itself. SDL leaves its USB drivers
    // off on Android, where opening one asks the player for permission; this one alone is on. Refused,
    // the wheel steers as before, without force feedback.
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_LG4FF, "1");
#endif
#ifdef SDL_PLATFORM_WINDOWS
    // Xbox pads through SDL's RAWINPUT driver, for their impulse triggers, unless [input] xbox_driver = xinput:
    // SDL takes it as it starts its joysticks, so it is read from the config here.
    {
        const std::optional<IniDocument> cfg = IniDocument::load(game::user_data_dir() + "config.ini");
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, InputManager::xbox_rawinput(cfg ? *cfg : IniDocument{}) ? "1" : "0");
    }
#endif
    // Windowless: no gamepads, joysticks or sensors opened (the player's own stay theirs).
    const bool benchmark_input_locked = benchmark::benchmark_requested(args);
    const SDL_InitFlags input_flags = windowless_ || benchmark_input_locked ? 0 : SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK | SDL_INIT_SENSOR;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | input_flags)) {
        LOG_ERROR("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    if (windowless_ || benchmark_input_locked) SDL_SetEventFilter(on_event_filter, this); // keys, mouse, touch, pads, focus: not ours
    else if (device_test) SDL_SetEventFilter(on_device_test_event, this); // (app/device_test.cpp)
    if (benchmark_config) {
        benchmark_ = std::make_unique<BenchmarkSession>(std::move(*benchmark_config));
        benchmark_->note_input_lock(input_flags == 0, windowless_ || benchmark_input_locked);
    }

    // Portable mode: a portable.ini next to the executable (on macOS, next to gt3r.app) keeps
    // all user data beside it (handy for USB sticks); otherwise use the OS location
    // (GT3R_DATA_DIR, then a launcher's RECOMPLAUNCHER_DATA, override both; game::user_data_dir,
    // shared with the saves).
    data_dir_ = game::user_data_dir();
    SDL_CreateDirectory(data_dir_.c_str());
    achievements.start(data_dir_, !scripted_ && !windowless_ && !device_test && !benchmark_);
    SDL_CreateDirectory(mods_dir().c_str());
    delete_removed_mods(mods_dir()); // (what a game closed meanwhile left)
    config_path_ = data_dir_ + "config.ini";
    if (auto cfg = IniDocument::load(config_path_)) config_ = std::move(*cfg);
    const bool tuning = device_test && device_mode_ == render::device_test::Mode::Recommend;
    if (tuning) {
        const char* dyn = SDL_getenv("GT3R_DEVICE_TEST_DYNAMIC");
        prepare_recommendations(config_, !dyn || std::string_view(dyn) != "0");
    }
    // iOS: the remembered disc images, music folder and save folder readable again (another
    // install's folder, picked ones).
    bool restored = platform::restore_disc_access(config_, data_dir_);
    restored = platform::restore_folder_access(config_, "music", "folder", data_dir_) || restored;
    restored = platform::restore_folder_access(config_, "saves", "folder", data_dir_) || restored;
    if (restored && !benchmark_ && !config_.save(config_path_)) LOG_WARN("Could not save %s", config_path_.c_str());
    if (benchmark_ && benchmark_->config().settings_profile == benchmark::SettingsProfile::Canonical)
        benchmark::apply_canonical_profile(config_, benchmark_->config().music_mode);
    if (benchmark_) {
        // Explicit renderer selection/dimensions remain deliberate benchmark axes in either profile.
        if (benchmark_->config().msaa_override) config_.set("video", "msaa", benchmark_->config().msaa);
        if (benchmark_->config().render_scale_override) config_.set("video", "render_scale", benchmark_->config().render_scale);
        if (!benchmark_->config().renderer_override.empty()) config_.set("video", "gpu", benchmark_->config().renderer_override);
    }
    LOG_INFO("User data: %s", data_dir_.c_str());
    game::set_save_folder(config_.get("saves", "folder").value_or(""));
    if (save_folder_chosen()) {
        LOG_INFO("Save folder: %s", save_folder().c_str());
        if (!save_folder_reachable()) LOG_WARN("The save folder cannot be reached: %s", save_folder().c_str());
    }
    set_speed_unit(parse_speed_unit(config_.get("race", "units").value_or(""))); // menus and races
    game::set_new_car_aids({game::parse_new_car_aid_off(config_.get("game", "new_car_asm").value_or("")),
                            game::parse_new_car_aid_off(config_.get("game", "new_car_tcs").value_or(""))});
    game::set_expert_mode(game::parse_expert_mode(config_.get("game", "expert_mode").value_or(""))); // ours

    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight"); // mobile: racing is landscape
    // macOS: the menu bar (and the title bar's green button) appears at the top of the screen in
    // fullscreen as in other apps; SDL's "auto" hides it when the app went fullscreen itself (our
    // [video] fullscreen = on at start), leaving no way out but F11.
    SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY, "1");
    SDL_WindowFlags win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    win_flags |= SDL_WINDOW_FULLSCREEN; // immersive: hide system bars
#endif
#if !defined(SDL_PLATFORM_ANDROID) && !defined(SDL_PLATFORM_IOS)
    // [video] fullscreen = on | off (desktop; F11 and the Settings screen change it)
    if (to_lower(config_.get("video", "fullscreen").value_or("off")) == "on") win_flags |= SDL_WINDOW_FULLSCREEN;
#endif
    // GT3R_PHONE=1 (desktop testing): a window shaped like a 2340x1080 phone
    // with a display cutout on the left and rounded corners, phone-sized UI.
    if (const char* p = SDL_getenv("GT3R_PHONE"); p && *p == '1' && !platform::is_mobile()) {
        phone_sim_ = true;
        win_flags &= ~SDL_WINDOW_FULLSCREEN;
    }
    touch_ui_ = platform::is_mobile() || phone_sim_;
    // Windowless: never shown, never focused, never fullscreen (the picture is the same size as a window's).
    if (windowless_) win_flags = (win_flags & ~SDL_WINDOW_FULLSCREEN) | SDL_WINDOW_HIDDEN | SDL_WINDOW_NOT_FOCUSABLE;
    // The device test's copy on a computer: a window over the game's, its size (device_test_setup).
    else if (device_test && !platform::is_mobile()) win_flags &= ~SDL_WINDOW_FULLSCREEN;
    window_ = SDL_CreateWindow("GT3 Revisited", phone_sim_ ? 1170 : 1280, phone_sim_ ? 540 : 720, win_flags);
    if (!window_) {
        LOG_ERROR("Window creation failed: %s", SDL_GetError());
        return false;
    }
    set_window_icon(window_);
    if (phone_sim_) { // half the phone's 2340x1080 pixels (fits on laptop screens), whatever the density
        float d = SDL_GetWindowPixelDensity(window_);
        if (d > 0.1f) SDL_SetWindowSize(window_, int(std::lround(1170 / d)), int(std::lround(540 / d)));
    }
    // Preferred: an SDL_GPU device shared by the 3D renderer and the 2D UI
    // renderer, or where SDL_GPU cannot drive the GPU, the OpenGL ES one
    // (render/gpu_gles.h). Fallback: a plain SDL_Renderer (native Metal/D3D/
    // Vulkan/GLES backend) and no 3D. [video] gpu = auto | gles (OpenGL ES
    // first, --gles) | gles_driver (Windows: the same with the driver's OpenGL
    // ES, not ANGLE, --gles-driver) | 0 (the fallback, --no-gpu).
    render::GpuOptions gpu_opts;
    const std::string gpu_cfg = to_lower(config_.get("video", "gpu").value_or("auto"));
    bool use_gpu = gpu_cfg != "0" && gpu_cfg != "off";
    gpu_opts.gles = gpu_cfg == "gles" || gpu_cfg == "gles_driver";
    gpu_opts.angle = gpu_cfg != "gles_driver";
    gpu_opts.msaa = render::msaa_setting(config_, platform::is_mobile());
    if (auto v = config_.get("video", "anisotropy")) gpu_opts.anisotropy = std::atoi(v->c_str());
    gpu_opts.texture_compression = texture_compression();
    gpu_opts.scenery_sort = render::scenery_sort_on(scenery_sort(), platform::is_mobile());
    gpu_opts.stencil = render::wants_per_pixel(car_reflections(), platform::is_mobile()); // (the cars' reflections per pixel)
    if (auto v = config_.get("video", "vsync")) gpu_opts.vsync = *v != "0";
    if (windowless_) gpu_opts.vsync = false; // nothing presented: --pace paces the frames
    if (device_test) gpu_opts.vsync = false;
    if (auto v = config_.get("video", "gpu_debug")) gpu_opts.debug = *v == "1";
    // Caches under a launcher go in <data>/cache, which its save copies leave out (platform/launcher.h).
    const std::string cache = platform::cache_dir(data_dir_);
    if (cache != data_dir_) SDL_CreateDirectory(cache.c_str());
    gpu_opts.pipeline_cache = cache + "vulkan_pipelines.cache";
    show_fps_ = to_lower(config_.get("video", "show_fps").value_or("off")) == "on";
    gamma_ = render::parse_gamma(config_.get("video", "gamma").value_or(""));
    // [video] render_scale = auto | 0.5..4.0 (auto: native on desktop, capped on mobile)
    std::optional<float> render_scale = platform::parse_render_scale(config_.get("video", "render_scale").value_or("auto"));
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--no-gpu") use_gpu = false;
        else if (a == "--gles") gpu_opts.gles = true, gpu_opts.angle = true;
        else if (a == "--gles-driver") gpu_opts.gles = true, gpu_opts.angle = false;
        else if (a == "--msaa" && i + 1 < argc) gpu_opts.msaa = std::atoi(argv[++i]);
        else if (a == "--render-scale" && i + 1 < argc)
            render_scale = platform::parse_render_scale(argv[++i]), render_scale_arg_ = true;
    }
    int win_pw = 0, win_ph = 0;
    SDL_GetWindowSizeInPixels(window_, &win_pw, &win_ph);
    gpu_opts.render_scale = render_scale ? *render_scale
                                         : platform::auto_render_scale(win_pw, win_ph, platform::is_mobile());
    configured_scale_ = gpu_opts.render_scale;
    scale_auto_ = !render_scale;
#if GT3R_XR
    // A headset when there is one ([vr] enabled = off or --no-vr: the window, as on a phone).
    gpu_opts.xr = to_lower(config_.get("vr", "enabled").value_or("on")) != "off";
    gpu_opts.xr_runtime = to_lower(config_.get("vr", "runtime").value_or("auto"));
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--no-vr") gpu_opts.xr = false;
#endif
    if (use_gpu) gpu_ = render::GpuContext::create(window_, gpu_opts);
#if GT3R_XR
    if (gpu_ && gpu_->xr()) {
        xr_ = xr::Session::create(gpu_->device(), gpu_->renderer2d(), gpu_->xr_request(), xr::Settings::load(config_));
        if (xr_) {
            gpu_->set_render_scale(1.0f); // eyes are sized by [vr] resolution; the canvas is small
            if (!platform::is_mobile()) xr_->mirror_to(window_);
        } else { // a headset runtime but no working session: the window after all
            LOG_WARN("VR: session setup failed; using the window");
            gpu_.reset();
            gpu_opts.xr = false;
            gpu_ = render::GpuContext::create(window_, gpu_opts);
        }
    }
    if (xr_) touch_ui_ = false;
#endif
    if (gpu_) {
        renderer_ = gpu_->renderer2d();
        // The device test's result for this GPU (app/device_test.cpp): its MSAA where the player chose none, before any
        // pipeline is built.
        device_text_ = gpu_->device_text();
        if (!tuning) {
            load_device_result();
            if (const auto v = device_value("msaa")) gpu_->set_msaa(std::atoi(v->c_str()));
        }
        // ~65 ms each on Mali, up to ~190 ms on a desktop driver without its shader cache: not mid-race
        gpu_->warm_pipelines();
        gpu_->wait_for_ray_tracing(frame_clock::fixed() || device_testing()); // (--shot, --benchmark, the device test)
        prepare_rendering_passes();
        // macOS switches a fullscreen window between direct-to-display and composited now and
        // then, and each switch stalls presentation for up to half a second (measured: 0 frames
        // over 40 ms per minute composited vs up to 13 direct). GT3R_DIRECT=1 for comparisons.
        if (!SDL_getenv("GT3R_DIRECT") && !windowless_) platform::keep_composited(window_);
    } else {
        if (use_gpu) LOG_WARN("3D rendering unavailable; continuing with the 2D renderer only");
        renderer_ = SDL_CreateRenderer(window_, nullptr); // nullptr: platform's native backend
        if (!renderer_) {
            LOG_ERROR("Renderer creation failed: %s", SDL_GetError());
            return false;
        }
        SDL_SetRenderVSync(renderer_, gpu_opts.vsync ? 1 : 0);
    }
    layout_ui(false);
    LOG_INFO("Renderer: %s", SDL_GetRendererName(renderer_));
#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
    thermal_allowed_ = thermal_control_allowed(args, [](const char* n) { return SDL_getenv(n); }, device_test);
    start_thermal_control();
#endif
    apply_frame_limit();
    if (windowless_) apply_pace(args);
    ui_ = std::make_unique<Ui>(renderer_);

    input_ = std::make_unique<InputManager>();
    input_->load(config_);
    touch_.load(config_);
    SDL_CreateDirectory(default_music_dir().c_str());
    music_.set_playlist_file(data_dir_ + "music_playlist.txt");
    music_.set_song_list_file(data_dir_ + "music_songs.txt");
    if (benchmark_) music_.set_persistent_writes(false);
    if (!benchmark_ || benchmark_->config().music_mode == benchmark::MusicMode::Inherit) follow_music_folder(false);
    audio_ = std::make_unique<AudioEngine>(config_.get("audio", "device").value_or(""));
    if (auto vol = config_.get("audio", "music_volume")) audio_->set_music_volume(std::strtof(vol->c_str(), nullptr));
    if (auto vol = config_.get("audio", "sfx_volume")) audio_->set_sfx_volume(std::strtof(vol->c_str(), nullptr));
    if (auto v = config_.get("audio", "surround_cue")) audio_->voices().set_surround_cue(*v == "on");
    if (auto v = config_.get("audio", "interpolation"))
        audio_->voices().set_interpolation(*v == "sinc"    ? VoiceMixer::Interpolation::Sinc
                                           : *v == "cubic" ? VoiceMixer::Interpolation::Cubic
                                                           : VoiceMixer::Interpolation::Gaussian);
    if (auto v = config_.get("audio", "voices")) audio_->voices().set_voice_limit(std::atoi(v->c_str()));
    dialog_mutex_ = SDL_CreateMutex();

    // Canonical mode pins the scale itself. In inherit mode a dynamic scale is allowed to run
    // honestly; if it changes during playback the observed benchmark evidence makes the result invalid.
    if (benchmark_ && benchmark_->config().settings_profile == benchmark::SettingsProfile::Canonical) hold_render_scale(true);

    std::string disc_path, browse, screen;
    bool hub = to_lower(config_.get("app", "start").value_or("")) == "hub";
    LaunchSession online;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        bool has_value = i + 1 < args.size();
        if (read_launch_session(args, i, online)) continue;
        if (a == "--browse" && has_value) browse = args[++i];
        else if (a == "--shot" && has_value) auto_shot_path_ = args[++i];
        else if (a == "--screen" && has_value) screen = args[++i];
        else if ((a == "--msaa" || a == "--render-scale" || a == "--env" || a == "--pace" || a == "--device-test" ||
                  a == "--device-test-size" || a == "--device-test-at" ||
                  a == "--benchmark" || a == "--benchmark-out" || a == "--benchmark-warmup" || a == "--benchmark-timeout" ||
                  a == "--benchmark-settings" || a == "--benchmark-music") &&
                 has_value)
            ++i;
        else if (a == "--hub") hub = true;
        else if (!a.empty() && a[0] != '-') disc_path = a;
    }
    if (const char* frames = SDL_getenv("GT3R_SHOT_FRAMES"); frames && !auto_shot_path_.empty()) {
        shot_frames_ = parse_shot_frames(frames);
        if (shot_frames_.empty()) {
            LOG_ERROR("GT3R_SHOT_FRAMES needs increasing positive frame numbers separated by commas");
            return false;
        }
    }
#if defined(SDL_PLATFORM_ANDROID)
    // Files may have returned to a fresh process. Its answer takes priority over the remembered disc.
    if (disc_path.empty() && !device_test) disc_picker_.take(disc_path, last_error_);
#endif
    if (!disc_path.empty()) last_error_ = open_disc(disc_path);
    else open_saved_disc(config_.get("game", "disc").value_or(""));
    // The game's own file browser, where the system's file window cannot be used (platform/file_window.h): first in a headset,
    // which shows only the game's pages.
    platform::set_game_file_browser([this](platform::FileWindowRequest request, platform::FileWindowAnswer answer) {
        push(make_file_browser_screen(std::move(request), std::move(answer)));
    });
#if GT3R_XR
    platform::set_game_file_browser_first(xr_ != nullptr);
#endif
    memory_log_.startup(SDL_GetTicksNS());
    if (device_test) { // the test's copy: its scene only
        if (disc_) device_test_setup();
        else LOG_WARN("Device test: no disc"), quit_ = true;
        reset_dynamic_scale();
        dyn_on_ = false; // the runner moves the scale only in the passes, never between two settings being compared
        last_ticks_ = SDL_GetTicksNS();
        return true;
    }
    push(disc_ ? make_hub_screen() : make_setup_screen());
    // --host / --join <code>: Online battle over the title menu, the session opened there (app/online_lobby.h).
    const bool launch_online = disc_ && online.kind != LaunchSession::Kind::None && browse.empty() && screen.empty() && !benchmark_;
    if (launch_online) request_launch_session(online);
    // Normal start is the game itself (opening movie, then the title menu);
    // the home menu sits underneath (backing out of the title menu shows it).
    // --hub or [app] start = hub opens Developer tools instead.
    if (launch_online) {
        push_game_start(false);
        for (const ScreenEntry& entry : screen_registry())
            if (std::string_view(entry.id) == "online") push(entry.factory());
    } else if (disc_ && hub && browse.empty() && screen.empty() && !benchmark_) push(make_developer_screen());
    else if (disc_ && browse.empty() && screen.empty() && !benchmark_) push_game_start();
    if (disc_ && !browse.empty()) push(make_browser_screen(browse));
    if (!screen.empty())
        for (const ScreenEntry& entry : screen_registry())
            if (screen == entry.id && (disc_ || !entry.needs_disc)) push(entry.factory());
    if (benchmark_ && disc_) {
        menu::flow::GameRequest rq;
        rq.kind = menu::flow::GameRequest::Kind::StartRace;
        rq.mode = "theater_replay";
        rq.replay_file = benchmark_->config().replay_path;
        push(make_benchmark_race_screen(rq, benchmark_.get()));
    } else if (benchmark_) {
        benchmark_->fail("benchmark needs a disc image");
        quit_ = true;
    }
    // The Discord status (app/presence.h; [discord] status): --shot and windowless runs leave Discord alone
    // unless GT3R_DISCORD=1.
    const bool scripted = !auto_shot_path_.empty() || windowless_;
    const char* dc = SDL_getenv("GT3R_DISCORD");
    discord_status().startup(*this, !scripted || (dc && *dc == '1'));
    // The update check (README "Online"; [online] update_check): in the background, never waited for.
    // --shot and windowless runs use only the cached answer (no traffic to a live server) unless
    // GT3R_UPDATE_CHECK=1. Under a launcher that installs updates (RECOMPLAUNCHER=1) it runs the same, and
    // only an update online play needs is shown.
    const char* uc = SDL_getenv("GT3R_UPDATE_CHECK");
    updates().startup(*this, !scripted || (uc && *uc == '1'));
    reset_dynamic_scale();
    log_display();
    // GT3R_DEVICE_TEST=1 (testing): the device test starts with the game, as Settings' button starts it.
    if (const char* t = SDL_getenv("GT3R_DEVICE_TEST"); t && *t == '1') start_device_test();
    last_ticks_ = SDL_GetTicksNS();
    return true;
}

void App::push_game_start(bool movie) {
    const bool ask = vfs_ && vfs_->region().languages().size() > 1 && !language_chosen();
    for (const ScreenEntry& entry : screen_registry())
        if (std::string_view(entry.id) == (ask ? "language" : movie ? "boot" : "gt3menu")) {
            push(entry.factory());
            return;
        }
}

void App::open_saved_disc(const std::string& saved) {
    if (saved.empty()) return;
    // Old configs may hold a path relative to wherever gt3r was started:
    // try the working directory, then the executable's directory.
    const char* base = SDL_GetBasePath();
    for (const std::string& candidate : platform::disc_path_candidates(saved, base ? base : "")) {
        bool uri = candidate.find("://") != std::string::npos;
        if (!uri && !host_path_exists(candidate)) continue;
        last_error_ = open_disc(candidate);
        if (disc_) return;
    }
    if (last_error_.empty()) last_error_ = "File not found (moved, renamed or on a drive that is not connected).";
    failed_disc_path_ = saved;
    LOG_WARN("Remembered disc image not available: %s", saved.c_str());
}

bool App::has_menus(Language l) const {
    // The title page's layout: GT3's (gt_mode.mbl), Concept's (concept.mbl; its Portuguese folder has no GT3 pages).
    if (!vfs_) return false;
    const char* title = vfs_->region().game == GameKind::Concept ? "/concept2.pmb" : "/gt_mode3.pmb";
    return vfs_->exists(std::string("menu/") + text::language_code(l) + title);
}

std::vector<Language> App::playable() const {
    if (!vfs_) return {};
    return playable_languages(vfs_->region(), [this](Language l) { return has_menus(l); });
}

std::vector<std::string> App::languages() const {
    std::vector<std::string> out;
    for (Language l : playable()) out.push_back(text::language_code(l));
    return out;
}

std::string App::language_key() const {
    const Region r = vfs_ ? vfs_->region().region : Region::America;
    return r == Region::America ? "lang" : std::string("lang_") + region_key(r);
}

std::string App::language() const { return text::language_code(vfs_ ? vfs_->language() : Language::US); }

bool App::language_chosen() const {
    if (const char* env = std::getenv("GT3R_LANG"); env && *env) return true;
    const std::vector<std::string> have = languages();
    const std::optional<std::string> code = config_.get("gt3menu", language_key());
    return code && std::find(have.begin(), have.end(), *code) != have.end();
}

// The disc's language: GT3R_LANG (development aid: any language the disc has menus for), else
// the region's choice in the config when the disc runs in it (playable_languages: an NTSC-U
// disc only in US English, whatever another build or a developer tool kept), else the region's
// own.
void App::apply_language() {
    if (!vfs_) return;
    if (const char* env = std::getenv("GT3R_LANG"); env && *env)
        if (std::optional<Language> l = text::language_from_code(env); l && has_menus(*l)) {
            vfs_->set_language(*l);
            return;
        }
    const std::optional<Language> want = text::language_from_code(config_.get("gt3menu", language_key()).value_or(""));
    vfs_->set_language(choose_language(vfs_->region(), playable(), want));
}

void App::set_language(const std::string& code) {
    std::optional<Language> l = text::language_from_code(code);
    const std::vector<Language> have = playable();
    // Only one the disc runs in (the Language page tool offers PAL's on any disc).
    if (!vfs_ || !l || std::find(have.begin(), have.end(), *l) == have.end()) return;
    config_.set("gt3menu", language_key(), code);
    save_config();
    if (vfs_->language() == *l) return;
    vfs_->set_language(*l);
    overlays.set_language(code);
    game::close_gt_mode(); // its data follows the language (units, money, names)
}

void App::apply_mod_effects() {
    overlays.set_language(language());
    overlays.reload(vfs_.get(), config_);
    if (gpu_) gpu_->set_mod_shaders(vfs_ ? vfs_->shader_passes() : std::vector<render::ModShaderPass>{});
}

void App::rescan_mods(std::vector<gt3r::ModInfo>* scanned) {
    if (!vfs_) return;
    race::forget_course_ahead(); // its thread reads the mods' files, and what it built is of the mods before
    if (scanned) vfs_->apply_mods(std::move(*scanned));
    else vfs_->scan_mods(mods_dir(), &config_);
    reload_mods();
}

void App::set_mod_enabled(const std::string& id, bool enabled) {
    if (!vfs_) return;
    config_.set(vfs_->mods_section(), id, enabled ? "on" : "off"); // this disc's choice
    save_config();
    race::forget_course_ahead();
    vfs_->set_mod_enabled(id, enabled);
    reload_mods();
}

void App::reload_mods() {
    apply_mod_effects();
    pcsx2_relister_.start(*vfs_); // (a registered pack turned on: listed now from its mod's listing)
    texture_pack::set_pack(vfs_->textures()); // for what loads from now on
    race::set_custom_paints(race::load_custom_paints(*vfs_));
    game::reload_gt_mode_data(); // loaded at the first title menu, with the mods of then
    if (audio_) audio_->forget_disc_music(); // mods may replace the music index and files
    measure_disc_music();
}

void App::measure_disc_music() {
    if (!vfs_ || !audio_) return;
    if (benchmark_ && benchmark_->config().music_mode != benchmark::MusicMode::Inherit) return;
    std::vector<race::MusicLibrary::StreamOpener> songs;
    std::string names;
    for (const std::string& file : audio_->bgm().files(*vfs_, bgm::kRace)) {
        const std::string path = "bgm/" + file;
        std::optional<Vfs::Stream> stream = vfs_->open_stream(path);
        if (!stream) continue;
        names += path + ':' + std::to_string(stream->size) + '\n';
        songs.push_back([read = stream->read] { return open_ads_music(read); });
    }
    char key[24];
    std::snprintf(key, sizeof(key), "%016llx", static_cast<unsigned long long>(race::custom_song_id(names, 0)));
    music_.set_disc_songs(songs.empty() ? std::string() : key, std::move(songs));
}

std::string App::open_disc(const std::string& path) {
    const std::string full = absolute_disc_path(path);
    try {
        auto disc = Disc::open(full);
        close_disc();
        disc_ = std::move(disc);
        // (the Vfs keeps its disc: readers hold the Vfs, which reads the disc's volume)
        vfs_ = std::shared_ptr<Vfs>(new Vfs(&disc_->volume()), [disc = disc_](Vfs* v) { delete v; });
        vfs_->scan_mods(mods_dir(), &config_);
        apply_mod_effects(); // (compiled on a thread: the Building shaders page counts them)
        pcsx2_relister_.start(*vfs_);
        race::prepare_program_data(*vfs_); // on a thread, while the menus open
        texture_pack::set_pack(vfs_->textures());
        race::set_custom_paints(race::load_custom_paints(*vfs_));
        apply_language();
        measure_disc_music();
        const DiscInfo& info = disc_->info();
        achievements.open_disc(disc_->iso().sectors(), game::gt3_achievements(info));
        flight_recorder::record("disc", "open %s (%s)", info.serial.c_str(), region_key(info.region));
        race::seed_replay_dir(save_folder(), info.key, info.region); // its saves: SaveLibrary, on GT Mode's first use
        config_.set("game", "disc", full);
        platform::save_recent_discs(config_, platform::push_recent_disc(recent_discs(), full));
        platform::save_disc_record(config_, full,
                                   {info.serial, info.version, region_key(info.region), info.digest, info.key,
                                    info.description, info.verified || info.reported, info.modified});
        save_config();
        last_error_.clear();
        failed_disc_path_.clear();
        return "";
    } catch (const std::exception& e) {
        LOG_ERROR("Could not open disc: %s", e.what());
        failed_disc_path_ = full;
        return e.what();
    }
}

std::vector<std::string> App::recent_discs() const {
    std::vector<std::string> list = platform::load_recent_discs(config_);
    // Configs from before the recent list: the remembered disc is the first entry.
    if (list.empty())
        if (auto d = config_.get("game", "disc"); d && !d->empty()) list.push_back(*d);
    return list;
}

bool App::disc_available(const std::string& path) {
    return path.find("://") != std::string::npos || host_path_exists(path);
}

std::optional<platform::DiscRecord> App::disc_record(const std::string& path) const {
    return platform::load_disc_record(config_, path);
}

void App::forget_recent_disc(const std::string& path) {
    platform::save_recent_discs(config_, platform::remove_recent_disc(platform::load_recent_discs(config_), path));
    save_config();
}

bool App::fullscreen() const {
    if (windowless_) return to_lower(config_.get("video", "fullscreen").value_or("off")) == "on"; // (the setting only)
    return window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN);
}

void App::set_fullscreen(bool on) {
    if (platform::is_mobile()) return; // always fullscreen
    if (!windowless_) SDL_SetWindowFullscreen(window_, on);
    config_.set("video", "fullscreen", on ? "on" : "off");
    save_config();
}

render::VideoSettings App::video_settings() const {
    render::VideoSettings s = render::video_settings_snapshot(config_, platform::is_mobile());
    s.msaa = gpu_ ? gpu_->msaa() : msaa();
    s.car_detail = render::car_detail_word(car_detail());
    s.car_reflections = car_reflections_on();
    s.dynamic_resolution = dynamic_resolution();
    using Lighting = race::RenderingPasses::Lighting;
    const auto lighting = gpu_ && gpu_->cinema_supported() ? rendering_passes().lighting : Lighting::Original;
    s.lighting_shading = lighting == Lighting::Full ? "full" : lighting == Lighting::Hdr ? "hdr" : "original";
    return s;
}

void App::log_display() {
    int pw = 0, ph = 0;
    if (window_) SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    const SDL_DisplayMode* mode = window_ ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_)) : nullptr;
    std::string line = render::describe_display(pw, ph, fullscreen(), mode ? mode->refresh_rate : 0,
                                                gpu_ ? gpu_->render_scale() : 0, dyn_on_) +
                       "; " + render::describe_video_settings(video_settings());
    if (line == display_logged_) return;
    LOG_INFO("Display: %s", line.c_str());
    display_logged_ = std::move(line);
}

void App::set_unpaced(bool on) {
#if GT3R_XR
    if (xr_) return;
#endif
    if (windowless_ || !renderer_ || on == unpaced_) return;
    unpaced_ = on;
    if (on) {
        SDL_SetRenderVSync(renderer_, 0);
        SDL_ResetHint(SDL_HINT_MAIN_CALLBACK_RATE);
        rates_ = {};
        draw_clock_ = {};
        LOG_INFO("Recording: vsync and frame limit off");
    } else {
        SDL_SetRenderVSync(renderer_, config_.get("video", "vsync").value_or("1") != "0" ? 1 : 0);
        apply_frame_limit();
        LOG_INFO("Recording done: vsync and frame limit restored");
    }
}

void App::set_frame_cap(double hz) {
    if (hz == frame_cap_) return;
    frame_cap_ = hz;
    apply_frame_limit();
}

void App::apply_frame_limit() {
#if GT3R_XR
    // A headset paces the frames (Session::begin_frame): a main loop rate under its refresh (60
    // for a 72 Hz headset) made it miss frames, a judder.
    if (xr_) return;
#endif
    if (windowless_ || unpaced_ || device_testing()) return; // --pace, video export, or the device's own speed
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
    const float hz = mode ? mode->refresh_rate : 0;
    auto rates = render::frame_rates(frame_rate_target(), hz, frame_cap_, frame_clock::fixed(),
                                           thermal_ && frame_cap_ <= 0 ? thermal_limit(hz) : 0);
    // A display change can affect the graphics budget even if the limit stays the same.
    detail_.set_refresh(hz, rates.draw);
    dyn_.set_refresh(hz, rates.draw);
    if (unseen_) rates = render::unseen_rates(rates, hz);
    if (rates == rates_) return;
    rates_ = rates;
    draw_clock_ = {};
    pacer_ = {};
#if defined(SDL_PLATFORM_IOS)
    display_link_ = {};
#else
    if (rates.update > 0) SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, std::to_string(rates.update).c_str());
    else SDL_ResetHint(SDL_HINT_MAIN_CALLBACK_RATE);
#endif
    if (rates.draw > 0) LOG_INFO("Display %.0f Hz: %.2f frames, %.2f updates a second", hz, rates.draw, rates.update);
    else LOG_INFO("Display %.0f Hz: frame rate unlimited", hz);
}

// Asked before every picture, so that nothing but the window's own state decides, and the first one back is drawn at once.
void App::follow_window() {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    render::UnseenRun run;
    run.minimized = flags & SDL_WINDOW_MINIMIZED, run.hidden = flags & SDL_WINDOW_HIDDEN;
    run.shown_again = window_back_, run.focused = flags & SDL_WINDOW_INPUT_FOCUS;
    run.mobile = platform::is_mobile();
    run.windowless = windowless_, run.scripted = scripted_, run.fixed_clock = frame_clock::fixed(), run.benchmark = benchmark_ != nullptr;
    run.unpaced = unpaced_, run.device_test = device_testing(), run.film = frame_cap_ > 0;
#if GT3R_XR
    run.headset = xr_ != nullptr;
#endif
    run.loading = shader_wait_.active() || (gpu_ && !gpu_->warm_progress().ready()) || (!screens_.empty() && screens_.back()->waits_for_picture());
    if (const bool now = render::unseen(run); now != unseen_) unseen_ = now, apply_frame_limit();
}

double App::frame_rate_cap() const {
    if (frame_cap_ <= 0) return 0;
    return rates_.draw > 0 ? rates_.draw : frame_cap_;
}

render::FrameRateTarget App::frame_rate_target() const {
    return render::frame_rate_target_setting(config_, platform::is_mobile());
}

void App::set_frame_rate_target(render::FrameRateTarget target) {
    config_.set("video", "frame_rate_target", render::frame_rate_word(target));
    config_.remove("video", "limit_60fps");
    config_.set("video", "dynamic_start", ""), race_scale_ = 0;
    save_config();
    if (thermal_allowed_) start_thermal_control();
    apply_frame_limit();
    reset_dynamic_scale();
}

void App::set_vsync(bool on) {
    config_.set("video", "vsync", on ? "1" : "0");
    if (!windowless_) SDL_SetRenderVSync(renderer_, on ? 1 : 0);
    if (thermal_) apply_frame_limit();
    save_config();
}

void App::set_show_fps(bool on) {
    show_fps_ = on;
    config_.set("video", "show_fps", on ? "on" : "off");
    save_config();
}

bool App::gamma_available() const {
#if GT3R_XR
    if (xr_) return false; // the headset shows the canvases as they are
#endif
    return gpu_ != nullptr;
}

void App::set_gamma(float g) {
    gamma_ = std::clamp(g, render::kGammaMin, render::kGammaMax);
    if (render::gamma_changes(gamma_)) {
        char text[16];
        std::snprintf(text, sizeof(text), "%.2f", double(gamma_));
        config_.set("video", "gamma", text);
    } else {
        gamma_ = 1.0f;
        config_.remove("video", "gamma");
    }
    save_config();
}

// [video] gamma: from the window, the frame goes into the pass's target (render/gamma_pass.h),
// which ends it over the window just before the present. At 1 the pass and its targets go.
void App::begin_gamma_frame() {
    gamma_frame_ = false;
    if (!gamma_available() || !render::gamma_changes(gamma_)) {
        gamma_pass_.reset();
        return;
    }
    if (!gamma_pass_) gamma_pass_ = std::make_unique<render::GammaPass>(*gpu_);
    int pw = 0, ph = 0;
    SDL_GetRenderOutputSize(renderer_, &pw, &ph);
    gamma_frame_ = gamma_pass_->begin(pw, ph);
}

// [video] show_fps: the frames drawn per second in a corner of the window (of a phone's safe
// area: clear of its cutout and rounded corners; in VR, of the virtual screen), at the size of
// 640x360 UI text whatever the screen's layout, over everything. Top left, clear of the race HUD
// and the game's menus; on our own screens (`frontend`: Screen::adaptive_ui), whose header runs
// along the top, bottom right, beside the footer's hints.
void App::draw_fps(bool frontend) {
    if (!show_fps_ || fps_shown_ <= 0) return;
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode);
    SDL_SetRenderLogicalPresentation(renderer_, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    int pw = 0, ph = 0, ww = 0, wh = 0;
    SDL_GetCurrentRenderOutputSize(renderer_, &pw, &ph);
    SDL_GetWindowSize(window_, &ww, &wh);
#if GT3R_XR
    if (xr_) ww = pw; // the canvas stands in for the window
#endif
    const float k = float(ph) / Ui::kHeight; // pixels per UI unit
    const SDL_FRect sa = safe_area_window();
    const float to_ui = ww > 0 ? float(pw) / float(ww) / k : 1; // window units -> UI units
    char text[16];
    std::snprintf(text, sizeof(text), "%d FPS", int(std::lround(fps_shown_)));
    const float w = std::ceil(Ui::text_width(text)) + 8, h = Ui::kChar + 4;
    float x = std::round(sa.x * to_ui) + 2, y = std::round(sa.y * to_ui) + 2;
    if (frontend) x = std::round((sa.x + sa.w) * to_ui) - 2 - w, y = std::round((sa.y + sa.h) * to_ui) - 2 - h;
    SDL_SetRenderScale(renderer_, k, k);
    ui_->fill_round(x, y, w, h, 3, Color{0, 0, 0, 150});
    ui_->text(x + 4, y + 2, text);
    SDL_SetRenderScale(renderer_, 1, 1);
    SDL_SetRenderLogicalPresentation(renderer_, lw, lh, mode);
}

platform::Aspect App::aspect() const {
#if GT3R_XR
    if (xr_) return platform::Aspect::Wide;
#endif
    if (aspect_override_) return *aspect_override_;
    return platform::parse_aspect(to_lower(config_.get("video", "aspect").value_or("16:9")));
}

void App::set_aspect(platform::Aspect a) {
    config_.set("video", "aspect", platform::aspect_value(a));
    save_config();
}

render::CarDetail App::car_detail() const {
    if (const auto v = device_value("car_detail"))
        if (const auto d = render::parse_car_detail(*v)) return *d;
    return render::car_detail_setting(config_, platform::is_mobile());
}

bool App::texture_compression() const { return render::texture_compression_setting(config_); }

void App::set_texture_compression(bool on) {
    config_.set("video", "texture_compression", on ? "on" : "off");
    if (gpu_) gpu_->set_texture_compression(on);
    save_config();
}
render::ScenerySort App::scenery_sort() const { return render::scenery_sort_setting(config_); }

void App::set_scenery_sort(render::ScenerySort s) {
    config_.set("video", "scenery_sort", render::scenery_sort_word(s));
    if (gpu_) gpu_->set_scenery_sort(render::scenery_sort_on(s, platform::is_mobile()));
    save_config();
}
render::CarReflections App::car_reflections() const { return render::car_reflections_setting(config_); }

bool App::per_pixel_reflections() const {
    return gpu_ && render::per_pixel_reflections(car_reflections(), platform::is_mobile(), gpu_->stencil());
}

bool App::generate_mod_lods() const { return render::generate_mod_lods_setting(config_); }

std::string App::depth_of_field() const {
    return to_lower(config_.get("video", "depth_of_field").value_or(platform::is_mobile() ? "off" : "high"));
}

bool App::sharp_menu_models() const {
    return to_lower(config_.get("video", "sharp_menu_models").value_or("on")) == "on";
}

SDL_Point App::menu_model_size() const {
    if (!sharp_menu_models()) return {0, 0};
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode;
    SDL_FRect lr;
    if (!ui_ || !SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode) || lw <= 0 || lh <= 0 ||
        !SDL_GetRenderLogicalPresentationRect(renderer_, &lr))
        return {0, 0};
    const UiRect pic = ui_->picture43();
    return {int(std::lround(pic.w * lr.w / float(lw))), int(std::lround(pic.h * lr.h / float(lh)))};
}

bool App::showroom_wheels() const {
    return to_lower(config_.get("video", "showroom_wheels").value_or(platform::is_mobile() ? "off" : "on")) == "on";
}

bool App::dynamic_resolution() const {
    if (const auto v = config_.get("video", "dynamic_resolution")) return to_lower(*v) == "on";
    const auto* f = device_test_result();
    return platform::is_mobile() || (f && f->result->calibrated() && scale_auto_);
}

void App::set_dynamic_resolution(bool on) {
    config_.set("video", "dynamic_resolution", on ? "on" : "off");
    config_.set("video", "dynamic_start", ""), race_scale_ = 0; // a fresh start
    save_config();
    reset_dynamic_scale();
}

float App::automatic_render_scale() const {
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    const auto* f = device_test_result();
    return render::device_test::automatic_scale(f ? &*f->result : nullptr, pw, ph, platform::is_mobile());
}

void App::apply_render_scale() {
    std::optional<float> v = platform::parse_render_scale(config_.get("video", "render_scale").value_or("auto"));
    if (v) configured_scale_ = *v;
    scale_auto_ = !v;
    render_scale_arg_ = false; // the setting rules from now on
    config_.set("video", "dynamic_start", ""), race_scale_ = 0; // a fresh start
    save_config();
    reset_dynamic_scale();
}

void App::note_race_frame(bool playing) {
    // Menus can climb to full resolution while the player chooses a race. Start the race with its own measured
    // budget (or where the last race ended), without carrying over the menus' timing history.
    if (dyn_on_ && scale_auto_ && race_scale_ <= 0 && !hold_scale_ && dyn_cycle_s() <= 0) {
        if (const auto* f = device_test_result(); f && f->result->calibrated()) reset_dynamic_scale();
    }
    if (dyn_on_) race_scale_ = dyn_.scale();
    thermal_race_frame_ = playing && frame_cap_ <= 0 && !unpaced_;
}

void App::remember_race_scale() {
    if (race_scale_ <= 0 || !dyn_on_ || !scale_auto_ || dyn_cycle_s() > 0) return;
    char v[16];
    std::snprintf(v, sizeof v, "%.2f", double(race_scale_));
    race_scale_ = 0; // the next race frame starts fresh, even if the saved value did not change
    if (config_.get("video", "dynamic_start").value_or("") == v) return;
    config_.set("video", "dynamic_start", v);
    save_config();
}

// GT3R_DYN_CYCLE=<seconds> (testing): the dynamic scale sweeps from its ceiling to 50% and back
// every <seconds>, also in --shot runs, to check that resolution changes neither stall nor show.
double App::dyn_cycle_s() {
    static const double s = [] { const char* e = SDL_getenv("GT3R_DYN_CYCLE"); return e ? std::atof(e) : 0.0; }();
    return s;
}

void App::reset_dynamic_scale() {
    dyn_on_ = false;
    if (!gpu_) return;
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
    detail_.reset(mode ? mode->refresh_rate : 0);
#if GT3R_XR
    if (xr_) return; // the eyes are sized by [vr] resolution
#endif
    // On Auto, the benchmark can change the starting scale and allow a lower floor. Keep the platform's ceiling.
    if (scale_auto_ && !render_scale_arg_) configured_scale_ = automatic_render_scale();
    const float lowest = scale_auto_ && render::device_test::result_low_floor(device_result_, device_text_)
                             ? platform::kMinRenderScale
                             : render::DynamicScale::kMin;
    gpu_->set_render_scale(configured_scale_);
    gpu_->set_render_ceiling(0);
    const bool canonical_benchmark = benchmark_ && benchmark_->config().settings_profile == benchmark::SettingsProfile::Canonical;
    dyn_on_ = (dynamic_resolution() && auto_shot_path_.empty() && !render_scale_arg_) || (!canonical_benchmark && dyn_cycle_s() > 0);
    // The most the dynamic scale goes up to: the 3D resolution setting, or with Auto the screen's
    // full resolution (platform::dynamic_ceiling); it starts at the setting's size either way.
    float ceiling = configured_scale_;
    if (dyn_on_ && scale_auto_) {
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        ceiling = std::max(platform::auto_render_scale(pw, ph, platform::is_mobile()), platform::dynamic_ceiling(pw, ph));
    }
    // Where the last race's scale ended (Auto only: a manual setting starts at its own value).
    float start = configured_scale_;
    if (dyn_on_ && scale_auto_ && dyn_cycle_s() <= 0)
        if (auto v = config_.get("video", "dynamic_start"); v && !v->empty())
            if (float f = std::strtof(v->c_str(), nullptr); std::isfinite(f) && f > 0) {
                start = std::clamp(f, lowest, ceiling);
                LOG_INFO("Dynamic resolution: starting at %d%% (the last race's)", int(std::lround(start * 100)));
            }
    dyn_.reset(ceiling, mode ? mode->refresh_rate : 0, start, lowest);
    if (rates_.draw > 0) {
        detail_.set_refresh(mode ? mode->refresh_rate : 0, float(rates_.draw));
        dyn_.set_refresh(mode ? mode->refresh_rate : 0, float(rates_.draw));
    }
    if (dyn_on_) gpu_->set_render_scale(dyn_.scale()), gpu_->set_render_ceiling(ceiling); // targets sized once
}

void App::close_disc() {
    achievements.close_disc();
    if (disc_) flight_recorder::record("disc", "close");
    if (audio_) {
        audio_->stop_music();
        audio_->forget_disc_music(); // the next disc names its music files its own way
    }
    music_.set_disc_songs({}, {}); // its songs' measuring reads this disc
    game::close_gt_mode(); // its data, reader and save library belong to this disc
    texture_pack::set_pack(nullptr);
    race::set_custom_paints(nullptr);
    race::forget_program_data();
    race::forget_course_ahead(); // its thread reads this disc and uses the GPU context
    vfs_.reset();
    apply_mod_effects(); // (none without a disc)
    disc_.reset();
}

void App::show_open_dialog() {
    if (windowless_ && !platform::game_file_browser_first()) { // (no window of the system's either)
        LOG_INFO("Windowless run: no file dialog");
        return;
    }
#if defined(SDL_PLATFORM_ANDROID)
    failed_disc_path_.clear();
    last_error_.clear();
    disc_picker_.start(last_error_);
#else
    // iOS: SDL has no file dialog there; the system's document picker opens the image in place.
    if (platform::show_document_picker(window_, kDiscFilters, SDL_arraysize(kDiscFilters), [this](std::string path) {
            if (!path.empty()) set_dialog_result(std::move(path));
        }))
        return;
    platform::FileWindowRequest request;
    request.kind = platform::FileWindowRequest::Kind::OpenFile;
    request.extensions = platform::filter_extensions(kDiscFilters, int(SDL_arraysize(kDiscFilters)));
    request.title = "Choose a disc image";
    if (const std::vector<std::string> recent = recent_discs(); !recent.empty()) request.browse_start = recent.front();
    platform::show_file_window(window_, request, kDiscFilters, int(SDL_arraysize(kDiscFilters)), [this](std::string path, std::string) {
        if (!path.empty()) set_dialog_result(std::move(path));
    });
#endif
}

void App::set_dialog_result(std::string path) {
    SDL_LockMutex(dialog_mutex_);
    dialog_result_ = std::move(path);
    SDL_UnlockMutex(dialog_mutex_);
}

void App::prepare_rendering_passes() {
    if (const race::RenderingPasses passes = rendering_passes(); gpu_ && passes.any()) gpu_->prepare_cinema(passes.rt_mode() > 0);
}

void App::save_config() {
    if (benchmark_) return; // measuring must not rewrite the player's profile
    if (device_testing()) return; // the test's copy changes settings for its samples only
    input_->save(config_);
    touch_.save(config_);
    char vol[16];
    std::snprintf(vol, sizeof(vol), "%.2f", audio_ ? audio_->music_volume() : 0.8f);
    config_.set("audio", "music_volume", vol);
    std::snprintf(vol, sizeof(vol), "%.2f", audio_ ? audio_->sfx_volume() : 0.8f);
    config_.set("audio", "sfx_volume", vol);
    if (audio_ && !audio_->output_device().empty()) config_.set("audio", "device", audio_->output_device());
    else if (audio_) config_.remove("audio", "device");
    if (!config_.save(config_path_)) LOG_WARN("Could not save %s", config_path_.c_str());
}

void App::apply_screen_changes() {
    if ((pops_ || !pending_.empty()) && !screens_.empty()) screens_.back()->cancel_contact();
    gt3r::apply_screen_changes(screens_, pending_, pops_); // (each change a recent event)
}

SDL_AppResult App::iterate() {
#if defined(SDL_PLATFORM_IOS)
    if (!display_link_.due(SDL_GetTicksNS(), rates_.update)) return quit_ ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
#endif
#if GT3R_XR
    // A headset paces the frames: wait for its next one (nothing to draw while its session is
    // not running, e.g. the headset is off).
    if (xr_) {
        xr_->poll();
        if (xr_->exit_requested()) {
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            return event(quit);
        }
        if (xr_->take_focus_lost() && !screens_.empty()) { // the system menu: races pause
            SDL_Event bg{};
            bg.type = SDL_EVENT_DID_ENTER_BACKGROUND;
            screens_.back()->on_event(*this, bg);
        }
        if (!xr_->begin_frame()) {
            SDL_Delay(10);
            last_ticks_ = SDL_GetTicksNS();
            xr_last_display_ = 0;
            return quit_ ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
        }
    }
#endif
    hitch::work = {};
    global_profiler().begin_frame();
    Uint64 now = SDL_GetTicksNS();
    double frame_s = double(now - last_ticks_) / 1e9;
#if GT3R_XR
    // Step by the headset's display times: even steps however the frame's work varies.
    if (xr_) {
        const s64 t = xr_->display_time();
        if (xr_last_display_ > 0 && t > xr_last_display_) frame_s = double(t - xr_last_display_) / 1e9;
        xr_last_display_ = t;
    }
#endif
    double dt = frame_s;
    // With vsync every frame is shown a whole number of refreshes after the last: step by
    // those (the clock at a frame's start wanders against them, an unevenness that shows as a
    // vibration while the view turns). A headset's display times above are already even.
    int vsync = 0;
    if (renderer_ && SDL_GetRenderVSync(renderer_, &vsync) && vsync != 0) {
#if GT3R_XR
        if (!xr_)
#endif
            dt = pacer_.step(frame_s);
    }
    last_ticks_ = now;
    idle_cursor(now);
    if (dt > 0.1) dt = 0.1;
    // --shot: step exactly one 60 Hz frame per iteration, so a shot of frame N shows the same
    // simulation time on every run (comparison screenshots are repeatable).
    if (!auto_shot_path_.empty()) dt = 1.0 / 60.0;
    frame_clock::step(16'666'667); // (with --shot: animations on the wall clock step 1/60 s too)

    // Pick up a file chosen in the (possibly asynchronous) dialog.
    std::string chosen;
    SDL_LockMutex(dialog_mutex_);
    chosen.swap(dialog_result_);
    SDL_UnlockMutex(dialog_mutex_);
#if defined(SDL_PLATFORM_ANDROID)
    if (disc_picker_.pending()) disc_picker_.take(chosen, last_error_);
#endif
    if (!chosen.empty()) {
        const bool switching = disc_ != nullptr; // from the library: straight to the title menu
        last_error_ = open_disc(chosen);
        if (disc_ && last_error_.empty()) { // a disc that failed leaves the open one as it was
            clear_screens(screens_);
            push(make_hub_screen());
            push_game_start(!switching);
        }
    }

    updates().poll(*this);
    if (vfs_ && pcsx2_relister_.finish(*vfs_)) texture_pack::set_pack(vfs_->textures()); // (for what loads from now on)
    poll_device_test();
    music_.poll();
    apply_screen_changes();
    Screen* top = screens_.empty() ? nullptr : screens_.back().get();
    achievements.idle(dt);
    discord_status().frame(*this, top && top->update_prompts());
    updates().frame(!shader_wait_.active() && top && top->update_prompts());
    const bool modal = updates().modal(); // the update dialog takes the input
    const Uint64 input_start = SDL_GetTicksNS();
    if (modal && top && top->landscape_ui()) top->cancel_contact();
    // The frame that closes the wait still belongs to it, including the
    // press on Skip. Update and draw the first game screen together next frame.
    const bool was_waiting = shader_wait_.active();
    TouchLayout touch_layout = modal || was_waiting ? TouchLayout::None : top ? top->touch_layout() : TouchLayout::None;
    if (device_testing()) touch_layout = TouchLayout::None; // (the benchmark plays itself: nothing to press)
#if GT3R_XR
    if (xr_) {
        // The menus' pointer, except while driving (the right trigger is the throttle there).
        const bool pointer = modal || shader_wait_.active() || (top && top->touch_layout() != TouchLayout::Driving);
        touch_layout = TouchLayout::None; // the controllers, never on-screen controls
        xr_->update_input(dt, pointer);
        SDL_UpdateJoysticks(); // the virtual gamepad's new state, this frame
        xr_pointer();
    }
#endif
    pointer_script();
    touch_.controls().set_menu_top_row(!top || top->touch_top_row());
    touch_.controls().set_switches(top ? top->touch_switches() : TouchSwitches{});
    touch_.update(dt, touch_layout, !modal && top && top->touch_fades(), *input_);
    input_->set_photo_mode(!modal && !was_waiting && top && top->uses_photo_keys());
    input_->update(dt);
#if GT3R_XR
    if (xr_)
        for (int p = 0; p < InputManager::kMaxPlayers; ++p)
            if (input_->action_pressed(p, PadAction::RecenterView)) xr_->recenter();
#endif
    if (modal || shader_wait_.active() || (top && top->wants_menu_input()))
        menu_.update(!modal && top->menu_input_any_device() ? input_->any_device_pad() : input_->menu_pad(), dt);
    else menu_.update(PadState{}, dt);

    Uint64 h_u0 = SDL_GetTicksNS();
    {
        PROFILE_SCOPE("Update", "Update");
        const bool holds = ShaderWait::test_delay_ms() > 0 || (auto_shot_path_.empty() && !windowless_ && !device_testing() && !benchmark_);
        if (modal) updates().dialog_update(*this);
        else {
            const bool waiting = gpu_ && shader_wait_.frame(holds && disc_ && top, gpu_->warm_progress(), menu_, dt);
            if (top && !was_waiting && !waiting) top->update(*this, dt);
        }
    }
    Uint64 h_u1 = SDL_GetTicksNS();
    apply_screen_changes();
    if (screens_.empty()) quit_ = true;

    follow_window();
    const auto elapsed = draw_clock_.advance(now, frame_s, rates_);
    if (!elapsed) {
        global_profiler().end_frame();
        return quit_ ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
    }
    frame_s = *elapsed;
    ++fps_frames_, fps_time_ += frame_s;
    if (fps_time_ >= 0.5) fps_shown_ = fps_frames_ / fps_time_, fps_frames_ = 0, fps_time_ = 0;
    if (thermal_) thermal_frame(double(now) / 1e9, frame_s * 1000.0);
    else thermal_race_frame_ = false;

    // Phones: the display cutout and corner radius (retried until the
    // window has insets; refreshed when the safe area changes).
    if (platform::is_mobile() && !display_insets_ && --insets_retry_ <= 0) {
        display_insets_ = platform::query_display_insets();
        insets_retry_ = 30;
        if (display_insets_)
            LOG_INFO("Display cutout %d,%d,%d,%d px, corner radius %d px", display_insets_->left, display_insets_->top,
                     display_insets_->right, display_insets_->bottom, display_insets_->corner_radius);
    }
#if GT3R_XR
    if (xr_) SDL_SetRenderTarget(renderer_, xr_->canvas()); // the frame goes into the canvas
#endif
    const Screen* shown = screens_.empty() ? nullptr : screens_.back().get(); // (after this frame's changes)
    const bool held = was_waiting || shader_wait_.active();
    layout_ui(held || (shown && shown->adaptive_ui()), !held && shown && shown->follows_aspect(),
              held || (shown && shown->landscape_ui()));
    Ui::set_prompts(button_prompts(*input_, touch_.controls().visible(), touch_ui_, ui_->menu_device())); // "{Cross}" in our hints
    // Render (the profiler's and a benchmark's): the whole composition, through gamma and screenshots.
    // GT3R_HITCH's render column (h_r0..h_r1) is the screen's own drawing only.
    const Uint64 render_start = SDL_GetTicksNS();
    std::optional<ProfileScope> render_scope;
    render_scope.emplace("Render", "Render");
    begin_gamma_frame();
    ui_->clear();
    Uint64 h_r0 = SDL_GetTicksNS();
    if (held) shader_wait_.render(*ui_);
    else if (!screens_.empty()) screens_.back()->render(*this, *ui_);
    gt3r::ra::draw_notifications(achievements, *ui_);
    updates().dialog_render(*ui_);
    Uint64 h_r1 = SDL_GetTicksNS();
    touch_.set_safe_area(safe_area_window());
    touch_.render(*ui_);
    draw_fps(held || (shown && shown->adaptive_ui()));
    if (phone_sim_) draw_phone_mask();
    if (pointer_shown_) { // a scripted pointer's arrow (screenshots)
        const float x = pointer_x_, y = pointer_y_;
        const SDL_FPoint tip[4] = {{x, y}, {x, y + 11}, {x + 7.5f, y + 7.5f}, {x, y}};
        SDL_Vertex v[3];
        for (int i = 0; i < 3; ++i) v[i] = {tip[i], {1, 1, 1, 1}, {0, 0}};
        SDL_RenderGeometry(renderer_, nullptr, v, 3, nullptr, 0);
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderLines(renderer_, tip, 4);
    }
#if GT3R_XR
    if (xr_ && xr_pointer_on_) { // the pointer's dot on the virtual screen
        SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 230);
        SDL_FRect dot{xr_pointer_x_ - 2, xr_pointer_y_ - 2, 4, 4};
        SDL_RenderFillRect(renderer_, &dot);
        SDL_SetRenderDrawColor(renderer_, 20, 90, 200, 255);
        SDL_RenderRect(renderer_, &dot);
    }
#endif
    ++frame_;
    // --shot: the 30th frame, or GT3R_SHOT_FRAME=<n> (e.g. into a race started from the menus).
    static const int shot_frame = [] {
        const char* f = SDL_getenv("GT3R_SHOT_FRAME");
        return f && *f ? std::atoi(f) : 30;
    }();
    // GT3R_SHOT_COUNT=<n>: n consecutive frames from there, as <path>-<k>.png (flicker checks).
    static const int shot_count = [] {
        const char* f = SDL_getenv("GT3R_SHOT_COUNT");
        return f && *f ? std::max(1, std::atoi(f)) : 1;
    }();
    // GT3R_SHOT_GAMMA=1: --shot and F12 read the window after the gamma pass, as shown (checks).
    static const bool shot_gamma = [] {
        const char* f = SDL_getenv("GT3R_SHOT_GAMMA");
        return f && *f == '1';
    }();
    if (gamma_frame_ && shot_gamma) gamma_pass_->end(gamma_), gamma_frame_ = false;
    if (!shot_frames_.empty()) {
        if (std::binary_search(shot_frames_.begin(), shot_frames_.end(), frame_)) {
            save_screenshot(shot_frame_path(auto_shot_path_, frame_));
            if (frame_ == shot_frames_.back()) quit_ = true;
        }
    } else if (!auto_shot_path_.empty() && frame_ >= shot_frame && frame_ < shot_frame + shot_count) {
        std::string path = auto_shot_path_;
        if (shot_count > 1) {
            size_t dot = path.rfind('.');
            std::string k = "-" + std::to_string(frame_ - shot_frame);
            path = dot == std::string::npos ? path + k : path.substr(0, dot) + k + path.substr(dot);
        }
        save_screenshot(path);
        if (frame_ == shot_frame + shot_count - 1) quit_ = true;
    }
    if (screenshot_requested_) {
        screenshot_requested_ = false;
        // F12: into screenshots/ in the save folder chosen in the settings (by default the user
        // data folder; on Android it may be a picked document folder), as photo mode's are.
        const std::string dir = save_folder() + "screenshots";
        host_make_dir(dir); // (there already: fine)
        save_screenshot(pictures_.free_path(dir + "/gt3r-" + std::to_string(SDL_GetTicks())), true);
    }
    if (gamma_frame_) gamma_pass_->end(gamma_); // (after the screenshots: they keep GT3's colours)
    const Uint64 render_end = SDL_GetTicksNS();
    render_scope.reset();
    const Uint64 present_start = SDL_GetTicksNS();
    const hitch::Phases phases{now, input_start, h_u0, h_u1, render_start, present_start};
    Uint64 gpu_done = present_start;
    {
        PROFILE_SCOPE("Present", "Present");
        // (The device test's copy: the GPU's time from its fences, the frames overlapping as in the game, where SDL_GPU
        // gives fences; else it waits for each frame's GPU work, as a run with nothing shown does.)
        const bool fences = device_testing() && gpu_ && gpu_->timing_frames();
        if (windowless_ || (device_testing() && !fences)) wait_for_gpu(); // nothing shown: the frame's GPU work finished instead
        gpu_done = SDL_GetTicksNS();
        if (!windowless_) SDL_RenderPresent(renderer_);
        else if (gpu_) gpu_->release_unpresented_memory();
        if (gpu_) {
            // Device tests time every frame. Only interactive Android races sample.
            gpu_->frame_presented(!thermal_allowed_ || (thermal_race_frame_ && gpu_->timing_frames() && race_diagnostics_.sample(now)));
        }
    }
    const double present_ms = double(SDL_GetTicksNS() - present_start) / 1e6;
    if (thermal_allowed_ && thermal_race_frame_) race_diagnostics_.present(gpu_.get(), present_ms);
    if (device_runner_) device_test_frame(double(present_start - now) / 1e6, double(gpu_done - present_start) / 1e6);
    device_test_scale(frame_s * 1000.0, present_ms);
    if (device_testing() && device_test_stop_) quit_ = true; // (shutdown tells the game it was stopped)
    // A lost GPU (Vulkan's VK_ERROR_DEVICE_LOST, which SDL only reports in its error text) never
    // comes back, and the frames that never finish grow the memory by hundreds of MB a second
    // until the system kills us: close with a message instead.
    if (gpu_ && std::strstr(SDL_GetError(), "DEVICE_LOST")) {
        flight_recorder::record("gpu", "device lost");
        LOG_ERROR("GPU device lost: %s", SDL_GetError());
        memory_log_.device_lost();
        platform::log_recent_events();
        if (!windowless_)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GT3 Revisited",
                                     "The graphics driver stopped responding (GPU device lost), so the game has to close.",
                                     window_);
        return SDL_APP_FAILURE;
    }
    if (unseen_) frame_s = 0; // (its time says nothing about the scene's: not judged)
    // Automatic car detail first: a slow frame takes the added detail away before the resolution, and the detail grows
    // before the resolution does. One of them at a time judges the frames.
    // (Neither judges the frames of a paused race that shows its last picture again: they have no scene in them.)
    const bool drew = !gpu_ || !gpu_->holding_scene() || dyn_cycle_s() > 0;
    if (drew) detail_.frame(frame_s * 1000.0);
    if (const double ms = detail_.for_resolution(frame_s * 1000.0); dyn_on_ && !hold_scale_ && !shader_wait_.active() && drew && ms >= 0) {
        float s = dyn_.frame(ms, present_ms);
        if (const double c = dyn_cycle_s(); c > 0) { // testing: down to 50% and back up every c seconds
            const double t = std::fmod(double(SDL_GetTicksNS()) / 1e9 / c, 1.0);
            const float top = dyn_.max_scale(), k = render::DynamicScale::kStep;
            s = std::round((0.5f + (top - 0.5f) * float(std::fabs(2.0 * t - 1.0))) / k) * k;
        }
        if (s != gpu_->render_scale()) {
            LOG_INFO("Dynamic resolution: %d%%", int(std::lround(s * 100)));
            if (s > gpu_->render_scale()) detail_.resolution_went_up();
            gpu_->set_render_scale(s);
        }
    }
#if GT3R_XR
    if (xr_) xr_->end_frame();
#endif
    global_profiler().end_frame();
    {
        static const double thr = [] { const char* e = SDL_getenv("GT3R_HITCH"); return e ? std::atof(e) : 0.0; }();
        const Uint64 h_prev_end = hitch_prev_end_;
        Uint64 h_end = SDL_GetTicksNS();
        if (thr > 0 && h_prev_end) {
            double wall = double(h_end - h_prev_end) / 1e6;
            if (wall > thr)
                LOG_INFO("HITCH frame %llu: %.1f ms (pre %.1f, update %.1f [%d ticks %.1f], render %.1f [env %.1f collect %.1f draw %.1f], present %.1f) t=%.1f pos=(%.0f,%.0f) smoke=%d meshes=%d",
                         (unsigned long long)frame_, wall, double(h_u0 - h_prev_end) / 1e6, double(h_u1 - h_u0) / 1e6,
                         hitch::ticks, hitch::ticks_ms, double(h_r1 - h_r0) / 1e6, hitch::env_ms, hitch::collect_ms,
                         hitch::draw_ms, double(h_end - h_r1) / 1e6, hitch::race_t, hitch::x, hitch::z, hitch::smoke, hitch::meshes);
        }
    }
    if (benchmark_) {
        const Uint64 bend = SDL_GetTicksNS();
        benchmark_->note_frame(now, bend, double(bend - now) / 1e6, double(h_u1 - h_u0) / 1e6, double(render_end - render_start) / 1e6,
                               present_ms, gpu_ ? gpu_->render_scale() : 0.0f);
        if (benchmark_->check_timeout(bend)) quit_ = true;
    }
    if (phases.slow()) LOG_WARN("%s", phases.warning(frame_, hitch::work).c_str());
    if (present_ms > 250) LOG_WARN("Frame %d: presenting took %.0f ms", frame_, present_ms);
    if (hitch_prev_end_ && now - hitch_prev_end_ > hitch::kSlowNs)
        LOG_WARN("Frame %d: %.0f ms between frames", frame_, double(now - hitch_prev_end_) / 1e6);
    if (windowless_ && !quit_) pace_frame(); // (not counted in GT3R_HITCH's frame times)
    hitch_prev_end_ = SDL_GetTicksNS();
    if (memory_log_.frame(hitch_prev_end_) && vfs_) vfs_->race_loaded();
    if (quit_ && benchmark_ && !benchmark_->valid()) return SDL_APP_FAILURE; // (the result is still written: shutdown)
    return quit_ ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

// Reading one pixel submits the frame and waits for it, so windowless frames don't pile up.
// Vulkan also needs release_unpresented_memory() to free empty allocations after this wait.
void App::wait_for_gpu() {
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(renderer_, &w, &h);
    const SDL_Rect middle{w / 2, h / 2, 1, 1};
    SDL_Surface* px = SDL_RenderReadPixels(renderer_, &middle);
    if (!px) px = SDL_RenderReadPixels(renderer_, nullptr); // (outside a letterboxed viewport: the whole picture)
    if (px) SDL_DestroySurface(px);
}

// Windowless: --pace <n> | display | off paces the frames (default 60: a --shot frame's 1/60 s of
// game time takes 1/60 s again, as movies, music and the network expect).
void App::apply_pace(const std::vector<std::string>& args) {
    platform::Pace pace = platform::pace_from_args(args);
    bool benchmark = false, pace_arg = false;
    for (const std::string& a : args) benchmark = benchmark || a == "--benchmark", pace_arg = pace_arg || a == "--pace";
    if (benchmark && !pace_arg) pace.kind = platform::Pace::Kind::Off;
    double fps = pace.fps;
    if (pace.kind == platform::Pace::Kind::Off) fps = 0;
    if (pace.kind == platform::Pace::Kind::Display) {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
        fps = mode && mode->refresh_rate > 0 ? mode->refresh_rate : 60;
    }
    pace_ns_ = fps > 0 ? Uint64(1e9 / fps + 0.5) : 0;
    if (fps > 0) LOG_INFO("Windowless: %.0f frames a second", fps);
    else LOG_INFO("Windowless: as fast as frames draw");
}

// Windowless: sleeps to the next frame's time, after GT3R_HITCH has timed the frame (the wait is
// not part of it); a frame that ran late starts the count again.
void App::pace_frame() {
    if (!pace_ns_) return;
    const Uint64 now = SDL_GetTicksNS();
    if (pace_next_ > now && pace_next_ - now <= pace_ns_) SDL_DelayNS(pace_next_ - now);
    else pace_next_ = now;
    pace_next_ += pace_ns_;
}

// Windowless: the player's keyboard, mouse, touch, pens, controllers, clipboard, dropped files
// and window focus never reach the game; scripted events (pointer_script's) pass. A benchmark locks
// those events out too: its replay file is the input.
bool SDLCALL App::on_event_filter(void* app, SDL_Event* e) {
    App* self = static_cast<App*>(app);
    const bool real = platform::is_real_input(e->type);
    if (real && self->benchmark_) return false; // a benchmark's input is its replay file, even for scripted events
    return self->pushing_scripted_.load() || !real;
}

void App::idle_cursor(Uint64 now) {
    // Mouse steering, last frame driving: the cursor shows where the mouse steers and stays in the window.
    const bool mouse_steering = driving_ && input_ && input_->any_mouse_steering();
    driving_ = false;
    if (platform::is_mobile() || windowless_) return; // phones and tablets: no cursor
    if (mouse_steering != mouse_grabbed_) {
        SDL_SetWindowMouseGrab(window_, mouse_steering);
        mouse_grabbed_ = mouse_steering;
    }
    if (mouse_steering) {
        if (cursor_hidden_) SDL_ShowCursor(), cursor_hidden_ = false;
        mouse_used_ns_ = now;
        return;
    }
    if (cursor_hidden_) return;
    if (mouse_used_ns_ == 0) mouse_used_ns_ = now;
    if (now - mouse_used_ns_ < 2'000'000'000) return; // 2 s
    SDL_HideCursor();
    cursor_hidden_ = true;
}

SDL_AppResult App::event(const SDL_Event& e) {
    if (e.type == SDL_EVENT_QUIT) { // the window closed: a race still running is saved (RaceScreen::on_event)
        for (const auto& s : screens_) s->on_event(*this, e);
        return SDL_APP_SUCCESS;
    }
    // The device test's copy left for another app: the test is over (Android ends its activity, perhaps without a quit).
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND && device_runner_ && !device_runner_->done()) {
        device_runner_->stop();
        return SDL_APP_SUCCESS;
    }
    // Android may end a backgrounded app without a quit.
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        flight_recorder::record("app", "background");
        remember_race_scale();
    } else if (e.type == SDL_EVENT_TERMINATING) {
        flight_recorder::record("app", "terminating");
        remember_race_scale();
    } else if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        flight_recorder::record("app", "foreground");
        thermal_resumed_ = true; // the same surface address can now refer to a new window
        if (thermal_allowed_ && !thermal_) thermal_vote(thermal_top_hz_);
    }
    // Anything of the app, the display or the window (the events before the keyboard's), or the GPU's contents lost: a
    // paused race's picture is drawn again, not shown again.
    if (e.type < SDL_EVENT_KEY_DOWN || (e.type >= SDL_EVENT_RENDER_TARGETS_RESET && e.type <= SDL_EVENT_RENDER_DEVICE_LOST))
        render::note_gpu_change();
#if defined(SDL_PLATFORM_IOS)
    // iOS stops every thread soon after this returns, and may then end the app: pictures still being written get their time.
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_TERMINATING) pictures_.wait(std::chrono::seconds(3));
#endif
    menu_devices_.event(e);
    input_->handle_event(e);
    // Back in front on a computer: the controllers' motors as they should be now (a stop sent while away can be lost).
    if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED && !platform::is_mobile()) input_->window_focus_gained();
    // The real mouse (not SDL's mouse made from a touch) brings the cursor back.
    const bool mouse_used = (e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which != SDL_TOUCH_MOUSEID) ||
                            ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
                             e.button.which != SDL_TOUCH_MOUSEID) ||
                            (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.which != SDL_TOUCH_MOUSEID);
    if (mouse_used) {
        mouse_used_ns_ = SDL_GetTicksNS();
        if (cursor_hidden_) SDL_ShowCursor(), cursor_hidden_ = false;
    }
    if (audio_ && (e.type == SDL_EVENT_AUDIO_DEVICE_ADDED || e.type == SDL_EVENT_AUDIO_DEVICE_REMOVED ||
                   e.type == SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED))
        audio_->device_event(e);
    // macOS hands a join link (gt3r://join/<CODE>; net/join_link.h) to the game as a dropped file.
    if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && net::is_join_link(e.drop.data)) net::join_links().add(e.drop.data);
    else if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && (screens_.empty() || !screens_.back()->takes_dropped_file(e.drop.data)))
        set_dialog_result(e.drop.data);
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F12 && !e.key.repeat) screenshot_requested_ = true;
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F11 && !e.key.repeat) set_fullscreen(!fullscreen());
#if GT3R_XR
    if (xr_ && e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F9 && !e.key.repeat) xr_->recenter();
#endif
    // Fullscreen entered or left another way (macOS green button, window manager).
    if ((e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) && !platform::is_mobile()) {
        const char* v = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ? "on" : "off";
        if (config_.get("video", "fullscreen").value_or("off") != v) {
            config_.set("video", "fullscreen", v);
            save_config();
        }
        log_display(); // (the window's new size)
    }
    if (e.type == SDL_EVENT_WINDOW_MINIMIZED || e.type == SDL_EVENT_WINDOW_HIDDEN) window_back_ = false;
    if (e.type == SDL_EVENT_WINDOW_RESTORED || e.type == SDL_EVENT_WINDOW_SHOWN || e.type == SDL_EVENT_WINDOW_MAXIMIZED || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
        window_back_ = true;
    if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED && thermal_allowed_) start_thermal_control();
    if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) apply_frame_limit();
    // Songs copied in while the game was away (the Files app on phones), and music access
    // allowed or taken back in Android's settings meanwhile.
    if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        follow_music_folder(true);
        if (audio_) audio_->retry(); // pick up an output device whose open failed earlier
    }
    // Phones and tablets: no songs measured while the game is in the background.
    if (platform::is_mobile() && (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_FOREGROUND))
        music_.set_away(e.type == SDL_EVENT_WILL_ENTER_BACKGROUND);
    if (e.type == SDL_EVENT_WINDOW_SAFE_AREA_CHANGED || e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
        e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
        display_insets_.reset(), insets_retry_ = 0; // re-query (rotation, foldables)
    SDL_Event local = e; // pointer coordinates in UI space
    SDL_ConvertEventToRenderCoordinates(renderer_, &local);
#if GT3R_XR
    if (xr_) mirror_pointer(local);
#endif
    if (updates().dialog_open()) { // modal: pointers go to the update dialog only
        updates().dialog_event(*this, local);
        return SDL_APP_CONTINUE;
    }
    static const std::vector<UiRect> kNone;
    if (touch_.event(local, ui_ ? ui_->touch_first() : kNone)) return SDL_APP_CONTINUE; // a touch on the on-screen controls
    screen_event(local);
    return SDL_APP_CONTINUE;
}

void App::screen_event(const SDL_Event& e) {
    if (shader_wait_.active()) shader_wait_.on_event(e);
    else if (!screens_.empty()) screens_.back()->on_event(*this, e);
}

SDL_FRect App::safe_area_window() const {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
#if GT3R_XR
    if (xr_) return {0, 0, float(xr_->canvas_width()), float(xr_->canvas_height())};
#endif
    SDL_FRect r{0, 0, float(ww), float(wh)};
    SDL_Rect sa{};
    float corner = 0; // rounded-corner radius, window units
    if (phone_sim_) {
        r.x = 82.0f * float(ww) / 2340.0f; // the S25 FE's cutout inset, landscape
        r.w -= r.x;
        corner = 113.0f * float(wh) / 1080.0f;
    } else if (display_insets_ && ww > 0) {
        // Cutout only: SDL's safe area also counts the system-gesture zones.
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        const float k = pw > 0 ? float(ww) / float(pw) : 1.0f;
        const platform::DisplayInsets& d = *display_insets_;
        r = {d.left * k, d.top * k, float(ww) - (d.left + d.right) * k, float(wh) - (d.top + d.bottom) * k};
        corner = float(d.corner_radius) * k;
    } else if (SDL_GetWindowSafeArea(window_, &sa) && sa.w > 0 && sa.h > 0) {
        r = {float(sa.x), float(sa.y), float(sa.w), float(sa.h)};
    }
    if (touch_ui_) {
        // Rounded corners are not part of the safe area. A rectangle inset by
        // 0.3 x the radius from both edges keeps its corner on the screen;
        // unknown radius: assume ~10 % of the short side.
        float c = corner > 0 ? 0.3f * corner : 0.03f * float(std::min(ww, wh));
        float x0 = std::max(r.x, c), y0 = std::max(r.y, c);
        float x1 = std::min(r.x + r.w, float(ww) - c), y1 = std::min(r.y + r.h, float(wh) - c);
        r = {x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
    }
    return r;
}

void App::layout_ui(bool adaptive, bool game, bool landscape) {
    int pw = 0, ph = 0, ww = 0, wh = 0;
    SDL_GetRenderOutputSize(renderer_, &pw, &ph);
    SDL_GetWindowSize(window_, &ww, &wh);
#if GT3R_XR
    if (xr_) { // the canvas stands in for the window
        SDL_GetCurrentRenderOutputSize(renderer_, &pw, &ph);
        ww = pw, wh = ph;
    }
#endif
    if (landscape && ui_ && pw > 0 && ph > 0) {
        const float density = phone_sim_ ? 2.625f * float(ph) / 1080 : SDL_GetWindowDisplayScale(window_);
        ui_->landscape_layout(pw, ph, ww, wh, safe_area_window(),
                              menu_devices_.current(touch_ui_, input_->kind(0) != DeviceKind::Keyboard), density);
        return;
    }
    // (Compared with the current target's own presentation: a VR canvas keeps its own.)
    int cur_w = 0, cur_h = 0;
    SDL_RendererLogicalPresentation cur_mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer_, &cur_w, &cur_h, &cur_mode);
    if (!adaptive || pw < 160 || ph < 90 || ww <= 0 || wh <= 0) {
        // The game area (Screen::follows_aspect): 640, 480 or the window's shape x 360.
        const int w = game ? platform::game_width(aspect(), pw, ph) : Ui::kWidth, h = Ui::kHeight;
        if (cur_w != w || cur_h != h || cur_mode != SDL_LOGICAL_PRESENTATION_LETTERBOX)
            SDL_SetRenderLogicalPresentation(renderer_, w, h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        if (ui_) ui_->set_layout(float(w), float(h), {0, 0, float(w), float(h)}, finger_ui());
        touch_.controls().set_game_area(float(w), float(h)); // before the screen asks for its safe area
        return;
    }
    // Integer pixel scale: about the 640x360 look on desktop; on phones the
    // 8 px font at ~12 dp (readable at arm's length, rows of ~9 mm).
    int s = std::max(1, int(std::lround(std::min(pw / 640.0f, ph / 360.0f))));
    if (touch_ui_) {
        // GT3R_PHONE: the S25 FE's density, scaled to the half-size window.
        float dp = phone_sim_ ? 2.625f * float(ph) / 1080.0f : SDL_GetWindowDisplayScale(window_);
        s = std::max(s, int(std::lround(1.5f * std::max(dp, 1.0f))));
    }
    // Never so large that the safe area gets smaller than ~480x250 units.
    const SDL_FRect sa = safe_area_window();
    const float px_per_window = float(pw) / float(ww);
    const float safe_w = sa.w * px_per_window, safe_h = sa.h * px_per_window;
    while (s > 1 && (safe_w / float(s) < 480 || safe_h / float(s) < 250)) --s;
    const int lw = pw / s, lh = ph / s;
    if (lw != cur_w || lh != cur_h || cur_mode != SDL_LOGICAL_PRESENTATION_LETTERBOX) {
        SDL_SetRenderLogicalPresentation(renderer_, lw, lh, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        LOG_INFO("UI layout %dx%d (x%d), safe area %.0f,%.0f %.0fx%.0f px", lw, lh, s, sa.x * px_per_window,
                 sa.y * px_per_window, safe_w, safe_h);
    }
    const float k = px_per_window / float(s); // window units -> UI units
    float x0 = std::ceil(sa.x * k), y0 = std::ceil(sa.y * k);
    float x1 = std::floor((sa.x + sa.w) * k), y1 = std::floor((sa.y + sa.h) * k);
    x0 = std::clamp(x0, 0.0f, float(lw) / 4), y0 = std::clamp(y0, 0.0f, float(lh) / 4);
    x1 = std::clamp(x1, float(lw) * 3 / 4, float(lw)), y1 = std::clamp(y1, float(lh) * 3 / 4, float(lh));
    ui_->set_layout(float(lw), float(lh), {x0, y0, x1 - x0, y1 - y0}, finger_ui());
}

void App::draw_phone_mask() {
    int pw = 0, ph = 0;
    SDL_GetRenderOutputSize(renderer_, &pw, &ph);
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode;
    SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode);
    SDL_SetRenderLogicalPresentation(renderer_, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    clip_to_whole_window(renderer_);
    // Rounded corners (radius 113 px at 1080 px) and the punch-hole camera.
    const float k = float(ph) / 1080.0f, rad = 113 * k;
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    for (int y = 0; y < int(rad); ++y) {
        float dy = rad - float(y) - 0.5f;
        float w = rad - std::sqrt(std::max(0.0f, rad * rad - dy * dy));
        SDL_FRect rs[4] = {{0, float(y), w, 1}, {float(pw) - w, float(y), w, 1},
                           {0, float(ph - 1 - y), w, 1}, {float(pw) - w, float(ph - 1 - y), w, 1}};
        SDL_RenderFillRects(renderer_, rs, 4);
    }
    const float cx = 40 * k, cy = float(ph) / 2, cr = 16 * k;
    for (float y = -cr; y <= cr; y += 1) {
        float w = std::sqrt(std::max(0.0f, cr * cr - y * y));
        SDL_RenderLine(renderer_, cx - w, cy + y, cx + w, cy + y);
    }
    SDL_SetRenderClipRect(renderer_, nullptr);
    SDL_SetRenderLogicalPresentation(renderer_, lw, lh, mode);
}

void App::save_screenshot(const std::string& path, bool background) {
    // Scripted shots are written here and now, straight to their path (which may be a device such as /dev/null).
    auto save = [&](const char* what, const std::string& to, u32 w, u32 h, std::vector<u32> px) {
        if (background) pictures_.push(what, to, w, h, std::move(px));
        else if (write_host_file(to, encode_png(w, h, px))) LOG_INFO("%s saved: %s", what, to.c_str());
    };
    // Normally the game area only (comparison shots); GT3R_PHONE: the whole
    // window, side bars and touch controls included.
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    if (phone_sim_) {
        SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode);
        SDL_SetRenderLogicalPresentation(renderer_, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    }
    SDL_Surface* shot = SDL_RenderReadPixels(renderer_, nullptr);
    if (phone_sim_) SDL_SetRenderLogicalPresentation(renderer_, lw, lh, mode);
    if (!shot) return;
    SDL_Surface* rgba = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(shot);
    if (!rgba) return;
    std::vector<u32> px(size_t(rgba->w) * rgba->h);
    for (int y = 0; y < rgba->h; ++y)
        std::memcpy(&px[size_t(y) * rgba->w], static_cast<u8*>(rgba->pixels) + size_t(y) * rgba->pitch, size_t(rgba->w) * 4);
    const u32 pw = u32(rgba->w), ph = u32(rgba->h);
    SDL_DestroySurface(rgba);
    save("Screenshot", path, pw, ph, std::move(px));
#if GT3R_XR
    // A stereo frame: the two eyes side by side as <path>-eyes.png (the shot above is the HUD).
    if (xr_ && xr_->stereo_submitted()) {
        SDL_Texture* prev = SDL_GetRenderTarget(renderer_);
        const xr::Eye& e0 = xr_->eye(0);
        const int w = e0.width, h = e0.height;
        std::vector<u32> both(size_t(w) * 2 * size_t(h));
        for (int i = 0; i < 2; ++i) {
            SDL_SetRenderTarget(renderer_, xr_->eye(i).canvas);
            SDL_Surface* s = SDL_RenderReadPixels(renderer_, nullptr);
            SDL_Surface* c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : nullptr;
            if (s) SDL_DestroySurface(s);
            if (!c) continue;
            for (int y = 0; y < std::min(h, c->h); ++y)
                std::memcpy(&both[size_t(y) * size_t(w) * 2 + size_t(i) * size_t(w)],
                            static_cast<u8*>(c->pixels) + size_t(y) * size_t(c->pitch), size_t(std::min(w, c->w)) * 4);
            SDL_DestroySurface(c);
        }
        SDL_SetRenderTarget(renderer_, prev);
        size_t dot = path.rfind('.');
        std::string eyes = (dot == std::string::npos ? path : path.substr(0, dot)) + "-eyes.png";
        save("Eyes", eyes, u32(w) * 2, u32(h), std::move(both));
    }
#endif
}

// GT3R_POINTER_SCRIPT="wait:60;move:320 200;click:320 200;wheel:-1 320 272;drag:300 280 200 280;tap:100 100;rclick:5 5"
// Steps run in order, `wait:<frames>` between them; coordinates are UI units. move / click /
// drag / wheel / rclick are the mouse (as the VR pointer sends them), tap a finger, and
// pinch:<x> <y> <from> <to> two fingers centred on (x, y) moving from `from` to `to` units apart.
void App::pointer_script() {
    static const bool parsed = [this] {
        if (const char* env = SDL_getenv("GT3R_POINTER_SCRIPT"))
            for (std::string_view step : split(env, ';'))
                if (!trim(step).empty()) pointer_steps_.emplace_back(trim(step));
        return true;
    }();
    (void)parsed;
    auto dispatch = [this](const SDL_Event& e) {
        if (updates().dialog_open()) updates().dialog_event(*this, e);
        else screen_event(e);
    };
    auto motion = [&](float x, float y, bool held) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = x, e.motion.y = y;
        e.motion.xrel = x - pointer_x_, e.motion.yrel = y - pointer_y_;
        e.motion.state = held ? SDL_BUTTON_LMASK : 0;
        dispatch(e);
        pointer_x_ = x, pointer_y_ = y, pointer_shown_ = true;
    };
    auto button = [&](float x, float y, bool down, Uint8 which = SDL_BUTTON_LEFT) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = which;
        e.button.down = down;
        e.button.clicks = 1;
        e.button.x = x, e.button.y = y;
        dispatch(e);
    };
    while (pointer_step_ < pointer_steps_.size()) {
        if (pointer_wait_ > 0) {
            --pointer_wait_;
            return;
        }
        const std::string& step = pointer_steps_[pointer_step_++];
        if (step.rfind("wait:", 0) != 0) LOG_INFO("Pointer script (frame %d): %s", frame_, step.c_str());
        size_t colon = step.find(':');
        std::string verb = step.substr(0, colon);
        float a[4] = {};
        if (colon != std::string::npos)
            std::sscanf(step.c_str() + colon + 1, "%f %f %f %f", &a[0], &a[1], &a[2], &a[3]);
        if (verb == "wait") pointer_wait_ = std::max(0, int(a[0]));
        else if (verb == "move") motion(a[0], a[1], false);
        else if (verb == "click") motion(a[0], a[1], false), button(a[0], a[1], true), button(a[0], a[1], false);
        else if (verb == "rclick") button(a[0], a[1], true, SDL_BUTTON_RIGHT), button(a[0], a[1], false, SDL_BUTTON_RIGHT);
        else if (verb == "drag") {
            motion(a[0], a[1], false);
            button(a[0], a[1], true);
            for (int i = 1; i <= 8; ++i) motion(a[0] + (a[2] - a[0]) * float(i) / 8, a[1] + (a[3] - a[1]) * float(i) / 8, true);
            button(a[2], a[3], false);
        } else if (verb == "wheel") {
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_WHEEL;
            e.wheel.y = a[0];
            e.wheel.mouse_x = a[1], e.wheel.mouse_y = a[2];
            dispatch(e);
        } else if (verb == "tap") {
            SDL_Event e{};
            e.type = SDL_EVENT_FINGER_DOWN;
            e.tfinger.touchID = 1, e.tfinger.fingerID = 1;
            e.tfinger.x = a[0], e.tfinger.y = a[1];
            dispatch(e);
            e.type = SDL_EVENT_FINGER_UP;
            dispatch(e);
            pointer_shown_ = false;
        } else if (verb == "pinch") {
            auto finger = [&](Uint32 type, SDL_FingerID id, float spread) {
                SDL_Event e{};
                e.type = type;
                e.tfinger.touchID = 1, e.tfinger.fingerID = id;
                e.tfinger.x = a[0] + (id == 1 ? -spread : spread) / 2, e.tfinger.y = a[1];
                dispatch(e);
            };
            finger(SDL_EVENT_FINGER_DOWN, 1, a[2]);
            finger(SDL_EVENT_FINGER_DOWN, 2, a[2]);
            for (int i = 1; i <= 8; ++i)
                for (SDL_FingerID id : {1, 2}) finger(SDL_EVENT_FINGER_MOTION, id, a[2] + (a[3] - a[2]) * float(i) / 8);
            finger(SDL_EVENT_FINGER_UP, 1, a[3]);
            finger(SDL_EVENT_FINGER_UP, 2, a[3]);
            pointer_shown_ = false;
        } else if (verb == "blur" || verb == "focus") { // the window losing / regaining the focus, through App::event
            SDL_Event e{};
            e.type = verb == "blur" ? SDL_EVENT_WINDOW_FOCUS_LOST : SDL_EVENT_WINDOW_FOCUS_GAINED;
            e.window.windowID = SDL_GetWindowID(window_);
            pushing_scripted_ = true; // (past a windowless run's filter of the player's input)
            SDL_PushEvent(&e);
            pushing_scripted_ = false;
        } else if (verb == "keydown" || verb == "keyup") { // a keyboard key by its SDL name, through App::event
            const SDL_Scancode code = SDL_GetScancodeFromName(step.c_str() + std::min(colon, step.size() - 1) + 1);
            if (code == SDL_SCANCODE_UNKNOWN) {
                LOG_WARN("GT3R_POINTER_SCRIPT: unknown key in '%s'", step.c_str());
                continue;
            }
            SDL_Event e{};
            e.type = verb == "keydown" ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            e.key.windowID = SDL_GetWindowID(window_);
            e.key.scancode = code;
            e.key.key = SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false);
            e.key.down = verb == "keydown";
            pushing_scripted_ = true; // (as blur and focus)
            SDL_PushEvent(&e);
            pushing_scripted_ = false;
        } else if (verb == "quit") { // the window's close button
            SDL_Event e{};
            e.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&e);
        } else if (verb == "background" || verb == "foreground") { // a phone's app switch, as the race screen hears of it
            SDL_Event e{};
            e.type = verb == "background" ? SDL_EVENT_WILL_ENTER_BACKGROUND : SDL_EVENT_DID_ENTER_FOREGROUND;
            dispatch(e);
        } else {
            LOG_WARN("GT3R_POINTER_SCRIPT: unknown step '%s'", step.c_str());
        }
    }
}

#if GT3R_XR
void App::set_xr_settings(const xr::Settings& s) {
    if (!xr_) return;
    xr_->set_settings(s);
    s.save(config_);
    save_config();
}

// The right controller points at the virtual screen (menus, movies; not while racing in 3D):
// a dot follows it and the trigger clicks, as mouse events (of kXrPointerMouse, ui.h) in UI
// coordinates.
void App::xr_pointer() {
    // Already in UI coordinates: routed like App::event's pointer events after their conversion.
    auto dispatch = [this](const SDL_Event& e) {
        if (updates().dialog_open()) updates().dialog_event(*this, e);
        else screen_event(e);
    };
    float u = 0, v = 0;
    bool pressed = false;
    const bool on = xr_->pointer(u, v, pressed);
    if (!on) {
        if (xr_pointer_down_) { // released off the screen
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.which = kXrPointerMouse;
            e.button.x = xr_pointer_x_, e.button.y = xr_pointer_y_;
            dispatch(e);
        }
        xr_pointer_on_ = xr_pointer_down_ = false;
        xr_->set_a_clicks(false);
        ui_->set_pointer(false, 0, 0);
        return;
    }
    float x = 0, y = 0;
    canvas_to_ui(u, v, x, y);
    if (!xr_pointer_on_ || x != xr_pointer_x_ || y != xr_pointer_y_) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.which = kXrPointerMouse;
        e.motion.x = x, e.motion.y = y;
        e.motion.xrel = xr_pointer_on_ ? x - xr_pointer_x_ : 0;
        e.motion.yrel = xr_pointer_on_ ? y - xr_pointer_y_ : 0;
        e.motion.state = xr_pointer_down_ ? SDL_BUTTON_LMASK : 0;
        dispatch(e);
    }
    xr_pointer_on_ = true;
    xr_pointer_x_ = x, xr_pointer_y_ = y;
    if (pressed != xr_pointer_down_) {
        SDL_Event e{};
        e.type = pressed ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.which = kXrPointerMouse;
        e.button.down = pressed;
        e.button.clicks = 1;
        e.button.x = x, e.button.y = y;
        dispatch(e);
        xr_pointer_down_ = pressed;
    }
    // A clicks what the page would take a click on (as last drawn); buttons and tabs under the
    // pointer highlight.
    const bool clickable = updates().dialog_open() ? updates().dialog_clickable(x, y)
                                                   : !screens_.empty() && screens_.back()->clickable(x, y);
    xr_->set_a_clicks(clickable);
    ui_->set_pointer(true, x, y);
}

// Canvas pixels -> UI units through the canvas's logical presentation (layout_ui).
void App::canvas_to_ui(float u, float v, float& x, float& y) {
    x = u * float(xr_->canvas_width()), y = v * float(xr_->canvas_height());
    SDL_Texture* prev = SDL_GetRenderTarget(renderer_);
    SDL_SetRenderTarget(renderer_, xr_->canvas());
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_FRect lr{};
    if (SDL_GetRenderLogicalPresentation(renderer_, &lw, &lh, &mode) && mode != SDL_LOGICAL_PRESENTATION_DISABLED &&
        lw > 0 && lh > 0 && SDL_GetRenderLogicalPresentationRect(renderer_, &lr) && lr.w > 0 && lr.h > 0) {
        x = (x - lr.x) * float(lw) / lr.w;
        y = (y - lr.y) * float(lh) / lr.h;
    }
    SDL_SetRenderTarget(renderer_, prev);
}

// The mouse on the desktop's window, which shows the canvas whole (xr::Session::mirror_to): the
// offscreen renderer leaves its events in window units.
void App::mirror_pointer(SDL_Event& e) {
    float* x = nullptr;
    float* y = nullptr;
    if (e.type == SDL_EVENT_MOUSE_MOTION) x = &e.motion.x, y = &e.motion.y;
    else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) x = &e.button.x, y = &e.button.y;
    else if (e.type == SDL_EVENT_MOUSE_WHEEL) x = &e.wheel.mouse_x, y = &e.wheel.mouse_y;
    else return;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    if (ww <= 0 || wh <= 0) return;
    const SDL_FRect r = xr::fit_picture(xr_->canvas_width(), xr_->canvas_height(), float(ww), float(wh), false);
    canvas_to_ui((*x - r.x) / r.w, (*y - r.y) / r.h, *x, *y);
}
#endif

std::string App::music_folder() const {
    const std::string f = config_.get("music", "folder").value_or("");
    return f.empty() ? default_music_dir() : f;
}

bool App::music_folder_chosen() const { return !config_.get("music", "folder").value_or("").empty(); }

void App::set_music_folder(const std::string& path) {
    // The game's own folder picked in a picker (Android's and iOS's show it) is the default.
    if (path.empty() || race::same_folder(path, default_music_dir())) config_.remove("music", "folder");
    else config_.set("music", "folder", path);
    save_config();
    follow_music_folder(false);
}

void App::follow_music_folder(bool rescan) {
    const std::string folder = music_folder();
    music_access_ = platform::music_access(folder, data_dir_);
    if (!music_.set_folder(music_access_ ? folder : std::string()) && rescan) music_.look_again();
}

std::string App::save_folder() const { return game::save_folder(); }

bool App::save_folder_chosen() const { return game::save_folder_chosen(); }

bool App::set_save_folder(const std::string& path, game::SaveFolderCopy* copied) {
    // The user data folder picked in a picker (Android's and iOS's show it) is the default.
    const bool own = path.empty() || game::same_save_folder(path, data_dir_);
    const std::string from = save_folder(), to = own ? data_dir_ : path;
    if (copied) *copied = {};
    if (game::same_save_folder(from, to)) return true;
    const game::SaveFolderCopy c = game::copy_save_folder(from, to);
    if (copied) *copied = c;
    if (!c.ok) {
        LOG_WARN("Save folder: could not copy the saves and replays into %s: %s", to.c_str(), SDL_GetError());
        return false;
    }
    LOG_INFO("Save folder: %s (%d saves, %d replays copied in)", to.c_str(), c.saves, c.replays);
#if defined(SDL_PLATFORM_ANDROID)
    // The access to a picked folder the game leaves.
    if (const std::string old = platform::document_tree_of(from); !old.empty() && old != platform::document_tree_of(to))
        pictures_.finish(), platform::forget_document_tree(old); // (pictures on their way there first)
#endif
    if (own) config_.remove("saves", "folder");
    else config_.set("saves", "folder", path);
    save_config();
    game::set_save_folder(own ? std::string() : path);
    game::close_gt_mode(); // its session and save library are the other folder's
    return true;
}

bool App::save_folder_reachable() const {
    if (!save_folder_chosen()) return true;
    const std::string dir = save_folder();
#if defined(SDL_PLATFORM_ANDROID)
    if (const std::string tree = platform::document_tree_of(dir); !tree.empty())
        return platform::document_tree_access(tree) && host_is_directory(tree);
#endif
    return host_is_directory(dir);
}

bool App::show_song() const { return to_lower(config_.get("music", "show_song").value_or("on")) != "off"; }

bool App::screen_presence(PresenceText& t) {
    for (auto it = screens_.rbegin(); it != screens_.rend(); ++it)
        if ((*it)->presence(*this, t)) return true;
    return false;
}

void App::shutdown() {
    flight_recorder::record("app", "shutdown");
    if (benchmark_ && !benchmark_->write_result(*this)) LOG_ERROR("Benchmark: could not write %s", benchmark_->config().output_path.c_str());
    if (profile_report_on_exit_ && global_profiler().frame_count() > 0)
        LOG_INFO("\n%s", global_profiler().format_report().c_str());
    music_.cancel(); // a folder scan's thread reads files through SDL
    achievements.shutdown();
    discord_status().shutdown(); // clears the Discord status
    remember_race_scale();
    // The device test's copy ended before its result (the player stopped it, the window closed): a stop, not a failure.
    if (device_runner_ && !device_runner_->done()) device_runner_->stop();
    if (input_) save_config();
    clear_screens(pending_); // (above the stack's: first)
    clear_screens(screens_);
    close_disc();
    thermal_monitor_.close();
    audio_.reset();
    input_.reset();
    ui_.reset();
    pictures_.finish(); // (before the GPU goes: a lost one may not let go)
    if (dialog_mutex_) SDL_DestroyMutex(dialog_mutex_);
#if GT3R_XR
    xr_.reset(); // its canvases and swapchains before the renderer and the device
#endif
    gamma_pass_.reset();
    if (gpu_) gpu_.reset(); // destroys the 2D renderer too
    else if (renderer_) SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
    if (window_) SDL_DestroyWindow(window_);
    SDL_Quit();
}

} // namespace gt3r
