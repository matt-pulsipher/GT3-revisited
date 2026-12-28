// The race screen: every race, solo run, replay and demonstration (on the exact core, race/exact_field.h). The
// race steps at a fixed rate (RaceField::tick_hz) decoupled from the frame rate; rendering interpolates between the last
// two steps. On its own (--screen race): choose a course and a car, then a time trial.
//
// Driving controls come from each player's race pad (InputManager::race_pad: the race
// layout, modern or GT3's own, with buttons in GT3's meaning): Cross throttle, Square brake
// (pressure), Circle handbrake, Triangle reverse, left stick / d-pad steer, R2/L2 shift
// (manual), R1 camera, L1 look back, Start pause (Restart /
// camera / gearbox / exit). See race/controls.h and docs/INPUT.md.
//
// GT3R_RACE="course=trialmt,car=r34_gtr_v_99,cam=0,auto=1,warp=6,mt=0,quit=20,paint=0"
// skips the selection: auto=1 lets the race's AI drive the player's car, warp=N
// simulates N seconds before the first frame (driving screenshots with
// --shot), quit=N exits after N seconds (frame-time measurements).
//
// The screen core: construction (menu, online, --screen race), the Screen interface
// (update / render dispatch between the selection and the drive), init, the toast and the
// perf log, and the public entry points (menu request handler, make_*_race_screen, the
// --screen registration).
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "game/data/mod_event_def.h"
#include "base/flight_recorder.h"
#include "base/frame_clock.h"
#include "game/gt_catalog.h"
#include "game/language_rules.h"
#include "platform/render_scale.h"
#include "formats/db/gt_db.h"

#include <algorithm>

namespace gt3r::race_screen {

namespace {

// Benchmark replay music: one deterministic disc song in an in-memory playlist.
// Even with replay BGM off, the same silent song supplies the same markers to
// the camera director instead of inheriting playlist position.
std::optional<u64> benchmark_fixed_song(App& app, BenchmarkSession* benchmark) {
    if (!benchmark) return std::nullopt;
    const benchmark::MusicMode mode = benchmark->config().music_mode;
    if (mode == benchmark::MusicMode::Inherit) return std::nullopt;
    benchmark::MusicFacts music;
    music.mode = benchmark::music_mode_name(mode);
    music.pinned_playlist = true;
    music.write_suppressed = true;
    music.music_source = "original";
    music.music_mix = "shuffle";
    std::vector<std::string> files = app.audio().bgm().files(*app.vfs(), bgm::kRace);
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        music.mode = "off";
        music.pinned_playlist = false;
        benchmark->note_music_selection(music);
        app.config().set("options", "replay_bgm", "off");
        return std::nullopt;
    }
    const std::string& file = files.front();
    const u64 id = db::id_hash(file);
    music.file = "bgm/" + file;
    music.id = benchmark::hex64(id);
    music.source = app.vfs()->source_of(music.file);
    benchmark->note_music_selection(music);
    return id;
}

} // namespace

// The menus' logical keys from a pad (menus §2): confirm = Circle or Cross,
// cancel = Triangle or Square, the left stick doubles the D-pad.
u16 menu_keys(const PadState& pad) {
    using menu::flow::MenuKey;
    u16 k = 0;
    auto set = [&](MenuKey key, bool on) {
        if (on) k |= menu::flow::key_bit(key);
    };
    set(MenuKey::Up, pad.down(PadButton::Up) || pad.axis(PadAxis::LY) < 0x40);
    set(MenuKey::Down, pad.down(PadButton::Down) || pad.axis(PadAxis::LY) > 0xC0);
    set(MenuKey::Left, pad.down(PadButton::Left) || pad.axis(PadAxis::LX) < 0x40);
    set(MenuKey::Right, pad.down(PadButton::Right) || pad.axis(PadAxis::LX) > 0xC0);
    set(MenuKey::Confirm, pad.down(PadButton::Circle) || pad.down(PadButton::Cross));
    set(MenuKey::Cancel, pad.down(PadButton::Triangle) || pad.down(PadButton::Square));
    set(MenuKey::Start, pad.down(PadButton::Start));
    set(MenuKey::Select, pad.down(PadButton::Select));
    set(MenuKey::L1, pad.down(PadButton::L1));
    set(MenuKey::R1, pad.down(PadButton::R1));
    return k;
}

