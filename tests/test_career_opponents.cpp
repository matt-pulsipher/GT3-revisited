// The opponents rule (ours: Expert mode > Opponents): which races it applies to and the field a game's rule draws.

#include "test_framework.h"

#include "game/gt_mode.h"
#include "gtmode_synth.h"

#include <memory>
#include <string>

using namespace gt3r;

TEST(career_opponents_scope) {
    // GT Mode races run exactly the chosen number of opponents: series and championship rounds (G...),
    // mod events (X...) and endurance (E...) too. Counts are opponents: a 6-car event has 5.
    CHECK(game::career_opponents(5, "go_race", "Gff_e_0001", 20) == 20);
    CHECK(game::career_opponents(5, "go_race", "Gff_e_0501", 8) == 8);
    CHECK(game::career_opponents(5, "go_race", "Xmy_events_sunday_morning_cup_0001", 20) == 20);
    CHECK(game::career_opponents(5, "go_race", "Efoo_0001", 20) == 20);
    // Arcade Single Race too.
    CHECK(game::career_opponents(5, "single_race", "AHST0001", 20) == 20);
    // Dirt keeps its event field: rally (D...) and arcade dirt (A?AD...).
    CHECK(game::career_opponents(5, "go_race", "Drally_0001", 20) == 5);
    CHECK(game::career_opponents(1, "single_race", "AEAD0001", 20) == 1);
    // The Preview shows the field the race will have.
    CHECK(game::career_opponents(5, "go_preview", "Gff_e_0001", 20) == 20);
    // Not an Expert race keeps its event field (Quick race's GT Mode events run as "single_race").
    CHECK(game::career_opponents(5, "single_race", "Gff_e_0001", 20) == 5);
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
    gt.state().expert.opponents = 20;
    game::set_expert_mode(true);
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "go_race").size()) == 20); // pool cars repeat
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "single_race").size()) == 5); // not a career run
    game::set_expert_mode(false); // the switch off: the game's rule is kept but not used
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "go_race").size()) == 5);
    game::set_expert_mode(true);
    gt.state().expert.opponents = 0;
    CHECK(int(gt.pick_opponents("Gsyn_e_0001", "go_race").size()) == 5); // Default: the event's own field
    game::set_expert_mode(false);
}
