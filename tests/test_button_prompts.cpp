// Button prompts on our screens: "{Cross}" tokens, PromptFont glyphs, the controller families.

#include "test_framework.h"

#include "app/button_prompts.h"
#include "app/ui.h"
#include "app/ui_font.h"

#include <cmath>
#include <optional>

using namespace gt3r;

namespace {

// The table before App sets one: the buttons' names.
PromptTable names() {
    PromptTable t;
    for (size_t i = 0; i < kPromptCount; ++i) t.text[i] = std::string(prompt_token(Prompt(i)));
    return t;
}

std::string g(u32 cp) { return ui_font::prompt_glyph(cp); }

} // namespace

TEST(button_prompts_expand) {
    Ui::set_prompts(names());
    CHECK(Ui::expand_prompts("{Cross}: choose   {Up/Down}: select") == "Cross: choose   Up/Down: select");
    CHECK(Ui::expand_prompts("no prompts") == "no prompts");
    CHECK(Ui::expand_prompts("{video} gamma {Triangle}") == "{video} gamma Triangle"); // other braces stay
    CHECK(Ui::expand_prompts("{L1}/{R1} {Cross") == "L1/R1 {Cross");
    CHECK(Ui::expand_prompts("{LStick} move   {RStick} turn") == "LStick move   RStick turn"); // (photo mode's sticks)

    PromptTable t = names();
    t.text[size_t(Prompt::Cross)] = g(0x21E3);
    t.text[size_t(Prompt::Select)] = g(0x21F7);
    Ui::set_prompts(t);
    CHECK(Ui::expand_prompts("({Cross}: car page)") == "(" + g(0x21E3) + ": car page)");
    // A key the screen reads itself: the button's prompt, the key while the prompts show keys.
    CHECK(Ui::expand_prompts("{Select|Delete}: clear") == g(0x21F7) + ": clear");
    CHECK(!Ui::prompts_keyboard());
    t.keyboard = true;
    Ui::set_prompts(t);
    CHECK(Ui::prompts_keyboard());
    CHECK(Ui::expand_prompts("{Select|Delete}: clear") == "Delete: clear"); // no readable keycap: its name
    CHECK(Ui::expand_prompts("{Cross|Return}: OK") == g(0x242E) + ": OK");
    Ui::set_prompts(names());
}

// Letters the embedded fonts lack come from the app's font while it has one, and draw as '?' without.
TEST(ui_font_borrowed_letters) {
    if (!ui_font::available()) SKIP("UI fonts not embedded");
    const float em = Ui::kBodyEm;
    const std::string ka = "\xE3\x82\xAB", star = "\xE2\x98\x86"; // U+30AB, U+2606
    const auto width = [&](const std::string& s) { return ui_font::width(FontFace::Body, em, s); };
    ui_font::set_system_letters(false);
    ui_font::set_borrowed_font({});
    CHECK(!ui_font::can_draw("GT-R " + ka) && ui_font::can_draw("Citro\xC3\xABn '02") && width(ka) == width("?"));
    CHECK(ui_font::can_draw("\xEF\xBC\xA7\xEF\xBD\xA5") && width("\xEF\xBC\xA7") == width("G")); // (full-width G, U+FF65: plain)
    int asked = 0;
    ui_font::set_borrowed_font([&](u32 cp) -> std::optional<ui_font::BorrowedGlyph> {
        ++asked;
        if (cp != 0x30AB) return std::nullopt;
        return ui_font::BorrowedGlyph{22, 22, std::vector<u8>(22 * 22, 255)};
    });
    CHECK(ui_font::can_draw("GT-R " + ka) && !ui_font::can_draw(star) && asked == 2);
    CHECK(std::fabs(width(ka + ka) - 2 * em) < 1e-3f && std::fabs(width("A" + ka) - width("A") - em) < 1e-3f);
    CHECK(width(star) == width("?") && asked == 2);                 // (each asked for once)
    CHECK(ui_font::can_draw("Citro\xC3\xABn") && asked == 2);       // (an embedded letter never)
    ui_font::set_borrowed_font([](u32) { return std::optional(ui_font::BorrowedGlyph{22, 22, std::vector<u8>(3)}); });
    CHECK(!ui_font::can_draw(ka)); // (a picture of the wrong size)
    ui_font::set_borrowed_font({});
    CHECK(!ui_font::can_draw(ka));
    ui_font::set_system_letters(true);
}

