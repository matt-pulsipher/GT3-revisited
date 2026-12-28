#pragma once
#include "app/landscape.h"
#include "net/gamebanana.h"
#include "vfs/vfs.h"
#include <functional>
#include <memory>

namespace gt3r {
// Shared by all three Mods pages. Construction does no I/O.
class ModBrowser {
public:
    explicit ModBrowser(gb::Transport transport = gb::get);
    bool busy() const;
    ~ModBrowser();
    struct Host {
        std::function<void(std::vector<ModInfo>*)> rescan;
        std::function<void(const std::string&, bool)> set_enabled;
    };
    template <class App> void open(int game, App& app) {
        open(game, app.data_dir(), app.window(), app.vfs(), app.config(),
             {[&app](auto* mods) { app.rescan_mods(mods); }, [&app](const auto& id, bool on) { app.set_mod_enabled(id, on); }});
    }
    void open(int game, std::string data, SDL_Window* window, const Vfs* vfs, const IniDocument& config, Host host = {});
    bool active() const { return bool(state_); }
    void event(const SDL_Event& e);
    bool clickable(float x, float y) const;
    void cancel_contact();
    // True when returning to local management.
    bool update(const MenuInput& menu, const std::vector<MenuAction>& actions, double dt);
    std::vector<ModInfo> scanned;
    void draw(Ui& ui);

private:
    gb::Transport transport_;
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace gt3r
