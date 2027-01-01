#pragma once

#include "achievements/client.h"
#include "app/benchmark.h"
#include "overlay/overlay.h"
#include "app/screen_touch_overlay.h"
#include "app/shader_wait.h"
#include "app/ui.h"
#include "audio/audio_engine.h"
#include "base/config.h"
#include "disc/disc.h"
#include "formats/picture_writer.h"
#include "game/save_folder.h"
#include "input/input_manager.h"
#include "platform/aspect.h"
#include "platform/display_insets.h"
#include "platform/file_window.h"
#include "platform/memory_usage.h"
#include "platform/recent_discs.h"
#include "platform/thermal.h"
#include "race/cinema_scene.h"
#include "race/custom_music.h"
#include "race/interp.h"
#include "render/car_reflections.h"
#include "render/detail_budget.h"
#include "render/device_test_run.h"
#include "render/dynamic_scale.h"
#include "render/gamma_pass.h"
#include "render/gpu_context.h"
#include "render/race_timing.h"
#include "render/thermal_governor.h"
#include "render/video_settings.h"
#include "vfs/pcsx2_relister.h"
#include "vfs/vfs.h"
#include "xr/xr_session.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gt3r {

class App;
struct PresenceText; // app/presence.h

class Screen {
public:
    virtual ~Screen() = default;
    virtual void update(App& app, double dt) = 0;
    virtual void render(App& app, Ui& ui) = 0;
    virtual void on_event(App&, const SDL_Event&) {}
    // Screens that consume raw input (rebinding) disable menu navigation.
    virtual bool wants_menu_input() const { return true; }
    virtual bool uses_photo_keys() const { return false; }
    // Menu input from any device (InputManager::any_device_pad) instead of player 1's pad alone:
    // our Settings, so a preset or bindings that leave player 1's controller dead can be undone
    // with any controller or the keyboard.
    virtual bool menu_input_any_device() const { return false; }
    // On-screen touch controls for this screen (phones/tablets): menu
    // navigation by default; screens that drive a car return Driving.
    virtual TouchLayout touch_layout() const { return landscape_ui() ? TouchLayout::None : TouchLayout::Menu; }
    // Ours: the menu layout's L1 / R1 / SELECT / START (TouchControls::set_menu_top_row). Pages that
    // never read them return false.
    virtual bool touch_top_row() const { return true; }
    // Ours: the driving layout's ghost and racing line buttons (TouchControls::set_switches): those the run has
    // something to show or hide for.
    virtual TouchSwitches touch_switches() const { return {}; }
    // Ours: the controls fade out while nobody touches them (TouchControls::set_fade): a race
    // that is only watched (replays, demonstrations).
    virtual bool touch_fades() const { return false; }
    // Our own frontend screens (setup, hub, settings) lay out to the whole
    // window instead of the letterboxed 640x360 space: Ui::width()/height()
    // vary, Ui::safe() is the area clear of display cutouts and rounded
    // corners, and Ui::touch() asks for finger-sized targets (see App::layout_ui; App::finger_ui).
    virtual bool adaptive_ui() const { return false; }
    // The game's own screens (its menus, races, movies) lay out to the game area of Settings ->
    // Display -> Aspect ratio (App::aspect): Ui::width() is 640 (16:9), 480 (4:3) or the
    // window's shape, Ui::height() 360. Other screens keep the 640x360 space.
    virtual void cancel_contact() {}
    virtual bool landscape_ui() const { return false; } // Revisited pages with device-specific density
    virtual bool follows_aspect() const { return false; }
    // The startup update dialog (app/updates.h) may open over this screen: the main menu, the
    // first-run screen and the game's title menu.
    virtual bool update_prompts() const { return false; }
    // A file dropped on the window: true when this screen takes it (the Mods screen takes .zip
    // archives) and gets it as an SDL_EVENT_DROP_FILE; otherwise it opens as a disc image.
    virtual bool takes_dropped_file(const std::string&) const { return false; }
    // Whether a click at (x, y), UI units, would act on something (a button, a tab, a row): in a
    // headset, A pressed there clicks it as the trigger does; elsewhere A is the pad's Cross
    // (App::xr_pointer). Screens without pointer input keep the default.
    virtual bool clickable(float, float) const { return false; }
    // The Discord status while this screen is on top (app/presence.h): fills `t` and returns
    // true, or returns false to let the screen below say.
    virtual bool presence(App&, PresenceText&) { return false; }
    // [video] settings changed while this screen is on top, without a restart (the device test switches them between
    // its samples): the screen takes again the ones it reads live.
    virtual void video_settings_changed(App&) {}
    // An update waits for the next picture (a load that shows one first): it is drawn at once, also in a minimized window.
    virtual bool waits_for_picture() const { return false; }
};