RaceScreen::RaceScreen(MenuLaunch l, bool debug_preset) : preset_(debug_preset ? read_preset() : DebugPreset{}), launch_(std::move(l)) {
    from_menu_ = true;
    loading_ = menu::flow::race_loading_picture(); // what the menu left on screen (menus §6)
    scripted_ = preset_.have; // GT3R_RACE given (screenshots / tests)
    preset_.have = true;
    // Replay Theater (docs/dev/RACE.md "Replay Theater"): a saved replay, or the disc's
    // demonstration of an event (run as its licence test / arcade time trial with the
    // demo's inputs), played once; then back to the theater with no result.
    menu::flow::GameRequest& rq = launch_.request;
    if (rq.mode == "theater_replay") {
        theater_ = true;
        preset_.replay = rq.replay_file;
    } else if (rq.mode == "logger") { // the Analyzer: track A's replay (B from replay_file2)
        theater_ = logger_mode_ = true;
        preset_.replay = rq.replay_file;
    } else if (rq.mode == "theater_demo") {
        theater_ = true;
        theater_demo_ = rq.event;
        preset_.demo = true;
        if (rq.event.size() == 8 && rq.event.rfind("AT", 0) == 0) { // arcade time trial NN
            rq.mode = "time_trial";
            rq.course = "tt" + rq.event.substr(2, 2);
            rq.event.clear(), rq.race_code.clear();
        } else {
            rq.mode = "go_license";
            rq.practice = true; // nothing goes into the GT Mode save
        }
    }
}

RaceScreen::RaceScreen(SuspendedLaunch l) : RaceScreen(MenuLaunch{l.request}, false) {
    suspended_ = std::move(l.restored);
    no_result_ = l.request.practice; // (Quick race's screen, which takes it, is not under a resumed race)
    // Scripted runs: the steps of GT3R_RACE that apply to a race already going.
    const DebugPreset script = read_preset();
    preset_.pause_at = script.pause_at, preset_.exit_laps = script.exit_laps, preset_.leave = script.leave;
}

// Online battle (docs/dev/ONLINE.md): the session's race; leaving returns to the lobby.
RaceScreen::RaceScreen(const OnlineLaunch& l) : preset_(read_preset()) {
    online_ = true;
    preset_.have = true;
    preset_.course = l.course;
    preset_.car = l.car;
    preset_.paint = l.paint;
    preset_.manual = l.manual;
    // The Options' ASM / TCS, as arcade single race takes them (the lobby sets them too).
    aids_options_apply_ = true, asm_on_ = l.asm_on, tcs_on_ = l.tcs_on;
    preset_.laps = l.laps;
    preset_.event.clear(), preset_.tt_event.clear(), preset_.replay.clear();
    preset_.two_player = preset_.watch = preset_.save = false;
    preset_.warp = 0;
    net_.car_info.assign(l.car_info.begin(), l.car_info.end());
}

RaceScreen::~RaceScreen() {
    if (loading_own_) SDL_DestroyTexture(loading_own_);
    if (!app_) return;
    finish_video_export(*app_, true); // (a screen gone mid-export: what was written is kept; sound, pacing back)
    if (ss_drawing_) { // (Super Sampled PS2's holds: 30 frames a second, the render scale, 4:3, MSAA off)
        app_->set_frame_cap(0), app_->hold_render_scale(false), app_->set_aspect_override(std::nullopt);
        if (ss_msaa_ > 1 && app_->gpu()) app_->gpu()->set_msaa(ss_msaa_);
    }
    if (view_) view_->release_picture_targets(); // (the race's or replay's pictures, Super Sampled PS2's size too: off the GPU now)
    app_->remember_race_scale();
    silence(*app_);
    music_.stop(app_->audio());
    ambience_.reset(app_->audio().voices());
}

void RaceScreen::video_settings_changed(App& app) {
    env_cube_on_ = app.car_reflections_on();
    car_detail_ = app.car_detail();
    passes_ = app.rendering_passes(); // (lighting and ray tracing: the device test's trial)
}

