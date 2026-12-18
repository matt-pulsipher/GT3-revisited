#pragma once

// GT3 menu screen construction facts used by the Home hub's cold-resume path.

#include "menu/flow/game_hooks.h"

#include <memory>
#include <string>

namespace gt3r {

class Screen;

struct SuspendedMenuArm {
    menu::flow::GameRequest request;
    std::string set, page;
    int focus = -1;
};

// A GT3 menu shell armed for a validated suspended race. Push this underneath the suspended race screen;
// when that race pops, the ordinary GameResult pipeline runs exactly as for a menu-launched race.
std::unique_ptr<Screen> make_suspended_gt3menu_screen(SuspendedMenuArm arm);

} // namespace gt3r