class App {
public:
    bool init(int argc, char** argv);
    SDL_AppResult iterate();
    SDL_AppResult event(const SDL_Event& e);
    void shutdown();

    // The Discord status from the screens (Screen::presence), top first: false when none says.
    bool screen_presence(PresenceText& t);

    // Opens a disc image and remembers it in the config. Returns an error
    // message on failure, empty on success.
    std::string open_disc(const std::string& path);
    void close_disc();
    void show_open_dialog();
    // Opens `path` on the next frame, like a file picked in the dialog: on
    // success the screen stack restarts (hub + game start) for the new disc.
    void request_disc(const std::string& path) { set_dialog_result(path); }
    // The disc library: [game] recent1..N, most recent first (see platform/recent_discs.h).
    std::vector<std::string> recent_discs() const;
    // A library path's disc is there to open: a URI (which cannot be checked cheaply) or a file that exists.
    static bool disc_available(const std::string& path);
    void forget_recent_disc(const std::string& path);
    // What a library image is, as of when it was last opened (nullopt: not opened by this version yet).
    std::optional<platform::DiscRecord> disc_record(const std::string& path) const;
    // The path of the last disc image that failed to open (empty after a success).
    const std::string& failed_disc_path() const { return failed_disc_path_; }

    // Desktop window mode, remembered as [video] fullscreen (F11 toggles).
    bool fullscreen() const;
    void set_fullscreen(bool on);
    // The display log and replay benchmark use the same settings as a race, including this GPU's Automatic choices.
    render::VideoSettings video_settings() const;
    // A "Display:" log line: the window, the 3D scale and the [video] settings that change the
    // picture or its cost (render/video_settings.h), when it differs from the last one written.
    // At the start, after the fullscreen mode changes, from Settings' Display page and as a race
    // draws its first frame.
    void log_display();
    void begin_race_load(const std::string& course) { memory_log_.entering(course); }

