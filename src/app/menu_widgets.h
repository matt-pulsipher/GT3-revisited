#pragma once

// Small pieces of the app's menu pages that know nothing of a game: footers whose actions are buttons, hover and paint
// chips. Games built on this engine draw their pages with them too.

#include "app/ui.h"

#include <string>
#include <string_view>
#include <vector>

namespace gt3r {

// A footer whose actions are buttons: `hint` (the movement keys) at the left, then each action
// ("Cross: choose") as a button from the right edge, highlighted under the pointer. Their
// rectangles go to `hits` as `id` with the action's `arg`, and a finger on one reaches it before
// the on-screen touch controls (Ui::touch_first).
struct FooterAction {
    std::string label;
    int arg = 0;
};
void footer_actions(Ui& ui, std::string_view hint, const std::vector<FooterAction>& actions, HitList& hits, int id,
                    const PointerInput& pointer);

// The pointer's last position is over `r` (a mouse / VR pointer; hover highlights).
bool hovering(const PointerInput& pointer, const UiRect& r);

// A paint chip: the colour filled, outlined.
void draw_paint_chip(Ui& ui, float x, float y, float w, float h, u32 rgb, bool focused);

} // namespace gt3r
