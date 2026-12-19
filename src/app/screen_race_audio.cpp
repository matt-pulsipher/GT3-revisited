// Sound glue: the race music cues, course ambience (CRSS) listeners, every car's engine, extra sounds
// (wind, whine, turbo) and tyre loops from the camera, and silencing everything.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "sim/exact/race.h"

namespace gt3r::race_screen {

// The race's music cues (music §2-3), every frame.
void RaceScreen::music_cues(App& app) {
    app.music_library().racing(); // songs' loudness measured between races
    RaceMusic::Cues c;
    c.music_on = replaying_ || demo_ || attract_ ? preset_.music && view_settings().bgm_on() : music_on_;
    c.menu_music_on = menu_music_on_;
    c.replay = replaying_ || race_preview_; // (a race song's level outside live play)
    c.songs = music_.has_songs();
    bool lic_replay = !license_event_.empty() && !attract_ && (replaying_ || demo_);
    // (The Preview is an attract demo with the race's own music: 0x17DD80 needs race +0x7C clear.)
    c.kind = lic_replay                             ? RaceMusic::Kind::LicenseReplay
             : demo_ || (attract_ && !race_preview_) ? RaceMusic::Kind::Demo
             : !license_event_.empty()              ? RaceMusic::Kind::License
             : two_player_                          ? RaceMusic::Kind::TwoPlayer
                                                    : RaceMusic::Kind::Race;
    c.paused = paused_;
    c.start_type = field_ ? music_start_type_ : tt_start_.type;
    // Held until the start signal, where the race music starts (music §2.2): a standing start's
    // hold, the computer's 300 ticks of a rolling start, a flying start's run-up to the line.
    // Replays re-run the start sequence (music §2.5): the start jingle over the hold, the race
    // song from the signal.
    c.holding = field_ ? field_->race_time() < 0 || rolling_runup()
                       : tt_hold_ > 0 || (flying_runup() && !demo_ && !attract_);
    c.finished = finished_ || finished2_;
    if (replaying_ && field_ && !two_player_) { // the car the cameras follow, at its finish
        const int n = field_->opponents() + 1;
        std::vector<bool> done(size_t(n), false);
        for (const RaceField::Standing& s : field_->standings())
            if (s.car >= -1 && s.car + 1 < n) done[size_t(s.car + 1)] = s.finished;
        c.finished = replay_finish_.update(done, replay_focus_ + 1);
    }
    c.position = 1; // every finish plays the jingle; in 2P the first one is the winner's
    // The fail jingle: a licence run without a medal (a FAIL, a time slower than bronze: GT3's failed event for both,
    // race::license_fail_jingle), a voided time trial.
    c.failed = tt_failed_ || (!license_event_.empty() && license_.state() != LicenseRun::State::Running &&
                              race::license_fail_jingle(license_.state(), shown_medal_));
    // A pod race's disqualification (one player: the display posts the fail jingle at once; two players none).
    if (pod_disqualified() && !replaying_) c.finished = c.failed = true;
    c.medal = license_event_.empty() ? -1 : shown_medal_;
    if (lic_replay) { // the replayed / demo run's own end: as its race ends it (demo) or the live run's end time (replay)
        const sim::exact::ExactRace* er = demo_ && exact_field() ? exact_race_of(*exact_field()) : nullptr;
        const bool demo_end = er && !er->cars().empty() && er->cars()[0].finished != 0;
        const bool replay_end = replaying_ && music_license_end_s_ >= 0 && race_time_ >= music_license_end_s_;
        c.finished = demo_end || replay_end;
        // A demonstration: its run's judged result (2..4 a medal; 0 slower than bronze, -1 out of the course: failed);
        // a replay: what its live run played.
        c.failed = demo_end ? sim::exact::licence_kind(er->kind()) &&
                                  race::license_fail_jingle(race::license_outcome(er->flow().result, er->flow().result_time, true, -1))
                            : music_license_failed_;
    }
    c.since_finish = finish_wait_;
    bool results = (field_ || two_player_) && license_event_.empty() && !machine_;
    c.menu = !quick_ ? RaceMusic::Menu::None
             : prerace_ || !results ? RaceMusic::Menu::Short
                                    : RaceMusic::Menu::Result;
    music_.cues(app.audio(), *app.vfs(), c);
    // The playlist carries over to the next race: saved whenever a song was taken. So does the
    // song playing ([music] race_song, for next_race = same), except a demo's.
    bool save = false;
    if (std::optional<std::string> pl = music_.take_playlist_change()) {
        app.config().set("options", "music_playlist", *pl);
        save = true;
    }
    if (std::optional<std::string> song = music_.take_song_change(); song && !demo_ && !attract_) {
        if (benchmark_) {
            std::string title, artist;
            bool custom = song->rfind("yours:", 0) == 0;
            if (std::optional<RaceMusic::SongInfo> info = music_.now_playing(app.audio())) {
                title = info->title;
                artist = info->artist;
                custom = info->custom;
            }
            benchmark_->note_music_observed(*song, std::move(title), std::move(artist), custom);
        }
        app.config().set("music", "race_song", *song);
        save = true;
    }
    if (save) app.save_config();
    if (music_.take_custom_change()) app.music_library().save_playlist();
}

void RaceScreen::song_controls(App& app, double dt) {
    InputManager& in = app.input();
    int pressed = 0, held = 0;
    for (int p = 0; p < InputManager::kMaxPlayers; ++p) {
        if (!pressed) pressed = in.action_pressed(p, PadAction::NextSong) ? 1 : in.action_pressed(p, PadAction::PreviousSong) ? -1 : 0;
        if (!held) held = in.action_held(p, PadAction::NextSong) ? 1 : in.action_held(p, PadAction::PreviousSong) ? -1 : 0;
    }
    const TouchControls& touch = app.touch().controls();
    if (touch.action_pressed(TouchAction::NextSong)) pressed = 1;
    else if (touch.action_pressed(TouchAction::PreviousSong)) pressed = -1;
    if (touch.action_held(TouchAction::NextSong)) held = held ? held : 1;
    else if (touch.action_held(TouchAction::PreviousSong)) held = held ? held : -1;
    if (pressed) held = pressed; // the press's own direction is the one that repeats
    if (int dir = song_hold_.update(pressed, held, dt)) skip_song(app, dir);
}

void RaceScreen::skip_song(App& app, int dir) {
    if (!app.vfs() || !music_.skip(app.audio(), *app.vfs(), dir)) return;
    song_shown_ = paused_ ? 0 : kSongShown;
}

// CRSS course ambience: one listener per screen, every car's track distance.
void RaceScreen::update_course_ambience(App& app) {
    if (!crss_ok_) return;
    auto listener = [&](const CameraRig& cam, const sim::VehicleState& car) {
        CourseAmbience::Listener l;
        render::Vec3 e = cam.eye();
        sim::Vec3 r = cam_right(cam);
        l.pos = {e.x, e.y, e.z};
        l.velocity = {car.velocity.x, car.velocity.y, car.velocity.z};
        l.right = {r.x, r.y, r.z};
        sim::SurfaceHit h = track_->query().probe(car.position.x, car.position.z, car.position.y + 2.0f);
        l.surface_flags = h.hit ? (h.surface >> 8) : 0;
        return l;
    };
    std::vector<CourseAmbience::Listener> ls{listener(camera_, render_state_)};
    std::vector<float> dist{track_->distance_of(render_state_.position)};
    if (field_ && field_->has_second()) {
        ls.push_back(listener(camera2_, render_state2_));
        dist.push_back(track_->distance_of(field_->second_state().position));
    }
    if (const RaceField* f = exact_field()) // (the opponents on the course: a race's, a free practice's)
        for (int i = 0; i < f->opponents(); ++i) dist.push_back(track_->distance_of(f->opponent_state(i).position));
    crss_.update(ls, dist);
    crss_player_.update(app.audio().voices(), crss_);
}

// A mod course's weather sounds (race/weather.h): the rain's hiss, at its share of the rain, while the race is not
// paused; a peal of thunder for each strike whose thunder time the run's clock passed since the last frame.
void RaceScreen::update_weather_sound(App& app) {
    if (!weather_sound_.loaded()) return;
    std::vector<float> thunder;
    if (weather_t_ < weather_heard_t_ || weather_t_ - weather_heard_t_ > 1.0) weather_heard_t_ = weather_t_; // (a jump)
    for (size_t k : lightning_.thunder_between(weather_heard_t_, weather_t_))
        thunder.push_back(0.45f + 0.55f * lightning_.strike(k).strength);
    weather_heard_t_ = weather_t_;
    weather_sound_.update(app.audio().voices(), weather_on() && !paused_, 0.5f * weather_.rain, thunder);
}

RaceScreen::SoundListener RaceScreen::sound_listener() const {
    SoundListener l;
    l.eye = to_sim(camera_.eye());
    l.right = cam_right(camera_), l.forward = cam_forward(camera_);
    l.velocity = to_sim(camera_.eye_velocity());
    l.kind = camera_.sound_kind();
    // The camera's target: a field replay's or attract run's followed car, none while the cameras aim at a pair
    // (presentation §G3); else the player's car.
    if ((replaying_ || attract_) && field_ && !two_player_) l.target = replay_partner_ >= 0 ? -1 : replay_focus_ + 1;
    return l;
}

float RaceScreen::SoundListener::doppler(const sim::VehicleState& s) const {
    sim::Vec3 d = s.position - eye;
    float n = d.length();
    return OpponentEngines::doppler(n > 1e-3f ? d * (1.0f / n) : sim::Vec3{0, 0, 1}, s.velocity, velocity);
}

namespace {

// Where a car's sounds are heard from the camera (sound §6.5): the car's offset along the camera's axes,
// and its units' and loops' (at the camera for the target in the cockpit).
struct CarPlace {
    float x = 0, z = 0, car_x = 0, car_z = 0;
};
CarPlace car_place(const sim::Vec3& pos, const sim::Vec3& eye, const sim::Vec3& right, const sim::Vec3& forward,
                   bool at_camera) {
    const sim::Vec3 d = pos - eye;
    CarPlace p;
    p.car_x = d.dot(right), p.car_z = d.dot(forward);
    if (!at_camera) p.x = p.car_x, p.z = p.car_z;
    return p;
}

void place_engine(EngineSound& e, SoundView view, const CarPlace& p) {
    e.set_view(engine_view(view));
    e.set_position(p.x, p.z);
    e.set_volume(distance_gain(p.x, p.z));
}

void place_extra(CarExtraSounds::Frame& f, const CarPlace& p, float doppler) {
    f.x = p.x, f.z = p.z, f.car_x = p.car_x, f.car_z = p.car_z;
    f.doppler = doppler;
}

} // namespace

// GT3 sends every car's sounds the same way (sound §6-§8): one view per car from the camera's kind and whether it is the
// camera's target, every unit and loop faded by 32/d from the camera and moved by the Doppler of the car and the camera.
void RaceScreen::update_car_sounds(App& app, double dt) {
    if (!se_on()) return;
    VoiceMixer& mixer = app.audio().voices();
    const SoundListener l = sound_listener();
    const bool cockpit = l.kind == CameraSound::Cockpit;
    {
        const SoundView view = sound_view(l.kind, l.target == 0);
        const CarPlace p = car_place(render_state_.position, l.eye, l.right, l.forward, cockpit && l.target == 0);
        const float dop = l.doppler(render_state_);
        if (engine_.loaded()) {
            place_engine(engine_, view, p);
            engine_.update(mixer, render_state_.engine_rpm, render_state_.throttle, dt, dop);
        }
        if (const sim::VehicleTelemetry* t = vehicle_->telemetry()) {
            CarExtraSounds::Frame f = extra_frame(vehicle_->facts().value_or(CarFacts{}), *t, render_state_, sound_car_, view);
            place_extra(f, p, dop);
            extra_.update(sfx_, mixer, f);
        }
    }
    if (const RaceField* f = exact_field(); f && f->opponents() > 0) {
        std::vector<const sim::VehicleState*> st;
        std::vector<float> slip;
        for (int i = 0; i < f->opponents(); ++i) {
            st.push_back(&f->opponent_state(i));
            const sim::VehicleTelemetry* t = f->opponent_telemetry(i);
            slip.push_back(t ? t->slipstream : 0.0f);
        }
        opp_engines_.update(mixer, l.eye, l.velocity, l.right, l.forward, st, dt, l.kind, l.target - 1, &slip);
        // Their extra loops (their wind is OpponentEngines'): the target's turbo, whine and in-car in a car mount, the
        // voiced cars' gearbox whine on the TV cameras.
        for (int i = 0; i < f->opponents() && size_t(i) < opp_sound_.size(); ++i) {
            OpponentSound& o = opp_sound_[size_t(i)];
            const bool target = i + 1 == l.target;
            const sim::VehicleTelemetry* t = f->opponent_telemetry(i);
            if (!t || (!target && !opp_engines_.voiced(i))) {
                o.extra.stop(mixer);
                continue;
            }
            const sim::VehicleState& s = f->opponent_state(i);
            CarExtraSounds::Frame fr = extra_frame(o.facts, *t, s, o.car, sound_view(l.kind, target));
            place_extra(fr, car_place(s.position, l.eye, l.right, l.forward, cockpit && target), l.doppler(s));
            fr.wind = false;
            o.extra.update(sfx_, mixer, fr);
        }
    }
    if (two_player_ && field_ && field_->has_second()) { // player 2 from its own camera, its own car the target (no Doppler)
        const CameraSound k2 = camera2_.sound_kind();
        const SoundView view = sound_view(k2, true);
        const CarPlace p = car_place(render_state2_.position, to_sim(camera2_.eye()), cam_right(camera2_), cam_forward(camera2_),
                                     k2 == CameraSound::Cockpit);
        if (engine2_.loaded()) {
            place_engine(engine2_, view, p);
            engine2_.update(mixer, render_state2_.engine_rpm, render_state2_.throttle, dt);
        }
        if (const sim::VehicleTelemetry* t2 = field_->second_telemetry()) {
            CarExtraSounds::Frame f2 =
                extra_frame(field_->second_facts().value_or(CarFacts{}), *t2, render_state2_, sound_car2_, view);
            place_extra(f2, p, 1.0f);
            extra2_.update(sfx_, mixer, f2);
        }
    }
}

// Every car runs the tyre routine (sound §7.6): its wheels' loops placed from the camera with its view's gains, and
// the followed cars' collision one-shots.
void RaceScreen::update_tyre_sounds(App& app, const sim::VehicleState& s) {
    VoiceMixer& mixer = app.audio().voices();
    auto step = [](const CameraRig& cam, const sim::VehicleState& st, const sim::VehicleSetup& setup,
                   const sim::VehicleTelemetry* t, SoundView view) {
        CarSfx::Step p;
        p.state = &st;
        p.setup = &setup;
        p.telemetry = t;
        p.view = view;
        p.eye = to_sim(cam.eye());
        p.right = cam_right(cam);
        p.forward = cam_forward(cam);
        return p;
    };
    const SoundListener l = sound_listener();
    CarSfx::Step p1 = step(camera_, s, vehicle_->setup(), vehicle_->telemetry(), sound_view(l.kind, l.target == 0));
    p1.doppler = l.doppler(s);
    p1.wall_impulse = replaying_ ? 0.0f : vehicle_->wall_impulse();
    p1.car_impulse = replaying_ ? 0.0f : vehicle_->car_impulse();
    car_sfx_.update(sfx_, mixer, p1);
    if (field_ && field_->has_second()) {
        CarSfx::Step p2 = step(camera2_, field_->second_state(), field_->second_setup(), field_->second_telemetry(),
                               sound_view(camera2_.sound_kind(), true));
        p2.wall_impulse = field_->second_wall_impulse();
        p2.car_impulse = field_->second_car_impulse();
        car_sfx2_.update(sfx_, mixer, p2);
    }
    // The other cars: placed and faded (32/d) like the followed car's.
    const RaceField* f = exact_field();
    const int n = f ? f->opponents() : 0;
    if (int(opp_sfx_.size()) != n) {
        for (CarSfx& c : opp_sfx_) c.stop(mixer);
        opp_sfx_.clear();
        opp_sfx_.resize(size_t(n));
    }
    // A field bigger than GT3's (more than 8 cars): besides the player's car, only the car the camera follows and the nearest
    // others to the camera keep their tyres' loops (kTyreCars of them), the rest silent; 8 cars or fewer: every car (as GT3).
    constexpr int kTyreCars = 7;
    std::vector<bool> heard(size_t(n), true);
    if (n > kTyreCars) {
        const sim::Vec3 eye = to_sim(camera_.eye());
        std::vector<std::pair<float, int>> near;
        for (int i = 0; i < n; ++i) {
            const sim::Vec3& q = f->opponent_state(i).position;
            const float dx = q.x - eye.x, dy = q.y - eye.y, dz = q.z - eye.z;
            near.push_back({i + 1 == l.target ? -1.0f : dx * dx + dy * dy + dz * dz, i});
        }
        std::partial_sort(near.begin(), near.begin() + kTyreCars, near.end());
        std::fill(heard.begin(), heard.end(), false);
        for (int k = 0; k < kTyreCars; ++k) heard[size_t(near[size_t(k)].second)] = true;
    }
    for (int i = 0; i < n; ++i) {
        if (!heard[size_t(i)]) {
            opp_sfx_[size_t(i)].stop(mixer);
            continue;
        }
        const sim::VehicleState& os = f->opponent_state(i);
        CarSfx::Step p = step(camera_, os, f->opponent_setup(i), f->opponent_telemetry(i), sound_view(l.kind, i + 1 == l.target));
        p.doppler = l.doppler(os);
        opp_sfx_[size_t(i)].update(sfx_, mixer, p);
    }
}

RaceScreen::SoundCar RaceScreen::car_sound_facts(const std::string& label) const {
    SoundCar c;
    std::string base = db_.car(label) ? label : "";
    if (base.empty())
        if (const data::CarVariant* v = db_.variant(label)) base = v->car;
    const data::Car* car = base.empty() ? nullptr : db_.car(base);
    if (!car) return c;
    for (size_t i = 0; i < data::kCarPartTables.size(); ++i) {
        int t = data::kCarPartTables[i];
        if (t != int(data::TableId::RacingModify) && t != int(data::TableId::Gear)) continue;
        const ByteSpan* rec = db_.record(data::TableId(t), car->parts[i]);
        if (!rec) continue;
        if (t == int(data::TableId::RacingModify) && rec->size() > 0x39 && (*rec)[0x39])
            c.cd = float((*rec)[0x39]) / 100.0f;
        if (t == int(data::TableId::Gear) && rec->size() > 0x10) c.whine = (*rec)[0x10] != 0;
    }
    return c;
}

CarExtraSounds::Frame RaceScreen::extra_frame(const CarFacts& facts, const sim::VehicleTelemetry& t, const sim::VehicleState& s,
                                              const SoundCar& car, SoundView view) {
    CarExtraSounds::Frame f;
    f.u = s.speed_kmh / 3.6f;
    f.slipstream = t.slipstream;
    f.cd = car.cd;
    f.whine = car.whine;
    f.clutch = t.clutch > 0.01f ? 1 : 0;
    f.torque = t.engine_torque;
    const std::vector<float>& r = facts.ratios;
    if (!r.empty()) {
        f.first_ratio = r[0];
        f.ratio = s.gear >= 1 && size_t(s.gear) <= r.size() ? r[size_t(s.gear - 1)] : s.gear < 0 ? facts.reverse_ratio : 0.0f;
    }
    // Driven axle speed: rear, front, or the mean of all four (4WD).
    float front = 0.5f * (std::fabs(s.wheels[0].angular_velocity) + std::fabs(s.wheels[1].angular_velocity));
    float rear = 0.5f * (std::fabs(s.wheels[2].angular_velocity) + std::fabs(s.wheels[3].angular_velocity));
    sim::Drive d = facts.drive;
    f.shaft = d == sim::Drive::FF ? front : d == sim::Drive::AWD ? 0.5f * (front + rear) : rear;
    f.view = view;
    return f;
}

void RaceScreen::silence(App& app) {
    engine_.stop(app.audio().voices());
    engine2_.stop(app.audio().voices());
    opp_engines_.stop(app.audio().voices());
    car_sfx_.stop(app.audio().voices());
    car_sfx2_.stop(app.audio().voices());
    for (CarSfx& c : opp_sfx_) c.stop(app.audio().voices());
    extra_.stop(app.audio().voices());
    extra2_.stop(app.audio().voices());
    for (OpponentSound& o : opp_sound_) o.extra.stop(app.audio().voices());
    crss_player_.stop(app.audio().voices());
    weather_sound_.stop(app.audio().voices());
    sfx_.stop_all(app.audio().voices());
    app.input().set_rumble(1, {});
    app.input().stop_force_feedback(1);
    app.input().set_rumble(0, {});
    app.input().stop_force_feedback(0);
}

} // namespace gt3r::race_screen