    // [video] frame_rate_target = 30 | 60 | 90 | 120 | unlimited.
    render::FrameRateTarget frame_rate_target() const;
    void set_frame_rate_target(render::FrameRateTarget target);
    void set_thermal_control(bool on);
    void set_vsync(bool on);
    // [video] show_fps = on | off (default off): the frame rate in a corner of the screen, over
    // every screen (App::draw_fps).
    bool show_fps() const { return show_fps_; }
    void set_show_fps(bool on);
    // [video] gamma = 0.5..2.0 (default 1): the whole picture through out = in ^ (1 / gamma)
    // (render/gamma_pass.h); 1 draws GT3's colours unchanged. Needs the 3D renderer; not in VR.
    float gamma() const { return gamma_; }
    void set_gamma(float g);
    bool gamma_available() const;
    // [video] aspect = 16:9 (default) | 4:3 | fill: the game area's shape (platform/aspect.h).
    // Always 16:9 in VR (the headset's virtual screen).
    platform::Aspect aspect() const;
    void set_aspect(platform::Aspect a);
    // Ours: an aspect the game area takes for now instead of the setting (Super Sampled PS2's
    // 4:3 in replays), never saved; nothing: the setting's again.
    void set_aspect_override(std::optional<platform::Aspect> a) { aspect_override_ = a; }
    // [video] car_detail = original | high | full (default full, high on phones and tablets; without it the earlier
    // full_car_detail = on is full, off original): GT3's models by size on screen (race::car_lod); more cars with their
    // full-detail models and textures while the frame rate holds (render/detail_plan.h); every car's at any distance.
    // Read when a race starts.
    render::CarDetail car_detail() const;
    // [video] car_reflection_method = auto | pixel | triangle (default auto): the cars' reflections weighted per pixel or
    // per triangle (render/car_reflections.h). The GPU context gets a stencil at the start where it asks for per pixel.
    render::CarReflections car_reflections() const;
    // The cars are built with their reflections per pixel (CarModelOptions::frame_alpha_reflection): the setting asks for
    // it and the GPU context has a stencil. Read as cars load (a race's as it starts, the menus' as each is shown).
    bool per_pixel_reflections() const;
    // [video] texture_compression = on | off (default off): GPU block-compress large (>= 512x512) model textures.
    bool texture_compression() const;
    void set_texture_compression(bool on);
    // [video] scenery_sort = auto | on | off (render/video_settings.h): taken by the renderer at once.
    render::ScenerySort scenery_sort() const;
    void set_scenery_sort(render::ScenerySort s);
    // [video] generate_mod_lods = on | off (default off): auto-generate LOD 1/2 for single-LOD high-poly .glb mod cars.
    bool generate_mod_lods() const;
    // How much detail the race view's picture may have; null in scripted runs, whose pictures must not depend on the time.
    render::DetailBudget* detail_budget() {
        return auto_shot_path_.empty() && !windowless_ && !device_testing() ? &detail_ : nullptr;
    }
    // [video] showroom_wheels = on | off (default on, off on phones and tablets): close cars'
    // rims and tyres as the menus draw them (CarModelOptions::showroom_car); off: GT3's race
    // wheels. Read when a race starts.
    bool showroom_wheels() const;
    // [video] depth_of_field = off | standard | high (default off on phones and tablets, high
    // elsewhere): replays' depth of field, none, with GT3's own small pictures, or with pictures
    // built at this one's resolution (DrawOptions::DepthOfField). Read when a race starts.
    std::string depth_of_field() const;
    // [video] sharp_menu_models = on | off (default on): the menus' 3D models at
    // the screen's resolution (menu::MenuCanvas); off: in the game's 640 x 448 page. Phones and
    // tablets keep models with depth of field in the page either way.
    bool sharp_menu_models() const;
    // The size in pixels of the menus' page on the screen, for the models; 0 x 0 when they stay
    // in the page.
    SDL_Point menu_model_size() const;
    // [video] dynamic_resolution = on | off (default on phones, tablets and calibrated Auto): the 3D resolution
    // drops (down to 50%, or 35% if the benchmark allows it) when the GPU cannot keep up and climbs up to [video]
    // render_scale, or with auto the screen's full resolution (render::DynamicScale). Fixed for
    // --shot and --render-scale runs.
    bool dynamic_resolution() const;
    void set_dynamic_resolution(bool on);
    // The dynamic scale now in use, or null when off.
    const render::DynamicScale* dynamic_scale() const { return dyn_on_ ? &dyn_ : nullptr; }
    // The dynamic resolution keeps its scale while on (photo mode's accumulation: every picture of
    // its mean the same size).
    void hold_render_scale(bool on) { hold_scale_ = on; }
    // Video export: vsync and the frame limit off while on, so frames are drawn as fast as
    // they build; off puts back the settings' vsync and frame limit. (Not with a headset or
    // windowless, whose pacing is their own.)
    void set_unpaced(bool on);
    // Super Sampled PS2: the app's frames held to about `hz` (every Nth refresh nearest it; 0: as
    // the settings say). frame_rate_cap: the rate they are held to (0: none).
    void set_frame_cap(double hz);
    double frame_rate_cap() const;
    // Races: the dynamic scale a race reaches is where the next launch or calibrated race starts ([video]
    // dynamic_start), so a phone that holds full resolution starts there and a slow one does
    // not start too high. Only with 3D resolution on Auto (a manual setting starts at its own
    // value); cleared when 3D resolution or dynamic resolution change. note_race_frame: every race frame,
    // with whether to judge its pace. remember_race_scale: when a race ends and when the app goes to the background.
    void note_race_frame(bool playing);
    std::string race_perf_details();
    void remember_race_scale();
    // Applies [video] render_scale (after the setting changed).
    void apply_render_scale();
    float automatic_render_scale() const;

