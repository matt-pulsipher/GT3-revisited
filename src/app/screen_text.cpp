// Text & fonts: browses the string tables with the game's own font renderer
// and shows the font atlases and the kanji font.

#include "app/app.h"
#include "app/menu_tools.h"
#include "app/screen_registry.h"
#include "formats/text/mltx.h"
#include "text/game_font.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gt3r {

namespace {

using namespace gt3r::text;

enum class Mode { Strings, Fonts, Kanji, Count };
constexpr const char* kPreviewFonts[] = {"sw_12", "sw_16", "sw_20", "sq_9"};
constexpr const char* kPangram =
    "The quick brown fox jumps over the lazy dog 0123456789\n"
    "Déjà vu! Größe, señor, ça, Œuvre, Łódź, € 1.234,56 ™\n"
    "グランツーリスモ３ 第1戦 ブレーキバランスコントローラ";

class TextScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override {
        if (tools_.at(x, y)) return true;
        return mode_ == Mode::Strings && (strings_.at(x, y) >= 0 || languages_.at(x, y) >= 0);
    }
    void cancel_contact() override { pointer_.clear(); strings_.cancel(); languages_.cancel(); kanji_.stop(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }

    void update(App& app, double dt) override {
        if (!loaded_) load(app);
        const MenuInput& m = app.menu();
        const auto actions = pointer_.take();
        const int tool = tools_.clicked(actions, Back);
        if (tool == Back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return app.pop();
        if (!error_.empty()) return;
        if ((tool >= Strings && tool <= Kanji) || m.pressed(PadButton::Square)) {
            mode_ = tool ? Mode(tool - Strings) : Mode((int(mode_) + 1) % int(Mode::Count));
            return cancel_contact();
        }
        const int h = tool == Previous ? -1 : tool == Next ? 1 : m.horizontal();
        if (mode_ == Mode::Strings) {
            const int previous = strings_.selected;
            strings_.update(m, actions, dt, int(table_.size()), 25);
            if (h) preview_font_ = (preview_font_ + h + 4) % 4;
            const int n = int(table_.language_count());
            if (n && m.pressed(PadButton::Cross)) languages_.focus((languages_.selected + 1) % n);
            if (previous != strings_.selected || h) languages_.focus(languages_.selected);
            languages_.update(MenuInput{}, actions, dt, n);
        } else if (mode_ == Mode::Fonts) {
            const int n = int(fonts_.names().size());
            if (n && h) font_sel_ = (font_sel_ + h + n) % n;
            if (m.vertical() || m.pressed(PadButton::Cross) || tool == Variant) variant_ ^= 1;
        } else if (mode_ == Mode::Kanji) {
            kanji_.tick(dt);
            for (const auto& a : actions) kanji_.input(a);
            const int delta = m.vertical() + (m.pressed(PadButton::L1) ? -12 : m.pressed(PadButton::R1) ? 12 : 0);
            if (delta) kanji_.jump(kanji_.offset() + delta * cell_);
            if (tool == Variant || m.pressed(PadButton::Cross)) variant_ ^= 1;
        }
    }

    void render(App&, Ui& ui) override {
        tools_.header(ui, "Text & fonts", "", Back, {{Strings, "Strings", mode_ == Mode::Strings},
                      {Fonts, "Fonts", mode_ == Mode::Fonts}, {Kanji, "Kanji", mode_ == Mode::Kanji}});
        if (!error_.empty()) menu_note(ui, menu_body(ui), error_, true);
        else if (mode_ == Mode::Strings) render_strings(ui);
        else if (mode_ == Mode::Fonts) render_fonts(ui);
        else render_kanji(ui);
    }

private:
    enum { Back = 1, Strings, Fonts, Kanji, Previous, Next, Variant };
    static constexpr int kKanjiCols = 24;
    MenuTools tools_;
    MenuList strings_, languages_;
    MenuScroll kanji_;
    PointerInput pointer_;
    float cell_ = 24;

    void load(App& app) {
        loaded_ = true;
        if (!fonts_.load(*app.vfs(), app.renderer())) error_ = "Could not load font/system.fnt";
        try {
            if (auto d = app.vfs()->read("text/realtime.dat")) table_ = StringTable::parse(*d);
            else error_ = "text/realtime.dat missing";
        } catch (const std::exception& e) {
            error_ = std::string("realtime.dat: ") + e.what();
        }
        if (const KanjiFont* k = fonts_.kanji()) kanji_codes_ = k->codes();
        const auto& ls = table_.languages();
        const auto it = std::find(ls.begin(), ls.end(), Language::US);
        if (it != ls.end()) languages_.focus(int(it - ls.begin()));
        // Debug aid for screenshots: GT3R_TEXT_MODE=0..2 picks the start page.
        if (const char* m = SDL_getenv("GT3R_TEXT_MODE")) mode_ = Mode(std::clamp(std::atoi(m), 0, int(Mode::Count) - 1));
    }

    void render_strings(Ui& ui) {
        const int n = int(table_.size());
        if (!n || !table_.language_count()) return menu_note(ui, menu_body(ui), "No strings");
        const auto& ls = table_.languages();
        const auto& p = ui.palette();
        const auto lang = ls[size_t(languages_.selected)];
        const UiRect body = menu_body(ui);
        const float split = std::floor(body.w * 0.38f);
        strings_.draw(ui, {body.x, body.y, split, body.h}, n, [&](int i, UiRect r, bool selected, bool held) {
            menu_row(ui, r, table_.key(i), "", selected, false, !table_.raw(i, lang).empty(), held);
        });
        UiRect pane{body.x + split + 4, body.y, body.w - split - 4, body.h};
        const float hit = ui.touch() ? 46 : 38;
        const std::string count = std::string(language_name(lang)) + "   " + std::to_string(table_.filled(lang)) + " / " + std::to_string(n);
        tools_.draw(ui, {pane.x, pane.y, pane.w, hit}, {{Previous, "<"}, {0, kPreviewFonts[preview_font_]}, {Next, ">"}, {0, count}});
        pane.y += hit, pane.h -= hit;
        GameFont* font = fonts_.get(kPreviewFonts[preview_font_]);
        if (!font) return menu_note(ui, pane, "Font unavailable", true);
        TextStyle st;
        st.scale = 18 / std::max(1.0f, font->line_height());
        float pitch = ui.row_height();
        for (auto l : ls) pitch = std::max(pitch, font->measure_game(table_.raw(strings_.selected, l), st).y + 8);
        languages_.draw(ui, pane, int(ls.size()), [&](int i, UiRect r, bool selected, bool held) {
            const auto l = ls[size_t(i)];
            const auto& raw = table_.raw(strings_.selected, l);
            if (selected || held) ui.selection(r, held);
            else ui.fill(r.x, r.bottom() - 1, r.w, 1, Color{198,208,242,40});
            ui.label({r.x + 10, r.y, 38, r.h}, language_code(l), 15, selected ? p.ink : p.muted);
            UiRect text{r.x + 52, r.y, r.w - 64, r.h};
            if (raw.empty()) return ui.label(text, "Default", 15, p.muted);
            MenuClip clip(ui, text);
            TextStyle style = st;
            style.valign = VAlign::Middle;
            style.scale *= std::min(1.0f, text.w / std::max(1.0f, font->measure_game(raw, st).x));
            font->draw_game(text.x, text.y + text.h / 2, raw, style);
        }, false, pitch);
        menu_footer(ui, "{Up/Down} Key   {Left/Right} Font   {Cross} Language   {Square} Mode   {Triangle} Back");
    }

    void render_fonts(Ui& ui) {
        auto names = fonts_.names();
        if (names.empty()) return;
        font_sel_ = std::clamp(font_sel_, 0, int(names.size()) - 1);
        GameFont* f = fonts_.get(names[font_sel_]);
        const LatinFont& d = f->data();
        char info[160];
        std::snprintf(info, sizeof(info), "%s  codes %X-%X  line %u  ascent %d  kanji %ux%u  variant %d", d.name.c_str(),
                      d.first, d.last, d.line_height, d.ascent, d.kanji_width, d.kanji_height, variant_);
        UiRect pane = menu_body(ui);
        const float h = ui.touch() ? 46 : 38;
        const std::string variant = "Variant " + std::to_string(variant_);
        tools_.draw(ui, {pane.x, pane.y, pane.w, h}, {{Previous, "<"}, {0, info}, {Next, ">"}, {Variant, variant}});
        pane.y += h, pane.h -= h;
        const float split = pane.w * 0.43f;
        // Atlas on the left, rotated into columns if tall.
        SDL_Texture* atlas = f->atlas(FontVariant(variant_));
        const float area_h = pane.h - 8;
        if (atlas) {
            float tw, th;
            SDL_GetTextureSize(atlas, &tw, &th);
            SDL_SetTextureColorMod(atlas, 255, 255, 255); // the font tints its atlas when drawing
            SDL_SetTextureAlphaMod(atlas, 255);
            ui.fill(pane.x, pane.y, split, pane.h, ui.palette().panel);
            // Split the 128-wide atlas into up to 2 columns.
            int cols = th > area_h ? 2 : 1;
            float slice = std::ceil(th / cols);
            float s = std::min({1.5f, area_h / slice, (split - 12) / (cols * tw)});
            for (int c = 0; c < cols; ++c) {
                SDL_FRect src{0, c * slice, tw, std::min(slice, th - c * slice)};
                SDL_FRect dst{pane.x + 4 + c * (tw * s + 4), pane.y + 4, tw * s, src.h * s};
                SDL_RenderTexture(ui.renderer(), atlas, &src, &dst);
            }
        }
        TextStyle st;
        st.variant = FontVariant(variant_);
        st.scale = std::min(1.0f, 16.0f / d.line_height);
        f->draw(pane.x + split + 14, pane.y + 16, d.first > 0x41 || d.last < 0x7A ? sample_digits(d) : kPangram, st);
        st.color = {255, 200, 40, 255};
        st.scale *= 0.75f;
        f->draw(pane.x + split + 14, pane.y + pane.h * 0.58f, d.first > 0x41 || d.last < 0x7A ? sample_digits(d) : "GT3 A-spec  1'23.456  Lap 3/5", st);
        menu_footer(ui, "{Left/Right} Font   {Up/Down} Variant   {Square} Mode   {Triangle} Back");
    }

    static std::string sample_digits(const LatinFont& d) {
        std::string s;
        for (u32 c = d.first; c <= d.last && s.size() < 40; ++c)
            if (c < 0x80 && d.has(c)) s.push_back(char(c));
        return s;
    }

    void render_kanji(Ui& ui) {
        const KanjiFont* k = fonts_.kanji();
        UiRect pane = menu_body(ui);
        if (!k) return menu_note(ui, pane, "No kanji font", true);
        const float h = ui.touch() ? 46 : 38;
        const std::string info = k->name() + "   " + std::to_string(k->glyph_count()) + " glyphs   " +
                                 std::to_string(kanji_codes_.size()) + " codes";
        tools_.draw(ui, {pane.x, pane.y, pane.w, h}, {{0, info}, {Variant, "Variant " + std::to_string(variant_)}});
        pane.y += h, pane.h -= h;
        const int rows = (int(kanji_codes_.size()) + kKanjiCols - 1) / kKanjiCols;
        cell_ = std::floor((pane.w - 74) / kKanjiCols);
        kanji_.layout(pane, rows * cell_, cell_);
        menu_footer(ui, "{Up/Down} Scroll   {L1}/{R1} Page   {Cross} Variant   {Square} Mode   {Triangle} Back");
        MenuClip clip(ui, pane);
        for (int r = kanji_.first(); r < std::min(rows, kanji_.end()); ++r)
            for (int c = 0; c < kKanjiCols; ++c) {
                size_t i = size_t(r) * kKanjiCols + c;
                if (i >= kanji_codes_.size()) break;
                SDL_FRect src;
                SDL_Texture* t = fonts_.kanji_texture(kanji_codes_[i], FontVariant(variant_), src);
                if (!t) continue;
                SDL_SetTextureColorMod(t, 255, 255, 255);
                SDL_SetTextureAlphaMod(t, 255);
                SDL_FRect dst{pane.x + 6 + c * cell_, kanji_.row(r).y + 1, cell_ - 2, cell_ - 2};
                SDL_RenderTexture(ui.renderer(), t, &src, &dst);
                if (c == 0) {
                    char code[8];
                    std::snprintf(code, sizeof(code), "%04X", kanji_codes_[i]);
                    ui.label({pane.right() - 62, kanji_.row(r).y, 52, cell_}, code, 14, ui.palette().muted, 1);
                }
            }
        kanji_.draw(ui);
    }

    bool loaded_ = false;
    std::string error_;
    GameFonts fonts_;
    StringTable table_;
    std::vector<u16> kanji_codes_;
    Mode mode_ = Mode::Strings;
    int preview_font_ = 1, font_sel_ = 0, variant_ = 0;
};

} // namespace

GT3R_REGISTER_SCREEN(text, "text", "Text & fonts",
                     "Browse the string tables with the game's fonts; font atlases and the kanji font.", 70,
                     [] { return std::make_unique<TextScreen>(); });

} // namespace gt3r
