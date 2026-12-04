#include "app/action_menu.h"

#include <algorithm>

namespace gt3r {

void ActionMenu::open(std::vector<Item> items, const UiRect& anchor) {
    items_ = std::move(items);
    anchor_ = anchor;
    focus_ = 0;
}

int ActionMenu::update(const MenuInput& m, const std::vector<PointerInput::Action>& pointer) {
    if (!is_open()) return -1;
    using K = PointerInput::Action::Kind;
    for (const PointerInput::Action& a : pointer) {
        if (a.kind == K::Back) {
            close();
            return -1;
        }
        int over = -1;
        for (int i = 0; i < int(items_.size()); ++i)
            if (row(i).contains(a.x, a.y)) over = i;
        if (a.kind == K::Hover && over >= 0) focus_ = over;
        if (a.kind == K::Click) {
            if (over < 0) { // (outside: closes)
                close();
                return -1;
            }
            const int id = items_[size_t(over)].id;
            close();
            return id;
        }
    }
    if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle) || m.pressed(PadButton::Start)) {
        close();
        return -1;
    }
    if (const int v = m.vertical()) focus_ = std::clamp(focus_ + v, 0, int(items_.size()) - 1);
    if (m.pressed(PadButton::Cross)) {
        const int id = items_[size_t(focus_)].id;
        close();
        return id;
    }
    return -1;
}

void ActionMenu::render(Ui& ui) {
    if (!is_open()) return;
    row_h_ = ui.touch() ? 22 : 16;
    float w = 120;
    for (const Item& it : items_) w = std::max(w, Ui::text_width(it.label) + 24);
    const float h = float(items_.size()) * row_h_ + 6;
    // Beside the row it is for, kept on the page.
    float x = anchor_.x + std::min(anchor_.w, 40.0f), y = anchor_.bottom() + 2;
    x = std::clamp(x, 4.0f, ui.width() - w - 4);
    if (y + h > ui.height() - 24) y = std::max(4.0f, anchor_.y - h - 2);
    box_ = {x, y, w, h};
    ui.fill_round(box_.x + 2, box_.y + 3, box_.w, box_.h, 5, Color{0, 0, 0, 120}); // (a shadow)
    ui.fill_round(box_.x, box_.y, box_.w, box_.h, 5, colors::kPanel);
    ui.frame_round(box_.x, box_.y, box_.w, box_.h, 5, 1, colors::kOutline);
    for (int i = 0; i < int(items_.size()); ++i) {
        const UiRect r = row(i);
        const bool on = i == focus_;
        if (on) ui.fill_round(r.x, r.y, r.w, r.h - 1, 3, colors::kHighlight);
        ui.text(r.x + 8, r.y + (r.h - 1 - Ui::kChar) / 2, items_[size_t(i)].label, on ? colors::kAccent : colors::kText);
    }
}

} // namespace gt3r