void RaceScreen::update(App& app, double dt) {
    // Fades and motion vectors need the time between drawings, including input-only
    // updates. Video export supplies its own replay time below.
    if (export_) frame_dt_ = 0;
    else frame_dt_ += dt;
    if (benchmark_ && stage_ == Stage::Drive && replaying_) {
        step_.reset();
        dt = frame_dt_ = export_tick_dt();
    }
    if (ss_ || ss_drawing_) ss_sync(app);
    // Launched from the menus or online: the loading picture is drawn before each blocking
    // part of the load, the set-up and then the course and cars (menus §6).
    if (!init_) {
        if ((from_menu_ || online_) && !loading_drawn_) return; // the first frame: the picture only
        init(app);
        if (begin_pending_) return;
    } else if (begin_pending_) {
        begin_pending_ = false;
        begin(app);
        return;
    }
    // The run's end (a finish, a licence result, a failed run), once a run: a recent event.
    if (finished_ && !end_recorded_ && !replaying_) {
        end_recorded_ = true;
        flight_recorder::record("race", "end, place %d", finish_position_);
    }
    if (benchmark_ && !benchmark_->playback_started() && !error_.empty()) benchmark_->fail(error_);
    if (benchmark_ && benchmark_->complete()) {
        app.quit();
        return;
    }
    if (launch_failed_) { // the message, then back to the menus with any button or a tap
        if (launch_failed_tap_) {
            app.pop();
            return;
        }
        const MenuInput& m = app.menu();
        for (PadButton b : {PadButton::Cross, PadButton::Circle, PadButton::Triangle, PadButton::Start})
            if (m.pressed(b)) {
                app.pop();
                return;
            }
        return;
    }
    // A video exporting: the replay steps a tick at a time, one update a tick, once that tick's renders are drawn (while
    // they are not, it waits), each tick's sound captured after it (screen_race_export.cpp, app/video_export.h).
    bool exported = false;
    if (export_ && stage_ != Stage::Drive) finish_video_export(app, true); // (the replay left: as a stop)
    if (export_ && stage_ == Stage::Drive) {
        if (!update_export(app)) return;
        exported = true;
        int ticks = 0;
        for (; ticks < 8 && export_ && stage_ == Stage::Drive && export_->run.want_step(); ++ticks) {
            export_->prev = camera_.pose(); // (the renders of the tick run from it to the tick's own placement)
            step_.reset();
            dt = frame_dt_ = export_tick_dt();
            update_drive(app, dt);
            if (export_) export_->run.stepped(app.audio(), player_.done());
        }
        frame_dt_ = export_tick_dt() * ticks; // (the scenery's fades: the ticks stepped, once)
    }
    if (exported) {
    } else if (stage_ == Stage::Select) update_select(app);
    else if (stage_ == Stage::Drive) update_drive(app, dt);
    // Screenshots: the pause menu's Exit in a live run once it has driven exit_laps laps.
    if (preset_.exit_laps > 0 && stage_ == Stage::Drive && !replaying_ && !paused_ && !quick_ && exit_transition_ < 0 &&
        track_ && track_->laps_completed() >= preset_.exit_laps) {
        preset_.exit_laps = 0;
        pause_exit();
    }
    // Tests: leave for the menus a set time after the finish, as the quick menu's Exit.
    // (Also from the run's own replay, which follows the finish at once: the latched result goes back.)
    const bool run_replay = replaying_ && run_replay_ && result_latch_.has() && exit_transition_ < 0;
    if (preset_.leave > 0 && from_menu_ && stage_ == Stage::Drive && ((finished_ && !replaying_) || run_replay)) {
        leave_clock_ += dt;
        if (leave_clock_ > preset_.leave) {
            leave_clock_ = 0;
            preset_.leave = 0;
            quick_ = false;
            leave(app);
            return;
        }
    }
    if (preset_.quit > 0 && (clock_ += dt) > preset_.quit) {
        log_perf(true);
        app.quit();
    }
}

