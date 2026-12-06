// The catch-up rule (ours: Expert mode > Catch-up): which races lose their event's rubber band.

#include "test_framework.h"

#include "game/gt_mode.h"

using namespace gt3r;

TEST(career_catch_up_scope) {
    // Catch-up off on a career race: GT Mode series, championships, endurance, rally and mod events.
    CHECK(game::career_no_rubber_band("go_race", false));
    CHECK(!game::career_no_rubber_band("go_race", true));
    // Everything else keeps its event's catch-up.
    for (const char* mode : {"single_race", "go_license", "go_machine_test", "go_preview", "theater_replay",
                             "theater_demo", "logger"})
        CHECK(!game::career_no_rubber_band(mode, false));
}
