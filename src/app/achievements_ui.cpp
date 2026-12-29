#include "app/achievements_ui.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace gt3r::ra {

namespace {

constexpr const char* kFilters[] = {"All", "Locked", "Unlocked"};
using Result = TextKeyboard::Result;

std::string state(const Achievement& a) {
    if (a.pending) return "Pending sync";
    if (a.unlocked) return "Unlocked";
    if (a.unsupported) return "Unavailable";
    if (a.challenge) return "Challenge active";
    return a.progress.empty() ? "Locked" : a.progress;
}

std::string mask(const std::string& value) { return std::string(value.size(), '*'); }

} // namespace

Page::~Page() {
    if (window_) stop_text_input(window_);
    forget_password();
}

void Page::forget_password() {
    std::fill(password_.begin(), password_.end(), '\0');
    password_.clear();
    std::fill(input_.begin(), input_.end(), '\0');
    input_.clear();
}

void Page::edit(SDL_Window* window, int field, bool touch) {
    field_ = field;
    input_ = field ? "" : username_;
    typed_ = Result::None;
    if (touch || !Ui::prompts_keyboard())
        keys_.open(field ? "Password" : "Username", "Done", false, field ? TextKeyboard::Layout::Password : TextKeyboard::Layout::Text);
    const SDL_PropertiesID props = SDL_CreateProperties();
    if (field) SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_TYPE_NUMBER, SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_HIDDEN);
    SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
    window_ = window;
    start_text_input(window, keys_.is_open(), props);
    SDL_DestroyProperties(props);
}

void Page::event(const SDL_Event& e) {
    if (field_ < 0) return;
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_V && (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
        if (char* clip = SDL_GetClipboardText()) {
            SDL_Event paste{};
            paste.type = SDL_EVENT_TEXT_INPUT;
            paste.text.text = clip;
            text_field_event(paste, input_, false, field_ == 1);
            SDL_free(clip);
        }
    } else if (Result r = text_field_event(e, input_, false, field_ == 1); r != Result::None) {
        typed_ = r;
    }
}

bool Page::clickable(float x, float y) const {
    if (keys_.is_open()) return keys_.clickable(x, y);
    if (asking_) return cancel_.contains(x, y) || confirm_.contains(x, y);
    return back_.contains(x, y) || rows_.at(x, y) >= 0;
}

void Page::filter() {
    visible_.clear();
    for (size_t i = 0; i < items_.size(); ++i)
        if (!filter_ || items_[i].unlocked == (filter_ == 2)) visible_.push_back(i);
    rows_.reset();
}

void Page::refresh(Client& client) {
    active_ = client.active();
    items_ = client.list();
    earned_ = int(std::count_if(items_.begin(), items_.end(), [](const auto& a) { return a.unlocked; }));
    filter_ = 0;
    filter();
}

int Page::count(const Client& client) const {
    return client.account().empty() ? 4 : 2 + int(visible_.size());
}

bool Page::update(Client& client, SDL_Window* window, const MenuInput& m,
                  const std::vector<MenuAction>& actions, double dt, bool touch) {
    if (client.active() != active_) refresh(client);
    const bool click_back = std::ranges::any_of(actions, [&](const auto& a) {
        return a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && back_.contains(a.x, a.y));
    });
    if (field_ >= 0) {
        Result r = std::exchange(typed_, Result::None);
        if (r == Result::None && keys_.is_open()) r = keys_.update(m, actions, input_);
        if (r == Result::None && click_back) r = Result::Cancel;
        if (r == Result::None) return false;
        if (r == Result::Done) {
            if (field_ == 0) username_ = input_;
            else password_ = input_;
            rows_.focus(field_ == 0 ? 1 : 3);
        }
        std::fill(input_.begin(), input_.end(), '\0');
        input_.clear();
        stop_text_input(std::exchange(window_, nullptr));
        keys_.close();
        field_ = -1;
        return false;
    }
    const bool back = click_back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
    if (asking_) {
        if (m.horizontal()) yes_ = m.horizontal() > 0;
        bool accept = m.pressed(PadButton::Cross);
        for (const auto& a : actions) {
            if (a.kind != MenuAction::Kind::Click) continue;
            if (cancel_.contains(a.x, a.y)) asking_ = false;
            if (confirm_.contains(a.x, a.y)) accept = yes_ = true;
        }
        if (accept && yes_ && !back) {
            client.sign_out();
            refresh(client);
        }
        if (accept || back) asking_ = false;
        return false;
    }
    if (back) return true;
    if (client.busy()) return false;
    int row = rows_.update(m, actions, dt, count(client));
    if (client.active() && rows_.selected == 0 && m.horizontal()) row = 0;
    if (row < 0) return false;
    error_.clear();
    if (!client.account().empty()) {
        if (row == 1) asking_ = true, yes_ = false;
        else if (row == 0 && !active_) {
            if (!client.sync_pending()) client.retry();
        }
        else if (row == 0) {
            filter_ = (filter_ + (m.horizontal() < 0 ? 2 : 1)) % 3;
            filter();
        }
    } else if (row < 2) {
        edit(window, row, touch);
    } else if (row == 2) {
        remember_ = !remember_;
    } else if (username_.empty() || password_.empty()) {
        error_ = "Enter your username and password.";
        rows_.focus(username_.empty() ? 0 : 1);
    } else {
        client.sign_in(username_, password_, remember_);
        forget_password();
        rows_.reset();
    }
    return false;
}

