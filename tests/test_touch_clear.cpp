// Touch screens: the race display's corner blocks moved sideways clear of the on-screen controls
// (race/touch_clear.h). No game data.

#include "test_framework.h"

#include "race/touch_clear.h"

using gt3r::race::clear_sideways;

// A block moved left to a control's edge can still touch it by a rounding hair (1744.00598 + 300 - 293.99..
// + 4 comes to a hair past 1754.00598): the move is the same again, and the passes end there.
TEST(touch_clear_ends_at_a_rounding_hair) {
    const std::vector<SDL_FRect> parts{{1744.00598f, 900, 300, 120}};
    const std::vector<SDL_FRect> controls{{1754.00598f, 880, 200, 200}};
    const float s = clear_sideways(parts, controls, -1);
    CHECK(s > 293.99f && s < 294.01f);
}

// Two controls in a row: the block moves past both, either way; one under the block's bottom line does not
// move it; with two parts the wider move wins.
TEST(touch_clear_moves_past_each_control) {
    const std::vector<SDL_FRect> parts{{1000, 900, 300, 120}};
    const std::vector<SDL_FRect> row{{1200, 880, 200, 200}, {950, 880, 200, 200}};
    CHECK(clear_sideways(parts, row, -1) == 1300 + 4 - 950);
    CHECK(clear_sideways(parts, row, 1) == 1400 + 4 - 1000);
    const std::vector<SDL_FRect> under{{1100, 1000, 200, 200}};
    CHECK(clear_sideways(parts, under, -1) == 0);
    const std::vector<SDL_FRect> two{{1000, 900, 300, 60}, {1100, 960, 250, 60}};
    const std::vector<SDL_FRect> one{{1200, 880, 200, 200}};
    CHECK(clear_sideways(two, one, -1) == 1350 + 4 - 1200);
}
