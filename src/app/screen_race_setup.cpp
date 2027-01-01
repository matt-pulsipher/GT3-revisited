// Building a run: start() loads the course, car models, sounds and the run's race (race::RaceField on the exact core:
// a race with opponents, a split-screen or online battle, or a solo run); restart() / reset_run_state() build the race
// again from its start; warp, the TV cameras, the saved ghosts.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/online_pickers.h"
#include "app/screen_race_impl.h"
#include "base/flight_recorder.h"
#include "platform/render_scale.h"
#include "race/course_ahead.h"
#include "race/suspend_modes.h"

#include "base/game_random.h"
#include "base/parallel_for.h"
#include "formats/texture_pack.h"
#include "game/data/mod_event_def.h"
#include "game/gt_mode.h"
#include "render/deferred_uploads.h"
#include "sim/exact/race_flow.h"
#include "sim/exact/race_record.h"

#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace gt3r::race_screen {

race::GroundHeight RaceScreen::road_height() {
    return [this](float x, float z, float y) -> std::optional<float> {
        if (!track_) return std::nullopt;
        const sim::SurfaceHit h = track_->query().probe(x, z, y);
        if (!h.hit || h.normal.y < 0.05f) return std::nullopt;
        return h.height;
    };
}

// Prepare once at load, or when Full is first enabled during a device test.
void RaceScreen::prepare_road_sun(App& app) {
    if (!passes_.full() || road_sun_.gpu() || !app.gpu() || !app.gpu()->cinema_supported() ||
        wet_.active() || night_for_passes()) return;
    const auto* rt = track_ ? track_->runtime() : nullptr;
    if (!rt) return;
    const Uint64 start = SDL_GetTicksNS();
    const auto map = race::road_sun_map(rt->road());
    if (map.rgba.empty() || !road_sun_.create(nullptr, app.gpu(), map.width, map.height, map.rgba.data())) return;
    road_sun_x_ = map.x;
    road_sun_z_ = map.z;
    LOG_INFO("Road shade: %dx%d in %.2f ms", map.width, map.height, double(SDL_GetTicksNS() - start) / 1e6);
}

