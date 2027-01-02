#pragma once

// Private to the race screen: the RaceScreen class, split over the screen_race*.cpp files
// (one file per concern; the method declarations below are grouped by the file that
// defines them). The race screen code map is in docs/dev/RACE.md; the public entry points
// are in screen_race.h and screen_online.h.

#include "app/app.h"
#include "app/menu_drive.h"
#include "app/menu_table.h"
#include "formats/model/build_cache.h"
#include "app/camera_editor.h"
#include "app/screen_gtmode.h"
#include "app/screen_touch_overlay.h"
#include "app/screen_registry.h"
#include "app/screen_online.h"
#include "app/screen_race.h"
#include "overlay/sound_queue.h"
#include "app/video_export.h"
#include "menu/flow/game_hooks.h"
#include "menu/flow/options.h"
#include "menu/flow/menu_sound.h"
#include "menu/flow/screen_transition.h"
#include "audio/engine_sound.h"
#include "audio/motor_sound.h"
#include "base/file.h"
#include "base/log.h"
#include "base/hitch.h"
#include "formats/model/wheel_spec.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"
#include "sim/engine_condition.h"
#include "game/data/car_database.h"
#include "race/cinema_scene.h"
#include "race/backend.h"
#include "race/camera_rig.h"
#include "race/controls.h"
#include "race/h_shifter.h"
#include "race/custom_paints.h"
#include "race/field.h"
#include "race/suspend_checkpoint.h"
#include "race/suspend_gt_mode.h"
#include "race/suspend_saves.h"
#include "app/suspend_ux.h"
#include "race/scenery_fade.h"
#include "race/exact_field.h"
#include "race/exact_setup.h"
#include "race/car_sfx.h"
#include "race/ghost.h"
#include "race/kept_models.h"
#include "audio/course_ambience.h"
#include "formats/sound/crss.h"
#include "race/demo_replay.h"
#include "race/exact_demo.h"
#include "render/detail_plan.h"
#include "render/prize_view.h"
#include "render/screen_batch.h"
#include "race/license.h"
#include "race/machine_test.h"
#include "track/track.h"
#include "race/post_run.h"
#include "race/billboards.h"
#include "race/lamp_glows.h"
#include "race/race_panels.h"
#include "race/sun_glare.h"
#include "race/replay_post.h"
#include "race/replay_scrub.h"
#include "app/replay_scrubber.h"
#include "app/replay_timeline.h"
#include "race/sun_disc.h"
#include "race/results.h"
#include "race/pause_menu.h"
#include "race/photo_camera.h"
#include "race/photo_history.h"
#include "formats/mp4_writer.h"
#include "formats/png_stream.h"
#include "formats/wav_writer.h"
#include "race/paint.h"
#include "race/pool_draw.h"
#include "race/hud.h"
#include "race/hud_clocks.h"
#include "race/interp.h"
#include "race/race_audio.h"
#include "race/race_scene.h"
#include "race/arcade_car.h"
#include "race/point_lights.h"
#include "formats/text/mltx.h"
#include "race/pylons.h"
#include "race/leaves.h"
#include "race/sparks.h"
#include "race/tyre_smoke.h"
#include "race/volumetric_spray.h"
#include "race/weather.h"
#include "render/video_settings.h"
#include "race/wet_road.h"
#include "race/road_shade.h"
#include "race/replay.h"
#include "race/replay_options.h"
#include "race/replay_focus.h"
#include "race/analyzer.h"
#include "race/replay_library.h"
#include "race/net_race.h"
#include "game/net_car.h"
#include "net/session.h"
#include "race/replay_cameras.h"
#include "race/time_text.h"
#include "formats/course/course_file.h"
#include "render/view3d.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::race_screen {

using namespace race;

// The menus' logical keys from a pad (keys_from_pad), without L2 and R2.
u16 menu_keys(const PadState& pad);

struct CourseEntry {
    std::string label, name;
};
struct CarEntry {
    std::string label, name, model;
};

struct DebugPreset {
    std::string course, car;
    int cam = -1, paint = 0;
    bool autodrive = false, manual = false, have = false, hud = true, perf = false, gpusync = false, sheen = true, pause = false;
    int pause_sel = 0;       // pause=1: the cursor on this button (screenshots)
    bool prerace = false;    // open GT mode's pre-race quick menu (screenshots)
    bool gt_result = false;  // gtq=1: the GT-mode result quick menu (screenshots)
    bool watch = false, save = false, ghost = true, music = true;
    double warp = 0, quit = 0, rwarp = 0;
    // retry=<s>: the quick menu's scripted STARTs after the first run start with the player's car standing (no
    // autopilot, no script=) and warp these seconds instead of `warp` (a solo run's retry against the first run's ghost).
    double retry = -1;
    int scripted_starts = 0;
    bool demo_drive = false; // tests: the player's run driven by the disc's demo inputs (judged as a real run)
    double leave = 0; // tests: back to the menus this many seconds after the finish (posts the result)
    int place = 0;    // tests: a finished race is reported with this finishing position (the prize pages after a real race)
    int exit_laps = 0; // screenshots: a run ends as the pause menu's Exit once it has this many laps
    double pause_at = 0, skip_at = 0; // screenshots: the pause window / a Next song at this race time (s)
    int pod_prompt = 0;               // screenshots: a pod race's stop prompt held on screen (16 or 17: messages 0x10 / 0x11)
    std::string replay; // file to watch ("last" = newest)
    // Screenshots (scrub=<frame>:<action>/...): replay scrubbing at those display frames of the replay; actions pause,
    // play, speed (the next speed), seek<step> (a seek to that step), touch (the timeline's touch layout).
    std::string scrub;
    bool export_video = false; // tests (export=1): a replay's video export recorded at once, with [video_export]'s choices
    std::string event;  // race against the event's opponents (e.g. AEAT0001)
    bool two_player = false; // 2P battle (split screen, pad 2)
    bool quick = false;      // after warp: open the post-race quick menu (if finished)
    int laps = 0;            // time trial: end after N laps (results), 0 = endless
    std::string split;       // 2P: "h" (top/bottom) or "v" (side by side); empty = config
    std::string car2;        // player 2's car (default: player 1's)
    std::string tt_event;    // time trial with this event's start (flying starts: licence tests, time attack)
    // Scripted player input (tests / screenshots): "thr:1@0;steer:-1@3" sets throttle to 1 at
    // 0 s and steering to full left at 3 s (seconds since the run started; brk, steer, thr).
    std::string script;
    // Tests (GT3R_RACE line=<km/h>): a driver on the player's pad that follows the car's AI line at up to this speed. The
    // run is the player's own, judged and recorded as one (auto=1 hands the car to the race's AI, whose runs are not judged).
    float line_pace = 0;
    // With line=: a pod race's stops (Gran Turismo Concept, concept §9.2): 0 none (the line driver misses them), 1 every
    // lap, 2 the odd laps only. The driver stops 10 m into the stop area and holds the brakes and the handbrake until the
    // stop is counted.
    int pod_stops = 0, pod_stops2 = 0; // (pod_stops2=: player 2's car, driven by line= too in a race of two)
    int prize = -1;          // licence result: show this medal (0 gold .. 2 bronze), for screenshots
    bool demo = false;       // start the demonstration (licence: the disc's demo run)
    std::string qm;          // quick menu: choose this item when it opens ("option", "record", "data_logger", ...)
    int ropts = -1;          // replays (screenshots): open REPLAY OPTIONS with the cursor on this row
    int rmode = -1;          // replays (screenshots): this view mode (not stored)
    int rtarget = -1;        // replays (screenshots): this TARGET for the view mode (not stored)
    int hud_mode = -1;       // screenshots: draw the HUD in this layout (race::HudMode number)
    int ritems = -1;         // replays (screenshots): these REPLAY OPTIONS ITEM bits (not stored)
    int rcam = -1;           // replays (screenshots): this camera mode instead of the replay cameras (2: in-car)
    float lcursor = -1;      // the Analyzer (screenshots): its cursor at this distance (m)
    float oyaw = 0.6f, opitch = 0.25f, odist = 7.0f;
    // The device test's scene (section=1, app/device_test.cpp): after warp= the race runs on, its section measured and
    // played again and again (RaceScreen::note_section_step).
    bool section = false;
};

// The GT3R_RACE debug preset (have = false when the variable is not set).
DebugPreset read_preset();

// Rolling frame statistics, logged every few seconds.
struct Perf {
    double acc_frame = 0, acc_draw = 0, max_frame = 0, window = 0;
    int frames = 0;
    double avg_frame = 0, avg_draw = 0, peak_frame = 0;
    void add(double frame_ms, double draw_ms) {
        acc_frame += frame_ms, acc_draw += draw_ms, max_frame = std::max(max_frame, frame_ms), ++frames;
        window += frame_ms;
    }
    bool roll() {
        if (window < 3000 || frames == 0) return false;
        avg_frame = acc_frame / frames, avg_draw = acc_draw / frames, peak_frame = max_frame;
        acc_frame = acc_draw = max_frame = window = 0;
        frames = 0;
        return true;
    }
};

// Brake-lamp histories (GT3: a 4-frame history of "brake pedal > 0" per car; lamp factor k / 4):
// [0] player, [1] player 2, [2 + i] opponent i.
struct BrakeLamps {
    std::vector<std::array<u8, 4>> hist;
    void push(size_t car, float brake) {
        if (hist.size() <= car) hist.resize(car + 1, std::array<u8, 4>{});
        std::array<u8, 4>& h = hist[car];
        h[0] = h[1], h[1] = h[2], h[2] = h[3], h[3] = brake > 0 ? 1 : 0;
    }
    bool now(size_t car) const { return car < hist.size() && hist[car][3] != 0; }
    float factor(size_t car) const {
        if (car >= hist.size()) return 0;
        const std::array<u8, 4>& h = hist[car];
        return float(h[0] + h[1] + h[2] + h[3]) / 4.0f;
    }
    void clear() { hist.clear(); }
};

// A race started from the interactive menus (menu::flow::GameRequest).
struct MenuLaunch {
    menu::flow::GameRequest request;
};
struct SuspendedLaunch {
    menu::flow::GameRequest request;
    race::suspend::RestoredCheckpoint restored;
};

// The speedometer's top speed estimate for a car (presentation §D1; 0 without gears).
float hud_top_speed_kmh(const CarSetup& c);

class RaceScreen : public Screen {
public:
    RaceScreen() : preset_(read_preset()) {}
    explicit RaceScreen(MenuLaunch l, bool debug_preset = true);
    explicit RaceScreen(SuspendedLaunch l);
    // Online battle (docs/dev/ONLINE.md): the session's race; leaving returns to the lobby.
    explicit RaceScreen(const OnlineLaunch& l);
    // Settings -> Cameras: the camera editor over the request's race (screen_race_camera_editor.cpp).
    RaceScreen(MenuLaunch l, CustomCamera edit, bool is_new);
    ~RaceScreen() override;
    void set_benchmark(BenchmarkSession* b) { benchmark_ = b; }

    void update(App& app, double dt) override;
    void on_event(App& app, const SDL_Event& e) override;
    void video_settings_changed(App& app) override; // (the device test: car reflections and car detail)
    // Phones: driving touch controls while racing, menu controls otherwise.
    TouchLayout touch_layout() const override;
    TouchSwitches touch_switches() const override; // the ghost's button while the run has a ghost
    // Replays and demonstrations: the menu controls fade out until touched (issue 283).
    bool touch_fades() const override;
    // The game area of Settings -> Display -> Aspect ratio, except the developer race list.
    bool follows_aspect() const override;
    void render(App& app, Ui& ui) override;
    bool landscape_ui() const override { return stage_ == Stage::Select && !from_menu_ && !online_ && !launch_failed_; }
    bool uses_photo_keys() const override { return photo_ && !export_setup_ && !export_; }
    bool menu_input_any_device() const override { return landscape_ui(); }
    bool waits_for_picture() const override { return (from_menu_ || online_) && (!init_ || begin_pending_); } // (update: the loading picture first)
    bool clickable(float x, float y) const override;
    void cancel_contact() override;
    bool presence(App& app, PresenceText& t) override; // screen_race_presence.cpp
    // The kind of run for the Discord status and the recent events ("GT Mode race", "License test B-1", "Watching a
    // replay"); empty for the title demo. `watching`: a run only watched. (screen_race_presence.cpp)
    std::string run_label(bool* watching = nullptr) const;

private:
    // ===== Types =====

    enum class Stage { Select, Drive };
    enum class Panel { None, Options, Settings, Records, Logger }; // quick-menu panels
    struct SoundCar {
        float cd = 0.35f;   // body (racing modify, table 5) record +0x39 / 100
        bool whine = false; // gear part (table 17) +0x10 != 0: non-stock gearbox
    };
    struct BestLicense {
        int medal = -1;   // 0 gold .. 2 bronze, -1 finished without a medal
        double time = -1; // judged time (s)
    };
    using FieldLap = RaceField::LapInfo;
    enum class NetWait { None, Loading, Starting }; // online: the start handshake

