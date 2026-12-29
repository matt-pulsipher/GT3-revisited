#include "app/text_keyboard.h"
#include "app/landscape.h"

#include "app/app.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>

namespace gt3r {

namespace {

// The character rows (letters lower case; Shift shows them in upper case).
const char* const kCharRows[] = {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm.:_"};

// The Password layout makes every printable ASCII character available
// from a pad. A physical keyboard or clipboard may also supply UTF-8.
const char* const kSymbolRows[] = {"!@#$%^&*()", "-_=+[]{}\\|", "~\x60\"':;,.?/", "<>12345678"};

void erase_last(std::string& text) {
    if (text.empty()) return;
    size_t at = text.size() - 1;
    while (at && (u8(text[at]) & 0xc0) == 0x80) --at;
    text.resize(at);
}

void add(std::string& text, std::string_view s, bool password) {
    if (password) {
        if (text.size() + s.size() <= 1024 && s.find_first_of("\r\n") == std::string_view::npos) text.append(s);
        return;
    }
    for (char c : s)
        if (text.size() < TextKeyboard::kMaxLength && u8(c) >= 32 && u8(c) < 127) text += c;
}

} // namespace

void TextKeyboard::open(std::string title, std::string done, bool upper, Layout layout) {
    open_ = true, upper_ = upper, symbols_ = false;
    title_ = std::move(title);
    done_ = std::move(done);
    if (layout != layout_) caps_.clear(), layout_ = layout;
    auto cap = [&](Key key, char c, int row, float x, float w) {
        Cap k;
        k.key = key, k.c = c, k.row = row, k.x = x, k.w = w;
        caps_.push_back(k);
    };
    if (caps_.empty() && layout_ == Layout::Number) {
        // A keypad: 1 2 3 / 4 5 6 / 7 8 9 / Delete 0 Paste / Cancel Done, three columns wide.
        for (int d = 1; d <= 9; ++d) cap(kChar, char('0' + d), (d - 1) / 3, float((d - 1) % 3), 1);
        cap(kDelete, 0, 3, 0, 1);
        cap(kChar, '0', 3, 1, 1);
        cap(kPaste, 0, 3, 2, 1);
        cap(kCancel, 0, 4, 0, 1);
        cap(kDone, 0, 4, 1, 2);
        rows_ = 5, cols_ = 3;
    }
    if (caps_.empty()) {
        rows_ = 6, cols_ = 10;
        for (int row = 0; row < 4; ++row)
            for (int i = 0; kCharRows[row][i]; ++i) cap(kChar, kCharRows[row][i], row, float(i), 1);
        // Ten columns wide, as the character rows.
        cap(kShift, 0, 4, 0, 2);
        if (layout_ == Layout::Password) cap(kSymbols, 0, 4, 2, 2);
        else {
            cap(kChar, '[', 4, 2, 1);
            cap(kChar, ']', 4, 3, 1);
        }
        cap(layout_ == Layout::Setting ? kDefault : kSpace, 0, 4, 4, 3);
        cap(kDelete, 0, 4, 7, 3);
        cap(kPaste, 0, 5, 0, 3);
        cap(kCancel, 0, 5, 3, 3);
        cap(kDone, 0, 5, 6, 4);
    }
    focus_ = int(caps_.size()) - 1; // the finishing key: a remembered text is one press away
}

char TextKeyboard::character(const Cap& key) const {
    if (symbols_) return kSymbolRows[key.row][int(key.x)];
    return upper_ ? char(std::toupper(u8(key.c))) : key.c;
}

TextKeyboard::Result TextKeyboard::press(int i, std::string& text) {
    const Cap& k = caps_[size_t(i)];
    switch (k.key) {
    case kChar: {
        const char c = character(k);
        add(text, std::string_view(&c, 1), layout_ == Layout::Password);
        break;
    }
    case kShift: upper_ = !upper_; break;
    case kSymbols: symbols_ = !symbols_; break;
    case kSpace: add(text, " ", layout_ == Layout::Password); break;
    case kDelete: erase_last(text); break;
    case kPaste:
        if (char* clip = SDL_GetClipboardText()) {
            add(text, clip, layout_ == Layout::Password);
            SDL_free(clip);
        }
        break;
    case kCancel: return finish(Result::Cancel);
    case kDone: return finish(Result::Done);
    case kDefault: return finish(Result::Default);
    }
    return Result::None;
}

bool TextKeyboard::clickable(float x, float y) const {
    if (!open_) return false;
    for (const Cap& k : caps_)
        if (k.r.contains(x, y)) return true;
    return false;
}

int TextKeyboard::nearest(int row, float x) const {
    int best = 0;
    float best_d = 1e9f;
    for (size_t i = 0; i < caps_.size(); ++i) {
        if (caps_[i].row != row) continue;
        const float d = std::fabs(caps_[i].x + caps_[i].w / 2 - x);
        if (d < best_d) best = int(i), best_d = d;
    }
    return best;
}

TextKeyboard::Result TextKeyboard::update(const MenuInput& m, const std::vector<PointerInput::Action>& pointer,
                                          std::string& text) {
    if (!open_) return Result::None;
    using K = PointerInput::Action::Kind;
    for (const PointerInput::Action& a : pointer) {
        if (a.kind == K::Back) return finish(Result::Cancel);
        if (a.kind != K::Hover && a.kind != K::Click) continue;
        for (size_t i = 0; i < caps_.size(); ++i) {
            if (!caps_[i].r.contains(a.x, a.y)) continue;
            focus_ = int(i);
            if (a.kind == K::Click)
                if (Result r = press(int(i), text); r != Result::None) return r;
            break;
        }
    }
    // Up/Down to the nearest key of the next row, Left/Right along the row; both wrap around.
    const Cap& f = caps_[size_t(focus_)];
    if (int v = m.vertical()) {
        focus_ = nearest((f.row + v + rows_) % rows_, f.x + f.w / 2);
    } else if (int h = m.horizontal()) {
        std::vector<int> row;
        for (size_t i = 0; i < caps_.size(); ++i)
            if (caps_[i].row == f.row) row.push_back(int(i));
        const int at = int(std::find(row.begin(), row.end(), focus_) - row.begin());
        focus_ = row[size_t((at + h + int(row.size())) % int(row.size()))];
    }
    if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return finish(Result::Cancel);
    if (m.pressed(PadButton::Start)) return finish(Result::Done);
    if (m.pressed(PadButton::Square)) erase_last(text);
    if (m.pressed(PadButton::Cross)) return press(focus_, text);
    return Result::None;
}

void TextKeyboard::draw(Ui& ui, const std::string& text) {
    if (!open_) return;
    const bool touch = ui.touch();
    const auto s = ui.safe();
    const auto& p = ui.palette();
    const float header = 55, foot = 6, usable_h = s.h - ui.footer_height();
    const float kh = std::min(touch ? 46.0f : 36.0f, std::floor((usable_h - header - foot) / float(rows_)));
    const float most = layout_ == Layout::Number ? (touch ? 90.0f : 78.0f) : (touch ? 55.0f : 43.0f);
    const float kw = std::min(most, std::floor((s.w - 16) / float(cols_)));
    const float gw = float(cols_) * kw, w = gw + 12;
    const float h = header + float(rows_) * kh + foot;
    const float x = std::floor(s.x + (s.w - w) / 2), y = std::floor(s.y + (usable_h - h) / 2);
    ui.fill(0, 0, ui.width(), ui.height(), Color{0,0,0,169});
    ui.fill(x, y, w, h, p.dark);
    ui.gradient({x, y, w, 24}, p.chrome, p.panel);
    ui.label({x + 12, y, w - 24, 24}, title_, 17, p.ink, 0, FontFace::Title);
    const UiRect box{x + 8, y + 25, gw - 4, 28};
    ui.fill(box.x, box.y, box.w, box.h, p.paper);
    std::string shown = text + "_";
    for (size_t from = 0; Ui::measure(shown, 17) > box.w - 16 && from < text.size();)
        shown = "..." + text.substr(++from) + "_";
    ui.label(inset(box, 8), shown, 17, p.text);
    // Adjacent hit areas share an edge even where the key faces have a gap.
    for (size_t i = 0; i < caps_.size(); ++i) {
        Cap& k = caps_[i];
        k.r = {x + 6 + k.x * kw, y + header + float(k.row) * kh, k.w * kw, kh};
        std::string label;
        switch (k.key) {
        case kChar: label = std::string(1, character(k)); break;
        case kSymbols: label = symbols_ ? "ABC" : "!@#"; break;
        case kShift: label = "Shift"; break;
        case kSpace: label = "Space"; break;
        case kDelete: label = "Delete"; break;
        case kPaste: label = "Paste"; break;
        case kCancel: label = "Cancel"; break;
        case kDone: label = done_; break;
        case kDefault: label = "Default"; break;
        }
        const bool focused = int(i) == focus_;
        menu_button(ui, k.r, label, focused || (k.key == kShift && upper_), k.key == kDone);
        if (focused && !touch) ui.frame(k.r.x, k.r.y, k.r.w, k.r.h, p.ink);
    }
    menu_footer(ui, "{Cross} Type   {Square} Delete   {Start} " + done_ + "   {Triangle} Cancel");
}

TextKeyboard::Result text_field_event(const SDL_Event& e, std::string& s, bool pad_typing, bool password) {
    using R = TextKeyboard::Result;
    if (e.type == SDL_EVENT_TEXT_INPUT) {
        add(s, e.text.text, password);
    } else if (e.type == SDL_EVENT_KEY_DOWN) {
        if (e.key.key == SDLK_BACKSPACE) erase_last(s);
        else if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) return R::Done;
        else if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) return R::Cancel;
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && pad_typing) {
        static const std::string kChars = "0123456789.:abcdefghijklmnopqrstuvwxyz-_[]";
        auto cycle = [&](int d) {
            if (s.empty()) s += '0';
            size_t i = kChars.find(char(std::tolower(u8(s.back()))));
            i = i == std::string::npos ? 0 : (i + kChars.size() + size_t(d)) % kChars.size();
            s.back() = kChars[i];
        };
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: cycle(1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: cycle(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: if (s.size() < TextKeyboard::kMaxLength) s += s.empty() ? '0' : s.back(); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: if (!s.empty()) s.pop_back(); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_START: return R::Done;
        case SDL_GAMEPAD_BUTTON_EAST: return R::Cancel;
        default: break;
        }
    }
    return R::None;
}

bool use_game_keyboard(App& app, bool via_pad) {
#if GT3R_XR
    if (app.xr()) return true;
#endif
    return via_pad || app.touch_ui();
}

void start_text_input(SDL_Window* window, bool game_keyboard, SDL_PropertiesID props) {
    if (!window) return;
    // SDL reads the hint as text input starts: "0" leaves the screen keyboard closed.
    if (game_keyboard) SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");
    else SDL_ResetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD);
    SDL_StartTextInputWithProperties(window, props);
}

void stop_text_input(SDL_Window* window) {
    if (window) SDL_StopTextInput(window);
}

} // namespace gt3r