// Letters neither the embedded fonts nor the app's have come from the system's fonts, on the text's line; the app's come first.
TEST(ui_font_system_letters) {
    if (!ui_font::available()) SKIP("UI fonts not embedded");
    const float em = Ui::kBodyEm;
    const std::string ka = "\xE3\x82\xAB", han = "\xE5\xB1\xB1", ya = "\xD0\xAF", ga = "\xEA\xB0\x80"; // U+30AB, U+5C71, U+042F, U+AC00
    const auto width = [&](const std::string& s) { return ui_font::width(FontFace::Body, em, s); };
    ui_font::set_borrowed_font({});
    ui_font::set_system_letters(true);
    if (!ui_font::can_draw(ka + han)) SKIP("no system font with kana and kanji here");
    CHECK(width(ka) > em * 0.6f && width(ka) < em * 1.3f && width(ka) != width("?")); // (about an em wide)
    CHECK(std::fabs(width("A" + ka + "B") - width("A") - width(ka) - width("B")) < 1e-3f); // (never kerned against the text)
    CHECK(ui_font::can_draw("\xEF\xBC\xA7") && width("\xEF\xBC\xA7") == width("G")); // (full-width G: still its plain form)
    if (ui_font::can_draw(ya)) CHECK(width(ya) > em * 0.3f && width(ya) < em);
    if (ui_font::can_draw(ga)) CHECK(width(ga) > em * 0.6f && width(ga) < em * 1.3f);
    ui_font::set_borrowed_font([](u32 cp) -> std::optional<ui_font::BorrowedGlyph> {
        if (cp != 0x30AB) return std::nullopt;
        return ui_font::BorrowedGlyph{22, 11, std::vector<u8>(22 * 11, 255)};
    });
    CHECK(std::fabs(width(ka) - 2 * em) < 1e-3f); // (the app's, twice as wide as tall)
    ui_font::set_borrowed_font({});
    ui_font::set_system_letters(false);
    CHECK(!ui_font::can_draw(ka) && width(han) == width("?"));
    ui_font::set_system_letters(true);
    CHECK(ui_font::can_draw(ka + han));
}

// A borrowed letter at another size: a bar keeps its place and its weight, and its edge stays about a pixel wide.
TEST(ui_font_borrowed_letter_sizes) {
    ui_font::BorrowedGlyph g{16, 16, std::vector<u8>(16 * 16, 0)};
    for (int y = 0; y < 16; ++y)
        for (int x = 6; x < 10; ++x) g.alpha[size_t(y * 16 + x)] = 255;
    CHECK(ui_font::resize_glyph(g, 16, 16) == g.alpha);
    for (int size : {8, 11, 24, 48, 64}) {
        const std::vector<u8> r = ui_font::resize_glyph(g, size, size);
        CHECK(int(r.size()) == size * size);
        float sum = 0, at = 0;
        int partial = 0;
        for (int x = 0; x < size; ++x) {
            const float v = float(r[size_t(size / 2 * size + x)]) / 255;
            sum += v, at += v * (float(x) + 0.5f), partial += v > 0.02f && v < 0.98f;
        }
        CHECK(std::fabs(sum / float(size) - 0.25f) < 0.03f && std::fabs(at / sum / float(size) - 0.5f) < 0.01f && partial <= 4);
    }
    CHECK(ui_font::resize_glyph({16, 16, {}}, 4, 4) == std::vector<u8>(16, 0)); // (a blank)
}

TEST(button_prompts_glyph_text) {
    if (!ui_font::available() || !ui_font::prompts_available()) SKIP("UI fonts not embedded");
    // A glyph is one code point in the Supplementary Private Use Area, never PromptFont's own
    // (U+2212 is its M1 button and the minus sign).
    CHECK(g(0x21E3) == "\xF3\xB2\x87\xA3");
    const float em = Ui::kBodyEm;
    const float with = ui_font::width(FontFace::Body, em, "A" + g(0x21E3) + "B");
    const float without = ui_font::width(FontFace::Body, em, "AB");
    CHECK(with > without + em * 0.9f && with < without + em * 1.3f); // about an em wide
    // Shoulder buttons (flat bars) are drawn larger, so wider than a face button.
    CHECK(ui_font::width(FontFace::Body, em, g(0x2198)) > ui_font::width(FontFace::Body, em, g(0x21D3)) * 1.2f);
    CHECK(ui_font::width(FontFace::Body, em, "\xE2\x88\x92") < em * 0.8f); // U+2212 stays Barlow's minus

    // Fitting keeps a glyph whole.
    PromptTable t = names();
    t.text[size_t(Prompt::Triangle)] = g(0x21E1);
    Ui::set_prompts(t);
    const std::string hint = "{Triangle}: back to the lobby";
    CHECK(Ui::clip(hint, Ui::text_width(hint)) == g(0x21E1) + ": back to the lobby");
    const std::string cut = Ui::clip(hint, Ui::text_width("{Triangle}: back"));
    CHECK(cut.rfind(g(0x21E1), 0) == 0 && cut.size() > 3 && cut.substr(cut.size() - 3) == "...");
    const std::vector<std::string> lines = Ui::wrap(hint, Ui::text_width("{Triangle}: back"));
    CHECK(lines.size() > 1 && lines[0].rfind(g(0x21E1), 0) == 0);
    for (const std::string& line : lines)
        CHECK(line.find('{') == std::string::npos);
    Ui::set_prompts(names());
}