    // The device test (render/device_test.h, docs/dev/RENDERING.md "Device test"): a copy of the game measures this
    // device on a section of a race and picks what the Automatic graphics settings mean on it (MSAA, car detail, car
    // reflections, lighting, ray tracing, and the start and floor of dynamic resolution). A manual setting always wins.
    // start_device_test: Settings -> Display -> Performance benchmark.
    void start_device_test(render::device_test::Mode mode = render::device_test::Mode::Recommend);
    struct DeviceTestStatus {
        bool running = false, done = false, failed = false, stopped = false;
        std::string text; // what it is doing, or how it ended
    };
    DeviceTestStatus device_test_status() const;
    // The last result for this GPU (null: none), and the GPU it names ("Apple M1 Max"; the driver's word left out).
    const render::device_test::FileState* device_test_result(
        render::device_test::Mode mode = render::device_test::Mode::Recommend) const;
    std::string device_test_gpu() const;
    // The result's settings the player chose by hand, which win over it: how many, and using the result's instead.
    int device_test_hand_set() const;
    void use_device_result();
    // The test's choice for a [video] key on this device; nullopt when the player set the key or there is no result.
    std::optional<std::string> device_value(const std::string& key) const;
    // Whether the player chose [video] `key` (missing or "auto": Automatic), and what Automatic is here: the test's value, else
    // `otherwise`.
    bool set_by_hand(const std::string& key) const;
    std::string automatic_value(const std::string& key, const std::string& otherwise) const;
    int msaa() const;
    // [video] car_reflections = auto | on | off (Automatic uses the device test's choice, else on).
    bool car_reflections_on() const;
    // This process is the test's copy (--device-test <file>).
    bool device_testing() const { return !device_test_file_.empty(); }
    // The test's copy: its race is under way (the race screen, after warping to the moment); `rewind` puts it back to its
    // section's start. Then each frame, what it ran of the race.
    void device_test_ready(std::function<void()> rewind);
    void device_test_race(const render::device_test::RaceTime& t) { device_race_ = t; }

    void push(std::unique_ptr<Screen> s) { pending_.push_back(std::move(s)); }
    void pop() { ++pops_; }
    void quit() { quit_ = true; }
    void save_config();
    // The GPU builds the optional lighting and spray passes' pipelines in the background when the config uses them
    // ([video] lighting_shading, tire_spray: race/cinema_scene.h), so a race does not wait for them: at startup and as
    // those settings change.
    void prepare_rendering_passes();
    // The optional passes as the config chooses them, with the device test's Automatic lighting and ray tracing where the
    // player set none (app/device_test.cpp).
    race::RenderingPasses rendering_passes() const;
    // The test's copy offers its ray tracing trial: the race's models keep their triangles to trace (set_ray_tracing).
    bool device_test_ray_tracing() const { return device_testing() && device_test_rt_; }

