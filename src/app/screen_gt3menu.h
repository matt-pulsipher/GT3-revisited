#pragma once

#include "base/bytes.h"

#include <memory>

namespace gt3r {

class Screen;
struct PadState;
namespace menu::flow {
struct GameRequest;
}

// The game's menus under a suspended race that is resumed: push them, then the race. When the race ends its result goes
// the way of any race the menus started, and they open where it was started from (GameFlow::arm_suspended_game).
std::unique_ptr<Screen> make_suspended_gt3menu_screen(const menu::flow::GameRequest& request);

// The menus' logical keys (menu::flow::MenuKey bits) from a pad (menus §2): confirm = Circle or
// Cross, cancel = Triangle or Square, the left stick doubles the D-pad.
u16 keys_from_pad(const PadState& pad);

} // namespace gt3r