// Loads course, car, track and vehicle for the selected entries. `replay`
// (optional) is played back instead of driving.
void RaceScreen::start(App& app, const Replay* replay) {
    error_.clear();
    engine_banks_.clear(); // read again for each start (players still holding a bank keep it)
    reset_session_best(); // a new visit: the runs and retries that follow share it
    qm_items_ = {};       // ... and its quick menus' item switches (menus §11)
    practice_best_.clear(), practice_grid_.clear(), practice_entry_best_.clear(); // ... and its free practices' times and grid
    shuffle_grid_seed_.reset(); // ... and the drawn grid: a new attempt draws again
    kept_opponents_.clear(); // ... and its opponents' models (built with its settings and course: race/kept_models.h)
    kept_second_.clear();    // (and player 2's)
    // Speed unit: the game language's (language_units: mph in US English, else km/h, like the
    // menus) unless the player picked one ([race] units, speed_unit()).
    imperial_ = !app.vfs() || language_units(app.vfs()->language()).mph;
    lang_ = app.language();
    if (game::GtModeSession* gs = game::gt_mode_session()) imperial_ = gs->gt().data().units.mph;
    imperial_ = speed_unit().value_or(imperial_);
    env_cube_on_ = app.car_reflections_on();
    const bool canonical_benchmark = benchmark_ && benchmark_->config().settings_profile == benchmark::SettingsProfile::Canonical;
    if (SDL_getenv("GT3R_NO_ENV") && !canonical_benchmark) env_cube_on_ = false;
    shadows_on_ = app.config().get("video", "car_shadows").value_or("on") != "off";
    car_detail_ = app.car_detail();
    showroom_wheels_ = app.showroom_wheels();
    per_pixel_reflections_ = app.per_pixel_reflections();
    heat_haze_ = to_lower(app.config().get("video", "heat_haze").value_or("off")) == "on";
    vignette_ = to_lower(app.config().get("video", "replay_vignette").value_or("on")) != "off";
    trail_ = to_lower(app.config().get("video", "replay_trail").value_or("on")) != "off";
    passes_ = app.rendering_passes();
    // (before the race's models load; the device test's copy: for its ray tracing trial)
    if (app.gpu()) app.gpu()->set_ray_tracing(passes_.rt_mode() > 0 || app.device_test_ray_tracing());
    dof_off_ = dof_off_ || app.depth_of_field() == "off";
    dof_pyramid_ = app.depth_of_field() == "standard";
    // Super Sampled PS2, as Select's list last left it (screen_race_ssps2.cpp; off by default):
    // not in a headset (it paces and shapes the frames itself) nor without a half-float target
    // for the mean (8 bits band at this many renders).
#if GT3R_XR
    ss_offered_ = !app.xr();
#else
    ss_offered_ = true;
#endif
    ss_offered_ = ss_offered_ && app.gpu() && app.gpu()->accum_format() != render::GpuContext::kColorFormat;
    if (!ss_ && ss_offered_) {
        const std::string v = to_lower(app.config().get("video", "super_sampled_ps2").value_or("off"));
        for (int i = 0; i < kSsSizeCount; ++i)
            if (v == kSsSizes[i].name) {
                ss_ = std::make_unique<SuperSampled>();
                ss_->size = i;
            }
    }
    // [video] original_res = on: the 3D scene at the PS2's 640x448 in a 4:3 frame,
    // upscaled with [video] original_filter = nearest (default) | bilinear.
    original_res_ = app.config().get("video", "original_res").value_or("off") == "on";
    original_nearest_ = app.config().get("video", "original_filter").value_or("nearest") != "bilinear";
    if (const char* e = SDL_getenv("GT3R_ORIGINAL_RES"); e && !canonical_benchmark)
        original_res_ = std::string(e) != "0", original_nearest_ = std::string(e) != "bilinear";
    // [race] views = all (default: bumper, bumper without mirror, chase, far chase) | gt3
    // (GT3's two: bumper and chase).
    {
        bool gt3_views = to_lower(app.config().get("race", "views").value_or("all")) == "gt3";
        camera_.set_gt3_views(gt3_views);
        camera2_.set_gt3_views(gt3_views);
        bool shake = to_lower(app.config().get("race", "camera_shake").value_or("on")) != "off";
        camera_.set_shake(shake);
        camera2_.set_shake(shake);
    }
    if (!app.gpu()) {
        error_ = "The time trial needs the 3D renderer (GPU unavailable)";
        return;
    }
    const CourseEntry& ce = courses_[size_t(course_sel_)];
    const CarEntry& ca = cars_[size_t(car_sel_)];
    app.begin_race_load(ce.label);
    Uint64 t0 = SDL_GetPerformanceCounter();
    try {
        std::string path = course_file_path(*app.vfs(), ce.label);
        // The menus may have read the course and built its scene while their transition ran (race/course_ahead.h).
        std::unique_ptr<race::CourseAhead> ahead = race::take_course_ahead(app.vfs(), path, ce.label, preset_.sheen);
        std::shared_ptr<const Bytes> course = ahead ? ahead->file : nullptr;
        if (!course)
            if (std::optional<Bytes> read = app.vfs()->read(path)) course = std::make_shared<const Bytes>(std::move(*read));
        // The car models' time of day from the course's Env0 flags: bit 19 eve,
        // else bit 15 night, else day.
        car_folder_ = "cars/day/";
        if (course) {
            try {
                course::CourseFile cf0 = course::CourseFile::parse(*course);
                ByteSpan env = cf0.section(*course, course::kSlotEnv);
                if (env.size() > 0x14 && std::memcmp(env.data(), "Env0", 4) == 0) {
                    u32 fl = rd32(env, 0x10);
                    car_folder_ = (fl & 0x80000) ? "cars/eve/" : (fl & 0x8000) ? "cars/night/" : "cars/day/";
                }
            } catch (const std::exception&) {
            }
        }
        if (!course) throw FormatError("missing " + path);
        course_bytes_ = course;
        car_ = car_setup_from_database(db_, ca.label);
        if (replay && !replay->car_model.empty()) launch_model_ = replay->car_model;
        // ... and its fitted wheels (issue 347: the theater's launch has no garage car, so its stock rims were drawn).
        if (replay && !replay->wheel.empty()) launch_.request.car_wheel = replay->wheel;
        std::string model = launch_model_.empty() ? ca.model : launch_model_;
        read_files_.clear(), shared_builds_.clear(); // (nothing from a build that stopped before its end)
        const std::shared_ptr<const Bytes> car_file = read_car(app, model);
        if (!car_file || car_file->empty()) throw FormatError("car model cars/day/" + model + " is missing or empty");

        course_scene_.reset();
        car_visual_.reset();
        drop_vehicle();
        track_.reset();
        road_sun_.release();
        track_ = make_track(*app.vfs(), *course, ce.label);
        // The road under a point, for view mode 1's procedural cameras (none off the road or on a wall).
        camera_.set_ground(road_height());
        if (ahead && ahead->scene) {
            course_scene_ = std::move(ahead->scene);
            ahead->uploads.run();
            LOG_INFO("Race: course %s built ahead by the menus", ce.label.c_str());
        } else {
            course_scene_ = std::make_unique<CourseScene>(*app.gpu(), *course, ce.label, preset_.sheen);
        }
        for (race::SceneryFade& f : scenery_fades_) f.reset();
        // The brake parts inside the race cars' wheels (loaded before every race).
        brake_parts_.reset();
        if (std::optional<Bytes> bb = app.vfs()->read("race/brake.bin")) try {
                brake_parts_ = BrakeParts::parse(*bb);
            } catch (const std::exception& e) {
                LOG_WARN("Race: race/brake.bin: %s", e.what());
            }
        wheel_tracks_.clear();
        ghost_wheel_track_ = {};
        {
            render::Vec3 p0{0, -0.8f, 0}, p1{0, -1.5f, -6.0f};
            if (!car_camera_points(*car_file, p0, p1)) LOG_INFO("Race: %s has no camera points (fallbacks)", model.c_str());
            camera_.set_car_points(p0, p1);
            camera2_.set_car_points(p0, p1);
            LOG_INFO("Race: camera points in-car (%.2f %.2f %.2f) chase (%.2f %.2f %.2f)", p0.x, p0.y, p0.z, p1.x, p1.y, p1.z);
        }
        if (event_paint_id_ != 0xFFFFFFFFu)
            if (int k = colors_.index_of(paint_key(db_, ca.label, model), event_paint_id_); k >= 0) preset_.paint = k;
        // (An attract demo's own car is built once its colour is drawn: load_opponent_cars.)
        if (!draw_player_paint_) build_player_visual(app, model, *car_file);
        course_name_ = ce.name;
        // The start title shows the course table's name as it is: licence sections have their
        // own ("Grand Valley Test Section"), and a course without one shows no title.
        title_name_.clear();
        for (const data::Course& c : db_.courses())
            if (c.label == ce.label) title_name_ = c.name;
        course_label_for_dirt_ = ce.label;
        course_dirt_ = dirt_course();
        if (replay) {
            paint_seed_override_ = replay->paint_seed;
            race_event_ = replay->event, race_opponents_ = replay->opponents;
            race_opponent_paints_ = replay->opponent_paints;
            if (!replay->car2.empty()) two_player_ = true, preset_.car2 = replay->car2;
        }
        // (The pace-car test is a licence run, a solo mode with one computer car.)
        race_mode_ = two_player_ || !race_event_.empty() || (!race_opponents_.empty() && !pace_car_) || online_;
        if (suspended_ && free_run_) race_mode_ = false, race_laps_ = 0; // (a free practice resumed: start_free_run)
        // The run starts afresh before its race is built: restart() runs on this build.
        replaying_ = false;
        ghost_record_.reset(), best_run_record_.reset(); // (a new visit has no best run and no ghost)
        ghost_time_ = -1;
        best_run_time_ = -1;
        best_run_replay_.reset();
        best_lap_in_run_ = ghost_ask_ = false;
        ghost_shown_ = true;
        const bool plays = replay && can_play(*replay, nullptr); // (a replay's race is built from its record: start_playback)
        if (!plays && !build_vehicle(app)) throw FormatError(error_);
        if (!car_visual_) { // (a demo whose build drew no colour)
            build_player_visual(app, model, *car_file);
            read_files_.clear(), shared_builds_.clear(); // (as a build lets them go)
        }
        build_tv_cameras();
        gtrc_.reset();
        director_ = ReplayDirector(); // (not left pointing at the old script)
        camera_.set_replay_director(nullptr);
        // The pre-race shot's camera move (StartingCamera: cameras/start.cam, record 0).
        camera_.set_start_shot(std::nullopt);
        if (std::optional<Bytes> sc = app.vfs()->read("cameras/start.cam")) try {
                if (GtrcScript::is_gtrc(*sc))
                    if (GtrcScript st = GtrcScript::parse(*sc); !st.records.empty()) camera_.set_start_shot(st.records[0]);
            } catch (const std::exception& e) {
                LOG_WARN("Race: cameras/start.cam: %s", e.what());
            }
        try {
            course::CourseFile cf = course::CourseFile::parse(*course);
            ByteSpan g = cf.section(*course, course::kSlotReplayCameras);
            hud_.set_course_map(app.renderer(), cf.section(*course, course::kSlotCourseMap));
            hud_.reset_needles();
            // Billboard sprites (trees, spectators; slot 30).
            if (app.gpu()) billboards_.load(*app.gpu(), cf.section(*course, 30), ce.label);
            // The sun and its glare (Env0, slot 32).
            sun_.load(*app.vfs(), app.renderer(), app.gpu(), cf.section(*course, 32));
            if (app.gpu()) sun_disc_.load(*app.gpu(), sun_.params());
            // GT3's far plane (Env0 +0x20); the projections reach to the backdrop's, 100 x as far.
            const float far = sun_.params().has_env && !no_far_plane_ ? sun_.params().far_clip : 0.0f;
            for (CameraRig* c : {&camera_, &camera2_}) c->set_gt3_far(far, CourseScene::kBackdropScale);
            wheel_env_ = WheelEnv::parse(cf.section(*course, 32)); // the wheels' blur and glow
            if (sun_.params().has_env && course_scene_) { // the course's own lit packets: its scene lights
                render::ItemLights cl;
                sun_.params().course_lights(cl);
                course_scene_->set_lights(cl);
            }
            point_lights_.load(cf.section(*course, course::kSlotRoad)); // night lamp list (point-light courses)
            if (app.gpu()) smoke_.load(*app.gpu(), cf.section(*course, 32), cf.section(*course, 26)); // tyre smoke / dust
            vol_spray_.load(cf.section(*course, 32)); // (the smoke's colors per surface, for the volumetric spray)
            // A mod course's weather (race/weather.h), at the player's level: the rain's streaks, the lightning's
            // schedule from the course's label, the sounds made for it.
            weather_ = db_.course_weather(ce.label);
            weather_level_ = render::weather_effects_level(render::weather_effects_setting(app.config()), platform::is_mobile());
            lightning_ = race::LightningSchedule(race::weather_seed(ce.label));
            if (app.gpu() && weather_on() && weather_.rain > 0)
                rain_.load(*app.gpu(), weather_level_ == render::WeatherEffects::Full ? race::Rain::kFull : race::Rain::kReduced);
            else
                rain_ = {};
            weather_sound_ = {};
            if (weather_on()) weather_sound_.load(weather_);
            if (weather_.any())
                LOG_INFO("Race: weather rain %.2f, lightning %s, darkness %.2f (%s)", double(weather_.rain),
                         weather_.lightning ? "on" : "off", double(weather_.darkness), render::weather_effects_word(weather_level_));
            world_lamps_.clear(), world_lamps_ready_ = false;
            // The sparks' glow and a later build's leaves: pictures of one file (race/particle.img).
            if (app.gpu() && (!sparks_.loaded() || !leaves_.loaded())) {
                const std::optional<Bytes> particles = app.vfs()->read("race/particle.img");
                if (!sparks_.loaded()) sparks_.load(*app.gpu(), particles);
                if (!leaves_.loaded()) leaves_.load(*app.gpu(), particles);
            }
            spark_shot_.reset();
            pylons_.load(app.gpu(), *course); // pylons / cones (GTRW list + slot 36 types)
            if (sun_.params().has_shadow) pylons_.set_shadow(sun_.params().shadow_rgb, sun_.params().shadow_alpha);
            if (app.gpu()) wet_.load(*app.gpu(), *app.vfs(), *course, cf.section(*course, 32)); // wet-road reflection
            if (point_lights_.active()) LOG_INFO("Race: %zu course lamps (point-light mode)", point_lights_.lamps().size());
            // Street / stadium lamps (slot 29, the lists picked by slot 2's visibility lists).
            std::optional<Bytes> flare = app.vfs()->read("race/flare.bin");
            lamps_.load(app.renderer(), app.gpu(), cf.section(*course, 29), cf.section(*course, 32), cf.section(*course, 2),
                        flare ? ByteSpan(*flare) : ByteSpan{});
            car_lamps_.load(app.renderer(), app.gpu(), cf.section(*course, 32),
                            flare ? ByteSpan(*flare) : ByteSpan{}); // car lamp glows
            LOG_INFO("Race: car models from %s, car lamp glows %s", car_folder_.c_str(), car_lamps_.active() ? "on" : "off");
            if (sun_.params().enabled)
                LOG_INFO("Race: sun at elevation %.1f, azimuth %.1f, glare %.2f, style %d", sun_.params().elevation,
                         sun_.params().azimuth, sun_.params().glare_size, sun_.params().style);
            // Course ambience emitters (slot 35; absent on a few licence layouts).
            crss_ok_ = false;
            ByteSpan cs = cf.section(*course, 35);
            if (!cs.empty()) {
                sound::CrssData crss = sound::CrssData::parse(cs);
                const RaceTrack& tr = *track_;
                crss_.load(crss,
                           [&tr](float x, float y, float z, float* d) {
                               sim::SurfaceHit h = tr.query().probe(x, z, y + 3.0f);
                               if (!h.hit || h.segment < 0) return false;
                               *d = tr.distance_of({x, y, z});
                               return true;
                           },
                           tr.length());
                crss_ok_ = true;
            }
            if (GtrcScript::is_gtrc(g)) {
                gtrc_ = std::make_unique<GtrcScript>(GtrcScript::parse(g));
                director_ = ReplayDirector(gtrc_.get());
                camera_.set_replay_director(&director_);
                LOG_INFO("Race: %zu replay cameras (GTRC), %d lap variants", gtrc_->records.size(), gtrc_->variants());
            }
        } catch (const std::exception& e) {
            LOG_WARN("Race: replay cameras: %s", e.what());
        }
        LOG_INFO("Race: %s with %s (%s); track %s, %zu scenery meshes, %zu triangles", ce.label.c_str(), ca.label.c_str(),
                 ca.model.c_str(), track_->backend_name(), course_scene_->stats().meshes, course_scene_->stats().triangles);
        prepare_road_sun(app);
        view_logged_ = false; // (its first frame writes the 3D view's size)
    } catch (const std::exception& e) {
        error_ = e.what();
        LOG_WARN("Race: could not start: %s", e.what());
        course_scene_.reset();
        car_visual_.reset();
        drop_vehicle();
        kept_opponents_.clear();
        kept_second_.clear();
        track_.reset();
        return;
    }
    if (!hud_loaded_) {
        hud_.load(*app.vfs(), app.renderer(), lang_);
        hud_loaded_ = true;
        // A Gran Turismo Concept disc's display rows are its own tables' (concept §9.3); GT3's are built in.
        race::clear_hud_tables();
        if (app.vfs()->region().game == GameKind::Concept) {
            const std::optional<Bytes> modes = app.vfs()->read("database/racemode.db"), rows = app.vfs()->read("database/racedetail.db");
            if (!modes || !rows || !race::set_hud_tables(*modes, *rows)) LOG_WARN("Race: the disc's display tables could not be read");
        }
    }
    load_player_engines(app, true);
    if (!sfx_.loaded()) {
        sfx_.load(*app.vfs());
        crss_player_.load(sfx_.banks(), sfx_.index());
    }
    // Wind (rn_01.es), in-car, whine and turbo for the followed cars.
    extra_.stop(app.audio().voices());
    extra2_.stop(app.audio().voices());
    extra_.reset();
    extra2_.reset();
    extra_.load(*app.vfs(), &engine_banks_);
    if (two_player_) extra2_.load(*app.vfs(), &engine_banks_);
    sound_car_ = car_sound_facts(car_.label);
    sound_car2_ = car_sound_facts(preset_.car2.empty() ? car_.label : preset_.car2);
    if (from_menu_ || online_) { // GT mode: the garage car's fitted gearbox
        const menu::flow::GameRequest& rq = launch_.request;
        if (launch_source_ && launch_source_->parts && !attract_) sound_car_.whine = rq.racing_gearbox;
        if (two_player_ && rq.car2_parts) sound_car2_.whine = rq.racing_gearbox2; // 2P battle: player 2's garage car
    }
    LOG_INFO("Race: car sounds: C_d %.2f, gearbox whine %s, course ambience %s", sound_car_.cd,
             sound_car_.whine ? "on" : "off", crss_ok_ ? "on" : "none");
    if (!results_loaded_) results_loaded_ = results_.load(*app.vfs(), app.renderer(), lang_) || true;
    stage_ = Stage::Drive;
    // (No ghost to start with: a visit's first comes from its runs or LOAD GHOST, as the original.)
    if (!attract_ || race_preview_)
        flight_recorder::record("race", "load %s: %s / %s", replay ? "Watching a replay" : run_label().c_str(),
                                size_t(course_sel_) < courses_.size() ? courses_[size_t(course_sel_)].label.c_str() : "?",
                                car_.label.c_str());
    if (replay) start_playback(*replay);
    else restart(true);
    if (!vehicle_) return; // (no race could be built: error_)
    const bool cold_resume = suspended_.has_value();
    if (cold_resume) {
        race::suspend::RestoredCheckpoint box = std::move(*suspended_);
        suspended_.reset();
        std::string err;
        RaceField* f = exact_field();
        if (!f || !race::exact_install_suspended_race(*f, std::move(box.race), box.record, box.context.player_entry_index, &err)) {
            error_ = race::suspend::restore_error_message(race::suspend::RestoreErrorCategory::InternalValidation);
            LOG_WARN("Race: suspended install failed: %s", err.c_str());
            drop_vehicle();
            return;
        }
        if (solo_field_) {
            const double rt = solo_field_->race_time();
            tt_hold_ = std::max(0.0, -rt), race_time_ = std::max(0.0, rt);
        } else if (field_) {
            race_time_ = field_->race_time();
        }
        if (machine_ && track_) {
            machine_->restore(track_->race_distance(), track_->length());
            if (const sim::exact::ExactRace* er = race::exact_race_of(*exact_field()); er && !er->cars().empty()) {
                const float kmh = er->cars()[0].max_speed.host() * 3.6f;
                top_speed_kmh_ = std::max(top_speed_kmh_, kmh);
                hud_top_kmh_ = std::max(hud_top_kmh_, kmh);
            }
        }
        if (const sim::exact::ExactRace* er = race::exact_race_of(*exact_field())) {
            auto ms = [](u32 v) { return v == sim::exact::kNoTime ? -1ll : (long long)v; };
            std::array<long long, race::BestLapSplits::kPoints> best{}, current{};
            for (size_t k = 0; k < best.size(); ++k) {
                best[k] = ms(er->flow().session.sector[k]);
                current[k] = -1;
            }
            const size_t player = er->flow().entries.empty() ? 0 : std::min<size_t>(box.context.player_entry_index, er->flow().entries.size() - 1);
            if (!er->flow().entries.empty()) {
                const sim::exact::EntryRecords& erow = er->flow().entries[player];
                for (size_t k = 0; k < current.size(); ++k) current[k] = ms(erow.current.sector[k]);
            }
            best_splits_.seed(best, ms(er->flow().session.lap), current);
            session_best_ms_ = ms(er->flow().session.lap);
            for (size_t k = 0; k < 4; ++k) exact_session_[k] = er->flow().session.sector[k];
            exact_session_[4] = er->flow().session.lap;
            if (er->kind() == sim::exact::Conductor::FreeRun) {
                const long long session_best = ms(er->flow().session.lap);
                const long long start_best = ms(box.record.session.lap);
                best_run_time_ = session_best >= 0 ? double(session_best) / 1000.0 : -1;
                best_lap_in_run_ = session_best >= 0 && (start_best < 0 || session_best < start_best);
                run_session_record_ = best_lap_in_run_;
            }
            if (recorder_.active() && recorder_.tick() == 0 && box.record.frames > 0) {
                std::vector<sim::ControlInputs> prefix_inputs;
                std::vector<u8> prefix_reverse;
                prefix_inputs.reserve(box.record.frames);
                prefix_reverse.reserve(box.record.frames);
                bool automatic = player < box.record.entries.size() ? box.record.entries[player].pedal_style == 0
                                                                    : controls_.config().automatic;
                size_t change = 0;
                for (u32 tick = 0; tick < box.record.frames; ++tick) {
                    while (change < box.record.changes.size() && box.record.changes[change].frame <= tick) {
                        const sim::exact::RaceChange& c = box.record.changes[change++];
                        if (c.kind == sim::exact::RaceChange::PedalStyle && c.car == player) automatic = c.a == 0;
                    }
                    const sim::exact::PadFrame frame = box.record.pad(int(player), tick);
                    sim::ControlInputs base;
                    base.automatic = automatic;
                    prefix_inputs.push_back(race::exact_control_inputs(frame, base));
                    prefix_reverse.push_back(frame.back > 0 ? 1 : 0);
                }
                double best_lap = -1;
                if (!er->cars().empty() && er->cars()[0].best_lap != sim::exact::kNoTime)
                    best_lap = double(er->cars()[0].best_lap) / 1000.0;
                recorder_.adopt_prefix(std::move(prefix_inputs), std::move(prefix_reverse), best_lap, box.launch->best_lap_begin,
                                       box.launch->best_lap_end);
            }
            passing_.reset();
            const sim::exact::SectorOrder& order = er->flow().order;
            for (size_t point = 0; point < order.time.size(); ++point) {
                race::PassingOrder::PointState state;
                state.lead_lap = order.lap[point];
                const int count = std::clamp<int>(order.count[point], 0, int(order.time[point].size()));
                for (int place = 0; place < count; ++place) {
                    if (order.time[point][size_t(place)] == sim::exact::kNoTime) continue;
                    const int car = order.car[point][size_t(place)];
                    state.ms.push_back(order.time[point][size_t(place)]);
                    state.car.push_back(car == 0 ? -1 : car - 1); // the screen's player/opponent ids in a one-player field
                }
                passing_.seed_point(int(point), state);
            }
        }
        restore_suspended_shell(box);
        was_started_ = track_ && track_->lap_started();
        // The course's animations run from the run's start again, with its whole start hold (the start lights), then
        // forward to now.
        if (const RaceField* now = exact_field(); now && now->tick_hz() > 0) {
            const double run = double(box.record.frames) / now->tick_hz();
            const double clock = field_ ? field_->race_time() : tt_hold_ > 0 ? -tt_hold_ : race_time_;
            restart_course_animations(float(std::max(0.0, run - clock)));
            animate_course(float(run));
            weather_t_ = weather_heard_t_ = run; // (the same strikes as the run's replay; none of the passed ones heard)
        }
        if (box.resume.gearbox_ui == 0 || box.resume.gearbox_ui == 1) controls_.config().automatic = box.resume.gearbox_ui == 0;
        if (box.resume.camera_view < u8(CameraMode::Count)) camera_.set_mode(CameraMode(box.resume.camera_view));
        camera_.snap(vehicle_->state());
        prev_ = vehicle_->state();
        render_state_ = prev_;
    }
    if (attract_) pick_attract_view(); // the demo's own view mode and target (presentation §G13)
    music_.reset(); // the race music starts with the first music_cues()
    // GT races, machine tests, licence tests, time trials and free runs open with their
    // quick menu (quick_menu_layout), as in the original.
    if (cold_resume) open_pause(app);
    else if (!replay && from_menu_ && (!scripted_ || !preset_.qm.empty()) && !attract_ && theater_demo_.empty() &&
             menu_before_run())
        open_prerace_menu(app);
    else if (!replay && preset_.prerace)
        open_prerace_menu(app);
    if (preset_.demo && !replay) start_demo();
    LOG_INFO("Race: loaded in %.0f ms",
             double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency()));
    if (debug_) {
        for (int i = 0; i < 120; ++i) tick(app, PadState{});
        const sim::VehicleState& s = vehicle_->state();
        sim::SurfaceHit h = track_->query().probe(s.position.x, s.position.z, s.position.y + 2);
        LOG_INFO("Race debug: pos (%.2f %.2f %.2f) ground %.2f q(%.3f %.3f %.3f %.3f)", s.position.x, s.position.y,
                 s.position.z, h.height, s.orientation.w, s.orientation.x, s.orientation.y, s.orientation.z);
    }
    if (preset_.warp > 0) warp(app, preset_.warp);
    if (preset_.watch && !replaying_) {
        watch_replay();
        apply_replay_presets();
        if (preset_.rwarp > 0) warp(app, preset_.rwarp);
    }
    if (preset_.save) save_current_replay();
    if (preset_.quick && (finished_ || finished2_)) open_quick_menu(app);
    render_state_ = vehicle_->state();
    if (preset_.section && !replaying_) { // the device test's scene: the race from here on (app/device_test.cpp)
        section_place_ = 0, section_start_.reset();
        app.device_test_ready([this] { back_to_section_start(); });
    }
    // Place the camera now: a paused start (screenshots) never runs a drive update. A replay
    // opened here (the theater) takes its first shot now, so the camera gets the followed car's
    // track distance and lap as on every frame (issue 306: the first cut had looked at the
    // track's start, s = 0, and missed the grid's shot).
    camera_.snap(render_state_);
    director_.set_view_mode(view_settings().mode);
    update_race_camera(PadState{}, 1.0 / 60.0);
    if (field_ && field_->has_second()) {
        bind_camera_car(camera2_, camera2_car_, car2_visual_ ? car2_visual_.get() : car_visual_.get());
        camera2_.set_track_distance(track_->distance_of(render_state2_.position));
        camera2_.set_lap(field_->second_laps().laps);
        camera2_.snap(render_state2_);
        camera2_.update(render_state2_, field_->second_setup(), PadState{}, 1.0 / 60.0);
    }
    if (preset_.pause) open_pause(app);
    else if (!cold_resume) paused_ = false;
    if (preset_.pause && preset_.pause_sel > 0) pause_menu_.set_cursor(preset_.pause_sel);
    if (!preset_.watch) apply_replay_presets();
    if (preset_.ritems >= 0 && (replaying_ || demo_)) replay_settings_.items = u8(preset_.ritems); // (not stored)
    if (preset_.rcam >= 0 && replaying_) { // screenshots: a player view in the replay (2: the in-car view)
        camera_.set_mode(CameraMode(std::clamp(preset_.rcam, 0, int(CameraMode::Count) - 1)));
        bind_camera_car(camera_, camera_car_, car_visual_.get());
        camera_.snap(render_state_);
        camera_.update(render_state_, vehicle_->setup(), PadState{}, 1.0 / 60.0);
    }
    if (preset_.ropts >= 0 && paused_ && (replaying_ || demo_)) {
        if (!replay_opts_loaded_) replay_opts_loaded_ = true, replay_opts_.load(*app.vfs(), app.renderer(), hud_.fonts(), lang_);
        replay_opts_.open(replay_settings_, two_player_);
        replay_opts_.tick(0);
        for (int i = 0; i < preset_.ropts; ++i) replay_opts_.tick(menu::flow::key_bit(menu::flow::MenuKey::Down)), replay_opts_.tick(0);
        replay_opts_open_ = true;
    }
}

