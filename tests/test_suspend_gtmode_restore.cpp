// GT Mode career reconstruction tests on the invented GT-mode world (gtmode_synth.h): real
// sessions and save files, no disc. These prove the capture hash/delta contract and the live-session
// acceptance/rejection matrix before any menu or exact-race integration is trusted.

#include "test_framework.h"

#include "gtmode_synth.h"

#include "base/file.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"
#include "menu/flow/game_flow.h"
#include "menu/flow/game_hooks.h"
#include "menu/flow/gt_mode_hooks.h"
#include "race/suspend_gt_mode.h"

#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace gt3r;
namespace synth = gt3r::test::gtsynth;
namespace w = gt3r::test::gtsynth::world;

namespace {

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

void unset_env(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

class SyntheticGtWorld {
public:
    SyntheticGtWorld(const char* name) : save_path((test::temp_dir(name) / "gtmode.sav").string()), read(synth::gtmode_reader()) {
        for (const char* v : {"GT3R_GTMODE_SAVE", "GT3R_GTMODE_NOSAVE"}) {
            const char* old = std::getenv(v);
            saved.push_back(old ? std::optional<std::string>(old) : std::nullopt);
        }
        unset_env("GT3R_GTMODE_NOSAVE");
        set_env("GT3R_GTMODE_SAVE", save_path);
        game::reset_gt_mode_menu_for_tests();
        menu::flow::take_game_result();
        game::install_gt_mode_menu();
    }
    ~SyntheticGtWorld() {
        game::reset_gt_mode_menu_for_tests();
        menu::flow::take_game_result();
        const char* names[] = {"GT3R_GTMODE_SAVE", "GT3R_GTMODE_NOSAVE"};
        for (size_t i = 0; i < saved.size(); ++i) {
            if (saved[i]) set_env(names[i], *saved[i]);
            else unset_env(names[i]);
        }
    }

    bool open_session() {
        if (!game::ensure_gt_mode_session(read)) return false;
        return game::gt_mode_session() != nullptr;
    }

    // A deterministic-enough base career for one test process: the synthetic coupe bought with the
    // new game's credits, written as the on-disk save. The absolute rng value does not matter; every
    // hash is captured from this state rather than assumed.
    bool make_base_career() {
        if (!open_session()) return false;
        game::GtModeSession* s = game::gt_mode_session();
        if (s->gt().state().garage.empty()) {
            const int index = s->gt().buy_car(w::kCoupe, 0);
            if (index < 0) return false;
            s->gt().ride(index);
        }
        std::string err;
        return game::write_save(save_path, s->gt().state(), &err);
    }

    game::GameState disk_state() {
        std::string err;
        std::optional<game::GameState> out = game::read_save(save_path, &err);
        return out ? *out : game::GameState{};
    }

    void write_disk(const game::GameState& state) {
        std::string err;
        CHECK(game::write_save(save_path, state, &err));
    }

    std::string save_path;
    game::GtData::Reader read;

private:
    std::vector<std::optional<std::string>> saved;
};

menu::flow::GameRequest free_run_request() {
    menu::flow::GameRequest r;
    r.mode = "go_free_run";
    r.race_code = "ATAF0001";
    r.event = r.race_code;
    r.course = "syn_ring";
    r.car = w::kCoupe;
    r.garage_car = 0;
    return r;
}

bool capture_free_run(sim::exact::suspend::LaunchMetadata& launch, const menu::flow::GameRequest& request) {
    launch = race::suspend::launch_metadata_from_request(request, {});
    std::string err;
    return race::suspend::fill_career_capture(launch, request, &err);
}

void add_scoped_free_run_delta(game::GtModeSession& s) {
    s.gt().state().day += 1;
    s.gt().tick_random();
    if (game::GarageCar* car = s.gt().state().ride_car()) {
        car->cond.dirt = 0.4f;
        car->cond.odometer_m += 321;
    }
    game::RankEntry row;
    row.value = 61.25;
    row.car = w::kCoupe;
    row.day = s.gt().state().day;
    row.name = s.gt().state().player_name;
    row.stamp = 77;
    s.gt().state().rankings["ct:syn_ring"].push_back(row);
}

} // namespace

TEST(suspend_gtmode_restore_reuses_matching_live_session) {
    SyntheticGtWorld world("suspend_gt_restore_reuse");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    add_scoped_free_run_delta(*s);
    sim::exact::suspend::LaunchMetadata launch;
    CHECK(capture_free_run(launch, free_run_request()));
    if (launch.career_delta_lines.empty()) return;

    const std::string before = game::save_to_text(s->gt().state());
    std::string err;
    CHECK(race::suspend::restore_career(launch, world.read, &err));
    CHECK(game::save_to_text(s->gt().state()) == before);
}

TEST(suspend_gtmode_restore_constructs_session_after_cold_start) {
    SyntheticGtWorld world("suspend_gt_restore_cold");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    add_scoped_free_run_delta(*s);
    sim::exact::suspend::LaunchMetadata launch;
    CHECK(capture_free_run(launch, free_run_request()));

    const std::string suspended = game::save_to_text(s->gt().state());
    // Cold resume: no menu/session object exists. The disk save is still the capture-time base;
    // reconstruction applies the scoped delta to temporary state, proves its hash, then installs it.
    game::reset_gt_mode_menu_for_tests();
    CHECK(game::gt_mode_session() == nullptr);
    CHECK(game::ensure_gt_mode_session(world.read));
    s = game::gt_mode_session();
    CHECK(s != nullptr);
    if (s) s->gt().tick_random();
    std::string err;
    CHECK(race::suspend::restore_career(launch, world.read, &err));
    s = game::gt_mode_session();
    CHECK(s != nullptr);
    if (s) CHECK(game::save_to_text(s->gt().state()) == suspended);

    // The cold menu shell attaches its GT-mode control after this reconstruction. The validated
    // resume marks that session to survive exactly that first attach; otherwise the attach would
    // reload the base save and silently discard the scoped race-visit state.
    game::retain_gt_mode_session_once(); // (the Suspended race page, pushing the menus)
    menu::flow::GameFlow flow(world.read, "US");
    flow.start();
    s = game::gt_mode_session();
    CHECK(s != nullptr);
    if (s) CHECK(game::save_to_text(s->gt().state()) == suspended);
}

TEST(suspend_gtmode_restore_rejects_changed_disk_save) {
    SyntheticGtWorld world("suspend_gt_restore_disk_changed");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    add_scoped_free_run_delta(*s);
    sim::exact::suspend::LaunchMetadata launch;
    CHECK(capture_free_run(launch, free_run_request()));

    game::GameState changed = world.disk_state();
    changed.credits += 10;
    world.write_disk(changed);
    const std::string live_before = game::save_to_text(s->gt().state());
    std::string err;
    CHECK(!race::suspend::restore_career(launch, world.read, &err));
    CHECK(err.find("career") != std::string::npos);
    // Validation failed before mutating the live session.
    CHECK(game::save_to_text(s->gt().state()) == live_before);
}

TEST(suspend_gtmode_restore_rejects_divergent_unsaved_live_state) {
    SyntheticGtWorld world("suspend_gt_restore_divergent");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    add_scoped_free_run_delta(*s);
    sim::exact::suspend::LaunchMetadata launch;
    CHECK(capture_free_run(launch, free_run_request()));

    // Neither the capture-time live state nor the base save: resuming would discard unsaved career
    // progress outside the checkpoint's scoped race-visit delta, so it must refuse.
    s->gt().state().credits += 500;
    std::string err;
    CHECK(!race::suspend::restore_career(launch, world.read, &err));
    CHECK(err.find("differs") != std::string::npos);
}

TEST(suspend_gtmode_restore_license_immediate_save_shape) {
    SyntheticGtWorld world("suspend_gt_restore_license");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;

    // The licence finish has already written its medal to disk, but the live game still represents
    // the pre-result state. This is the one sanctioned base/live divergence; GLCH carries an explicit
    // absence for the slot and the result pipeline records the medal after the resumed run.
    game::GameState disk = s->gt().state();
    disk.license_tests[0] = {game::Medal::Silver, 43.25};
    world.write_disk(disk);
    menu::flow::GameRequest r;
    r.mode = "go_license";
    r.race_code = "L0B0001";
    r.event = r.race_code;
    r.course = "syn_pad";
    sim::exact::suspend::LaunchMetadata launch = race::suspend::launch_metadata_from_request(r, {});
    std::string err;
    const std::string live = game::save_to_text(s->gt().state());
    const bool captured = race::suspend::fill_career_capture(launch, r, &err);
    CHECK(captured);
    if (!captured) return;
    CHECK(race::suspend::restore_career(launch, world.read, &err));
    CHECK(game::save_to_text(s->gt().state()) == live);
    CHECK(s->gt().state().license_tests[0].medal == game::Medal::None);
}

TEST(suspend_gtmode_no_save_capture_is_explicitly_ineligible) {
    SyntheticGtWorld world("suspend_gt_restore_nosave");
    CHECK(world.open_session());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    // No base save was written. A new game's hardware-seeded rng cannot be reconstructed after a
    // cold start, so capture must refuse rather than guess or fork career state.
    sim::exact::suspend::LaunchMetadata launch;
    std::string err;
    CHECK(!race::suspend::fill_career_capture(launch, free_run_request(), &err));
    CHECK(!host_path_exists(world.save_path));
}


namespace {

void settle_flow(menu::flow::GameFlow& f) {
    for (int i = 0; i < 300; ++i) {
        if (!f.switching() && f.controller() && !f.controller()->busy()) break;
        f.tick(0);
    }
    f.tick(0);
}

void confirm_flow(menu::flow::GameFlow& f) {
    f.tick(menu::flow::key_bit(menu::flow::MenuKey::Confirm));
    f.tick(0);
    settle_flow(f);
}

menu::flow::GameResult championship_win(const menu::flow::GameRequest& r) {
    menu::flow::GameResult out;
    out.mode = r.mode;
    out.race_code = r.race_code;
    out.event = r.event;
    out.course = r.course;
    out.finished = true;
    out.started = true;
    out.position = 1;
    out.cars = int(r.opponents.size()) + 1;
    out.order.push_back(-1);
    for (size_t i = 0; i < r.opponents.size(); ++i) out.order.push_back(int(i));
    out.opponent_paints = r.opponent_paints;
    return out;
}

} // namespace

TEST(suspend_gtmode_cold_armed_flow_consumes_game_result) {
    SyntheticGtWorld world("suspend_gt_flow_result");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    // This is the screen bridge's exact cold-resume shape: the menu flow exists, then the validated
    // suspended race is armed underneath it without a take_request() launch having occurred.
    menu::flow::GameFlow flow(world.read, "US");
    flow.start();
    settle_flow(flow);
    s = game::gt_mode_session();
    CHECK(s != nullptr);
    if (!s) return;
    const s64 credits = s->gt().state().credits;
    menu::flow::GameRequest armed;
    armed.mode = "go_race";
    armed.race_code = armed.event = "Gsyn_e_0001";
    armed.menu_return_set = "gt_mode", armed.menu_return_page = "map";
    flow.arm_suspended_game(armed);
    CHECK(flow.waiting_for_game());

    menu::flow::GameResult r;
    r.mode = "go_race";
    r.race_code = r.event = "Gsyn_e_0001";
    r.course = "syn_ring";
    r.finished = true;
    r.started = true;
    r.position = 1;
    r.cars = 6;
    menu::flow::post_game_result(r);
    flow.game_finished();
    settle_flow(flow);

    CHECK(!flow.waiting_for_game());
    CHECK(s->gt().state().credits > credits); // on_result ran: the ordinary prize pipeline, not a shell shortcut
    CHECK(s->gt().state().best_position("Gsyn_e_0001") == 0);
}

// The arcade's races go into the same saved game. They do not end a suspended GT Mode race, and it keeps what they added.
TEST(suspend_gtmode_restore_keeps_arcade_progress_since) {
    SyntheticGtWorld world("suspend_gt_restore_arcade_since");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    CHECK(s->gt().buy_car(w::kCoupe, 0) >= 0 || s->gt().state().garage.size() >= 1);
    world.write_disk(s->gt().state());
    const int ride = s->gt().state().ride;
    add_scoped_free_run_delta(*s);
    const int day = s->gt().state().day;
    sim::exact::suspend::LaunchMetadata launch;
    menu::flow::GameRequest request = free_run_request();
    request.garage_car = ride;
    CHECK(capture_free_run(launch, request));
    if (launch.career_delta_lines.empty()) return;

    auto arcade = [&](game::GameState& st) {
        ++st.trophies;
        st.arcade.awards |= 0x1000;
        st.arcade.best[0] = 0;
        st.distance_m += 5000;
        st.player_name = "ARCADE";
        game::RankEntry row;
        row.value = 50;
        row.car = w::kCoupe;
        row.name = "ARCADE";
        st.rankings["at:AT010001"].push_back(row);
        st.rankings["ct:syn_hill"].push_back(row);
        for (int i = 0; i < int(st.garage.size()); ++i)
            if (i != ride) st.garage[size_t(i)].cond.odometer_m += 5000;
    };
    // Saved over the game as it was on disk at the suspend, and over the one in memory then, which an arcade race run in the
    // same sitting writes with its result.
    const game::GameState saved = world.disk_state(), live = s->gt().state();
    for (const game::GameState& from : {saved, live}) {
        game::GameState st = from;
        arcade(st);
        world.write_disk(st);
        CHECK(race::suspend::career_unchanged(launch, st));
        game::reset_gt_mode_menu_for_tests();
        std::string err;
        CHECK(race::suspend::restore_career(launch, world.read, &err));
        s = game::gt_mode_session();
        CHECK(s != nullptr);
        if (!s) return;
        const game::GameState& now = s->gt().state();
        CHECK(int(now.day) == day && now.ride == ride);
        CHECK(now.trophies == st.trophies && now.arcade.best[0] == 0u && now.distance_m == st.distance_m);
        CHECK(now.player_name == "ARCADE" && now.rankings.at("at:AT010001").size() == st.rankings.at("at:AT010001").size());
        CHECK(now.rankings.count("ct:syn_hill") == 1 && now.rankings.at("ct:syn_ring").size() == live.rankings.at("ct:syn_ring").size());
    }

    // What GT Mode changes does end it, and so does the suspended race's own car or ranking.
    auto changed = [&](const std::function<void(game::GameState&)>& change) {
        game::GameState st = saved;
        change(st);
        return !race::suspend::career_unchanged(launch, st);
    };
    CHECK(!changed([](game::GameState&) {}));
    CHECK(changed([](game::GameState& st) { st.credits -= 1; }));
    CHECK(changed([](game::GameState& st) { ++st.races; }));
    CHECK(changed([](game::GameState& st) { ++st.day; ++st.day; }));
    CHECK(changed([&](game::GameState& st) { st.garage[size_t(ride)].cond.odometer_m += 1; }));
    CHECK(changed([](game::GameState& st) { st.garage[0].color += 1; }));
    CHECK(changed([](game::GameState& st) { st.license_tests[0] = {game::Medal::Gold, 40}; }));
    CHECK(changed([](game::GameState& st) { st.rankings["ct:syn_ring"].push_back({}); }));
}

TEST(suspend_gtmode_which_races_end_a_suspended_one) {
    sim::exact::suspend::LaunchMetadata launch;
    launch.mode = "single_race";
    launch.garage_car = 2;
    menu::flow::GameRequest r;
    r.mode = "single_race";
    r.garage_car = 2;
    CHECK(!race::suspend::moves_career_on(launch, r)); // a race of no saved game
    launch.base_save_existed = 1;
    launch.career_delta_lines = {"S ride 0"};
    CHECK(race::suspend::moves_career_on(launch, r));
    r.garage_car = 0; // GT Mode's car, whose record the race puts back
    CHECK(race::suspend::moves_career_on(launch, r));
    r.garage_car = 1;
    CHECK(!race::suspend::moves_career_on(launch, r));
    r.garage_car = -1;
    CHECK(!race::suspend::moves_career_on(launch, r));
    r.mode = "free_run", r.course = "syn_ring";
    CHECK(!race::suspend::moves_career_on(launch, r));
    launch.mode = "go_free_run", launch.course = "syn_ring"; // one ranking for both
    CHECK(race::suspend::moves_career_on(launch, r));
    r.practice = true;
    CHECK(!race::suspend::moves_career_on(launch, r));
    r = {};
    r.mode = "go_race";
    CHECK(race::suspend::moves_career_on(launch, r));
}

// The title's GT Mode item waits while its caller asks about a suspended race.
TEST(suspend_gtmode_title_item_waits_for_the_question) {
    SyntheticGtWorld world("suspend_gt_title_question");
    CHECK(world.make_base_career());
    menu::flow::GameFlow flow(world.read, "US");
    flow.start();
    settle_flow(flow);
    int asked = 0;
    flow.hold_gt_mode = [&] { return ++asked == 1; };
    auto choose_gt_mode = [&] {
        for (size_t i = 0; flow.controller() && i < 8; ++i) {
            const auto* f = flow.controller()->focused();
            if (f && f->flow && f->flow->action == "go_sitemap") break;
            flow.tick(menu::flow::key_bit(menu::flow::MenuKey::Down));
            settle_flow(flow);
        }
        confirm_flow(flow);
        settle_flow(flow);
    };
    choose_gt_mode();
    CHECK(asked == 1 && flow.on_title_page());
    flow.enter_gt_mode();
    settle_flow(flow);
    CHECK(asked == 1 && flow.control() == "gt_mode" && flow.controller()->page_name() == "map");
}

// An arcade race resumed after the game was closed: its win counts for its course and difficulty, as one the menus started.
TEST(suspend_arcade_cold_armed_flow_counts_the_win) {
    SyntheticGtWorld world("suspend_arcade_flow_result");
    CHECK(world.make_base_career());
    menu::flow::GameFlow flow(world.read, "US");
    flow.start();
    settle_flow(flow);
    game::GtModeSession* s = game::gt_mode_session();
    CHECK(s != nullptr);
    if (!s) return;
    const auto trophies = s->gt().state().trophies;
    const auto best = s->gt().state().arcade.best;
    menu::flow::GameRequest launched;
    launched.mode = "single_race";
    launched.race_code = "AEAC0001";
    launched.course = "syn_ring";
    launched.menu_return_set = "arcade", launched.menu_return_page = "ar/top";
    // Through the checkpoint's launch chunk, as a resume brings it.
    const menu::flow::GameRequest armed =
        race::suspend::request_from_launch_metadata(race::suspend::launch_metadata_from_request(launched, {}));
    CHECK(armed.menu_return_set == "arcade" && armed.course == "syn_ring");
    flow.arm_suspended_game(armed);

    menu::flow::GameResult r; // (without its course: the flow's, as for any arcade race)
    r.mode = "single_race";
    r.race_code = "AEAC0001";
    r.finished = r.started = true;
    r.position = 1;
    r.cars = 6;
    menu::flow::post_game_result(r);
    flow.game_finished();
    settle_flow(flow);

    CHECK(!flow.waiting_for_game() && flow.control() != "gt_mode");
    CHECK(s->gt().state().trophies == trophies + 1);
    int improved = 0; // the one course it was raced on, now with a win
    for (size_t i = 0; i < best.size(); ++i)
        if (s->gt().state().arcade.best[i] != best[i]) {
            ++improved;
            CHECK(s->gt().state().arcade.best[i] == 0);
        }
    CHECK(improved == 1);
}

TEST(suspend_gtmode_cold_armed_flow_chains_championship_round) {
    SyntheticGtWorld world("suspend_gt_flow_championship");
    CHECK(world.make_base_career());
    game::GtModeSession* s = game::gt_mode_session();
    if (!s) return;
    menu::flow::GameFlow flow(world.read, "US");
    flow.start();
    settle_flow(flow);
    s = game::gt_mode_session();
    CHECK(s != nullptr);
    if (!s) return;
    CHECK(s->gt().start_championship("Gsynch_n_0501"));

    const menu::flow::GtModeHooks& h = menu::flow::gt_mode_hooks();
    menu::flow::GameRequest first;
    first.mode = "go_race";
    CHECK(h.prepare_request != nullptr);
    h.prepare_request(first);
    CHECK(first.race_code == "Gsynch_n_0501" && first.champ_round == 1);
    game::restore_suspended_race_request(first); // what make_suspended_gt3menu_screen does before arming
    first.menu_return_set = "gt_mode", first.menu_return_page = "map";
    flow.arm_suspended_game(first);
    menu::flow::post_game_result(championship_win(first));
    flow.game_finished();
    settle_flow(flow);

    // The first round's prize presentation comes before the chain, exactly as for a menu-launched race.
    for (int i = 0; i < 300; ++i) flow.tick(0);
    confirm_flow(flow);
    std::optional<menu::flow::GameRequest> next;
    for (int i = 0; i < 120 && !next; ++i) {
        next = flow.take_request();
        if (!next) flow.tick(0);
    }
    CHECK(next.has_value());
    if (next) {
        CHECK(next->race_code == "Gsynch_n_0502");
        CHECK(next->champ_round == 2 && next->champ_rounds == 2 && next->champ_last);
        CHECK(next->opponents == first.opponents);
    }
}
