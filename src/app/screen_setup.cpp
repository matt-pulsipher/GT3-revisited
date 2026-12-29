// First-run disc selection, the Revisited launcher and Developer tools.
// The three pages share the landscape layout and direct touch controls.

#include "app/app.h"
#include "app/launcher.h"
#include "game/gt_mode_menu.h"
#include "game/save_library.h"
#include "app/screen_registry.h"
#include "app/updates.h"
#include "app/suspend_ux.h"

#include "base/file.h"
#include "base/log.h"
#include "game/gt_save.h"
#include "menu/flow/game_hooks.h"
#include "menu/flow/menu_set.h"
#include "gt3r_version.h"
#include "platform/recent_discs.h"

#include <algorithm>
#include <cmath>

namespace gt3r {

namespace {

// iOS apps do not quit themselves (Apple's guidelines; the app switcher closes them): no Quit
// item there, and Triangle on these top screens stays where it is.
#if defined(SDL_PLATFORM_IOS)
constexpr bool kCanQuit = false;
#else
constexpr bool kCanQuit = true;
#endif

constexpr const char* kVersion = "v" GT3R_VERSION;

class SetupScreen : public Screen {
public:
    SetupScreen() {
        chooser_.can_quit = kCanQuit;
        chooser_.settings = true;
        chooser_.title = "GT3 Revisited";
        chooser_.game = "Gran Turismo 3";
        chooser_.version = kVersion;
    }
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool update_prompts() const override { return true; }
    bool clickable(float x, float y) const override { return chooser_.clickable(x, y); }
    void cancel_contact() override { pointer_.clear(); chooser_.cancel(); }
    void on_event(App&, const SDL_Event& e) override {
        if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) refresh_ = true;
        pointer_.event(e, true);
    }
    void update(App& app, double dt) override {
        if (auto library = app.recent_discs(); refresh_ || library != library_ || failed_ != app.failed_disc_path()) {
            refresh_ = false;
            library_ = std::move(library);
            failed_ = app.failed_disc_path();
            chooser_.discs.clear();
            for (const std::string& path : library_) {
                if (!App::disc_available(path) || platform::same_disc_path(path, failed_)) continue;
                const auto rec = app.disc_record(path);
                chooser_.discs.push_back({path, platform::disc_file_name(path), rec ? platform::disc_record_label(*rec) : ""});
            }
        }
        const int i = chooser_.update(app.menu(), pointer_.take(), dt);
        if (i == DiscChooser::kQuit) app.quit();
        else if (i == DiscChooser::kBrowse) app.show_open_dialog();
        else if (i == DiscChooser::kSettings) app.push(make_settings_screen());
        else if (i == DiscChooser::kUpdates) updates().open_dialog();
        else if (i >= 0) app.request_disc(chooser_.discs[size_t(i)].path);
    }

    void render(App& app, Ui& ui) override {
        chooser_.badge = updates().badge_text();
        chooser_.error = app.last_error();
        if (!failed_.empty()) {
            const size_t i = chooser_.error.find(failed_);
            if (i != std::string::npos) chooser_.error.replace(i, failed_.size(), platform::disc_file_name(failed_));
            else chooser_.error = "Could not open " + platform::disc_file_name(failed_) + ". " + chooser_.error;
        }
        chooser_.render(ui);
    }
private:
    DiscChooser chooser_;
    PointerInput pointer_;
    std::vector<std::string> library_;
    std::string failed_;
    bool refresh_ = true;
};

// Keep registration as the single source of available player screens and
// developer tools. The launcher groups a few of those destinations.
class HubScreen : public Screen {
public:
    explicit HubScreen(bool developer) {
        home_.developer = developer;
        home_.quit = !developer && kCanQuit;
        home_.version = kVersion;
        for (const auto& entry : screen_registry())
            if (entry.player != developer) entries_.push_back(&entry);
        std::stable_sort(entries_.begin(), entries_.end(), [](auto* a, auto* b) { return a->order < b->order; });
    }
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool update_prompts() const override { return !home_.developer; }
    bool clickable(float x, float y) const override { return media_.active() || home_.clickable(x, y); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }
    void cancel_contact() override { pointer_.clear(); home_.cancel(); }

    void update(App& app, double dt) override {
        if (!home_.developer && --look_ <= 0) {
            look_ = 30;
            const race::suspend::SuspendSaves saves(game::user_data_dir(), app.vfs()->disc_key());
            const std::string stamp = saves.stamp();
            if (stamp != stamp_) {
                stamp_ = stamp;
                const auto runs = saves.runs();
                resume_ = runs.empty() ? "" : suspend_ux::run_text(runs.front()).title;
                refresh_ = true;
            }
        }
        if (refresh_) build(app);
        const auto pointer = pointer_.take();
        if (media_.active()) {
            const int i = media_.update(app.menu(), pointer, dt);
            if (i >= 0) app.push(entries_[size_t(i ? movies_ : music_)]->factory());
            return;
        }
        const int action = home_.update(app.menu(), pointer, dt);
        if (action == Launcher::kNone) return;
        refresh_ = true;
        switch (action) {
        case Launcher::kBack: app.pop(); break;
        case Launcher::kQuit: app.quit(); break;
        case Launcher::kDisc: app.push(make_settings_screen(kSettingsTabDisc)); break;
        case Launcher::kUpdates: updates().open_dialog(); break;
        case kDeveloper: app.push(make_developer_screen()); break;
        case kResume: app.push(make_suspended_screen()); break;
        case kControls: app.push(make_settings_screen(kSettingsTabControls)); break;
        case kSaves: app.push(make_saved_games_screen()); break;
        case kMedia:
            media_.open("Music & movies", {entries_[size_t(music_)]->title, entries_[size_t(movies_)]->title});
            break;
        default:
            if (action >= 0 && action < int(entries_.size())) app.push(entries_[size_t(action)]->factory());
            break;
        }
    }

