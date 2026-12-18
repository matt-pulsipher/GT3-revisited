// How a race is asked for: the GT3R_RACE debug preset (read_preset), course lookup,
// and turning a menu request (resolve_launch) or an online lobby launch (resolve_online)
// into the course, car, event and options the run is built from.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "game/data/mod_event_def.h"
#include "game/gt_mode.h"
#include "game/language_rules.h"
#include "race/pool_draw.h"
#include "race/suspend_paint.h"

namespace gt3r::race_screen {

DebugPreset read_preset() {
    DebugPreset p;
    const char* env = SDL_getenv("GT3R_RACE");
    if (!env) return p;
    p.have = true;
    std::string s = env;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find(',', pos);
        if (end == std::string::npos) end = s.size();
        std::string kv = s.substr(pos, end - pos);
        pos = end + 1;
        size_t eq = kv.find('=');
        if (eq == std::string::npos) continue;
        std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
        if (k == "course") p.course = v;
        else if (k == "car") p.car = v;
        else if (k == "cam") p.cam = std::atoi(v.c_str());
        else if (k == "auto") p.autodrive = v != "0";
        else if (k == "mt") p.manual = v != "0";
        else if (k == "warp") p.warp = std::atof(v.c_str());
        else if (k == "retry") p.retry = std::atof(v.c_str());
        else if (k == "quit") p.quit = std::atof(v.c_str());
        else if (k == "leave") p.leave = std::atof(v.c_str());
        else if (k == "place") p.place = std::atoi(v.c_str());
        else if (k == "demo_drive") p.demo_drive = v != "0";
        else if (k == "line") p.line_pace = float(std::atof(v.c_str()));
        else if (k == "paint") p.paint = std::atoi(v.c_str());
        else if (k == "hud") p.hud = v != "0";
        else if (k == "perf") p.perf = v != "0";
        else if (k == "gpusync") p.gpusync = v != "0";
        else if (k == "sheen") p.sheen = v != "0";
        else if (k == "pause") p.pause = v != "0";
        else if (k == "prerace") p.prerace = v != "0";
        else if (k == "gtq") p.gt_result = v != "0";
        else if (k == "pause_sel") p.pause = true, p.pause_sel = std::atoi(v.c_str());
        else if (k == "watch") p.watch = v != "0";
        else if (k == "rwarp") p.rwarp = std::atof(v.c_str());
        else if (k == "save") p.save = v != "0";
        else if (k == "ghost") p.ghost = v != "0";
        else if (k == "music") p.music = v != "0";
        else if (k == "replay") p.replay = v;
        else if (k == "scrub") p.scrub = v;
        else if (k == "export") p.export_video = v != "0";
        else if (k == "event") p.event = v;
        else if (k == "p2") p.two_player = v != "0";
        else if (k == "quick") p.quick = v != "0";
        else if (k == "laps") p.laps = std::atoi(v.c_str());
        else if (k == "exit_laps") p.exit_laps = std::atoi(v.c_str());
        else if (k == "pause_at") p.pause_at = std::atof(v.c_str());
        else if (k == "skip_at") p.skip_at = std::atof(v.c_str());
        else if (k == "pod_prompt") p.pod_prompt = std::atoi(v.c_str());
        else if (k == "pod_stops") p.pod_stops = std::atoi(v.c_str());
        else if (k == "pod_stops2") p.pod_stops2 = std::atoi(v.c_str());
        else if (k == "split") p.split = v;
        else if (k == "car2") p.car2 = v;
        else if (k == "qm") p.qm = v;
        else if (k == "ropts") p.pause = true, p.ropts = std::atoi(v.c_str());
        else if (k == "rmode") p.rmode = std::atoi(v.c_str());
        else if (k == "rtarget") p.rtarget = std::atoi(v.c_str());
        else if (k == "hudmode") p.hud_mode = std::atoi(v.c_str());
        else if (k == "ritems") p.ritems = std::atoi(v.c_str());
        else if (k == "rcam") p.rcam = std::atoi(v.c_str());
        else if (k == "lcursor") p.lcursor = float(std::atof(v.c_str()));
        else if (k == "demo") p.demo = v != "0";
        else if (k == "prize") p.prize = std::atoi(v.c_str());
        else if (k == "script") p.script = v;
        else if (k == "tt_event") p.tt_event = v;
        else if (k == "oyaw") p.oyaw = float(std::atof(v.c_str()));
        else if (k == "opitch") p.opitch = float(std::atof(v.c_str()));
        else if (k == "odist") p.odist = float(std::atof(v.c_str()));
        else if (k == "section") p.section = v != "0";
    }
    return p;
}

