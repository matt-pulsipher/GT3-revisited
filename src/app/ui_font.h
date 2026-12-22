#pragma once

#include "base/bytes.h"

#include <SDL3/SDL_render.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {

// Proportional UI text: Barlow (SIL OFL 1.1), compiled into the executable
// and rasterised with stb_truetype into glyph atlases at the *physical* pixel
// size, so text stays sharp at any UI scale (HiDPI, phones). Layout is in UI
// (render) units; glyph origins snap to whole output pixels.
enum class FontFace : u8 {
    Body,   // Barlow Semi Condensed Medium
    Title,  // Barlow Condensed SemiBold
    Prompt, // PromptFont (SIL OFL 1.1): controller and keyboard button glyphs, see prompt_glyph()
    Borrowed, // the app's own letters, see set_borrowed_font(); not for draw() or width()
    System,   // the system's fonts, see set_system_letters(); not for draw() or width()
};

namespace ui_font {

// Text drawn with Body or Title shows PromptFont's glyph for code point `cp` (glyphs.json in its
// release, e.g. U+21E3 the Cross button) wherever it holds prompt_glyph(cp): code point
// kPromptBase + cp, in the Supplementary Private Use Area, so a prompt never collides with text
// that uses the same code point (PromptFont puts its glyphs on arrows and maths signs).
constexpr u32 kPromptBase = 0xF0000;
std::string prompt_glyph(u32 cp);

// False if the embedded font could not be parsed (callers fall back to SDL's
// debug font).
bool available();
// False if PromptFont could not be parsed (prompt_glyph()s then draw as '?').
bool prompts_available();

// Letters the embedded fonts lack (kana, kanji, hangul), from a font of the app's own: a game's, read from its disc. Each is a
// picture of the letter's whole cell, one em tall, drawn at the text's size with its middle on the capitals' and never kerned.
struct BorrowedGlyph {
    int width = 0, height = 0; // px
    std::vector<u8> alpha;     // coverage, row by row; empty for a blank
};
// Asked once for each code point that is drawn or measured, when no embedded glyph has it; nullopt: it draws as
// its plain form (full-width Latin, the Japanese middle dots), as the system's letter (set_system_letters) or as '?'.
using BorrowedFont = std::function<std::optional<BorrowedGlyph>(u32 cp)>;
// Null takes it away. From the thread that draws, as everything here.
void set_borrowed_font(BorrowedFont font);
// Letters neither the embedded fonts nor the borrowed one have (a song's title in Japanese, Chinese, Korean, Cyrillic, ...)
// come from the system's fonts: known font files of Windows, macOS, Linux and Android, each read when a letter of the
// scripts it is listed for is first asked for. On by default; off, those letters draw as their plain form or as '?'.
void set_system_letters(bool on);
// Whether every character of `s` (UTF-8) has a glyph, embedded, borrowed or the system's.
bool can_draw(std::string_view s);
// The coverage of a borrowed glyph at `w` x `h` px: enlarged with its edges kept sharp, or averaged down.
std::vector<u8> resize_glyph(const BorrowedGlyph& g, int w, int h);

// Advance width of `s` (UTF-8) at `em` units per em, including kerning.
float width(FontFace f, float em, std::string_view s);
// Height of a capital letter at `em`.
float cap_height(FontFace f, float em);

} // namespace ui_font

class UiFontRenderer {
public:
    explicit UiFontRenderer(SDL_Renderer* r);
    ~UiFontRenderer();
    UiFontRenderer(const UiFontRenderer&) = delete;
    UiFontRenderer& operator=(const UiFontRenderer&) = delete;

    // Draws `s` with its left edge at x and baseline at `baseline` (render
    // coordinates). Returns false if the font is unavailable.
    bool draw(FontFace f, float em, float x, float baseline, std::string_view s, SDL_FColor c);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gt3r
