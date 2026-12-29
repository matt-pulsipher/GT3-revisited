#pragma once

// Driving the menus in tests: a key pressed and released, then the frames until the menus are
// still (at most 300, and one more).

#include "menu/flow/game_flow.h"

namespace gt3r::test {

inline void settle(menu::flow::GameFlow& f) {
    for (int i = 0; i < 300; ++i) {
        if (!f.switching() && f.controller() && !f.controller()->busy()) break;
        f.tick(0);
    }
    f.tick(0);
}

inline void press(menu::flow::GameFlow& f, menu::flow::MenuKey k) {
    f.tick(menu::flow::key_bit(k));
    f.tick(0);
    settle(f);
}

} // namespace gt3r::test
