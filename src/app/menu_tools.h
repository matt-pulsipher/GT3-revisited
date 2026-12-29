#pragma once

#include "app/landscape.h"

namespace gt3r {

// A checkerboard of 8-unit cells over `r`, behind pictures with transparency.
inline void draw_checker(Ui& ui, const SDL_FRect& r) {
    const float cell = 8;
    for (float y = 0; y < r.h; y += cell)
        for (float x = 0; x < r.w; x += cell) {
            bool odd = (int(x / cell) + int(y / cell)) & 1;
            ui.fill(r.x + x, r.y + y, std::min(cell, r.w - x), std::min(cell, r.h - y),
                    odd ? Color{60, 60, 66} : Color{44, 44, 50});
        }
}

// An action strip on a tool, viewer or player. Keep the whole cell as the target,
// even when its painted face is smaller. Zero means no action.
class MenuTools {
public:
    struct Button {
        int id;
        std::string_view text;
        bool active = false;
        float width = 0;
    };
    int at(float x, float y) const {
        for (const auto& [area, id] : cells_)
            if (area.contains(x, y)) return id;
        return 0;
    }
    int clicked(std::span<const MenuAction> actions, int back) const {
        for (const auto& a : actions) {
            if (a.kind == MenuAction::Kind::Back) return back;
            if (a.kind == MenuAction::Kind::Click)
                if (int id = at(a.x, a.y)) return id;
        }
        return 0;
    }
    void clear() { cells_.clear(); }
    void add(UiRect area, int id) { cells_.push_back({area, id}); }

    void header(Ui& ui, std::string_view title, std::string_view hint, int back, std::initializer_list<Button> tools = {}) {
        clear();
        UiRect s = ui.safe(), target;
        s.h = ui.header_height();
        const UiRect area = right(s, tools);
        menu_header(ui, title, hint, &target, "Back", area.x);
        add(target, back);
        draw(ui, area, tools);
    }
    void draw(Ui& ui, UiRect area, std::initializer_list<Button> tools) {
        if (!tools.size()) return;
        float w = 0;
        for (const auto& b : tools) w += width(b);
        const float scale = area.w / w;
        for (const auto& b : tools) {
            const UiRect r{area.x, area.y, width(b) * scale, area.h};
            if (b.id) {
                add(r, b.id);
                menu_button(ui, r, b.text, b.active);
            } else ui.label(inset(r, 2), b.text, 15, ui.palette().ink, 0.5f);
            area.x += r.w;
        }
    }
private:
    static float width(const Button& b) {
        return b.width > 0 ? b.width : std::max(46.0f, Ui::measure(b.text, 16) + 26);
    }
    static UiRect right(UiRect area, std::initializer_list<Button> tools) {
        float w = 0;
        for (const auto& b : tools) w += width(b);
        w = std::min(w, std::max(0.0f, area.w - 134));
        return {area.right() - w, area.y, w, area.h};
    }
    std::vector<std::pair<UiRect, int>> cells_;
};

} // namespace gt3r