void RaceScreen::on_event(App& app, const SDL_Event& e) {
    if (launch_failed_) { // (a phone has no button to press: a tap or click anywhere returns too, once it has begun here)
        const bool mouse = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP;
        if (mouse && e.button.which == SDL_TOUCH_MOUSEID) return; // (the finger's own events count)
        if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) launch_failed_press_ = true;
        if ((e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && launch_failed_press_)
            launch_failed_tap_ = true;
        return;
    }
    if (editor_) { // the camera editor takes the pointer (and the race never pauses)
        if (stage_ == Stage::Drive) editor_->event(e, editor_scene());
        return;
    }
    if (stage_ == Stage::Drive) camera_.handle_event(e);
    if (landscape_ui()) {
        select_pointer_.event(e, true);
        if (!show_replays_) drive_lists_.event(e);
    }
    if (quick_ || paused_ || export_setup_ || export_) menu_pointer_.event(e, pause_more_ || bool(export_setup_)); // (none while driving)
    else menu_pointer_.clear();
    if (stage_ == Stage::Drive && !quick_ && !paused_ && scrub_allowed() && scrubber_.timeline().shown())
        scrub_pointer_.event(e);
    else scrub_pointer_.clear();
    // Mobile: going to the background pauses the race, like the console, and saves it once, as well as it can,
    // in the background save (race/suspend_saves.h): the system may close the app there. The game being closed
    // (a computer's window, App::event) saves it the same way. SDL dispatches
    // lifecycle events synchronously inside event processing, never mid exact-race tick; on Android WILL/DID
    // arrive back-to-back in one call stack, after which the process blocks and can be killed with no further
    // frames, so the capture runs here, whichever of the two events arrives first.
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND || e.type == SDL_EVENT_QUIT) {
        if (stage_ == Stage::Drive && !paused_) open_pause(app);
        suspend_ux::BackgroundCaptureFacts facts;
        facts.eligible = suspend_capture_eligible();
        facts.exit_transition = exit_transition_ >= 0;
        facts.writing = suspend_writing_;
        if (bg_suspend_episode_.take_capture(facts)) suspend_for_background(app);
    }
    if (e.type == SDL_EVENT_WILL_ENTER_FOREGROUND || e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
        bg_suspend_episode_.foreground();
    // Ours, computers: another window in front (race::focus_loss). Only while the player drives (replays,
    // demonstrations and the menus over the race play no rumble); the pause stays on when the window is back.
    if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) focus_quiet_ = false;
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        // (VR builds read controllers in the background: the headset's own focus pauses, App::iterate.)
        const bool desktop = !platform::is_mobile();
        const bool driving = stage_ == Stage::Drive && !paused_ && !quick_ && !replaying_ && !demo_ && !attract_ &&
                             !race_preview_ && exit_transition_ < 0;
        switch (race::focus_loss(desktop, app.input().reads_background(), online_)) {
        case race::FocusLoss::Pause:
            if (driving) LOG_INFO("Race: paused, the window lost the focus"), open_pause(app);
            break;
        case race::FocusLoss::Quiet:
            if (!focus_quiet_) LOG_INFO("Race: rumble and force feedback off while the window is away (online)");
            focus_quiet_ = true;
            for (int p = 0; p < 2; ++p) app.input().set_rumble(p, {}), app.input().stop_force_feedback(p);
            break;
        case race::FocusLoss::None: break;
        }
    }
}

// Phones: driving touch controls while racing, menu controls otherwise (the quick menus
// run over the race stage: a GT race's field behind them is not a replay).
TouchLayout RaceScreen::touch_layout() const {
    if (landscape_ui()) return TouchLayout::None;
    if (launch_failed_) return TouchLayout::Menu; // (the camera editor's race too: its buttons answer the message)
    if (export_setup_ || export_) return TouchLayout::None;
    if (editor_) return TouchLayout::None; // (the editor is tapped and dragged directly)
    if (paused_ && pause_more_ && !photo_) return TouchLayout::None;
    if (photo_) return TouchLayout::Photo; // (photo mode: its stick, height buttons and gestures)
    // (A demonstration plays like a replay, the Preview is the computer's: the menu buttons end them.)
    return stage_ == Stage::Drive && !paused_ && !replaying_ && !demo_ && !race_preview_ && !quick_ ? TouchLayout::Driving
                                                                                                     : TouchLayout::Menu;
}

TouchSwitches RaceScreen::touch_switches() const {
    TouchSwitches s;
    if (touch_layout() != TouchLayout::Driving || !preset_.ghost || !(whole_run_ghost() || lap_ghost())) return s;
    // The race's own recorders: a free run's lap becomes the ghost there, the visit's follow only when the race ends.
    const sim::exact::SoloRecorders* rec = exact_field() ? exact_solo_recorders(*exact_field()) : nullptr;
    s.ghost = rec && !rec->ghost_empty, s.ghost_off = !ghost_shown_;
    return s;
}

bool RaceScreen::touch_fades() const {
    // (Not the pause menu over a replay, nor the quick menus: they are used, not watched. Photo
    // mode's controls fade off the picture while it is left alone, as a replay's.)
    if (photo_) return true;
    return touch_layout() == TouchLayout::Menu && stage_ == Stage::Drive && !paused_ && !quick_;
}

bool RaceScreen::follows_aspect() const {
    return launch_failed_ || stage_ == Stage::Drive || ((from_menu_ || online_) && error_.empty());
}

