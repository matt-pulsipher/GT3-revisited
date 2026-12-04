#pragma once

// A short list of actions for one thing on a page (the Car database's car): opened by Start or a
// click on the thing, it lists only what applies; Up/Down and Cross (or the mouse, or a tap)
// choose, Triangle / Circle or a click outside close it. Self-contained: a page keeps one, opens
// it with its items, feeds it the frame's input and draws it last.

#include "app/ui.h"

#include <string>
#include <vector>

namespace gt3r {

class MenuInput;

class ActionMenu {
public:
    struct Item {
        std::string label;
        int id = 0;
    };
    // Opens with `items` beside `anchor` (the row it is for), the first item focused.
    void open(std::vector<Item> items, const UiRect& anchor);
    void close() { items_.clear(); }
    bool is_open() const { return !items_.empty(); }

    // The frame's pad and pointer input: the chosen item's id, else -1 (also when it closed).
    int update(const MenuInput& m, const std::vector<PointerInput::Action>& pointer);
    void render(Ui& ui);
    // Whether a click at (x, y) would act on it (it takes every click while open).
    bool clickable() const { return is_open(); }

private:
    std::vector<Item> items_;
    UiRect anchor_{}, box_{};
    int focus_ = 0;
    float row_h_ = 16;
    UiRect row(int i) const { return {box_.x + 3, box_.y + 3 + float(i) * row_h_, box_.w - 6, row_h_}; }
};

} // namespace gt3r