    Disc* disc() { return disc_.get(); }
    overlay::Host overlays;
    gt3r::ra::Client achievements;
    Vfs* vfs() { return vfs_.get(); }
    InputManager& input() { return *input_; }
    // A race calls this on each frame the players drive (not paused, not a replay): with mouse
    // steering on, the cursor is kept in view and in the window (App::idle_cursor).
    void note_driving() { driving_ = true; }
    AudioEngine& audio() { return *audio_; }
    IniDocument& config() { return config_; }
    TouchOverlay& touch() { return touch_; }
    const MenuInput& menu() const { return menu_; }
    MenuInput& menu() { return menu_; }
    SDL_Renderer* renderer() { return renderer_; }
    SDL_Window* window() { return window_; }
    // A scripted run without a window (platform/windowless.h, docs/dev/TESTING.md "Scripted runs").
    bool windowless() const { return windowless_; }
    // The UI as laid out for the frame being drawn (the last one while screens update).
    const Ui& ui() const { return *ui_; }
    // Frames drawn so far (counted after each one).
    int frame() const { return frame_; }
    // Shared SDL_GPU device for 3D views; nullptr when running 2D-only.
    render::GpuContext* gpu() { return gpu_.get(); }
#if GT3R_XR
    // The VR headset session (docs/dev/VR.md); nullptr without a headset. The 2D renderer then
    // draws into its canvases: screens may draw a stereo frame while driving.
    xr::Session* xr() { return xr_.get(); }
    void set_xr_settings(const xr::Settings& s);
#endif
    // Phone and tablet sizing: mobile builds, or GT3R_PHONE on the desktop (not in a headset).
    bool touch_ui() const { return touch_ui_; }
    // Finger-sized targets in our screens (Ui::touch): a touch screen while player 1 has no controller. With one
    // connected, the rows and buttons keep the desktop's density (the text keeps the touch screen's size).
    // Window area (window coordinates) clear of display cutouts and, on
    // phones, the rounded screen corners.
    SDL_FRect safe_area_window() const;
    bool finger_ui() const {
        return touch_ui_ && menu_devices_.current(true, input_ && input_->kind(0) != DeviceKind::Keyboard) == MenuDevice::Touch;
    }
    const std::string& data_dir() const { return data_dir_; }
    std::string mods_dir() const { return data_dir_ + "mods"; }
    // The save folder (game/save_folder.h): [saves] folder, by default the user data folder;
    // with a trailing separator. GT Mode's saves/ and the replays/ are there.
    std::string save_folder() const;
    PictureWriter& pictures() { return pictures_; }
    bool save_folder_chosen() const; // [saves] folder is set (not the user data folder)
    // Moves to another save folder ("": the user data folder): the saves and replays are copied
    // in where it has none (game::copy_save_folder), then it is used and kept in the config, and
    // GT Mode starts again from its saves. False (nothing changed) when they could not be
    // copied or the folder cannot be written. `copied`: what was copied.
    bool set_save_folder(const std::string& path, game::SaveFolderCopy* copied = nullptr);
    // Whether the chosen save folder can be used now (Android: the game keeps its access and
    // its provider is there; elsewhere: it is there). True for the user data folder.
    bool save_folder_reachable() const;
    // The player's own race music (race/custom_music.h): [music] folder, by default the user data
    // folder's music/ (made at the first start, so the Files app shows it on phones). Scanned at
    // start, when the folder changes and when the app comes back to the foreground.
    race::MusicLibrary& music_library() { return music_; }
    std::string default_music_dir() const { return data_dir_ + "music/"; }
    std::string music_folder() const; // [music] folder, or default_music_dir()
    bool music_folder_chosen() const;  // [music] folder is set (not the default)
    void set_music_folder(const std::string& path); // empty: the default; saved, scanned
    // The game may read the music folder (platform/music_folder.h: Android's permission to read
    // audio files, which the player can turn off in its settings), as of the last follow.
    bool music_access() const { return music_access_; }
    // Points the library at the music folder, or at none without access: that keeps the playlist
    // (as for a folder that is gone), where an unreadable folder could look empty and drop the
    // player's songs from it. `rescan`: read the folder again when it is the same.
    void follow_music_folder(bool rescan);
    // [music] show_song = on | off (default on): the race song on the pause screen (with L1 / R1
    // to skip) and for a moment after a skip.
    bool show_song() const;
    // Scans the mods folder again (after an install, a removal or a visit to the file manager),
    // or turns a mod on or off and keeps that in the config; the game's next start (title menu,
    // GT Mode, arcade) has the mods as they are now.
    void rescan_mods(std::vector<gt3r::ModInfo>* scanned = nullptr);
    // Refresh shader passes and Lua overlays when the disc or its mods change.
    void apply_mod_effects();
    void set_mod_enabled(const std::string& id, bool enabled);
    // Set by the async file dialog callback; consumed on the main thread.
    void set_dialog_result(std::string path);
    const std::string& last_error() const { return last_error_; }
    // The game's language code (Vfs::language, disc/region.h): its menu/<code>/ and
    // race/<code>/ folder ("US", "JP", "BR", "FR", ...).
    std::string language() const;
    // Each region keeps its own choice in the config: [gt3menu] lang (NTSC-U), lang_jp, lang_eu.
    std::string language_key() const;
    // Whether the region's language was chosen (GT3R_LANG, or one of languages() in the
    // config): PAL asks at the first start until it is.
    bool language_chosen() const;
    // Chooses the language (one of languages(); others are ignored) and keeps it in the config.
    void set_language(const std::string& code);
    // The game's start: the opening movie (unless `movie` is false: another disc picked from
    // the library goes straight on), then the title menu; first the language page on a PAL
    // disc whose language was not chosen yet.
    void push_game_start(bool movie = true);
    // The languages the disc runs in (disc/region.h playable_languages): NTSC-U US, NTSC-J
    // JP, PAL BR, FR, GR, IT, SP.
    std::vector<std::string> languages() const;

private:
    void apply_screen_changes();
    // `background`: written by pictures_ while the game goes on; else the file is there on return.
    void save_screenshot(const std::string& path, bool background = false);
    // The device test (app/device_test.cpp).
    std::string device_test_file_;       // the test's copy: its result file
    int device_test_w_ = 0, device_test_h_ = 0; // the test's copy: the game's window size in pixels
    int device_test_x_ = 0, device_test_y_ = 0; // ...and its place on the desktop (with device_test_at_)
    bool device_test_at_ = false;
    std::atomic<bool> device_test_stop_{false}; // the test's copy: the player pressed Esc or Back
    // The test's copy shown: the player's input never reaches its race; Esc or Back stops the test.
    static bool SDLCALL on_device_test_event(void* app, SDL_Event* e);
    std::unique_ptr<render::device_test::Runner> device_runner_;
    render::device_test::Launcher device_launcher_;
    render::device_test::FileState device_result_; // the last result, read at start and when a test ends
    render::device_test::FileState device_current_; // a measurement for comparison, never used to choose settings
    render::device_test::Mode device_mode_ = render::device_test::Mode::Recommend;
    std::string device_text_;            // this GPU and driver, as results name them
    bool device_test_rt_ = false;        // the test's copy: ray tracing is tried (the device runs the passes)
    u64 device_rt_seen_ = 0;             // the test's copy: GpuContext::ray_traced_frames at the frame before
    bool device_test_args(const std::vector<std::string>& args); // the copy's start: true when it is one
    void device_test_setup();            // the copy: after the GPU and the disc
    void device_test_frame(double cpu_ms, double gpu_ms);
    void device_test_scale(double frame_ms, double present_ms); // the copy's dynamic resolution, in the final passes
    render::device_test::RaceTime device_race_;
    bool device_test_dynamic_ = false;   // the test's copy: dynamic resolution runs in the final passes
    void poll_device_test();             // the game: each frame
    void load_device_result();
    void apply_device_result();
    // Sets the renderer's logical presentation and the Ui layout for the frame: the whole
    // window (`adaptive`), the game area (`game`: Screen::follows_aspect) or 640x360.
    void layout_ui(bool adaptive, bool game = false, bool landscape = false);
    void draw_phone_mask(); // GT3R_PHONE: cutout and rounded corners, for screenshots
    void open_saved_disc(const std::string& saved); // [game] disc, with fallbacks for old relative paths
    void apply_language(); // the opened disc's language from the config
    bool has_menus(Language l) const; // menu/<code>/ is on the disc
    std::vector<Language> playable() const; // languages() as Language values

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;     // owned by gpu_ when it exists
    std::unique_ptr<render::GpuContext> gpu_;
#if GT3R_XR
    std::unique_ptr<xr::Session> xr_;
    s64 xr_last_display_ = 0; // previous frame's display time (frame step)
    // The right controller's pointer on the virtual screen: mouse events to the screens.
    void xr_pointer();
    // A point of the canvas, (u, v) in 0..1 from the top left, in UI units.
    void canvas_to_ui(float u, float v, float& x, float& y);
    void mirror_pointer(SDL_Event& e);
    bool xr_pointer_on_ = false, xr_pointer_down_ = false;
    float xr_pointer_x_ = 0, xr_pointer_y_ = 0;
#endif
    // GT3R_POINTER_SCRIPT: scripted pointer events for tests and screenshots, in UI units and
    // routed as the VR pointer's are (docs/dev/PLATFORMS.md "Pointer scripts").
    void pointer_script();
    std::vector<std::string> pointer_steps_;
    size_t pointer_step_ = 0;
    int pointer_wait_ = 0;
    bool pointer_shown_ = false;
    float pointer_x_ = 0, pointer_y_ = 0;
    std::unique_ptr<Ui> ui_;
    gt3r::MenuDevices menu_devices_;
    std::unique_ptr<InputManager> input_;
    std::unique_ptr<AudioEngine> audio_;
    // Shared with what reads them on other threads (menu readers, disc streams, the texture export:
    // vfs/vfs.h): a disc closed while one is still read lasts until its reader goes.
    std::shared_ptr<Disc> disc_;
    std::shared_ptr<Vfs> vfs_;
    IniDocument config_;
    std::string data_dir_;
    std::string config_path_;
    MenuInput menu_;
    ShaderWait shader_wait_;                     // holds the game as it opens until its 3D pipelines are built
    void screen_event(const SDL_Event& e);       // to the screen on top, or the page that holds it (UI units)
    TouchOverlay touch_;
    race::MusicLibrary music_;
    Pcsx2Relister pcsx2_relister_; // (registered PCSX2 packs listed again after a scan of the mods)
    bool music_access_ = true;
    // The disc's race songs (with mods) to the library, to measure their loudness.
    void measure_disc_music();
    // After the mods change: their shaders, textures, paints, GT Mode data and music from now on.
    void reload_mods();
    std::vector<std::unique_ptr<Screen>> screens_;
    std::vector<std::unique_ptr<Screen>> pending_;
    int pops_ = 0;
    bool quit_ = false;
    memory::Log memory_log_;
    Uint64 last_ticks_ = 0;
    race::FramePacer pacer_; // with vsync: steps by the display's frame period (App::iterate)
    // Desktop: the mouse cursor hides over the window after a moment without mouse use and
    // comes back with the next move, click or wheel turn (App::idle_cursor).
    // While a player drives with mouse steering (note_driving, each frame) the cursor stays
    // in view and can't leave the window (a click outside it would take the game's focus).
    Uint64 mouse_used_ns_ = 0;
    bool cursor_hidden_ = false;
    bool driving_ = false, mouse_grabbed_ = false;
    void idle_cursor(Uint64 now);