void RaceScreen::render(App& app, Ui& ui) {
    if (launch_failed_) {
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 255});
        ui.text_center(ui.height() / 2 - 16, "The race cannot start.", colors::kText);
        ui.text_center(ui.height() / 2, Ui::clip(error_, ui.width() - 40.0f), colors::kDim);
        ui.footer(ui.touch() ? "Tap to return" : "Press any button to return");
        return;
    }
    ++frame_serial_;
    if (stage_ == Stage::Drive) render_drive(app, ui);
    else if ((from_menu_ || online_) && error_.empty()) render_loading(app, ui);
    else render_select(app, ui);
    frame_dt_ = 0;
}

// The loading screen (menus §6): the game keeps drawing the transition it left the menu with
// over the menu's last frame, every frame however long the load takes (with the "still
// loading" square from 3 s after the menu was left); the race then appears as a cut. Ours: the
// menu hands it over covered, so the screen is black while it loads, and the frames our
// blocking load took are caught up.
void RaceScreen::render_loading(App& app, Ui& ui) {
    SDL_Renderer* r = app.renderer();
    if (!loading_.valid() && !loading_own_) { // nothing handed over: black, with the Fadeout's square
        loading_own_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 640, 448);
        if (loading_own_) {
            SDL_Texture* prev = SDL_GetRenderTarget(r);
            SDL_SetRenderTarget(r, loading_own_);
            SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
            SDL_RenderClear(r);
            SDL_SetRenderTarget(r, prev);
            loading_.frame = loading_own_;
            loading_.transition.start(menu::flow::TransitionType::Fadeout);
            loading_.transition.cover();
        }
    }
    const u64 now = frame_clock::now_ns();
    const int frames = loading_drawn_ ? menu::flow::LoadingPicture::frames_for(now - loading_ns_) : 1;
    loading_ns_ = now;
    loading_drawn_ = true;
    ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 255});
    if (!loading_.valid()) return;
    SDL_Texture* prev = SDL_GetRenderTarget(r);
    SDL_SetRenderTarget(r, loading_.frame);
    float fw = 640, fh = 448; // (the picture of a page with a 3D model is larger)
    SDL_GetTextureSize(loading_.frame, &fw, &fh);
    for (int i = 0; i < frames; ++i) loading_.transition.draw_frame(r, SDL_FRect{0, 0, fw, fh});
    SDL_SetRenderTarget(r, prev);
    const UiRect pic = ui.picture43(); // the menu's 4:3 picture in the middle
    const SDL_FRect dst{pic.x, pic.y, pic.w, pic.h};
    SDL_RenderTexture(r, loading_.frame, nullptr, &dst);
}