// Screenshots: the replay's view mode and target (not stored), from its start.
void RaceScreen::apply_replay_presets() {
    if (preset_.rmode < 0 && preset_.rtarget < 0) return;
    if (!replaying_ && !demo_) return;
    if (preset_.rmode >= 0) replay_settings_.mode = std::clamp(preset_.rmode, 0, 3);
    if (preset_.rtarget >= 0) replay_settings_.target[size_t(replay_settings_.mode)] = std::clamp(preset_.rtarget, 0, 2);
    director_.set_view_mode(replay_settings_.mode);
    begin_replay_focus();
}

void RaceScreen::warp(App& app, double seconds) {
    int ticks = int(seconds / step_.step());
    const bool focus = replaying_ && field_ && !two_player_; // the followed car's logic goes on (60 Hz)
    for (int i = 0; i < ticks && !(replaying_ && player_.done()); ++i) {
        tick(app, PadState{});
        if (focus)
            for (focus_acc_ += step_.step() * 60.0; focus_acc_ >= 1.0 - 1e-9; focus_acc_ -= 1.0) step_replay_focus();
    }
    if (replaying_ && player_.done())
        if (std::optional<bool> m = exact_field() ? exact_playback_matches(*exact_field()) : std::nullopt)
            LOG_INFO("Replay: end, the race %s the recording", *m ? "matches" : "DIFFERS FROM");
    prev_ = vehicle_->state();
    camera_.snap(vehicle_->state());
}

