#pragma once

// What the race's menu windows (the pause window, the replay options) share: their page's parts by name and their
// keys' auto-repeat.

#include "menu/flow/menu_controller.h"
#include "menu/menu_scene.h"

#include <string>

namespace gt3r::race {

// Page 0's first part named `name`, layer by layer (a layer's elements before its widgets), or null.
inline const menu::Element* find_element(const menu::MenuScene& s, const std::string& name) {
    if (s.file().pages.empty()) return nullptr;
    for (const menu::Layer& l : s.file().pages[0].layers) {
        for (const menu::Element& e : l.elements)
            if (e.name == name) return &e;
        for (const menu::Element& e : l.widgets)
            if (e.name == name) return &e;
    }
    return nullptr;
}

// The keys that act on this frame of a window: the presses, and the directions held, again 30 frames after their
// press, then every 3 frames. `held`: the logical keys held now (menu::flow::MenuKeys bits); `ignore`: those held
// since the window opened (they count once released), `held_before` the last frame's, `repeat` frames a direction is
// held, all kept between frames.
inline u16 window_keys(u16 held, u16& ignore, u16& held_before, int& repeat) {
    using menu::flow::key_bit;
    using menu::flow::MenuKey;
    ignore &= held;
    held &= u16(~ignore);
    const u16 pressed = held & u16(~held_before);
    const u16 dirs = key_bit(MenuKey::Up) | key_bit(MenuKey::Down) | key_bit(MenuKey::Left) | key_bit(MenuKey::Right);
    u16 fired = pressed;
    if (held & dirs) {
        if (pressed & dirs) repeat = 0;
        else if (++repeat >= 30 && (repeat - 30) % 3 == 0) fired |= held & dirs;
    }
    held_before = held;
    return fired;
}

} // namespace gt3r::race
