// The opponents setting (ours: Settings > General > Simulation mode > Opponents): the config values and
// which races it applies to (docs/superpowers/specs/2026-12-06-opponents-setting-design.md).

#include "test_framework.h"

#include "base/config.h"
#include "game/gt_mode.h"
#include "gtmode_synth.h"
#include "menu/flow/options.h"

#include <cstdlib>
#include <memory>
#include <string>

using namespace gt3r;

TEST(career_opponents_config_values) {
    IniDocument cfg;
    CHECK(menu::flow::option_career_opponents(&cfg) == 0); // Default
    for (const char* v : {"6", "20", "31"}) {
        cfg.set("options", "career_opponents", v);
        CHECK(menu::flow::option_career_opponents(&cfg) == std::atoi(v));
    }
    cfg.set("options", "career_opponents", "5"); // a hand-edited count is honored
    CHECK(menu::flow::option_career_opponents(&cfg) == 5);
    cfg.set("options", "career_opponents", "32"); // clamped to the range
    CHECK(menu::flow::option_career_opponents(&cfg) == 31);
    cfg.set("options", "career_opponents", "-1");
    CHECK(menu::flow::option_career_opponents(&cfg) == 0);
    cfg.set("options", "career_opponents", "junk");
    CHECK(menu::flow::option_career_opponents(&cfg) == 0);
}

TEST(career_opponents_scope) {
    // GT Mode races run exactly the chosen number of opponents: series and championship rounds (G...),
    // mod events (X...) and endurance (E...) too. Counts are opponents: a 6-car event has 5.
    CHECK(game::career_opponents(5, "go_race", "Gff_e_0001", 20) == 20);
    CHECK(game::career_opponents(5, "go_race", "Gff_e_0501", 8) == 8);
    CHECK(game::career_opponents(5, "go_race", "Xmy_events_sunday_morning_cup_0001", 20) == 20);
    CHECK(game::career_opponents(5, "go_race", "Efoo_0001", 20) == 20);
    // Rally (D...) keeps its event field.
    CHECK(game::career_opponents(5, "go_race", "Drally_0001", 20) == 5);
    // Not a career run keeps its event field.
    CHECK(game::career_opponents(5, "single_race", "Gff_e_0001", 20) == 5);
    CHECK(game::career_opponents(5, "go_preview", "Gff_e_0001", 20) == 5);
    CHECK(game::career_opponents(5, "go_license", "L0A0001", 20) == 5);
    CHECK(game::career_opponents(5, "theater_replay", "Gff_e_0001", 20) == 5);
    // Default (0): the event's field everywhere.
    CHECK(game::career_opponents(5, "go_race", "Gff_e_0001", 0) == 5);
    // The chosen number rules even over a bigger event field (a mod with 19 opponents, chosen 8 -> 8).
    CHECK(game::career_opponents(19, "go_race", "Xmy_events_sunday_morning_cup_0001", 8) == 8);
}

TEST(career_opponents_field) {
    // The synthetic world (tests/gtmode_synth.h): Gsyn_e_0001 is a 6-car event with a 2-car pool,
    // so a field of 20 repeats its pool cars.
    auto data = std::make_shared<game::GtData>();
    CHECK(data->load(test::gtsynth::gtmode_reader()));
    game::GtMode gt(data);
    game::set_chosen_opponents(20);
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "go_race").size()) == 20); // pool cars repeat
    game::set_chosen_opponents(0);
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "go_race").size()) == 5); // the event's own field
    game::set_chosen_opponents(20);
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "single_race").size()) == 5); // not a career run
    game::set_chosen_opponents(0);
}