    // ===== Methods, by the file that defines them =====

    // Screen core (screen_race.cpp)
    void init(App& app);
    // The run's start after init (launched from the menus: on the next frame, so the loading
    // picture is on screen first).
    void begin(App& app);
    // The loading screen (menus §6): the menu's last frame with its transition running on,
    // the "still loading" square after 3 s; black when no menu frame was handed over.
    void render_loading(App& app, Ui& ui);
    void toast(std::string s);
    bool suspend_capture_eligible() const;
    void suspend_race(App& app);
    void keep_suspended();
    void suspend_for_background(App& app);
    struct SuspendWriteOutcome {
        bool written = false;
        std::string problem; // why not, for the player ("": no more to say)
        size_t bytes = 0;
        u64 generation = 0;
        double encode_ms = 0;
        double write_ms = 0;
    };
    // Shared by the pause menu's save and the quiet one as a phone puts the game in the background. The caller checks
    // suspend_capture_eligible() first.
    SuspendWriteOutcome write_suspend_checkpoint(App& app, race::suspend::SaveKind kind);
    race::suspend::SuspendSaves suspend_saves() const;
    void end_suspended_run();
    u64 run_id_ = 0;              // this run in its suspended saves (0: it has none)
    bool suspend_confirm_ = false; // the pause list asks before replacing another suspended race
    bool suspend_from_window_ = false; // asked from GT3's window, not from the list
    bool no_result_ = false;      // a resumed Quick race: no menu under it takes a result
    bool suspend_writing_ = false;
    suspend_ux::BackgroundSuspendEpisode bg_suspend_episode_;
    void log_perf(bool force);

    // Launching (screen_race_launch.cpp)
    void resolve_online();
    void resolve_launch();
    void resolve_suspended_launch();
    void list_course(const std::string& label); // on the course list (if not there yet) by its label
    void restore_suspended_shell(const race::suspend::RestoredCheckpoint& box);

    // Run setup (screen_race_setup.cpp)
    void start(App& app, const Replay* replay = nullptr);
    // The road's height under a point (none off the road, on a wall or without a course), for the cameras.
    race::GroundHeight road_height();
    void warp(App& app, double seconds);
    void build_tv_cameras();
    bool load_saved_ghost(); // false: none found (the ghost is unchanged)
    // A solo run's recorders at the end of a saved run (a free run's best lap: LOAD GHOST), played headless.
    std::optional<sim::exact::SoloRecorders> solo_recorders_of(const Replay& r);
    void take_best_run_ghost();
    // The original's ghosts (presentation §G11): the whole-run ghost of licence tests, time
    // trials and machine tests, and the free run's lap ghost; no other run has one.
    bool whole_run_ghost() const;
    bool lap_ghost() const;
    double ghost_run_time() const; // the time the whole-run ghost rules compare (s), < 0 = none
    void restart(bool built = false); // built: build_vehicle has just made this run's race
    void drop_vehicle();
    bool build_vehicle(App& app);
    ReplayBattle live_battle(App& app) const;
    void reset_run_state();
    // Engine condition (physics §10.3): every live run starts with run_condition_ (the
    // request's garage car words, then what the previous live run left) and hands its words
    // back when it ends; replays run with the condition their run started with.
    void take_live_condition();
    void seed_vehicle_condition(const sim::EngineCondition& c, bool live);
    sim::EngineCondition live_condition() const;
    std::shared_ptr<const Bytes> read_car(App& app, const std::string& model) const;
    // [video] showroom_wheels: the model's menu/cars file and a fitted wheel's
    // menu/wheel/<label> (CarVisual's showroom_car, showroom_wheel); none when off. `stand_in`: the
    // menus' rim, read only for a race rim with nothing to draw, whatever the setting
    // (CarModelOptions::stand_in_rim).
    struct ShowroomFiles {
        std::shared_ptr<const Bytes> car, wheel;
        std::function<std::optional<Bytes>()> stand_in;
        std::function<std::optional<Bytes>()> tyre; // CarModelOptions::other_tyre
        ByteSpan car_span() const { return car ? ByteSpan(*car) : ByteSpan{}; }
        ByteSpan wheel_span() const { return wheel ? ByteSpan(*wheel) : ByteSpan{}; }
    };
    ShowroomFiles read_showroom(App& app, const std::string& model, const std::string& wheel) const;
    // A mod car's own rear rim (CarBodyMod::wheel_rear, when it is not the front's): its wheel/<label> and, with
    // showroom wheels, menu/wheel/<label>, into the body mod (rear_rim, rear_menu_rim).
    void read_rear_rims(App& app, CarBodyMod& bm) const;
    // The turning rims (CarBodyMod::rim_blur) of the mod wheels the body mod's axles wear (bm.wheel, bm.wheel_rear;
    // the caller has put a fitted wheel there): their [wheel] race_blur files.
    void read_turning_rims(App& app, CarBodyMod& bm) const;
    // A car model's spark points (GTCI +0x58 / +0x5C of read_car's model): ExactFieldOptions::spark_points. Kept by folder
    // and model (every restart builds the race again).
    std::vector<sim::exact::SparkPoint> car_spark_points(App& app, const std::string& model) const;
    mutable std::map<std::string, std::vector<sim::exact::SparkPoint>> spark_points_;
    // The cars' files read for the build in hand, each once (two cars of one model; the menus' files); null: not there.
    std::shared_ptr<const Bytes> read_once(App& app, const std::string& path) const;
    mutable std::map<std::string, std::shared_ptr<const Bytes>> read_files_;
    gtm1::SharedBuilds shared_builds_; // what the cars of the build in hand share (race::CarBuild::shared)
    // Flying start (physics §9.1, 9.4: licence tests and time trials with the event's
    // distance and speed): the race's AI drives the player's car until the first line crossing.
    bool flying_runup() const { return !race_mode_ && tt_start_.flying() && track_ && !track_->lap_started(); }
    // The player's car's lap counter (race::lap_counter: 0 before the start line), as the
    // replay cameras take it.
    int lap_count() const { return race::lap_counter(track_->lap_started(), track_->laps_completed()); }
    // Frames left to the start signal of a standing-start hold (0: none, or past it).
    int frames_to_signal() const {
        const double s = field_ ? -field_->race_time() : tt_hold_;
        return s > 0 ? int(std::lround(s * 60.0)) : 0;
    }
    // A live view: not a replay, demonstration, attract demo or menu backdrop.
    void achievement_frame(App& app, bool grid = false) const;
    bool live_view() const { return !replaying_ && !demo_ && !attract_ && !backdrop_; }
    // The camera manager's live handler (0x20B788: start.cam over a standing hold, else the driver's camera): live views,
    // the licence menu's preview box and the quick menus' races, whose records off leave the camera's view without the
    // race's input (presentation §A8c).
    bool live_camera() const { return live_view() || preview_ || backdrop_; }
    // Rolling start: the race's AI drives the player's car for the first 300 ticks (counted in
    // ticks, so the hand-over cannot drift by a frame).
    bool rolling_runup() const { return rolling_ && field_ && std::llround(field_->race_time() * 60.0) < 300; }
    // A flying start's start signal (presentation §B2): the line crossing that ends the
    // computer's run-up starts the run as GO starts a standing one.
    void flying_start_signal(App& app);
    void trace_tick(); // GT3R_RACE_TRACE: the player's car after each race step
    // Machine tests (presentation §B7): the time tests (0-400 m, 0-1000 m) rank the time to the
    // goal, the top-speed test the top speed.
    bool machine_time_test() const { return machine_ && machine_->timed(); }
    bool machine_test_top_speed() const { return machine_ && !machine_->timed(); }
    // An arcade or GT Mode free run (the course alone, no laps to run; not the free run before
    // a GT race).
    bool solo_free_run() const {
        return from_menu_ && !field_ && (launch_.request.mode == "free_run" || launch_.request.mode == "go_free_run");
    }
    // The car's driver kind on the last step (RaceVehicle::driver_kind: 0 the player drives).
    int driver_kind() const { return vehicle_ ? vehicle_->driver_kind() : 0; }

    // Drive loop (screen_race_drive.cpp)
    sim::ControlInputs scripted_inputs(double t, bool& reverse) const; // GT3R_RACE script=
    sim::ControlInputs line_inputs(int player = 0) const;              // GT3R_RACE line=
    void next_view(CameraRig& cam, int player);
    // Ours: the look around from a race pad's right stick (CameraRig::set_look).
    void look_around(App& app, CameraRig& cam, const PadState& pad) const;
    void tick(App& app, const PadState& pad);
    void update_drive(App& app, double dt);
    static ForceFeedbackState feedback(const sim::VehicleState& s, const sim::VehicleTelemetry& t, const sim::ControlInputs& in,
                                       float wall, float car_hit);
    void update_gear_hint();
    void update_dirt();
    void update_pylons(double dt);
    void update_smoke(double dt);
    void update_weather_sound(App& app);

#if GT3R_XR
    // VR headsets (screen_race_vr.cpp): while driving, the race in stereo from the head pose,
    // seated in the car (in-car views) or floating behind it (chase views); the HUD, mirror and
    // menus on the panel in front.
    bool vr_stereo(App& app, bool split) const;
    render::Mat4 vr_base(const xr::Settings& st) const; // the seated space's origin -> world
    void render_vr_eyes(App& app, Ui& ui, const render::DrawOptions& o);
#endif

    // In-race pop-ups (screen_race_events.cpp): the event displays fed from the lap timers'
    // split-point and line crossings, the race gaps and the time trials' best lap; in replays
    // the re-run's, for the followed car.
    void reset_lap_events();
    void reset_session_best();
    void lap_events(bool timer_updated);
    HudRun hud_run() const; // the run's kind for the layout and the pop-ups (presentation §D4, §D6)
    void post_info(std::string text) { pending_info_.push_back(std::move(text)); }
    std::optional<int> car_at_position(int position) const; // Standing::car of race position 1..
    void draw_event_icons(App& app, int half);