// Trackside cameras for the replay (TV) view when the course has no replay
// camera script (GTRC): one camera every ~90 m, alternating sides of the
// road, 12 m out and 4 m up.
void RaceScreen::build_tv_cameras() {
    std::vector<TvCamera> cams;
    float len = track_->length();
    int n = std::max(4, int(len / 90.0f));
    for (int i = 0; i < n; ++i) {
        float s = len * float(i) / float(n);
        sim::Vec3 p = track_->point_at(s, (i & 1) ? 12.0f : -12.0f);
        sim::SurfaceHit h = track_->query().probe(p.x, p.z, p.y + 30.0f);
        float y = (h.hit ? h.height : p.y) + 4.0f;
        cams.push_back({{p.x, y, p.z}, s, 1.0f});
    }
    camera_.set_tv_cameras(std::move(cams), len);
}

// LOAD GHOST (ours: replay files stand in for the memory card's ghost files): free runs, the
// best saved lap for this course and car; licence tests, time trials and machine tests, the
// fastest saved run of the same test (course, car, kind and start), the whole run, by the time
// their ghost rules compare (presentation §G11). A whole run's car 0 becomes the ghost car of the
// next run; a free run's best lap the free run's ghost (its race's ghost car, from the next run).
bool RaceScreen::load_saved_ghost() {
    if (!app_ || !preset_.ghost) return false;
    const bool whole = whole_run_ghost();
    if (!whole && !lap_ghost()) return false;
    const Replay& now = recorder_.replay(); // (this run's start)
    const ReplayKind kind = replay_kind();
    const std::string& course = courses_[size_t(course_sel_)].label;
    const std::string& car = cars_[size_t(car_sel_)].label;
    const Replay* best = nullptr;
    double best_t = -1;
    std::vector<Replay> loaded;
    int checked = 0;
    for (const ReplayFile& f : list_replays(replay_dir(*app_))) {
        if (f.name.rfind(course + "_" + car + "_", 0) != 0 || ++checked > 10) continue;
        std::optional<Bytes> b = read_host_file(f.path);
        if (!b) continue;
        try {
            loaded.push_back(Replay::parse(*b));
        } catch (const std::exception& e) {
            LOG_WARN("Replay %s: %s", f.name.c_str(), e.what());
        }
    }
    for (const Replay& r : loaded) {
        if (!can_play(r)) continue; // (another program's run: not offered)
        double t = r.best_lap;
        if (whole) {
            const sim::Vec3 d = r.start.position - now.start.position;
            const bool same = r.kind == kind && std::fabs(r.start_speed - now.start_speed) < 0.1f && d.dot(d) < 1.0f;
            t = !same ? -1 : kind == ReplayKind::TimeTrial ? r.best_lap : r.total_time;
        } else if (r.exact->kind != sim::exact::Conductor::FreeRun) {
            t = -1; // (a free run's lap ghost comes from a free run)
        }
        if (t > 0 && (!best || t < best_t)) best = &r, best_t = t;
    }
    if (!best) return false;
    if (whole) { // the run's car 0 as the ghost car of the next run
        ghost_record_ = best->exact;
        ghost_time_ = best_t;
        LOG_INFO("Race: ghost from saved replay, run %.3f s (%u steps, a car of the race)", best_t, best->exact->frames);
        return true;
    }
    // A free run's: its run played to its end, its best lap (the store: its snapshot and recording) as the visit's ghost
    // (and the live run's, whose recorders the visit takes as the run ends).
    std::optional<sim::exact::SoloRecorders> rec = solo_recorders_of(*best);
    if (!exact_free_run_) exact_free_run_ = std::make_shared<sim::exact::SoloRecorders>(true);
    if (!rec || !exact_free_run_->ghost_from_best(*rec)) return false;
    if (RaceField* f = exact_field()) exact_ghost_from_best(*f, *rec);
    ghost_time_ = double(rec->best_time()) / 1000.0;
    LOG_INFO("Race: ghost from saved replay, best lap %.3f s (%u frames)", ghost_time_, rec->best.rec.header_frames(rec->pool1));
    return true;
}

std::optional<sim::exact::SoloRecorders> RaceScreen::solo_recorders_of(const Replay& r) {
    if (!app_ || !track_ || !r.exact || !load_program_data(*app_)) return std::nullopt;
    FieldConfig cfg;
    cfg.exact = exact_options(*app_);
    cfg.exact.playback = r.exact;
    cfg.exact.ghost = nullptr, cfg.exact.free_run = nullptr;
    cfg.exact.kind = r.exact->kind;
    std::string err;
    std::unique_ptr<RaceField> f = RaceField::create(*track_, db_, cfg, &err);
    if (!f || !exact_solo_recorders(*f)) {
        LOG_WARN("Race: the saved free run cannot be played (%s)", err.c_str());
        return std::nullopt;
    }
    for (u32 k = 0; k < r.exact->frames; ++k) f->player().step({}, 1.0 / f->tick_hz());
    sim::exact::SoloRecorders rec = *exact_solo_recorders(*f);
    rec.end(); // (the race's end closes its recordings)
    return rec;
}

// The session's best run becomes the ghost (presentation §G11): its record, the ghost car of the next run.
void RaceScreen::take_best_run_ghost() {
    // A free run's best lap becomes the ghost in its recorders (0x17AAD8 (1, 0): "Update Ghost?").
    if (lap_ghost()) {
        if (RaceField* f = exact_field(); f && exact_best_lap_to_ghost(*f)) LOG_INFO("Race: ghost updated, the best lap");
        else if (exact_free_run_) exact_free_run_->best_to_ghost(false);
        return;
    }
    if (!best_run_record_) return;
    ghost_record_ = best_run_record_;
    ghost_time_ = best_run_time_;
    LOG_INFO("Race: ghost updated, the best run %.3f s (%u steps)", ghost_time_, ghost_record_->frames);
}

void RaceScreen::restart(bool built) {
    if (!suspended_) end_suspended_run(); // (a run started over: the one that was suspended is given up)
    take_live_condition(); // the previous live run hands its engine condition on
    replaying_ = false;
    // A live run follows the player's car: a replay that ended on an opponent would otherwise
    // leave that opponent hidden in the in-car view and draw the player's car around the eye.
    replay_focus_ = replay_partner_ = onboard_partner_ = -1;
    run_recorded_ = false;
    end_recorded_ = false;
    retry_locked_ = false; // every run starts with RETRY available (presentation §E3)
    pod_intro_posted_ = false;
    result_latch_.reset(); // a new live run
    latched_rows_.reset();
    run_replay_.reset();
    // A new race: every car back on its start (`built`: build_vehicle has just made it).
    if (app_ && !built) build_vehicle(*app_);
    if (!vehicle_) return; // (it cannot be built: error_)
    const RaceField* f = exact_field();
    const TrackPose p = f ? f->player_grid() : track_->grid_pose(0);
    // The start speed (the title clock's form, the replay's start): a rolling start's 80 km/h (GT endurance), a demo race's
    // speed, a flying start's (time attack, moving licence tests); the race itself places and moves the cars.
    float v0 = 0;
    if (race_mode_ && field_ && rolling_) v0 = 80.0f / 3.6f;
    else if (race_mode_ && field_ && demo_start_kmh_ > 0) v0 = demo_start_kmh_ / 3.6f;
    else if (!race_mode_ && tt_start_.flying()) v0 = tt_start_.initial_kmh / 3.6f;
    seed_vehicle_condition(run_condition_, true);
    reset_run_state();
    start_hud_clocks(0, v0);
    recorder_.begin(courses_[size_t(course_sel_)].label, cars_[size_t(car_sel_)].label,
                    controls_.config().automatic, preset_.paint, p, 1.0 / step_.step(), race_event_,
                    field_ ? field_->labels() : std::vector<std::string>{});
    flight_recorder::record("race", "start %s / %s (%d cars)", courses_[size_t(course_sel_)].label.c_str(),
                            cars_[size_t(car_sel_)].label.c_str(), field_ ? field_->opponents() + 1 : 1);
    recorder_.set_engine_condition(run_condition_);
    if (two_player_ && field_ && field_->has_second()) recorder_.set_second_car(preset_.car2.empty() ? car_.label : preset_.car2);
    recorder_.set_start_speed(v0);
    recorder_.set_paint_seed(paint_seed_);
    recorder_.set_opponent_paints(race_opponent_paints_);
    { // the custom colours among those paints, so the replay keeps them (Replay v14)
        std::shared_ptr<const race::CustomPaints> custom = race::custom_paints();
        std::vector<race::Replay::CustomColor> colors;
        auto note = [&](u8 car, const std::string& label, const std::string& body, int paint) {
            const std::string model = paint_key(db_, label, body); // (a mod car's own list)
            if (const race::CustomPaint* c = custom->at(model, paint)) colors.push_back({car, model, c->colour, c->rgb, u8(c->finish), c->id});
        };
        note(0, car_.label, launch_model_.empty() ? cars_[size_t(car_sel_)].model : launch_model_, preset_.paint);
        for (size_t i = 0; field_ && i < race_opponent_paints_.size() && i < 64 && int(i) < field_->opponents(); ++i)
            note(u8(i + 1), field_->opponent_label(int(i)), field_->opponent_model(int(i)), race_opponent_paints_[i]);
        recorder_.set_custom_colors(std::move(colors));
    }
    begin_license();
}

void RaceScreen::take_live_condition() {
    if (live_condition_ && has_condition_ && vehicle_ && vehicle_->facts())
        run_condition_ = vehicle_->engine_condition();
    live_condition_ = false;
}

// A live run starts with run_condition_ (a mode that carries no condition: a fresh engine
// every run); a replay with the condition its run started with.
void RaceScreen::seed_vehicle_condition(const sim::EngineCondition& c, bool live) {
    if (!vehicle_) return;
    vehicle_->set_engine_condition(c);
    live_condition_ = live;
}

sim::EngineCondition RaceScreen::live_condition() const {
    return live_condition_ && vehicle_ && vehicle_->facts() ? vehicle_->engine_condition() : run_condition_;
}

void RaceScreen::drop_vehicle() {
    take_live_condition();
    if (track_) track_->set_lap_source(nullptr);
    vehicle_ = nullptr;
    field_.reset();
    solo_field_.reset();
    opp_visuals_.clear();
    visible_paints_.clear();
}