std::string course_path(const Vfs& vfs, const std::string& label) { return course_file_path(vfs, label); }

// Online: our car from its descriptor (a garage car runs with its parts and settings, an
// arcade car with its own parts and arcade tyres for the course).
void RaceScreen::resolve_online() {
    std::optional<game::OnlineCar> oc = game::decode_online_car(net_.car_info);
    if (!oc) return;
    preset_.car = oc->car;
    preset_.paint = game::online_car_local_paint(db_, *oc); // (a custom colour: its index here)
    // The exact core's car: its parts and settings, its arcade tyres, its engine condition.
    launch_source_ = exact_online_source(db_, *oc, preset_.course, &run_condition_);
    start_condition_ = run_condition_;
    using K = game::OnlineCar::Kind;
    if (oc->kind == K::Arcade) LOG_INFO("Online: arcade car %s, tyre stage %d", oc->arcade.c_str(), launch_source_->tire_stage);
    if (oc->kind == K::Garage) { // its bought wheels and gearbox (the model, the gearbox whine)
        launch_.request.car_wheel = oc->wheel;
        launch_.request.racing_gearbox = game::online_car_racing_gearbox(db_, *oc);
    }
}


// A cold resume is not a menu launch reconstructed from a race code. The validated canonical checkpoint decides the
// course, player entry, field and mode; this fills only the screen/asset/presentation facts those bytes do not hold.
void RaceScreen::resolve_suspended_launch() {
    const race::suspend::RestoredCheckpoint& box = *suspended_;
    const sim::exact::RaceRecord& rec = box.record;
    const race::suspend::xs::Context& ctx = box.context;
    const race::suspend::xs::LaunchMetadata* glch = box.launch ? &*box.launch : nullptr;
    if (glch) {
        practice_best_ = glch->practice_best;
        practice_entry_best_ = glch->practice_entry_best;
        practice_grid_ = glch->practice_grid;
        if (glch->license_best_valid) {
            BestLicense best;
            best.medal = glch->license_best_medal;
            u64 bits = glch->license_best_time_bits;
            static_assert(sizeof bits == sizeof best.time);
            std::memcpy(&best.time, &bits, sizeof bits);
            best_license_ = best;
        }
        if (glch->shuffle_grid_seed_valid) shuffle_grid_seed_ = glch->shuffle_grid_seed;
        run_recorded_ = glch->run_recorded != 0;
        any_run_recorded_ = glch->any_run_recorded != 0;
    }
    preset_.course = !rec.course.empty() ? rec.course : ctx.course_label;
    bool listed = false;
    for (const CourseEntry& c : courses_) listed = listed || c.label == preset_.course;
    if (!listed) courses_.push_back({preset_.course, preset_.course});

    const size_t player = std::min<size_t>(ctx.player_entry_index, rec.entries.empty() ? 0 : rec.entries.size() - 1);
    const std::string exact_car = rec.entries.empty() ? std::string() : db_.label(rec.entries[player].eq.car);
    const std::string base = exact_car.empty() ? std::string() : race::exact_base_car(db_, exact_car);
    preset_.car = !base.empty() ? base : exact_car;
    if (preset_.car.empty()) preset_.car = "r34_gtr_v_99";
    if (!exact_car.empty()) launch_source_ = ExactCarSource{exact_car};
    launch_model_.clear();

    race_event_.clear();
    solo_event_.clear();
    race_opponents_.clear();
    race_opponent_paints_.clear();
    race_opponent_color_ids_.clear();
    race_opponent_skills_.clear();
    race_no_rubber_band_ = false;
    race_grid_by_power_ = false;
    race_listed_grid_ = false;
    race_big_field_ = false;
    race_player_slot_ = -1;
    race_chosen_laps_ = rec.laps;
    race_laps_ = rec.laps;
    machine_.reset();
    license_event_.clear();
    free_run_ = false;
    pace_car_ = false;
    has_condition_ = false;
    start_condition_ = run_condition_ = sim::EngineCondition{};
    live_condition_ = false;
    car_dirt_ = 0;
    dirt_dims_ = true;
    if (glch) free_run_ = glch->phase == 1;

    const data::Event* ev = ctx.event_label.empty() ? nullptr : db_.event(ctx.event_label);
    using K = sim::exact::Conductor;
    if (glch) {
        race_opponents_ = glch->opponents;
        race_opponent_skills_ = glch->opponent_skills;
        if (!glch->opponent_paints.empty()) race_opponent_paints_ = glch->opponent_paints;
        race_no_rubber_band_ = glch->no_rubber_band != 0;
        race_grid_by_power_ = glch->grid_by_power != 0;
        race_listed_grid_ = glch->listed_grid != 0;
        race_big_field_ = glch->big_field != 0;
        race_player_slot_ = glch->player_slot;
        if (!glch->race_code.empty()) {
            if (rec.kind == K::SinglePlayer) race_event_ = glch->race_code;
            else solo_event_ = glch->race_code;
        }
    }
    if (rec.kind == K::SinglePlayer) {
        if (!glch || glch->opponents.empty()) {
            for (size_t i = 0; i < rec.entries.size(); ++i) {
                if (i == player) continue;
                const std::string label = db_.label(rec.entries[i].eq.car);
                if (!label.empty()) race_opponents_.push_back(label);
            }
        }
        if (ev) {
            race_event_ = ctx.event_label;
            const EventStart es = event_start(*ev);
            time_limit_ = es.laps == 0 && es.time_limit_s > 0 ? es.time_limit_s : 0;
        }
    } else {
        if (ev) {
            solo_event_ = ctx.event_label;
            if (rec.kind == K::TimeTrial || rec.kind == K::MachineTest) tt_start_ = event_start(*ev);
        }
        if (rec.kind == K::MachineTest)
            machine_.emplace(ev ? int(ev->laps) : ctx.event_label == "M1000" ? 2 : ctx.event_label == "MMAX" ? 3 : 1);
        if (rec.kind == K::License) license_event_ = !solo_event_.empty() ? solo_event_ : ctx.event_label;
    }

    restored_visible_paints_.reset();
    if (box.paint) {
        const std::shared_ptr<const race::CustomPaints> custom = race::custom_paints();
        std::optional<std::vector<int>> visible = race::suspend::resolve_visible_paints(
            db_, colors_, custom.get(), rec, ctx.player_entry_index, box.paint->entries);
        const size_t expected = rec.kind == K::SinglePlayer ? race_opponents_.size() + 1 : 1;
        if (visible && visible->size() == expected) {
            preset_.paint = (*visible)[0];
            restored_visible_paints_ = *visible;
            if (rec.kind == K::SinglePlayer) race_opponent_paints_.assign(visible->begin() + 1, visible->end());
        } else {
            LOG_INFO("Race: checkpoint paints are outside the current paint catalogues; deterministic cold-resume fallback");
        }
    }

    // The gearbox/camera echo in GRTX is applied after installation. Until then use the ordinary solo/default option
    // shape; arcade single races have no serialized car-page transmission choice in a cold resume.
    preset_.manual = menu::flow::option_value(&app_->config(), "gear_auto") == "off";
    aids_options_apply_ = rec.kind == K::SinglePlayer || rec.kind == K::FreeRun;
    asm_on_ = menu::flow::option_value(&app_->config(), "assist_asm") != "off";
    tcs_on_ = menu::flow::option_value(&app_->config(), "assist_tcs") != "off";
    LOG_INFO("Race: cold resume %s on %s, canonical player entry %u car %s, event %s", sim::exact::conductor_name(rec.kind),
             preset_.course.c_str(), ctx.player_entry_index, exact_car.c_str(), ctx.event_label.c_str());
}

