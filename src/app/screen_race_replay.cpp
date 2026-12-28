// Replays: the run's recording, playback (watch / restart / stop / save), the replay view
// mode and REPLAY OPTIONS (items, target), the replay pad, the followed car and its battle
// partner, and the director's per-shot colour filter.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "app/overlay_draw.h"
#include "base/flight_recorder.h"
#include "base/frame_clock.h"

#include "sim/exact/race_record.h"

namespace gt3r::race_screen {

// The last run's replay: once the run has ended, the one latched then (latch_run_replay); during the run, from the live
// race.
Replay RaceScreen::finished_recording() const {
    if (run_replay_) return *run_replay_;
    Replay r = recorder_.replay();
    r.final_position = vehicle_->state().position;
    // What the theater's info panels show, and the car itself (replay format v6).
    r.kind = replay_kind();
    r.laps = int(lap_times_.size());
    double sum = 0;
    for (double t : lap_times_) sum += t;
    r.total_time = !license_event_.empty() ? (license_.state() == LicenseRun::State::Finished ? license_.time() : -1)
                   : lap_times_.empty()    ? -1
                   : field_                ? sum
                                           : lap_times_.back();
    if (field_) r.grid_by_power = field_grid_by_power_; // the field it ran in
    if (two_player_ && field_ && field_->has_second()) r.battle = battle_;
    r.car_model = launch_model_;
    if (from_menu_) r.wheel = launch_.request.car_wheel;
    // The race's record (the setup, every frame's pads and the game's changes; format v11), which its playback runs again.
    if (exact_field()) r.exact = exact_recording(*exact_field());
    if (r.exact && r.exact->frames != r.ticks())
        LOG_WARN("Replay: the race has %u frames, the run %u ticks", r.exact->frames, r.ticks());
    // The power the menus show: the car's curve (a garage car's with its parts and settings) x the engine condition factor
    // it started with.
    const float f = sim::engine_condition_factor(r.condition.wear_m, r.condition.oil_m);
    const ExactCarSource src = launch_source_.value_or(ExactCarSource{car_.label});
    std::optional<sim::CarSpec> sp =
        src.parts ? sim::build_car_spec(db_, src.label, *src.parts, src.settings.value_or(sim::stock_settings(db_, src.label, *src.parts)))
                  : sim::build_car_spec(db_, src.label);
    if (sp) r.power_ps = game::spec_power_ps(*sp, f);
    return r;
}

// The live run has ended (after_run; a pause EXIT that finishes it, at the press, where its recording closes): its replay
// as it is now, for REPLAY, SAVE REPLAY, the ghost and the menu's backdrop, which rebuild the field (the licence preview
// restarts the race): the field is then no longer the run's.
void RaceScreen::latch_run_replay() {
    if (replaying_ || attract_ || demo_ || run_replay_) return;
    run_replay_ = finished_recording();
}

// Back from a demonstration or the licence preview (the race restarted): the run before it as the recording again, and
// as the run's latched replay.
void RaceScreen::restore_pre_demo_run() {
    if (pre_demo_run_) {
        recorder_.assign(*pre_demo_run_);
        if (pre_demo_run_->ticks() > 0) run_replay_ = std::move(*pre_demo_run_);
    }
    pre_demo_run_.reset();
}

ReplayKind RaceScreen::replay_kind() const {
    if (online_) return ReplayKind::Online;
    if (two_player_) return ReplayKind::TwoPlayer;
    if (!license_event_.empty()) return ReplayKind::License;
    if (!from_menu_) return field_ ? ReplayKind::ArcadeRace : ReplayKind::TimeTrial;
    const std::string& m = launch_.request.mode;
    if (launch_.request.practice || m == "go_free_run" || m == "go_machine_test") return ReplayKind::Practice;
    if (m.rfind("go_", 0) == 0) return ReplayKind::GtRace;
    return m == "single_race" ? ReplayKind::ArcadeRace : ReplayKind::TimeTrial;
}

// Leaves a replay (the replay pause's EXIT): the automatic replay and the REPLAY item's end at
// once with the race-exit transition, then the quick menu (screen_race_post_run.cpp); else
// drive again.
void RaceScreen::end_replay(App&) {
    if (replay_to_menu_) begin_exit_transition(ExitThen::Menu);
    else stop_playback();
}

void RaceScreen::watch_replay() {
    if (replaying_ || recorder_.tick() == 0) return;
    if (finished_) latch_result(); // the replay re-runs the field: keep the live run's result
    start_playback(finished_recording());
}

std::shared_ptr<const sim::exact::RaceRecord> RaceScreen::exact_playback() const {
    if (replaying_) return replay_.exact;
    if (demo_) return demo_record_;
    return nullptr;
}

std::shared_ptr<const sim::exact::RaceRecord> RaceScreen::exact_ghost_source() const {
    if (replaying_ || demo_ || backdrop_ || !preset_.ghost || !whole_run_ghost()) return nullptr;
    return ghost_record_;
}

bool RaceScreen::can_play(const Replay& r, std::string* why) {
    if (!r.exact || !app_ || !load_program_data(*app_)) {
        if (why) *why = "This replay cannot be played on this disc.";
        return false;
    }
    if (!race::record_program_data(exact_data_, r.exact->program)) {
        if (why) *why = "This replay was recorded with another version of the game and cannot be played.";
        return false;
    }
    return true;
}

void RaceScreen::start_playback(const Replay& r) {
    if (std::string why; !can_play(r, &why)) {
        LOG_WARN("Replay: %s", why.c_str());
        if (benchmark_) benchmark_->fail(why);
        else toast(why);
        return;
    }
    take_live_condition(); // the live run's engine condition, before the replay's replaces it
    replay_ = r;
    player_ = ReplayPlayer(&replay_);
    replaying_ = true;
    if (race_mode_) { // a race's replay: its field (the opponents' paints drawn again from the race's state)
        race_event_ = replay_.event;
        race_opponents_ = replay_.opponents;
        race_opponent_paints_ = replay_.opponent_paints;
        paint_seed_override_ = replay_.paint_seed;
    }
    // The recorded race, from its record.
    if (!app_ || !build_vehicle(*app_)) { // (the recorded race could not be built: nothing is played)
        replaying_ = false;
        restart();
        return;
    }
    seed_vehicle_condition(replay_.condition, false);
    reset_run_state();
    replay_finish_.reset();
    start_hud_clocks(attract_ || backdrop_ ? 2 : 1, replay_.start_speed);
    if (camera_.mode() != CameraMode::Tv && !driver_view_) drive_camera_ = camera_.mode();
    camera_.set_mode(CameraMode::Tv);
    restart_director();
    LOG_INFO("Replay: %s / %s, %u ticks (%.1f s)", replay_.course.c_str(), replay_.car.c_str(), replay_.ticks(),
             replay_.duration());
    if (benchmark_) {
        if (exact_field() && replay_.exact) {
            benchmark::ReplayFacts facts;
            facts.course = replay_.course;
            facts.car = replay_.car;
            facts.input_frames = replay_.ticks();
            facts.exact_record_frames = replay_.exact->frames;
            facts.tick_hz = exact_field()->tick_hz();
            facts.program_fingerprint = replay_.exact->program;
            facts.data_fingerprint = replay_.exact->data;
            facts.final_hash = replay_.exact->final_hash;
            benchmark::ReplaySettingsFacts rs;
            const ReplaySettings& view = view_settings();
            rs.mode = view.mode;
            for (size_t i = 0; i < 4; ++i) rs.target[i] = view.target[i];
            rs.current_target = view.current_target();
            rs.items = view.items;
            rs.bgm = view.bgm;
            rs.se = view.se;
            rs.split = view.split;
            rs.level = view.level;
            rs.music_cuts = view.music_cuts >= 0.5f;
            benchmark_->note_replay_settings(rs);
            benchmark_->note_playback_start(facts);
        } else {
            benchmark_->fail("replay has no exact race recording");
        }
    }
    flight_recorder::record("replay", "start %s / %s (%u ticks)", replay_.course.c_str(), replay_.car.c_str(),
                            replay_.ticks());
}

void RaceScreen::stop_playback() {
    replaying_ = false;
    camera_.set_mode(drive_camera_);
    restart();
}

void RaceScreen::save_current_replay() {
    if (!app_) return;
    Replay r = replaying_ ? replay_ : finished_recording();
    if (r.ticks() == 0) return;
    std::optional<std::string> path = save_replay(r, replay_dir(*app_));
    toast(path ? "Replay saved" : "Could not save the replay");
}

// REPLAY OPTIONS ITEM: the HUD parts shown during replays (default none), on the replay layout
// (presentation §D9): easy meter (the in-car cluster, or the speed and gear on a small panel
// outside the car), car name, time (the lap count, the current lap and the pop-ups of the
// followed car, §D6), map, steering, tyres and accel / brake.
// The course name over the replay's start is drawn whatever ITEM says (presentation §B3).
void RaceScreen::draw_replay_items(App& app, Ui& ui, const SDL_FRect& rect) {
    HudData d = hud_data(0);
    if (field_ && !two_player_) followed_car_hud(d);
    d.live = false;
    d.wrong_way = d.auto_drive = false;
    d.countdown = d.finish_t = -1;
    d.four_three = original_res_;
    const SDL_FRect* vp = original_res_ ? &rect : nullptr;
    d.items = replay_settings_.items;
    const auto commands = prepare_overlays(app, ui, d);
    if (const u8 it = d.items) {
        HudData items = d;
        items.items = it;
        items.intro_title.clear();
        hud_.draw(ui.renderer(), items, vp);
        if (d.items & kItemTimes) draw_event_icons(app, 0); // a gap's car picture
    }
    hud_.draw_title(ui.renderer(), d, vp);
    overlay::render(ui, commands);
}

// A field replay's HUD reads the car the cameras follow (presentation §D9): GT3's race display
// takes every part from the current camera's target car, set every frame. Time lines: the lap count, the lap clock, Best (the entry's) and Total
// (the entry's lap sum, plus the running lap until it finishes) are the followed car's; Last and
// the lap-time list are the laps posted while each car was followed (lap_list_of). Following an
// opponent, also its gauges, lamps, odometers, steering, pedals, tyres, position, name and the
// map's own-car dot.
void RaceScreen::followed_car_hud(HudData& d) {
    const int car = replay_focus_ >= 0 && replay_focus_ < field_->opponents() ? replay_focus_ : -1;
    const RaceField::LapInfo li = field_->car_laps(car);
    const LapList& laps = lap_lists_[0];
    d.last_lap = laps.recent.empty() ? -1 : laps.recent.back();
    d.finished = li.finished;
    if (car >= 0) {
        d.lap = li.started ? li.laps + 1 : 0;
        d.lap_time = li.current;
        d.best_lap = li.entry_best;
        d.wrong_way = li.wrong_way;
    }
    d.total_time = li.finished ? li.entry_total : li.entry_total + std::max(0.0, d.lap_time);
    if (car < 0) return;
    const std::vector<RaceField::Standing> st = field_->standings();
    for (size_t k = 0; k < st.size(); ++k)
        if (st[k].car == car) d.position = int(k) + 1;
    // The meters.
    const sim::VehicleState s = interpolate(field_->opponent_prev_state(car), field_->opponent_state(car), step_.alpha());
    const sim::VehicleSetup& su = field_->opponent_setup(car);
    d.speed_kmh = s.speed_kmh;
    d.rpm = s.engine_rpm;
    d.gear = s.gear;
    d.rev_limiter = s.rev_limiter;
    d.rev_limit_rpm = su.rev_limit_rpm;
    d.shift_rpm = su.upshift_rpm > 0 ? su.upshift_rpm : su.rev_limit_rpm - 500;
    d.has_turbo = su.has_turbo;
    if (opp_top_kmh_.size() != size_t(field_->opponents())) opp_top_kmh_.assign(size_t(field_->opponents()), -1.0f);
    float& top = opp_top_kmh_[size_t(car)];
    if (top < 0) top = hud_top_speed_kmh(car_setup_from_database(db_, field_->opponent_label(car)));
    d.top_speed_kmh = top;
    d.automatic = true; // (ours: the computer shifts for itself)
    d.hint_gear = -1, d.hint_blink = false; // replays show no recommended gear (§D2)
    d.handbrake_lamp = false;
    d.tcs_lamp = 0, d.asm_lamp = 0, d.clutch_engaged = true;
    d.throttle = d.brake = d.steer = 0;
    d.show_tires = false;
    d.boost = 0;
    if (const sim::VehicleTelemetry* t = field_->opponent_telemetry(car)) {
        d.boost = t->boost;
        if (t->tcs_status >= 0) {
            d.tcs_lamp = t->tcs_status;
            d.asm_lamp = t->asm_status > 0 ? 1 : 0;
            d.clutch_engaged = t->clutch_locked;
        }
        if (t->steer_pct > -1000) {
            d.steer = -float(t->steer_pct) / 100.0f;
            d.throttle = t->throttle_pedal, d.brake = t->brake_pedal;
        }
        if (t->wear_on) {
            d.show_tires = true;
            for (int w = 0; w < 4; ++w) d.tire_levels[size_t(w)] = t->wear_level[size_t(w)];
        }
    }
    const std::optional<sim::EngineCondition> c = field_->opponent_condition(car);
    d.odometer_km = c ? 2.0 * double(c->odometer) / 1000.0 : 0.0;
    d.oil_lamp = c && sim::oil_worn(c->oil_m);
    d.trip_m = size_t(car) < opp_trip_m_.size() ? opp_trip_m_[size_t(car)] : 0.0;
    d.car_name = car_display_name(field_->opponent_label(car));
    // The map: the followed car's dot over the others, in the own-car colour.
    d.others.clear();
    for (int i = 0; i < field_->opponents(); ++i)
        if (i != car) d.others.push_back({field_->opponent_state(i).position.x, field_->opponent_state(i).position.z});
    d.others.push_back({render_state_.position.x, render_state_.position.z});
    d.player_x = s.position.x, d.player_z = s.position.z;
}

// A run's or replay's start (presentation §B3): the title's clock (the long form for a run from
// rest under the race rules, else the short one; none in the attract demo or the menu backdrop,
// nor for a course named "-...") and the replay mark's.
void RaceScreen::start_hud_clocks(int replay, float start_speed) {
    if (replay == 2 || title_name_.empty() || title_name_[0] == '-') title_clock_.stop();
    else title_clock_.start(long_title(start_speed));
    mark_timer_.start();
}

// The long form: standing-start races, licence and machine tests from rest, 2P; the short one:
// moving starts and the time trial, free run and free practice rules (their own conductors).
bool RaceScreen::long_title(float start_speed) const {
    if (start_speed > 0) return false;
    switch (run_kind()) {
    case race::RunKind::TimeTrial:
    case race::RunKind::FreeRun:
    case race::RunKind::FreePractice: return false;
    case race::RunKind::Other: return field_ || !license_event_.empty(); // (a theater file: a race or a test)
    default: return true;
    }
}

// REPLAY OPTIONS changed: store them and apply sound and the view mode. Every apply resets the
// camera manager (presentation §G14): the cut countdown, the mode-1 level and music-timed cuts
// from the settings, no shot look, and the view's reset (view mode 1: a cut at once). A new MODE
// or TARGET sets the target as the original does (presentation §G3, §G4): a new shot, the
// interest scores restarted for the target and, in view modes 0, 1 and 3, the cameras on the
// followed car alone.
void RaceScreen::apply_replay_settings(App& app, const ReplaySettings& rs) {
    const bool mode_changed = rs.mode != replay_settings_.mode;
    const bool target_changed = mode_changed || rs.current_target() != replay_settings_.current_target();
    if (target_changed) overlay_manual_ = true;
    replay_settings_ = rs;
    replay_settings_.save(app.config());
    app.save_config();
    replay_se_ = rs.se;
    cut_clock_.reset(rs.level, attract_ || backdrop_ ? 0.0f : rs.music_cuts);
    director_.clear_look();
    director_.reset();
    last_shot_ = -2;
    if (target_changed && field_ && !attract_ && !backdrop_) {
        const std::vector<ReplayFocus::Car> cars = focus_cars();
        if (rs.mode != 2) follow(replay_focus_ + 1, -1, 1);
        focus_.reset_interest(replay_focus_ + 1, rs.current_target(), cars, u32(frame_clock::counter()));
    }
}

// A replay's (or demonstration's) set-up: the director's generator from a clock value, no look;
// the camera manager's request 1 and the view's reset (the first frame cuts, on the car alone),
// its countdown, level and music-timed cuts (the attract demo and the menu backdrops: off,
// presentation §G3); the start's dissolve from the last picture (§G16).
void RaceScreen::restart_director() {
    director_.setup();
    director_.seed(u32(frame_clock::counter())); // the game seeds it from a clock value
    director_.clear_look();
    cut_clock_.setup(replay_settings_.level, attract_ || backdrop_ ? 0.0f : replay_settings_.music_cuts);
    cut_acc_ = 0;
    last_shot_ = -2;
    start_dissolve(0.5f);
    begin_replay_focus();
}

// The attract demo picks its own view mode and target (presentation §G13), counting the demos
// since the last avant-garde one over the whole session.
namespace {
int g_attract_since_avant_garde = 0;
} // namespace

void RaceScreen::pick_attract_view() {
    restart_director();
    AttractView v = race::pick_attract_view(director_.rng().rand01(), g_attract_since_avant_garde);
    attract_view_ = replay_settings_;
    attract_view_.mode = v.mode;
    attract_view_.target[size_t(v.mode)] = v.target;
    begin_replay_focus(); // (with the picked target)
    LOG_INFO("Attract demo: view mode %d, target %d", v.mode, v.target);
}

// The replay camera manager, every 60 Hz frame (presentation §G14), live and in replays: the
// race music's markers (its object steps before the cameras), the shot length, view mode 1's
// handler, then the next frame's cut request; and the dissolve's clock.
void RaceScreen::update_camera_manager(double dt) {
    cut_acc_ += dt * 60.0;
    for (int i = 0; cut_acc_ >= 1.0 - 1e-9 && i < 12; ++i) {
        cut_acc_ -= 1.0;
        step_dissolve();
        if (app_) music_.step_markers(app_->audio());
        const MusicMarkers* m = &music_.markers();
        const int mode = director_.view_mode();
        cut_clock_.update_shot_length(m, mode);
        director_.set_cut_gate(cut_clock_.shot_length(), cut_clock_.request() > 0); // (modes 0, 2, 3)
        if (mode == 1 && gtrc_ && camera_.mode() == CameraMode::Tv) avant_garde_frame();
        cut_clock_.update_request(m, mode, start_hold(), director_.rng());
    }
    if (cut_acc_ > 1.0) cut_acc_ = 0;
    if (director_.view_mode() != 1 || camera_.mode() != CameraMode::Tv) level_step_ = music_cut_step_ = 0;
}

// View mode 1's handler, one frame (presentation §G2, §G3): Up / Down the level, Right / Left
// the music-timed cuts (stored with the options), then a cut on the request (none during the
// standing-start hold), the view's reset or the pad (Cross, Circle, L1, R1). With TARGET AUTO in
// a field the cut picks the car it follows, aimed with its battle partner (alone for the
// countdown's request when the car had a course shot).
void RaceScreen::avant_garde_frame() {
    const bool pad = std::exchange(focus_cut_, false);
    const int ud = std::exchange(level_step_, 0), lr = std::exchange(music_cut_step_, 0);
    if (ud != 0 || lr != 0) {
        if (ud != 0) cut_clock_.step_level(ud);
        if (lr != 0 && cut_clock_.step_music_cuts(lr)) // (its indicator is never shown)
            LOG_INFO("Replay: music-timed cuts %s", cut_clock_.music_cuts_on(1) ? "on" : "off");
        if (!attract_ && !backdrop_) {
            replay_settings_.level = cut_clock_.level();
            replay_settings_.music_cuts = cut_clock_.music_cuts();
            if (app_) {
                replay_settings_.save(app_->config());
                app_->save_config();
            }
        }
    }
    const bool hold = start_hold();
    const int request = hold ? 0 : cut_clock_.request();
    if (!director_.avant_garde_due(request, hold, pad)) return;
    const bool field = field_ && !two_player_ && (replaying_ || attract_);
    std::vector<ReplayDirector::FieldCar> cars;
    const int own_mounts = car_visual_ ? int(car_visual_->mounts().size()) : 0;
    // Distance and lap from the same physics step, as the opponents' (the drawn car's distance and the
    // counter disagree for a frame at the line).
    const sim::VehicleState& own = vehicle_->state();
    cars.push_back({track_->distance_of(own.position), lap_count(), own.speed_kmh / 3.6f, own_mounts});
    if (field)
        for (int i = 0; i < field_->opponents(); ++i) {
            const sim::VehicleState& o = field_->opponent_state(i);
            const CarVisual* v = size_t(i) < opp_visuals_.size() ? opp_visuals_[size_t(i)].get() : nullptr;
            cars.push_back({track_->distance_of(o.position), field_->opponent_lap_count(i), o.speed_kmh / 3.6f,
                            v ? int(v->mounts().size()) : 0});
        }
    const ReplayDirector::Cut cut =
        director_.avant_garde_cut(cars, field ? replay_focus_ + 1 : 0,
                                  field && view_settings().current_target() == ReplayFocus::Auto,
                                  cut_clock_.shot_length(), request, hold, u32(frame_clock::counter()));
    if (field) follow(cut.car, cut.pair ? focus_.partner(cut.car) : -1, 1);
    if (cut.dissolve > 0) start_dissolve(cut.dissolve);
    if (debug_)
        LOG_INFO("avant-garde cut: request %d x %.2f car %d procedural %d dissolve %.1f", request,
                 cut_clock_.shot_length(), cut.car, director_.procedural_shot().kind, cut.dissolve);
}

bool RaceScreen::start_hold() const { return field_ ? field_->race_time() < 0 : tt_hold_ > 0; }

void RaceScreen::start_dissolve(float seconds) { dissolve_.start(seconds); }

void RaceScreen::step_dissolve() { dissolve_.step(); }

// The pad during a replay (presentation §G3; the original's race input maps only Up, Down,
// Left, Right, Cross, Circle, L1 and R1 there). View modes 0, 3 and 2 with TARGET MANUAL: Up /
// Down the next / previous car; modes 0, 2 and 3: Cross the driver's view on / off (the view
// the player last drove with, on the followed car; demonstrations too, play mode 2); mode 1:
// Cross, Circle, L1 and R1 a new cut, Up / Down the level of the music's marked sections,
// Right / Left the music-timed cuts on / off (§G3). Nothing changes the view mode: REPLAY
// OPTIONS does. The buttons are the pad's own (the menu pad, a DualShock 2's), not the race
// layout's actions: a trigger bound to accelerate is still R2 here.
void RaceScreen::replay_pad(const MenuInput& m) {
    const ReplaySettings& vs = view_settings();
    if (m.pressed(PadButton::Cross) || m.pressed(PadButton::Up) || m.pressed(PadButton::Down))
        overlay_manual_ = true;
    if (vs.mode == 1) {
        if (m.pressed(PadButton::Cross) || m.pressed(PadButton::Circle) || m.pressed(PadButton::L1) ||
            m.pressed(PadButton::R1))
            focus_cut_ = true;
        if (m.pressed(PadButton::Up)) level_step_ = 1;
        else if (m.pressed(PadButton::Down)) level_step_ = -1;
        if (m.pressed(PadButton::Right)) music_cut_step_ = 1;
        else if (m.pressed(PadButton::Left)) music_cut_step_ = -1;
        return;
    }
    if (field_ && !two_player_ && vs.current_target() == ReplayFocus::Manual) {
        if (m.pressed(PadButton::Up)) focus_step_ = 1;
        else if (m.pressed(PadButton::Down)) focus_step_ = -1;
    }
    if (m.pressed(PadButton::Cross) && (replaying_ || demo_replay() || race_preview_)) {
        driver_view_ = !driver_view_;
        camera_.set_mode(driver_view_ ? drive_camera_ : CameraMode::Tv);
        if (!driver_view_) { // back to the replay cameras: a new shot
            director_.reset();
            last_shot_ = -2;
        }
    }
}

// A new replay (or attract demo): no battles, every car held 40 frames, the cameras on the
// player's car (alone), the interest scores from the target, the replay cameras (not the
// driver's view).
void RaceScreen::begin_replay_focus() {
    close_photo(); // (a new replay starts with its own cameras)
    photo_history_.clear();
    focus_.begin();
    replay_focus_ = -1;
    replay_partner_ = onboard_partner_ = -1;
    aim_from_ = aim_from_partner_ = -1;
    aim_left_ = aim_total_ = 0;
    focus_acc_ = 0;
    focus_step_ = 0;
    focus_cut_ = false;
    driver_view_ = false;
    attract_car_frames_ = 0;
    if (field_) focus_.reset_interest(0, view_settings().current_target(), focus_cars(), u32(frame_clock::counter()));
}

// The field for the focus: the player's car first, then the opponents, with their race places.
std::vector<ReplayFocus::Car> RaceScreen::focus_cars() const {
    std::vector<ReplayFocus::Car> cars;
    if (!field_) return cars;
    const int n = std::min(field_->opponents() + 1, ReplayFocus::kMaxCars);
    cars.resize(size_t(n));
    auto pos = [](const sim::Vec3& p) { return render::Vec3{p.x, p.y, p.z}; };
    cars[0].pos = pos(vehicle_->state().position);
    for (int i = 1; i < n; ++i) cars[size_t(i)].pos = pos(field_->opponent_state(i - 1).position);
    const std::vector<RaceField::Standing> st = field_->standings();
    int rank = 0;
    for (const RaceField::Standing& s : st) {
        if (s.car < -1) continue; // (a second player)
        if (s.car + 1 < n) cars[size_t(s.car + 1)].rank = rank;
        ++rank;
    }
    return cars;
}

// The cameras follow `car` (0 the player's, i the opponent i - 1) and aim between it and
// `partner` (-1 none), moving there from the last target over min(frames, 60) frames.
void RaceScreen::follow(int car, int partner, int frames) {
    // (A new target while the aim still moves re-arms the shot: fn_001FF490's answer, modes 0, 2 and 3.)
    if (aim_left_ > 0 && view_settings().mode != 1) director_.reset();
    if (frames > 1) {
        aim_from_ = replay_focus_ + 1, aim_from_partner_ = replay_partner_;
        aim_total_ = aim_left_ = std::min(frames, 60);
    } else {
        aim_total_ = aim_left_ = 0;
    }
    if (car - 1 != replay_focus_ || partner != replay_partner_)
        LOG_INFO("Replay cameras: car %d, partner %d (race time %.1f s)", car, partner, field_ ? field_->race_time() : 0.0);
    const bool new_car = car - 1 != replay_focus_;
    replay_focus_ = car - 1;
    replay_partner_ = partner;
    director_.target_set(new_car);
}

// One 60 Hz frame of the followed car's logic by view mode (presentation §G3).
bool RaceScreen::can_direct_overlay() const {
    return !online_ && (replaying_ || demo_replay()) && !two_player_ && !overlay_manual_ && !driver_view_ &&
           !seeking_ && !start_hold() && view_settings().mode != 1 && camera_.mode() == CameraMode::Tv &&
           gtrc_ && !gtrc_->records.empty() && app_ && app_->overlays.director();
}

void RaceScreen::step_replay_focus() {
    if (overlay_follow_ && !overlay_manual_ && app_ && app_->overlays.director()) return;
    const ReplaySettings& vs = view_settings();
    const int target = vs.current_target();
    const std::vector<ReplayFocus::Car> cars = focus_cars();
    const int n = int(cars.size());
    if (n == 0) return;
    const int followed = std::clamp(replay_focus_ + 1, 0, n - 1);
    const bool settled = camera_.mode() != CameraMode::Tv || !director_.settling();
    focus_.step(cars, followed, target, field_->race_time() >= 0, settled);
    if (aim_left_ > 0) --aim_left_;
    const int step = std::exchange(focus_step_, 0);
    int next = -1;
    bool manual = step != 0;
    switch (vs.mode) {
    case 1: // the cuts pick the car (update_avant_garde); a battle beginning or ending re-aims
        if (focus_.battle_changed(followed)) follow(followed, focus_.partner(followed), 120);
        return;
    case 2:
        if (target == ReplayFocus::Manual) {
            if (step != 0) next = ReplayFocus::next_car(followed, step, n);
        } else if (!director_.camera_fresh() && focus_.pending() >= 0 && focus_.hold(followed) <= 0 &&
                   director_.switch_gate()) {
            next = focus_.take_pending(n); // TOP / AUTO
        }
        if (next >= 0 && next != followed) {
            follow(next, focus_.partner(next), 120);
            focus_.set_hold(next, 120);
            if (manual) { // a new shot for the new car
                director_.car_changed(60.0 / 60.0, true);
                director_.reset();
            } else {
                director_.target_switched();
            }
        } else if (focus_.battle_changed(followed)) {
            follow(followed, focus_.partner(followed), 120);
            focus_.set_hold(followed, 120);
        }
        return;
    default: // 0, 3: MANUAL only, no partner; the attract demo moves to the next car every 300 frames
             // (once the shot's gate is open), the Preview does not (race +0x7C)
        if (((attract_ && !race_preview_) || backdrop_) && ++attract_car_frames_ > 299 && director_.shot_gate()) {
            next = ReplayFocus::next_car(followed, 1, n);
            attract_car_frames_ = 0;
            manual = true;
        }
        if (step != 0) next = ReplayFocus::next_car(followed, step, n);
        if (next >= 0 && next != followed) {
            follow(next, -1, 15);
            focus_.set_hold(next, 15);
            if (manual) { // a 1 s dissolve (presentation §G16), and a new shot when the car is outside this one
                director_.car_changed(step != 0 ? 15.0 / 60.0 : 0.0, step == 0);
                if (start_hold()) director_.reset();
                start_dissolve(1.0f);
            }
        }
        return;
    }
}

// Every frame of a replay or attract demo: the focus logic at 60 Hz, view mode 1's cuts, the
// driver's view (Cross), and a new shot after a manual car change.
void RaceScreen::update_replay_focus(double dt) {
    const bool focus = field_ && !two_player_;
    if (focus) {
        focus_acc_ += dt * 60.0;
        for (int i = 0; focus_acc_ >= 1.0 - 1e-9 && i < 12; ++i) {
            focus_acc_ -= 1.0;
            step_replay_focus();
        }
        if (focus_acc_ > 1.0) focus_acc_ = 0;
    }
    if (driver_view_ && (replaying_ || demo_replay() || race_preview_)) { // (view mode 1 keeps its own cameras)
        const CameraMode want = view_settings().mode != 1 ? drive_camera_ : CameraMode::Tv;
        if (camera_.mode() != want) camera_.set_mode(want);
    }
}

// The TV camera's aim: the followed car, or between it and its battle partner, moving from the
// last target over its frames (3 t^2 - 2 t^3); the pair for the zoom and mode 2's on-board cut.
void RaceScreen::aim_replay_camera() {
    if (!field_ || two_player_) return;
    const int n = field_->opponents() + 1;
    auto state = [&](int car) {
        if (car <= 0 || car >= n) return render_state_;
        return interpolate(field_->opponent_prev_state(car - 1), field_->opponent_state(car - 1), step_.alpha());
    };
    auto pos = [&](int car) {
        const sim::Vec3 p = state(car).position;
        return render::Vec3{p.x, p.y, p.z};
    };
    auto aim_of = [&](int car, int partner) { return partner >= 0 ? (pos(car) + pos(partner)) * 0.5f : pos(car); };
    const int car = replay_focus_ + 1, partner = replay_partner_ >= 0 && replay_partner_ < n ? replay_partner_ : -1;
    render::Vec3 aim = aim_of(car, partner);
    director_.set_settled_aim(aim);
    // The move's part left, between its 60 Hz frames too (at another frame rate its steps would
    // come unevenly, and the camera's lead on the aim would show them).
    const bool moving = aim_left_ > 0 && aim_total_ > 0;
    const float left = moving ? std::clamp(float((double(aim_left_) - focus_acc_) / double(aim_total_)), 0.0f, 1.0f) : 0.0f;
    if (moving && aim_from_ >= 0 && aim_from_ < n) {
        const float t = left, e = t * t * (3.0f - 2.0f * t);
        const int from_partner = aim_from_partner_ >= 0 && aim_from_partner_ < n ? aim_from_partner_ : -1;
        aim = aim * (1.0f - e) + aim_of(aim_from_, from_partner) * e;
    }
    director_.set_pair(partner >= 0);
    // The zoom spring's inward pull follows the aim's move (1 with a pair, fn_001FF5F8).
    director_.set_aim_progress(partner >= 0 || !moving ? 1.0f : 1.0f - left);
    // Mode 2's on-board cut stays on the car it took when the battle ends meanwhile.
    if (!director_.on_partner()) onboard_partner_ = partner;
    const int ride = onboard_partner_ >= 0 && onboard_partner_ < n ? onboard_partner_ : -1;
    ReplayDirector::Pair pair;
    if (partner >= 0) pair = {pos(car), pos(partner)};
    sim::VehicleState rs;
    float length = 0;
    if (ride >= 0) {
        rs = state(ride);
        length = ride == 0 ? vehicle_->setup().length : field_->opponent_setup(ride - 1).length;
    }
    camera_.set_replay_aim(aim, partner >= 0 ? &pair : nullptr, ride >= 0 ? &rs : nullptr, length);
}

void RaceScreen::update_race_camera(const PadState& pad, double dt) {
    const bool opponent = (replaying_ || attract_) && field_ && replay_focus_ >= 0 && replay_focus_ < field_->opponents();
    if ((replaying_ || attract_) && field_) aim_replay_camera();
    if (opponent) {
        const sim::VehicleState fs =
            interpolate(field_->opponent_prev_state(replay_focus_), field_->opponent_state(replay_focus_), step_.alpha());
        camera_.set_track_distance(track_->distance_of(fs.position));
        camera_.set_lap(field_->opponent_lap_count(replay_focus_));
        const CarVisual* v = size_t(replay_focus_) < opp_visuals_.size() ? opp_visuals_[size_t(replay_focus_)].get() : nullptr;
        if (v) camera_.set_replay_mounts(&v->mounts());
        bind_camera_car(camera_, camera_car_, v);
        camera_.update(fs, field_->opponent_setup(replay_focus_), pad, dt);
        mod_camera(fs, field_->opponent_setup(replay_focus_), replay_focus_ + 2);
        return;
    }
    camera_.set_track_distance(track_->distance_of(render_state_.position));
    camera_.set_lap(lap_count());
    if (car_visual_) camera_.set_replay_mounts(&car_visual_->mounts());
    bind_camera_car(camera_, camera_car_, car_visual_.get());
    camera_.update(render_state_, vehicle_->setup(), pad, dt);
    mod_camera(render_state_, vehicle_->setup(), 1);
}

// Camera mods (docs/OVERLAYS.md, on_camera): offline single-view races, replays and watched races. The
// change is the picture's only: the camera's own state and the simulation never see it.
void RaceScreen::mod_camera(const sim::VehicleState& s, const sim::VehicleSetup& setup, int focus) {
    if (!app_ || online_ || two_player_ || editor_ || benchmark_ || preview_ || backdrop_ || camera_.free_view() ||
        !app_->overlays.camera_active()) {
        mod_camera_cut_ = true;
        return;
    }
    const race::CameraCar car = CameraRig::camera_car(s, setup);
    // GT3's frustum on a 4:3 screen is (4:3 x kPixelAspect) wide per unit of height.
    constexpr float kWidth = 4.0f / 3.0f * CameraRig::kPixelAspect;
    overlay::Camera c;
    c.view = camera_.mod_view();
    c.mode = replaying_ ? overlay::Mode::Replay : demo_replay() || attract_ ? overlay::Mode::Watch : overlay::Mode::Drive;
    // A new shot, or the camera snapped to the car (a seek, restart or respawn), starts the mod's view again.
    c.cut = mod_camera_cut_ || camera_.shot() != mod_camera_shot_ || camera_.snaps() != mod_camera_snaps_;
    mod_camera_cut_ = false, mod_camera_shot_ = camera_.shot(), mod_camera_snaps_ = camera_.snaps();
    c.time = (field_ ? field_->race_time() : race_time_) - (1.0 - step_.alpha()) * step_.step();
    c.eye = camera_.eye(), c.view_matrix = camera_.view();
    c.fov = 2 * std::atan(std::tan(camera_.fovy() * 0.5f) * kWidth);
    c.focus = focus;
    c.body = car.body;
    c.box_lo = {-car.half_width, -car.below, -car.front}, c.box_hi = {car.half_width, car.height - car.below, car.rear};
    c.velocity = car.velocity;
    c.has_wheels = true;
    for (size_t i = 0; i < 4; ++i)
        c.wheels[i] = {s.wheels[i].suspension - setup.wheels[i].static_suspension, s.wheels[i].grounded};
    overlay::CameraPose out;
    if (app_->overlays.camera(c, out))
        camera_.set_mod_pose({out.eye, out.view, 2 * std::atan(std::tan(out.fov * 0.5f) / kWidth)});
}

// View mode 1's look (presentation §G6) belongs to its cuts (ReplayDirector::roll_look); our
// fallback trackside cameras (a course without a camera script) roll it at their own cuts.
// Other view modes have none.
void RaceScreen::update_shot_filter() {
    const bool tv = director_.view_mode() == 1 && camera_.mode() == CameraMode::Tv;
    if (!tv) {
        director_.clear_look();
        last_shot_ = -2;
        return;
    }
    if (gtrc_) return;
    const int shot = 1000 + camera_.tv_index();
    if (shot == last_shot_) return;
    last_shot_ = shot;
    if (director_.roll_look()) start_dissolve(0.5f);
}

// The grade pass (presentation §G6): in a replay or demonstration only for a shot with levels
// or the colour filter (view mode 1), the course's Env0 values standing in for the half the
// shot does not set; in a live run on the course's grade flag, with its Env0 values.
void RaceScreen::apply_post_pass(render::DrawOptions& o) const {
    const SunParams& e = sun_.params();
    const bool replay = replaying_ || attract_ || demo_ || backdrop_;
    const ShotLook& f = director_.look();
    const bool levels = replay && f.levels, filter = replay && f.filter;
    render::DrawOptions::PostGrade& g = o.post_grade;
    g.on = replay ? levels || filter : e.has_env && e.grade;
    if (!g.on) return;
    g.black = levels ? f.black : e.has_env ? e.grade_black : 0.0f;
    g.white = levels ? f.white : e.has_env ? e.grade_white : 1.0f;
    for (int i = 0; i < 3; ++i) g.curve[i] = filter ? f.curve[i] : e.has_env ? e.grade_g[size_t(i)] : 0.5f;
    g.saturation = filter ? f.saturation : e.has_env ? e.saturation : 1.0f;
}

// The depth of field (presentation §G17): GT3 draws it in the full-frame 1P view of a replay,
// a demonstration, the attract demo and the quick menu's race (play modes 1-3), on courses with
// Env0 flag 0x100; never live, in the 2P halves or the licence menu's preview box (callers).
// The lens from Env0, focused at the camera's distance but no nearer than Env0's.
bool RaceScreen::replay_dof_on() const {
    const SunParams& e = sun_.params();
    const bool replay = replaying_ || attract_ || demo_ || backdrop_;
    return replay && e.has_env && e.dof && !dof_off_;
}

void RaceScreen::apply_depth_of_field(render::DrawOptions& o) const {
    const SunParams& e = sun_.params();
    // Photo mode: none (its renders' lens makes the photo's depth of field, race::photo_lens); the
    // video export: none (its renders through the replay's lens make it, begin_export_render).
    if (photo_ || export_ || ss_active()) return; // (Super Sampled PS2: its renders' lens too)
    if (replay_dof_on()) {
        render::DrawOptions::DepthOfField& d = o.dof;
        d.on = true;
        d.pyramid = dof_pyramid_;
        d.f_number = e.dof_f_number;
        d.focal_mm = e.dof_focal_mm;
        d.focus = std::max(camera_.focus(), e.dof_min_focus);
        d.far = e.far_clip;
    }
}

// Replay scrubbing: normal replays (live post-race, quick menu REPLAY, Replay Theater; one and two players), never attract
// demos, menu backdrops, demonstrations, the Preview, the Analyzer, benchmark playback or an online race. Only these keep keyframes.
bool RaceScreen::scrub_possible() const {
    if (!replaying_ || attract_ || backdrop_ || demo_ || race_preview_ || logger_mode_ || online_ || benchmark_) return false;
    const RaceField* f = exact_field();
    return f && exact_playback_frames(*f) > 0;
}

// ... and its controls work now (not while exporting a video, in Photo mode or the camera editor).
bool RaceScreen::scrub_allowed() const { return scrub_possible() && !export_ && !export_setup_ && !photo_ && !editor_; }

u32 RaceScreen::replay_frame() const {
    const RaceField* f = exact_field();
    return f ? exact_playback_frame(*f) : 0;
}

// Everything tick() carries from one race step to the next on this screen, as a keyframe keeps it: the replay's inputs,
// the clocks, the lap timer and lap bookkeeping, the event display, the finish, the pylons, the brake lamps' history, the
// course's animations, the heat haze, the cars' turbo sounds.
#define GT3R_SCRUB_STATE(X)                                                                                                  \
    X(player_) X(last_in_) X(last_in2_) X(prev_) X(title_clock_) X(mark_timer_) X(replay_run_ended_)                        \
    X(replay_license_posted_) X(tt_hold_) X(race_time_) X(lap_begin_tick_) X(lap_ticks_) X(was_started_) X(odometer_m_)    \
    X(opp_trip_m_) X(lap_times_) X(tt_failed_) X(hud_top_kmh_) X(machine_) X(machine_marks_) X(machine_time_)              \
    X(demo_logged_) X(finished_) X(finish_position_) X(finished2_) X(finish_position2_) X(p1_won_) X(p2_won_)             \
    X(event_display_) X(lap_lists_) X(passing_) X(best_splits_) X(pending_info_) X(event_icon_car_) X(session_best_ms_)    \
    X(brake_lamps_) X(pylon_hit_) X(last_count_) X(flying_runup_) X(solo_result_done_) X(car_dirt_)             \
    X(replay_finish_) X(practice_pole_car_) X(weather_t_) X(haze_)

struct RaceScreen::ScrubState {
#define GT3R_SCRUB_MEMBER(m) decltype(RaceScreen::m) m;
    GT3R_SCRUB_STATE(GT3R_SCRUB_MEMBER)
#undef GT3R_SCRUB_MEMBER
    std::shared_ptr<const race::RaceTrack::LapState> lap;
    std::vector<race::Pylons::Body> pylons;
    CourseAnimations anims;
    std::vector<CarExtraSounds::State> turbos; // the players' cars, then the opponents'
};

void RaceScreen::capture_replay_keyframe() {
    const RaceField* f = exact_field();
    if (!f) return;
    const u32 frame = exact_playback_frame(*f);
    ReplayKeyframe k;
    k.field = exact_snapshot(*f);
    if (!k.field) return;
    k.screen = scrub_state();
    const size_t bytes = exact_snapshot_bytes(*k.field) + sizeof(ScrubState) + k.screen->pylons.size() * sizeof(race::Pylons::Body) +
                         k.screen->haze_.particles().size() * sizeof(HeatHaze::Particle);
    const u32 stride_before = keyframes_.stride();
    const size_t counted = keyframe_limit_.counted(bytes);
    dropped_keyframes_.before_put(keyframes_, frame, counted);
    if (!keyframes_.put(frame, std::move(k), counted)) return;
    if (keyframes_.size() == 1 || keyframes_.size() % 20 == 0 || keyframes_.stride() != stride_before)
        LOG_INFO("Replay: keyframe at step %u, %.2f MiB; %zu keyframes, %.1f MiB in all (every %u steps, at most %.0f MiB)",
                 frame, double(bytes) / 1048576.0, keyframes_.size(), double(keyframes_.bytes()) / 1048576.0,
                 keyframes_.stride(), double(keyframes_.max_bytes()) / 1048576.0);
}

std::shared_ptr<const RaceScreen::ScrubState> RaceScreen::scrub_state() const {
    auto s = std::make_shared<ScrubState>();
#define GT3R_SCRUB_SAVE(m) s->m = m;
    GT3R_SCRUB_STATE(GT3R_SCRUB_SAVE)
#undef GT3R_SCRUB_SAVE
    s->lap = track_->lap_state();
    s->pylons = pylons_.bodies();
    s->anims = course_animations();
    s->turbos = {extra_.state(), extra2_.state()};
    for (const OpponentSound& o : opp_sound_) s->turbos.push_back(o.extra.state());
    return s;
}

void RaceScreen::set_scrub_state(const ScrubState& s) {
#define GT3R_SCRUB_LOAD(m) m = s.m;
    GT3R_SCRUB_STATE(GT3R_SCRUB_LOAD)
#undef GT3R_SCRUB_LOAD
    if (s.lap) track_->set_lap_state(*s.lap);
    pylons_.set_bodies(s.pylons);
    set_course_animations(s.anims);
    extra_.set_state(s.turbos[0]), extra2_.set_state(s.turbos[1]);
    for (size_t i = 0; i < opp_sound_.size() && i + 2 < s.turbos.size(); ++i) opp_sound_[i].extra.set_state(s.turbos[i + 2]);
}

void RaceScreen::restore_replay_keyframe(const ReplayKeyframe& k) {
    RaceField* f = exact_field();
    if (!f || !k.field || !k.screen || !exact_restore(*f, *k.field)) return;
    set_scrub_state(*k.screen);
    smoke_.clear();
}

#undef GT3R_SCRUB_STATE

// The device test's section (app/device_test.cpp): its start is the race and the picture as they are after the lead-in,
// put back each time the section is over.
struct RaceScreen::SectionStart {
    std::shared_ptr<const race::ExactFieldSnapshot> field;
    std::shared_ptr<const ScrubState> screen;
    std::shared_ptr<const TyreSmoke::State> smoke;
    CameraRig camera;
    sim::VehicleState render_state;
};

void RaceScreen::note_section_step() {
    if (++section_place_ != render::device_test::Runner::kLeadSteps || section_start_) return;
    const RaceField* f = exact_field();
    if (!f) return;
    section_start_ = std::make_shared<SectionStart>(SectionStart{
        exact_live_snapshot(*f), scrub_state(), smoke_.state(), camera_, render_state_});
}

void RaceScreen::back_to_section_start() {
    RaceField* f = exact_field();
    if (!section_start_ || !section_start_->field || !f || !exact_live_restore(*f, *section_start_->field)) return;
    const SectionStart& s = *section_start_;
    set_scrub_state(*s.screen);
    smoke_.set_state(*s.smoke);
    vol_spray_.clear();
    camera_ = s.camera;
    render_state_ = s.render_state;
    step_.reset();
    section_place_ = render::device_test::Runner::kLeadSteps;
}

void RaceScreen::request_seek(u32 target_tick) {
    const RaceField* f = exact_field();
    if (!f) return;
    scrubber_.request(target_tick, exact_playback_frames(*f));
}

// A seek has reached its frame: the views, the camera and the effects start from it.
void RaceScreen::land_seek(App& app) {
    step_.reset();
    render_state_ = vehicle_->state();
    if (field_ && field_->has_second()) render_state2_ = field_->second_state();
    smoke_.clear();
    weather_heard_t_ = weather_t_; // (no thunder for the strikes the seek passed)
    photo_history_.clear();
    record_photo_history();
    camera_.snap(render_state_);
    if (field_ && field_->has_second()) camera2_.snap(render_state2_);
    if (camera_.mode() == CameraMode::Tv) {
        director_.reset();
        last_shot_ = -2;
    }
    update_race_camera(PadState{}, 0.0);
    if (scrubber_.transport().paused()) { // (a held replay's dissolve does not run on: no earlier picture stays over the frame landed on)
        update_shot_filter();
        dissolve_ = {};
    }
    scrub_quiet(app); // (the sounds start again from the new frame once the replay plays on)
}

// The car sounds stop while the replay is paused, seeking or plays at another speed (the music plays on).
void RaceScreen::scrub_quiet(App& app) {
    if (scrub_muted_) return;
    silence(app);
    scrub_muted_ = true;
}

// The pad's buttons as GT3 names them in the timeline's prompts.
static ReplayScrubPrompts scrub_prompts(bool photo) {
    ReplayScrubPrompts p;
    p.play = "{Square}", p.speed = "{Triangle}";
    if (photo) p.photo = "{R3}";
    return p;
}

bool RaceScreen::update_replay_scrub(App& app, const MenuInput& m, double dt) {
    RaceField* f = exact_field();
    if (!f) return false;
    race::ReplayTransport& scrub = scrubber_.transport();
    race::ReplaySeek& seek = scrubber_.seek();
    ReplayTimeline& timeline = scrubber_.timeline();
    const u32 total = exact_playback_frames(*f);
    if (keyframes_.empty() && exact_playback_frame(*f) == 0) capture_replay_keyframe(); // frame 0, before the first step
    scrub.tick_ui(dt);
    timeline.tick(float(dt));

    // The pad: Square pause / play, Triangle the speed, L2 / R2 a frame while paused (else a jump back 10 s / on 5 s), L1 / R1 the
    // jumps while paused.
    race::ReplayScrubPad p;
    p.pause = m.pressed(PadButton::Square);
    p.speed = m.pressed(PadButton::Triangle);
    p.back = m.held(PadButton::L2), p.fwd = m.held(PadButton::R2);
    p.back_pressed = m.pressed(PadButton::L2), p.fwd_pressed = m.pressed(PadButton::R2);
    p.jump_back = m.pressed(PadButton::L1), p.jump_fwd = m.pressed(PadButton::R1);
    const bool paused_before = scrub.paused();
    // Screenshots: the scrub= preset's actions at their display frames.
    if (const std::optional<bool> held = scrubber_.preset(preset_.scrub, total)) scrub.set_paused(*held);
    // A pointer on the timeline (mouse, touch, the VR pointer).
    const std::vector<PointerInput::Action> pointer = timeline.shown() ? scrub_pointer_.take() : std::vector<PointerInput::Action>{};
    if (!timeline.shown()) scrub_pointer_.clear();
    if (scrubber_.update(p, pointer, exact_playback_frame(*f), total, dt)) scrub.toggle_pause();

    // R3 while paused: Photo mode on this frame.
    if (scrub.paused() && !seek.active() && photo_allowed() && m.pressed(PadButton::R3)) {
        paused_ = true;
        open_photo(app);
        return true;
    }

    if (seek.active()) {
        struct Game {
            RaceScreen& s;
            App& app;
            u32 frame() const { return s.replay_frame(); }
            bool step() {
                const u32 before = frame();
                s.seeking_ = true;
                s.tick(app, PadState{});
                s.seeking_ = false;
                return frame() > before;
            }
            void capture() { s.capture_replay_keyframe(); }
            bool restore(const ReplayKeyframe& k) {
                s.restore_replay_keyframe(k);
                return true;
            }
            void restart() {} // (frame 0 is always kept)
        } game{*this, app};
        race::KeyframeSeekHost<ReplayKeyframe, Game> host{game, keyframes_};
        scrub_quiet(app);
        switch (scrubber_.run(host)) {
        case race::ReplaySeek::Result::Landed:
        case race::ReplaySeek::Result::Failed: land_seek(app); break;
        default: break;
        }
    }
    if (scrub.paused() && !paused_before) scrub_quiet(app), timeline.close(); // (held still: the line alone)
    if (!scrub.paused() && !seek.active() && scrub.normal_speed()) scrub_muted_ = false; // (the sounds play again)
    else scrub_quiet(app);
    return scrub.paused() || seek.active();
}

void RaceScreen::render_replay_scrub(Ui& ui) {
    ReplayTimeline& timeline = scrubber_.timeline();
    const RaceField* f = exact_field();
    if (!f || !scrub_allowed() || quick_) return timeline.forget();
    const u32 total = exact_playback_frames(*f);
    if (total == 0) return timeline.forget();
    const race::ReplayTransport& scrub = scrubber_.transport();
    if (!scrub.bar_visible() && !scrubber_.seek().active()) {
        timeline.forget();
        if (!scrub.normal_speed()) timeline.draw_speed(ui, scrub.speed_label());
        return;
    }
    const ReplayTimelineView v = scrubber_.view(exact_playback_frame(*f), total, replay_.tick_hz > 0 ? replay_.tick_hz : sim::kDefaultTickHz,
                                                scrub_prompts(photo_allowed()));
    if (scrubber_.preset_touch()) { // (screenshots: the touch layout)
        const UiRect safe = ui.safe();
        const bool touch = ui.touch();
        ui.set_layout(ui.width(), ui.height(), safe, true);
        timeline.draw(ui, v);
        ui.set_layout(ui.width(), ui.height(), safe, touch);
        return;
    }
    timeline.draw(ui, v);
}

} // namespace gt3r::race_screen
