#include "race/pause_menu.h"

#include "base/log.h"
#include "menu/flow/menu_controller.h"
#include "menu/menu_text.h"
#include "text/game_font.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <deque>
#include <utility>

namespace gt3r::race {

namespace {

using menu::flow::key_bit;
using menu::flow::MenuKey;

const menu::Element* find_element(const menu::MenuScene& s, const std::string& name) {
    if (s.file().pages.empty()) return nullptr;
    for (const menu::Layer& l : s.file().pages[0].layers) {
        for (const menu::Element& e : l.elements)
            if (e.name == name) return &e;
        for (const menu::Element& e : l.widgets)
            if (e.name == name) return &e;
    }
    return nullptr;
}

// SUSPEND & EXIT (ours): the space between two buttons and the window's width beyond them, as the disc's three-button
// window (pause3) has them; its width in buttons.
constexpr float kButtonGap = 8, kWindowMargin = 56, kSuspendWidth = 1.5f;
constexpr float kPlainEnd = 0.15f; // the share of the OK button's picture at each side that is blank button

} // namespace

bool PauseMenu::load(const Vfs& vfs, SDL_Renderer* r, text::GameFonts& fonts, const std::string& lang) {
    static const char* const kFiles[3] = {"pause1", "pause3", "pause2"}; // Race, Retry, Replay
    bool any = false;
    for (int i = 0; i < 3; ++i) {
        try {
            scenes_[i] = menu::MenuScene::load(vfs, "menu/" + lang + "/" + kFiles[i] + ".pmb");
            any = true;
        } catch (const std::exception& e) {
            LOG_WARN("Pause menu %s: %s", kFiles[i], e.what());
            scenes_[i].reset();
        }
    }
    renderer_ = std::make_unique<menu::MenuRenderer>(r);
    if (fonts.loaded()) renderer_->set_text_drawer(menu::make_game_font_drawer(fonts));
    return any;
}

std::vector<PauseMenu::Button> PauseMenu::row() const {
    if (asks_suspend()) return {{"suspend", 6, true}, {"exit", 4, true}, {"cancel", 1, true}};
    if (confirm_) return {{"ok", 4, true}, {"cancel", 1, true}};
    switch (kind_) {
    case Kind::Race: return {{"continue", 3, true}, {"exit", 1, true}};
    case Kind::Retry: return {{"continue", 3, true}, {"exit", 1, true}, {"retry", 5, retry_enabled_}};
    case Kind::Replay: return {{"continue", 3, true}, {"exit", 4, true}, {"replay", 1, true}};
    }
    return {};
}

void PauseMenu::open(Kind kind) {
    kind_ = kind;
    confirm_ = false;
    cursor_ = 0;
    blink_ = 1.0f;
    ignore_ = 0xFFFF;
    held_ = 0;
    repeat_ = 0;
    acc_ = 0;
    sounds_.clear();
}

void PauseMenu::set_cursor(int i) {
    cursor_ = std::clamp(i, 0, int(row().size()) - 1);
    blink_ = 1.0f;
}

PauseMenu::Result PauseMenu::tick(u16 held) {
    ignore_ &= held;
    held &= u16(~ignore_);
    const u16 pressed = held & u16(~held_);
    held_ = held;
    // Directions: an event on the press, then after 30 frames every 3 frames.
    const u16 prev_keys = key_bit(MenuKey::Left) | key_bit(MenuKey::Up);
    const u16 next_keys = key_bit(MenuKey::Right) | key_bit(MenuKey::Down);
    bool prev = false, next = false;
    if (pressed & (prev_keys | next_keys)) {
        repeat_ = 0;
        prev = pressed & prev_keys, next = !prev && (pressed & next_keys);
    } else if (held & (prev_keys | next_keys)) {
        ++repeat_;
        if (repeat_ >= 30 && (repeat_ - 30) % 3 == 0) prev = held & prev_keys, next = !prev && (held & next_keys);
    } else {
        repeat_ = 0;
    }
    const bool ok = pressed & key_bit(MenuKey::Confirm);
    const bool cancel = !ok && (pressed & key_bit(MenuKey::Cancel));
    if (ok) sounds_.push_back("ok");
    else if (cancel) sounds_.push_back("cancel");
    // The selected button's light copy: alpha 1 -> 0 by 1/30 per frame, then 1 again.
    blink_ -= 1.0f / 30.0f;
    if (blink_ < 0) blink_ = 1.0f;

    std::vector<Button> b = row();
    if (ok) return choose();
    if (cancel) {
        if (!confirm_) return Result::Continue;
        confirm_ = false;
        cursor_ = 0; // the row is rebuilt on CONTINUE
        blink_ = 1.0f;
        return Result::None;
    }
    int nc = cursor_;
    if (prev && cursor_ > 0) nc = cursor_ - 1;
    if (next && cursor_ + 1 < int(b.size()) && b[size_t(cursor_ + 1)].enabled) nc = cursor_ + 1;
    if (nc != cursor_) {
        cursor_ = nc;
        blink_ = 1.0f;
        sounds_.push_back("cursor");
    }
    return Result::None;
}

PauseMenu::Result PauseMenu::choose() {
    std::vector<Button> b = row();
    const Button& c = b[size_t(std::clamp(cursor_, 0, int(b.size()) - 1))];
    if (!c.enabled) return Result::None;
    switch (c.id) {
    case 3: return Result::Continue;
    case 5: return Result::Retry;
    case 6: return Result::Suspend;
    case 4: return Result::Exit; // OK in the question, or the replay's EXIT
    case 1:
        if (kind_ == Kind::Replay && !confirm_) return Result::ReplayOptions;
        confirm_ = !confirm_; // EXIT asks; CANCEL goes back to the row
        cursor_ = confirm_ ? int(row().size()) - 1 : 0; // the question starts on CANCEL; the row on CONTINUE
        blink_ = 1.0f;
        return Result::None;
    default: return Result::None;
    }
}

std::optional<SDL_FRect> PauseMenu::button_box(int i) const {
    const std::optional<menu::MenuScene>& sc = scenes_[int(kind_)];
    if (!sc) return std::nullopt;
    const std::vector<Button> b = row();
    const std::string& name = b[size_t(i)].name;
    const menu::Element* e = find_element(*sc, name == "suspend" ? "m_ok" : "m_" + name);
    if (!e) return std::nullopt;
    SDL_FRect box{e->x, e->y, e->w, e->h};
    if (const menu::Element* bg = find_element(*sc, "bg"); bg && asks_suspend()) { // three in the middle of the window
        const float left = bg->x + bg->w / 2 - ((2 + kSuspendWidth) * e->w + 2 * kButtonGap) / 2;
        box.x = i == 0 ? left : left + (kSuspendWidth + float(i - 1)) * e->w + float(i) * kButtonGap;
        if (i == 0) box.w *= kSuspendWidth;
    }
    return box;
}

int PauseMenu::button_at(float x, float y) const {
    std::vector<Button> b = row();
    for (int i = 0; i < int(b.size()); ++i) {
        const std::optional<SDL_FRect> e = button_box(i);
        if (e && b[size_t(i)].enabled && x >= e->x && x <= e->x + e->w && y >= e->y && y <= e->y + e->h) return i;
    }
    return -1;
}

bool PauseMenu::hover(float x, float y) {
    const int i = button_at(x, y);
    if (i < 0) return false;
    if (i != cursor_) {
        cursor_ = i, blink_ = 1.0f;
        sounds_.push_back("cursor");
    }
    return true;
}

PauseMenu::Result PauseMenu::tap(float x, float y) {
    const int i = button_at(x, y);
    if (i < 0) return Result::None;
    if (i != cursor_) {
        hover(x, y);
        return Result::None;
    }
    sounds_.push_back("ok");
    return choose();
}

PauseMenu::Result PauseMenu::update(u16 held, double dt) {
    acc_ += dt;
    Result out = Result::None;
    int n = 0;
    while (acc_ >= 1.0 / 60.0 && n < 8) {
        acc_ -= 1.0 / 60.0;
        ++n;
        out = tick(held);
        if (out != Result::None) break;
    }
    if (n >= 8) acc_ = 0;
    return out;
}

void PauseMenu::draw(SDL_Renderer*, const SDL_FRect& dst) {
    const std::optional<menu::MenuScene>& sc = scenes_[int(kind_)];
    if (!sc || !renderer_) return;
    renderer_->set_scene(&*sc);
    std::vector<menu::ElementDraw> list;
    auto add = [&](const std::string& name, float alpha, const std::optional<SDL_FRect>& box = std::nullopt) {
        if (const menu::Element* e = find_element(*sc, name)) {
            menu::ElementDraw d;
            d.element = e;
            d.alpha = alpha;
            if (box) d.has_box = true, d.box = *box;
            list.push_back(d);
        }
    };
    const bool ours = asks_suspend();
    std::vector<Button> b = row();
    std::deque<menu::Element> made; // SUSPEND & EXIT's parts, for the length of this draw
    // SUSPEND & EXIT: the OK button's two ends, the blank button between them drawn out, and the words.
    auto add_suspend = [&](const std::string& from, float alpha, const SDL_FRect& box) {
        const menu::Element* ok = find_element(*sc, from);
        if (!ok || !ok->image) return;
        const float end = ok->w * kPlainEnd;
        const struct { float x, w, u0, u1; } parts[3] = {{box.x, end, 0, kPlainEnd},
                                                          {box.x + end, box.w - 2 * end, kPlainEnd, kPlainEnd},
                                                          {box.x + box.w - end, end, 1 - kPlainEnd, 1}};
        for (const auto& p : parts) {
            menu::Element& e = made.emplace_back(*ok);
            for (size_t k = 0; k < 8; k += 2) e.image->uv[k] = p.u0 + ok->image->uv[k] * (p.u1 - p.u0);
            menu::ElementDraw d;
            d.element = &e;
            d.alpha = alpha;
            d.has_box = true, d.box = {p.x, box.y, p.w, box.h};
            list.push_back(d);
        }
    };

    // Every window dims the picture (bg1, full screen) and darkens its band (bg) (the
    // reference captures of the replay and licence pauses).
    add("bg1", 1.0f);
    std::optional<SDL_FRect> window;
    if (const menu::Element* bg = find_element(*sc, "bg"); bg && ours) {
        const float w = std::max(bg->w, (2 + kSuspendWidth) * button_box(1).value_or(SDL_FRect{}).w + 2 * kButtonGap + kWindowMargin);
        window = SDL_FRect{bg->x + bg->w / 2 - w / 2, bg->y, w, bg->h};
    }
    add("bg", 1.0f, window);
    if (confirm_) {
        const size_t at = list.size();
        add("exit_message", 1.0f);
        if (ours && b[size_t(cursor_)].name == "suspend" && list.size() > at)
            list[at].text = std::make_shared<const std::string>("Exit now and resume later?");
    }
    for (int i = 0; i < int(b.size()); ++i) {
        if (ours) {
            const std::optional<SDL_FRect> box = button_box(i);
            if (!box) continue;
            if (b[size_t(i)].name != "suspend") {
                add("m_" + b[size_t(i)].name, 1.0f, box);
                if (i == cursor_) add("m_" + b[size_t(i)].name + "_sel", blink_, box);
                continue;
            }
            add_suspend("m_ok", 1.0f, *box);
            if (i == cursor_) add_suspend("m_ok_sel", blink_, *box);
            menu::Element& e = made.emplace_back();
            e.text.emplace();
            e.text->align = 4; // the middle
            e.text->color = {0, 0, 0, 0x7F}; // (0x7F: opaque, as the layouts have it)
            e.text->font = "sw_20#1*80,83";
            e.text->text = "SUSPEND & EXIT";
            menu::ElementDraw d;
            d.element = &e;
            d.has_box = true, d.box = *box;
            list.push_back(d);
            continue;
        }
        add("m_" + b[size_t(i)].name, b[size_t(i)].enabled ? 1.0f : 0.5f);
        if (i == cursor_) add("m_" + b[size_t(i)].name + "_sel", blink_);
    }
    menu::RenderOptions ro{false, false, true, true};
    renderer_->draw_elements(list, ro, dst);
}

} // namespace gt3r::race
