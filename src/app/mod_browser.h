#pragma once
#include "app/landscape.h"
#include "vfs/vfs.h"
#include <memory>

namespace gt3r {
// Shared by all three Mods pages. Construction does no I/O.
class ModBrowser {
public:
    ModBrowser();
    ~ModBrowser();
    void open(int game, std::string data, SDL_Window* window, const Vfs* vfs, const IniDocument& config);
    bool active() const { return bool(state_); }
    void event(const SDL_Event& e);
    bool clickable(float x, float y) const;
    void cancel_contact();
    // True when returning to local management.
    bool update(const MenuInput& menu, const std::vector<MenuAction>& actions, double dt);
    std::vector<ModInfo> scanned;
    void draw(Ui& ui);

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace gt3r