// The disc's program data (the program's tables, the release's rules): every race runs on it. False (error_ set) when the
// disc has no program the exact core can decode.
bool RaceScreen::load_program_data(App& app) {
    if (exact_data_) return true;
    if (!app.vfs()) {
        error_ = "No disc loaded";
        return false;
    }
    std::string err;
    exact_data_ = exact_program_data(*app.vfs(), &err);
    if (!exact_data_) {
        error_ = "Races cannot be set up on this disc: " + err;
        LOG_WARN("Race: %s", error_.c_str());
        return false;
    }
    return true;
}

// What every race takes from the screen (the races' and the solo modes' set-ups add the mode, laps and player 2): the
// program data and whose rules, the course, player 1's car and driving settings, a replay's record and the ghost.
ExactFieldOptions RaceScreen::exact_options(App& app) {
    ExactFieldOptions o;
    o.data = exact_data_;
    // The disc's own release's rules for the player's races; the game's demos (the attract demo, the quick menu's and the
    // theater's demonstrations, the licence preview) NTSC-U's on every disc; online races (every client shares one
    // physics, docs/dev/ONLINE.md) NTSC-U's on GT3's discs and a Gran Turismo Concept disc's own (race::online_rules).
    // (The licence menu's box replaying the player's own run, run_preview_, plays that run's record as any replay.)
    if (attract_ || demo_ || (preview_ && !run_preview_) || !theater_demo_.empty()) o.rules = sim::Program::NtscU;
    else if (online_) o.rules = exact_data_ ? race::online_rules(*exact_data_) : std::optional(sim::Program::NtscU);
    o.course_file = course_bytes_;
    o.course = courses_[size_t(course_sel_)].label;
    o.player.car = launch_source_.value_or(ExactCarSource{cars_[size_t(car_sel_)].label});
    o.player.pedal_style = controls_.config().automatic ? 0 : 1;
    o.player.wheel = app.input().wheel_steering(0);
    o.player.asm_on = !aids_options_apply_ || asm_on_;
    o.player.tcs_on = !aids_options_apply_ || tcs_on_;
    o.player.condition = run_condition_;
    o.player.dirt = float(car_dirt_);
    o.player.tires = from_menu_ ? launch_.request.tires : -1;
    // [race] analog_response = linear (default) | original (Settings > Controls > Analog response; ExactHuman).
    o.player.original_response = to_lower(app.config().get("race", "analog_response").value_or("linear")) == "original";
    o.second.original_response = o.player.original_response;
    o.playback = exact_playback();
    if (suspended_) o.suspended_shell = std::make_shared<sim::exact::RaceRecord>(suspended_->record);
    o.ghost = exact_ghost_source();
    o.spark_points = [this, a = &app](const std::string& model) { return car_spark_points(*a, model); };
    // The Analyzer's REPLAY on the exact core: track A's replay as GT3's logger race, track B its ghost car, the pass's tables.
    if (analysis_ && replaying_ && logger_mode_) {
        o.analysis = true, o.analysis_b = analysis_b_, o.logger = true, o.logger_tables = analysis_tables_;
        o.ghost = nullptr, o.free_run = nullptr;
    }
    return o;
}

// The run's race: a race with opponents (or a battle), else a solo run (screen_race_solo.cpp). False with error_ set when
// it cannot be set up from the disc's data.
bool RaceScreen::build_vehicle(App& app) {
    // The car files read for this build, and what its cars shared, are let go with it.
    struct LetGo {
        std::map<std::string, std::shared_ptr<const Bytes>>& files;
        gtm1::SharedBuilds& shared;
        ~LetGo() { files.clear(), shared.clear(); }
    } let_go{read_files_, shared_builds_};
    drop_vehicle();
    if (!load_program_data(app)) {
        kept_opponents_.clear(); // (no race to build them for)
        kept_second_.clear();
        return false;
    }
    if (race_mode_) {
        FieldConfig cfg;
        cfg.event = race_event_;
        cfg.opponents = race_opponents_;
        cfg.opponent_skills = race_opponent_skills_;
        cfg.no_rubber_band =
            race_no_rubber_band_ ||
            game::career_no_rubber_band(launch_.request.mode, launch_.request.expert_catch_up);
        cfg.opponent_tires = race_opponent_tires_;
        cfg.player_slot = race_player_slot_;
        // The event's start (standing / rolling), car count and time limit.
        rolling_ = false;
        time_limit_ = 0;
        const data::Event* ev = db_.event(race_event_);
        if (ev) {
            cfg.start_choice = launch_.request.start_choice;
            if (replaying_ && replay_.exact)
                cfg.start_choice = recorded_start(replay_.exact->start_type, replay_.exact->rules[0]);
            const EventStart es = event_start(*ev, cfg.start_choice);
            music_start_type_ = es.type;
            // Demo races (start type 0 with a speed): every car starts moving, no countdown.
            demo_start_kmh_ = es.type == 0 && es.initial_kmh > 0 ? es.initial_kmh : 0.0f;
            // Ours (Quick race's custom race, a mod event: data::kModEventPrefix): the field as big as the player or the mod
            // made it, up to 32 cars; GT3's races: six at most.
            const bool ours = own_field();
            const int most = ours ? int(sim::exact::kMaxCars) - 1 : 5;
            if (es.cars > 1) cfg.max_opponents = std::min(es.cars - 1, most);
            if (!race_opponent_paints_.empty()) cfg.max_opponents = race_big_field_ ? int(race_opponents_.size()) : most;
            // Ours (Expert mode > Opponents): the chosen count rules, cut by the course's
            // grid — except a championship, which keeps the field it started with: its entrants were drawn once at
            // the championship's start and size the race however the setting reads today.
            const int event_opp = std::max(int(ev->cars_in_race), 1) - 1;
            const int opponents = launch_.request.champ_round > 0
                                      ? int(race_opponents_.size())
                                      : game::career_opponents(event_opp, launch_.request.mode, race_event_,
                                                               launch_.request.expert_opponents);
            if (opponents != event_opp) {
                const int grid = course_field_size(*app.vfs(), ev->course);
                cfg.max_opponents = grid > 0 ? std::min(opponents, grid - 1) : opponents;
            }
            // Ours (Expert mode > Opponents): a chosen count makes the grid ours too —
            // only our own fields may exceed the course's grid table (the places past it made along the course's
            // main line, race/exact_field.cpp); without it the table clamps the race back to GT3's six cars.
            cfg.made_grid = ours || opponents != event_opp;
            if (es.laps == 0 && es.time_limit_s > 0) time_limit_ = es.time_limit_s;
            rolling_ = es.rolling();
            LOG_INFO("Race: event %s start type %d (%s), countdown %.0f s, %d cars, %d laps, time limit %.0f min",
                     race_event_.c_str(), es.type, es.rolling() ? "rolling" : es.flying() ? "flying" : "standing",
                     es.rolling() || demo_start_kmh_ > 0 ? 0.0 : es.countdown, es.cars, es.laps, es.time_limit_s / 60.0);
        }
        // GT mode orders the grid by whole kg per whole power in the language's power unit (lowest on pole, the player last),
        // and so does a custom race set to (GameRequest::grid_by_power; the player on its own place); after a free practice in
        // which the player set a lap, by its best laps (race::practice_grid).
        // (A mod event race may list its own grid: GameRequest::listed_grid.)
        cfg.grid_by_power = from_menu_ && ((launch_.request.mode.rfind("go_", 0) == 0 && !race_listed_grid_) || race_grid_by_power_);
        cfg.grid_hp = app.vfs() && language_units(app.vfs()->language()).power_hp;
        cfg.shuffle_grid = game::career_shuffle_grid(launch_.request.mode, launch_.request.expert_shuffle_grid);
        // Ours (Shuffle grid): one draw per attempt, shared by the attempt's builds — the pre-race entry list shows the
        // draw the START rebuild lines the cars up on (race::FieldConfig::shuffle_seed).
        if (cfg.shuffle_grid) {
            if (!shuffle_grid_seed_) shuffle_grid_seed_ = race::shuffle_grid_seed();
            cfg.shuffle_seed = shuffle_grid_seed_;
        }
        cfg.grid_slots = practice_grid_;
        // A race replay's field as its run had it, wherever it is played (the theater has
        // its own launch and today's settings).
        if (replaying_ && replay_.grid_by_power) cfg.grid_by_power = *replay_.grid_by_power;
        field_grid_by_power_ = cfg.grid_by_power;
        field_made_grid_ = cfg.made_grid;
        const std::string car2 = preset_.car2.empty() ? car_.label : preset_.car2;
        if (two_player_) {
            battle_ = replaying_ && replay_.battle ? *replay_.battle : live_battle(app);
            cfg.battle_catchup = battle_.catchup;
            cfg.handicap_m = battle_.handicap_m;
            cfg.battle_wear = battle_.tyre_damage;
            cfg.opponents.clear();
            cfg.max_opponents = 0; // 2P battle: just the two players
        }
        if (online_) configure_online_field(cfg);
        // The race's laps: the event's (none: 3, or its time limit), the 2P battle's Options laps.
        {
            race_laps_ = race_chosen_laps_ > 0 ? race_chosen_laps_ : ev && ev->laps ? ev->laps : time_limit_ > 0 ? 0 : 3;
            // Ours (Expert mode > Race length): a GT Mode race runs its event's laps
            // multiplied (endurance keeps its own; a time-limited event has no laps to multiply); a replay
            // shows the laps its run recorded (RaceRecord::laps, -1: the event's), never today's setting.
            if (replaying_ && replay_.exact && replay_.exact->laps >= 0 && !replay_.battle)
                race_laps_ = replay_.exact->laps;
            else if (race_chosen_laps_ <= 0 && ev && ev->laps > 0)
                race_laps_ = game::career_race_laps(int(ev->laps), launch_.request.mode, race_event_,
                                                    launch_.request.expert_laps_x);
            if (two_player_ && replaying_ && replay_.battle) race_laps_ = replay_.battle->laps;
            else if (two_player_ && preset_.laps <= 0) race_laps_ = menu::flow::option_laps(&app.config());
            if (two_player_) battle_.laps = race_laps_;
            if (online_) race_laps_ = std::max(1, preset_.laps);
            // Ours: a mod event race's point-to-point section runs once, start to finish (issue 707).
            if (race_section_ && !replaying_) race_laps_ = 1;
        }
        // A replay: the race from its record (no grid, car or event decisions made again).
        ExactFieldOptions o = exact_options(app);
        o.kind = online_       ? sim::exact::Conductor::BattleMP // the i.LINK battle
                 : two_player_ ? sim::exact::Conductor::Battle2P
                               : sim::exact::Conductor::SinglePlayer;
        // The attract demo runs as GT3's does: the race's play kind 2 (RaceBase::vf10 passes it to the conductor's
        // virtual 23 as the race-flow byte; RacePS2Base::vf42(2) from the demo runner 0x100A78), so every car, slot 0 too,
        // is a CPU car (control 2) with the event's overrides varied by grid slot, and no records. So is the pre-race menu's
        // race, with records off as well: no laps or time limit, so it races on (presentation §A8c). The test autopilot:
        // configuration 3, the race's AI drives the players' cars (the pads decoded).
        o.config = attract_ || backdrop_ ? 2 : preset_.autodrive ? 3 : 0;
        o.records_off = backdrop_;
        o.locked = race_preview_; // (the Preview's runner 0x100538, after building the race)
        o.laps = race_laps_;
        o.section = race_section_ && !replaying_;
        o.section_start = race_section_start_, o.section_finish = race_section_finish_;
        // The tire wear multiplier (Expert mode > Tire wear): the same GT Mode scope
        // as the laps above.
        o.wear_x = game::career_wear_x(ev ? int(ev->laps) : 0, launch_.request.mode, race_event_,
                                       launch_.request.expert_wear_x);
        if (two_player_) {
            o.second.car = launch_source2_.value_or(ExactCarSource{car2});
            o.second.pedal_style = manual2_ == 1 ? 1 : 0;
            o.second.wheel = app.input().wheel_steering(1);
            o.second.asm_on = o.player.asm_on, o.second.tcs_on = o.player.tcs_on;
            if (assist2_ >= 0 && aids_options_apply_) o.second.asm_on = assist2_ == 0, o.second.tcs_on = assist2_ <= 1;
        }
        cfg.exact = std::move(o);
        std::string err;
        field_ = RaceField::create(*track_, db_, cfg, &err);
        if (!field_) {
            if (replaying_) {
                LOG_ERROR("Replay: the recorded race cannot be built (%s)", err.c_str());
                const bool other = err.find("recorded with") != std::string::npos; // (another program's or other data)
                toast(other ? "This replay cannot be played: " + err.substr(err.find("recorded with")) + "." : "This replay cannot be played.");
            }
            error_ = (online_ ? "Online race: " : "This race cannot be set up: ") + err;
            LOG_WARN("Race: %s", error_.c_str());
            kept_opponents_.clear(); // (no race to build them for)
            kept_second_.clear();
            return false;
        }
        {
            vehicle_ = &field_->player();
            track_->set_lap_source(exact_lap_source(*field_)); // the exact core times the player's laps itself
            car2_visual_.reset();
            camera2_car_.reset();
            // Player 2's car as the battle has it (a garage car: its own model and bought wheels).
            const int paint2 = battle_.paint2;
            const std::string& model2 = battle_.model2;
            const std::string& wheel2 = battle_.wheel2;
            if (field_->has_second() &&
                (car2 != car_.label || paint2 != preset_.paint || !model2.empty() || !wheel2.empty())) {
                if (const data::Car* c2 = db_.car(car2)) {
                    std::string m2 = model2.empty() ? db_.model_of(*c2) : model2;
                    const std::shared_ptr<const Bytes> f2 = read_car(app, m2);
                    WheelSpec ws2;
                    if (auto w = wheel_spec_for_car(db_, car2)) ws2 = *w;
                    CarBodyMod bm2 = body_mod_for_car(db_, car2, paint2, car_scene());
                    if (!wheel2.empty()) bm2.fit_wheel(wheel2);
                    const std::shared_ptr<const Bytes> w2 = bm2.wheel.empty() ? nullptr : read_once(app, "wheel/" + bm2.wheel);
                    read_rear_rims(app, bm2);
                    read_turning_rims(app, bm2);
                    // The last build's model, when it was of the same car, paint and wheels (as the opponents').
                    const auto custom = race::custom_paints();
                    const auto pack = texture_pack::current_pack();
                    const race::KeptModels<CarVisual>::Key key{
                        car2 + "/" + m2 + "/" + bm2.wheel + (bm2.own_rear_wheel() ? "/rear:" + bm2.wheel_rear : ""), paint2};
                    car2_visual_ = kept_second_.take(custom, pack, {key})[key];
                    if (car2_visual_) {
                        car2_visual_->reset_looks();
                    } else if (f2 && !f2->empty()) {
                        const ShowroomFiles sh2 = read_showroom(app, m2, w2 ? bm2.wheel : "");
                        car2_visual_ = std::make_shared<CarVisual>(*app.gpu(), *f2, m2, ws2, paint2,
                                                                   w2 ? ByteSpan(*w2) : ByteSpan{}, bm2,
                                                                   sh2.car_span(), sh2.wheel_span(), sh2.stand_in, sh2.tyre,
                                                                   race::CarBuild{&shared_builds_, false,
                                                                                  app.generate_mod_lods() &&
                                                                                      car_detail_ != render::CarDetail::Full, per_pixel_reflections_});
                        if (brake_parts_) car2_visual_->set_brake_parts(*brake_parts_);
                    }
                    if (car2_visual_) kept_second_.keep({{key, car2_visual_}}, custom, pack);
                }
            }
            field_->set_laps(race_laps_);
            race_opponents_ = field_->labels();
            load_opponent_cars(app, *field_);
            load_player_engines(app);
            return true;
        }
    }
    // The solo modes (screen_race_solo.cpp).
    if (!build_exact_solo(app)) return false;
    load_player_engines(app);
    return true;
}