    // Drawing the race (screen_race_render.cpp)
    struct MapCar {
        sim::VehicleState state;
        size_t slot; // car_look's slot: 0 the player, 1 player 2, 2 + i opponent i
    };
    MapCar env_map_car(bool p2) const;
    void shader_game(render::DrawOptions& opt, bool p2) const;
    bool update_env_cube(bool p2 = false);
    void draw_mirror(App& app, Ui& ui, const SDL_FRect& frame, const render::DrawOptions& main, bool p2 = false,
                     bool half = false);
    SDL_FRect mirror_rect(const SDL_FRect& frame, bool half, const CustomCamera* custom) const;
    // The main view's own-car opacity (CameraRig::body_blocks_view): eased to 0 while `blocks`, back
    // to 1 after, over kCarFade seconds of wall time; 0 = not drawn.
    float own_car_fade(bool blocks);
    static constexpr double kCarFade = 0.25;
    float car_fade_ = 1;
    Uint64 car_fade_ns_ = 0;
    CarShadowParams shadow_params() const;
    void draw_car_icon(App& app, int car, const SDL_FRect& rc, size_t slot, bool on_bar = false);
    float icon_chassis_height(int car);
    // `slot`: 0 the player, 1 player 2, 2 + i opponent i (as brake_lamps_).
    CarLook car_look(const sim::VehicleState& s, bool player, size_t slot) const;
    int car_lamp_index(const sim::VehicleState& s, size_t slot) const;
    static TyreSmoke::View smoke_view(const CameraRig& c, float aspect, float fovy);
    // The view items are collected for: the main view, a 2P half, the rear-view mirror (its own
    // sky; CourseScene::add_items) and a 2P half's mirror. They differ in the course draw's flags
    // (Env0 +0xF30 / +0xF34 / +0xF38: the billboards; both mirrors +0xF38), the scenery's
    // visibility lists (course::SceneryView), the sun disc (not in the mirror) and the mirror's
    // passes (presentation §H2, §I6, §I7).
    enum class ItemsView { Main = 0, Split = 1, Mirror = 2, SplitMirror = 3 };
    // `smoke_v.forward` is also the camera's view direction for the sun disc (none when zero).
    // `seat`: 0 player 1's views (the 1P view, VR, the licence preview), 1 player 2's (the
    // scenery's fades, scenery_fades_).
    void collect_items(const render::Vec3& eye, const sim::Vec3& right = {1, 0, 0}, bool player = true,
                       bool second = true, const TyreSmoke::View& smoke_v = {}, ItemsView view = ItemsView::Main,
                       int seat = 0);
    // The scenery's fades between visibility lists (race::SceneryFade): [seat] the main views,
    // [2 + seat] the mirrors; each stepped once a frame by frame_dt_ (fade_frames_: the frame it was).
    std::array<race::SceneryFade, 4> scenery_fades_;
    std::array<u64, 4> fade_frames_{};
    u64 frame_serial_ = 0;
    double frame_dt_ = 0;
    size_t player_items_[2] = {0, 0}; // collect_items: the player's car is items_[first, end)
    size_t scenery_items_ = 0;          // collect_items: the course's items are items_[0, end)
    HudData hud_data(int player);
    // The Analyzer's REPLAY: the logger display (Hud::draw_logger) over track A's car, and on Gran Turismo 3 track B's.
    void draw_logger_display(App& app, Ui& ui);
    float logger_pedals_[2][2] = {{-1, -1}, {-1, -1}}; // each track's car's throttle / brake a frame ago
    bool split_horizontal(App& app) const;
    static sim::Vec3 cam_right(const CameraRig& c);
    static sim::Vec3 cam_forward(const CameraRig& c);
    render::DrawOptions draw_options() const;
    void render_drive(App& app, Ui& ui);
    size_t add_wet_road(const render::Vec3& eye, float aspect, const render::DrawOptions& o) {
        return add_wet_road(eye, camera_.view(), camera_.projection(aspect), camera_.frustum(aspect), o);
    }
    void remove_wet_road(size_t n) {
        auto first = items_.begin() + std::ptrdiff_t(scenery_items_);
        items_.erase(first, first + std::ptrdiff_t(n));
    }
    // Returns the number of frame items inserted at items_[scenery_items_] (remove them after the draw).
    size_t add_wet_road(const render::Vec3& eye, const render::Mat4& view, const render::Mat4& proj,
                        const render::Frustum& fr, const render::DrawOptions& o);
    // The cars a view draws (collect_items' `player` and `second`, the opponents but
    // `hidden_opponent`), for the glow passes: their lamps (GT3 visits the lamps of the cars the
    // camera draws: not its own car on board) and their bodies and wheels, which hide glows behind them.
    struct GlowCars {
        std::vector<CarLampGlows::Car> lamps;
        std::vector<race::CarOccluder> bodies;
        // What hid the ray before (glow_blocked): of `bodies`, and of the course's triangles. Looked at first.
        mutable size_t last_body = 0;
        mutable u32 last_tri = race::Occluder::kNone;
    };
    GlowCars glow_cars(bool player, bool second, int hidden_opponent) const;
    bool has_glows() const { return lamps_.count() > 0 || car_lamps_.active(); }
    // Whether a view needs its cars for the ray tests: the glows', the sun's.
    bool needs_glow_cars() const { return has_glows() || sun_.params().enabled; }
    // The ray tests' histories (OcclusionHistory): the flat views' (player 1, player 2) and the VR eyes'.
    OcclusionHistory occlusion_[2], vr_occlusion_[2];
    // The glows' ray test: the course's scenery and the bodies and wheels of `cars`.
    bool glow_blocked(const GlowCars& cars, const render::Vec3& a, const render::Vec3& b) const;
    // How much of the sun a view sees (SunParams::visibility): the course and the bodies and wheels of `cars`
    // hide it, smoothed over the view's `hist` (begun this frame).
    float sun_visibility(const render::Vec3& eye, float fovy, const GlowCars& cars, OcclusionHistory& hist) const;
    static sim::Vec3 to_sim(const render::Vec3& v) { return {v.x, v.y, v.z}; }
    FieldLap field_lap2() const { return field_ && field_->has_second() ? field_->second_laps() : FieldLap{}; }

    // Race audio (screen_race_audio.cpp)
    void music_cues(App& app);
    // Ours: the race song controls (the Next / Previous song chords, the driving layout's song
    // buttons; the pause screen's L1 / R1 in update_pause) and the song shown after a skip.
    // Held, each keeps skipping (race::SongSkipHold).
    void song_controls(App& app, double dt);
    void skip_song(App& app, int dir);
    static constexpr double kSongShown = 4.0; // seconds a skip while driving shows the new song
    // The race song (RaceMusic::now_playing) at the bottom of the screen: on the pause screen with
    // L1 / R1 to skip (`controls`), or after a skip; nothing with Settings' Song on the pause screen off.
    // `min_top`: its panel no higher (below the Select list); `always`: whatever the Song setting
    // (the video export's setup, where it picks the recording's song).
    void draw_song(Ui& ui, bool controls, float min_top = 0, bool always = false);
    void update_course_ambience(App& app);
    // One race step of every car's look that runs with the race (CarVisual::step_look: the pod's face animations).
    void step_car_looks(float seconds);
    // Every car's tire loops and the followed cars' collision one-shots, each physics step (sound §7.6).
    void update_tyre_sounds(App& app, const sim::VehicleState& s);
    // The race sounds' listener on camera_ (sound §6-§8): its eye and axes, the eye's velocity (the
    // listener's motion for the Doppler), the camera's sound kind and its target, the car it
    // follows (0 the player's, i + 1 opponent i; -1 none: a replay aimed at a pair of cars).
    struct SoundListener {
        sim::Vec3 eye, right, forward, velocity;
        CameraSound kind = CameraSound::Other;
        int target = 0;
        float doppler(const sim::VehicleState& s) const; // the car's Doppler factor
    };
    SoundListener sound_listener() const;
    // Every car's engine and extra sounds, once per displayed frame (sound §6-§8; player 2's from its own camera).
    void update_car_sounds(App& app, double dt);
    SoundCar car_sound_facts(const std::string& label) const;
    // The extra sounds' inputs of a car (sound §7.2-§7.5) in `view`; the caller places them.
    static CarExtraSounds::Frame extra_frame(const CarFacts& facts, const sim::VehicleTelemetry& t, const sim::VehicleState& s,
                                             const SoundCar& car, SoundView view);
    void silence(App& app);
    // The original's global SE gain: race SE in live play, replay SE in replays and demos. The race behind a quick
    // menus, which mutes the race's car and course sounds (presentation §C5). The camera editor's frozen race is silent.
    bool se_on() const {
        return backdrop_ || preview_ || editor_ ? false : replaying_ || demo_ || attract_ ? replay_se_ : race_se_;
    }

    // Selection (screen_race_select.cpp)
    void update_select(App& app);
    bool select_entries(const std::string& course, const std::string& car);
    void load_replay_file(App& app, const ReplayFile& f);
    void render_select(App&, Ui& ui);

    // Quick menu (screen_race_quick_menu.cpp)
    void start_free_run(App& app);
    void end_free_run(App& app);
    std::string quick_menu_layout(bool before) const;
    bool menu_before_run() const;
    bool concept_menus() const;
    void fill_license_menu(App& app);
    std::string records_key() const;
    bool course_time_trial() const;
    // The run's stored records (presentation §B7): the values of its ranking, best first;
    // empty when it has none (no GT-mode session, Quick race practice, debug runs).
    std::vector<double> stored_records() const;
    // A time trial, machine test or licence test finished with `value` (a time, or the
    // top-speed test's km/h): its place in the stored records, and the session record check
    // and RETRY lock (presentation §E3; `result`: licence 1..3 the medal, 0 none, else -2).
    void rank_finish(double value, bool speed, int result = -2);
    // The live run just over, into its ranking at once (licence with a medal, finished machine
    // test or time-trial challenge; gt_mode §17); true when it ranked and its name entry was
    // queued (make_presentation_screen) to run before the quick menu.
    bool record_run();
    void fill_top3();
    // Championship texts of the quick menus: the round (qm_session_num) and, before the round,
    // every row's points (qm_pt<n>).
    void fill_championship(std::vector<ResultRow>* rows);
    // The quick menu's item switches (menus §11): the visit's runs' and this run kind's, handed
    // to the menu shown (again after they change while it is up).
    void update_quick_menu_items();
    bool dirt_course() const;
    void open_prerace_menu(App& app);
    void open_quick_menu(App& app);
    void update_quick_menu(App& app, double dt);
    std::vector<OptionRow> option_rows() const;
    void change_option(App& app, int row, int dir);
    void update_panel(App& app);
    void open_records(App& app);
    void draw_panel(App& app, const SDL_FRect& dst);
    bool championship() const { return from_menu_ && launch_.request.champ_round > 0; }
    // Which result list rule applies (race::result_menu_list): a championship round, a GT race
    // (its qm_gt_result menu), or any other run.
    race::ResultList result_list() const {
        if (championship()) return race::ResultList::Championship;
        if (field_ && ((from_menu_ && launch_.request.mode == "go_race") || preset_.gt_result)) return race::ResultList::GtRace;
        return race::ResultList::Other;
    }

    // Pause (screen_race_pause.cpp)
    std::vector<std::string> pause_items() const;
    PauseMenu::Kind pause_kind() const;
    void open_pause(App& app);
    void update_pause(App& app, double dt);
    void pause_result(App& app, PauseMenu::Result r);
    void pause_more_choose(App& app); // Select's list: the cursor's item, as Cross
    // Select opens that list over GT3's pause window: not in a demonstration, the Analyzer, nor a
    // theater's non-replay run.
    bool pause_more_allowed() const { return !demo_ && !logger_mode_ && (!theater_ || replaying_); }
    void show_pause_more();
    // Photo mode (screen_race_photo.cpp): a free camera round a paused replay's moment.
    bool photo_allowed() const;
    render::Vec3 photo_anchor() const; // the followed car (the camera's range is round it)
    void open_photo(App& app);
    void close_photo();
    void apply_photo_view();
    // The crosshair's ray from the photo's eye: how far it hits the course or a car (none past
    // kMax m), and which car (0 the player's, i + 1 opponent i; -1 none).
    struct PhotoHit {
        static constexpr float kMax = 3000.0f;
        std::optional<float> distance;
        int car = -1;
    };
    PhotoHit photo_hit() const;
    int photo_followed() const;         // the replay's followed car (photo_car_at's numbering)
    void resolve_photo_follow();        // the camera's mode and car while the shutter is open, from the last focus's car
    void focus_photo();                 // the focus at the crosshair's hit
    float photo_focus_distance() const; // the depth of field's focus: the set one, else the followed car's
    void update_photo(App& app, double dt);
    void render_photo(Ui& ui);
    void save_photo(App& app); // the finished picture as a PNG in the screenshots folder
    void photo_saves_done();   // each frame: the toast of a photo whose file is there, or could not be written
    std::string photo_status() const; // its follow setting, shutter, aspect ("Roadside, 1/60 s, 16:9")
    static constexpr int kPhotoMenuRows = 6; // the camera menu: follow, shutter, aperture, aspect, orientation, grid (kPhotoMenuActions)
    std::vector<std::string> photo_menu_values() const; // its rows' values
    // The wheels' spin blur in the main view: off while photo mode is still (its accumulation
    // blurs the turning wheels itself).
    bool spin_blur_on() const;
    // This frame's part in the photo's accumulation (none, a render at a sample's time, or the
    // finished mean shown again).
    struct PhotoRender {
        render::DrawOptions::Accumulate mode = render::DrawOptions::Accumulate::Off;
        race::PhotoSample sample;
    };
    PhotoRender photo_render();
    // Video export (screen_race_export.cpp, the shared app/video_export.h): first its setup panel (the replay paused), then
    // the replay again from its start, a tick at a time, each frame of the video built from its renders across the shutter.
    std::unique_ptr<VideoExportSetup> export_setup_; // the setup panel open
    // The game's side of the panel and the recording (VideoExportHost): the pause screen's song panel, the toasts, the config.
    struct ExportHost final : VideoExportHost {
        RaceScreen& r;
        App& app;
        ExportHost(RaceScreen& r, App& app) : r(r), app(app) {}
        UiRect draw_song(Ui& ui, float y) override;
        void skip_song(int dir) override { r.skip_song(app, dir); }
        void notice(const std::string& text) override { r.toast(text); }
        void settings_changed(const VideoExportSettings& s) override;
    };
    void open_export_setup(App& app);
    void update_export_setup(App& app, double dt);
    void render_export_setup(Ui& ui);
    struct ExportRun {
        VideoExport run;
        VideoExport::Render render;  // the render being drawn (begin_export_render .. end_tick_render)
        CameraRig::Pose prev, pose;  // the camera at the tick before the last one stepped and at that one
        sim::VehicleState state;     // the player's car as drawn (put back after each render)
        bool cube_ok = false;        // the reflection map built for this group of renders
    };
    std::unique_ptr<ExportRun> export_;
    void start_video_export(App& app);
    void finish_video_export(App& app, bool stopped);
    bool update_export(App& app); // false: the export ended (or none)
    // One replay tick of the export (update() steps its ticks one at a time).
    double export_tick_dt() const { return step_.step() * (1.0 + 1e-6); }
    // The export's next render this app frame (none: the frame's renders drawn; VideoExport::next), and after drawing it its
    // bookkeeping: the frame's picture read back and written at its end, the GPU waited for every few renders.
    std::optional<PhotoRender> export_render();
    void export_drawn(App& app);
    void begin_export_render(const race::PhotoSample& sample);
    // The car's reflection map for this render (render()): built where the export's render asks (VideoExport::Render::env,
    // at its env_t), else kept. True with a map.
    bool export_env_cube();
    // The replay's lens for an accumulation render (the video export's, Super Sampled PS2's).
    void apply_replay_lens(const race::PhotoSample& sample);

