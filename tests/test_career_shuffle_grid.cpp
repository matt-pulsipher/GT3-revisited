// The shuffle grid rule (ours: Expert mode > Shuffle grid): which races draw their starting order at random.

#include "test_framework.h"

#include "game/gt_mode.h"

using namespace gt3r;

TEST(career_shuffle_grid_scope) {
    // On: GT Mode races and arcade Single Race (the same races career_no_rubber_band covers; a championship draws each
    // round's grid).
    CHECK(game::career_shuffle_grid("go_race", true));
    CHECK(game::career_shuffle_grid("single_race", true));
    CHECK(!game::career_shuffle_grid("go_race", false));
    CHECK(!game::career_shuffle_grid("single_race", false));
    // Everything else keeps its own grid.
    for (const char* mode : {"time_trial", "two_player_battle", "go_license", "go_machine_test", "go_preview",
                             "theater_replay", "theater_demo", "logger"})
        CHECK(!game::career_shuffle_grid(mode, true));
}