TEST(button_prompts_families) {
    CHECK(pad_family(SDL_GAMEPAD_TYPE_PS5) == PadFamily::PlayStation);
    CHECK(pad_family(SDL_GAMEPAD_TYPE_XBOXONE) == PadFamily::Xbox);
    CHECK(pad_family(SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO) == PadFamily::Nintendo);
    CHECK(pad_family(SDL_GAMEPAD_TYPE_STANDARD) == PadFamily::Generic);

    // Face buttons by the label the pad reports; unlabelled ones by position.
    const auto face = [](PadFamily f, SDL_GamepadButton b, SDL_GamepadButtonLabel l) {
        return pad_button_glyph(f, SDL_GAMEPAD_TYPE_UNKNOWN, b, l);
    };
    CHECK(face(PadFamily::PlayStation, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_CROSS) == g(0x21E3));
    CHECK(face(PadFamily::Xbox, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_A) == g(0x21D3));
    CHECK(face(PadFamily::Nintendo, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_B) == g(0x21D2));
    CHECK(face(PadFamily::Generic, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN) == g(0x21A6));

    // Shoulders, triggers, Start and Select by the family's names.
    const auto btn = [](PadFamily f, SDL_GamepadType t, SDL_GamepadButton b) {
        return pad_button_glyph(f, t, b, SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN);
    };
    CHECK(btn(PadFamily::PlayStation, SDL_GAMEPAD_TYPE_PS3, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) == g(0x21B0));
    CHECK(btn(PadFamily::Xbox, SDL_GAMEPAD_TYPE_XBOXONE, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) == g(0x2198));
    CHECK(btn(PadFamily::Nintendo, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) == g(0x219D));
    CHECK(pad_axis_glyph(PadFamily::PlayStation, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, InputSource::Half::Full) == g(0x21B3));
    CHECK(pad_axis_glyph(PadFamily::Nintendo, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, InputSource::Half::Full) == g(0x219A));
    CHECK(pad_axis_glyph(PadFamily::Xbox, SDL_GAMEPAD_AXIS_LEFTY, InputSource::Half::Negative) == g(0x21BE));
    CHECK(btn(PadFamily::PlayStation, SDL_GAMEPAD_TYPE_PS5, SDL_GAMEPAD_BUTTON_START) == "Options");
    CHECK(btn(PadFamily::PlayStation, SDL_GAMEPAD_TYPE_PS4, SDL_GAMEPAD_BUTTON_BACK) == "Share");
    CHECK(btn(PadFamily::Xbox, SDL_GAMEPAD_TYPE_XBOXONE, SDL_GAMEPAD_BUTTON_START) == g(0x21FB));
    CHECK(btn(PadFamily::Nintendo, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO, SDL_GAMEPAD_BUTTON_BACK) == g(0x21FD));
    CHECK(btn(PadFamily::Xbox, SDL_GAMEPAD_TYPE_XBOXONE, SDL_GAMEPAD_BUTTON_DPAD_UP) == g(0x227B));
    CHECK(btn(PadFamily::Generic, SDL_GAMEPAD_TYPE_STANDARD, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1).empty()); // by name

    // Keys: arrows, Enter and Esc as keycaps; keys with a word on them by name.
    CHECK(key_glyph(SDL_SCANCODE_RETURN) == g(0x242E));
    CHECK(key_glyph(SDL_SCANCODE_ESCAPE) == g(0x242F));
    CHECK(key_glyph(SDL_SCANCODE_UP) == g(0x23F6));
    CHECK(key_glyph(SDL_SCANCODE_SPACE).empty());
    CHECK(key_glyph(SDL_SCANCODE_TAB).empty());

    CHECK(ps2_glyph(PadButton::Triangle) == g(0x21E1));
    CHECK(ps2_glyph(PadButton::Start) == g(0x21F8));
}