    // Super Sampled PS2 (screen_race_ssps2.cpp), "Replay picture: Film 448p / 720p" in a
    // replay's Select list: the replay in real time, each frame the mean of renders across a 360
    // degree shutter at its size (shown 4:3), as many as fit before the frame's slot ends
    // (kSsMinSamples to kSsMaxSamples), the reflection map every kSsReflectEvery renders. Replays only (after a race, the Replay Theater's), off by default.
    struct SsSize {
        const char* name; // also its [video] super_sampled_ps2 value
        int width, height;
    };
    static constexpr SsSize kSsSizes[] = {{"448p", 640, 448}, {"720p", 960, 720}};
    static constexpr int kSsSizeCount = int(std::size(kSsSizes));
    static constexpr double kSsFps = 30;
    static constexpr int kSsMinSamples = 4, kSsMaxSamples = 64, kSsReflectEvery = 4;
    struct SuperSampled {
        int size = 0;             // kSsSizes
        // The frame's time (ss_begin_frame, ss_render): renders until the slot's deadline less a
        // margin, which grows while frames come late on average and shrinks while they don't.
        static constexpr double kStartMarginMs = 3;
        u64 slot_ns = 0;          // this frame's update began (ss_sync): its slot
        u64 deadline_ns = 0;      // no render past this
        int index = 0;            // the render being drawn
        double placed = 0;        // the shutter's fraction the frame's renders so far stand for
        double render_ms = 0;     // a render's time, averaged
        double margin_ms = kStartMarginMs; // the slot's end kept free (the HUD, the present, late frames)
        double late = 0;          // frames' lateness, averaged (ms past the slot)
        u64 last_frame_ns = 0;
        // A fresh start (the mode turned on, another size): no shutter from before, the margin
        // and lateness from scratch.
        void restart() { have_prev = false, last_frame_ns = 0, margin_ms = kStartMarginMs, late = 0; }
        bool last = false;        // the render being drawn is the frame's last (it shows the mean)
        bool have_prev = false; // the frame before's placement and time
        double prev_shown = 0;  // ticks
        CameraRig::Pose last_pose, prev, pose; // the camera last frame, this frame's start and end
        float span = 0;         // ticks from the last frame shown to this one
        float end = 0;          // photo_car_at's time of the moment shown (0: the newest tick)
        bool cube_ok = false;   // the reflection map built (every kSsReflectEvery renders)
        sim::VehicleState state; // the player's car as drawn (put back after each render)
    };
    std::unique_ptr<SuperSampled> ss_;
    // Offered (start): not in a headset (its own pacing and aspect) and with a half-float target
    // for the mean (8 bits band at this many renders).
    bool ss_offered_ = false;
    bool ss_place() const;  // a replay (after a race, the Replay Theater's) where photo mode may open
    bool ss_active() const;
    // Select's choice: -1 off, else kSsSizes; kept as [video] super_sampled_ps2.
    void set_super_sampled(App& app, int size);
    int ss_size() const { return ss_ ? ss_->size : -1; }
    std::string ss_item() const; // Select's row: "Replay picture: Standard" / ": Film 448p" ...
    void ss_sync(App& app);
    bool ss_drawing_ = false; // ss_sync: the mode's holds on (frame cap, 4:3, render scale, MSAA off)
    int ss_msaa_ = 0;         // the MSAA level to put back when it stops drawing
    int ss_begin_frame(App& app); // the most renders a frame (ss_render says which is its last)
    bool ss_more(double render_ms); // after a render of `render_ms` (CPU): another this frame
    PhotoRender ss_render();
    void begin_ss_render(const race::PhotoSample& sample);
    bool ss_env_cube();
    // After a render of the video export or Super Sampled PS2: the tick's own camera `pose` and car `state` again.
    void end_tick_render(const CameraRig::Pose& pose, const sim::VehicleState& state);
    void render_export(App& app, Ui& ui);
    // A photo render's time (PhotoHistory's ticks): the cars there and the camera by the mode;
    // end_photo_render puts the paused moment back.
    void begin_photo_render(const race::PhotoSample& sample);
    float photo_focal_mm() const; // the view's 35 mm equivalent focal length (race::photo_focal_mm)
    void end_photo_render();
    float photo_moment() const { return photo_alpha_ - 1.0f; } // the moment shown, in those ticks
    float photo_earliest() const { return photo_history_.span() >= 1 ? -float(photo_history_.span()) : -1.0f; }
    // Car `car` (0 the player's, i + 1 opponent i) at time `t`: from the past kept, else between
    // the paused tick's two states.
    sim::VehicleState photo_car_at(int car, float t) const;
    void record_photo_history(); // after each tick of a replay
    // Opponent i as the views draw it: between the last two ticks at frame_alpha, or at a photo
    // render's time.
    sim::VehicleState opponent_view_state(int i) const;
    // The interpolation between the last two ticks the views draw at: the frame's, or a photo
    // render's own (alpha_at_).
    float frame_alpha() const { return alpha_at_ ? *alpha_at_ : step_.alpha(); }
    // The quick menus' and the pause window's pointer (menu_pointer_): true when it closed or
    // changed the menu (the caller's update stops there).
    bool menu_pointer(App& app);
    void online_pause_note(Ui& ui);
    void dim_beside_menu(Ui& ui, const SDL_FRect& dst);
    // An online race: the names over the cars in the view drawn into `rect`, and the list of the players.
    void draw_online_field(Ui& ui, const SDL_FRect& rect);
    void render_pause(Ui& ui);

    // Results (screen_race_results.cpp)
    std::string car_display_name(const std::string& label, bool full = false) const;
    std::vector<ResultRow> result_rows(bool full_names = false) const;
    std::vector<ResultRow> result_menu_rows() const;
    // The results panel's rows for a page (race::ResultPage): the race results; a championship
    // round's points of the round in finishing order; its totals, highest first.
    std::vector<ResultRow> result_panel_rows(race::ResultPage page) const;
    void latch_result();
    menu::flow::GameResult build_result() const;
    void leave(App& app);
    int presented_medal() const;
    // A realtime text ("<group>_<name>"): the game's language's value in text/realtime.dat, else the program's built-in
    // default (the game's rule; game text only: 2001 Tokyo's file has no pod race texts, GT3 NTSC-J's no RACEDISPLAY
    // group, and both programs hold Japanese defaults), else American English, else `fallback`. `game_text`: the
    // value's own bytes (what the game font draws: every race display text, the event display's notes and the FAIL
    // words included), else UTF-8.
    std::string race_text(const char* key, const char* fallback, bool game_text = false);
    // Tells the menus how the requested race went (GT mode awards prizes from it).
    void post_result() { menu::flow::post_game_result(result_latch_.for_leave(build_result())); }
    // Frames since the result was decided (the presenter's clock).
    int result_frame() const { return int(std::lround(finish_wait_ * 60.0)); }

    // Replays (screen_race_replay.cpp)
    Replay finished_recording() const;
    void latch_run_replay();
    void restore_pre_demo_run();
    ReplayKind replay_kind() const;
    void end_replay(App& app);
    void watch_replay();
    void start_playback(const Replay& r);
    void stop_playback();
    void save_current_replay();
    void draw_replay_items(App& app, Ui& ui, const SDL_FRect& rect);
    void followed_car_hud(HudData& d); // a field replay's HUD from the followed car (presentation §D9)
    // The title and replay-mark clocks from a run's or replay's start (presentation §B3):
    // `replay` 0 a live run, 1 a replay, 2 the attract demo / menu backdrop (no title).
    void start_hud_clocks(int replay, float start_speed);
    bool long_title(float start_speed) const;
    void apply_replay_settings(App& app, const ReplaySettings& rs);
    // The view settings in force: the attract demo's own pick, else REPLAY OPTIONS' (the menu
    // backdrop's too: its records-off flag skips the pick, presentation §A8c).
    const ReplaySettings& view_settings() const { return attract_ ? attract_view_ : replay_settings_; }
    // A new replay or demonstration: no shot, the director's generator seeded from the clock.
    void restart_director();
    void pick_attract_view();
    void apply_replay_presets();
    // The replay camera manager's 60 Hz frames (presentation §G14): the music's markers, the
    // shot length, view mode 1's handler (avant_garde_frame), the next cut request.
    void update_camera_manager(double dt);
    void avant_garde_frame();
    // The standing-start hold (the cars held on the grid before the signal).
    bool start_hold() const;
    // The followed car and its battle partner (presentation §G3): the pad (Up / Down, Cross; view
    // mode 1's cut buttons), TARGET, then the camera's aim (screen_race_replay.cpp).
    void replay_pad(const MenuInput& m);
    // Replay scrubbing (screen_race_replay.cpp, race/replay_scrub.h): keyframes hold the race and this screen's per-step
    // state; a seek puts the nearest back and runs tick() on to its target, a share each display frame.
    struct ScrubState;
    struct ReplayKeyframe {
        std::shared_ptr<const race::ExactFieldSnapshot> field;
        std::shared_ptr<const ScrubState> screen;
    };
    bool scrub_possible() const; // a replay that can be scrubbed (keyframes are kept)
    bool scrub_allowed() const;  // ... and its controls work now
    void capture_replay_keyframe();
    void restore_replay_keyframe(const ReplayKeyframe& k);
    std::shared_ptr<const ScrubState> scrub_state() const;
    void set_scrub_state(const ScrubState& s);
    u32 replay_frame() const;
    void land_seek(App& app);
    void scrub_quiet(App& app);
    // Returns true when the frame belongs to the scrubbing (paused, or a seek running): the race does not advance.
    bool update_replay_scrub(App& app, const MenuInput& m, double dt);
    void render_replay_scrub(Ui& ui);
    void begin_replay_focus();
    void update_replay_focus(double dt);
    void step_replay_focus();
    void follow(int car, int partner, int frames);
    std::vector<race::ReplayFocus::Car> focus_cars() const;
    void aim_replay_camera();
    // The race camera's frame: the followed car's track distance and lap counter (the replay
    // director's shot picker reads them), its aim and mounts, then the camera's update.
    void update_race_camera(const PadState& pad, double dt);
    void mod_camera(const sim::VehicleState& s, const sim::VehicleSetup& setup, int focus);
    bool mod_camera_cut_ = true;
    CameraRig::Shot mod_camera_shot_;
    int mod_camera_snaps_ = 0;
    void update_shot_filter();
    // The post-process pass (presentation §G6, §G16): the grade (the shot's levels / filter over
    // the course's Env0 values), the dissolve and the trail.
    void apply_post_pass(render::DrawOptions& o) const;
    // The replay depth of field (presentation §G17) for the full-frame view.
    void apply_depth_of_field(render::DrawOptions& o) const;
    bool replay_dof_on() const; // GT3's replay depth of field applies (presentation §G17)
    // The disc's replays (race::replay_dir, by its disc key).
    std::string replay_dir(App& app) const {
        return race::replay_dir(app.save_folder(), app.vfs() ? app.vfs()->disc_key() : region_key(Region::America));
    }

    // After a run (screen_race_post_run.cpp; race/post_run.h): the race-exit transition, the
    // prize / trophy and name-entry presentations, the automatic replay, the quick menu and
    // what it shows behind it, the pause window's EXIT.
    race::RunKind run_kind() const;
    // The pause window's EXIT in a live run: the run ends (the exit transition), or, in a free
    // run with a lap and the top-speed test once moving, it is the run's finish.
    void pause_exit();
    void exit_as_finish(double overlay_delay);
    // The race-exit transition over the frame on screen; `then` runs at its end.
    enum class ExitThen { RunEnd, Menu, Suspend };
    void begin_exit_transition(ExitThen then);
    void after_run(App& app);        // the live run's transition is over
    void solo_run_ghost();           // the best run and the ghost after a live solo run
    void start_auto_replay(App& app); // the run's replay, by itself
    void return_to_menu(App& app);   // a replay's (or the quick menu's demonstration's) transition is over
    void leave_after_suspend(App& app);
    // The quick menu's backdrop (race::menu_backdrop): the race in play mode 2, the licence
    // preview box, or nothing.
    void start_menu_backdrop(bool before_run);
    // The run's race again, with its recording, replay and result (`rebuild` false: the caller builds a new race at once).
    void stop_backdrop(App& app, bool rebuild = true);
    void end_backdrop_race(bool rebuild = true);
    void update_backdrop(App& app, double dt);
    // A live run is over and lost to the replays that re-run it: its laps for the saved replay.
    void keep_run_laps() { run_laps_ = lap_times_; }