// The players' engine sounds as their race cars are fitted (issue 541: a bought muffler or turbo kit picks its own exhaust
// bank, as GT3's race entries do): each car's facts from the built field, else the database car's own parts (car_). Banks
// already loaded for the same sound are kept unless `force`.
void RaceScreen::load_player_engines(App& app, bool force) {
    using Pick = EnginePick;
    const RaceField* f = exact_field();
    auto pick = [&](const std::optional<CarFacts>& facts, const std::string& label) {
        Pick p{car_.sound_id, car_.sound_variant, car_.sound_dir, label};
        if (facts && facts->sound_id) p.id = facts->sound_id, p.variant = facts->sound_variant, p.dir = facts->sound_dir;
        else if (label != car_.label)
            if (const data::Car* c = db_.car(label)) {
                const data::CarDatabase::EngineSound es = db_.engine_sound(*c);
                p.id = es.id, p.variant = es.variant, p.dir = es.dir;
            }
        return p;
    };
    auto load = [&](EngineSound& e, MotorBanks& motor, const Pick& p, std::string* err) {
        e.stop(app.audio().voices());
        if (p.id && !e.load(*app.vfs(), p.id, p.variant, err, p.dir, &engine_banks_) && err)
            LOG_WARN("Race: engine sound %u/%u: %s", p.id, p.variant, err->c_str());
        if (const data::ModCar* mc = db_.mod_car(p.label); mc && mc->electric) {
            motor = make_motor_banks({mc->whine_order, mc->whine_level, mc->inverter_level});
            e.set_banks(motor.whine, motor.inverter);
            e.bind_gains(*app.vfs());
            if (err) LOG_INFO("Race: %s is electric: synthesised motor sound", p.label.c_str());
        } else {
            motor = {};
        }
    };
    const Pick p1 = pick(vehicle_ ? vehicle_->facts() : std::nullopt, car_.label);
    if (force || p1 != engine_pick_[0]) {
        std::string err;
        load(engine_, motor_, p1, &err);
        engine_pick_[0] = p1;
        if (engine_.loaded())
            LOG_INFO("Race: engine sound %05u variant %u (%s)", p1.id, p1.variant, EngineSound::variant_dir(p1.variant).c_str());
    }
    if (!two_player_) {
        engine2_.stop(app.audio().voices());
        engine_pick_[1] = {};
        return;
    }
    const Pick p2 = pick(f && f->has_second() ? f->second_facts() : std::nullopt, preset_.car2.empty() ? car_.label : preset_.car2);
    if (force || p2 != engine_pick_[1]) {
        load(engine2_, motor2_, p2, nullptr);
        engine_pick_[1] = p2;
    }
}

// The player's car as drawn: `model` in its paint (preset_.paint), with GT mode's bought wheel or a mod car's own body and
// rim.
void RaceScreen::build_player_visual(App& app, const std::string& model, ByteSpan car_file) {
    // GT mode: the garage car's bought wheels.
    std::shared_ptr<const Bytes> wheel_file;
    std::string wheel_label;
    if ((from_menu_ || online_) && !launch_.request.car_wheel.empty())
        wheel_file = read_once(app, "wheel/" + launch_.request.car_wheel), wheel_label = launch_.request.car_wheel;
    CarBodyMod body_mod = body_mod_for_car(db_, car_.label, preset_.paint, car_scene());
    if (wheel_file) body_mod.fit_wheel(wheel_label); // (on all four)
    if (!wheel_file && !body_mod.wheel.empty())
        wheel_file = read_once(app, "wheel/" + body_mod.wheel), wheel_label = body_mod.wheel;
    read_rear_rims(app, body_mod);
    read_turning_rims(app, body_mod);
    const ShowroomFiles showroom = read_showroom(app, model, wheel_file ? wheel_label : "");
    car_visual_ = std::make_unique<CarVisual>(*app.gpu(), car_file, model, car_.wheels, preset_.paint,
                                              wheel_file ? ByteSpan(*wheel_file) : ByteSpan{}, body_mod,
                                              showroom.car_span(), showroom.wheel_span(), showroom.stand_in, showroom.tyre,
                                              race::CarBuild{&shared_builds_, true,
                                                             app.generate_mod_lods() && car_detail_ != render::CarDetail::Full, per_pixel_reflections_});
    if (brake_parts_) car_visual_->set_brake_parts(*brake_parts_);
    camera_car_.reset();
    camera2_car_.reset();
    // The driver's side ([vr] seat_side = car): the seat the body's own driver sits in, else the
    // side of the maker's country; a mod car's own word first (CarDatabase::driver_side).
    const DriverSeat& seat = car_visual_->driver_seat();
    const data::DriverSide body = seat.side < 0 ? data::DriverSide::Left : seat.side > 0 ? data::DriverSide::Right
                                                                                          : data::DriverSide::Unknown;
    const data::Car* driven = db_.car(car_.label);
    const data::DriverSide side = driven ? db_.driver_side(*driven, body) : body;
    driver_side_ = side == data::DriverSide::Left ? -1 : side == data::DriverSide::Right ? 1 : 0;
    LOG_INFO("Race: %s%s%s, its driver %s (the body: left %.2f, right %.2f m2%s)", car_.label.c_str(),
             wheel_file ? " on wheels " : "", wheel_file ? wheel_label.c_str() : "",
             driver_side_ < 0 ? "on the left" : driver_side_ > 0 ? "on the right" : "in the middle (nothing says)", double(seat.left),
             double(seat.right), seat.side ? "" : ", no side");
}

void RaceScreen::bind_camera_car(CameraRig& cam, std::optional<const CarVisual*>& bound, const CarVisual* v) {
    if (bound && *bound == v) return;
    bound = v;
    cam.set_hood_profile(v ? v->hood_profile() : HoodCameraProfile{});
    if (v) cam.set_car_mounts(v->mounts()); // the driver's eye and the chase point of that car (issue 249)
}