    void render(App& app, Ui& ui) override {
        if (refresh_) build(app);
        if (!home_.developer) home_.badge = updates().badge_text();
        for (auto& item : home_.items)
            if (item.key == kControls) item.note = ui.touch() ? "Touch screen" : app.input().device_name(0);
        home_.render(ui);
        media_.draw(ui);
    }

private:
    enum { kDeveloper = -10, kResume = -11, kControls = -12, kSaves = -13, kMedia = -14 };
    int index(std::string_view id) const {
        for (size_t i = 0; i < entries_.size(); ++i)
            if (id == entries_[i]->id) return int(i);
        return -1;
    }

    void build(App& app) {
        refresh_ = false;
        home_.items.clear();
        const DiscInfo& d = app.disc()->info();
        home_.disc = d.description.empty() ? short_serial(d.serial) : d.description;
        home_.release = short_serial(d.serial) + "  v" + d.version;
        home_.notice = d.problem;
        if (home_.notice.empty() && !d.verified && !d.reported)
            home_.notice = d.modified ? "Modified release" : "Unknown release. Compatibility may vary.";
        if (home_.developer) {
            music_ = index("jukebox");
            movies_ = index("movies");
            const bool group_media = music_ >= 0 && movies_ >= 0;
            for (size_t i = 0; i < entries_.size(); ++i) {
                if (group_media && int(i) == movies_) continue;
                if (group_media && int(i) == music_)
                    home_.items.push_back({kMedia, "Music & movies", {}, MenuIcon::Music});
                else
                    home_.items.push_back({int(i), entries_[i]->title, {}, MenuIcon::Files});
            }
            // Balance the columns by visible rows after grouping the media screens.
            for (size_t i = (home_.items.size() + 1) / 2; i < home_.items.size(); ++i)
                home_.items[i].column = 1;
            return;
        }
        auto add = [&](std::string_view id, MenuIcon icon, int col = 0, std::string note = {}) {
            const int i = index(id);
            if (i >= 0) home_.items.push_back({i, entries_[size_t(i)]->title, std::move(note), icon, col});
        };
        add("boot", MenuIcon::Play);
        if (!resume_.empty()) home_.items.push_back({kResume, "Resume race", resume_, MenuIcon::Resume});
        add("quickrace", MenuIcon::Flag);
        add("race", MenuIcon::Timer);
        add("online", MenuIcon::Network);
        add("eventcreator", MenuIcon::Edit);
        add("database", MenuIcon::Car);
        add("settings", MenuIcon::Settings, 1);
        home_.items.push_back({kControls, "Controls", {}, MenuIcon::Controls, 1});
        const auto& mods = app.vfs()->mods();
        const auto active = std::count_if(mods.begin(), mods.end(), [](const ModInfo& mod) { return mod.active(); });
        add("mods", MenuIcon::Mods, 1, std::to_string(active) + " active");
        std::string save;
        const auto path = game::current_save_path();
        if (const auto state = game::read_save(path)) save = game::SaveLibrary::display_name(*state, path);
        home_.items.push_back({kSaves, "Saved games", save, MenuIcon::Save, 1});
        add("saveeditor", MenuIcon::Edit, 1);
        add("achievements", MenuIcon::Trophy, 1, "Casual Mode");
        for (size_t i = 0; i < entries_.size(); ++i) {
            if (std::none_of(home_.items.begin(), home_.items.end(), [i](const LaunchItem& it) { return it.key == int(i); }))
                home_.items.push_back({int(i), entries_[i]->title, {}, MenuIcon::Files, 1});
        }
        home_.items.push_back({kDeveloper, "Developer tools", {}, MenuIcon::Tools, 1});
    }

    std::vector<const ScreenEntry*> entries_;
    Launcher home_;
    PointerInput pointer_;
    MenuChoices media_;
    bool refresh_ = true;
    std::string stamp_, resume_;
    int look_ = 0, music_ = -1, movies_ = -1;
};

} // namespace

std::unique_ptr<Screen> make_setup_screen() { return std::make_unique<SetupScreen>(); }
std::unique_ptr<Screen> make_hub_screen() { return std::make_unique<HubScreen>(false); }
std::unique_ptr<Screen> make_developer_screen() { return std::make_unique<HubScreen>(true); }

std::vector<ScreenEntry>& screen_registry() {
    static std::vector<ScreenEntry> r;
    return r;
}

} // namespace gt3r