    // Analyzer (screen_race_analyzer.cpp)
    void load_analyzer(App& app);
    void open_session_analyzer(App& app);
    void setup_logger(App& app);
    // Replay `r`'s race on the exact core with the data logger recording; `analysis`: the Analyzer's race of it, with
    // `b`'s recording as its ghost car (exact_analysis_pass).
    std::unique_ptr<RaceField> exact_logger_field(App& app, const Replay& r, bool analysis,
                                                  std::shared_ptr<const sim::exact::RaceRecord> b, std::string* err);
    AnalyzerTrack exact_logger_track(App& app, const Replay& r);
    // GT3's Analyzer race over two replays on the exact core (tracks A and B in one race, B as its ghost car): the pass's
    // tracks, and its tables for the REPLAY view's jumps (false: not such a pair of replays, or the race cannot be built).
    bool exact_analysis_pass(App& app, const Replay& a, std::shared_ptr<const sim::exact::RaceRecord> b, AnalyzerTrack& ta,
                             AnalyzerTrack& tb);
    // The REPLAY view of it: its race (a replay of track A, built with the analysis) jumped to the logger's entry k.
    void exact_analysis_jump(int k);
    void logger_seek(App& app, float d);
    void update_logger(App& app, double dt);

    // The camera editor (screen_race_camera_editor.cpp): the race a few seconds after its start (the
    // computer drives), frozen, seen through the camera being edited; nothing of it is kept.
    static constexpr double kEditorSceneTime = 5.0; // seconds after the start signal
    std::unique_ptr<CameraEditor> editor_;
    sim::VehicleState editor_still_; // the frozen moment (render_state_ rocks round it: CameraEditor::rocking)
    double rock_time_ = 0;
    void start_camera_editor(App& app);
    void update_camera_editor(App& app, double dt);
    void apply_editor_camera();
    CameraEditor::Scene editor_scene() const;
    // A live race's car and course, for the editor's scene ([cameras] preview_*).
    void remember_editor_scene(App& app) const;

    // Online (screen_race_online.cpp)
    void configure_online_field(FieldConfig& cfg);
    int net_index(u8 player) const;
    void online_retire(int i);
    void online_cpu_cars(const sim::exact::ExactRace& race); // host: our CPU cars' states and finishes
    void online_event(App& app, const net::Event& e);
    bool online_update(App& app, double dt);
    int online_ticks(int n);
    void online_before_step(double dt);
    void online_after_step();
    void online_ghosts(const net::Session& ns);
    int online_finish_position() const;

    // Licence tests (screen_race_license.cpp)
    sim::ControlInputs demo_inputs(size_t i) const;
    void start_demo();
    void start_preview();
    void stop_preview(App& app);
    void end_demo(App& app);
    void begin_license();
    // The licence run is over, as the race flow judged it (finished with `time` and `medal`, -1 none, or failed).
    void license_end(LicenseRun::State r, double time, int medal, const std::string& failure);
    // The disc demo's steering is +-4096 with positive to the left; ours is positive right.
    static inline float kDemoSteerSign = std::getenv("GT3R_DEMO_SIGN") ? float(std::atof(std::getenv("GT3R_DEMO_SIGN"))) : -1.0f;

    // ===== State =====