void RaceScreen::init(App& app) {
    init_ = true;
    app_ = &app;
    if (!app.vfs()) {
        error_ = "No disc loaded";
        return;
    }
    db_ok_ = db_.load(*app.vfs());
    // The makers' countries, for the driver's side of a car ([vr] seat_side = car).
    if (db_ok_) game::load_maker_countries([&](const std::string& p) { return app.vfs()->read(p); }, db_);
    if (!colors_.load(*app.vfs())) LOG_WARN("Race: database/carcolor.db not loaded (opponents in default paint)");
    if (db_ok_) colors_.add_mod_cars(db_); // mod cars' own paints, under paint_key
    if (!db_ok_) error_ = db_.player_error();
    for (const data::Course& c : db_.courses()) {
        if (c.label.rfind("L_", 0) == 0 || course_file_path(*app.vfs(), c.label).empty()) continue;
        courses_.push_back({c.label, c.name.empty() ? c.label : c.name});
    }
    if (courses_.empty())
        for (const char* l : {"trialmt", "deepforest", "grandvalley", "laguna", "midfield", "seattle", "rome"})
            if (!course_file_path(*app.vfs(), l).empty()) courses_.push_back({l, l});
    for (const data::Car& c : db_.cars()) {
        std::string model = db_.model_of(c);
        if (model.empty() || !app.vfs()->exists("cars/day/" + model)) continue;
        cars_.push_back({c.label, c.name.empty() ? c.label : c.name, model});
    }
    std::sort(cars_.begin(), cars_.end(), [](const CarEntry& a, const CarEntry& b) { return a.name < b.name; });
    auto find_course = [&](const std::string& l) {
        for (size_t i = 0; i < courses_.size(); ++i)
            if (courses_[i].label == l) return int(i);
        return -1;
    };
    auto find_car = [&](const std::string& l) {
        for (size_t i = 0; i < cars_.size(); ++i)
            if (cars_[i].label == l || cars_[i].model == l) return int(i);
        return -1;
    };
    if (suspended_) resolve_suspended_launch();
    else if (from_menu_) resolve_launch();
    if (online_) resolve_online();
    if (!preset_.tt_event.empty())
        if (const data::Event* te = db_.event(preset_.tt_event)) { // the event's own layout (licence sections)
            preset_.course = te->course;
            solo_event_ = preset_.tt_event;
            if (license_times(*te).valid()) license_event_ = preset_.tt_event;
            if (preset_.tt_event == "M400" || preset_.tt_event == "M1000" || preset_.tt_event == "MMAX")
                machine_.emplace(int(te->laps)); // the event's test byte (presentation §B7)
            if (preset_.car.empty() && !te->entries.empty()) { // licence tests: the event's car
                // (gt_mode §21; in the game's language: docs/dev/GT_MODE.md "Language")
                const bool lic = license_times(*te).valid();
                const game::LicenseCar lc = game::license_car(db_, *te, db_.language());
                const std::string e0 = lic ? lc.entry : te->entries[0];
                if (lic) event_paint_id_ = lc.color;
                launch_source_ = ExactCarSource{e0};
                if (db_.car(e0)) preset_.car = e0;
                else if (const data::CarVariant* v = db_.variant(e0)) preset_.car = v->car;
            }
            bool listed = false;
            for (const CourseEntry& c : courses_) listed = listed || c.label == te->course;
            if (!listed) courses_.push_back({te->course, te->course});
        }
    // The preset's car= as an arcade or event variant (e.g. a Concept class's "gtcrr_pod_tmv_01"): its base car, run with the
    // variant's own parts and its racing tires, as the menus' Single Race gives it (resolve_launch).
    if (!from_menu_ && !online_ && !preset_.car.empty() && find_car(preset_.car) < 0 && !launch_source_) {
        std::string err;
        if (std::optional<ArcadeCar> ac = arcade_car(db_, preset_.car, 0, preset_.course, &err)) {
            launch_source_ = ExactCarSource{ac->label, std::nullopt, std::nullopt, ac->stage};
            LOG_INFO("Race: preset car %s: base car %s, tyres stage %d", preset_.car.c_str(), ac->car.c_str(), ac->stage);
            preset_.car = ac->car;
        } else if (const data::CarVariant* v = db_.variant(preset_.car)) {
            launch_source_ = ExactCarSource{preset_.car};
            LOG_INFO("Race: preset car %s: base car %s", preset_.car.c_str(), v->car.c_str());
            preset_.car = v->car;
        } else {
            LOG_WARN("Race: preset car %s is not a car of this disc", preset_.car.c_str());
        }
    }
    course_sel_ = std::max(0, find_course(preset_.course.empty() ? "trialmt" : preset_.course));
    car_sel_ = std::max(0, find_car(preset_.car.empty() ? "r34_gtr_v_99" : preset_.car));
    controls_.config().automatic = !preset_.manual;
    // Title Options menu ([options]): Race BGM and 1P vibration.
    music_on_ = preset_.music && menu::flow::option_value(&app.config(), "race_bgm") != "off";
    // The quick menus' music follows the Menu BGM switch (music §3.3).
    menu_music_on_ = preset_.music && menu::flow::option_value(&app.config(), "menu_bgm") != "off";
    // The race playlist (the options' music list, music §2.3), kept in [options].
    // Benchmarks pin one song in memory unless explicitly inheriting the profile.
    std::optional<u64> fixed_song;
    if (benchmark_ && benchmark_->config().music_mode == benchmark::MusicMode::Inherit) {
        benchmark::MusicFacts music;
        music.mode = "inherit";
        music.write_suppressed = true;
        music.music_source = app.config().get("options", "music_source").value_or("original");
        music.music_mix = app.config().get("options", "music_mix").value_or("shuffle");
        benchmark_->note_music_selection(music);
    } else if (benchmark_)
        fixed_song = benchmark_fixed_song(app, benchmark_);
    if (fixed_song) music_.load_fixed_playlist(app.audio(), *app.vfs(), *fixed_song);
    else music_.load_playlist(app.audio(), *app.vfs(), app.config().get("options", "music_playlist"));
    // Ours: the player's own songs, from the Options music list's Original / Custom / Both.
    const bool inherit_music = !benchmark_ || benchmark_->config().music_mode == benchmark::MusicMode::Inherit;
    music_.set_custom(&app.music_library(),
                      inherit_music ? race::parse_music_source(app.config().get("options", "music_source").value_or(""))
                                    : race::MusicSource::Original,
                      app.config().get("options", "music_mix").value_or("shuffle") != "order");
    // Ours, [music] next_race = same: the run starts with the song the last one ended on, from
    // its start; otherwise a new song, as GT3 takes one every run (music §2.1).
    if (race::same_song_next_race(app.config().get("music", "next_race").value_or("")))
        music_.set_first_song(app.config().get("music", "race_song").value_or(""));
    rumble_on_ = menu::flow::option_value(&app.config(), "vib1") != "off";
    rumble2_on_ = menu::flow::option_value(&app.config(), "vib2") != "off";
    wheel_force_on_ = menu::flow::option_value(&app.config(), "force_feedback_1p") != "off";
    wheel_force2_on_ = menu::flow::option_value(&app.config(), "force_feedback_2p") != "off";
    // Options (the original's options record): race / replay SE, ghost, wide mode (2P split).
    race_se_ = menu::flow::option_value(&app.config(), "race_se") != "off";
    replay_se_ = menu::flow::option_value(&app.config(), "replay_se") != "off";
    // REPLAY OPTIONS (view mode, target, HUD items, sound; presentation §G).
    replay_settings_ = ReplaySettings::load(app.config());
    replay_se_ = replay_settings_.se;
    ghost_on_ = menu::flow::option_value(&app.config(), "ghost") != "off";
    wide_mode_ = menu::flow::option_value(&app.config(), "wide_mode") == "on";
    if (!preset_.event.empty()) race_event_ = preset_.event;
    // (A preset's mod event race: its point-to-point section, as a launch from the menus finds it.)
    if (!preset_.event.empty() && !online_ && !preset_.two_player)
        if (const data::ModEvent* me = db_.mod_event(race_event_))
            if (const data::ModEventRace* mr = me->race_of(race_event_); mr && mr->section && mr->section_start != mr->section_finish)
                race_section_ = true, race_section_start_ = mr->section_start, race_section_finish_ = mr->section_finish;
    // The preset's event= runs its pool's entries as the field; a pool smaller than the race's field (Concept's pod race:
    // one entry, six cars) is drawn from as the menus' Single Race draws it.
    if (!from_menu_ && !online_ && !preset_.two_player && race_opponents_.empty())
        if (const data::Event* pe = preset_.event.empty() ? nullptr : db_.event(preset_.event))
            if (!pe->entries.empty() && int(pe->entries.size()) < int(pe->cars_in_race) - 1)
                race_opponents_ = race::draw_opponents(db_, *pe, int(pe->cars_in_race) - 1, race_info_random(),
                                                       &race_opponent_color_ids_);
    if (!preset_.tt_event.empty())
        if (const data::Event* te = db_.event(preset_.tt_event)) tt_start_ = event_start(*te);
    if (preset_.two_player) two_player_ = true;
    if (preset_.laps > 0) race_laps_ = preset_.laps;
    camera_.set_orbit(preset_.oyaw, preset_.opitch, preset_.odist);
    show_perf_ = preset_.perf;
    // The player's own cameras that are enabled join change view (Settings -> Cameras).
    {
        std::vector<CustomCamera> cams = load_custom_cameras(app.config());
        std::erase_if(cams, [](const CustomCamera& c) { return !c.enabled; });
        camera_.set_custom_cameras(cams);
        camera2_.set_custom_cameras(std::move(cams));
    }
    camera_.load_view(app.config(), 0);
    camera2_.load_view(app.config(), 1);
    drive_camera_ = camera_.mode();
    if (preset_.cam >= 0) camera_.set_mode(CameraMode(std::clamp(preset_.cam, 0, int(CameraMode::Count) - 1)));
    if (from_menu_ || online_) begin_pending_ = true; // the course and cars on the next frame
    else begin(app);
}

