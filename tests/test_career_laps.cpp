// The career race length setting (ours: Settings > General > Simulation mode > Race length): the multiplier's
// config values and which races it applies to (docs/superpowers/specs/2026-12-06-career-race-length-design.md).

#include "test_framework.h"

#include "base/config.h"
#include "game/gt_mode.h"
#include "menu/flow/options.h"

#include <cstdlib>
#include <string>

using namespace gt3r;

TEST(career_laps_config_values) {
    IniDocument cfg;
    CHECK(menu::flow::option_career_laps_x(&cfg) == 1);
    for (const char* v : {"1", "2", "4", "8"}) {
        cfg.set("options", "career_laps_x", v);
        CHECK(menu::flow::option_career_laps_x(&cfg) == std::atoi(v));
    }
    for (const char* v : {"0", "3", "16", "junk"}) { // snapped down to the nearest of 1/2/4/8
        cfg.set("options", "career_laps_x", v);
        const int want = std::string(v) == "3" ? 2 : std::string(v) == "16" ? 8 : 1;
        CHECK(menu::flow::option_career_laps_x(&cfg) == want);
    }
}

TEST(career_laps_scope) {
    // GT Mode races: series, championship rounds, rally and mod events (X… codes) multiply.
    CHECK(game::career_race_laps(5, "go_race", "Gff_e_0001", 4) == 20);
    CHECK(game::career_race_laps(5, "go_race", "Gff_e_0501", 8) == 40);
    CHECK(game::career_race_laps(3, "go_race", "Drally_0001", 2) == 6);
    CHECK(game::career_race_laps(3, "go_race", "Xmy_events_sunday_morning_cup_0001", 8) == 24);
    // Endurance (E…) keeps its laps.
    CHECK(game::career_race_laps(30, "go_race", "Efoo_0001", 8) == 30);
    // Not a career run: arcade / quick race, replays and theater demos, licences, machine tests.
    CHECK(game::career_race_laps(5, "single_race", "Gff_e_0001", 8) == 5);
    CHECK(game::career_race_laps(5, "theater_replay", "Gff_e_0001", 8) == 5);
    CHECK(game::career_race_laps(5, "theater_demo", "Gff_e_0001", 8) == 5);
    CHECK(game::career_race_laps(5, "logger", "Gff_e_0001", 8) == 5);
    CHECK(game::career_race_laps(3, "go_license", "L0A0001", 8) == 3);
    CHECK(game::career_race_laps(1, "go_machine_test", "M1000", 8) == 1);
    // A time-limited event has no laps to multiply.
    CHECK(game::career_race_laps(0, "go_race", "Gff_e_0001", 8) == 0);
}