    SDL_Mutex* dialog_mutex_ = nullptr;
    std::string dialog_result_;
#if defined(SDL_PLATFORM_ANDROID)
    platform::AndroidDiscPicker disc_picker_;
#endif
    std::string last_error_;
    std::string failed_disc_path_;

    PictureWriter pictures_; // F12's screenshots and photo mode's photos
    bool screenshot_requested_ = false;
    std::string auto_shot_path_; // --shot: capture after a few frames, then exit
    std::vector<int> shot_frames_;      // GT3R_SHOT_FRAMES
    // Windowless (platform/windowless.h): the window hidden and never presented, the player's
    // input dropped (on_event_filter), frames paced by --pace.
    bool windowless_ = false;
    std::atomic<bool> pushing_scripted_{false}; // a scripted event on its way through SDL_PushEvent
    static bool SDLCALL on_event_filter(void* app, SDL_Event* e);
    void wait_for_gpu(); // the frame's GPU work finished without a present
    void apply_pace(const std::vector<std::string>& args);
    void pace_frame(); // sleeps until the next frame's time
    Uint64 pace_ns_ = 0, pace_next_ = 0; // a frame's time with --pace (0: unpaced), the next frame's start
    Uint64 hitch_prev_end_ = 0; // GT3R_HITCH: the previous frame's end (after the pace's sleep)
    bool profile_report_on_exit_ = false; // GT3R_PROFILE=1: log the frame profiler's report on shutdown
    std::unique_ptr<BenchmarkSession> benchmark_; // --benchmark: deterministic replay measurement
    int frame_ = 0;
    // 3D resolution: [video] render_scale (or --render-scale) and the dynamic scale under it.
    float configured_scale_ = 1;
    bool scale_auto_ = true; // [video] render_scale = auto (no --render-scale)
    bool render_scale_arg_ = false;
    render::DetailBudget detail_;
    render::DynamicScale dyn_;
    bool dyn_on_ = false;
    bool hold_scale_ = false; // hold_render_scale
    std::string display_logged_; // log_display's last line
    void reset_dynamic_scale();
    float race_scale_ = 0; // note_race_frame: the dynamic scale in the last race frame (0: none)
    static double dyn_cycle_s();
    render::FrameRates rates_; // App::apply_frame_limit (0: as fast as vsync allows)
    render::DrawClock draw_clock_;
#if defined(SDL_PLATFORM_IOS)
    render::FrameDeadline display_link_;
#endif
    bool unpaced_ = false; // set_unpaced
    double frame_cap_ = 0; // set_frame_cap
    std::optional<platform::Aspect> aspect_override_; // set_aspect_override
    void apply_frame_limit();
    // The window minimized or hidden: ten pictures a second, everything else at its rate (render::unseen_rates).
    bool scripted_ = false;          // a scripted run or --browse, with a window or without
    bool window_back_ = true;        // no event has put the window away since the last that showed it
    bool unseen_ = false;
    void follow_window();
    // Android phones and tablets. The player's refresh request stays in effect until a slower step needs another.
    bool thermal_allowed_ = false;
    render::RaceDiagnostics race_diagnostics_;
    std::optional<render::ThermalGovernor> thermal_;
    platform::ThermalMonitor thermal_monitor_;
    bool thermal_race_frame_ = false; // the frame whose wall time arrives at the start of the next iteration
    float thermal_top_hz_ = 0;
    float thermal_vote_hz_ = -1;
    void* thermal_surface_ = nullptr;
    std::atomic<bool> thermal_resumed_{false};
    double thermal_poll_s_ = 0, thermal_trace_s_ = 0;
    void start_thermal_control();
    void thermal_frame(double now_s, double frame_ms);
    double thermal_limit(float hz);
    void thermal_vote(float hz);
    // [video] gamma, and its pass while it is not 1 (destroyed before gpu_).
    float gamma_ = 1.0f;
    std::unique_ptr<render::GammaPass> gamma_pass_;
    bool gamma_frame_ = false; // this frame is drawn into gamma_pass_'s target
    void begin_gamma_frame();
    // [video] show_fps: frames counted over about half a second and the rate they make.
    bool show_fps_ = false;
    int fps_frames_ = 0;
    double fps_time_ = 0, fps_shown_ = 0;
    void draw_fps(bool frontend);
    bool touch_ui_ = false;  // phone/tablet sizing (mobile builds, or GT3R_PHONE)
    bool phone_sim_ = false; // GT3R_PHONE=1: desktop window shaped like a 20:9 phone
    std::optional<platform::DisplayInsets> display_insets_; // phones: cutout and corner radius (pixels)
    int insets_retry_ = 0;                                  // frames until the next query (0: now)
};