// The opponents' cars as drawn and heard (a race's field, a free practice's): their paints (the event's entry ids, else the
// game's draw), models and engine notes.
void RaceScreen::load_opponent_cars(App& app, const RaceField& f) {
    opp_visuals_.clear();
    camera_car_.reset();
    // Paint colours: player first, then the opponents (event entry ids or the game's draw). The attract demo's race has no
    // player car: its slot-0 car is drawn like the others when its entry gives no paint. A mod car's own paints are listed
    // under its paint_key (issue 413: its model is not in the disc's list, so it was always paint 0).
    std::vector<PaintEntry> entries;
    std::string player_model = launch_model_.empty() ? cars_[size_t(car_sel_)].model : launch_model_;
    // A custom colour (race/custom_paints.h) enters the draw as its finish paint, so the others keep away from it, and
    // comes back after it.
    std::shared_ptr<const race::CustomPaints> custom = race::custom_paints();
    std::vector<int> custom_paint; // entry -> its custom colour's paint index, -1 = none
    auto paint_id = [&](const std::string& key, int paint) {
        const race::CustomPaint* c = custom->at(key, paint);
        custom_paint.back() = c ? paint : -1;
        return colors_.id_at(key, c ? c->finish : paint);
    };
    const std::string player_key = paint_key(db_, car_.label, player_model);
    custom_paint.push_back(-1);
    entries.push_back({player_key, draw_player_paint_ ? 0xFFFFFFFFu : paint_id(player_key, preset_.paint)});
    const data::Event* pev = db_.event(race_event_);
    for (int i = 0; i < f.opponents(); ++i) {
        PaintEntry e{paint_key(db_, f.opponent_label(i), f.opponent_model(i))};
        custom_paint.push_back(-1);
        if (pev && race_opponents_ == pev->entries) // the event's own field: slot i is pool entry i
            e.id = race::pool_color_id(*pev, i);
        if (size_t(i) < race_opponent_color_ids_.size()) e.id = race_opponent_color_ids_[size_t(i)];
        if (online_ && size_t(i) < net_.paint.size()) // the colour that player chose
            e.id = paint_id(e.model, net_.paint[size_t(i)]);
        if (size_t(i) < race_opponent_paints_.size() && race_opponent_paints_[size_t(i)] >= 0) // the colour the grid gives it
            e.id = paint_id(e.model, race_opponent_paints_[size_t(i)]);
        entries.push_back(e);
    }
    // The race module's generator, as left by the opponent draw; a replay re-runs
    // the draw from the state its race had. The race's other runs keep the paints drawn for it.
    std::vector<int> paints;
    bool cold_paint_draw = false;
    bool restored_paint_draw = false;
    if (suspended_ && !replaying_ && !online_) {
        if (restored_visible_paints_ && restored_visible_paints_->size() == entries.size()) {
            paints = *restored_visible_paints_;
            restored_paint_draw = true;
        } else {
            std::vector<std::string> keys;
            const sim::exact::RaceRecord& rec = suspended_->record;
            const size_t player_entry = rec.entries.empty() ? 0 : std::min<size_t>(suspended_->context.player_entry_index, rec.entries.size() - 1);
            keys.push_back(!rec.entries.empty() ? db_.label(rec.entries[player_entry].eq.car) + "#player" : "player");
            for (size_t i = 0; i < rec.entries.size() && keys.size() < entries.size(); ++i) {
                if (i == player_entry) continue;
                const sim::exact::StartEntry& se = rec.entries[i];
                keys.push_back(db_.label(se.eq.car) + "#entry" + std::to_string(i) + "#grid" + std::to_string(se.grid_slot));
            }
            while (keys.size() < entries.size()) keys.push_back("opponent" + std::to_string(keys.size()));
            paints = race::assign_paints_deterministic(colors_, entries, keys);
            cold_paint_draw = true;
        }
        drawn_paint_entries_ = entries, drawn_paints_ = paints, drawn_paint_seed_ = paint_seed_;
    }
    const bool paint_preassigned = cold_paint_draw || restored_paint_draw;
    const bool kept = !paint_preassigned && !paint_seed_override_ && entries == drawn_paint_entries_;
    if (kept) {
        paints = drawn_paints_;
        paint_seed_ = drawn_paint_seed_;
    } else if (!paint_preassigned) {
        GameRandom replay_rng{paint_seed_override_.value_or(GameRandom::kBootSeed)};
        GameRandom& rng = paint_seed_override_ ? replay_rng : race_info_random();
        paint_seed_ = rng.x;
        paints = assign_paints(colors_, entries, rng);
        if (!paint_seed_override_) drawn_paint_entries_ = entries, drawn_paints_ = paints, drawn_paint_seed_ = paint_seed_;
    }
    if (!restored_paint_draw)
        for (size_t i = 0; i < paints.size() && i < custom_paint.size(); ++i)
            if (custom_paint[i] >= 0) paints[i] = custom_paint[i];
    {
        std::string list;
        for (size_t i = 1; i < paints.size(); ++i) list += (i > 1 ? " " : "") + std::to_string(paints[i]);
        const char* provenance = restored_paint_draw  ? "restored checkpoint paints"
                                 : cold_paint_draw     ? "deterministic cold-resume fallback"
                                 : kept                ? "kept for this race"
                                 : paint_seed_override_ ? "the replay's draw"
                                                        : "drawn";
        LOG_INFO("Race: opponent paints %s (%s)", list.c_str(), provenance);
    }
    paint_seed_override_.reset();
    if (draw_player_paint_) {
        LOG_INFO("Race: the demo's own car %s in paint %d", player_model.c_str(), paints[0]);
        if (paints[0] >= 0 && paints[0] != preset_.paint) {
            preset_.paint = paints[0];
            car_visual_.reset(); // (a run before drew another)
        }
        if (!car_visual_)
            if (const std::shared_ptr<const Bytes> cf = read_car(app, player_model); cf && !cf->empty())
                build_player_visual(app, player_model, *cf);
    }
    visible_paints_ = paints;
    if (!visible_paints_.empty()) visible_paints_[0] = preset_.paint;
    // Each opponent's model and paint, its mod body and the key its model is shared and kept by.
    struct Opponent {
        std::string model;
        int paint = 0;
        CarBodyMod bm;
        std::string mod_car; // a mod car's label: its own tyre sizes and track place the wheels
        race::KeptModels<CarVisual>::Key key;
    };
    std::vector<Opponent> opponents;
    std::set<race::KeptModels<CarVisual>::Key> keys;
    for (int i = 0; i < f.opponents(); ++i) {
        Opponent& o = opponents.emplace_back();
        o.model = f.opponent_model(i);
        o.paint = std::max(0, paints[size_t(i) + 1]);
        if (online_ && size_t(i) < net_.paint.size())
            LOG_INFO("Online: %s's %s in paint %d (chosen %d)", net_.names[size_t(i)].c_str(), o.model.c_str(),
                     o.paint, net_.paint[size_t(i)]);
        // A mod car's own body (glTF, or the stretched donor shell) and rim, as the player's
        // car gets them; disc cars have none.
        std::string l = f.opponent_label(i), base = db_.car(l) ? l : "";
        if (base.empty())
            if (const data::CarVariant* cv = db_.variant(l)) base = cv->car;
        if (db_.mod_car(base)) o.bm = body_mod_for_car(db_, base, o.paint, car_scene()), o.mod_car = base;
        // Online: another player's garage car on its fitted wheels (a mod wheel's when installed here; else its own). The
        // fitted wheel is the garage's (OnlineCar::wheel, never a mod car's own), so it goes on all four, as its owner sees
        // it, even when it is the car's own front rim.
        if (online_ && size_t(i) < net_.wheel.size() && !net_.wheel[size_t(i)].empty()) {
            const bool here = app.vfs()->exists("wheel/" + net_.wheel[size_t(i)]);
            if (here) o.bm.fit_wheel(net_.wheel[size_t(i)]);
            LOG_INFO("Online: %s's car on wheels %s%s", net_.names[size_t(i)].c_str(), net_.wheel[size_t(i)].c_str(),
                     here ? "" : " (not here: its own)");
        }
        read_rear_rims(app, o.bm);
        read_turning_rims(app, o.bm);
        o.key = {(o.mod_car.empty() ? o.model : base) + (o.bm.wheel.empty() ? "" : "/" + o.bm.wheel) +
                     (o.bm.own_rear_wheel() ? "/rear:" + o.bm.wheel_rear : ""),
                 o.paint};
        keys.insert(o.key);
    }
    // The last build's models this field draws again (the others let go before any is built), each starting its looks
    // afresh, as a new model would.
    const auto pack = texture_pack::current_pack();
    std::map<std::pair<std::string, int>, std::shared_ptr<CarVisual>> by_model = kept_opponents_.take(custom, pack, keys);
    for (const auto& [key, v] : by_model)
        if (v) v->reset_looks();
    // The models not kept are built on as many threads as there are cores (0, not known: one), at most five, a group of
    // that many at a time: each group's uploads, left for this thread (render::DeferredUploads), run before the next
    // starts, so only a group's textures wait for them. The disc is read by one builder at a time (a mod's files come
    // from its archive).
    const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 5u);
    std::vector<const Opponent*> todo;
    std::set<race::KeptModels<CarVisual>::Key> queued;
    for (const Opponent& o : opponents)
        if (!by_model[o.key] && queued.insert(o.key).second) todo.push_back(&o);
    std::vector<std::shared_ptr<CarVisual>> built(todo.size());
    std::vector<render::DeferredUploads> uploads(todo.size());
    std::mutex disc;
    std::exception_ptr failed; // (a car or wheel file that cannot be read fails the race's start)
    const auto in_turn = [&disc](std::function<std::optional<Bytes>()> read) -> std::function<std::optional<Bytes>()> {
        if (!read) return read;
        return [&disc, read = std::move(read)] {
            std::lock_guard lock(disc);
            return read();
        };
    };
    auto build = [&](size_t k) {
        const Opponent& o = *todo[k];
        render::DeferredUploads::Scope scope(uploads[k]);
        std::shared_ptr<const Bytes> f, wf;
        try {
            std::lock_guard lock(disc);
            f = read_car(app, o.model);
            if (!o.bm.wheel.empty()) wf = read_once(app, "wheel/" + o.bm.wheel);
        } catch (...) {
            std::lock_guard lock(disc);
            failed = std::current_exception();
            return;
        }
        if (!f || f->empty()) return;
        try {
            WheelSpec ws;
            // (A mod car shares its donor's model: the model's disc car has the donor's tyres and track.)
            if (auto w = o.mod_car.empty() ? wheel_spec_from_database(db_, o.model) : wheel_spec_for_car(db_, o.mod_car))
                ws = *w;
            std::unique_lock lock(disc);
            const ShowroomFiles sh = read_showroom(app, o.model, wf ? o.bm.wheel : "");
            lock.unlock();
            built[k] = std::make_shared<CarVisual>(*app.gpu(), *f, o.model, ws, o.paint, wf ? ByteSpan(*wf) : ByteSpan{},
                                                   o.bm, sh.car_span(), sh.wheel_span(), in_turn(sh.stand_in),
                                                   in_turn(sh.tyre),
                                                   race::CarBuild{&shared_builds_, false,
                                                                  app.generate_mod_lods() &&
                                                                      car_detail_ != render::CarDetail::Full, per_pixel_reflections_});
        } catch (const std::exception& e) {
            LOG_WARN("Race: opponent model %s: %s", o.model.c_str(), e.what());
        } catch (...) { // (parallel_for's work must not throw)
            LOG_WARN("Race: opponent model %s: unknown error", o.model.c_str());
        }
    };
    for (size_t first = 0; first < todo.size(); first += threads) {
        const size_t n = std::min<size_t>(threads, todo.size() - first);
        parallel_for(n, threads, [&](size_t k) { build(first + k); });
        if (failed) std::rethrow_exception(failed);
        for (size_t k = first; k < first + n; ++k) {
            if (!built[k]) continue;
            try {
                uploads[k].run();
                std::shared_ptr<CarVisual>& v = by_model[todo[k]->key] = std::move(built[k]);
                if (brake_parts_) v->set_brake_parts(*brake_parts_);
            } catch (const std::exception& e) {
                LOG_WARN("Race: opponent model %s: %s", todo[k]->model.c_str(), e.what());
            }
        }
    }
    for (const Opponent& o : opponents) opp_visuals_.push_back(by_model[o.key]);
    kept_opponents_.keep(std::move(by_model), custom, pack);
    // Engine notes of the opponents (the sound bank their fitted parts pick) and their extra sounds.
    std::vector<OpponentEngines::Car> sounds;
    for (OpponentSound& o : opp_sound_) o.extra.stop(app.audio().voices());
    opp_sound_.clear();
    for (int i = 0; i < f.opponents(); ++i) {
        const std::string& l = f.opponent_label(i);
        std::string car = db_.car(l) ? l : "";
        if (car.empty())
            if (const data::CarVariant* v = db_.variant(l)) car = v->car;
        if (car.empty())
            for (const data::CarVariant& v : db_.arcade_cars())
                if (v.label == l) car = v.car;
        OpponentSound& o = opp_sound_.emplace_back();
        o.facts = f.opponent_facts(i).value_or(CarFacts{});
        o.car = car_sound_facts(l);
        OpponentEngines::Car c;
        c.cd = o.car.cd;
        if (o.facts.sound_id) { // as its race entry is fitted (an event car's racing muffler: issue 541)
            c.sound_id = o.facts.sound_id, c.variant = o.facts.sound_variant, c.sound_dir = o.facts.sound_dir;
        } else if (const data::Car* dc = db_.car(car)) {
            data::CarDatabase::EngineSound es = db_.engine_sound(*dc);
            c.sound_id = es.id, c.variant = es.variant, c.sound_dir = es.dir;
        }
        sounds.push_back(c);
    }
    opp_engines_.stop(app.audio().voices());
    opp_engines_.load(*app.vfs(), sounds, &engine_banks_);
}

