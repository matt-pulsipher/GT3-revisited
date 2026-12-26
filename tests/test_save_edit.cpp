// The save editor's changes (game/save_edit.h, GtMode::add_car / remove_car) and its session
// hooks (game::editable_save / store_edited_save), disc-free on the synthetic world
// (gtmode_synth.h).

#include "test_framework.h"

#include "gtmode_synth.h"

#include "base/file.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"
#include "game/save_edit.h"
#include "game/save_folder.h"
#include "game/save_library.h"
#include "sim/engine_condition.h"

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

using namespace gt3r;
using namespace gt3r::game;
namespace synth = gt3r::test::gtsynth;
namespace w = gt3r::test::gtsynth::world;

namespace {

std::shared_ptr<GtData> world_data() {
    auto d = std::make_shared<GtData>();
    CHECK(d->load(synth::gtmode_reader()));
    return d;
}

void set_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void unset_env(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

// A GT-mode session on the synthetic world playing the save at `path` (GT3R_GTMODE_SAVE, saving
// on); the module and the variables are put back afterwards.
class Session {
public:
    explicit Session(const std::string& path) {
        for (size_t i = 0; i < 2; ++i)
            if (const char* old = std::getenv(kVars[i])) saved_[i] = old;
        if (path.empty()) unset_env("GT3R_GTMODE_SAVE");
        else set_env("GT3R_GTMODE_SAVE", path.c_str());
        unset_env("GT3R_GTMODE_NOSAVE");
        reset_gt_mode_menu_for_tests();
        CHECK(ensure_gt_mode_session(synth::gtmode_reader()) && gt_mode_session());
    }
    ~Session() {
        reset_gt_mode_menu_for_tests();
        for (size_t i = 0; i < 2; ++i) {
            if (saved_[i]) set_env(kVars[i], saved_[i]->c_str());
            else unset_env(kVars[i]);
        }
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

private:
    static constexpr const char* kVars[2] = {"GT3R_GTMODE_SAVE", "GT3R_GTMODE_NOSAVE"};
    std::optional<std::string> saved_[2];
};

} // namespace

// add_car: stock, unpaid, not a prize, newest first; the first car rides; the paint is clamped
// to the model's list; a full garage takes none. remove_car keeps the same ride car.
TEST(save_edit_garage) {
    GtMode gt(world_data());
    GameState& s = gt.state();
    CHECK(gt.add_car(w::kCoupe, 5) == 0); // the coupe has 2 paints
    CHECK(s.garage.size() == 1 && s.garage[0].car == w::kCoupe && s.garage[0].color == 1);
    CHECK(s.ride == 0 && s.credits == w::kStartCredits && s.prize_cars == 0 && s.garage[0].origin.empty());
    CHECK(s.garage[0].cond.engine_wear_m == -300000 && s.garage[0].parts == gt.make_car(w::kCoupe)->parts);
    CHECK(gt.add_car(w::kRacer, 0) == 0); // prize-only cars too
    CHECK(s.garage[0].car == w::kRacer && s.ride == 1 && s.garage[1].serial < s.garage[0].serial);
    CHECK(gt.add_car("no_such_car", 0) == -1 && s.garage.size() == 2);
    gt.remove_car(0);
    CHECK(s.garage.size() == 1 && s.ride == 0 && s.garage[0].car == w::kCoupe);
    gt.remove_car(0);
    CHECK(s.garage.empty() && s.ride == -1);
    gt.remove_car(3); // (none: nothing)
    while (int(s.garage.size()) < kMaxGarageCars) CHECK(gt.add_car(w::kWagon, 0) == 0);
    CHECK(gt.add_car(w::kWagon, 0) == -1 && int(s.garage.size()) == kMaxGarageCars);
}

// Wins never exceed races.
TEST(save_edit_counts) {
    GameState s;
    set_races(s, 10);
    set_wins(s, 4);
    CHECK(s.races == 10 && s.wins == 4);
    set_races(s, 3);
    CHECK(s.races == 3 && s.wins == 3);
    set_wins(s, 7);
    CHECK(s.races == 7 && s.wins == 7);
    set_races(s, kEditMaxCount + 5);
    CHECK(s.races == kEditMaxCount);
}

// A medal's best time: kept while it earns that medal, else the medal's limit (which earns it);
// no medal clears the record. The licence card follows the licence; the award bit is set.
TEST(save_edit_license_medals) {
    GtMode gt(world_data());
    GameState& s = gt.state();
    CHECK(license_test_code(gt, 0, 0) == "L0B0001" && license_test_code(gt, 0, 7) == "L0B0008");
    CHECK(license_test_code(gt, 3, 2) == "LIA0003"); // (not in the catalog: the usual form)
    set_license_medal(gt, 0, 0, Medal::Silver);
    const LicenseTestRecord& r = s.license_tests[0];
    CHECK(r.medal == Medal::Silver && r.best_time == 32.5 && gt.judge("L0B0001", true, r.best_time) == Medal::Silver);
    CHECK(s.arcade.awards & (0x20000u << int(Medal::Silver)));
    set_license_medal(gt, 0, 0, Medal::Bronze); // 32.5 s earns silver: the bronze limit
    CHECK(r.medal == Medal::Bronze && r.best_time == 35.0);
    s.license_tests[0].best_time = 34.0; // earns bronze: kept
    set_license_medal(gt, 0, 0, Medal::Bronze);
    CHECK(r.best_time == 34.0);
    set_license_medal(gt, 0, 0, Medal::Gold);
    CHECK(r.medal == Medal::Gold && r.best_time == 30.0);
    CHECK(!gt.license_held(0) && !(s.trophy_flags & 1u));
    for (int t = 1; t < kTestsPerLicense; ++t) set_license_medal(gt, 0, t, Medal::Gold);
    CHECK(gt.license_all_gold(0) && (s.trophy_flags & 1u));
    set_license_medal(gt, 0, 4, Medal::None);
    CHECK(s.license_tests[4].medal == Medal::None && s.license_tests[4].best_time < 0);
    CHECK(!gt.license_held(0) && !(s.trophy_flags & 1u));
    set_every_license_medal(gt, Medal::Gold);
    for (int l = 0; l < kLicenseCount; ++l) CHECK(gt.license_all_gold(l) && (s.trophy_flags & (1u << l)));
    set_every_license_medal(gt, Medal::None);
    for (const LicenseTestRecord& t : s.license_tests) CHECK(t.medal == Medal::None && t.best_time < 0);
    CHECK(s.trophy_flags == 0);
}

// Race results: a place, cleared, every slot won (the championship title too), all cleared.
TEST(save_edit_race_results) {
    GtMode gt(world_data());
    GameState& s = gt.state();
    const RaceSeries* champ = gt.data().catalog.series_for("Gsynch_n_0501");
    CHECK(champ && championship_code(*champ) == "Gsynch_n_0500");
    set_race_best(s, "Gsyn_e_0001", 2);
    CHECK(s.best_position("Gsyn_e_0001") == 2);
    set_race_best(s, "Gsyn_e_0001", kNoPosition);
    CHECK(s.race_best.empty());
    win_every_race(gt);
    CHECK(gt.all_races_won() && gt.league_complete("beginner") && gt.league_complete("amateur"));
    CHECK(s.wins == 0 && s.credits == w::kStartCredits && s.garage.empty()); // nothing else changes
    clear_race_results(s);
    CHECK(s.race_best.empty() && gt.completion() == 0);
}

// The prize cars results set by hand have earned (public issue 210): none until a set's
// condition holds; a series all won, a championship won, a licence all gold and the whole game
// each give their car once, rolled as a check rolls it; a full garage takes none and they stay
// earned; a set the game already gave is not earned again.
TEST(save_edit_earned_prizes) {
    const std::shared_ptr<GtData> data = world_data();
    GtMode gt(data);
    GameState& s = gt.state();
    CHECK(gt.earned_prizes().empty() && gt.award_earned_prizes().empty());
    set_race_best(s, "Gsyn_e_0001", 0);
    CHECK(gt.earned_prizes().empty()); // one of the series' two races
    set_race_best(s, "Gsyn_e_0002", 0);
    std::vector<const PrizeSet*> due = gt.earned_prizes();
    CHECK(due.size() == 1 && due[0]->name == "Gsyn_e_0000");
    {
        // The same car and (a fixed colour) paint as the series' own check, its last race won.
        GtMode check(data);
        check.state().race_best["Gsyn_e_0001"] = 0;
        check.record_race("Gsyn_e_0002", 0);
        std::vector<int> got = gt.award_earned_prizes();
        CHECK(got.size() == 1 && s.garage.size() == 1 && check.state().garage.size() == 1);
        CHECK(s.garage[0].car == w::kRacer && s.garage[0].color == check.state().garage[0].color);
        CHECK(s.garage[0].origin == "Gsyn_e_0000" && gt.last_prize_rolls().size() == 1);
    }
    CHECK(s.prizes_given.count("Gsyn_e_0000") && s.prize_cars == 1 && s.ride == 0);
    CHECK(gt.earned_prizes().empty() && gt.award_earned_prizes().empty() && s.garage.size() == 1);
    // The championship, a licence all gold and (every result won) the whole game: in the gcf's order.
    set_every_license_medal(gt, Medal::Gold);
    win_every_race(gt);
    due = gt.earned_prizes();
    CHECK(due.size() == 3 && due[0]->name == "Gsynch_n_0500" && due[1]->name == "L0B0000" &&
          due[2]->name == "gtmode_complete");
    // A full garage: nothing given, still earned.
    GtMode full(data);
    full.state() = s;
    while (int(full.state().garage.size()) < kMaxGarageCars) CHECK(full.add_car(w::kWagon, 0) == 0);
    CHECK(full.award_earned_prizes().empty() && full.take_prizes_refused() == 3 && full.earned_prizes().size() == 3);
    std::vector<int> got = gt.award_earned_prizes();
    CHECK(got.size() == 3 && s.garage.size() == 4 && s.prize_cars == 4 && gt.take_prizes_refused() == 0);
    CHECK(s.garage[size_t(got[0])].origin == "Gsynch_n_0500" && s.garage[size_t(got[1])].origin == "L0B0000");
    CHECK(s.garage[size_t(got[2])].origin == "gtmode_complete" && s.garage[size_t(got[2])].car == w::kCoupe);
    CHECK(gt.earned_prizes().empty());
    // Results cleared and set again: the sets were given, nothing more.
    clear_race_results(s);
    win_every_race(gt);
    CHECK(gt.earned_prizes().empty() && gt.award_earned_prizes().empty() && s.garage.size() == 4);
    // Not with prize cars off (a copy of the game).
    GtMode copy(data);
    copy.set_prize_cars(false);
    win_every_race(copy);
    CHECK(copy.earned_prizes().size() == 3 && copy.award_earned_prizes().empty() && copy.state().garage.empty());
}

// Every arcade course group (SINGLE_RACE levels 0 and 1: level 2) and car level open; an open
// game stays as open as it is.
TEST(save_edit_arcade) {
    GtMode gt(world_data());
    CHECK(arcade_course_level_max(gt.data()) == 2);
    open_arcade(gt);
    const ArcadeProgress& a = gt.state().arcade;
    CHECK(a.course_level == 2 && gt.arcade_course_open("syn_hill"));
    for (bool f : a.car_flags) CHECK(f);
    for (int k = 1; k <= kArcadeCarLevels; ++k) CHECK(gt.arcade_car_level_open(k));
}

// The engine and oil states, the odometer in the data set's unit.
TEST(save_edit_condition) {
    for (int k = 0; k < kEngineStates; ++k) CHECK(engine_state(engine_wear(EngineState(k))) == EngineState(k));
    CHECK(engine_state(-200000) == EngineState::New && engine_state(250000) == EngineState::RunIn);
    CHECK(engine_state(580000) == EngineState::Worn);
    CHECK(GtMode::engine_factor({0, engine_wear(EngineState::New), 0}) < 1);
    CHECK(GtMode::engine_factor({0, engine_wear(EngineState::RunIn), 0}) == 1);
    for (OilState o : {OilState::Fresh, OilState::Used}) CHECK(oil_state(oil_value(o)) == o);
    CHECK(GtMode::oil_age(oil_value(OilState::Fresh)) == 0 && GtMode::oil_age(oil_value(OilState::Used)) == 1);
    const std::shared_ptr<GtData> data = world_data();
    const GtData& d = *data; // US English: miles
    CHECK(d.imperial());
    CHECK(odometer_units(d, 1609.344 * 12 + 5) == 12 && odometer_metres(d, 12) == 1609.344 * 12);
    CHECK(odometer_metres(d, odometer_units_max(d)) <= double(sim::kOdometerMax) * 2);
}

// A car saved without the Normal of its empty stock slots gets it when the save loads, and can
// go back to stock (public issue 215).
TEST(save_load_owns_stock_goods) {
    const std::string path = test::temp_path("save_stock_goods.sav").string();
    GtMode gt(world_data());
    gt.state().credits = 1000000;
    CHECK(gt.buy_car(w::kCoupe) == 0);
    std::bitset<88> want = gt.state().garage[0].owned;
    want.set(37);
    gt.state().garage[0].owned.reset();
    gt.state().garage[0].owned.set(37);
    CHECK(write_save(path, gt.state()));
    Session session(path);
    GtMode& game = gt_mode_session()->gt();
    CHECK(game.state().garage.size() == 1 && game.state().garage[0].owned == want);
    CHECK(game.fit_part(40)); // the NA tune's Normal, which the car has no part for
}

// The save being played is edited as the game has it (not its file), and the game takes the
// stored edit; another save is read from and written to its file.
TEST(save_edit_session_saves) {
    const std::string playing = test::temp_path("save_edit_playing.sav").string();
    const std::string other = test::temp_path("save_edit_other.sav").string();
    Session session(playing);
    GtModeSession& gs = *gt_mode_session();
    CHECK(gs.save_path() == playing);
    gs.gt().state().credits = 1234; // a change the file has not seen yet
    std::optional<GameState> st = editable_save(playing);
    CHECK(st && st->credits == 1234);
    st->credits = 5678;
    CHECK(store_edited_save(playing, *st));
    CHECK(gs.gt().state().credits == 5678);
    std::optional<GameState> file = read_save(playing);
    CHECK(file && file->credits == 5678);

    GameState g;
    g.credits = 42;
    CHECK(write_save(other, g));
    std::string err;
    std::optional<GameState> o = editable_save(other, &err);
    CHECK(o && o->credits == 42);
    o->day = 77;
    CHECK(store_edited_save(other, *o));
    CHECK(read_save(other)->day == 77 && gs.gt().state().credits == 5678 && gs.gt().state().day != 77);
    CHECK(!editable_save(test::temp_path("save_edit_none.sav").string(), &err));
    CHECK(!select_saved_game(other, err)); // the session has a fixed path
    CHECK(gs.save_path() == playing && gs.gt().state().credits == 5678);
}

// The launcher changes both the live GT Mode session and the next game's
// default. Failed reads and disabled saves leave the current game intact.
TEST(save_edit_launcher_selection) {
    const auto dir = test::temp_dir("launcher_saves");
    set_save_folder(dir.string());
    {
        Session session("");
        auto& gs = *gt_mode_session();
        auto& library = save_library();
        std::string other, error;
        const std::string original = gs.save_path();
        gs.gt().state().credits = 5678;
        GameState second;
        second.credits = 42;
        CHECK(library.create(second, "Second", &other, &error));
        set_env("GT3R_GTMODE_NOSAVE", "1");
        CHECK(!select_saved_game(other, error));
        CHECK(gs.save_path() == original && gs.gt().state().credits == 5678);
        unset_env("GT3R_GTMODE_NOSAVE");
        CHECK(select_saved_game(other, error));
        CHECK(gs.save_path() == other && gs.gt().state().credits == 42);
        CHECK(current_save_path() == other);
        const auto first = read_save(original);
        CHECK(first && first->credits == 5678);
        gs.gt().state().credits = 75;
        CHECK(select_saved_game(other, error));
        CHECK(gs.gt().state().credits == 75);
        const auto damaged = library.dir() + "Broken.sav";
        CHECK(write_host_file(damaged, Bytes{1, 2, 3}));
        CHECK(!select_saved_game(damaged, error));
        CHECK(!error.empty() && current_save_path() == other && gs.gt().state().credits == 75);
        CHECK(select_saved_game(original, error));
        CHECK(current_save_path() == original && gs.gt().state().credits == 5678);
        const auto kept = read_save(other);
        CHECK(kept && kept->credits == 75);
    }
    set_save_folder("");
    std::filesystem::remove_all(dir);
}