// Screen factories (one file each).
std::unique_ptr<Screen> make_setup_screen();
// The game's own file browser (platform/file_window.h): a file to open, a folder, or a place to save a file.
std::unique_ptr<Screen> make_file_browser_screen(platform::FileWindowRequest request, platform::FileWindowAnswer answer);
std::unique_ptr<Screen> make_saved_games_screen();
std::unique_ptr<Screen> make_hub_screen();       // home menu under the game
std::unique_ptr<Screen> make_developer_screen(); // Developer tools (tools)
std::unique_ptr<Screen> make_suspended_screen(); // the suspended races, to resume or delete
std::unique_ptr<Screen> make_browser_screen(const std::string& open_path = "");
std::unique_ptr<Screen> make_jukebox_screen();
std::unique_ptr<Screen> make_mods_screen();
std::unique_ptr<Screen> make_new_livery_screen(); // a livery template for a car, into a mod (app/screen_new_livery.cpp)
// Settings; `tab` picks the first page shown (SettingsTab order: 0 General .. 7 Disc & saves).
// `to_game`: opened from the game's menus, which it returns to ("Back to game"). `focus`: a row to open on
// (kSettingsFocusExpert: General's Expert mode switch, with its game's rules under it).
std::unique_ptr<Screen> make_achievements_screen();
std::unique_ptr<Screen> make_settings_screen(int tab = 0, bool to_game = false, int focus = 0);
constexpr int kSettingsFocusExpert = 1;
constexpr int kSettingsTabControls = 3;
constexpr int kSettingsTabDisc = 7;
// Settings -> Touch -> Customize layout: move, resize and hide the on-screen controls. `to_game`:
// Settings was opened from the game's menus (make_settings_screen's to_game); Triangle then closes
// this and Settings at once, back to the game (the screen pops itself, then calls it).
std::unique_ptr<Screen> make_touch_editor_screen(std::function<void(App&)> to_game = {});

} // namespace gt3r