// A 2P battle as launched: the Options menu's catch-up, handicap and tyre damage (not on dirt), player 2's model and wheels;
// the laps are set with the field (player 2's car and its Options ASM / TCS are ExactFieldOptions::second's).
ReplayBattle RaceScreen::live_battle(App& app) const {
    ReplayBattle b;
    const IniDocument* cfg = &app.config();
    const std::string boost = menu::flow::option_value(cfg, "split_boost");
    b.catchup = boost == "low" ? 1 : boost == "high" ? 2 : 0;
    b.handicap_m = float(menu::flow::option_handicap(cfg));
    b.tyre_damage = menu::flow::option_on(cfg, "split_tire_damage") && !dirt_course();
    if (car2_paint_ >= 0) b.paint2 = car2_paint_;
    if (from_menu_) b.model2 = launch_.request.car2_model, b.wheel2 = launch_.request.car2_wheel;
    return b;
}

void RaceScreen::reset_run_state() {
    reset_overlays_ = true;
    overlay_sounds_.clear();
    overlay_entries_.clear();
    overlay_manual_ = overlay_follow_ = false;
    script_time_ = 0;
    demo_drive_tick_ = 0;
    photo_history_.clear(); // (photo mode's past: this run's ticks only)
    prev_ = vehicle_->state();
    render_state_ = prev_;
    race_time_ = 0;
    machine_time_ = -1, top_speed_kmh_ = 0, hud_top_kmh_ = 0;
    if (machine_) machine_->reset();
    tt_failed_ = false;
    pod_dq_t_ = {-1.0, -1.0};
    tt_hold_ = solo_field_ ? std::max(0.0, -solo_field_->race_time()) : 0; // (the race holds the car itself)
    // The course's animations restart with every run; the start-signal lights follow the
    // countdown (none for rolling and flying starts).
    restart_course_animations(float(field_ ? std::max(0.0, -field_->race_time()) : tt_hold_));
    vu0_random().init(Vu0Random::kRunSeed); // (as the game's run start: the cars' flap pendulums draw from it)
    // Lap 1 (presentation §B9): a race times it from GO for every car
    // (the HUD's lap time runs from GO), a standing licence test too (shown once past the line),
    // a machine test too (its clock runs from GO, presentation §B7);
    // time trials, free runs and flying tests from the first line crossing.
    const bool standing_licence = !license_event_.empty() && !tt_start_.flying();
    const bool machine = machine_.has_value();
    track_->lap_set_lap1_from_go(field_ || standing_licence || machine, field_ != nullptr || machine);
    track_->lap_reset(0);
    track_->lap_update(vehicle_->state().position, 0);
    controls_.reset();
    shifter_.reset();
    rumble_.reset();
    step_.reset();
    camera_.snap(vehicle_->state());
    paused_ = false;
    scrubber_.reset();
    keyframes_.reset(race::KeyframeStore<ReplayKeyframe>::kDefaultStride, std::numeric_limits<size_t>::max(), keyframe_limit_.bytes,
                     kReplayNearBytes);
    dropped_keyframes_.clear();
    scrub_muted_ = seeking_ = false;
    if (!replaying_) best_lap_in_run_ = false;
    lap_ticks_ = 0;
    lap_begin_tick_ = 0;
    was_started_ = track_->lap_started();
    flying_runup_ = flying_runup();
    flying_go_t_ = -1;
    license_clock_start_ = 0;
    run_session_record_ = false;
    finished_ = false;
    finish_position_ = 0;
    lap_times_.clear();
    odometer_m_ = 0;
    opp_trip_m_.clear();
    opp_top_kmh_.clear();
    smoke_.clear();
    vol_spray_.clear();
    weather_t_ = weather_heard_t_ = 0;
    prev_body_frame_.clear();
    // The heat haze lenses as the original's race set-up leaves them (every run, replay and
    // demonstration; presentation §L6).
    haze_.setup(sun_.params());
    pylons_.reset(track_->query()); // every run (and retry) starts with the cones in place
    pylon_hit_ = false;
    exit_transition_ = -1;
    brake_lamps_.clear();
    lamp_index_.clear();
    finish_wait_ = 0;
    finish_menu_shown_ = false;
    all_done_at_ = -1;
    result_panel_.reset(championship() && !replaying_);
    exit_finished_ = false, overlay_delay_ = race::kRecordOverlayDelay;
    p1_won_ = p2_won_ = false;
    finish_record_rank_ = -1;
    quick_ = false;
    finished2_ = false;
    finish_position2_ = 0;
    controls2_.reset();
    shifter2_.reset();
    if (manual2_ >= 0) controls2_.config().automatic = manual2_ == 0;
    rumble2_.reset();
    if (field_ && field_->has_second()) {
        render_state2_ = field_->second_state();
        camera2_.snap(render_state2_);
    }
    reset_lap_events();
}

std::shared_ptr<const Bytes> RaceScreen::read_once(App& app, const std::string& path) const {
    const auto [it, fresh] = read_files_.try_emplace(path);
    if (fresh)
        if (std::optional<Bytes> f = app.vfs()->read(path)) it->second = std::make_shared<const Bytes>(std::move(*f));
    return it->second;
}

std::shared_ptr<const Bytes> RaceScreen::read_car(App& app, const std::string& model) const {
    if (car_folder_ != "cars/day/")
        if (std::shared_ptr<const Bytes> f = read_once(app, car_folder_ + model); f && !f->empty()) return f;
    return read_once(app, "cars/day/" + model);
}

RaceScreen::ShowroomFiles RaceScreen::read_showroom(App& app, const std::string& model, const std::string& wheel) const {
    ShowroomFiles s;
    // (The menus' rim and tyre: asked for only when a build needs them, as a copy of their own.)
    const auto read = [this, &app](const std::string& p) {
        const std::shared_ptr<const Bytes> f = read_once(app, p);
        return f ? std::optional<Bytes>(*f) : std::nullopt;
    };
    s.stand_in = [read, model, wheel] { return menu_rim(read, model, wheel); };
    // The menus' tyre (each LOD may ask: read once).
    s.tyre = [read, model, tyre = std::make_shared<std::optional<std::optional<Bytes>>>()] {
        if (!*tyre) *tyre = menu_tyre(read, model);
        return **tyre;
    };
    if (!showroom_wheels_) return s;
    s.car = read_once(app, "menu/cars/" + model);
    if (s.car && !wheel.empty()) s.wheel = read_once(app, "menu/wheel/" + wheel);
    return s;
}

void RaceScreen::read_rear_rims(App& app, CarBodyMod& bm) const {
    bm.rear_rim.reset(), bm.rear_menu_rim.reset();
    if (!bm.own_rear_wheel() || bm.wheel_rear.empty()) return;
    bm.rear_rim = read_once(app, "wheel/" + bm.wheel_rear);
    if (showroom_wheels_) bm.rear_menu_rim = read_once(app, "menu/wheel/" + bm.wheel_rear);
}

void RaceScreen::read_turning_rims(App& app, CarBodyMod& bm) const {
    for (size_t a = 0; a < 2; ++a) {
        bm.rim_blur[a].reset();
        const std::string& label = a ? bm.wheel_rear : bm.wheel;
        if (label.empty()) continue;
        for (const ModWheelDef& d : app.vfs()->mod_wheels())
            if (d.label == label && d.error.empty() && !d.race_blur.empty()) {
                const auto [it, fresh] = read_files_.try_emplace("host:" + d.race_blur); // (read once, as read_once)
                if (fresh) {
                    if (std::optional<Bytes> f = read_host_file(d.race_blur)) it->second = std::make_shared<const Bytes>(std::move(*f));
                    else LOG_WARN("Race: wheel %s: cannot read its turning rim %s", label.c_str(), d.race_blur.c_str());
                }
                bm.rim_blur[a] = it->second;
            }
    }
}

std::vector<sim::exact::SparkPoint> RaceScreen::car_spark_points(App& app, const std::string& model) const {
    const auto [it, made] = spark_points_.try_emplace(car_folder_ + model);
    if (!made) return it->second;
    const std::shared_ptr<const Bytes> f = read_car(app, model);
    if (!f || !CarFile::is_car(*f)) return {};
    for (const std::array<u32, 3>& p : gt3r::car_spark_points(CarFile::parse(*f).info))
        it->second.push_back({sim::exact::F::raw(p[0]), sim::exact::F::raw(p[1]), sim::exact::F::raw(p[2])});
    return it->second;
}

} // namespace gt3r::race_screen