    DebugPreset preset_;
    MenuLaunch launch_;
    BenchmarkSession* benchmark_ = nullptr;
    // The same car for the exact core (its equipment: the label with the parts and settings or tyres it came with), and
    // player 2's; unset: the car entry's label.
    std::optional<ExactCarSource> launch_source_, launch_source2_;
    // The run's course file (the exact core's course), shared with the race options.
    std::shared_ptr<const Bytes> course_bytes_ = std::make_shared<const Bytes>();
    // The program's data every race runs on (sim::exact::ProgramData: the disc's program, the tables as values); false with
    // error_ set when there is none (no disc, or its program cannot be decoded).
    bool load_program_data(App& app);
    // The options every race on the exact core shares (program data and rules, course, player 1, replay record, ghost).
    ExactFieldOptions exact_options(App& app);
    // Whether this build can play the replay (on the program it was recorded on); why not.
    bool can_play(const Replay& r, std::string* why = nullptr);
    // The race record the exact core plays instead of running a live race: a replay's (v11), the disc's demonstration's
    // (race::demo_record) while a demonstration runs; null for a live run. Every ExactFieldOptions the screen builds takes it
    // as its playback.
    std::shared_ptr<const sim::exact::RaceRecord> exact_playback() const;
    // A demonstration the exact core plays from its record (the race judges and drives it: no screen-side takeover).
    bool exact_demo() const { return demo_ && demo_record_ && exact_field() && exact_race_of(*exact_field()); }
    // A demonstration played as a replay (play mode 1, the quick menu's DEMO and the theater's), not behind a menu: Start
    // opens the replay pause, it shows the replay's mark, and it ends when its recording runs out.
    bool demo_replay() const { return demo_ && !preview_; }
    // The disc's demonstration has run out (DemoReplay::run_out): a replay of it ends, the licence preview box restarts it.
    bool demo_over() const { return disc_demo_ && disc_demo_->run_out(demo_tick_); }
    // The solo modes (screen_race_solo.cpp): the time trial, licence test, machine test, free run and free practice as
    // GT3 runs them (their conductors' race flow judges the run, times its laps, sectors and splits; the free run's lap
    // handlers keep its best lap and drive its ghost car). The run's field is solo_field_ (field_ stays null: the screen's
    // solo paths); exact_field() is the run's field either way, and the cars on the course are its opponents (free
    // practice: the race's field; the other solo runs have none).
    std::optional<sim::exact::Conductor> solo_conductor() const;
    bool build_exact_solo(App& app);
    void load_opponent_cars(App& app, const RaceField& f);
    void build_player_visual(App& app, const std::string& model, ByteSpan car_file);
    void load_player_engines(App& app, bool force = false);
    // The rig's car: its bonnet-camera mounts (race/hood_camera.h) and its camera points (the
    // in-car eye, the chase point: CameraRig::set_car_mounts), from the car the camera is on:
    // bound when the car visual behind camera_ / camera2_ changes (player 2, a replay's or the
    // Preview's followed opponent).
    void bind_camera_car(CameraRig& cam, std::optional<const CarVisual*>& bound, const CarVisual* v);
    std::optional<const CarVisual*> camera_car_, camera2_car_;
    void exact_solo_step();      // after each step: the run's end and result from the race flow
    bool exact_solo() const { return solo_field_ != nullptr; }
    RaceField* exact_field() const { return field_ ? field_.get() : solo_field_.get(); }
    std::string solo_event_;     // the solo run's event (the licence test's, the machine test's, the time attack's)
    std::optional<race::suspend::RestoredCheckpoint> suspended_; // validated cold resume until installed once
    // The visit's session best (race info + 0x8AC: the sector times and the lap, ms), carried from run to run.
    std::array<u32, 5> exact_session_{0x157529FF, 0x157529FF, 0x157529FF, 0x157529FF, 0x157529FF};
    // The visit's free run recorders (its best lap and the ghost's playback), carried from run to run (ExactFieldOptions::free_run).
    std::shared_ptr<sim::exact::SoloRecorders> exact_free_run_;
    bool solo_result_done_ = false; // the run's end has been taken from the race flow
    // The whole-run ghost's run for the next live run on the exact core (null: none, a replay, a demonstration).
    std::shared_ptr<const sim::exact::RaceRecord> exact_ghost_source() const;
    std::shared_ptr<const sim::exact::ProgramData> exact_data_;
    std::string launch_model_;
    std::vector<double> lap_times_;
    double finish_wait_ = 0, all_done_at_ = -1;
    bool finish_menu_shown_ = false;
    bool p1_won_ = false, p2_won_ = false; // 2P: who crossed first
    int finish_record_rank_ = -1;
    bool retry_locked_ = false; // the run set a record: RETRY greyed out until the next run (presentation §E3)
    bool quick_ = false;
    bool results_loaded_ = false;
    Panel panel_ = Panel::None;
    int panel_sel_ = 0;
    LapLogger logger_;
    bool imperial_ = true; // speeds in mph
    std::string lang_ = "US"; // the game's language (App::language): menu/<lang>/, race/<lang>/
    int hint_gear_ = -1;
    bool hint_blink_ = false;
    // The request's engine condition (has_condition_: the run hands it back to GT mode),
    // the one the next live run starts with, and whether the vehicle holds a live run's words.
    bool has_condition_ = false;
    sim::EngineCondition start_condition_, run_condition_;
    bool live_condition_ = false;
    double car_dirt_ = 0;
    int car2_paint_ = -1, manual2_ = -1; // 2P: player 2's paint and gearbox (-1 = default)
    bool dirt_dims_ = true;               // false on the wet Route 5 (GT3 uses 0 there)
    std::string course_label_for_dirt_;   // course label (course table category)
    bool course_dirt_ = false;            // a dirt course (course table +0x08 = 2): no course-out
    CoursePointLights point_lights_;
    // Point-light courses: each car's lamp index (by car_look slot), set from its front-left
    // wheel's road attribute A on a road hit and kept while the wheel finds no road.
    mutable std::vector<int> lamp_index_;
    BrakeLamps brake_lamps_;
    std::string car_folder_ = "cars/day/"; // the course's car time of day (day / eve / night)
    // The same as a CarScene (which body a mod car with several draws).
    data::CarScene car_scene() const {
        return car_folder_ == "cars/eve/"     ? data::CarScene::Eve
               : car_folder_ == "cars/night/" ? data::CarScene::Night
                                              : data::CarScene::Day;
    }
    CarLampGlows car_lamps_;
    WetRoad wet_;                                // the wet-road reflection pass (course slots 9 / 13)
    std::vector<render::DrawItem> wet_items_;    // its buffer's scene
    Pylons pylons_;
    bool pylon_hit_ = false; // the player's car touched a pylon
    TyreSmoke smoke_;                             // tyre smoke / dirt dust (course slots 26 / 32)
    SparkDraw sparks_;                            // the race's sparks (race/particle.img)
    LeafDraw leaves_;                             // a later build's leaves (race/particle.img's pictures 1 .. 8)
    // collect_items draws the sparks with this view (the one-player view, the VR head); off for the mirror and the
    // split-screen halves. The view's camera at the last draw (a change is a cut).
    bool spark_pass_ = false;
    render::Mat4 spark_view_;
    std::optional<CameraRig::Shot> spark_shot_;
    // Per-car light sets this frame (stable addresses; filled while collecting the draw items).
    mutable std::deque<render::ItemLights> item_lights_;
    // The wheels (race/wheel_fx.h): race/brake.bin, the course's Env0 values, the view collecting
    // the draw items (null: plain wheels) and each car's track of its wheels on screen (by
    // car_look slot; the ghost's own).
    std::optional<BrakeParts> brake_parts_;
    WheelEnv wheel_env_;
    const WheelView* wheel_view_ = nullptr;
    mutable std::deque<WheelTrack> wheel_tracks_;
    WheelTrack ghost_wheel_track_;
    // The device test's scene (DebugPreset::section): the race's steps since warp=, this frame's and their time, and the
    // race and the picture as its section started.
    int section_place_ = 0;
    struct SectionStart;
    std::shared_ptr<const SectionStart> section_start_;
    void note_section_step();     // after each step: keeps the section's start
    void back_to_section_start(); // the race and the picture as they were there
    bool env_cube_on_ = true; // [video] car_reflections
    bool shadows_on_ = true;  // [video] car_shadows
    // The cars' models in the view being collected (plan_detail, collect_items): more than the game's by the frame rate, or
    // every car's nearest one. A car's index in the plan is its car_look slot.
    void plan_detail(const render::Vec3& eye, bool player, bool second, ItemsView view);
    size_t own_slot(int seat) const;
    void set_car_lod(CarLook& look, size_t slot, ItemsView view, int seat) const;
    bool licence_view_ = false; // collect_items: the licence menu's box
    bool menu_view_ = false;    // collect_items: the race behind a menu (the licence menu's box too)
    render::CarDetail car_detail_ = render::CarDetail::Original; // [video] car_detail
    bool per_pixel_reflections_ = false; // [video] car_reflection_method with the GPU's stencil (App::per_pixel_reflections)
    bool all_nearest_ = false;
    render::DetailPlan detail_plan_;
    bool showroom_wheels_ = false; // [video] showroom_wheels (read_showroom)
    bool view_logged_ = false;     // the race's 3D view size and display settings are in the log (render_drive)
    std::vector<render::DrawItem> env_items_;
    bool env_gt3_scene_ = false; // the map holds GT3's reflection scene: use GT3's lookup
    std::vector<RecordEntry> records_;
    std::vector<std::string> record_names_;
    RecordsPanel records_panel_;
    bool records_loaded_ = false;
    bool demo_ = false;                  // the disc's demonstration plays (DEMO, the theater's, the licence box)
    std::optional<Replay> pre_demo_run_; // the player's run, kept for replay / save
    // The live run's replay as it ended (latch_run_replay): its replays, the menu's backdrop and the licence preview
    // rebuild the field, so the field no longer holds the run.
    std::optional<Replay> run_replay_;
    // After a run (screen_race_post_run.cpp): what the exit transition leads to, the replay
    // whose end (or EXIT) goes back to the quick menu (the automatic one, the REPLAY item), the
    // replay due once the run's presentations close, the menu's race in play mode 2.
    ExitThen exit_then_ = ExitThen::RunEnd;
    bool replay_to_menu_ = false, replay_pending_ = false, backdrop_ = false;
    // The quick menus' item switches for this visit (race::QuickMenuItems), and whether the
    // live run so far set a session record (SAVE GHOST, DATA LOGGER; reset at every run start).
    race::QuickMenuItems qm_items_;
    bool run_session_record_ = false;
    // The demonstration stands in the last run's place (DEMONSTRATION; a licence run left with EXIT): GT3 loads
    // demo/%s over the race's data (presentation §A8, §A8c), so the licence box plays it.
    bool demo_loaded_ = false;
    bool exit_finished_ = false;  // pause EXIT was this run's finish
    double overlay_delay_ = race::kRecordOverlayDelay; // finish -> record overlay (s)
    std::vector<double> run_laps_; // the last live run's laps (the replays re-run lap_times_)
    bool abandoned_ = false;
    bool attract_ = false, attract_interrupted_ = false; // title-screen attract demo
    bool race_preview_ = false; // GT Mode's Preview: an attract demo of the chosen event, endless, with the race songs
    bool theater_ = false;     // started by the Replay Theater (theater_replay / theater_demo / logger)
    // The Analyzer (data logger): the theater's (logger_mode_) or the quick menu's; its REPLAY's ghost (track B's lap).
    Analyzer analyzer_;
    GhostLap logger_ghost_;
    bool analyzer_loaded_ = false, logger_mode_ = false;
    u32 logger_begin_ = 0, logger_end_ = 0; // track A's lap in its replay (ticks; the Analyzer's race: track A's device frames)
    // The Analyzer's race on the exact core (exact_analysis_pass): track B's record (its ghost car), the pass's logger tables, the
    // pass's step at each of track A's device frames.
    bool analysis_ = false;
    std::shared_ptr<const sim::exact::RaceRecord> analysis_b_;
    std::shared_ptr<const std::vector<std::map<s32, sim::exact::Snapshot>>> analysis_tables_;
    std::vector<u32> analysis_steps_;
    double logger_acc_ = 0;
    // REPLAY OPTIONS and the replay view mode (presentation §G).
    ReplaySettings replay_settings_;
    ReplaySettings attract_view_; // the attract demo: its picked view mode and target (not stored)
    ReplayOptions replay_opts_;
    bool replay_opts_open_ = false, replay_opts_loaded_ = false;
    double replay_opts_acc_ = 0;
    int replay_focus_ = -1;     // followed car in field replays: -1 the player, else an opponent
    // The followed car's battle partner in view modes 1 and 2 (0 the player's car, i the opponent
    // i - 1; -1 none), the battles and interest scores, the camera's aim moving from the last
    // car (pair, same numbering) over `aim_left_` of `aim_total_` frames, the pad's car step (Up
    // 1 / Down -1) for the next focus frame, Cross's driver's view, the attract demo's car clock
    // (modes 0 / 3).
    int replay_partner_ = -1;
    int onboard_partner_ = -1; // the car mode 2's on-board cut rides (the partner while none runs)
    race::ReplayFocus focus_;
    double focus_acc_ = 0;
    int aim_from_ = -1, aim_from_partner_ = -1, aim_left_ = 0, aim_total_ = 0;
    int focus_step_ = 0;
    bool focus_cut_ = false; // a pad cut (view mode 1)
    int level_step_ = 0, music_cut_step_ = 0; // view mode 1's Up / Down, Right / Left (+1 / -1)
    race::CutClock cut_clock_;               // the camera manager's requests and shot length
    double cut_acc_ = 0;
    race::DissolveClock dissolve_; // the post pass's dissolve from the last picture (presentation §G16)
    race::FinishCue replay_finish_; // a field replay's finish jingle (the followed car's finish)
    std::bitset<sim::exact::kMaxCars> pit_hidden_;
    int hidden_opponent_ = -1;      // collect_items: an opponent not drawn (an on-board replay view)
    bool driver_view_ = false;
    int attract_car_frames_ = 0;
    std::string theater_demo_; // theater_demo: the demonstration's event code
    double attract_limit_s_ = 0; // the attract demo's time limit (GameRequest::time_limit_s, 0 = none)
    static constexpr double kAttractFinishHold = 3.0; // seconds from car 0's last lap to the race's end
    float demo_start_kmh_ = 0;    // demo events: every car starts at this speed
    bool setting_pending_ = false;
    bool tt_failed_ = false;
    SunGlare sun_;
    SunDisc sun_disc_; // drawn after the sky dome (Env0 +0x9D4 / +0x9D8)
    bool no_course_fog_ = SDL_getenv("GT3R_NO_COURSE_FOG") != nullptr; // compare with the old linear fog
    bool no_far_plane_ = SDL_getenv("GT3R_NO_FAR_PLANE") != nullptr;    // compare without GT3's far plane
    bool dof_off_ = SDL_getenv("GT3R_NO_DOF") != nullptr; // compare without the replay depth of field
    bool dof_pyramid_ = false; // [video] depth_of_field = standard (App::depth_of_field)
    bool heat_haze_ = false; // [video] heat_haze = on (default off): replays' heat haze lenses
    bool vignette_ = true;   // [video] replay_vignette = off (default on): no replay vignette
    bool trail_ = true;      // [video] replay_trail = off (default on): no trail in replay view mode 1
    // The optional rendering passes (race/cinema_scene.h): the player's settings for them, read as the race starts.
    // passes_frame_: what the main view draws with this frame (decided before its items, which it changes); none until
    // the GPU has their pipelines (App::prepare_rendering_passes), and none in a split screen, a headset or a picture
    // made of several renders (photo mode's shutter, the video export, Super Sampled PS2).
    race::RenderingPasses passes_;
    render::SpriteTexture road_sun_;
    float road_sun_x_ = 0, road_sun_z_ = 0;
    bool night_for_passes() const;
    void prepare_road_sun(App& app);
    struct PassesFrame {
        bool on = false;    // any tier
        bool cars = false;  // the cars' items marked for the passes (tiers 2 to 4)
        bool shadow_maps = false; // the car shadow maps stand in for the cars' thrown shadows
        bool full = false;  // tiers 2 and 3 (lights, materials, shadows, ambient occlusion, motion blur)
        bool spray = false; // tier4: the volumetric spray in place of the tyre smoke puffs
        bool night = false; // race::night_course
    } passes_frame_;
    std::vector<render::Mat4> prev_body_; // each car's body frame when last drawn, by slot (CarLook::slot)
    std::vector<u64> prev_body_frame_;    // ... and the frame it was (frame_serial_; 0: none)
    VolumetricSpray vol_spray_;           // tier4's input, stepped with the tyre smoke (update_smoke)
    bool vol_spray_active_ = false;
    // A mod course's weather (race/weather.h): what [weather] asks for, at [video] weather_effects' level. weather_t_
    // is the run's clock for it (its ticks from the run's start: the same in the replay), weather_heard_t_ where the
    // thunder has been played to; the cameras' last places and velocities by seat, for the streaks' slant.
    course::CourseWeather weather_;
    render::WeatherEffects weather_level_ = render::WeatherEffects::Off;
    race::LightningSchedule lightning_;
    race::Rain rain_;
    race::WeatherSound weather_sound_;
    double weather_t_ = 0, weather_heard_t_ = 0;
    struct WeatherEye {
        render::Vec3 eye, velocity;
        u64 frame = 0;
    } weather_eye_[2];
    bool weather_on() const { return weather_level_ != render::WeatherEffects::Off && weather_.any(); }
    float weather_flash();
    void add_rain(const render::Vec3& eye, const render::Vec3& right, const TyreSmoke::View& v, int seat);
    render::CinemaFluidFrame fluid_frame_;
    std::vector<render::CinemaLight> cinema_lights_; // tier3's lights this frame
    std::vector<LampGlows::WorldLamp> world_lamps_;  // the course's lamps (collected on first use)
    bool world_lamps_ready_ = false;
    std::vector<std::pair<float, size_t>> near_lamps_;
    // Decides passes_frame_ for the main view (render_drive), and after its items fills `o.cinema`.
    void decide_passes(App& app, bool flat_view);
    // `focus`: the followed car's position (the shadow maps' and the spray grid's centre). `own_car`: the player's car
    // drawn; `hidden_opponent`: the opponent the camera rides (-1: none).
    void apply_passes(render::DrawOptions& o, const render::Vec3& focus, bool on_board, bool own_car, int hidden_opponent);
    // A car's items [first, end) on `slot` for the passes (race::mark_car_items), with its body frame the frame before.
    void mark_car(size_t slot, size_t first, size_t end, const render::Mat4& body);
    LampGlows lamps_;
    // The passes between the 3D scene and the grade, and the replay vignette (presentation §L6):
    // the heat haze lenses (stepped every 60 Hz tick), and this frame's batches for View3D.
    HeatHaze haze_;
    std::vector<HazeLens> haze_lenses_;
    render::ScreenBatch haze_batch_, overlay_batch_, overlay2_batch_, vignette_batch_;
    int view_frame_ = 0, haze_log_ = 0; // GT3R_RACE_DEBUG's haze lines: the main view's frames (as GT3R_CAPTURE3D counts)
    // This frame's passes on the main view's options: the overlay (glare, lamps) for `rect`
    // (`second`: player 2's view, `glow`: the view's cars, null for no lamp glows); the haze and
    // the vignette (replays only).
    void add_screen_passes(render::DrawOptions& o, const SDL_FRect& rect, const CameraRig& cam, float sun_visibility,
                           bool second, bool split, const GlowCars* glow);
    int sun_log_ = 0;
    Billboards billboards_;
    bool original_res_ = false, original_nearest_ = true;
    double script_time_ = 0;
    double leave_clock_ = 0; // preset leave: seconds since the finish
    double license_clock_start_ = 0; // a licence test's clock origin: GO, or a flying test's first line crossing (race time)
    std::optional<BestLicense> best_license_; // the best finished licence run of this visit
    int demo_drive_tick_ = 0; // preset demo_drive: ticks since the run started
    bool preview_ = false;               // licence menu: the demonstration in the preview box
    bool run_preview_ = false;           // ... or the player's own run replaying (after a test)
    int exit_transition_ = -1;           // frames into the race -> menu transition (-1: none)
    static constexpr int kExitHold = 10, kExitWash = 8;
    bool prerace_ = false;
    bool free_run_ = false;              // free run before a GT race (back to the pre-race menu)
    // The last free practice of the visit: each entry's best lap (0 the player, k opponent k - 1; empty before the first),
    // and the grid it left (race::practice_grid; empty: the event's), which the race and later practices start from.
    std::vector<u32> practice_best_;
    std::vector<int> practice_grid_;
    std::vector<u32> practice_entry_best_; // each entry's best lap so far (entry + 0x11D8), the next practice's start
    // Ours (Expert mode > Shuffle grid): the attempt's drawn grid seed (race::FieldConfig::shuffle_seed) — one draw per
    // attempt, shared by its field builds (the pre-race entry list shows the draw the race start uses); drawn at the
    // attempt's first build, dropped where a new attempt begins (entering the race; a RETRY after a finished run).
    std::optional<u32> shuffle_grid_seed_;
    static constexpr int kNoPoleCar = -100;
    // Gran Turismo Concept's pod races (concept §9.2): the event is one (its test kind is 5); the display's three
    // notes at the start of a live one-player run (once a run); a player's car's stop prompt now (player 0 / 1: 0 none,
    // 0x10, 0x11).
    bool pod_race() const;
    bool pod_intro_posted_ = false;
    int pod_prompt(int player = 0) const;
    // A player's car disqualified at the line (the race's event 11 on its car: the pod display's examination message,
    // SimpleExamDisplay, race::ConceptExamMessage): seconds since, -1 none. One player: the disc's
    // RACEDISPLAY_Disqualification fades in, is held and fades out, with the fail jingle, then the race ends (event 1);
    // two players: each half's message stays once held (no jingle), and the race ends once both are (RacePOD2PDisplay).
    std::array<double, 2> pod_dq_t_{-1.0, -1.0};
    bool pod_disqualified() const { return !two_player_ && pod_dq_t_[0] >= 0; }
    // The display's step (1: the step of the disqualification, its stage 1).
    int pod_dq_frame(int player) const { return int(std::lround(pod_dq_t_[size_t(player)] * 60.0)); }
    bool practice_ready_posted_ = false;   // the free practice's "Qualifying starts after 1 warm-up lap" (once a run)
    bool practice_pit_exit_ = false;       // the player's car left the pit lane this step (START, count_s)
    int practice_pole_car_ = kNoPoleCar;   // the free practice's P.P. car (-1 the player, k opponent k; none before a lap)
    bool music_on_ = true, menu_music_on_ = true, rumble_on_ = true, rumble2_on_ = true;
    bool wheel_force_on_ = true, wheel_force2_on_ = true; // the GT FORCE Force Feedback options
    bool aids_options_apply_ = false, asm_on_ = true, tcs_on_ = true;
    int assist2_ = -1; // Concept's 2 player car page: player 2's driving assist (0 ASM and TCS, 1 TCS, 2 neither; -1 as player 1)
    bool race_se_ = true, replay_se_ = true, ghost_on_ = true, wide_mode_ = false;
    QuickMenu quick_menu_;
    RaceResultLatch result_latch_;
    std::optional<std::vector<ResultRow>> latched_rows_; // the result menu's rows, kept with the latched result
    // The last pre-race menu's list (the grid, no times): a championship round left by pause EXIT
    // shows it in its result menu (race::result_menu_list).
    std::optional<std::vector<ResultRow>> prerace_rows_;
    PauseMenu pause_menu_;
    bool pause_loaded_ = false;
    PointerInput menu_pointer_; // taps, clicks and hovers on the quick menus and the pause window
    SDL_FRect menu_frame_{};    // where those menus were last drawn (UI units)
    menu::flow::MenuSounds quick_sounds_; // the menus' sound effects (quick / pause menus)
    bool quick_sounds_tried_ = false;
    ResultsOverlay results_;
    race::ResultPanelFlow result_panel_; // the panel's pages after the finish (1P races)
    TimeTrialOverlay tt_overlay_;
    LicenseResultOverlay license_overlay_;
    std::unique_ptr<render::PrizeView> prize_; // licence medal model
    int shown_medal_ = -1;
    bool run_recorded_ = false;     // this run went into the records (record_run)
    bool top3_pending_ = false;     // its name entry is up: the Top 3 again once it closes
    bool prize_shown_ = false;      // the race showed its prize page / arcade trophy (GameResult::prize_shown)
    bool any_run_recorded_ = false; // GameResult::records_done
    std::optional<text::StringTable> race_strings_;
    bool race_strings_tried_ = false;
    // The program's realtime text groups read so far (game::find_realtime_group), by group name.
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> program_texts_;
    double odometer_m_ = 0;
    std::vector<double> opp_trip_m_; // each opponent's trip this race (m)
    std::vector<float> opp_top_kmh_; // each opponent's speedometer top speed (-1: not yet read)
    bool from_menu_ = false;
    bool scripted_ = false; // a menu launch with GT3R_RACE set (no pre-run quick menu unless qm=)
    App* app_ = nullptr;
    bool debug_ = SDL_getenv("GT3R_RACE_DEBUG") != nullptr;
    int debug_ticks_ = 0;
    bool show_perf_ = false;
    u16 race_prev_ = 0; // race pad buttons of the last frame (edges)
    bool init_ = false, db_ok_ = false, hud_loaded_ = false, paused_ = false;
    bool launch_failed_ = false; // a menu's (or the lobby's) race could not be set up: its message (error_) is up
    bool launch_failed_press_ = false, launch_failed_tap_ = false; // a tap or click begun and ended on that message
    menu::flow::LoadingPicture loading_; // the menu's frame and transition (or our own black one)
    SDL_Texture* loading_own_ = nullptr;  // the black frame when no menu frame was handed over
    u64 loading_ns_ = 0;                  // when the loading picture was last drawn
    bool loading_drawn_ = false, begin_pending_ = false;
    Stage stage_ = Stage::Select;
    std::string error_, course_name_;
    std::string title_name_; // the course table's name for the start title (presentation §B3; may be empty)
    data::CarDatabase db_;
    std::vector<CourseEntry> courses_;
    std::vector<CarEntry> cars_;
    int course_sel_ = 0, car_sel_ = 0, pause_sel_ = 0;
    bool pause_more_ = false;
    UiRect pause_options_{}, pause_photo_{}, pause_back_{};
    MenuList pause_rows_;
    MenuConfirm pause_confirm_;
    std::optional<race::PhotoCamera> photo_; // photo mode is on (paused, over the Select list)
    float photo_alpha_ = 0;           // the paused moment: its place in the tick and the player's car there
    sim::VehicleState photo_state_;
    std::optional<float> alpha_at_;   // frame_alpha's override while a photo render draws
    bool photo_save_ = false;         // Cross pressed: the photo is saved once it is finished
    std::deque<PictureWriter::Ticket> photo_saves_; // photos being written
    race::PhotoHistory photo_history_; // the replay's or race's last ticks (a shutter longer than one)
    std::vector<sim::VehicleState> photo_cars_; // record_photo_history's, kept between ticks
    u32 photo_ticks_ = 0;             // ticks pushed into it
    std::optional<float> photo_time_; // the photo render drawing now: its time
    u16 photo_buttons_ = 0;           // the pad's buttons last frame (the D-pad's presses)
    bool photo_menu_ = false;         // the camera menu shown
    int photo_menu_row_ = 0;          // its row (kPhotoMenuRows)
    race::PhotoAspect photo_aspect_ = race::PhotoAspect::Wide; // the frame's shape (kept between photos)
    race::PhotoGrid photo_grid_ = race::PhotoGrid::Off;
    race::PhotoOrientation photo_orientation_ = race::PhotoOrientation::Landscape; // (kept between photos)
    int photo_fstop_ = race::kDefaultFStop;  // into race::kFStops (kept between photos)
    render::Mat4 photo_shear_;               // the photo render's lens shear (race::PhotoLens), identity else
    bool photo_fast_ = false;         // L3's faster move
    bool photo_triangle_rolled_ = false; // Triangle held this time rolled (so its release is no back)
    // Replay scrubbing (app/replay_scrubber.h: the transport, the scrub controls, the seek, the timeline; race/replay_scrub.h).
    ReplayScrubber scrubber_;
    race::KeyframeStore<ReplayKeyframe> keyframes_;
    race::DroppedKeyframes<ReplayKeyframe> dropped_keyframes_;
    PointerInput scrub_pointer_;
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    static constexpr size_t kReplayNearBytes = size_t(8) << 20; // the near states' memory at most, beside the keyframes' (phones)
#else
    static constexpr size_t kReplayNearBytes = size_t(32) << 20; // the near states' memory at most, beside the keyframes'
#endif
    const race::KeyframeLimit keyframe_limit_ = race::KeyframeLimit::of(platform::is_mobile(), SDL_GetSystemRAM());
    bool seeking_ = false;     // tick() runs a seek's steps (no sounds)
    bool scrub_muted_ = false; // the car sounds were stopped for the scrubbing (paused, seeking, not 1x)
    std::optional<float> photo_focus_; // the focus set at the crosshair (m)
    static constexpr double kFocusHold = 0.5;      // s Square / the crosshair is held before it focuses
    static constexpr int kFocusFlashes = 3;        // the focus point's red flashes once focused
    static constexpr double kFocusFlashTime = 0.6; // s for all of them
    double photo_focus_hold_ = 0;  // how long the focus is held now (s)
    double photo_focus_flash_ = 0; // the flashes' time left (s)
    static constexpr double kMenuIdleHide = 5.0; // s: the camera menu hides after the photo, with no input (controller)
    static constexpr double kLegendIdleHide = 10.0; // s: the controls' legend hides after the photo, with no input
    bool photo_legend_ = true;     // Start: the controls' legend on (kept between photos)
    bool photo_legend_shown() const;
    double photo_input_idle_ = 0;  // s since the pad last pressed or moved anything
    race::PhotoMode photo_mode_ = race::PhotoMode::Free; // resolve_photo_follow's
    int photo_target_ = 0;
    int photo_focus_car_ = -1;     // the car the last focus hit (-1 none: resolve_photo_follow)
    race::TitleClock title_clock_;
    race::ReplayMarkTimer mark_timer_;
    int last_shot_ = -2; // the director's cut the shot filter was rolled for
    u32 paint_seed_ = GameRandom::kBootSeed;   // race_info_random() before this race's paint draw
    std::optional<u32> paint_seed_override_;     // the next build re-runs a replay's paint draw
    // The paint draw of this race (GT3 draws it once into the race's entries, which every run of the race uses: the
    // pre-race backdrop, free practice, retries): the entries it was drawn for, their paints and the seed it started from.
    std::vector<PaintEntry> drawn_paint_entries_;
    std::vector<int> drawn_paints_;
    u32 drawn_paint_seed_ = GameRandom::kBootSeed;
    // The paints actually used for the current build's visuals, player first and then opponents. Unlike
    // drawn_paints_, this is post custom-paint resolution and is what a suspend checkpoint's GPNT rows describe.
    std::vector<int> visible_paints_;
    // Validated GPNT rows of a cold-resumed checkpoint in the same screen order, before the first shell is built.
    std::optional<std::vector<int>> restored_visible_paints_;
    SDL_FRect frame_rect_{0, 0, 0, 0}; // the 3D frame's rectangle last drawn (UI units)

