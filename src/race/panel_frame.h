#pragma once

// The race's result and replay panels' places: the menu frame (640x448, y down) in a screen rectangle, and text
// drawn in it.

#include "text/game_font.h"

#include <SDL3/SDL_rect.h>

#include <string>

namespace gt3r::race::panel {

constexpr float kMenuW = 640, kMenuH = 448;

// Menu frame (640x448, y down) -> UI coordinates inside `dst`.
struct Frame {
    SDL_FRect dst;
    float x(float mx) const { return dst.x + mx * dst.w / kMenuW; }
    float y(float my) const { return dst.y + my * dst.h / kMenuH; }
    float sx() const { return dst.w / kMenuW; }
    float sy() const { return dst.h / kMenuH; }
};

// `game`: `s` is game text (a database name: escapes and JIS pairs, drawn as the game draws them).
constexpr bool kGameText = true;

// `s` in `font` at the menu point (mx, my), scaled (scale_x, scale_y) over the font's own.
inline void draw_text(text::GameFonts& fonts, const Frame& f, float mx, float my, const std::string& s, const char* font,
                      float scale_x, float scale_y, SDL_Color c, text::HAlign a, text::VAlign v, bool game) {
    text::TextStyle st;
    text::GameFont* g = fonts.resolve(font, st);
    if (!g) return;
    st.scale_x *= scale_x * f.sx();
    st.scale_y *= scale_y * f.sy();
    st.color = c;
    st.align = a;
    st.valign = v;
    if (game) g->draw_game(f.x(mx), f.y(my), s, st);
    else g->draw(f.x(mx), f.y(my), s, st);
}

} // namespace gt3r::race::panel
