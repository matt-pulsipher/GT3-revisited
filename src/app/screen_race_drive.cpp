// The race loop: update_drive() (one frame: menus vs driving, pause, replay keys,
// the fixed-step ticks, finish -> results flow, cameras, sound placement, rumble) and
// tick() (one race step: the player's pad, scripted or demo inputs, laps, machine test
// marks, the finish, countdown), plus the per-step helpers (gear hint, dirt, pylons, tyre
// smoke, force feedback).
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "game/concept_menu.h"
#include "base/ee_math.h"
#include "race/exact_field.h"
#include "sim/exact/race.h"

namespace gt3r::race_screen {

sim::ControlInputs RaceScreen::scripted_inputs(double t, bool& reverse) const {
    sim::ControlInputs in;
    reverse = false;
    in.automatic = controls_.config().automatic;
    size_t pos = 0;
    const std::string& sc = preset_.script;
    while (pos < sc.size()) {
        size_t end = sc.find(';', pos);
        if (end == std::string::npos) end = sc.size();
        std::string item = sc.substr(pos, end - pos);
        pos = end + 1;
        size_t c = item.find(':'), at = item.find('@');
        if (c == std::string::npos || at == std::string::npos || at < c) continue;
        if (std::atof(item.substr(at + 1).c_str()) > t) continue;
        std::string f = item.substr(0, c);
        float v = float(std::atof(item.substr(c + 1, at - c - 1).c_str()));
        if (f == "steer") in.steer = v;
        else if (f == "thr") in.throttle = v;
        else if (f == "brk") in.brake = v;
        else if (f == "rev") reverse = v != 0; // the reverse request (the back input)
    }
    in.controller_kind = 2;
    return in;
}

// GT3R_RACE line=<km/h>: aims at the car's AI line ahead; full throttle below a speed that falls with the aim's angle, the
// brake above it. `player` 1: player 2's car in a race of two (its own pod_stops2=).
sim::ControlInputs RaceScreen::line_inputs(int player) const {
    namespace ex = sim::exact;
    sim::ControlInputs in;
    in.automatic = controls_.config().automatic;
    in.controller_kind = 2;
    const RaceField* f = exact_field();
    const ex::ExactRace* r = f ? exact_race_of(*f) : nullptr;
    if (!r || int(r->cars().size()) <= player) return in;
    const ex::Car& c = r->cars()[size_t(player)];
    const int pod_stops = player == 1 ? preset_.pod_stops2 : preset_.pod_stops;
    // The steering aims at the line a little ahead; the speed falls with the angle to the line further on (the corner coming).
    const float kK = 200.0f, kFar = 1.5f; // km/h a radian; seconds ahead
    const int line = c.ai.line ? c.ai.line : 6;
    ex::F dx, dy, fx, fy;
    ex::ai_target(c, r->course().ai, line, c.ai.next, ex::F(12.0f) + ex::F(0.6f) * c.speed, dx, dy);
    ex::ai_target(c, r->course().ai, line, c.ai.next, ex::F(20.0f) + ex::F(kFar) * c.speed, fx, fy);
    const ex::F angle = ee::atan2(c.fwd.x * dy - c.fwd.y * dx, c.fwd.x * dx + c.fwd.y * dy);
    const ex::F ahead = ee::atan2(c.fwd.x * fy - c.fwd.y * fx, c.fwd.x * fx + c.fwd.y * fy);
    in.steer = -std::clamp(angle.host() * 2.5f, -1.0f, 1.0f);
    // (at least a crawl: a car standing at an angle to the line, as on a grid slot beside it, turns onto it at walking pace)
    float want = std::max(preset_.line_pace - kK * std::max(std::fabs(angle.host()), std::fabs(ahead.host())),
                          std::min(preset_.line_pace, 15.0f));
    const float kmh = c.speed.host() * 3.6f;
    // A pod race's stop (pod_stops=): from 80 m before the stop area to its end, on a lap that owes a stop, slow to a point
    // 10 m in, then hold the brakes and, nearly stopped, the handbrake until the race counts the stop (the pod sits).
    const ex::StopZone& z = r->flow().zone;
    if (pod_stops > 0 && z.active == 1 && z.owed(c) > 0 && (pod_stops == 1 || c.laps % 2 == 1)) {
        const float s = c.f3e4.host(), base = z.base.host(), at = base + 10;
        if (s > base - 80 && s < base + z.spacing.host()) {
            if (s >= at - 1) {
                in.brake = 1;
                in.handbrake = std::fabs(c.speed.host()) < 0.5f;
                return in;
            }
            want = std::min(want, 3.6f * std::max(1.5f, (at - s) * 0.5f));
        }
    }
    if (kmh < want) in.throttle = 1;
    else if (kmh > want + 8) in.brake = 1;
    return in;
}

// Save a driving choice at the press itself: on a phone there may be no normal quit.
// The Analyzer and the replay's pause menu also call this, for their own cameras only.
void RaceScreen::next_view(CameraRig& cam, int player) {
    cam.next_mode();
    if (player == 0) drive_camera_ = cam.mode();
    if (live_view() && !logger_mode_ && cam.save_view(app_->config(), player)) app_->save_config();
}

// The race pad's right stick (RX / RY as bound in Settings -> Controls; the touch controls' drag on
// the open screen sets it too). None in the disc's demonstrations and the attract demo, and none in
// VR, where the head looks around.
void RaceScreen::look_around([[maybe_unused]] App& app, CameraRig& cam, const PadState& pad) const {
    bool on = !demo_ && !attract_;
#if GT3R_XR
    if (vr_stereo(app, two_player_ && field_ && field_->has_second())) on = false;
#endif
    cam.set_look(on ? pad.axis_fine(PadAxis::RX) : 0.0f, on ? pad.axis_fine(PadAxis::RY) : 0.0f);
}

void RaceScreen::tick(App& app, const PadState& race_pad) {
    double dt = step_.step();
    animate_course(float(dt)); // the course's animations run with the race
    sim::ControlInputs in;
    PadState pad = race_pad;
    // The race pad when it drives this step (the car reads it itself: RaceVehicle::set_pad); player 2's.
    const PadState* live_pad = nullptr;
    bool live_pad2 = false;
    // A replay stops at the end of its recording (race/post_run.h).
    if (replaying_ && race::replay_over(backdrop_ ? race::PlayMode::Backdrop : race::PlayMode::Replay, player_.done())) return;
    // The display's clocks (the title, the replay mark) advance with each race step, while a
    // replay has frames (presentation §B3, §G7).
    title_clock_.step(), mark_timer_.step();
    if (replaying_) {
        // The race plays its record; the recorded inputs are the HUD's.
        const bool done = player_.done();
        dropped_keyframes_.release();
        in = player_.next_inputs();
        if (done && !replay_.inputs.empty()) in.automatic = replay_.inputs.back().automatic; // (the car's gearbox)
    } else {
        if (demo_replay() && demo_over()) return; // (as a replay: nothing is simulated past its recording)
        // The race's AI drives the player's car in the run-ups (a rolling start's first 5 s, a flying start up to the line),
        // the pit lane and after the finish (AUTO DRIVE), with the test autopilot (auto=1, configuration 3) and in the menu's
        // race (play mode 2): the pad is not read then (its frame decoded, not used).
        const bool ai_drives = preset_.autodrive || finished_ || rolling_runup() || flying_runup() || demo_ || backdrop_;
        // An H-pattern shifter's gates as GT3's shifts (race/h_shifter.h): the pad the car and the mapper read.
        pad = shifter_.apply(race_pad, vehicle_->state().gear, vehicle_->setup().forward_gears, controls_.config().automatic);
        sim::ControlInputs want = ai_drives ? sim::ControlInputs{} : controls_.update(pad, dt);
        if (!ai_drives) live_pad = &pad;
        // The player's reverse request (the back input at least the throttle; the shift logic's
        // reverse request, physics §2.6), recorded with the tick.
        bool pad_reverse = !ai_drives && controls_.reverse();
        int kind = ai_drives ? 0 : controls_.kind();
        if (!preset_.script.empty() && !ai_drives) {
            want = scripted_inputs(script_time_, pad_reverse);
            live_pad = nullptr;
        }
        if (preset_.line_pace > 0 && !ai_drives) {
            want = line_inputs();
            pad_reverse = false;
            live_pad = nullptr;
        }
        script_time_ += dt;
        // A demonstration: the disc's recorded run (its race record plays it; without one, its inputs).
        if (demo_ && disc_demo_) {
            want = demo_inputs(demo_tick_);
            kind = disc_demo_->kind(demo_tick_);
            live_pad = nullptr;
        }
        // Tests (GT3R_RACE demo_drive=1): the disc's recorded inputs drive the player's own,
        // judged run (its tick counter runs from the start of the run).
        if (preset_.demo_drive && !demo_ && !backdrop_ && disc_demo_ && !finished_ && !flying_runup()) {
            want = demo_inputs(demo_drive_tick_);
            kind = disc_demo_->kind(demo_drive_tick_);
            ++demo_drive_tick_;
            live_pad = nullptr;
        }
        if (demo_) ++demo_tick_;
        vehicle_->set_reverse_request(pad_reverse);
        want.controller_kind = u8(kind);
        in = recorder_.record(want);
        recorder_.set_reverse(pad_reverse);
    }
    // A standing start's hold (the race holds the car itself).
    const bool holding = tt_hold_ > 0;
    prev_ = vehicle_->state();
    last_in_ = in;
    bool p2 = two_player_ && field_ && field_->has_second();
    if (p2) {
        if (replaying_) {
            last_in2_ = player_.second_inputs();
        } else {
            const bool ai2 = preset_.autodrive || finished2_;
            const bool line2 = !ai2 && preset_.line_pace > 0; // (the test driver drives player 2's car too)
            shifted2_ = shifter2_.apply(app.input().race_pad(1), field_->second_state().gear, field_->second_setup().forward_gears,
                                        controls2_.config().automatic);
            sim::ControlInputs w2 = ai2     ? sim::ControlInputs{}
                                    : line2 ? line_inputs(1)
                                            : controls2_.update(shifted2_, dt);
            field_->set_second_pad(ai2 || line2 ? nullptr : &shifted2_);
            live_pad2 = !ai2 && !line2;
            const bool pad_reverse2 = !ai2 && controls2_.reverse();
            field_->set_second_reverse(pad_reverse2);
            if (!line2) w2.controller_kind = u8(ai2 ? 0 : controls2_.kind());
            last_in2_ = recorder_.record_second(w2);
            recorder_.set_second_reverse(pad_reverse2);
        }
        field_->set_second_inputs(last_in2_);
    }
    // Brake lamps (GT3: a 4-frame history of "brake pedal > 0" per car; lamp factor k / 4).
    brake_lamps_.push(0, vehicle_->brake_pedal());
    if (p2) brake_lamps_.push(1, field_->second_brake());
    if (const RaceField* f = exact_field()) // (the opponents on the course: a race's, a free practice's)
        for (int i = 0; i < f->opponents(); ++i) brake_lamps_.push(2 + size_t(i), f->opponent_brake(i));
    if (online_) online_before_step(dt);
    vehicle_->set_pad(live_pad);
    vehicle_->step(in, dt);
    if (benchmark_ && replaying_) benchmark_->note_sim_ticks(1);
    if (!replaying_) recorder_.set_driver_kind(vehicle_->driver_kind());
    // The car read the race pad itself (its record keeps the frame, which a replay plays): the replay's inputs, for its HUD,
    // are the ones whose frame (exact_inputs_frame) is the one it read (the handbrake and the back axis as on / off).
    if (!replaying_)
        if (const std::vector<sim::exact::PadFrame>* fr = exact_frames_of(*exact_field()); fr && !fr->empty()) {
            if (live_pad) {
                last_in_ = recorder_.replace_last(race::exact_control_inputs((*fr)[0], in));
                recorder_.set_reverse((*fr)[0].back > 0);
            }
            if (live_pad2 && fr->size() > 1) {
                last_in2_ = recorder_.replace_last_second(race::exact_control_inputs((*fr)[1], last_in2_));
                recorder_.set_second_reverse((*fr)[1].back > 0);
            }
        }
    // A replay of a solo run: the computer took over once the timing had begun (the end of the run; not a flying start's
    // run-up): the run's car has ended, and its crossings post nothing more (presentation §D6; races: the race stops a
    // finished car's timer).
    if (replaying_ && vehicle_->driver_kind() != 0 && track_->lap_started()) replay_run_ended_ = true;
    if (online_) online_after_step();
    trace_tick();
    if (RaceField* f = exact_field())
        for (int i : f->take_pit_entries()) {
            // (-1 / -2: the players' cars)
            const std::string label = i == -1                         ? car_.label
                                      : i == -2 && preset_.car2.empty() ? car_.label
                                      : i == -2                         ? preset_.car2
                                                                        : f->opponent_label(i);
            const std::string name = i == -1 ? car_.name : car_display_name(label); // game text (the event display)
            post_info(name + " Pitting in...");
            LOG_INFO("Race: %s pitting in (t %.1f)", label.c_str(), race_time_);
        }
    // The pod race's notes on the players' cars: the race's information note 7 of a stop made (as every information note,
    // on both halves in a race of two); a car that missed its stops starts the display's examination message (pod_dq_t_;
    // the display polls the event for its own car only).
    if (RaceField* f = exact_field())
        for (const RaceField::PodNote& n : f->take_pod_notes()) {
            const int player = n.car == -1 ? 0 : n.car == -2 && two_player_ ? 1 : -1;
            if (player < 0 || replaying_) continue;
            if (n.disqualified) {
                if (pod_dq_t_[size_t(player)] < 0) pod_dq_t_[size_t(player)] = 0;
            } else {
                post_info(race_text("RACEDISPLAY_PodSitDownOK", "SIT complete!", true));
            }
            LOG_INFO("Race: pod race, player %d: %s (t %.1f)", player + 1, n.disqualified ? "disqualified" : "stop made",
                     race_time_);
        }
    for (double& t : pod_dq_t_)
        if (t >= 0 && !replaying_) t += dt;
    // The turbo sounds read the car's processed throttle (0 through an upshift), sound §7.5.
    if (const sim::VehicleTelemetry* t = vehicle_->telemetry())
        extra_.step(CarExtraSounds::step_inputs(*t, vehicle_->facts().value_or(CarFacts{}).turbo));
    if (p2)
        if (const sim::VehicleTelemetry* t2 = field_->second_telemetry())
            extra2_.step(CarExtraSounds::step_inputs(*t2, field_->second_facts().value_or(CarFacts{}).turbo));
    if (const RaceField* f = exact_field()) // (every car's turbo: heard when the replay's camera rides it)
        for (int i = 0; i < f->opponents() && size_t(i) < opp_sound_.size(); ++i)
            if (const sim::VehicleTelemetry* t = f->opponent_telemetry(i))
                opp_sound_[size_t(i)].extra.step(CarExtraSounds::step_inputs(*t, opp_sound_[size_t(i)].facts.turbo));
    if (p2) {
        const sim::VehicleState& s2 = field_->second_state();
        RumbleModel::Events ev2;
        for (const sim::WheelState& w : s2.wheels)
            if (w.grounded && track_->is_kerb(w.surface)) ev2.kerb = true;
        ev2.offroad = track_->is_offroad(track_->query().probe(s2.position.x, s2.position.z, s2.position.y + 2.0f));
        ev2.impact = field_->second_impact();
        rumble2_.update(s2, field_->second_telemetry(), ev2, last_in2_, dt);
        if (!finished2_ && field_->second_finish() >= 0) { // the race's finish
            finished2_ = true;
            finish_position2_ = field_->second_position();
            if (!finished_) p2_won_ = true;
        }
    }
    if (debug_ && (++debug_ticks_ % 30) == 0) {
        const sim::VehicleState& v = vehicle_->state();
        // The player's car as the sounds hear it: its view (sound §6.4), distance gain and Doppler factor.
        const SoundListener l = sound_listener();
        const sim::Vec3 o = v.position - l.eye;
        const bool at_camera = l.target == 0 && l.kind == CameraSound::Cockpit;
        LOG_INFO("t=%.1f pos(%.1f %.1f %.1f) %.1f km/h gear %d rpm %.0f in(st %.2f th %.2f br %.2f) lap %.3f reverb %.3f "
                 "turbo %d amb(air %.2f city %.2f crowd %.2f sea %.2f) driver %d sound(view %d gain %.2f doppler %.3f)",
                 race_time_, v.position.x, v.position.y, v.position.z, v.speed_kmh, v.gear, v.engine_rpm, in.steer,
                 in.throttle, in.brake, track_->lap_progress(), ambience_.depth(), extra_.turbo().level(),
                 crss_.channel(0).l + crss_.channel(0).r, crss_.channel(1).l + crss_.channel(1).r,
                 crss_.channel(3).l + crss_.channel(3).r, crss_.channel(4).l + crss_.channel(4).r, vehicle_->driver_kind(),
                 int(sound_view(l.kind, l.target == 0)), at_camera ? 1.0f : distance_gain(o.dot(l.right), o.dot(l.forward)),
                 l.doppler(v));
    }
    const sim::VehicleState& s = vehicle_->state();
    // Machine tests: the track distance and the clock before this tick (presentation §B7).
    const double dist_before = track_->race_distance(), clock_before = race_time_;
    if (holding) {
        tt_hold_ -= dt;
        if (tt_hold_ <= 1e-9) { // the signal: the lap clock starts here
            tt_hold_ = 0;
            race_time_ = 0;
            track_->lap_reset(0);
            track_->lap_update(s.position, 0);
        }
    } else {
        race_time_ += dt;
    }
    // A solo run: the race's clock and start hold, and its end as the race flow decides it.
    if (exact_solo()) exact_solo_step();
    if (std::exchange(practice_pit_exit_, false)) flying_start_signal(app); // free practice: START out of the pit lane
    // The pre-race shot's cuts, and its cut to the player's view, dissolve over 1 s
    // (presentation §B3).
    if (live_camera() && race::start_shot_dissolve(frames_to_signal())) dissolve_.start(1.0f);
    // Races: the race's clock (0 = GO, the same for every car).
    bool lap_done = !holding && track_->lap_update(s.position, field_ ? std::max(field_->race_time(), 0.0) : race_time_);
    const bool timer_updated = !holding;
    u32 tick_index = replaying_ ? player_.tick() : recorder_.tick(); // ticks simulated so far

    // The lap's ticks (the logger's laps, a free run's best lap).
    bool started = track_->lap_started();
    if (started && !was_started_) {
        logger_.begin_lap();
        lap_begin_tick_ = tick_index;
        lap_ticks_ = 0;
        if (!license_event_.empty() && !license_.rules().standing) license_clock_start_ = race_time_; // (a flying test's clock)
    }
    was_started_ = started;
    if (started) {
        ++lap_ticks_;
        if (!replaying_ && !demo_ && !backdrop_)
            logger_.sample(track_->lap_progress() * track_->length(), s.speed_kmh, in.throttle, in.brake, s.position.x,
                           s.position.z);
    }
    odometer_m_ += double(s.speed_kmh) / 3.6 * dt;
    if (field_) { // each opponent's trip (the replay HUD of a followed opponent, presentation §D9)
        opp_trip_m_.resize(size_t(field_->opponents()), 0.0);
        for (int i = 0; i < field_->opponents(); ++i) opp_trip_m_[size_t(i)] += double(field_->opponent_state(i).speed_kmh) / 3.6 * dt;
    }
    update_gear_hint();
    update_dirt();
    update_smoke(dt);
    weather_t_ += dt; // (the weather's clock: the run's ticks)
    // The heat haze lenses drift every frame, whatever the camera (presentation §L6). Live views
    // never show them and a replay sets them up again, so live runs skip the work.
    if (!live_view()) haze_.step();
    update_pylons(dt);
    if (lap_done && tt_failed_) lap_done = false; // a failed time trial records no lap
    if (lap_done) {
        double t = track_->last_lap_time();
        lap_times_.push_back(t);
        LOG_INFO("Race: lap %zu %s %.3f s", lap_times_.size(), car_.label.c_str(), t);
        // (A point-to-point section's run is no lap: its replay keeps no best lap for the course's records.)
        if (!replaying_ && !race_section_) recorder_.lap(t, lap_begin_tick_, tick_index);
        if (!replaying_ && !demo_ && !backdrop_) logger_.finish_lap(t);
        // Free runs (presentation §G11): a lap strictly under the session's best lap (its recording under 36,000 ticks)
        // is the best lap; the run that drove it is the one SAVE GHOST writes (the lap's ghost is the race's own: the free
        // run's lap handlers).
        if (!replaying_ && !demo_ && !backdrop_ && lap_ghost() && preset_.ghost) {
            const long long ms = std::llround(t * 1000.0);
            const long long best_ms = best_run_time_ < 0 ? -1 : std::llround(best_run_time_ * 1000.0);
            if (race::takes_best_lap(ms, race::ghost_recording_kept(lap_ticks_), best_ms)) best_run_time_ = t, best_lap_in_run_ = true;
        }
        lap_begin_tick_ = tick_index;
        lap_ticks_ = 1;
    }

    // The run's top speed, until its finish (the machine tests' record).
    if (!replaying_ && !demo_ && !backdrop_ && !holding && !finished_) top_speed_kmh_ = std::max(top_speed_kmh_, s.speed_kmh);
    // The HUD's own highest speed: every tick, past the finish too (presentation §D4); in
    // replays too (the top-speed test's pop-up at the goal, §D6).
    if (!demo_) hud_top_kmh_ = std::max(hud_top_kmh_, s.speed_kmh);
    // Machine tests (presentation §B7): the split points and the goal, track distances from the
    // control line, timed within the tick from GO, for the pop-ups (the race's split line ends the run: exact_solo_step).
    machine_marks_.clear();
    if (machine_ && !holding && ((!finished_ && !replaying_ && !demo_ && !backdrop_) || (replaying_ && !machine_->done())))
        machine_marks_ =
            machine_->update(dist_before, track_->race_distance(), track_->length(), clock_before, race_time_);
    // A demonstration: the race's own licence judge and end of the run (its record: race::demo_record).
    if (exact_demo() && !demo_logged_)
        if (const sim::exact::ExactRace* er = exact_race_of(*exact_field()); er && er->flow().result != 0 && er->flow().result != -2) {
            demo_logged_ = true;
            LOG_INFO("Licence demo: result %d, %.3f s (recorded %.3f s; step %zu)", er->flow().result,
                     er->flow().result_time / 1000.0, disc_demo_->time_ms / 1000.0, demo_tick_);
        }
    // Races: the race's finish (the race's laps, the leader has finished, or the first crossing after a time limit); the
    // place is the race order's.
    if (field_ && !finished_ && !backdrop_ && field_->player_finish() >= 0) {
        finished_ = true;
        track_->lap_freeze(); // no more laps after the finish (the HUD's lap time runs on)
        finish_position_ = field_->player_position();
        if (online_) finish_position_ = online_finish_position();
        if (two_player_ && !finished2_) p1_won_ = true;
        LOG_INFO("Race: finished %d of %d after %d laps (%.3f s)", finish_position_, field_->opponents() + 1,
                 race_laps_, race_time_);
    }

    // The pop-ups in the middle of the screen: lap times, splits, gaps (presentation §D6).
    lap_events(timer_updated);

    sample_overlay(app);
    if ((finished_ || finished2_) && !replaying_) finish_wait_ += dt; // seconds since the finish (results timing)
    // The medal's animation runs from the frame its model starts to fade in.
    if (prize_ && finished_ && result_frame() >= LicenseResultOverlay::model_start(shown_medal_)) prize_->tick(dt);

    const sim::SurfaceHit h = track_->query().probe(s.position.x, s.position.z, s.position.y + 2.0f); // rumble, ambience
    {
        RumbleModel::Events ev;
        for (const sim::WheelState& w : s.wheels)
            if (w.grounded && track_->is_kerb(w.surface)) ev.kerb = true;
        ev.offroad = track_->is_offroad(h);
        ev.impact = vehicle_->last_impact();
        rumble_.update(s, vehicle_->telemetry(), ev, in, dt);
    }
    {
        if (se_on() && !seeking_) update_tyre_sounds(app, s);
        step_car_looks(float(dt));
        // Force feedback is sent once per frame: keep the strongest hits of the frame's steps.
        ffb_wall_ = std::max(ffb_wall_, std::fabs(vehicle_->wall_impulse()));
        ffb_car_ = std::max(ffb_car_, std::fabs(vehicle_->car_impulse()));
        if (field_ && field_->has_second()) {
            ffb_wall2_ = std::max(ffb_wall2_, std::fabs(field_->second_wall_impulse()));
            ffb_car2_ = std::max(ffb_car2_, std::fabs(field_->second_car_impulse()));
        }
    }
    // Start countdown beeps: count_d at 3, 2, 1, count_s at the start signal.
    if ((field_ || tt_start_.countdown > 0) && !replaying_ && !backdrop_) {
        double t = field_ ? field_->race_time() : (tt_hold_ > 0 ? -tt_hold_ : race_time_ + 1.0);
        int c = t < 0 ? int(std::ceil(-t)) : 0;
        if (rolling_) c = t < kRollingAutoDrive ? 4 : 0; // START (count_s) at the hand-over only
        if (c != last_count_ && c <= 3) {
            if (c > 0) sfx_.play(app.audio().voices(), "count_d");
            else if (last_count_ > 0) sfx_.play(app.audio().voices(), "count_s");
        }
        last_count_ = c;
    }
    // A flying start's signal: at the line crossing that ends the run-up (live runs only, as
    // the countdown beeps).
    const bool runup = flying_runup();
    if (flying_runup_ && !runup && !replaying_ && !demo_ && !attract_ && !backdrop_) flying_start_signal(app);
    flying_runup_ = runup;
    if (!seeking_) ambience_.tick(app.audio().voices(), h.hit ? (h.surface >> 8) : 0);
    achievement_frame(app);
    // (No respawns, as in GT3: a car stays where it is.)
}

void RaceScreen::step_car_looks(float seconds) {
    if (car_visual_) car_visual_->step_look(0, vehicle_->state(), seconds);
    if (field_ && field_->has_second())
        if (const CarVisual* v2 = car2_visual_ ? car2_visual_.get() : car_visual_.get()) v2->step_look(1, field_->second_state(), seconds);
    if (const RaceField* f = exact_field())
        for (int i = 0; i < f->opponents() && size_t(i) < opp_visuals_.size(); ++i)
            if (opp_visuals_[size_t(i)]) opp_visuals_[size_t(i)]->step_look(2 + i, f->opponent_state(i), seconds);
}

// GT3R_RACE_TRACE=<file>: one line per race step with the player's car after it, for comparing a
// run with its replay ("L" live, "R" replay; the ticks simulated so far, the driver kind the step
// ran with, position and orientation as exact hex floats, the speed).
void RaceScreen::trace_tick() {
    static FILE* f = [] {
        const char* p = SDL_getenv("GT3R_RACE_TRACE");
        return p && *p ? std::fopen(p, "w") : nullptr;
    }();
    if (!f) return;
    const sim::VehicleState& s = vehicle_->state();
    std::fprintf(f, "%c %u %d %a %a %a %a %a %a %a %.3f\n", replaying_ ? 'R' : 'L',
                 replaying_ ? player_.tick() : recorder_.tick(), vehicle_->driver_kind(),
                 double(s.position.x), double(s.position.y), double(s.position.z), double(s.orientation.w),
                 double(s.orientation.x), double(s.orientation.y), double(s.orientation.z), double(s.speed_kmh));
}

// A flying start's signal (presentation §B2): the start-line crossing that ends the computer's
// run-up hands the car over and starts the run as GO starts a standing one: count_s, the START
// image for 1 s (hud_data) and the race music (music_cues: the run-up holds it). In time
// trials, flying licence tests and free runs alike (not the free run before a GT race, which
// is not flying). A free run adds its two notes in the event display: "Timer starts at
// start/finish line" 2 s after the signal, then "Press START button to end session", 3 s each.
void RaceScreen::flying_start_signal(App& app) {
    flying_go_t_ = race_time_;
    sfx_.play(app.audio().voices(), "count_s");
    LOG_INFO("Race: flying start signal at %.3f s (count_s)", race_time_);
    if (run_kind() != RunKind::FreeRun) return;
    EventDisplay& ev = event_display_[0];
    EventDisplay::Message ready, help;
    ready.text = race_text("RACEDISPLAY_FreeRunReady", "Timer starts at start/finish line", true);
    help.text = race_text("RACEDISPLAY_FreeRunHelp", "Press START button to end session", true);
    ev.after(std::move(ready), 2.0f);
    ev.queue(std::move(help));
}

bool RaceScreen::pod_race() const {
    const data::Event* ev = race_event_.empty() ? nullptr : db_.event(race_event_);
    return ev && ev->bytes.size() > 0x19A && ev->bytes[0x19A] == 5 && app_ && app_->vfs() &&
           app_->vfs()->region().game == GameKind::Concept;
}

// The stop prompt of a player's pod (0 player 1, 1 player 2: each half's own in a race of two): the HUD message the
// race's rule sets on the car this step (physics §14.5, the later builds' pod race: 0x10 on the stop area's ground and not
// sat down yet, 0x11 past it); a test preset holds one on screen.
int RaceScreen::pod_prompt(int player) const {
    if (!pod_race() || replaying_) return 0;
    if (preset_.pod_prompt) return preset_.pod_prompt;
    const RaceField* f = exact_field();
    return f ? f->car_message(player == 1 ? 2 : 1) : 0;
}

void RaceScreen::update_drive(App& app, double dt) {
    // A pod race's three notes (RacePODDisplay, 0x1AF650: with the race live, 3 s each, the first 2 s in, so they run
    // through the start's countdown; one player's race only, the 2 player display has none).
    if (!pod_intro_posted_ && !two_player_ && !replaying_ && !backdrop_ && !quick_ && !attract_ && pod_race()) {
        pod_intro_posted_ = true;
        EventDisplay::Message a, b, c;
        a.text = race_text("RACEDISPLAY_PodRaceStart1", "When you reach the STOP AREA before the ramp...", true);
        b.text = race_text("RACEDISPLAY_PodRaceStart2", "...make sure you come to a complete stop, and", true);
        c.text = race_text("RACEDISPLAY_PodRaceStart3", "pull the emergency brake to make your pod SIT.", true);
        EventDisplay& ev = event_display_[0];
        ev.after(std::move(a), 2.0f);
        ev.queue(std::move(b));
        ev.queue(std::move(c));
    }
    if (editor_) {
        update_camera_editor(app, dt);
        return;
    }
    const MenuInput& m = app.menu();
    if (online_ && !online_update(app, dt)) return;
    if (logger_mode_) {
        update_logger(app, dt);
        return;
    }
    if (preset_.export_video && replaying_ && !paused_ && !export_ && !export_setup_) { // (tests: export=1)
        preset_.export_video = false;
        open_export_setup(app);
        if (export_setup_) start_video_export(app);
        return;
    }
    if (replay_pending_) { // back from the run's presentations: its replay (screen_race_post_run.cpp)
        start_auto_replay(app);
        return;
    }
    // Race -> menu (presentation §C1, §C4): the last frame of the live run or of a replay
    // stays up (nothing is simulated) for 10 frames, then a grey wash (0.1) at alpha 0.5 per
    // frame (black on the last one), then what comes next cuts in.
    if (exit_transition_ >= 0) {
        if (++exit_transition_ > kExitHold + kExitWash) {
            exit_transition_ = -1;
            if (exit_then_ == ExitThen::Menu) return_to_menu(app);
            else if (exit_then_ == ExitThen::Suspend) leave_after_suspend(app);
            else after_run(app);
        }
        return;
    }
    if (top3_pending_) { // back from the run's name entry: the Top 3 with the name entered
        top3_pending_ = false;
        if (quick_) fill_top3();
    }
    if (attract_ && !race_preview_) { // any button returns to the title; the demo ends a few seconds after the finish
        bool any = false;
        for (PadButton b : {PadButton::Cross, PadButton::Circle, PadButton::Triangle, PadButton::Square,
                            PadButton::Start, PadButton::Select})
            any = any || m.pressed(b);
        // Only the time limit counts as a finished demo, so the next one starts; the race's own end, 3 s after
        // car 0's last lap, goes back to the title as a button does.
        const bool limit = attract_limit_s_ > 0 && race_time_ >= attract_limit_s_ - 1e-9;
        if (any || (finished_ && finish_wait_ > kAttractFinishHold) || limit) {
            attract_interrupted_ = any || !limit;
            LOG_INFO("Attract demo: ended at %.3f s (%s)", race_time_, any ? "button" : limit ? "time limit" : "finish");
            // The race exit's transition over the demo's last frame, as every race's (RacePS2Base::vf42, presentation
            // §C1), then the next demo, the opening movie or the title (issue 634: it was a cut).
            begin_exit_transition(ExitThen::RunEnd);
            return;
        }
    }
    if (setting_pending_) { // back from GT mode's settings, in the menu SETTING opened from: the ride car as now set up
        setting_pending_ = false;
        if (concept_menus()) {
            // A Concept disc's settings (the single-race driver's loop, concept §9.5): when they changed the car is
            // built again and the menu is the one before a run (no replay of the old run); else nothing happens.
            if (game::concept_refresh_cars(launch_.request)) {
                launch_source_ = ExactCarSource{launch_.request.car, launch_.request.car_parts, launch_.request.car_settings};
                LOG_INFO("Race: the car's settings changed; the car is built again");
                if (build_vehicle(app)) {
                    restart(true);
                    qm_items_ = {};
                    open_prerace_menu(app);
                }
            }
        } else if (game::GtModeSession* gs = game::gt_mode_session())
            if (const game::GarageCar* gc = gs->gt().state().ride_car()) {
                launch_source_ = ExactCarSource{gc->car, gc->parts, gc->settings};
                // Before the first run the grid takes the car at once (the run state's reset closes the menu: open it
                // again; START then starts the race, which counts); after a run (machine test, free run) the next
                // START builds it and the last run stays to replay.
                if (prerace_ && build_vehicle(app)) {
                    restart(true);
                    quick_ = true;
                }
                toast("Settings applied");
            }
    }
    toast_time_ = std::max(0.0, toast_time_ - dt);
    photo_saves_done();
    song_shown_ = std::max(0.0, song_shown_ - dt);
    lamps_.tick(dt);
    if (app.vfs()) music_cues(app);
    song_controls(app, dt);
    // Screenshots: a Next song, then the pause window, at set race times.
    if (preset_.skip_at > 0 && race_time_ >= preset_.skip_at) preset_.skip_at = 0, skip_song(app, 1);
    if (preset_.pause_at > 0 && race_time_ >= preset_.pause_at && !paused_ && !quick_) {
        preset_.pause_at = 0;
        open_pause(app);
        return;
    }
    if (quick_) {
        if (preview_) { // the demonstration runs behind the menu, looping
            int n = step_.advance(dt);
            for (int i = 0; i < n; ++i) tick(app, PadState{});
            render_state_ = interpolate(prev_, vehicle_->state(), step_.alpha());
            camera_.set_track_distance(track_->distance_of(render_state_.position));
            camera_.set_lap(lap_count());
            camera_.set_intro(race::start_shot_on(frames_to_signal()), race::start_shot_t(frames_to_signal())); // (live_camera)
            director_.set_view_mode(view_settings().mode);
            update_camera_manager(dt);
            if (car_visual_) camera_.set_replay_mounts(&car_visual_->mounts());
            bind_camera_car(camera_, camera_car_, car_visual_.get());
            camera_.update(render_state_, vehicle_->setup(), PadState{}, dt);
            if (run_preview_) {
                if (player_.done() && pre_demo_run_) { // loop the run
                    start_playback(*pre_demo_run_);
                    quick_ = finish_menu_shown_ = true;
                    camera_.set_mode(drive_camera_);
                }
            } else if (demo_over()) { // as GT3's licence menu: on the step its replay ends (0x134C30)
                restart();
                quick_ = true;
                demo_tick_ = 0, demo_logged_ = false;
            }
        } else if (backdrop_ && panel_ == Panel::None) {
            update_backdrop(app, dt); // the race behind the menu (play mode 2)
        }
        update_quick_menu(app, dt);
        return;
    }
    // A demonstration plays as a replay (presentation §A8c): its end is the recording's. The theater's goes back to the
    // theater; the quick menu's has the race-exit transition over its last frame, then the menu it was chosen from.
    if (demo_ && !paused_ && demo_over()) {
        if (theater_) {
            leave(app);
            return;
        }
        begin_exit_transition(ExitThen::Menu);
        return;
    }
    // The race pad (the player's race layout, buttons in GT3's meaning): its presses this frame.
    const PadState pad = app.input().race_pad(0);
    const u16 race_pressed = u16(pad.buttons & ~race_prev_);
    race_prev_ = pad.buttons;
    auto rpressed = [&](PadButton b) { return (race_pressed & (1u << unsigned(b))) != 0; };
    // (Replays too: only Start opens their pause, presentation §G; nothing else skips one.)
    if (!paused_ && (m.pressed(PadButton::Start) || rpressed(PadButton::Start))) {
        if (race_preview_) { // no pause: Start ends it (play mode 2, RaceBasic::vf29); no laps or time limit do
            attract_interrupted_ = true;
            begin_exit_transition(ExitThen::RunEnd);
            return;
        }
        open_pause(app);
        return;
    } else if (paused_ && !replay_opts_open_ && !photo_ && !export_setup_ && (m.pressed(PadButton::Start) || rpressed(PadButton::Start))) {
        paused_ = false; // (ours: Start also continues)
        return;
    }
    if (paused_) {
        if (online_) { // the others race on: so does our car (no input) behind the menu
            int n = online_ticks(step_.advance(dt));
            for (int i = 0; i < n; ++i) tick(app, PadState{});
            render_state_ = interpolate(prev_, vehicle_->state(), step_.alpha());
            // ... and the camera keeps following it (offline the frozen view is the pause).
            camera_.set_look_back(false);
            camera_.set_look(0, 0);
            camera_.set_track_distance(track_->distance_of(render_state_.position));
            camera_.set_lap(lap_count());
            bind_camera_car(camera_, camera_car_, car_visual_.get());
            camera_.update(render_state_, vehicle_->setup(), PadState{}, dt);
        }
        if (photo_) update_photo(app, dt);
        else if (export_setup_) update_export_setup(app, dt);
        else update_pause(app, dt);
        return;
    }
    // GT3's buttons: R1 change view, L1 look back (held), R3 our performance overlay; see
    // race/controls.h. The overlay (a developer tool) is not on a controller by default, and
    // under the "gt3" layout the race pad is the menu pad, whose R3 looks back instead
    // (race::look_back_held; bind the overlay in a custom race layout; GT3R_RACE=perf=1 starts
    // with it on).
    bool own_race_pad = !app.input().race_uses_menu_pad(0);
    if (replaying_ || demo_replay() || race_preview_) {
        const bool can_scrub = scrub_allowed();
        const bool held = can_scrub && update_replay_scrub(app, m, dt);
        if (photo_) return; // (R3 on a paused replay: Photo mode)
        // Replays and the Preview: GT3's replay pad (screen_race_replay.cpp, presentation §G3); while scrubbing, view mode
        // 1's L1 / R1 cuts are the scrub's jumps.
        if (!held || view_settings().mode != 1) replay_pad(m);
        camera_.set_look_back(false);
        camera_.set_look(0, 0);
        if (held) {
            // The replay held (paused, or a seek running): the camera's switches and aim still answer.
            render_state_ = vehicle_->state();
            if (field_ && field_->has_second()) render_state2_ = field_->second_state();
            if (scrubber_.seek().active()) { // (the frames a seek passes through: the camera on them, not trailing behind)
                camera_.snap(render_state_);
                if (field_ && field_->has_second()) camera2_.snap(render_state2_);
            }
            director_.set_view_mode(view_settings().mode);
            update_race_camera(pad, dt);
            update_shot_filter();
            return;
        }
    } else {
        app.note_driving(); // (mouse steering: the cursor kept in view and in the window)
        if (rpressed(PadButton::R1)) next_view(camera_, 0);
        camera_.set_look_back(race::look_back_held(pad, !own_race_pad));
        look_around(app, camera_, pad);
    }
    // Runs with a ghost: the controller's own Select (the menu pad's) shows / hides it for the
    // rest of the visit, as in the original (presentation §G11); ours, the touch controls' ghost button too.
    if ((whole_run_ghost() || lap_ghost()) && !replaying_ && !demo_ &&
        (m.pressed(PadButton::Select) || app.touch().controls().action_pressed(TouchAction::Ghost)))
        ghost_shown_ = !ghost_shown_;
    if (own_race_pad && rpressed(PadButton::R3)) show_perf_ = !show_perf_;

    const double sim_dt = scrub_allowed() ? dt * scrubber_.transport().speed() : dt;
    const int max_ticks = scrub_allowed() && scrubber_.transport().speed() > 1.0 ? std::max(8, int(std::ceil(8.0 * scrubber_.transport().speed()))) : 8;
    int n = step_.advance(sim_dt, max_ticks);
    if (online_) n = online_ticks(n);
    Uint64 h_t0 = SDL_GetTicksNS();
    for (int i = 0; i < n; ++i) {
        tick(app, pad), record_photo_history();
        if (preset_.section && !replaying_) note_section_step();
        if (keyframes_.should_capture(replay_frame()) && scrub_possible() && !export_ && !benchmark_) capture_replay_keyframe();
    }
    hitch::ticks = n, hitch::ticks_ms = double(SDL_GetTicksNS() - h_t0) / 1e6;
    hitch::work.steps_ms += hitch::ticks_ms;
    if (preset_.section && !replaying_) {
        app.device_test_race({section_place_, n, hitch::ticks_ms});
    }
    hitch::smoke = int(smoke_.live()), hitch::x = render_state_.position.x, hitch::z = render_state_.position.z;
    hitch::race_t = float(race_time_);
    // After the finish: results overlay, then the quick menu (GT3's flow).
    if ((finished_ || finished2_) && !replaying_ && !finish_menu_shown_) {
        if (field_ && finished_ && !online_)
            if (const auto* er = exact_race_of(*field_); er && er->behavior()) finish_position_ = field_->player_position();
        bool all_done = true;
        if (field_)
            for (const RaceField::Standing& st : field_->standings()) all_done = all_done && st.finished;
        if (all_done && all_done_at_ < 0) all_done_at_ = finish_wait_;
        double shown = field_ ? ResultsOverlay::fully_shown_time(size_t(field_->opponents() + 1 + (field_->has_second() ? 1 : 0)))
                              : TimeTrialOverlay::kShowDelay;
        // The result screens' confirm: Circle / Cross (presentation §B6, §B7).
        const bool confirm = app.menu().pressed(PadButton::Cross) || app.menu().pressed(PadButton::Circle);
        // Races: once the panel is fully shown; time trials, machine tests and free runs: the
        // record overlay's 5 s (0.1 s after the top-speed test's EXIT), then 10 s more.
        // 1P races: the panel's pages (race::ResultPanelFlow; a championship round's POINTS and TOTAL POINT).
        bool leave = field_ && !two_player_
                         ? result_panel_.update(finish_wait_, size_t(field_->opponents() + 1), all_done, confirm)
                     : field_ ? finish_wait_ > shown && (confirm || (all_done && finish_wait_ - all_done_at_ > 15.0))
                              : TimeTrialOverlay::ends_race(finish_wait_ + TimeTrialOverlay::kShowDelay - overlay_delay_, confirm);
        // Licence results and the time-trial FAIL: GT3's presenter timeline (frames from
        // the result); confirm only in its last hold. Leaving takes 2 more frames (event 1).
        if (!field_ && (!license_event_.empty() || tt_failed_)) {
            bool tt = license_event_.empty();
            int medal = tt ? -1 : presented_medal();
            int f = result_frame(), skip = LicenseResultOverlay::skippable_from(medal, tt);
            leave = f >= LicenseResultOverlay::end_frame(medal, tt) + 2 || (skip >= 0 && f >= skip && confirm);
        }
        if (two_player_ && finish_wait_ > shown + 15.0) leave = true;
        // The race loop ends: GT3's loader transition, then what follows the run
        // (screen_race_post_run.cpp).
        if (leave) begin_exit_transition(ExitThen::RunEnd);
    }
    // A pod race's disqualification (pod_dq_t_): one player, the examination message's timeline (ConceptExamMessage:
    // 1 s, the message faded in, held and faded out, then 4 s or confirm), then the race ends (event 1) as a run that
    // did not finish; two players, once both halves hold their message (RacePOD2PDisplay's update). Leaving takes 2
    // more frames, as after a FAIL.
    if (!replaying_ && !finish_menu_shown_ && exit_transition_ < 0) {
        bool leave = false;
        if (pod_disqualified()) {
            const int f = pod_dq_frame(0);
            const bool confirm = app.menu().pressed(PadButton::Cross) || app.menu().pressed(PadButton::Circle);
            leave = f >= ConceptExamMessage::event_step() + 2 || (f >= ConceptExamMessage::confirm_from() && confirm);
        } else if (two_player_) {
            leave = pod_dq_t_[0] >= 0 && pod_dq_t_[1] >= 0 && ConceptExamMessage::at(pod_dq_frame(0), true).held &&
                    ConceptExamMessage::at(pod_dq_frame(1), true).held;
        }
        if (leave) {
            LOG_INFO("Race: pod race over: disqualified (t %.1f)", race_time_);
            begin_exit_transition(ExitThen::RunEnd);
        }
    }
    // (A video exporting ends first, with its last frame: then these.)
    if (export_) {
    } else if (replaying_ && replay_to_menu_ && !paused_ && race::replay_over(race::PlayMode::Replay, player_.done())) {
        begin_exit_transition(ExitThen::Menu); // over the replay's last frame, then the quick menu
    } else if (replaying_ && player_.done() && !paused_ && theater_ && !benchmark_) {
        leave(app); // the theater's replay ended: back to the theater
        return;
    } else if (replaying_ && player_.done() && !paused_) {
        const sim::Vec3& a = vehicle_->state().position;
        bool exact = a.x == replay_.final_position.x && a.y == replay_.final_position.y && a.z == replay_.final_position.z;
        const std::optional<bool> m = exact_field() ? exact_playback_matches(*exact_field()) : std::nullopt;
        if (benchmark_) exact = m.value_or(false);
        else if (m) exact = *m;
        LOG_INFO("Replay: end, final %s the recording", exact ? "matches" : "DIFFERS FROM");
        if (benchmark_) {
            const std::optional<u64> end_hash = exact_field() ? exact_playback_end_hash(*exact_field()) : std::nullopt;
            benchmark_->finish(m, exact_field() ? exact_playback_frame(*exact_field()) : player_.tick(), end_hash);
            app.quit();
            return;
        }
        open_pause(app); // end of the replay: show the menu
        toast("End of replay");
    }
    render_state_ = interpolate(prev_, vehicle_->state(), step_.alpha());
    if (two_player_ && field_ && field_->has_second()) {
        PadState pad2 = app.input().race_pad(1);
        auto pressed2 = [&](PadButton b) { return pad2.down(b) && !(pad2_prev_ & (1u << unsigned(b))); };
        if (pressed2(PadButton::R1)) next_view(camera2_, 1);
        camera2_.set_look_back(race::look_back_held(pad2, app.input().race_uses_menu_pad(1)));
        look_around(app, camera2_, pad2);
        pad2_prev_ = pad2.buttons;
        render_state2_ = interpolate(field_->second_prev_state(), field_->second_state(), step_.alpha());
        camera2_.set_intro(live_view() && race::start_shot_on(frames_to_signal()), race::start_shot_t(frames_to_signal()));
        camera2_.set_track_distance(track_->distance_of(render_state2_.position));
        camera2_.set_lap(field_->second_laps().laps);
        bind_camera_car(camera2_, camera2_car_, car2_visual_ ? car2_visual_.get() : car_visual_.get());
        camera2_.update(render_state2_, field_->second_setup(), pad2, dt);
        const Uint64 rumble_start = SDL_GetTicksNS();
        app.input().set_rumble(1, rumble2_on_ && !replaying_ && !focus_quiet_
                                      ? rumble2_.rumble(app.input().gt3_rumble(1), app.input().dualsense(1))
                                      : PadRumble{});
        hitch::work.feedback_ms += double(SDL_GetTicksNS() - rumble_start) / 1e6;
    }
    // GT3's pre-race shot (presentation §B3): every live view with a standing-start hold plays
    // start.cam until one second before the signal (C >= 60 frames, t = 1 - (C - 60) / 600).
    camera_.set_intro(live_view() && race::start_shot_on(frames_to_signal()), race::start_shot_t(frames_to_signal()));
    // The replay director's view mode (presentation §G2): REPLAY OPTIONS', or the attract
    // demo's pick; mode 1 cuts on its own timer.
    director_.set_view_mode(view_settings().mode);
    const double cam_dt = scrub_allowed() ? sim_dt : dt;
    if (replaying_ || attract_) update_replay_focus(cam_dt); // the followed car (TARGET), the pad's views and cuts
    update_camera_manager(cam_dt);                           // the music's cut requests, view mode 1's cuts
    update_race_camera(pad, cam_dt);
    if (director_.take_aim_cut()) aim_left_ = aim_total_ = 0; // a new shot ends the aim's move (presentation §G4e)
    update_shot_filter();
    if (const float d = director_.take_dissolve(); d > 0) dissolve_.start(d); // a course record's own

    // (A car the computer drives sends nothing, physics §1.2; nor an online race while its window is away, focus_quiet_.)
    bool feel = rumble_on_ && !replaying_ && !demo_ && !race_preview_ && !focus_quiet_;
    const Uint64 rumble_start = SDL_GetTicksNS();
    app.input().set_rumble(0, feel ? rumble_.rumble(app.input().gt3_rumble(0), app.input().dualsense(0)) : PadRumble{});
    const Uint64 sound_start = SDL_GetTicksNS();
    hitch::work.feedback_ms += double(sound_start - rumble_start) / 1e6;
    if (!scrub_muted_) {
        update_car_sounds(app, dt); // (a video export: a tick an update, its sound captured)
        update_course_ambience(app);
        update_weather_sound(app);
    }
    const Uint64 force_start = SDL_GetTicksNS();
    hitch::work.sound_ms += double(force_start - sound_start) / 1e6;
    // Controller force feedback (triggers, wheels) while someone is driving.
    if (!replaying_ && !demo_ && !race_preview_ && !focus_quiet_) {
        if (!finished_ && (rumble_on_ || wheel_force_on_))
            if (const sim::VehicleTelemetry* t = vehicle_->telemetry()) {
                ForceFeedbackState f = feedback(vehicle_->state(), *t, last_in_, ffb_wall_, ffb_car_);
                f.triggers_on = rumble_on_, f.wheel_on = wheel_force_on_;
                app.input().set_force_feedback(0, f);
            }
        if (field_ && field_->has_second() && !finished2_ && (rumble2_on_ || wheel_force2_on_))
            if (const sim::VehicleTelemetry* t2 = field_->second_telemetry()) {
                ForceFeedbackState f = feedback(field_->second_state(), *t2, last_in2_, ffb_wall2_, ffb_car2_);
                f.triggers_on = rumble2_on_, f.wheel_on = wheel_force2_on_;
                app.input().set_force_feedback(1, f);
            }
    }
    hitch::work.feedback_ms += double(SDL_GetTicksNS() - force_start) / 1e6;
    ffb_wall_ = ffb_car_ = ffb_wall2_ = ffb_car2_ = 0;
}

// The steering force is the one GT3 gives a force-feedback wheel (car +0x16D6, 0x80 centred; positive turns the wheel
// left, as the pad frame's steering).
ForceFeedbackState RaceScreen::feedback(const sim::VehicleState& s, const sim::VehicleTelemetry& t, const sim::ControlInputs& in,
                                        float wall, float car_hit) {
    ForceFeedbackState f;
    f.speed_kmh = s.speed_kmh;
    f.brake = in.brake;
    if (t.pad_output) f.abs_level = t.abs_level, f.traction = t.traction_level; // not while the computer drives (a run-up)
    // As GT3's pad output, nothing for a car the pad doesn't drive.
    f.steer_force = t.pad_output && t.wheel_force >= 0 ? std::clamp(-float(t.wheel_force - 0x80) / 127.0f, -1.0f, 1.0f) : 0.0f;
    f.jolt = std::min(1.0f, std::max(wall, car_hit) / 5000.0f);
    f.understeer = t.understeer, f.oversteer = t.oversteer;
    return f;
}

// The recommended-gear hint: the one the car's own AI driver object keeps (+0xAC / +0xAD, its gear and whether it blinks
// in a braking zone), live runs only.
void RaceScreen::update_gear_hint() {
    hint_gear_ = -1, hint_blink_ = false;
    if (vehicle_ && !replaying_) hint_gear_ = vehicle_->gear_hint(hint_blink_);
}

// Dirt (GT3: the car's condition word, 0..0.8, weakens the reflection passes as 1 - dirt): the car's own, as its tyre
// effects keep it (physics §8.3b); the wet Route 5 shows none.
void RaceScreen::update_dirt() {
    const sim::VehicleTelemetry* tp = vehicle_ ? vehicle_->telemetry() : nullptr;
    if (!tp || replaying_) return;
    for (const data::Course& c : db_.courses())
        if (c.label == course_label_for_dirt_ && c.surface == 1) dirt_dims_ = false; // the wet Route 5: no dimming
    if (tp->dirt >= 0) car_dirt_ = tp->dirt;
}

// Pylons (GT3's rigid-body pylons, every race mode): each car's box knocks them about; a
// touch by the player's car fails a licence.
void RaceScreen::update_pylons(double dt) {
    if (pylons_.count() == 0) return;
    std::vector<Pylons::Car> cars;
    auto add = [&](const sim::VehicleState& st, const std::optional<CarFacts>& f) {
        if (!f) return;
        Pylons::Car c;
        c.pos = st.position, c.vel = st.velocity, c.orientation = st.orientation;
        c.yaw_rate = st.angular_velocity.y;
        c.front = f->front_extent;
        c.rear = f->rear_extent;
        c.half_width = f->width * 0.5f;
        cars.push_back(c);
    };
    if (vehicle_) add(vehicle_->state(), vehicle_->facts()); // car 0 = the player
    if (field_ && field_->has_second()) add(field_->second_state(), field_->second_facts());
    if (const RaceField* f = exact_field())
        for (int i = 0; i < f->opponents(); ++i) add(f->opponent_state(i), f->opponent_facts(i));
    const track::Track* rt = track_->runtime();
    unsigned hits = pylons_.step(track_->query(), cars, dt, rt ? std::span<const track::WallLine>(rt->wall_lines()) : std::span<const track::WallLine>{});
    // The conductor's virtual 41 for every touch (kind 2: licences and time trials fail on it). GT3 runs the
    // course's rigid bodies after the frame's race step (RacePS2Base::vf29: the step, then 0x1A21E0), so a touch the step
    // made reaches the car before the next step, as it does here (pylons after the step, the hit before the next one).
    if ((hits & 1u) && solo_field_ && !replaying_ && !demo_) exact_report_hit(*solo_field_, 0, 2);
    if ((hits & 1u) && !pylon_hit_) {
        pylon_hit_ = true;
        const sim::Vec3& p = vehicle_->state().position;
        LOG_INFO("Race: pylon touched at (%.1f %.1f %.1f), %.0f km/h", p.x, p.y, p.z, vehicle_->state().speed_kmh);
    }
}

// Tyre smoke / dust: every car's wheels emit each tick (their smoke emission, physics §8.3b), then the puffs move. With
// the volumetric spray (passes_frame_.spray) the same wheels, and the cars as boxes the air flows around, are its input
// (race/volumetric_spray.h), and the puffs stay on the road's own surfaces (VolumetricSpray::throws_spray).
void RaceScreen::update_smoke(double dt) {
    if (!smoke_.loaded()) return;
    const bool spray = passes_frame_.spray && vol_spray_.loaded();
    if (spray && !vol_spray_active_) vol_spray_.clear();
    vol_spray_active_ = spray;
    if (spray) vol_spray_.begin_step();
    const track::Track* rt = track_ ? track_->runtime() : nullptr;
    auto car = [&](const sim::VehicleState& st, const sim::VehicleSetup& su, const sim::VehicleTelemetry* tp, size_t slot) {
        if (!tp) return;
        const sim::VehicleTelemetry& t = *tp;
        // The car's axes (the car frame: +X right, +Y up, nose -Z).
        const render::Mat4 frame = car_matrix(st);
        const render::Vec3 right{frame.at(0, 0), frame.at(1, 0), frame.at(2, 0)}, up{frame.at(0, 1), frame.at(1, 1), frame.at(2, 1)};
        const render::Vec3 fwd{-frame.at(0, 2), -frame.at(1, 2), -frame.at(2, 2)};
        const render::Vec3 vel{st.velocity.x, st.velocity.y, st.velocity.z};
        float ground = 0;
        int grounded = 0;
        for (size_t i = 0; i < 4; ++i) {
            const sim::WheelState& w = st.wheels[i];
            if (!w.grounded) continue;
            float sun = 1;
            if (rt && (spray || t.smoke_emit[i] > 0.001f)) {
                RoadShade rs = road_shade(rt->road(), w.contact.x, w.contact.z, w.contact.y + 1.0f);
                if (rs.hit) sun = rs.a;
            }
            // The wheel's smoke emission (physics §8.3b); with the volumetric spray, only where the ground throws none.
            if (t.smoke_emit[i] > 0.001f && !(spray && vol_spray_.throws_spray(sim::surface_index(w.surface))))
                smoke_.emit({w.contact.x, w.contact.y, w.contact.z}, sim::surface_index(w.surface), t.smoke_emit[i], sun,
                            (i & 1) != 0);
            if (!spray) continue;
            const render::Vec3 contact{w.contact.x, w.contact.y, w.contact.z};
            ground += contact.y, ++grounded;
            const float radius = su.wheels[i].radius;
            const float c = std::cos(w.steer_angle), sn = std::sin(w.steer_angle); // (+: steered right)
            const render::Vec3 wfwd = fwd * c + right * sn, wright = right * c - fwd * sn;
            const float hub = render::dot(vel, wfwd);
            vol_spray_.set_wheel(slot, int(i), contact, vel, wfwd, wright, radius, std::fabs(w.angular_velocity) * radius,
                                 w.slip_ratio * std::max(std::fabs(hub), 1.0f), w.slip_angle, w.suspension,
                                 sim::surface_index(w.surface), std::max(t.smoke_emit[i], 0.0f), sun);
        }
        if (!spray) return;
        // The car's box: as wide as its wheels, as long as its body (the extents from the centre of gravity), 1.3 m high.
        float half_w = 0;
        for (const sim::VehicleSetup::Wheel& w : su.wheels) half_w = std::max(half_w, std::fabs(w.rest_center.x) + 0.5f * w.width);
        const render::Vec3 half{half_w, 0.65f, 0.5f * (su.cog_front_extent + su.cog_rear_extent)};
        const render::Vec3 centre = frame.transform_point({0, 0.65f, su.cog_offset.z + 0.5f * (su.cog_rear_extent - su.cog_front_extent)});
        vol_spray_.set_car(slot, centre, vel, right, up, fwd, half, grounded ? ground / float(grounded) : st.position.y);
    };
    if (vehicle_) car(vehicle_->state(), vehicle_->setup(), vehicle_->telemetry(), 0);
    if (field_ && field_->has_second()) car(field_->second_state(), field_->second_setup(), field_->second_telemetry(), 1);
    if (const RaceField* f = exact_field())
        for (int i = 0; i < f->opponents(); ++i)
            car(f->opponent_state(i), f->opponent_setup(i), f->opponent_telemetry(i), 2 + size_t(i));
    smoke_.update(dt);
    if (spray) vol_spray_.end_step(dt);
}

} // namespace gt3r::race_screen
