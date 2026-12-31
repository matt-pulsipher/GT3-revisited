#pragma once
#include "app/landscape.h"
#include "app/overlay_settings.h"
#include "vfs/mod_settings.h"
#include "vfs/vfs.h"
#include <functional>
#include <memory>

namespace gt3r {
// One editor for the installed Mods list and the catalog. Only the catalog
// provides a storage adapter, to check the submission receipt on each operation.
class ModSettingsEditor {
public:
    struct Host {
        std::function<void(std::vector<ModInfo>*)> rescan;
        std::function<void(const std::string&, bool)> set_enabled;
        const overlay::Host* overlays = nullptr;
        std::function<void(const overlay::Extension&, bool)> allow{};
        std::function<void(const overlay::Extension&, bool)> mute{};
    };
    template <class App> static Host callbacks(App& app) {
        return {[&app](auto* mods) { app.rescan_mods(mods); },
                [&app](const auto& id, bool on) { app.set_mod_enabled(id, on); },
                &app.overlays,
                [&app](const overlay::Extension& ext, bool on) {
                    ext.allow(app.config(), on);
                    app.save_config();
                },
                [&app](const overlay::Extension& ext, bool on) {
                    ext.mute(app.config(), on);
                    app.save_config();
                }};
    }
    struct Storage {
        std::function<ModSettings()> read;
        std::function<void(const ModSettings&)> write;
        std::function<void()> cancel;
    };
    enum class Result { Editing, Cancelled, Saved, Failed };
    ModSettingsEditor();
    ~ModSettingsEditor();
    template <class App> void open(App& app, const ModInfo& mod) {
        open(app.window(), app.mods_dir(), *app.vfs(), app.config(), mod,
             callbacks(app));
    }
    void open(SDL_Window*, std::string mods, const Vfs&, const IniDocument&, const ModInfo&, Host, Storage storage = {},
              std::string title = {});
    bool active() const { return bool(state_); }
    bool busy() const;
    bool clickable(float x, float y) const;
    void cancel_contact();
    void event(const SDL_Event&);
    Result update(const MenuInput&, const std::vector<MenuAction>&, double dt);
    void draw(Ui&, SDL_Texture* picture = nullptr);
    std::string folder, message;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace gt3r
