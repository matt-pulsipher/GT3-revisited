// Quick race: any event of the game with any car, nothing to unlock. The GT Mode
// leagues' races (Beginner, Amateur, Professional, Rally, Endurance), the licence and
// machine tests, the arcade single race classes and the arcade time trials, each
// against its own opponents (the event's entries), with any disc or mod car.
//
// Two pages: the event list (by category, with the course, laps, opponents and the
// event's rules shown as information only - they are not enforced), then the setup
// (car, colour, gearbox; arcade: difficulty and course) and Start. The car page lists the cars
// by maker or, as online, by the arcade's classes (a car in no list by its weight per power;
// a class list's cars race as the arcade's own). The race is the race
// screen as the menus start it (make_menu_race_screen), with GameRequest::practice set:
// races run as the arcade single race does, tests as GT mode runs them, and nothing is
// written to the GT Mode save. Leaving the race comes back here.
//
// Event names are the game's own: the titles the GT Mode menus show for their items
// (game_menu_titles(): "Sunday Cup", "Practical Cornering I"), else made from the course.
// The last choices are kept in config.ini [quickrace].
//
// Tires: the player's car on the setup page, and on the custom race every car of the lineup (and all of them at once), can be
// put on a set of tires of its own (tire_choice, app/opponent_grid.h): Default keeps the car's own (the event's or the car's
// setup); Stock, Sports, Racing (with the compound), Simulation and Arcade (its racing or drift set) are the car's own records
// of that stage, listed only when the car has them. The race fits them before the course's tires (race::fit_chosen_tires): a
// dirt course fits every car's dirt tires (the rows show them, fixed), a wet one each set's wet version. A test's own car
// (licence, time trial, pod race) races as the test has it: no row.
//
// The list's first item is a custom race, the player's own, on one page: any course, the laps
// and the lineup (app/opponent_grid.h): one to 31 opponents, as many as the course's field holds
// (course_field_size: its grid continued along its racing line), and the player's car and place among them. It runs on the arcade's Normal race (Class S's, on dirt the dirt race's):
// that race's start and tyre wear, and its rubber band if the player turns catch-up on, which
// would otherwise hold fast opponents back. The grid is the lineup's order, or (Grid order: Fastest first) GT Mode's: the
// opponents by weight per power, the best on pole (race::gt_grid_places), the player's place kept. Each opponent's skill is the driver overrides of
// the arcade race of that difficulty; the values are the disc's. Custom races can be saved
// under a name (the same name replaces one) and follow it in the list. The last one is kept in
// [quickrace_custom], saved ones in [quickrace_race<n>], with the same keys.
//
// Pointer input is the online lobby's: "<" ">" buttons step a value, a row acts on the first tap, the list drags.
// The pages are tapped directly, so they show no on-screen pad.
//
// Scripted runs (tests, screenshots):
//   GT3R_QUICKRACE="event=Gsunday_e_0001,car=r34_gtr_v_99,paint=1,mt=1,start"
// `start_type=default|standing|rolling` sets the start on either race setup page. The script
// selects the event (its id or race code) and car; `start` starts the race at once,
// `page=setup` / `page=cars` opens that page; `level=0..3` (a Concept disc 0..2) and `course=<label>` set the
// arcade difficulty and course. A custom race: `page=custom` or `race=<saved name>` opens it,
// with `course`, `car`, `paint`, `mt`, `laps=<n>`, `place=<n>` (1 pole), `catchup=1`, `order=1` (fastest first),
// `save=<name>`, `start` and `grid=<car>:<paint>:<skill>[:<tire stage>]/...` (skill 0..3 easy .. professional; a Gran
// Turismo Concept disc's levels 0..2 normal .. ace). `tires=<stage>` (-1 Default, 0 .. 11): the player's tires, on either page.

#include "app/disc_text.h"
#include "app/app.h"
#include "app/gt_mode_titles.h"
#include "app/menu_table.h"
#include "app/online_pickers.h"
#include "app/opponent_grid.h"
#include "app/screen_race.h"
#include "app/screen_registry.h"
#include "app/text_keyboard.h"
#include "app/ui.h"
#include "base/config.h"
#include "base/log.h"
#include "formats/course/course_file.h"
#include "formats/course/road.h"
#include "game/concept_game.h"
#include "game/data/car_database.h"
#include "game/gt_mode.h"
#include "game/language_rules.h"
#include "game/net_car.h"
#include "menu/flow/game_hooks.h"
#include "menu/flow/menu_set.h"
#include "race/exact_setup.h"
#include "race/field.h"
#include "race/results.h"
#include "sim/exact/params_build.h"
#include "sim/exact/race_inputs.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {

namespace {

enum class Kind { Race, Arcade, License, Machine, TimeAttack, Pod };

struct QuickEvent {
    std::string id;    // [quickrace] event, GT3R_QUICKRACE event=: the race code, "arcade_<class>"
    std::string code;  // event label (arcade: of the Normal level; the difficulty picks the letter)
    std::string name;  // as listed
    Kind kind = Kind::Race;
    std::string arcade_class; // arcade: "C", "B", "A", "S", "D" (dirt)
    std::string test_car;     // licence tests, time trials: the event's own car (menu car id)
};

struct Category {
    std::string title;
    std::vector<int> events; // indices into events_
};

constexpr const char* kCustomSection = "quickrace_custom"; // the last custom race
constexpr const char* kSavedSection = "quickrace_race";    // + a number: a saved one
constexpr int kMaxLaps = 99;

// A custom race as the list shows it (its section of config.ini).
struct CustomSummary {
    std::string section, name, course, car;
    int laps = 3, place = 0;
    std::vector<std::string> opponents;
};

using race::StartChoice;
constexpr const char* kStartNames[] = {"Default", "Standing", "Rolling"};

StartChoice step_start(StartChoice choice, int step) {
    return StartChoice((int(choice) + (step < 0 ? 2 : 1)) % 3);
}

struct Script {
    std::optional<StartChoice> start_choice;
    bool have = false, start = false;
    std::string event, car, page, course, race, save;
    int paint = -1, mt = -1, level = -1, laps = -1, place = -1, catchup = -1, order = -1, tires = -2;
    std::vector<OpponentGrid::Car> grid;
};

Script read_script() {
    Script s;
    const char* env = SDL_getenv("GT3R_QUICKRACE");
    if (!env) return s;
    s.have = true;
    std::string all = env;
    size_t pos = 0;
    while (pos <= all.size()) {
        size_t end = all.find(',', pos);
        if (end == std::string::npos) end = all.size();
        std::string kv = all.substr(pos, end - pos);
        pos = end + 1;
        size_t eq = kv.find('=');
        std::string k = kv.substr(0, eq), v = eq == std::string::npos ? "" : kv.substr(eq + 1);
        if (k == "event") s.event = v;
        else if (k == "car") s.car = v;
        else if (k == "paint") s.paint = std::atoi(v.c_str());
        else if (k == "mt") s.mt = std::atoi(v.c_str());
        else if (k == "level") s.level = std::clamp(std::atoi(v.c_str()), 0, 3);
        else if (k == "course") s.course = v;
        else if (k == "page") s.page = v;
        else if (k == "laps") s.laps = std::atoi(v.c_str());
        else if (k == "place") s.place = std::atoi(v.c_str());
        else if (k == "catchup") s.catchup = std::atoi(v.c_str());
        else if (k == "order") s.order = std::atoi(v.c_str());
        else if (k == "race") s.race = v;
        else if (k == "save") s.save = v;
        else if (k == "start_type") s.start_choice = race::start_choice(v);
        else if (k == "tires") s.tires = std::clamp(std::atoi(v.c_str()), -1, 11);
        else if (k == "grid") {
            for (size_t at = 0; at <= v.size() && int(s.grid.size()) < OpponentGrid::kMaxCars;) {
                size_t slash = std::min(v.find('/', at), v.size());
                s.grid.push_back(OpponentGrid::parse(v.substr(at, slash - at)));
                at = slash + 1;
            }
        } else if (k == "start") s.start = true;
    }
    return s;
}

// "1'23.456" (or "--" for none).
std::string lap_time(double s) {
    if (s < 0) return "--";
    int ms = int(s * 1000.0 + 0.5);
    char b[32];
    if (ms >= 3600000) std::snprintf(b, sizeof(b), "%d:%02d'%02d.%03d", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
    else if (ms >= 60000) std::snprintf(b, sizeof(b), "%d'%02d.%03d", ms / 60000, ms / 1000 % 60, ms % 1000);
    else std::snprintf(b, sizeof(b), "%d.%03d", ms / 1000, ms % 1000);
    return b;
}

class QuickRaceScreen : public Screen {
public:
    QuickRaceScreen() : script_(read_script()) {}

    bool landscape_ui() const override { return true; }
    void update(App& app, double) override {
        if (!init_) init(app);
        if (in_race_) { // back from the race
            in_race_ = false;
            app.menu().suppress();
            took_result(menu::flow::take_game_result());
        }
        if (script_.have) run_script(app);
        if (naming_) {
            if (name_keyboard_.is_open())
                if (TextKeyboard::Result r = name_keyboard_.update(app.menu(), name_pointer_.take(), name_text_);
                    r != TextKeyboard::Result::None)
                    end_naming(app, r == TextKeyboard::Result::Done);
            return;
        }
        if (page_ == Page::Events || page_ == Page::Setup || page_ == Page::Custom) {
            if (pointer_actions(app)) return;
            if (int d = int(app.menu().pressed(PadButton::R2)) - int(app.menu().pressed(PadButton::L2))) info_.page(d);
        }
        if (page_ == Page::Cars) update_cars(app);
        else if (page_ == Page::Courses) update_courses(app);
        else if (page_ == Page::Custom) update_custom(app);
        else if (page_ == Page::Setup) update_setup(app);
        else update_events(app);
    }

    bool clickable(float x, float y) const override {
        if (naming_) return name_keyboard_.is_open() && name_keyboard_.clickable(x, y);
        if (page_ == Page::Cars) return car_picker_.clickable(x, y);
        if (page_ == Page::Courses) return course_picker_.clickable(x, y);
        return question_.active() || choices_.active() || hits_.at(x, y) ||
               (page_ == Page::Events ? rows_view_.clickable(x, y) : page_ == Page::Setup ? setup_view_.clickable(x, y) :
                (race_view_.clickable(x, y) || grid_view_.clickable(x, y)));
    }

    void on_event(App& app, const SDL_Event& e) override {
        if (naming_) {
            name_event(app, e);
            return;
        }
        if (page_ == Page::Cars) car_picker_.event(e); // the pickers' pointer (online_pickers.h)
        else if (page_ == Page::Courses) course_picker_.event(e);
        else pointer_.event(e, true);
    }

    void render(App& app, Ui& ui) override {
        // A screen pushed from another's update renders before its own first update.
        if (!init_) init(app);
        ui.clear();
        hits_.clear();
        if (!error_.empty()) {
            header(ui, "Quick race", "");
            menu_message(ui, menu_body(ui), error_, true);
            menu_footer(ui, "{Triangle} Back");
            return;
        }
        if (page_ == Page::Cars) {
            car_picker_.render(app, ui);
            return;
        }
        if (page_ == Page::Courses) {
            course_picker_.render(app, ui, art_);
            return;
        }
        if (page_ == Page::Custom) render_custom(app, ui);
        else if (page_ == Page::Setup) render_setup(app, ui);
        else render_events(app, ui);
        if (naming_) render_naming(ui);
        choices_.draw(ui, chips_);
        question_.draw(ui);
    }

private:
    enum class Page { Events, Setup, Cars, Courses, Custom };
    enum class Row { Car, Colour, Gearbox, Level, Course, Tires, StartType, Start };

    static constexpr int kSetupCar = -1, kCustomCar = -2;
    enum Hit { kBack, kRow };
    using KindOfHit = MenuFields::Kind;

    void header(Ui& ui, std::string title, std::string hint, int start = -1) {
        UiRect back;
        const UiRect safe = ui.safe();
        float right = safe.right();
        if (start >= 0) right -= 132;
        if (page_ == Page::Custom) right -= saved_section_.empty() ? 94 : 184;
        menu_header(ui, title, hint, &back, "Back", right);
        hits_.add(back, kBack);
        if (start < 0) return;
        auto button = [&](int i, float w, std::string text) {
            const UiRect r{right, safe.y, w, ui.header_height()};
            const int selected = page_ == Page::Custom ? custom_sel_ : setup_sel_;
            menu_button(ui, r, text, selected == i || hovering(pointer_, r));
            hits_.add(r, kRow, i);
            right += w;
        };
        if (page_ == Page::Custom) {
            button(start - (saved_section_.empty() ? 1 : 2), 94, "Save");
            if (!saved_section_.empty()) button(start - 1, 90, "Delete");
        }
        button(start, 132, "Start race");
    }

    void options(std::string title, std::vector<std::string> names, int current, std::function<void(int)> choose) {
        choose_ = std::move(choose);
        choices_.open(std::move(title), std::move(names), current);
    }

    bool pointer_actions(App& app) {
        const auto actions = pointer_.take();
        const auto& m = app.menu();
        if (question_.active()) {
            if (question_.update(m, actions)) {
                if (replacement_.empty()) delete_race(app);
                else save_race(app, replacement_);
                picker_sound(app, "ok");
            }
            if (!question_.active()) replacement_.clear();
            return true;
        }
        if (choices_.active()) {
            if (int i = choices_.update(m, actions, m.dt()); i >= 0) {
                choose_(i);
                remember(app);
                picker_sound(app, "ok");
            }
            if (!choices_.active()) chips_.clear(), choose_ = {};
            return true;
        }
        MenuTable& current = page_ == Page::Setup ? setup_view_ : page_ == Page::Custom ? race_view_ : rows_view_;
        current.tick(m.dt());
        info_.tick(m.dt());
        if (page_ == Page::Custom) grid_view_.tick(m.dt());
        for (const auto& a : actions) {
            using K = MenuAction::Kind;
            if (a.kind == K::Back) {
                go_back(app);
                return true;
            }
            const auto* h = a.kind == K::Click ? hits_.at(a.x, a.y) : nullptr;
            if (h && h->id == kBack) {
                go_back(app);
                return true;
            }
            if (!error_.empty()) continue;
            auto hit = current.input(a);
            if (page_ == Page::Custom) {
                auto grid = grid_view_.input(a);
                if (grid.kind != KindOfHit::None) hit = grid;
            } else info_.input(a);
            if (h && h->id == kRow) hit = {KindOfHit::Activate, h->arg};
            if (hit.kind == KindOfHit::None || hit.kind == KindOfHit::Hover || hit.row < 0) continue;
            const int step = hit.kind == KindOfHit::Less ? -1 : hit.kind == KindOfHit::More ? 1 : 0;
            if (page_ == Page::Events && hit.row < int(rows_.size()) && selectable(hit.row)) {
                row_ = hit.row;
                info_.reset();
                choose_row(app);
            } else if (page_ == Page::Setup) {
                const auto rows = setup_rows();
                if (hit.row >= int(rows.size())) return true;
                setup_sel_ = hit.row;
                const Row row = rows[size_t(hit.row)];
                if (step || row == Row::Car || row == Row::Start) setup_action(app, row, step, !step);
                else setup_choice(app, row, hit.kind == KindOfHit::Options);
            } else if (page_ == Page::Custom) {
                const auto rows = custom_rows();
                if (hit.row >= int(rows.size())) return true;
                custom_sel_ = hit.row;
                const auto row = rows[size_t(hit.row)];
                if (step || !custom_choice(row, hit.value, hit.kind == KindOfHit::Options)) custom_action(app, row, step, !step);
            }
            return true;
        }
        return false;
    }

    void go_back(App& app) {
        if (page_ == Page::Events) {
            app.save_config();
            app.pop();
            return;
        }
        picker_sound(app, "cancel");
        if (page_ == Page::Custom) {
            leave_custom(app);
        } else {
            page_ = Page::Events;
            center_row();
        }
    }

    void center_row() { reveal_ = true; info_.reset(); }

    // --- data -------------------------------------------------------------------

    void init(App& app) {
        init_ = true;
        if (!app.vfs()) {
            error_ = "No disc loaded";
            return;
        }
        if (!db_.load(*app.vfs())) {
            error_ = db_.player_error();
            return;
        }
        car_picker_.set_database(db_);
        auto data = std::make_shared<game::GtData>();
        if (!data->load(menu::flow::vfs_reader(*app.vfs()))) LOG_WARN("Quick race: GT mode data: %s", data->error().c_str());
        gt_ = std::make_unique<game::GtMode>(data);
        concept_ = data->game == GameKind::Concept;
        power_hp_ = app.vfs() && language_units(app.vfs()->language()).power_hp;
        jis_ = disc_characters(*app.vfs());
        add_disc_cars(app, db_, jis_, cars_);
        disc_cars_ = int(cars_.size());
        add_arcade_cars(app, db_, *data, cars_);
        facts_.assign(cars_.size(), std::nullopt);
        try {
            build_events(app, *data);
        } catch (const std::exception& e) { // (a disc whose events or menus cannot be read)
            LOG_WARN("Quick race: events: %s", e.what());
            categories_.clear(), events_.clear();
        }
        if (events_.empty()) {
            error_ = "No events found on the disc";
            return;
        }
        if (cars_.empty()) {
            error_ = "No cars found on the disc";
            return;
        }
        for (const data::Course& c : db_.courses())
            if (c.label.rfind("L_", 0) != 0 && has_course(app, c.label))
                courses_.push_back({c.label, ascii_text(c.name.empty() ? c.label : c.name)});
        grid_.attach(cars_, car_picker_.side(app, art_), [this](const std::string& l) { return grid_car(l); });
        grid_.set_tires([this](const std::string& l) { return tire_stages(l); });
        // A Gran Turismo Concept disc: its single-race levels for skills, each car's own race (game::concept_car_race).
        grid_.set_concept_levels(concept_);
        const bool custom_race = concept_ ? !game::concept_car_race(gt_->data(), "", "", 0, false).empty()
                                          : db_.event(arcade_code("S", 1)) != nullptr;
        if (custom_race && !courses_.empty()) {
            has_custom_ = true;
            read_custom(app.config(), kCustomSection);
            custom_defaults(app);
            write_custom(app.config(), kCustomSection);
            read_saved(app);
        }
        build_rows();
        // The last choices.
        const IniDocument& cfg = app.config();
        car_picker_.set_by_class(cfg.get("quickrace", "car_page").value_or("makers") == "classes");
        car_ = find_car(cfg.get("quickrace", "car").value_or(""));
        paint_ = std::max(0, std::atoi(cfg.get("quickrace", "paint").value_or("0").c_str()));
        manual_ = cfg.get("quickrace", "gearbox").value_or("at") == "mt";
        level_ = std::clamp(std::atoi(cfg.get("quickrace", "level").value_or("1").c_str()), 0, levels() - 1);
        arcade_course_ = cfg.get("quickrace", "course").value_or("");
        start_ = race::start_choice(cfg.get("quickrace", "start_type").value_or(""));
        tires_ = std::clamp(std::atoi(cfg.get("quickrace", "tires").value_or("-1").c_str()), -1, 11);
        select_event(cfg.get("quickrace", "event").value_or(""));
        center_row();
    }

    // The list: the custom races, then the events by category.
    void build_rows() {
        rows_.clear();
        if (has_custom_) {
            rows_.push_back({-1, -1, -1});
            rows_.push_back({-1, -1, 0});
            for (size_t k = 0; k < saved_.size(); ++k) rows_.push_back({-1, -1, int(k) + 1});
        }
        for (const Category& c : categories_) {
            rows_.push_back({&c - categories_.data(), -1, -1});
            for (int e : c.events) rows_.push_back({&c - categories_.data(), e, -1});
        }
    }

    bool selectable(int r) const { return rows_[size_t(r)].event >= 0 || rows_[size_t(r)].custom >= 0; }

    // Every event, by category: the GT Mode leagues in their menus' order, the licence tests,
    // the machine tests, then arcade mode's single race classes and time trials.
    void build_events(App& app, const game::GtData& data) {
        std::map<std::string, std::string> titles = game_menu_titles(*app.vfs(), app.language());
        add_mod_event_titles(titles, data.catalog, data.db, app.language()); // (mod events: their own titles)
        const game::Catalog& cat = data.catalog;
        auto playable = [&](const std::string& code) {
            const data::Event* ev = db_.event(code);
            return ev && has_course(app, ev->course);
        };
        auto add = [&](Category& c, QuickEvent e) {
            c.events.push_back(int(events_.size()));
            events_.push_back(std::move(e));
        };
        // GT Mode leagues: the series in the order of their league page (gt_mode.mbl), each
        // race as "<series> - Race n" ("Round n" in a championship).
        const std::vector<const game::RaceSeries*> ordered = ordered_series(*app.vfs(), cat);
        for (const auto& [tier, title] : kLeagues) {
            Category c{title, {}};
            for (const game::RaceSeries* s : ordered) {
                if (s->tier != tier) continue;
                std::string series = titles.count(s->page) ? titles[s->page] : std::string();
                for (size_t i = 0; i < s->races.size(); ++i) {
                    const std::string& code = s->races[i];
                    if (!playable(code)) continue;
                    std::string name = series.empty() ? course_name(db_.event(code)->course) : series;
                    if (s->races.size() > 1)
                        name += (s->championship() ? " - Round " : " - Race ") + std::to_string(i + 1);
                    add(c, {code, code, name, Kind::Race, {}, {}});
                }
            }
            if (!c.events.empty()) categories_.push_back(std::move(c));
        }
        // Licence tests: "B-1 Practical Cornering I", in the licence order.
        {
            Category c{"Licence Tests", {}};
            for (const char* id : {"b", "a", "ib", "ia", "s", "d"})
                if (const game::LicenseCourse* l = cat.license(id))
                    for (const std::string& code : l->tests) {
                        if (!playable(code)) continue;
                        const data::Event* ev = db_.event(code);
                        std::string name = license_test_label(code);
                        if (titles.count(code)) name += "  " + titles[code];
                        // The test's car in the game's language (gt_mode §21, docs/dev/GT_MODE.md "Language").
                        add(c, {code, code, name, Kind::License, {},
                                ev->entries.empty() ? "" : game::license_car(db_, *ev, db_.language()).entry});
                    }
            if (!c.events.empty()) categories_.push_back(std::move(c));
        }
        // Machine tests (GT Mode's: the player's own car).
        {
            Category c{"Machine Tests", {}};
            static const std::pair<const char*, const char*> kTests[] = {
                {"M400", "0-400 m"}, {"M1000", "0-1000 m"}, {"MMAX", "Top Speed"}};
            for (const auto& [code, name] : kTests)
                if (playable(code)) add(c, {code, code, name, Kind::Machine, {}, {}});
            if (!c.events.empty()) categories_.push_back(std::move(c));
        }
        // Arcade single race: one entry per car class; the difficulty and course are chosen
        // in the setup, as on the arcade pages. Race codes A{E,N,H,P}{C,B,A,S}T0001, dirt A?AD0001.
        // A Gran Turismo Concept disc: its license tests, Single Race on road and dirt courses (each car's own race at the
        // level chosen, game::concept_car_race) and the pod race.
        if (concept_) build_concept_events(data, add, playable);
        {
            Category c{"Arcade Single Race", {}};
            static const std::pair<const char*, const char*> kClasses[] = {
                {"C", "Class C"}, {"B", "Class B"}, {"A", "Class A"}, {"S", "Class S"}, {"D", "Dirt"}};
            for (const auto& [cls, name] : kClasses) {
                QuickEvent e{std::string("arcade_") + cls, arcade_code(cls, 1), std::string("Single Race - ") + name,
                             Kind::Arcade, cls, {}};
                if (db_.event(e.code)) add(c, e);
            }
            if (!c.events.empty()) categories_.push_back(std::move(c));
            for (const auto& [game, list] : data.arcade_courses)
                if (game == "SINGLE_RACE")
                    for (const game::GtData::ArcadeCourse& ac : list)
                        if (has_course(app, ac.course)) arcade_courses_.push_back(ac.course);
            if (arcade_courses_.empty())
                for (const data::Course& co : db_.courses())
                    if (!co.label.starts_with("L_") && !co.name.empty() && has_course(app, co.label)) arcade_courses_.push_back(co.label);
        }
        // Arcade time trials (compulsory): the course with its fixed car.
        {
            Category c{"Arcade Time Trial", {}};
            std::vector<QuickEvent> tt;
            if (auto it = data.arcade_classes.find("CLASS_COMPULSORY"); it != data.arcade_classes.end())
                for (const game::GtData::ArcadeCar& a : it->second) {
                    if (a.race_code.empty() || !playable(a.race_code)) continue;
                    std::string car = car_name(a.label);
                    tt.push_back({a.race_code, a.race_code,
                                  "Time Trial - " + course_name(db_.event(a.race_code)->course) + (car.empty() ? "" : " (" + car + ")"),
                                  Kind::TimeAttack, {}, a.label});
                }
            std::sort(tt.begin(), tt.end(), [](const QuickEvent& a, const QuickEvent& b) { return a.code < b.code; });
            for (QuickEvent& e : tt) add(c, std::move(e));
            if (!c.events.empty()) categories_.push_back(std::move(c));
        }
        LOG_INFO("Quick race: %zu events in %zu categories, %zu cars", events_.size(), categories_.size(), cars_.size());
    }

    // A Gran Turismo Concept disc's events: its ten license tests (each with its test car), Single Race on road courses
    // and on dirt courses, and the pod race (the pod car on the pod course).
    template <class Add, class Playable>
    void build_concept_events(const game::GtData& data, Add& add, const Playable& playable) {
        if (auto it = data.arcade_classes.find("CLASS_LICENSE"); it != data.arcade_classes.end()) {
            Category c{"License Tests", {}};
            for (size_t i = 0; i < it->second.size(); ++i) {
                const game::GtData::ArcadeCar& a = it->second[i];
                if (a.race_code.empty() || !playable(a.race_code)) continue;
                add(c, {a.race_code, a.race_code, "License " + std::to_string(i + 1) + " - " + course_name(db_.event(a.race_code)->course),
                        Kind::License, {}, a.label});
            }
            if (!c.events.empty()) categories_.push_back(std::move(c));
        }
        {
            Category c{"Single Race", {}};
            for (const auto& [cls, name] : {std::pair<const char*, const char*>{"S", "Single Race"}, {"D", "Single Race - Dirt"}}) {
                const std::string code = game::concept_car_race(data, "", "", 0, std::string(cls) == "D");
                if (!code.empty() && game::concept_dirt_entry(concept_entry_of(data, code)) == (std::string(cls) == "D"))
                    add(c, {std::string("concept_") + cls, code, name, Kind::Arcade, cls, {}});
            }
            if (!c.events.empty()) categories_.push_back(std::move(c));
        }
        const auto pod = data.arcade_classes.find("CLASS_PODRACE");
        if (pod != data.arcade_classes.end() && !pod->second.empty() && playable(pod->second[0].race_code)) {
            Category c{"Pod Race", {}};
            add(c, {pod->second[0].race_code, pod->second[0].race_code, "Pod Race", Kind::Pod, {}, pod->second[0].label});
            categories_.push_back(std::move(c));
        }
    }

    // The class entry whose race a Concept code is (its label; "" = none).
    static std::string concept_entry_of(const game::GtData& data, const std::string& code) {
        for (const auto& [cls, list] : data.arcade_classes)
            for (const game::GtData::ArcadeCar& a : list)
                for (int level = 0; level < game::kConceptLevels; ++level)
                    if (!a.race_code.empty() && game::concept_race_code(a.race_code, level) == code) return a.label;
        return {};
    }

    static std::string arcade_code(const std::string& cls, int level) {
        static const char kLevel[] = "ENHP";
        std::string code = std::string("A") + kLevel[std::clamp(level, 0, 3)];
        return code + (cls == "D" ? "AD" : cls + "T") + "0001";
    }

    bool has_course(App& app, const std::string& label) { return !course_file_path(*app.vfs(), label).empty(); }

    std::string course_name(const std::string& label) const {
        for (const data::Course& c : db_.courses())
            if (c.label == label && !c.name.empty()) return ascii_text(c.name);
        return label;
    }

    // A car id the menus use (base car label, or a variant / arcade car label) -> its base car.
    std::string base_car(const std::string& id) const { return race::menu_base_car(db_, id); }

    std::string car_name(const std::string& id) const {
        const data::Car* c = db_.car(base_car(id));
        return c ? text::game_text_for_ui(c->latin_name.empty() ? c->label : c->latin_name, &jis_) : std::string();
    }

    int find_car(const std::string& label) const {
        for (size_t i = 0; i < cars_.size(); ++i)
            if (car_key(cars_[i]) == label) return int(i);
        return -1;
    }

    // A label's place on the list: the class pages' arcade car or the car itself, else an event entry's car.
    int grid_car(const std::string& label) const {
        const int k = find_car(label);
        return k >= 0 ? k : find_car(base_car(label));
    }

    // The car page's classes for a race on this kind of course.
    void assign_classes(bool dirt) {
        assign_car_classes(cars_, dirt, [this](int i) -> const game::CarFacts& {
            std::optional<game::CarFacts>& f = facts_[size_t(i)];
            if (!f) {
                const PickerCar& c = cars_[size_t(i)];
                f = game::online_car_facts(db_, &gt_->data(), c.arcade.empty() ? game::online_car_from_db(db_, c.label, 0)
                                                                                : game::online_car_from_arcade(db_, c.arcade, 0));
            }
            return *f;
        });
    }

    const QuickEvent& event() const { return events_[size_t(rows_[size_t(row_)].event)]; }

    // The race code to run (arcade: of the chosen difficulty).
    std::string event_code() const {
        const QuickEvent& e = event();
        if (e.kind != Kind::Arcade) return e.code;
        if (!concept_) return arcade_code(e.arcade_class, level_);
        // A Concept disc: the car's own race at the level, else the first race of the course's kind at that level.
        const bool dirt = e.arcade_class == "D";
        std::string code;
        if (own_car_ && car_ >= 0 && size_t(car_) < cars_.size()) code = concept_race(cars_[size_t(car_)].label, level_, dirt);
        return code.empty() ? game::concept_race_code(e.code, level_) : code;
    }
    // The levels of an arcade race: GT3's four difficulties, a Concept disc's three single-race levels.
    int levels() const { return concept_ ? OpponentGrid::kConceptSkills : OpponentGrid::kSkills; }

    // The courses an arcade class races on: dirt courses for the dirt class, else the others.
    std::vector<std::string> arcade_courses() const {
        std::vector<std::string> out;
        bool dirt = event().arcade_class == "D";
        for (const std::string& l : arcade_courses_)
            if (dirt_course(l) == dirt) out.push_back(l);
        return out.empty() ? arcade_courses_ : out;
    }

    bool dirt_course(const std::string& label) const { return course_surface(label) == 2; }
    int course_surface(const std::string& label) const { // 0 tarmac, 1 wet, 2 dirt
        int surface = 0;
        for (const data::Course& c : db_.courses())
            if (c.label == label) surface = c.surface;
        return surface;
    }

    // The tire stages a car (by its label: a car, an arcade car, an event's entry) has both tires of (sim::exact::tire_stages,
    // on the car the race builds), found once.
    const std::vector<int>& tire_stages(const std::string& label) const {
        auto [it, fresh] = tire_stages_.try_emplace(label);
        if (fresh)
            if (const std::optional<sim::exact::Equipment> eq = race::exact_equipment(db_, race::ExactCarSource{label}))
                for (s32 st : sim::exact::tire_stages(db_, eq->car)) it->second.push_back(st);
        return it->second;
    }

    // The footer's words on a Tires row on a course of this surface (0 tarmac, 1 wet, 2 dirt).
    static std::string tires_hint(int surface) {
        if (surface == 2) return "A dirt course fits every car's dirt tires";
        const std::string keys = "{Left/Right}: tires   {L1}/{R1}: Racing compound or Arcade set";
        return surface == 1 ? keys + "   (wet: each set's wet version)" : keys + "   Default: the car's own";
    }

    std::string event_course() const {
        const QuickEvent& e = event();
        if (e.kind == Kind::Arcade) {
            std::vector<std::string> list = arcade_courses();
            if (std::find(list.begin(), list.end(), arcade_course_) != list.end()) return arcade_course_;
            return list.empty() ? std::string() : list.front();
        }
        const data::Event* ev = db_.event(e.code);
        return ev ? ev->course : std::string();
    }

    void select_event(const std::string& id) {
        row_ = -1;
        for (size_t r = 0; r < rows_.size(); ++r)
            if (selectable(int(r)) && row_ < 0) row_ = int(r); // the list's first item by default
        for (size_t r = 0; r < rows_.size(); ++r)
            if (rows_[r].event >= 0 && (events_[size_t(rows_[r].event)].id == id || events_[size_t(rows_[r].event)].code == id))
                row_ = int(r);
    }

    // The car a race starts with when none was chosen yet: the event's first opponent's.
    void default_car() {
        const QuickEvent& e = event();
        own_car_ = e.test_car.empty();
        if (car_ >= 0) return;
        if (const data::Event* ev = db_.event(event_code()); ev && !ev->entries.empty())
            car_ = find_car(base_car(e.kind == Kind::License && !e.test_car.empty() ? e.test_car : ev->entries[0]));
        if (car_ < 0) car_ = find_car("r34_gtr_v_99");
        if (car_ < 0) car_ = 0;
        paint_ = 0;
    }

    // --- event page -------------------------------------------------------------------

    struct ListRow {
        ptrdiff_t category;
        int event;  // -1 = the category's heading, or a custom race
        int custom; // 0 the custom race, n a saved one (saved_[n - 1]), -1 = none
    };

    void step_row(int d) {
        int r = row_;
        do r += d;
        while (r >= 0 && r < int(rows_.size()) && !selectable(r));
        if (r >= 0 && r < int(rows_.size())) row_ = r;
    }

    void update_events(App& app) {
        const MenuInput& m = app.menu();
        if (m.pressed(PadButton::Triangle)) {
            go_back(app);
            return;
        }
        if (!error_.empty()) return;
        int before = row_;
        if (int v = m.vertical()) step_row(v > 0 ? 1 : -1);
        int h = m.horizontal();
        if (m.pressed(PadButton::L1)) h = -1;
        if (m.pressed(PadButton::R1)) h = 1;
        if (h) { // the previous / next category
            ptrdiff_t cat = rows_[size_t(row_)].category + (h > 0 ? 1 : -1);
            for (size_t r = 0; r < rows_.size(); ++r)
                if (rows_[r].category == cat && selectable(int(r))) {
                    row_ = int(r);
                    break;
                }
        }
        if (row_ != before) {
            center_row();
            picker_sound(app, "cursor");
        }
        if (m.pressed(PadButton::Cross)) choose_row(app);
    }

    void choose_row(App& app) {
        if (rows_[size_t(row_)].custom >= 0) open_custom(app);
        else choose_event(app);
    }

    void choose_event(App& app) {
        picker_sound(app, "ok");
        default_car();
        page_ = Page::Setup;
        setup_sel_ = int(setup_rows().size()) - 1; // on Start
        info_.reset();
        setup_view_.reset();
        remember(app);
    }

    void render_events(App&, Ui& ui) {
        header(ui, "Quick race", "Practice only   /   Save unchanged");
        const UiRect body = menu_message(ui, menu_body(ui), last_result_);
        const UiRect left{body.x, body.y, body.w * 0.48f, body.h};
        const UiRect right{left.right() + 4, body.y, body.right() - left.right() - 4, body.h};
        rows_view_.draw(ui, left, int(rows_.size()), row_, std::exchange(reveal_, false),
            [&](int i) { return selectable(i) ? ui.row_height() : 27.0f; },
            [&](int i, UiRect box, bool selected, bool held) {
                const ListRow& r = rows_[size_t(i)];
                if (!selectable(i)) {
                    const auto title = r.category < 0 ? "Custom races" : categories_[size_t(r.category)].title;
                    MenuField{MenuField::Style::Heading, title, {}}.draw(ui, box, false, false, i);
                    return;
                }
                const std::string name = r.custom == 0 ? "New custom race" : r.custom > 0 ? saved_[size_t(r.custom - 1)].name :
                                         events_[size_t(r.event)].name;
                rows_view_.add(MenuField{MenuField::Style::Action, name, {}}.draw(ui, box, selected, held, i));
            });
        if (const int c = rows_[size_t(row_)].custom; c >= 0) render_custom_info(ui, right, c ? saved_[size_t(c - 1)] : last_custom_);
        else render_info(ui, right, true);
        menu_footer(ui, "{Up/Down} Event    {L1}/{R1} Category    {L2}/{R2} Details    {Cross} Setup    {Triangle} Back");
    }

    void render_info(Ui& ui, UiRect box, bool full) {
        const QuickEvent& e = event();
        const std::string code = event_code(), course = event_course();
        const data::Event* ev = db_.event(code);
        info_.begin(box, e.name);
        auto line = [&](std::string label, const std::string& value) { info_.fact(std::move(label), value); };
        std::string lc = course_name(course);
        line("Course", e.kind == Kind::Arcade && full ? lc + "  (change in setup)" : lc);
        if (ev) {
            std::string laps;
            race::EventStart st = race::event_start(*ev);
            if (e.kind == Kind::Machine) laps = code == "MMAX" ? "top speed run" : "standing start to the mark";
            else if (e.kind == Kind::TimeAttack) laps = std::to_string(race::kTimeTrialLaps) + " lap"; // (presentation §B7)
            else if (ev->laps == 0 && st.time_limit_s > 0) laps = std::to_string(int(st.time_limit_s / 60 + 0.5)) + " minutes";
            else if (ev->laps) laps = std::to_string(ev->laps) + (ev->laps == 1 ? " lap" : " laps");
            if (!laps.empty()) line(e.kind == Kind::Race || e.kind == Kind::Arcade || e.kind == Kind::Pod ? "Race" : "Run", laps);
            std::optional<game::EventRules> r = gt_ ? gt_->rules(code) : std::nullopt;
            if (e.kind == Kind::Race || e.kind == Kind::Arcade || e.kind == Kind::Pod) {
                const int field = r && r->cars ? r->cars : int(ev->cars_in_race);
                line("Field", field == 1 ? std::string("you alone") : std::to_string(field) + " cars");
            }
            if (r && e.kind == Kind::License && r->license_ms[0]) {
                std::string t = "gold " + lap_time(r->license_ms[0] / 1000.0);
                if (r->license_ms[1]) t += "  silver " + lap_time(r->license_ms[1] / 1000.0);
                if (r->license_ms[2]) t += "  bronze " + lap_time(r->license_ms[2] / 1000.0);
                line("Targets", t);
            }
            if (!e.test_car.empty()) line("Car", car_name(e.test_car));
            std::string rules = rules_text(r);
            if (!rules.empty()) line("Rules", rules + " (optional)");
            if (e.kind == Kind::Race || e.kind == Kind::Arcade) {
                std::vector<std::string> names;
                for (const std::string& v : ev->entries) {
                    std::string n = car_name(v);
                    if (!n.empty() && std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
                }
                std::string all;
                for (size_t i = 0; i < names.size(); ++i) all += (i ? ", " : "") + names[i];
                if (!all.empty()) line("Opponents", all);
            }
        }
        if (!full && own_car_) info_.fact("Eligibility", car_note(car_), true);
        info_.draw(ui);
    }

    // The event's entry rules, as GT mode checks them (info only here).
    std::string rules_text(const std::optional<game::EventRules>& r) const {
        if (!r) return {};
        std::vector<std::string> parts;
        static const char* const kLic[] = {"", "B", "A", "IB", "IA", "S", "R"};
        if (r->required_license > 0 && r->required_license < 7) parts.push_back(std::string(kLic[r->required_license]) + " licence");
        static const char* const kDrive[] = {"", "FF", "FR", "4WD", "MR", "RR"};
        if (r->drivetrain > 0 && r->drivetrain < 6) parts.push_back(std::string(kDrive[r->drivetrain]) + " only");
        if (r->aspiration == 1) parts.push_back("NA only");
        if (r->aspiration == 2) parts.push_back("turbo only");
        if (r->car_class == 1) parts.push_back("race cars");
        if (r->car_class == 2) parts.push_back("tuned cars");
        if (r->car_class == 3) parts.push_back("stock production cars");
        if (r->dirt_tires) parts.push_back("dirt tyres");
        if (!r->regulation.empty())
            for (const data::Regulation& g : db_.regulations())
                if (g.label == r->regulation) parts.push_back("listed cars only (" + std::to_string(g.cars.size()) + ")");
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i) out += (i ? ", " : "") + parts[i];
        return out;
    }

    // Why a car could not enter the event in GT mode (stock car; "" = it could).
    std::string car_note(int i) const {
        if (!gt_ || i < 0 || size_t(i) >= cars_.size()) return {};
        const QuickEvent& e = event();
        if (e.kind != Kind::Race) return {};
        std::optional<game::GarageCar> gc = gt_->make_car(cars_[size_t(i)].label);
        if (!gc) return {};
        game::EntryResult r = gt_->check_entry(e.code, *gc);
        std::vector<std::string> why;
        if (r.regulation) why.push_back("not on the event's list");
        if (r.drivetrain) why.push_back("drivetrain");
        if (r.aspiration) why.push_back("aspiration");
        if (r.car_class) why.push_back("car class");
        if (why.empty()) return {};
        std::string out = "GT Mode would refuse it (";
        for (size_t k = 0; k < why.size(); ++k) out += (k ? ", " : "") + why[k];
        return out + ") - allowed here";
    }

    // --- setup page -------------------------------------------------------------------

    std::vector<Row> setup_rows() const {
        std::vector<Row> rows = {Row::Car};
        if (own_car_) rows.push_back(Row::Colour);
        rows.push_back(Row::Gearbox);
        if (event().kind == Kind::Arcade) rows.push_back(Row::Level), rows.push_back(Row::Course);
        if (own_car_ && event().kind != Kind::Pod) rows.push_back(Row::Tires); // (a test's own car races as the test has it)
        if (event().kind == Kind::Race || event().kind == Kind::Arcade) rows.push_back(Row::StartType);
        rows.push_back(Row::Start);
        return rows;
    }

    // The player's tire choices on the setup page's car and course, and the choice the race takes (-1: the car's own).
    std::vector<int> setup_tire_choices() const {
        return tire_choice::choices(tire_stages(car_key(cars_[size_t(car_)])), dirt_course(event_course()));
    }
    int setup_tires() const {
        const std::vector<Row> rows = setup_rows();
        if (std::find(rows.begin(), rows.end(), Row::Tires) == rows.end()) return -1;
        return tire_choice::valid(tires_, setup_tire_choices());
    }

    int paint_count(App& app) { return std::max(1, int(car_picker_.paints(app, cars_[size_t(car_)]).size())); }

    void update_setup(App& app) {
        const MenuInput& m = app.menu();
        if (m.pressed(PadButton::Triangle)) {
            go_back(app);
            return;
        }
        std::vector<Row> rows = setup_rows();
        int n = int(rows.size());
        if (int v = m.vertical()) {
            setup_sel_ = (setup_sel_ + v + n) % n;
            reveal_ = true;
            picker_sound(app, "cursor");
        }
        setup_sel_ = std::clamp(setup_sel_, 0, n - 1);
        int h = m.horizontal();
        if (m.pressed(PadButton::L1)) h = -10;
        if (m.pressed(PadButton::R1)) h = 10;
        if (h || m.pressed(PadButton::Cross)) setup_action(app, rows[size_t(setup_sel_)], h, m.pressed(PadButton::Cross));
    }

    void setup_action(App& app, Row row, int h, bool cross) {
        const QuickEvent& e = event();
        switch (row) {
        case Row::Car:
            if (cross) {
                picking_ = kSetupCar;
                assign_classes(dirt_course(event_course()));
                const int current = own_car_ ? car_ : find_car(base_car(e.test_car));
                car_picker_.open(app, art_, db_, cars_, current, own_car_ ? paint_ : 0, [this](int i, int) { return car_note(i); });
                page_ = Page::Cars;
                picker_sound(app, "ok");
                return;
            }
            if (!e.test_car.empty() && ((own_car_ && car_ == 0 && h < 0) || (!own_car_ && h > 0))) {
                own_car_ = !own_car_; // the test's car sits before the first car
            } else if (own_car_) {
                int n = disc_cars_; // (the class pages' arcade cars follow them: the same cars again)
                if (car_ >= n) car_ = std::max(find_car(cars_[size_t(car_)].label), 0);
                car_ = std::clamp(car_ + h, 0, n - 1);
                paint_ = 0;
            } else {
                own_car_ = true;
                car_ = h > 0 ? 0 : int(cars_.size()) - 1;
            }
            break;
        case Row::Colour: paint_ = (paint_ + (h < 0 ? -1 : 1) + paint_count(app)) % paint_count(app); break;
        case Row::Gearbox: manual_ = !manual_; break;
        case Row::Level: level_ = (level_ + (h < 0 ? -1 : 1) + levels()) % levels(); break;
        case Row::Course: {
            std::vector<std::string> list = arcade_courses();
            if (list.empty()) break;
            auto it = std::find(list.begin(), list.end(), event_course());
            int i = it == list.end() ? 0 : int(it - list.begin());
            arcade_course_ = list[size_t((i + (h < 0 ? -1 : 1) + int(list.size())) % int(list.size()))];
            break;
        }
        case Row::Tires: {
            const std::vector<int> ch = setup_tire_choices();
            if (cross) return setup_choice(app, row);
            if (ch.empty()) {
                picker_sound(app, "disable");
                return;
            }
            tires_ = std::abs(h) > 1 ? tire_choice::step_set(setup_tires(), h, ch) : tire_choice::step_kind(setup_tires(), h, ch);
            break;
        }
        case Row::StartType:
            if (cross) return setup_choice(app, row);
            start_ = step_start(start_, h);
            break;
        case Row::Start:
            if (cross) start_race(app);
            return;
        }
        picker_sound(app, "cursor");
        remember(app);
    }

    void tire_picker(const std::vector<int>& available, int current, bool second, std::function<void(int)> apply) {
        if (available.empty()) return;
        auto stages = second ? tire_choice::sets(current, available) : tire_choice::kinds(available);
        // Re-selecting the current type keeps its compound.
        if (!second)
            for (int& stage : stages)
                if (tire_choice::kind(stage) == tire_choice::kind(current)) stage = current;
        std::vector<std::string> names;
        int selected = 0;
        for (int stage : stages) {
            const int kind = tire_choice::kind(stage);
            if (second ? stage == current : kind == tire_choice::kind(current)) selected = int(names.size());
            names.emplace_back(second ? tire_choice::set_name(stage) : tire_choice::kind_name(kind));
        }
        const char* title = !second ? "Tires" : tire_choice::kind(current) == tire_choice::kRacing ? "Racing compound" : "Arcade set";
        options(title, std::move(names), selected, [stages, apply](int i) {
            apply(stages[size_t(i)]);
        });
    }

    void start_picker(StartChoice& choice) {
        options("Start type", {std::begin(kStartNames), std::end(kStartNames)}, int(choice),
                [&choice](int i) { choice = StartChoice(i); });
    }

    void setup_choice(App& app, Row row, bool second = false) {
        if (row == Row::Tires) {
            tire_picker(setup_tire_choices(), setup_tires(), second, [this](int stage) { tires_ = stage; });
        } else if (row == Row::StartType) {
            start_picker(start_);
        } else if (row == Row::Colour) {
            const auto palette = car_picker_.paints(app, cars_[size_t(car_)]);
            std::vector<std::string> names;
            for (const auto& p : palette) {
                names.push_back(p.name.empty() ? "Paint " + std::to_string(names.size() + 1) : p.name);
                chips_.push_back({u8(p.rgb), u8(p.rgb >> 8), u8(p.rgb >> 16)});
            }
            options("Paint", std::move(names), paint_, [this](int i) { paint_ = i; });
        } else if (row == Row::Course) {
            auto list = arcade_courses();
            int selected = 0;
            std::vector<std::string> names;
            for (const auto& c : list) {
                if (c == event_course()) selected = int(names.size());
                names.push_back(course_name(c));
            }
            options("Course", std::move(names), selected, [this, list](int i) { arcade_course_ = list[size_t(i)]; });
        } else if (row == Row::Gearbox) {
            options("Transmission", {"Automatic", "Manual"}, manual_, [this](int i) { manual_ = i != 0; });
        } else if (row == Row::Level) {
            std::vector<std::string> names;
            for (int i = 0; i < levels(); ++i) names.emplace_back(OpponentGrid::skill_name(i, concept_));
            options("Difficulty", std::move(names), level_, [this](int i) { level_ = i; });
        }
    }

    void render_setup(App& app, Ui& ui) {
        const auto& e = event();
        const auto& c = cars_[size_t(car_)];
        const auto rows = setup_rows();
        const int count = int(rows.size()) - 1;
        header(ui, "Race setup", "Practice only", count);
        const UiRect body = menu_message(ui, menu_body(ui), last_result_);
        const UiRect left{body.x, body.y, body.w * 0.54f, body.h};
        render_info(ui, {left.right() + 4, body.y, body.right() - left.right() - 4, body.h}, false);
        const auto pal = car_picker_.paints(app, c);
        setup_view_.rows(ui, left, count, setup_sel_, std::exchange(reveal_, false), [&](int i, UiRect box, bool on, bool held) {
            std::string label, value;
            const Row row = rows[size_t(i)];
            switch (row) {
            case Row::Car: label = "Car"; value = own_car_ ? c.name : car_name(e.test_car); break;
            case Row::Colour: {
                label = "Paint";
                const int cur = std::clamp(paint_, 0, std::max(0, int(pal.size()) - 1));
                if (!pal.empty()) value = pal[size_t(cur)].name;
                if (value.empty()) value = std::to_string(cur + 1) + " / " + std::to_string(std::max<size_t>(1, pal.size()));
                break;
            }
            case Row::Gearbox: label = "Transmission"; value = manual_ ? "Manual" : "Automatic"; break;
            case Row::Level: label = concept_ ? "Level" : "Difficulty"; value = OpponentGrid::skill_name(level_, concept_); break;
            case Row::Course: label = "Course"; value = course_name(event_course()); break;
            case Row::Tires: {
                const auto& stages = tire_stages(car_key(c));
                const bool dirt = dirt_course(event_course()) && std::find(stages.begin(), stages.end(), 12) != stages.end();
                setup_view_.add(tire_choice::draw(ui, box, i, on, held, "Tires", setup_tires(), !setup_tire_choices().empty(), dirt));
                return;
            }
            case Row::StartType: label = "Start type"; value = kStartNames[size_t(start_)]; break;
            case Row::Start: return;
            }
            MenuField field{row == Row::Car ? MenuField::Style::Action : MenuField::Style::Choice, label, value};
            field.steps = row == Row::Car && !e.test_car.empty();
            setup_view_.add(field.draw(ui, box, on, held, i));
        });
        const bool tires = setup_sel_ >= 0 && setup_sel_ < count && rows[size_t(setup_sel_)] == Row::Tires;
        menu_footer(ui, tires ? tires_hint(course_surface(event_course())) :
                    "{Up/Down} Select    {Left/Right} Change    {Cross} Choose    {Triangle} Events");
    }

    void update_cars(App& app) {
        CarPicker::Result r = car_picker_.update(app);
        if (r == CarPicker::Result::None) return;
        page_ = picking_ == kSetupCar ? Page::Setup : Page::Custom;
        if (r == CarPicker::Result::Chosen) {
            if (picking_ == kSetupCar) {
                car_ = car_picker_.car();
                paint_ = car_picker_.paint();
                own_car_ = true;
            } else if (picking_ == kCustomCar) {
                custom_.car = car_picker_.car();
                custom_.paint = car_picker_.paint();
            } else {
                grid_.set_car(picking_, car_picker_.car(), car_picker_.paint());
            }
            remember(app);
        }
        picking_ = kSetupCar;
    }

    // --- custom race ------------------------------------------------------------------

    void read_custom(const IniDocument& cfg, const std::string& section) {
        custom_ = {};
        custom_.course = cfg.get(section, "course").value_or("");
        custom_.laps = std::clamp(std::atoi(cfg.get(section, "laps").value_or("3").c_str()), 1, kMaxLaps);
        custom_.car = find_car(cfg.get(section, "car").value_or(""));
        custom_.paint = std::max(0, std::atoi(cfg.get(section, "paint").value_or("0").c_str()));
        custom_.manual = cfg.get(section, "gearbox").value_or("at") == "mt";
        custom_.start = race::start_choice(cfg.get(section, "start_type").value_or(""));
        custom_.catch_up = cfg.get(section, "catch_up").value_or("off") == "on";
        custom_.fastest_first = cfg.get(section, "grid_order").value_or("listed") == "fastest";
        grid_.read(cfg, section);
    }

    void write_custom(IniDocument& cfg, const std::string& section) const {
        cfg.set(section, "course", custom_.course);
        cfg.set(section, "laps", std::to_string(custom_.laps));
        cfg.set(section, "car", car_key(cars_[size_t(custom_.car)]));
        cfg.set(section, "paint", std::to_string(custom_.paint));
        cfg.set(section, "gearbox", custom_.manual ? "mt" : "at");
        cfg.set(section, "start_type", race::start_key(custom_.start));
        cfg.set(section, "catch_up", custom_.catch_up ? "on" : "off");
        cfg.set(section, "grid_order", custom_.fastest_first ? "fastest" : "listed");
        grid_.write(cfg, section);
    }

    // What the first custom race starts from, and what another disc or removed mods left out.
    void custom_defaults(App& app) {
        auto listed = [&](const std::string& label) {
            return std::any_of(courses_.begin(), courses_.end(), [&](const PickerCourse& c) { return c.label == label; });
        };
        if (!listed(custom_.course)) custom_.course = listed("trialmt") ? "trialmt" : courses_.front().label;
        if (custom_.car < 0) {
            custom_.car = std::max(find_car("r34_gtr_v_99"), 0);
            custom_.paint = 0;
        }
        const data::Event* ev = db_.event(custom_event());
        grid_.fill(ev ? ev->entries : std::vector<std::string>{}, custom_.car, OpponentGrid::kDefaultCount);
        grid_.set_limit(course_grid_limit(app, custom_.course));
        grid_.set_player(custom_.car, custom_.paint);
    }

    // The arcade race a custom race runs on; a Concept disc's: the player's car's own single race at Normal (another car's
    // when it has none).
    std::string custom_event() const {
        const bool dirt = dirt_course(custom_.course);
        if (!concept_) return arcade_code(dirt ? "D" : "S", 1);
        std::string code;
        if (custom_.car >= 0 && size_t(custom_.car) < cars_.size()) code = concept_race(cars_[size_t(custom_.car)].label, 0, dirt);
        return code.empty() ? game::concept_car_race(gt_->data(), "", "", 0, dirt) : code;
    }

    // A car's own single race at a Concept level: the car by its label (an arcade car, a database car or an event's entry).
    std::string concept_race(const std::string& label, int level, bool dirt) const {
        std::string car = db_.car(label) ? label : std::string();
        if (car.empty())
            if (const data::CarVariant* v = db_.variant(label)) car = v->car;
        if (car.empty())
            for (const data::CarVariant& v : db_.arcade_cars())
                if (v.label == label) car = v.car;
        return game::concept_car_race(gt_->data(), label, car, level, dirt);
    }

    // The event a skill takes its driver overrides from for a car (`label`, the opponent's); "" = none on this disc. GT3:
    // the arcade race of that difficulty; a Concept disc: the car's own single race at that level.
    std::string skill_event(int skill, const std::string& label) const {
        const bool dirt = dirt_course(custom_.course);
        if (concept_) return concept_race(label, skill, dirt);
        std::string code = OpponentGrid::skill_race(skill, dirt);
        return db_.event(code) ? code : std::string();
    }

    // What a skill sets in a car's driver, in the disc's numbers (the first driveline class's, ai §9.2).
    std::string skill_facts(int skill, const std::string& label) const {
        const data::Event* ev = db_.event(skill_event(skill, label));
        if (!ev || ev->bytes.size() < 0x1F4) return {};
        const sim::exact::DriverOverrides d = sim::exact::driver_overrides(sim::exact::race_config(ev->bytes));
        auto pct = [](u8 v) { return std::to_string(v == 0 || v > 100 ? 100 : int(v)) + "%"; };
        return "Throttle " + pct(d[0]) + ", brake " + pct(d[4]) + ", corner speed " + pct(d[8]);
    }

    // How many opponents a course's start grid holds (the player takes a place).
    int course_grid_limit(App& app, const std::string& course) {
        auto [it, fresh] = grid_limits_.try_emplace(course, OpponentGrid::kMaxCars);
        if (fresh)
            if (const int slots = course_field_size(*app.vfs(), course); slots > 0) it->second = std::clamp(slots - 1, 1, OpponentGrid::kMaxCars);
        return it->second;
    }

    void open_custom(App& app) {
        picker_sound(app, "ok");
        const int c = rows_[size_t(row_)].custom;
        saved_section_ = c > 0 ? saved_[size_t(c - 1)].section : std::string();
        saved_name_ = c > 0 ? saved_[size_t(c - 1)].name : std::string();
        read_custom(app.config(), c > 0 ? saved_section_ : kCustomSection);
        custom_defaults(app);
        page_ = Page::Custom;
        custom_sel_ = int(custom_rows().size()) - 1; // on Start
        race_view_.reset();
        grid_view_.reset();
        remember(app);
    }

    void leave_custom(App& app) {
        page_ = Page::Events;
        remember(app);
        const std::string section = std::exchange(saved_section_, std::string());
        saved_name_.clear();
        refresh_list(app, section);
    }

    // The custom races changed: the list again, the cursor on that saved race ("" = on the custom race).
    void refresh_list(App& app, const std::string& section) {
        read_saved(app);
        build_rows();
        select_custom(section);
        center_row();
    }

    void select_custom(const std::string& section) {
        for (size_t r = 0; r < rows_.size(); ++r)
            if (rows_[r].custom == 0 || (rows_[r].custom > 0 && saved_[size_t(rows_[r].custom - 1)].section == section)) row_ = int(r);
    }

    CustomSummary summary(App& app, const std::string& section) const {
        const IniDocument& cfg = app.config();
        CustomSummary r;
        r.section = section;
        r.name = ascii_text(cfg.get(section, "name").value_or(""));
        r.course = cfg.get(section, "course").value_or("");
        r.car = cfg.get(section, "car").value_or("");
        r.laps = std::clamp(std::atoi(cfg.get(section, "laps").value_or("3").c_str()), 1, kMaxLaps);
        r.opponents = OpponentGrid::labels(cfg, section);
        r.place = std::min(OpponentGrid::place_in(cfg, section), int(r.opponents.size()));
        return r;
    }

    // The last custom race, and the saved races on courses this disc has.
    void read_saved(App& app) {
        last_custom_ = summary(app, kCustomSection);
        saved_.clear();
        for (const IniDocument::Section& sec : app.config().sections())
            if (sec.name.rfind(kSavedSection, 0) == 0) {
                CustomSummary r = summary(app, sec.name);
                if (!r.name.empty() && has_course(app, r.course)) saved_.push_back(std::move(r));
            }
    }

    // The race as it is now, under this name (a race of that name is replaced).
    void save_race(App& app, const std::string& name) {
        IniDocument& cfg = app.config();
        std::string section;
        int last = 0;
        for (const IniDocument::Section& sec : cfg.sections())
            if (sec.name.rfind(kSavedSection, 0) == 0) {
                last = std::max(last, std::atoi(sec.name.c_str() + std::string(kSavedSection).size()));
                if (cfg.get(sec.name, "name").value_or("") == name) section = sec.name;
            }
        if (section.empty()) section = kSavedSection + std::to_string(last + 1);
        write_custom(cfg, section);
        cfg.set(section, "name", name);
        app.save_config();
        saved_section_ = section, saved_name_ = name;
        refresh_list(app, section);
        LOG_INFO("Quick race: saved \"%s\" (%s)", name.c_str(), section.c_str());
    }

    void delete_race(App& app) {
        std::erase_if(app.config().sections(), [&](const IniDocument::Section& sec) { return sec.name == saved_section_; });
        app.save_config();
        LOG_INFO("Quick race: deleted \"%s\" (%s)", saved_name_.c_str(), saved_section_.c_str());
        saved_section_.clear(), saved_name_.clear();
        refresh_list(app, "");
    }

    // What a new saved race is called until the player types a name.
    std::string race_name() const {
        if (!saved_name_.empty()) return saved_name_;
        std::string name = cars_[size_t(grid_.car(0).car)].name;
        if (grid_.shown() > 1) name += " +" + std::to_string(grid_.shown() - 1);
        return (name + " at " + course_name(custom_.course)).substr(0, TextKeyboard::kMaxLength);
    }

    void begin_naming(App& app) {
        picker_sound(app, "ok");
        naming_ = true;
        name_text_ = race_name();
        const bool ours = use_game_keyboard(app);
        start_text_input(app.window(), ours);
        if (ours) name_keyboard_.open("Save race as", "Save", false);
    }

    void end_naming(App& app, bool keep) {
        naming_ = false;
        name_keyboard_.close();
        stop_text_input(app.window());
        app.menu().suppress(); // the keys typed are no menu input
        const std::string name(trim(name_text_));
        if (keep && !name.empty()) {
            for (const auto& sec : app.config().sections()) {
                if (sec.name.starts_with(kSavedSection) && app.config().get(sec.name, "name").value_or("") == name) {
                    replacement_ = name;
                    question_.ask("Replace saved race?", name, "Replace");
                    return;
                }
            }
            save_race(app, name);
        }
    }

    void name_event(App& app, const SDL_Event& e) {
        const bool keyboard = name_keyboard_.is_open();
        float x = 0, y = 0;
        if (keyboard) {
            name_pointer_.event(e);
            // A real keyboard's letters only type (W is also Cross, Space Circle, ...); the arrows move between the keys.
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.key != SDLK_UP && e.key.key != SDLK_DOWN && e.key.key != SDLK_LEFT &&
                e.key.key != SDLK_RIGHT)
                app.menu().suppress();
        } else if (pointer_down(e, x, y)) { // (a click elsewhere finishes it)
            end_naming(app, true);
            return;
        }
        if (const TextKeyboard::Result r = text_field_event(e, name_text_, !keyboard); r != TextKeyboard::Result::None)
            end_naming(app, r == TextKeyboard::Result::Done);
    }

    void render_naming(Ui& ui) {
        if (name_keyboard_.is_open()) {
            name_keyboard_.draw(ui, name_text_);
            return;
        }
        const UiRect s = ui.safe();
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 160});
        const float w = std::min(460.0f, s.w - 28);
        const UiRect r{s.x + (s.w - w) / 2, s.y + (s.h - 100) / 2, w, 100};
        ui.fill(r.x, r.y, w, 100, ui.palette().dark);
        ui.label({r.x + 14, r.y, w - 28, 40}, "Save race as", 20, ui.palette().ink, 0, FontFace::Title);
        ui.label({r.x + 14, r.y + 40, w - 28, 48}, Ui::elide(name_text_ + "_", (w - 28) * Ui::kBodyEm / 18), 18, ui.palette().bright);
        menu_footer(ui, "Enter  Save    Esc  Cancel");
    }

    void render_custom_info(Ui& ui, UiRect box, const CustomSummary& s) {
        info_.begin(box, s.name.empty() ? "New custom race" : s.name);
        auto line = [&](std::string label, const std::string& value) { info_.fact(std::move(label), value); };
        line("Course", course_name(s.course));
        line("Race", std::to_string(s.laps) + (s.laps == 1 ? " lap" : " laps"));
        line("Car", car_name(s.car));
        line("Field", std::to_string(s.opponents.size() + 1) + " cars");
        line("You start", OpponentGrid::ordinal(s.place + 1));
        std::string all;
        for (const std::string& o : s.opponents) all += (all.empty() ? "" : ", ") + car_name(o);
        line("Opponents", all);
        info_.draw(ui);
    }

    // The page's rows: the race at the left, the lineup (OpponentGrid's rows) at the right, then what to do with it.
    enum class CRow { Course, Laps, StartType, Gearbox, CatchUp, Order, Tires, Grid, Save, Delete, Start };
    struct CustomRow {
        CRow kind;
        int grid; // Grid: the grid's row
    };
    static constexpr int kRaceRows = int(CRow::Grid);
    std::vector<CustomRow> custom_rows() const {
        std::vector<CustomRow> rows;
        for (CRow k : {CRow::Course, CRow::Laps, CRow::StartType, CRow::Gearbox, CRow::CatchUp, CRow::Order, CRow::Tires}) rows.push_back({k, -1});
        for (int i = 0; i < grid_.rows(); ++i) rows.push_back({CRow::Grid, i});
        rows.push_back({CRow::Save, -1});
        if (!saved_section_.empty()) rows.push_back({CRow::Delete, -1});
        rows.push_back({CRow::Start, -1});
        return rows;
    }

    bool custom_choice(const CustomRow& row, bool value, bool second = false) {
        switch (row.kind) {
        case CRow::Laps: {
            std::vector<std::string> names;
            for (int i = 1; i <= kMaxLaps; ++i) names.push_back(std::to_string(i));
            options("Laps", std::move(names), custom_.laps - 1, [this](int i) { custom_.laps = i + 1; });
            break;
        }
        case CRow::StartType:
            start_picker(custom_.start);
            break;
        case CRow::Gearbox:
            options("Transmission", {"Automatic", "Manual"}, custom_.manual, [this](int i) { custom_.manual = i != 0; });
            break;
        case CRow::Order:
            options("Grid order", {"As listed", "Fastest first"}, custom_.fastest_first, [this](int i) { custom_.fastest_first = i != 0; });
            break;
        case CRow::Tires:
            tire_picker(grid_.all_tire_choices(), grid_.all_tires().value_or(-1), second,
                        [this](int stage) { grid_.set_all_tires(stage); });
            break;
        case CRow::Grid: {
            if (grid_.tire_row(row.grid)) {
                const int who = grid_.who(row.grid);
                tire_picker(grid_.car_tire_choices(who), grid_.race_tires(who), second,
                            [this, who](int stage) { grid_.set_car_tires(who, stage); });
                break;
            }
            if (row.grid >= OpponentGrid::kLineup && (!value || grid_.who(row.grid) == OpponentGrid::kPlayer)) return false;
            std::string title;
            int current = 0;
            auto names = grid_.options(row.grid, current, title);
            options(title, std::move(names), current, [this, row](int i) { grid_.choose(row.grid, i); });
            break;
        }
        default: return false;
        }
        return true;
    }

    // The lineup in the race's grid order: with Fastest first, the race's own figures and ranking (race::exact_grid_figure,
    // race::gt_grid_places), so the page shows the grid the race will have; else as chosen. Worked out again only when a car
    // or the order changes.
    void refresh_grid_order(App& app) {
        const int n = grid_.shown();
        std::string key = custom_.fastest_first ? "1" : "0";
        for (int k = 0; custom_.fastest_first && k < n; ++k) key += "/" + grid_.car(k).label;
        if (key == order_key_) return;
        order_key_ = key;
        grid_.set_order({});
        if (!custom_.fastest_first || !app.vfs()) return;
        const auto data = race::exact_program_data(*app.vfs());
        if (!data) return;
        std::vector<int> figure;
        for (int k = 0; k < n; ++k) {
            const std::optional<sim::exact::Equipment> eq = race::exact_equipment(db_, race::ExactCarSource{grid_.car(k).label});
            if (!eq) return; // (a car the race would leave out: the page keeps the chosen order)
            figure.push_back(race::exact_grid_figure(db_, *data, *eq, power_hp_));
        }
        const std::vector<int> place = race::gt_grid_places(figure);
        std::vector<int> order(static_cast<size_t>(n));
        for (int k = 0; k < n; ++k) order[size_t(place[size_t(k)])] = k;
        grid_.set_order(std::move(order));
    }

    void update_custom(App& app) {
        grid_.set_dirt(dirt_course(custom_.course));
        refresh_grid_order(app);
        const MenuInput& m = app.menu();
        if (m.pressed(PadButton::Triangle)) {
            go_back(app);
            return;
        }
        const std::vector<CustomRow> rows = custom_rows();
        const int n = int(rows.size());
        if (int v = m.vertical()) {
            custom_sel_ = (custom_sel_ + v + n) % n;
            picker_sound(app, "cursor");
            reveal_ = true;
        }
        custom_sel_ = std::clamp(custom_sel_, 0, n - 1);
        int h = m.horizontal();
        if (m.pressed(PadButton::L1)) h = -10;
        if (m.pressed(PadButton::R1)) h = 10;
        if (h || m.pressed(PadButton::Cross)) custom_action(app, rows[size_t(custom_sel_)], h, m.pressed(PadButton::Cross));
    }

    void open_car_page(App& app, int who, int car, int paint) {
        picking_ = who;
        assign_classes(dirt_course(custom_.course));
        car_picker_.open(app, art_, db_, cars_, car, paint, [](int, int) { return std::string(); });
        page_ = Page::Cars;
        picker_sound(app, "ok");
    }

    void custom_action(App& app, const CustomRow& row, int h, bool cross) {
        if (cross && (row.kind == CRow::Tires || (row.kind == CRow::Grid && grid_.tire_row(row.grid)))) {
            custom_choice(row, false);
            return;
        }
        switch (row.kind) {
        case CRow::Course: {
            auto it = std::find_if(courses_.begin(), courses_.end(), [&](const PickerCourse& c) { return c.label == custom_.course; });
            const int n = int(courses_.size()), i = it == courses_.end() ? 0 : int(it - courses_.begin());
            if (cross) {
                course_picker_.set_origin("Custom race");
                course_picker_.open(courses_, i, [this](const std::string& c) { return arcade_course_length(gt_->data(), c); });
                page_ = Page::Courses;
                picker_sound(app, "ok");
                return;
            }
            custom_.course = courses_[size_t((i + (h < 0 ? -1 : 1) + n) % n)].label;
            grid_.set_limit(course_grid_limit(app, custom_.course));
            break;
        }
        case CRow::Laps: custom_.laps = (custom_.laps - 1 + h + kMaxLaps) % kMaxLaps + 1; break;
        case CRow::StartType:
            if (cross) return start_picker(custom_.start);
            custom_.start = step_start(custom_.start, h);
            break;
        case CRow::Gearbox: custom_.manual = !custom_.manual; break;
        case CRow::CatchUp: custom_.catch_up = !custom_.catch_up; break;
        case CRow::Order: custom_.fastest_first = !custom_.fastest_first; break;
        case CRow::Tires: { // every car at once, where it has that choice
            if (dirt_course(custom_.course)) {
                picker_sound(app, "disable");
                return;
            }
            grid_.step_all_tires(h);
            break;
        }
        case CRow::Grid:
            if (const int who = grid_.action(row.grid, h, cross); who == OpponentGrid::kPlayer) {
                open_car_page(app, kCustomCar, custom_.car, custom_.paint);
                return;
            } else if (who != OpponentGrid::kNobody) {
                open_car_page(app, who, grid_.car(who).car, grid_.car(who).paint);
                return;
            }
            break;
        case CRow::Save:
            if (cross) begin_naming(app);
            return;
        case CRow::Delete:
            if (cross) question_.ask("Delete saved race?", saved_name_, "Delete");
            return;
        case CRow::Start:
            if (cross) start_custom(app);
            return;
        }
        picker_sound(app, "cursor");
        remember(app);
    }

    // What the row under the cursor does, for the footer.
    std::string custom_hint(const CustomRow& row) const {
        if (row.kind == CRow::CatchUp) return "Catch-up: cars far ahead of you slow down, cars far behind you speed up";
        if (row.kind == CRow::Order)
            return custom_.fastest_first ? "Opponents start by weight per " + power_unit() + ", the best on pole, as in GT Mode"
                                         : "Opponents start in the lineup's order";
        if (row.kind == CRow::Tires)
            return dirt_course(custom_.course) ? tires_hint(2) : "{Left/Right}: all cars   {L1}/{R1}: set   Unavailable sets use Default";
        if (row.kind != CRow::Grid) return "{Up/Down}: choose   {Left/Right}: change";
        if (grid_.tire_row(row.grid)) return tires_hint(course_surface(custom_.course));
        if (row.grid == OpponentGrid::kSkillRow) return "Sets every opponent's skill at once";
        if (row.grid == OpponentGrid::kPlaceRow) return "Where you start, 1st on pole";
        if (row.grid == OpponentGrid::kCountRow)
            return grid_.limit() < OpponentGrid::kMaxCars ? "This course's grid has room for " + std::to_string(grid_.limit()) + " opponents"
                                                          : "{Up/Down}: choose   {Left/Right}: change";
        const int who = grid_.who(row.grid);
        if (who == OpponentGrid::kPlayer) return "{Cross}: your car and colour";
        const int skill = grid_.car(who).skill;
        return std::string(OpponentGrid::skill_name(skill, concept_)) + ": " + skill_facts(skill, grid_.car(who).label);
    }

    void render_custom(App& app, Ui& ui) {
        grid_.set_dirt(dirt_course(custom_.course));
        refresh_grid_order(app);
        grid_.set_player(custom_.car, custom_.paint);
        const auto rows = custom_rows();
        custom_sel_ = std::clamp(custom_sel_, 0, int(rows.size()) - 1);
        header(ui, "Custom race", saved_name_, int(rows.size()) - 1);
        const UiRect body = menu_message(ui, menu_body(ui), last_result_);
        const UiRect left{body.x, body.y, body.w * 0.42f, body.h};
        const UiRect right{left.right() + 4, body.y, body.right() - left.right() - 4, body.h};
        const bool reveal = std::exchange(reveal_, false);
        race_view_.rows(ui, left, kRaceRows, custom_sel_, reveal, [&](int i, UiRect box, bool on, bool held) {
            std::string label, value;
            auto style = MenuField::Style::Choice;
            switch (rows[size_t(i)].kind) {
            case CRow::Course: label = "Course"; value = course_name(custom_.course); style = MenuField::Style::Action; break;
            case CRow::Laps: label = "Laps"; value = std::to_string(custom_.laps); break;
            case CRow::StartType: label = "Start type"; value = kStartNames[size_t(custom_.start)]; break;
            case CRow::Gearbox: label = "Transmission"; value = custom_.manual ? "Manual" : "Automatic"; break;
            case CRow::Order: label = "Grid order"; value = custom_.fastest_first ? "Fastest first" : "As listed"; break;
            case CRow::Tires:
                race_view_.add(tire_choice::draw(ui, box, i, on, held, "All tires", grid_.all_tires(),
                                                 !grid_.all_tire_choices().empty(), dirt_course(custom_.course)));
                return;
            case CRow::CatchUp: label = "Catch-up"; style = MenuField::Style::Switch; break;
            default: return;
            }
            MenuField field{style, label, value};
            field.steps = rows[size_t(i)].kind == CRow::Laps;
            field.fraction = custom_.catch_up ? 1.0f : 0.0f;
            race_view_.add(field.draw(ui, box, on, held, i));
        });
        grid_view_.rows(ui, right, grid_.rows(), custom_sel_ - kRaceRows, reveal, [&](int i, UiRect box, bool on, bool held) {
            grid_view_.add(grid_.draw_field(ui, i, box, i + kRaceRows, on, held));
        });
        if (!grid_.rows()) menu_note(ui, {right.x, right.y, right.w, ui.row_height()}, "No opponents on this course");
        menu_footer(ui, custom_hint(rows[size_t(custom_sel_)]) + "    {Cross} Choose    {Triangle} Events");
    }

    void update_courses(App& app) {
        CoursePicker::Result r = course_picker_.update(app);
        if (r == CoursePicker::Result::None) return;
        page_ = Page::Custom;
        if (r != CoursePicker::Result::Chosen) return;
        custom_.course = courses_[size_t(course_picker_.course())].label;
        grid_.set_limit(course_grid_limit(app, custom_.course));
        remember(app);
    }

    void start_custom(App& app) {
        menu::flow::GameRequest rq;
        rq.kind = menu::flow::GameRequest::Kind::StartRace;
        rq.practice = true;
        rq.page = "quickrace";
        rq.mode = "single_race";
        rq.event = rq.race_code = custom_event();
        rq.course = custom_.course;
        rq.difficulty = 1;
        rq.laps = custom_.laps;
        rq.start_choice = custom_.start;
        rq.car = car_key(cars_[size_t(custom_.car)]);
        rq.car_color = custom_.paint;
        rq.transmission = custom_.manual ? 1 : 0;
        refresh_grid_order(app);
        grid_.set_dirt(dirt_course(custom_.course));
        for (int at = 0; at < grid_.shown(); ++at) { // (in the lineup's order: with Fastest first, the grid's)
            const int k = grid_.who_at(at < grid_.player_place() ? at : at + 1);
            const OpponentGrid::Car& g = grid_.car(k);
            rq.opponents.push_back(g.label);
            rq.opponent_paints.push_back(g.paint);
            rq.opponent_skills.push_back(skill_event(g.skill, g.label));
            rq.opponent_tires.push_back(grid_.race_tires(k));
            LOG_INFO("Quick race: opponent %d: %s, paint %d, %s (%s), tires %s", k + 1, g.label.c_str(), g.paint,
                     OpponentGrid::skill_name(g.skill, concept_), rq.opponent_skills.back().c_str(),
                     tire_choice::text(rq.opponent_tires.back()).c_str());
        }
        rq.tires = grid_.race_tires(OpponentGrid::kPlayer);
        if (std::all_of(rq.opponent_tires.begin(), rq.opponent_tires.end(), [](int t) { return t < 0; })) rq.opponent_tires.clear();
        rq.no_rubber_band = !custom_.catch_up;
        rq.grid_by_power = custom_.fastest_first;
        rq.player_slot = grid_.player_place();
        rq.big_field = true;
        LOG_INFO("Quick race: custom race at %s, %d laps, with %s on %s tires", custom_.course.c_str(), custom_.laps, rq.car.c_str(),
                 tire_choice::text(rq.tires).c_str());
        launch(app, rq);
    }

    // --- race ---------------------------------------------------------------------

    void start_race(App& app) {
        const QuickEvent& e = event();
        menu::flow::GameRequest rq;
        rq.kind = menu::flow::GameRequest::Kind::StartRace;
        rq.practice = true;
        rq.page = "quickrace";
        rq.event = rq.race_code = event_code();
        switch (e.kind) {
        case Kind::Race: rq.mode = "single_race"; break;
        case Kind::Arcade:
            rq.mode = "single_race";
            rq.difficulty = level_;
            rq.course = event_course();
            if (!concept_) // (a Concept disc's race is the car's own: no class)
                rq.car_class = e.arcade_class == "D" ? "class_dirt" : "class_" + std::string(1, char(std::tolower(e.arcade_class[0])));
            break;
        case Kind::License:
            rq.mode = "go_license";
            if (concept_) rq.course = event_course(); // (Concept's tests: the course from the test's race)
            break;
        case Kind::Machine: rq.mode = "go_machine_test"; break;
        case Kind::TimeAttack: rq.mode = "time_trial"; break;
        case Kind::Pod: // (Concept's pod race: the pod class's race, its pods as they are)
            rq.mode = "single_race";
            rq.course = event_course();
            rq.car_class = "CLASS_PODRACE";
            break;
        }
        // The test's own car: the licence test's entry 0 (empty: the race screen takes it with
        // its parts and colour), the time trial's arcade car, the pod.
        if (own_car_) rq.car = car_key(cars_[size_t(car_)]);
        else if (e.kind == Kind::TimeAttack || e.kind == Kind::Pod || (concept_ && e.kind == Kind::License)) rq.car = e.test_car;
        rq.car_color = own_car_ ? paint_ : 0;
        rq.transmission = manual_ ? 1 : 0;
        rq.tires = setup_tires();
        if (e.kind == Kind::Race || e.kind == Kind::Arcade) rq.start_choice = start_;
        LOG_INFO("Quick race: %s (%s) with %s, paint %d, %s, %s tires", e.name.c_str(), rq.event.c_str(),
                 rq.car.empty() ? "the test's car" : rq.car.c_str(), rq.car_color, manual_ ? "MT" : "AT", tire_choice::text(rq.tires).c_str());
        launch(app, rq);
    }

    // The race screen for `rq`, its selection remembered.
    void launch(App& app, const menu::flow::GameRequest& rq) {
        remember(app);
        (void)menu::flow::take_game_result(); // nothing stale from earlier races
        last_result_.clear();
        in_race_ = true;
        app.push(make_menu_race_screen(rq));
    }

    // The race's result (posted when the race screen was left).
    void took_result(const std::optional<menu::flow::GameResult>& r) {
        last_result_.clear();
        if (!r) return;
        if (r->license_medal >= 0) {
            static const char* const kMedal[] = {"Gold", "Silver", "Bronze"};
            last_result_ = std::string("Last run: ") + kMedal[std::min(r->license_medal, 2)] + "  " + lap_time(r->total_time);
        } else if (r->mode == "go_license" || r->mode == "go_machine_test") {
            last_result_ = r->finished ? "Last run: " + lap_time(r->total_time) : "Last run: not completed";
        } else if (r->cars > 1) {
            last_result_ = r->finished ? "Last race: " + OpponentGrid::ordinal(r->position) + " of " + std::to_string(r->cars) +
                                             "   best lap " + lap_time(r->best_lap)
                                       : "Last race: retired";
        } else if (r->best_lap >= 0) {
            last_result_ = "Last run: best lap " + lap_time(r->best_lap);
        }
    }

    void remember(App& app) {
        IniDocument& cfg = app.config();
        cfg.set("quickrace", "event", rows_[size_t(row_)].custom >= 0 ? "custom" : event().id);
        if (has_custom_) write_custom(cfg, kCustomSection);
        cfg.set("quickrace", "car_page", car_picker_.by_class() ? "classes" : "makers");
        if (own_car_ && car_ >= 0) {
            cfg.set("quickrace", "car", car_key(cars_[size_t(car_)]));
            cfg.set("quickrace", "paint", std::to_string(paint_));
        }
        cfg.set("quickrace", "gearbox", manual_ ? "mt" : "at");
        cfg.set("quickrace", "level", std::to_string(level_));
        if (!arcade_course_.empty()) cfg.set("quickrace", "course", arcade_course_);
        cfg.set("quickrace", "start_type", race::start_key(start_));
        cfg.set("quickrace", "tires", std::to_string(tires_));
    }

    // GT3R_QUICKRACE: once, on the first frame.
    void run_script(App& app) {
        Script s = script_;
        script_.have = false;
        if (!error_.empty()) return;
        if (has_custom_ && (s.page == "custom" || !s.race.empty() || !s.grid.empty())) {
            run_custom_script(app, s);
            return;
        }
        if (!s.event.empty()) select_event(s.event);
        if (!s.car.empty()) {
            const int k = grid_car(s.car);
            if (k >= 0) car_ = k;
        }
        if (s.level >= 0) level_ = std::min(s.level, levels() - 1);
        if (!s.course.empty()) arcade_course_ = s.course;
        if (s.mt >= 0) manual_ = s.mt != 0;
        if (s.start_choice) start_ = *s.start_choice;
        if (s.tires >= -1) tires_ = s.tires;
        if (s.page.empty() && !s.start) return;
        // The default selection can be a custom race, which has no disc event.
        if (rows_[size_t(row_)].event < 0) {
            const auto it = std::find_if(rows_.begin(), rows_.end(), [](const ListRow& row) { return row.event >= 0; });
            if (it == rows_.end()) return;
            row_ = int(it - rows_.begin());
        }
        default_car();
        if (!s.car.empty()) own_car_ = true;
        if (s.paint >= 0) paint_ = s.paint;
        page_ = Page::Setup;
        setup_sel_ = int(setup_rows().size()) - 1;
        if (s.page == "cars") setup_action(app, Row::Car, 0, true);
        if (s.start) start_race(app);
    }

    void run_custom_script(App& app, const Script& s) {
        select_custom("");
        for (const CustomSummary& r : saved_)
            if (r.name == s.race) select_custom(r.section);
        open_custom(app);
        if (!s.course.empty()) custom_.course = s.course;
        if (s.laps > 0) custom_.laps = std::min(s.laps, kMaxLaps);
        if (s.place > 0) grid_.set_player_place(s.place - 1);
        if (int k = s.car.empty() ? -1 : grid_car(s.car); k >= 0) custom_.car = k, custom_.paint = 0;
        if (s.paint >= 0) custom_.paint = s.paint;
        if (s.mt >= 0) custom_.manual = s.mt != 0;
        if (s.catchup >= 0) custom_.catch_up = s.catchup != 0;
        if (s.order >= 0) custom_.fastest_first = s.order != 0;
        if (s.start_choice) custom_.start = *s.start_choice;
        if (s.tires >= -1) grid_.set_player_tires(s.tires);
        if (!s.grid.empty()) {
            grid_.set_count(int(s.grid.size()));
            for (size_t k = 0; k < s.grid.size(); ++k) grid_.set_place(int(k), s.grid[k]);
        }
        custom_defaults(app);
        if (!s.save.empty()) save_race(app, s.save);
        // A scripted lineup or save can change the number of rows after open_custom.
        custom_sel_ = int(custom_rows().size()) - 1;
        if (s.start) start_custom(app);
    }

    Script script_;
    bool init_ = false, in_race_ = false;
    std::string error_, last_result_;
    data::CarDatabase db_;
    text::JisTable jis_;
    std::unique_ptr<game::GtMode> gt_; // the event rules (a fresh game: never saved)
    std::vector<QuickEvent> events_;
    std::vector<Category> categories_;
    std::vector<ListRow> rows_;
    std::vector<PickerCar> cars_; // every car of the disc and the mods, then the class pages' arcade cars
    int disc_cars_ = 0;
    std::vector<std::optional<game::CarFacts>> facts_; // by car, as needed (assign_classes)
    std::vector<std::string> arcade_courses_;
    Page page_ = Page::Events;
    int row_ = 0, setup_sel_ = 0;
    int car_ = -1, paint_ = 0, level_ = 1;
    bool concept_ = false; // a Gran Turismo Concept disc (its skills: game::concept_car_race)
    std::string order_key_; // the lineup refresh_grid_order last ordered
    bool power_hp_ = false; // the language's power unit is HP (BHP, CV), as the race's grid order reads it (FieldConfig::grid_hp)
    std::string power_unit() const { return power_hp_ ? "HP" : "PS"; }
    bool own_car_ = true, manual_ = false;
    StartChoice start_ = StartChoice::Default;
    int tires_ = -1; // the setup page's tire choice (tire_choice; the race takes setup_tires())
    mutable std::map<std::string, std::vector<int>> tire_stages_; // by car label (tire_stages)
    std::string arcade_course_;
    // The custom race on the page (the last one or a saved one, in config.ini).
    struct CustomRace {
        std::string course;
        int laps = 3, car = -1, paint = 0;
        StartChoice start = StartChoice::Default;
        bool manual = false, catch_up = false, fastest_first = false;
    };
    bool has_custom_ = false; // (a disc without the arcade's races has none)
    CustomRace custom_;
    OpponentGrid grid_;
    std::vector<PickerCourse> courses_;
    std::map<std::string, int> grid_limits_; // by course (course_grid_limit)
    int custom_sel_ = 0;
    int picking_ = kSetupCar;                // what the car page is choosing
    CustomSummary last_custom_;
    std::vector<CustomSummary> saved_;
    std::string saved_section_, saved_name_; // the saved race on the page ("" = none)
    MenuConfirm question_;
    std::string replacement_;
    bool naming_ = false;                    // typing a saved race's name
    std::string name_text_;
    TextKeyboard name_keyboard_;             // in a headset, on a phone or tablet
    PointerInput name_pointer_;
    PointerInput pointer_; // the list, the setup and the custom race (the pickers have their own)
    HitList hits_;
    bool reveal_ = true;
    MenuTable rows_view_, setup_view_, race_view_, grid_view_;
    MenuInfo info_;
    MenuChoices choices_;
    std::function<void(int)> choose_;
    std::vector<Color> chips_;
    PickerArt art_;
    CarPicker car_picker_;
    CoursePicker course_picker_;
};

} // namespace

GT3R_REGISTER_PLAYER_SCREEN(quick_race, "quickrace", "Quick race",
                            "Your own custom race, or any event of the game with any car: nothing to unlock.",
                            1, [] { return std::make_unique<QuickRaceScreen>(); });

} // namespace gt3r