    CarSetup car_;
    std::unique_ptr<RaceTrack> track_;
    RaceVehicle* vehicle_ = nullptr; // the run's field's player
    std::unique_ptr<RaceField> field_;
    std::unique_ptr<RaceField> solo_field_; // a solo run on the exact core (exact_solo)
    std::vector<std::shared_ptr<CarVisual>> opp_visuals_;
    race::KeptModels<CarVisual> kept_opponents_; // the last build's opponent models, for the next (race/kept_models.h)
    race::KeptModels<CarVisual> kept_second_;    // and its player 2's
    bool race_mode_ = false;
    // --- online battle (docs/dev/ONLINE.md) ---
    bool online_ = false;
    bool focus_quiet_ = false; // ours: the window lost the focus in an online race (race::FocusLoss::Quiet): motors still
    // The online race's state (screen_race_online.cpp; only read in online races).
    struct Online {
        NetWait wait = NetWait::None;
        double start_at = 0;         // net::now_ms() of the countdown start
        long long ticks = 0;         // ticks run since then
        std::vector<int> player;     // opponent index -> player id (a CPU car's: net::kCpuId + k)
        std::vector<int> paint;      // opponent index -> paint
        std::vector<std::string> names;
        std::string my_name;         // ours in the session, kept when the connection goes
        std::vector<std::string> wheel; // opponent index -> the wheel its car wears (a garage car's fitted one), "" = its own
        // The host's CPU cars (docs/dev/ONLINE.md "CPU cars"), by opponent index: a CPU car, and one this machine runs (we
        // host it); our CPU cars' state ticks and whether their finishes went out.
        std::vector<bool> cpu, local;
        std::vector<u32> cpu_tick;
        std::vector<bool> cpu_finish_sent;
        std::vector<double> reported_contact; // opponent index -> race time its machine (or the host) last reported a hit
        std::vector<RemoteCar> cars;
        bool finish_sent = false, lost = false, loaded_sent = false, left = false;
        u32 state_tick = 0;
        Bytes car_info; // our game::OnlineCar
        bool physics = SDL_getenv("GT3R_NET_PREDICT") == nullptr || SDL_getenv("GT3R_NET_PREDICT")[0] != 'd'; // "dead" = dead reckoning
        std::vector<float> top_speed; // opponent index -> its car's geared top speed (m/s; plausibility)
        int contacts_applied = 0; // hits only the other machine saw
        int contacts_sent = 0;    // hits ours saw, sent to the other cars' owners
        std::vector<bool> ghost;   // remote cars currently ghosted (any rule)
        std::vector<Plausibility> checks;
        std::vector<double> claims; // finish claims not yet checked against what we saw
        net::PadInput inputs[net::kInputHistory];
        int input_count = 0;
    } net_;
    // 2P battle (split screen): player 2 drives the field's second car with pad 2.
    bool two_player_ = false;
    OpponentEngines opp_engines_;
    // This start's engine bank files, each read once (start, load_opponent_cars).
    EngineBanks engine_banks_;
    RaceSfx sfx_;
    CarSfx car_sfx_, car_sfx2_;
    std::vector<CarSfx> opp_sfx_; // every other car's tyre loops (sound §7.6)
    float ffb_wall_ = 0, ffb_car_ = 0, ffb_wall2_ = 0, ffb_car2_ = 0; // strongest hits since the last frame
    CarExtraSounds extra_, extra2_;
    SoundCar sound_car_, sound_car2_;
    // The other cars' extra sounds (their wind is OpponentEngines'): heard as the camera's target in
    // a replay car mount (turbo, whine, in-car), else a gearbox whine on the TV cameras.
    struct OpponentSound {
        CarFacts facts;
        SoundCar car;
        CarExtraSounds extra;
    };
    std::vector<OpponentSound> opp_sound_;
    CourseAmbience crss_;
    CourseAmbiencePlayer crss_player_;
    bool crss_ok_ = false;
    int last_count_ = -1;
    bool flying_runup_ = false; // last tick was in the flying run-up
    double flying_go_t_ = -1;   // race_time_ of the flying start's signal (< 0: not yet)
    CarColors colors_;
    ControlMapper controls2_;
    HShifter shifter2_;
    PadState shifted2_; // player 2's race pad as the H-pattern shifter's gates change it (the race reads it in the step)
    CameraRig camera2_;
    RumbleModel rumble2_;
    EngineSound engine2_;
    sim::ControlInputs last_in2_;
    sim::VehicleState render_state2_;
    std::unique_ptr<render::View3D> view2_;
    std::unique_ptr<render::View3D> mirror_view_, mirror_view2_;
#if GT3R_XR
    std::unique_ptr<render::View3D> vr_views_[2]; // the eyes (screen_race_vr.cpp)
#endif
    int driver_side_ = 0; // the seat the player's car has its driver in: -1 left, 1 right, 0 unknown (build_player_visual; [vr] seat_side = car)
    std::vector<std::unique_ptr<render::View3D>> icon_views_; // car pictures (draw_car_icon), one per slot
    std::map<std::string, float> icon_heights_;              // car label -> chassis height (mm) for its picture
    std::shared_ptr<CarVisual> car2_visual_;
    bool finished2_ = false;
    int finish_position2_ = 0;
    u16 pad2_prev_ = 0;
    std::string race_event_;
    std::vector<std::string> race_opponents_;
    // Quick race's custom race (GameRequest::opponent_paints / opponent_skills / opponent_tires / no_rubber_band / laps /
    // player_slot); a replay's paints; a championship's field after its first round (its paints).
    std::vector<int> race_opponent_paints_;
    std::vector<u32> race_opponent_color_ids_; // opponents drawn here from a pool: each entry's paint (race::pool_color_id)
    std::vector<std::string> race_opponent_skills_;
    std::vector<int> race_opponent_tires_;
    bool race_no_rubber_band_ = false;
    bool race_grid_by_power_ = false; // GameRequest::grid_by_power
    bool race_listed_grid_ = false;   // GameRequest::listed_grid
    // A mod event race's point-to-point section (data::ModEventRace::section; fractions of the lap), single races only.
    bool race_section_ = false;
    float race_section_start_ = 0, race_section_finish_ = 0;
    int race_chosen_laps_ = 0, race_player_slot_ = -1;
    bool race_big_field_ = false; // GameRequest::big_field
    // A field of ours (Quick race's custom race, a mod event: data::kModEventPrefix), as big as the player or the mod made it, up
    // to sim::exact::kMaxCars cars, the grid past the course's made (FieldConfig::made_grid).
    bool own_field() const { return race_big_field_ || (!race_event_.empty() && race_event_[0] == data::kModEventPrefix); }
    bool field_grid_by_power_ = false; // the field's rules (recorded in replays)
    bool field_made_grid_ = false;     // the field's FieldConfig::made_grid, which its free practice runs with too
    ReplayBattle battle_; // 2P battle: the field's set-up (recorded in replays)
    int race_laps_ = 0;
    bool rolling_ = false;   // rolling start (GT endurance)
    // The event displays (presentation §D6), one per player half: lap times, splits, gaps,
    // "+N Laps" and "%s Pitting in..."; the race gaps' passing order; time trials' best lap
    // of the visit (kept across retries).
    std::array<EventDisplay, 2> event_display_{};
    PassingOrder passing_;
    BestLapSplits best_splits_;
    std::vector<std::string> pending_info_; // this tick's "Pitting in..." messages
    std::array<int, 2> event_icon_car_{-1, -1}; // the gap's car picture per half (set by hud_data)
    // Replays of solo runs: the run has ended (its car's crossings post nothing more), and a
    // licence test's time at its end has been posted.
    bool replay_run_ended_ = false, replay_license_posted_ = false;
    // The HUD's lap-time list and Total per player half (presentation §D4): the live run's
    // laps (the last 8 kept), how many, their sum; and the visit's fastest lap of every car
    // (races; kept across retries).
    struct LapList {
        std::vector<double> recent;
        int count = 0;
        double sum = 0;
        void add(double t);
    };
    std::array<LapList, 2> lap_lists_{};
    long long session_best_ms_ = -1;
    std::string license_event_;   // licence test event ("" = not a licence test)
    // Gran Turismo Concept's course license with the pace car (concept §9.2, RaceTraining): the test with one computer car,
    // the event pool's third entry, under the pace-car conductor (sim::exact::Conductor::Training).
    bool pace_car_ = false;
    u32 event_paint_id_ = 0xFFFFFFFFu; // licence test, attract demo: the slot-0 car's colour id (0xFFFFFFFF = none)
    bool draw_player_paint_ = false;   // attract demo: the slot-0 car has no colour id, so the paint draw gives it one
    // Machine tests (presentation §B7): the test (the event's test byte) and the run's timing
    // points; machine_time_ is the time to the goal (s since GO), -1 before it.
    std::optional<MachineTest> machine_;
    std::vector<MachineTest::Crossing> machine_marks_; // this tick's timing points (lap_events)
    double machine_time_ = -1;
    float top_speed_kmh_ = 0;     // best speed of the run until its finish (GameResult::top_speed_kmh)
    float hud_top_kmh_ = 0;       // the HUD's highest speed so far (the top-speed test's "Best" line)
    LicenseRun license_; // the licence test's rules and, once it ends, its result (the race flow judges it)
    std::optional<DemoReplay> disc_demo_; // demo/<event>: the game's demonstration run
    std::shared_ptr<const sim::exact::RaceRecord> demo_record_; // its race on the exact core (race::demo_record)
    bool disc_demo_tried_ = false;
    size_t demo_tick_ = 0;
    bool demo_logged_ = false; // a demonstration: its result logged
    LicenseTimes license_times_;
    double tt_hold_ = 0;     // seconds of standing-start hold left (time trial / licence)
    EventStart tt_start_;    // time trial / licence event start (flying start when initial speed > 0)
    double time_limit_ = 0;  // time-limited race (s), 0 = laps
    bool finished_ = false;
    bool end_recorded_ = false; // the run's end is a recent event (base/flight_recorder.h) once
    int finish_position_ = 0;
    std::unique_ptr<CourseScene> course_scene_;
    // The course's animations (CourseScene: CLUT animations and moving nodes; the wet road's and
    // the billboards' CLUT animations): restarted with every run, advanced by the race steps,
    // uploaded once per drawn frame.
    void restart_course_animations(float countdown) {
        if (course_scene_) course_scene_->restart_animations(countdown);
        wet_.clut_animations().restart(countdown);
        billboards_.clut_animations().restart(countdown);
    }
    void animate_course(float seconds) {
        if (course_scene_) course_scene_->animate(seconds);
        wet_.clut_animations().animate(seconds);
        billboards_.clut_animations().animate(seconds);
    }
    void upload_course_animations() {
        if (course_scene_) course_scene_->upload_animations();
        wet_.clut_animations().upload();
        billboards_.clut_animations().upload();
    }
    // The course's animations as they stand: a replay keyframe's, and photo mode's at the paused moment, which each of
    // its renders starts from (screen_race_photo.cpp: photo_animate) and leaves them as again.
    struct CourseAnimations {
        CourseScene::AnimationState course;
        std::vector<ClutPlayer> wet, billboards;
    };
    CourseAnimations course_animations() const {
        return {course_scene_ ? course_scene_->animation_state() : CourseScene::AnimationState{}, wet_.clut_animations().state(),
                billboards_.clut_animations().state()};
    }
    void set_course_animations(const CourseAnimations& a) {
        if (course_scene_) course_scene_->set_animation_state(a.course);
        wet_.clut_animations().set_state(a.wet);
        billboards_.clut_animations().set_state(a.billboards);
    }
    std::optional<CourseAnimations> photo_anims_;
    bool photo_haze_ = false; // the replay's shot photo mode opened on had the heat haze (CameraRig::replay_haze)
    void photo_animate(float seconds); // the moment's animations, then `seconds` on, uploaded
    void photo_anims_back();           // the moment's again (uploaded with the next frame)
    std::unique_ptr<CarVisual> car_visual_;
    std::unique_ptr<render::View3D> view_;
    std::vector<render::DrawItem> items_;