void RaceScreen::begin(App& app) {
    if (!preset_.replay.empty()) {
        if (host_path_exists(preset_.replay)) {
            const size_t slash = preset_.replay.find_last_of("/\\");
            load_replay_file(app, {preset_.replay, slash == std::string::npos ? preset_.replay : preset_.replay.substr(slash + 1)});
            if (logger_mode_ && stage_ == Stage::Drive) setup_logger(app);
            return;
        }
        if (benchmark_) { // --benchmark names an input artifact, never a same-named library entry
            error_ = "benchmark replay not found: " + preset_.replay;
            return;
        }
        std::vector<ReplayFile> files = list_replays(replay_dir(app));
        for (const ReplayFile& f : files)
            if (preset_.replay == "last" || f.name == preset_.replay || f.path == preset_.replay) {
                load_replay_file(app, f);
                if (logger_mode_ && stage_ == Stage::Drive) setup_logger(app);
                return;
            }
        error_ = "replay not found: " + preset_.replay;
        return;
    }
    if (preset_.have && !courses_.empty() && !cars_.empty()) start(app);
    if (editor_ && stage_ == Stage::Drive) start_camera_editor(app);
    if ((from_menu_ || online_) && stage_ != Stage::Drive) { // (it says why, then back to the menus)
        LOG_WARN("Race: could not start the menu's race: %s", error_.c_str());
        if (error_.empty()) error_ = "The race could not be set up.";
        launch_failed_ = true;
    }
}