// Maps the menu's identifiers to a course label and a database car label:
// course = course label (or taken from the race code's event), car = car
// label or an arcade/opponent variant label (-> its base car).
void RaceScreen::resolve_launch() {
    // The camera editor's race: the arcade's Normal race on the course's surface (S class, the
    // dirt race on dirt), with its field, as Quick race's custom race runs.
    if (editor_ && launch_.request.event.empty()) {
        bool dirt = false;
        for (const data::Course& c : db_.courses())
            if (c.label == launch_.request.course) dirt = c.surface == 2;
        const std::string code = dirt ? "ANAD0001" : "ANST0001";
        if (db_.event(code)) launch_.request.event = launch_.request.race_code = code;
    }
    // Arcade time trial ("compulsory"): course ids tt01..tt10 are the
    // time-attack events AT010001..AT100001 (course + a fixed car variant).
    const menu::flow::GameRequest& rq = launch_.request;
    std::string code = rq.event.empty() ? rq.race_code : rq.event;
    if (rq.course.size() == 4 && rq.course.rfind("tt", 0) == 0) code = "AT" + rq.course.substr(2) + "0001";
    const data::Event* ev = db_.event(code);
    std::string course = launch_.request.course;
    if ((course.empty() || course_path(*app_->vfs(), course).empty()) && ev) course = ev->course;
    if (course.empty() || course_path(*app_->vfs(), course).empty()) course = "trialmt";
    // Menu car ids are database labels without their leading '_'; variants map to their base car.
    auto base_car = [&](const std::string& id) -> std::string {
        for (const std::string& l : {id, "_" + id}) {
            if (db_.car(l)) return l;
            if (const data::CarVariant* v = db_.variant(l)) return v->car;
            for (const data::CarVariant& v : db_.arcade_cars())
                if (v.label == l && db_.car(v.car)) return v.car;
        }
        return {};
    };
    // A licence test's car and colour in the game's language (gt_mode §21, docs/dev/GT_MODE.md "Language"): entry 0, or
    // entry 1.
    const game::LicenseCar license = ev ? game::license_car(db_, *ev, db_.language()) : game::LicenseCar{};
    const bool license_mode = rq.mode == "go_license";
    std::string car = base_car(launch_.request.car);
    if (car.empty() && ev && !ev->entries.empty()) car = base_car(license_mode ? license.entry : ev->entries[0]);
    if (car.empty()) car = "r34_gtr_v_99";
    preset_.course = course;
    preset_.car = car;
    // Courses the menu offers that are not in the database course list (e.g. licence layouts).
    bool listed = false;
    for (const CourseEntry& c : courses_) listed = listed || c.label == course;
    if (!listed) courses_.push_back({course, course});
    // Races with opponents: the event gives the field, laps and AI parameters.
    if ((rq.mode == "single_race" || rq.mode == "go_race") && db_.event(code)) race_event_ = code;
    // Ours: a mod event race's point-to-point section (issue 707): GT mode's and the arcade's single races, not online.
    race_section_ = false;
    if (!race_event_.empty() && !online_) {
        const data::ModEvent* me = db_.mod_event(race_event_);
        const data::ModEventRace* mr = me ? me->race_of(race_event_) : nullptr;
        if (mr && mr->section && mr->section_start != mr->section_finish) {
            race_section_ = true, race_section_start_ = mr->section_start, race_section_finish_ = mr->section_finish;
            LOG_INFO("Race: point-to-point section %.4f .. %.4f of the lap", double(race_section_start_), double(race_section_finish_));
        }
    }
    if (!rq.opponents.empty()) { // GT mode: the field drawn by the menus; Quick race's custom race: the player's own
        race_opponents_ = rq.opponents;
        race_opponent_paints_ = rq.opponent_paints;
        race_opponent_skills_ = rq.opponent_skills;
        race_no_rubber_band_ = rq.no_rubber_band;
        race_grid_by_power_ = rq.grid_by_power;
        race_listed_grid_ = rq.listed_grid;
        race_chosen_laps_ = rq.laps;
        race_player_slot_ = rq.player_slot;
        race_big_field_ = rq.big_field;
    }
    // Arcade Single Race: the field is drawn from the event's pool with the race module's
    // generator (gt_mode §20.4), slots 1 .. cars-1. A mod event race (Quick race lists them with GT mode's) on its own
    // grid as GT mode runs it: as listed, or by weight per power, the player on its place.
    else if (rq.mode == "single_race" && ev && !online_) {
        const data::ModEvent* me = db_.mod_event(code);
        const data::ModEventRace* mr = me ? me->race_of(code) : nullptr;
        // (Ours: Expert mode > Opponents, from the arcade menu: that many, pool cars repeating.)
        const int draws =
            game::career_opponents(std::max(int(ev->cars_in_race), 1) - 1, rq.mode, code, rq.expert_opponents);
        race_opponents_ = mr && mr->grid == 1
                              ? race::listed_opponents(db_, *ev, draws, &race_opponent_color_ids_)
                              : race::draw_opponents(db_, *ev, draws, race_info_random(), &race_opponent_color_ids_);
        if (mr) {
            race_grid_by_power_ = mr->grid != 1;
            race_player_slot_ = mr->place > 0 ? std::min(mr->place - 1, int(race_opponents_.size())) : -1;
        }
    }
    // The arcade time trial: one timed lap, whatever the event's lap count (presentation §B7).
    if (rq.mode == "time_trial" && ev) race_laps_ = race::kTimeTrialLaps;
    // Time attack / licence tests: a flying start when the event gives one.
    if (ev && (rq.mode == "time_trial" || rq.mode == "go_license" || rq.mode == "go_machine_test"))
        tt_start_ = event_start(*ev);
    if (ev && rq.mode == "go_license") license_event_ = code;
    // Concept's test with the pace car (RaceTrainingInformation::vf11): entry 1 is the event pool's third car in its pool
    // paint (the car's first paint when the pool names none).
    pace_car_ = ev && rq.mode == "go_license" && rq.lead_car && ev->entries.size() >= 3 && !online_;
    if (pace_car_) {
        race_opponents_ = {ev->entries[2]};
        const u32 id = race::pool_color_id(*ev, 2);
        race_opponent_color_ids_.clear();
        race_opponent_paints_ = {id == 0xFFFFFFFFu ? 0 : -1};
        if (id != 0xFFFFFFFFu) race_opponent_color_ids_ = {id};
    }
    // The solo modes' event on the exact core (its configuration, start and judging times).
    if (ev && (rq.mode == "time_trial" || rq.mode == "go_license" || rq.mode == "go_machine_test" || rq.mode == "free_run" ||
               rq.mode == "go_free_run"))
        solo_event_ = code;
    // Licence tests drive the event's entry 0 in the event's slot-0 colour (+0x110, a carcolor id;
    // 0xFFFFFFFF = none), not a garage paint (or entry 1 and its colour, game::license_car).
    // (Quick race practice with a car of the player's choice: that car's own paint.)
    event_paint_id_ = ev && license_mode && (!rq.practice || rq.car.empty()) ? license.color : 0xFFFFFFFFu;
    // Title-screen attract demo: the event's cars all driven by the computer, TV cameras,
    // no HUD; any button ends it. GT Mode's Preview is the same race on the event the menus
    // chose (gt_mode §11): the player's car is not in it, and only Start ends it.
    std::string attract_slot0;
    if ((rq.mode == "attract_demo" || rq.mode == "go_preview") && ev) {
        attract_ = true;
        race_preview_ = rq.mode == "go_preview";
        race_event_ = code;
        attract_limit_s_ = rq.time_limit_s;
        preset_.autodrive = true;
        preset_.hud = false;
        preset_.cam = int(CameraMode::Tv);
        // The whole field from the event's pool (gt_mode §20.4): the demo's
        // race information has no player car (gcf section 12 word +8 is "", whose label
        // hash is 0), so every slot 0 .. cars-1 is drawn (gt_mode §15)
        // on the race module's state; slot 0 is the car the demo follows.
        // (A demo with its own car keeps it in slot 0 and draws slots 1 .. cars-1.) Each drawn car has its pool entry's
        // paint when the event gives one (the F1 and some course demos).
        // (Ours: a Preview under Expert mode > Opponents draws the field the race will have, the opponents and one car in
        // the player's place.)
        const bool own = !rq.car.empty();
        const int event_cars = std::max(int(ev->cars_in_race), 1);
        const int cars = game::career_opponents(event_cars - 1, rq.mode, code, rq.expert_opponents) + 1;
        std::vector<u32> ids;
        std::vector<std::string> field = race::draw_opponents(db_, *ev, cars - (own ? 1 : 0), race_info_random(), &ids);
        if (own) field.insert(field.begin(), rq.car), ids.insert(ids.begin(), 0xFFFFFFFFu);
        if (!field.empty()) {
            attract_slot0 = field[0];
            race_opponents_.assign(field.begin() + 1, field.end());
            race_opponent_color_ids_.assign(ids.begin() + 1, ids.end());
            event_paint_id_ = ids[0];
            draw_player_paint_ = !own && ids[0] == 0xFFFFFFFFu; // (drawn with the others, entry 0 first)
            if (std::string c = base_car(field[0]); !c.empty()) preset_.car = car = c;
        }
    }
    // Machine tests (presentation §B7): the event's lap-count byte is the test (1 = 0-400 m,
    // 2 = 0-1000 m, 3 = top speed); they run no laps.
    if (rq.mode == "go_machine_test")
        machine_.emplace(ev ? int(ev->laps) : code == "M1000" ? 2 : code == "MMAX" ? 3 : 1);
    // The engine condition the runs start with and hand back (physics §10.3; GT mode fills it
    // for the modes that carry it), and the garage car's dirt.
    has_condition_ = rq.car_condition;
    start_condition_ = run_condition_ = rq.car_condition ? sim::EngineCondition{rq.car_odometer, rq.car_wear_m, rq.car_oil_m}
                                                         : sim::EngineCondition{};
    live_condition_ = false;
    car_dirt_ = 0;
    dirt_dims_ = true;
    if (rq.car_parts)
        if (game::GtModeSession* gs = game::gt_mode_session())
            if (const game::GarageCar* gc = gs->gt().state().ride_car()) car_dirt_ = gc->cond.dirt;
    if (rq.car_parts) launch_source_ = ExactCarSource{rq.car, rq.car_parts, rq.car_settings};
    // Licence / machine tests: the event's entry-0 car is a variant with its own parts
    // (Quick race practice: only when no other car was chosen).
    else if (ev && !ev->entries.empty() &&
             (rq.mode == "go_license" || rq.mode == "go_machine_test" || !theater_demo_.empty()) &&
             (!rq.practice || rq.car.empty())) {
        // (also the theater's time-trial demonstrations: the event's car with its parts)
        const std::string& e0 = license_mode ? license.entry : ev->entries[0];
        launch_source_ = ExactCarSource{e0};
    }
    // The attract demo's slot 0: the drawn entry with its parts.
    if (!attract_slot0.empty()) launch_source_ = ExactCarSource{attract_slot0};
    // The theater's demonstrations: the car the run was recorded with (the demo's car record,
    // parts and settings): the arcade time trials' dirt tyres (stage 12) differ from the
    // event car's.
    if (!theater_demo_.empty())
        if (std::optional<Bytes> b = app_->vfs()->read(game::demo_replay_path(
                theater_demo_, app_->vfs()->language(), [&](const std::string& p) { return app_->vfs()->exists(p); })))
            if (std::optional<DemoReplay> d = DemoReplay::parse(*b); d && !d->car_record.empty()) {
                std::string dc;
                std::array<u64, 27> parts{};
                sim::CarSettings st;
                int ref_final = 0;
                game::decode_car_equipments(d->car_record, db_, dc, parts, st, ref_final);
                if (!dc.empty()) launch_source_ = ExactCarSource{dc, parts, st};
            }
    // Arcade cars (table 35 variants) run with their own parts; the tyres follow the car page's
    // RACING / DRIFT choice: GT3 switches both to the car's stage-10 (racing, "_k") or stage-11
    // (drift, "_l") records; dirt courses force stage 12 ("_m"), the wet Route 5 stage + 13.
    if (!rq.car_parts && theater_demo_.empty()) {
        int tire_mode = 0;
        if constexpr (requires { rq.tire_mode; }) tire_mode = std::max(0, rq.tire_mode);
        std::string err;
        if (std::optional<ArcadeCar> ac = arcade_car(db_, launch_.request.car, tire_mode, preset_.course, &err)) {
            launch_tire_stage_ = ac->stage;
            launch_source_ = ExactCarSource{ac->label, std::nullopt, std::nullopt, ac->stage};
            LOG_INFO("Race: arcade car %s, tyres stage %d (%s)", ac->label.c_str(), ac->stage,
                     tire_mode == 1 ? "drift" : "racing");
        }
    }
    if (!rq.car_model.empty()) launch_model_ = rq.car_model;
    preset_.paint = std::max(0, rq.car_color);
    // The options' default gearbox (free run, time trial, licence, machine test, GT mode);
    // arcade single race and 2P use the car page's AUTOMATIC / MANUAL instead.
    if (rq.mode != "single_race" && rq.mode != "two_player_battle")
        preset_.manual = menu::flow::option_value(&app_->config(), "gear_auto") == "off";
    // Options ASM / TCS: arcade single race, free run and 2P battle only.
    aids_options_apply_ = rq.mode == "single_race" || rq.mode == "free_run" || rq.mode == "two_player_battle";
    asm_on_ = menu::flow::option_value(&app_->config(), "assist_asm") != "off";
    tcs_on_ = menu::flow::option_value(&app_->config(), "assist_tcs") != "off";
    // Concept's car page: the driving assist chosen there (its buttons: ASM and TCS, TCS only, neither).
    if (rq.assist >= 0) asm_on_ = rq.assist == 0, tcs_on_ = rq.assist <= 1;
    assist2_ = rq.assist2; // (player 2's own choice on Concept's 2 player car page)
    // Arcade car page: AUTOMATIC / MANUAL (-1 = not chosen: keep the setting).
    if constexpr (requires { rq.transmission; })
        if (rq.transmission >= 0) preset_.manual = rq.transmission == 1;
    if (launch_.request.mode == "two_player_battle") {
        two_player_ = true;
        if (db_.event(code)) race_event_ = code; // A2P0001: laps
        // Player 2's car page: car, paint, AT/MT and RACING/DRIFT (own pad).
        car2_paint_ = -1, manual2_ = -1;
        if constexpr (requires { rq.car2; }) {
            if (!rq.car2.empty()) {
                std::string c2 = base_car(rq.car2);
                if (!c2.empty()) preset_.car2 = c2;
                std::string err2;
                if (rq.car2_parts) { // a garage car: its fitted parts and settings
                    launch_source2_ = ExactCarSource{rq.car2, rq.car2_parts, rq.car2_settings};
                    LOG_INFO("Race: player 2 garage car %s", rq.car2.c_str());
                } else if (std::optional<ArcadeCar> ac = arcade_car(db_, rq.car2, std::max(0, rq.tire_mode2), course, &err2)) {
                    launch_source2_ = ExactCarSource{ac->label, std::nullopt, std::nullopt, ac->stage};
                    LOG_INFO("Race: player 2 arcade car %s, tyres stage %d", ac->label.c_str(), ac->stage);
                }
            }
            car2_paint_ = rq.car2_color;
            if (rq.transmission2 >= 0) manual2_ = rq.transmission2 == 1 ? 1 : 0;
        }
    }
    LOG_INFO("Race: menu request %s (code %s, course '%s', car '%s') -> %s / %s", launch_.request.mode.c_str(),
             launch_.request.race_code.c_str(), launch_.request.course.c_str(), launch_.request.car.c_str(), course.c_str(), car.c_str());
    if (!editor_ && !attract_ && !theater_) remember_editor_scene(*app_);
}

} // namespace gt3r::race_screen