    FixedStep step_{sim::kDefaultTickHz};
    sim::VehicleState prev_, render_state_;
    sim::ControlInputs last_in_;
    ControlMapper controls_;
    HShifter shifter_; // the H-pattern shifter's gates on the race pad (race/h_shifter.h)
    RumbleModel rumble_;
    CameraRig camera_;
    Hud hud_;
    bool reset_overlays_ = true;
    std::shared_ptr<const overlay::CarSheet> overlay_car_; // this race's, for Lua HUD mods
    std::shared_ptr<const overlay::CourseSheet> overlay_course_; // likewise
    std::vector<overlay::Entry> overlay_entries_;
    overlay::SoundQueue overlay_sounds_; // the overlays' sound.play
    bool overlay_manual_ = false, overlay_follow_ = false;
    bool can_direct_overlay() const;
    bool overlay_view() const;
    overlay::Session overlay_session() const;
    void sample_overlay(App& app);
    std::span<const overlay::Command> prepare_overlays(App& app, Ui& ui, HudData& d);
    EngineSound engine_;
    MotorBanks motor_, motor2_; // synthesised banks when player 1's / player 2's car is an electric mod car
    // The engine sound each player's banks were loaded for (load_player_engines).
    struct EnginePick {
        u16 id = 0;
        u8 variant = 0;
        std::string dir, label;
        bool operator==(const EnginePick&) const = default;
    };
    EnginePick engine_pick_[2];
    ReplayRecorder recorder_;
    Replay replay_;
    ReplayPlayer player_;
    bool replaying_ = false;
    CameraMode drive_camera_ = CameraMode::Bumper; // the driver's view to return to after a replay
    // The original's ghosts (presentation §G11). The whole-run ghost (licence tests, time trials, machine tests) is a
    // car of the race (ExactFieldOptions::ghost): its run's record and time; the session's best run (the last run that set
    // the session record; a free run: the run that drove its best lap): its time and recording (what SAVE GHOST writes),
    // whose record becomes the ghost after a run that beats it. A free run's lap ghost is its race's own (the free run's
    // recorders, exact_free_run_).
    std::shared_ptr<const sim::exact::RaceRecord> ghost_record_, best_run_record_;
    double ghost_time_ = -1;
    double best_run_time_ = -1;
    std::optional<Replay> best_run_replay_;
    bool best_lap_in_run_ = false; // a free run: this run drove the session's best lap
    bool ghost_shown_ = true;      // Select's ghost display switch (the visit's)
    bool ghost_ask_ = false;       // the next quick menu opens on "Update Ghost?" (the Ghost option off)
    u32 lap_ticks_ = 0, lap_begin_tick_ = 0;
    bool was_started_ = false;
    std::unique_ptr<GtrcScript> gtrc_;
    ReflectionDiscMesh reflection_discs_, reflection_discs2_; // point-light courses: the lamps' discs in the reflection maps (player 2's half: the second)
    ReplayDirector director_;
    ReverbAmbience ambience_;
    RaceMusic music_;
    int music_start_type_ = 2;          // the field event's start type (start jingle; music §2)
    double music_license_end_s_ = -1;   // the live licence run's end (race time), for its replay's finish cue
    bool music_license_failed_ = false; // the live licence run failed (its replay's fail jingle; music §3.1)
    std::string toast_;
    double toast_time_ = 0;
    double song_shown_ = 0; // draw_song after a skip while driving: seconds left
    race::SongSkipHold song_hold_, pause_song_hold_; // the song controls / the pause screen's L1 / R1 held
    // The song panel as draw_song last drew it with its controls (UI units; w 0: none), and its
    // Previous / Next ends' width: the video export's setup taps them.
    struct SongPanel {
        float x = 0, y = 0, w = 0, h = 0, side = 0;
    } song_panel_;
    bool show_replays_ = false;
    DriveLists drive_lists_;
    MenuTools replay_tools_;
    MenuList replay_list_;
    PointerInput select_pointer_;
    void prepare_lists();
    std::vector<ReplayFile> replay_files_;
    double race_time_ = 0, clock_ = 0, frame_ms_ = 0;
    Uint64 last_counter_ = 0;
    Perf perf_;
};

} // namespace gt3r::race_screen
