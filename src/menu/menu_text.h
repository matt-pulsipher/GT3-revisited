#pragma once

// Menu text drawn with the game's own fonts (src/text/game_font.h).

#include "menu/menu_renderer.h"

#include <functional>
#include <string>

namespace gt3r::text {
class GameFonts;
}

namespace gt3r::menu {

// Returns a TextDrawer that draws pmb text with `fonts` (which must be loaded
// for the same SDL_Renderer and outlive the drawer). Falls back to the debug
// font when the fonts are not loaded.
TextDrawer make_game_font_drawer(text::GameFonts& fonts);
// GameFlow::measure_text with `fonts` (menu units at the font's own size; 0 when they are not
// loaded). `fonts` must outlive the function.
std::function<float(const std::string&, const std::string&)> make_game_font_measure(text::GameFonts& fonts);

} // namespace gt3r::menu
