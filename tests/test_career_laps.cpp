// The race length rule (ours: Expert mode > Race length): which races the multiplier applies to (the values a save
// holds: test_expert_mode.cpp).

#include "test_framework.h"

#include "game/gt_mode.h"

#include <string>

using namespace gt3r;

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
