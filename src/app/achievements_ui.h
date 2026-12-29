#pragma once

#include "achievements/client.h"
#include "app/landscape.h"
#include "app/text_keyboard.h"

namespace gt3r::ra {

// Shared by each game's Settings screen. Owns text only while the page
// is open. Menu bindings and hit testing use the host game's UI layout.
class Page {
public:
    ~Page();
    void event(const SDL_Event& e);
    bool update(Client& client, SDL_Window* window, const MenuInput& menu,
                const std::vector<MenuAction>& actions, double dt, bool touch);
    void render(Client& client, Ui& ui);
    bool clickable(float x, float y) const;
    void cancel() { rows_.cancel(); }

private:
    void edit(SDL_Window* window, int field, bool touch);
    void refresh(Client& client);
    void filter();
    void forget_password();
    int count(const Client& client) const;

    MenuList rows_;
    UiRect back_{}, cancel_{}, confirm_{};
    TextKeyboard keys_;
    TextKeyboard::Result typed_ = TextKeyboard::Result::None;
    SDL_Window* window_ = nullptr;
    int field_ = -1, filter_ = 0, earned_ = 0;
    bool remember_ = false, asking_ = false, yes_ = false, active_ = false;
    std::string username_, password_, input_, error_;
    std::vector<Achievement> items_;
    std::vector<size_t> visible_;
};

void draw_notifications(const Client& client, Ui& ui);

} // namespace gt3r::ra
