// The tyre wear multiplier setting (ours: Settings > General > Simulation mode > Tyre wear): the
// config values and which races it applies to.

#include "test_framework.h"

#include "base/config.h"
#include "game/gt_mode.h"
#include "menu/flow/options.h"

#include <cstdlib>
#include <string>
#include <utility>

using namespace gt3r;

TEST(tyre_wear_config_values) {
    IniDocument cfg;
    CHECK(menu::flow::option_tyre_wear_x(&cfg) == 0); // missing key -> 0 (By event)
    for (const char* v : {"0", "1", "2", "4", "8"}) { // stored verbatim
        cfg.set("options", "tyre_wear_x", v);
        CHECK(menu::flow::option_tyre_wear_x(&cfg) == std::atoi(v));
    }
    // Hand-edited: clamped to 0..8, then snapped down to the nearest of 0/1/2/4/8.
    const std::pair<const char*, int> edited[] = {
        {"3", 2}, {"5", 4}, {"7", 4}, {"9", 8}, {"-2", 0}, {"abc", 0},
    };
    for (const auto& [value, want] : edited) {
        cfg.set("options", "tyre_wear_x", value);
        CHECK(menu::flow::option_tyre_wear_x(&cfg) == want);
    }
}

TEST(tyre_wear_scope) {
    CHECK(game::career_wear_x(5, "go_race", "Gff_e_0001", 8) == 8); // a series race
    CHECK(game::career_wear_x(5, "go_race", "E000001", 8) == 0);    // endurance keeps its own
    CHECK(game::career_wear_x(0, "go_race", "Gff_e_0001", 8) == 0); // time-limited (laps <= 0)
    CHECK(game::career_wear_x(5, "theater_replay", "Gff_e_0001", 8) == 0);
    CHECK(game::career_wear_x(5, "theater_demo", "Gff_e_0001", 8) == 0);
    CHECK(game::career_wear_x(5, "logger", "Gff_e_0001", 8) == 0);
    CHECK(game::career_wear_x(3, "go_license", "L0A0001", 8) == 0);
    CHECK(game::career_wear_x(1, "go_machine_test", "M1000", 8) == 0);
    CHECK(game::career_wear_x(5, "go_race", "Gff_e_0001", 0) == 0); // By event passthrough
}
