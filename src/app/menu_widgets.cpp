#include "app/menu_widgets.h"

namespace gt3r {

bool hovering(const PointerInput& pointer, const UiRect& r) {
    float x = 0, y = 0;
    return pointer.hover_pos(x, y) && r.contains(x, y);
}

void footer_actions(Ui& ui, std::string_view hint, const std::vector<FooterAction>& actions, HitList& hits, int id,
                    const PointerInput& pointer) {
    const float y = ui.height() - 16;
    ui.fill(0, y, ui.width(), 16, colors::kPanel);
    float x = ui.safe().right() - 4;
    for (auto it = actions.rbegin(); it != actions.rend(); ++it) {
        const float w = Ui::text_width(it->label) + 12;
        x -= w;
        const UiRect r{x, y + 1.5f, w, 13};
        const bool hot = hovering(pointer, r);
        ui.fill_round(r.x, r.y, r.w, r.h, 3, hot ? colors::kHighlight : Color{40, 44, 58});
        ui.frame_round(r.x, r.y, r.w, r.h, 3, 1, hot ? colors::kAccent : colors::kOutline);
        ui.text(r.x + 6, y + 4, it->label, hot ? colors::kAccent : colors::kText);
        hits.add(r, id, it->arg);
        ui.touch_first(r);
        x -= 4;
    }
    const float room = x - (ui.safe().x + 8) - 6;
    if (room > 16) ui.text(ui.safe().x + 8, y + 4, Ui::clip(hint, room), colors::kDim);
}

void value_arrows(Ui& ui, const UiRect& r, std::string_view value, Color c, HitList& hits, int left, int right, int arg,
                  const PointerInput& pointer, float indent, const ValueArrowStyle* left_style,
                  const ValueArrowStyle* right_style) {
    constexpr float kArrowW = 24;
    auto arrow = [&](float x, const char* glyph, int id, const ValueArrowStyle* style) {
        const UiRect a{x, r.y, kArrowW, r.h};
        const bool hot = hovering(pointer, a);
        const Color fill = style ? (hot ? style->hover_fill : style->fill) : hot ? colors::kHighlight : Color{40, 44, 58};
        const Color edge = style ? (hot ? style->hover_edge : style->edge) : hot ? colors::kAccent : colors::kOutline;
        ui.fill_round(a.x, a.y, a.w, a.h, 3, fill);
        ui.frame_round(a.x, a.y, a.w, a.h, 3, 1, edge);
        ui.text_center_in(a.x, a.w, r.y + (r.h - Ui::kChar) / 2, style ? style->glyph : glyph,
                          hot ? colors::kAccent : colors::kText);
        hits.add(a, id, arg);
    };
    arrow(r.x, "<", left, left_style);
    arrow(r.right() - kArrowW, ">", right, right_style);
    const float x = r.x + kArrowW + 6 + indent;
    ui.text(x, r.y + (r.h - Ui::kChar) / 2, Ui::clip(value, r.right() - kArrowW - 4 - x), c);
}

void draw_paint_chip(Ui& ui, float x, float y, float w, float h, u32 rgb, bool focused) {
    if (focused) ui.fill_round(x - 2, y - 2, w + 4, h + 4, 3, colors::kAccent);
    ui.fill_round(x - 1, y - 1, w + 2, h + 2, 2, Color{0, 0, 0});
    ui.fill_round(x, y, w, h, 2, Color{u8(rgb), u8(rgb >> 8), u8(rgb >> 16)});
}

} // namespace gt3r
