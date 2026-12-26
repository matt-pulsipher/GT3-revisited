#pragma once

#include "app/landscape.h"
#include "app/text_keyboard.h"

#include <cctype>

namespace gt3r {

inline std::string menu_key(std::string_view text) {
    std::string key;
    for (unsigned char c : text)
        if (c >= 128 || std::isalnum(c)) key.push_back(char(std::tolower(c)));
    return key;
}

// Keep the original game index separate from the position in a filtered list.
// Only rebuild on an edit or on a source change, never while dragging.
class MenuIndex {
public:
    MenuList list;
    std::string query;
    int size() const { return int(rows_.size()); }
    int row(int i) const { return rows_[size_t(i)]; }
    int current() const { return size() ? row(list.selected) : -1; }
    void focus(int id) {
        auto it = std::find(rows_.begin(), rows_.end(), id);
        list.focus(it == rows_.end() ? 0 : int(it - rows_.begin()));
    }
    template<class Name>
    void filter(int count, int id, Name name) {
        const auto key = menu_key(query);
        rows_.clear();
        for (int i = 0; i < count; ++i)
            if (key.empty() || menu_key(name(i)).find(key) != std::string::npos) rows_.push_back(i);
        list.reset();
        focus(id);
    }
private:
    std::vector<int> rows_;
};

// Search edits are private until accepted. A physical keyboard and the pad
// can type in the same box. A typed letter must never also invoke a shortcut.
class MenuSearch {
public:
    ~MenuSearch() { close(); }
    bool active() const { return keyboard_.is_open(); }
    bool clickable(float x, float y) const {
        return compact_ ? done_.contains(x, y) || cancel_.contains(x, y) : keyboard_.clickable(x, y);
    }
    void event(const SDL_Event& e) {
        if (e.type != SDL_EVENT_KEY_DOWN && e.type != SDL_EVENT_TEXT_INPUT) return;
        if (active()) {
            typing_ = true;
            if (typed_ == Result::None) typed_ = text_field_event(e, edit_, false);
        } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                   (e.key.scancode == SDL_SCANCODE_F || e.key.scancode == SDL_SCANCODE_SLASH)) {
            shortcut_ = true;
        }
    }
    bool requested(const MenuInput& m) { return std::exchange(shortcut_, false) || m.pressed(PadButton::L2); }
    void open(SDL_Window* window, const std::string& title, const std::string& query) {
        close();
        title_ = title;
        edit_ = query;
        window_ = window ? SDL_GetWindowID(window) : 0;
        keyboard_.open(title, "Search", false);
        start_text_input(window, true);
    }
    void close() {
        if (window_) stop_text_input(SDL_GetWindowFromID(std::exchange(window_, 0u)));
        keyboard_.close();
        compact_ = shortcut_ = typing_ = false;
        typed_ = Result::None;
    }
    bool update(const MenuInput& m, const std::vector<PointerInput::Action>& pointer, std::string& query) {
        Result r = std::exchange(typed_, Result::None);
        if (r == Result::None && compact_) {
            for (const auto& a : pointer) {
                if (a.kind == MenuAction::Kind::Back) r = Result::Cancel;
                if (a.kind != MenuAction::Kind::Click) continue;
                if (cancel_.contains(a.x, a.y)) r = Result::Cancel;
                if (done_.contains(a.x, a.y)) r = Result::Done;
            }
            if (!typing_ && (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle))) r = Result::Cancel;
            if (!typing_ && m.pressed(PadButton::Start)) r = Result::Done;
        } else if (r == Result::None) {
            r = keyboard_.update(typing_ ? MenuInput{} : m, pointer, edit_);
        }
        typing_ = false;
        if (r == Result::None) return false;
        if (r == Result::Done) query = edit_;
        close();
        return r == Result::Done;
    }
    void draw(Ui& ui) {
        if (!active()) return;
        compact_ = ui.menu_device() == MenuDevice::Keyboard;
        if (!compact_) return keyboard_.draw(ui, edit_);
        const auto& p = ui.palette();
        const auto s = ui.safe();
        const float w = std::min(354.0f, s.w - 24), h = 124;
        const float x = (s.w - w) / 2 + s.x, y = (s.h - h) / 2 + s.y;
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 164});
        ui.fill(x, y, w, h, p.dark);
        ui.gradient({x, y, w, 34}, p.chrome, p.panel);
        ui.label({x + 12, y, w - 24, 34}, title_, 18, p.ink, 0, FontFace::Title);
        const UiRect field{x + 10, y + 43, w - 20, 32};
        ui.fill(field.x, field.y, field.w, field.h, p.paper);
        std::string shown = edit_ + "_";
        for (size_t i = 0; i < edit_.size() && Ui::measure(shown, 17) > field.w - 16;)
            shown = "..." + edit_.substr(++i) + "_";
        ui.label(inset(field, 8), shown, 17, p.text);
        done_ = {x + w - 144, y + 80, 136, 38};
        cancel_ = {done_.x - 122, done_.y, 122, 38};
        menu_button(ui, cancel_, "Cancel   Esc");
        menu_button(ui, done_, "Search   Enter", true);
    }
private:
    using Result = TextKeyboard::Result;
    TextKeyboard keyboard_;
    Result typed_ = Result::None;
    bool typing_ = false, shortcut_ = false;
    bool compact_ = false;
    UiRect done_, cancel_;
    std::string title_, edit_;
    SDL_WindowID window_ = 0;
};

} // namespace gt3r