void RaceScreen::toast(std::string s) {
    toast_ = std::move(s);
    toast_time_ = 3.0;
}

void RaceScreen::log_perf(bool force) {
    if (!course_scene_) return;
    if (force && perf_.frames > 0) perf_.window = 1e9;
    if (!perf_.roll()) return;
    const render::DrawStats& ds = view_ ? view_->stats() : render::DrawStats{};
    LOG_INFO("Race perf [%s]: frame %.2f ms avg (%.0f fps), worst %.2f ms; scene draw (CPU) %.2f ms; "
             "%d meshes drawn, %d culled, %d draw calls, %zu triangles; %d voices%s",
             course_name_.c_str(), perf_.avg_frame, 1000.0 / std::max(perf_.avg_frame, 0.01), perf_.peak_frame,
             perf_.avg_draw, ds.meshes_drawn, ds.meshes_culled, ds.draw_calls, ds.triangles,
             app_ ? app_->audio().voices().active_voices() : 0, app_ ? app_->race_perf_details().c_str() : "");
}

} // namespace gt3r::race_screen

namespace gt3r {

using race_screen::MenuLaunch;
using race_screen::RaceScreen;

// Races requested by the interactive menus start the time trial directly; the
// menus resume when the race screen is popped.
static const bool race_menu_hook = [] {
    menu::flow::set_game_request_handler([](const menu::flow::GameRequest& r, App& app) {
        if (r.kind != menu::flow::GameRequest::Kind::StartRace) return false;
        if (r.mode == "online_battle") { // i.LINK Battle: the online lobby (docs/dev/ONLINE.md)
            app.push(make_online_lobby_screen());
            return true;
        }
        static const char* const kSupported[] = {"time_trial", "free_run",       "single_race",     "two_player_battle",
                                                 "go_race",    "go_free_run",    "go_license",      "go_machine_test",
                                                 "go_preview",  "attract_demo",   "theater_replay",  "theater_demo",
                                                 "logger"};
        bool ok = false;
        for (const char* m : kSupported) ok = ok || r.mode == m;
        if (!ok) return false;
        app.push(std::make_unique<RaceScreen>(MenuLaunch{r}));
        return true;
    });
    return true;
}();

std::unique_ptr<Screen> make_online_race_screen(const OnlineLaunch& l) { return std::make_unique<RaceScreen>(l); }

std::unique_ptr<Screen> make_menu_race_screen(const menu::flow::GameRequest& r) {
    return std::make_unique<RaceScreen>(MenuLaunch{r});
}

std::unique_ptr<Screen> make_suspended_race_screen(const menu::flow::GameRequest& request,
                                                   race::suspend::RestoredCheckpoint restored) {
    return std::make_unique<RaceScreen>(race_screen::SuspendedLaunch{request, std::move(restored)});
}

std::unique_ptr<Screen> make_benchmark_race_screen(const menu::flow::GameRequest& r, BenchmarkSession* benchmark) {
    auto s = std::make_unique<RaceScreen>(MenuLaunch{r}, false); // benchmark input is the file alone, never GT3R_RACE
    s->set_benchmark(benchmark);
    return s;
}

GT3R_REGISTER_PLAYER_SCREEN(race, "race", "Time trial", "Any car on any course, nothing to unlock; saved replays too.", 8,
                     []() -> std::unique_ptr<Screen> {
                         // GT3R_RACE="theater=AT010001": the Replay Theater's demonstration of an event.
                         if (const char* env = SDL_getenv("GT3R_RACE")) {
                             std::string s = std::string(",") + env + ",";
                             size_t at = s.find(",theater=");
                             if (at != std::string::npos) {
                                 menu::flow::GameRequest r;
                                 r.kind = menu::flow::GameRequest::Kind::StartRace;
                                 r.mode = "theater_demo";
                                 r.event = s.substr(at + 9, s.find(',', at + 9) - at - 9);
                                 return std::make_unique<RaceScreen>(MenuLaunch{r});
                             }
                         }
                         return std::make_unique<RaceScreen>();
                     });

} // namespace gt3r