void Page::render(Client& client, Ui& ui) {
    menu_header(ui, "RetroAchievements", "Casual Mode", &back_);
    const auto& p = ui.palette();
    auto body = menu_body(ui);
    const bool has_account = !client.account().empty();
    const auto summary = active_ ? std::to_string(earned_) + " / " + std::to_string(items_.size()) + " unlocked" : "";
    ui.fill(body.x, body.y, body.w, 36, p.panel);
    const float width = summary.empty() ? 0 : Ui::measure(summary, 16) + 24;
    ui.label({body.x + 14, body.y, body.w - width - 26, 36}, error_.empty() ? client.status() : error_, 16,
             error_.empty() ? p.ink : Color{255,164,154});
    if (width) ui.label({body.right() - width - 14, body.y, width, 36}, summary, 16, p.bright, 1);
    body.y += 36;
    body.h = std::max(0.0f, body.h - 36);
    if (client.sync_pending() && active_)
        body = menu_message(ui, body, "Some unlocks are waiting to sync. Keep the game open while it reconnects.");
    if (active_ && rows_.selected >= 2 && rows_.selected < count(client)) {
        const auto& a = items_[visible_[size_t(rows_.selected - 2)]];
        body = menu_message(ui, body, a.description, false, 5);
    } else if (!has_account) {
        body = menu_message(ui, body, "Signing in shares game activity and unlocks with RetroAchievements. "
                            "Remember me saves a login token on this device. Your password is never saved.");
    } else if (active_ && visible_.empty()) {
        body = menu_message(ui, body, "No achievements match this filter.");
    }
    const float pitch = std::clamp(std::floor(body.h / 4), ui.touch() ? 44.0f : 36.0f, 52.0f);
    rows_.draw(ui, body, count(client), [&](int i, UiRect box, bool selected, bool pressed) {
        std::string name, value;
        if (!has_account) {
            const char* fields[] = {"Username", "Password", "Remember me", "Sign in"};
            name = fields[i];
            if (i == 0) value = field_ == 0 ? input_ + "_" : username_;
            if (i == 1) value = field_ == 1 ? mask(input_) + "_" : mask(password_);
            if (i == 2) value = remember_ ? "Yes" : "No";
        } else if (i == 0) {
            name = active_ ? "Show achievements" : client.sync_pending() ? "Waiting for sync" :
                   client.signed_in() ? "Retry" : "Retry sign-in";
            if (active_) value = kFilters[filter_];
        } else if (i == 1) {
            name = client.signed_in() ? "Sign out" : "Forget saved login";
            value = client.account();
        } else {
            const auto& a = items_[visible_[size_t(i - 2)]];
            name = a.title;
            value = (a.pending && !client.sync_pending() ? "Unlocked" : state(a)) + "    " + std::to_string(a.points) + " pts";
        }
        menu_row(ui, box, name, value, selected, false, !client.busy(), pressed);
    }, false, pitch);
    menu_footer(ui, field_ >= 0 ? "Enter to finish   Esc to cancel" : "{Up/Down} Select   {Cross} Choose   {Triangle} Back");
    if (keys_.is_open()) keys_.draw(ui, field_ == 1 ? mask(input_) : input_);
    if (asking_) {
        const std::string lines[] = {client.sync_pending() ? "Unsynced unlocks may be lost. Sign out anyway?" :
                                     "Remove the saved login for " + client.account() + " from this device?"};
        menu_dialog(ui, "Sign out?", lines, "Cancel", "Sign out", yes_, cancel_, confirm_);
    }
}

void draw_notifications(const Client& client, Ui& ui) {
    const Notice* notice = client.notice();
    const std::string challenge = client.challenge();
    if (!notice && challenge.empty()) return;
    const auto& p = ui.palette();
    const auto s = ui.safe();
    const float w = std::min(285.0f, s.w - 16), x = s.right() - w - 8, y = s.y + 8;
    if (notice) {
        ui.fill(x, y, w, 44, Color{10,15,24,235});
        ui.fill(x, y, 3, 44, p.bright);
        ui.label({x + 11, y + 3, w - 21, 17}, notice->title, 12, p.bright);
        ui.label({x + 11, y + 18, w - 21, 22}, notice->detail, 16, p.ink, 0, FontFace::Title);
    }
    if (!challenge.empty()) {
        const float top = y + (notice ? 47 : 0);
        ui.fill(x, top, w, 22, Color{10,15,24,211});
        ui.label({x + 11, top, w - 21, 22}, "Challenge   " + challenge, 12, p.ink);
    }
}

} // namespace gt3r::ra
