#pragma once

#include <memory>

namespace gt3r {

class Screen;
namespace menu::flow {
struct GameRequest;
}

// The game's menus under a suspended race that is resumed: push them, then the race. When the race ends its result goes
// the way of any race the menus started, and they open where it was started from (GameFlow::arm_suspended_game).
std::unique_ptr<Screen> make_suspended_gt3menu_screen(const menu::flow::GameRequest& request);

} // namespace gt3r
