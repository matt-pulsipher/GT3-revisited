// Mods: the installed mods (on/off, details, the cars each adds and why one did not load),
// installing mods from a .zip (vfs/mod_archive.h), removing them, and the mods folder in the
// system's file manager (platform/user_files.h; on Android the Files app, since the folder is
// in private app storage there). docs/MODDING.md "Installing mods". Texture pack tools: saving
// every texture of the disc (formats/texture_pack.h) and registering a PCSX2 texture pack
// (formats/pcsx2_textures.h), docs/MODDING.md "Texture packs".

#include "app/app.h"
#include "app/landscape.h"
#include "app/overlay_settings.h"
#include "app/screen_registry.h"
#include "base/config.h"
#include "base/file.h"
#include "base/log.h"
#include "formats/pcsx2_textures.h"
#include "formats/text/charset.h"
#include "formats/texture_pack.h"
#include "game/data/car_database.h"
#include "game/data/mod_events.h"
#include "game/gt_mode_mods.h"
#include "platform/file_window.h"
#include "platform/ios_files.h"
#include "platform/windowless.h"
#include "platform/music_folder.h"
#include "platform/user_files.h"
#include "render/mod_shaders.h"
#include "vfs/mod_archive.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>

namespace gt3r {

namespace {

const SDL_DialogFileFilter kZipFilters[] = {
    {"Mod archives (.zip)", "zip"},
    {"All files", "*"},
};

bool is_zip_name(std::string_view s) { return s.size() > 4 && to_lower(s.substr(s.size() - 4)) == ".zip"; }

// Every build has a mods folder to unpack into and to open.
constexpr bool can_install() { return true; }
constexpr bool can_open_folder() { return true; }
// A file picked in the system dialog. The dialog may answer from another thread, and after the
// screen is gone, so the callback holds its own reference.
struct PickSlot {
    std::mutex mutex;
    bool answered = false;
    std::string path;  // empty: cancelled
    std::string error; // the dialog could not open
};

// Reading an archive and unpacking it, off the main thread: a big archive, or one the system
// must fetch first, takes seconds.
class InstallJob {
public:
    enum class Stage { Reading, Planned, Installing, Done, Failed };

    ~InstallJob() {
        if (thread_.joinable()) thread_.join();
    }

    void read(const std::string& path, const std::string& name, const std::string& mods_dir) {
        thread_ = std::thread([this, path, name, mods_dir] {
            std::string err;
            zip_ = ZipArchive::open(path, &err);
            if (zip_) plan_ = plan_mod_install(*zip_, name, mods_dir, &err);
            error_ = err;
            stage_.store(plan_ ? Stage::Planned : Stage::Failed, std::memory_order_release);
        });
    }
    void install(const std::string& mods_dir, const std::string& staging_dir) {
        thread_.join();
        stage_ = Stage::Installing;
        thread_ = std::thread([this, mods_dir, staging_dir] {
            std::string err;
            const bool ok = install_mod_archive(*zip_, *plan_, mods_dir, staging_dir, &progress_, &err);
            error_ = err;
            stage_.store(ok ? Stage::Done : Stage::Failed, std::memory_order_release);
        });
    }

    Stage stage() const { return stage_.load(std::memory_order_acquire); }
    // From Planned on (the worker only reads it after that).
    const ModArchivePlan& plan() const { return *plan_; }
    // Once Failed.
    const std::string& error() const { return error_; }
    float progress() const {
        const u64 total = progress_.total;
        return total ? float(double(progress_.done) / double(total)) : 0.0f;
    }

private:
    std::atomic<Stage> stage_{Stage::Reading};
    std::thread thread_;
    std::unique_ptr<ZipArchive> zip_;
    std::optional<ModArchivePlan> plan_;
    ModInstallProgress progress_;
    std::string error_;
};

// Save the disc's textures in the background while the Mods screen waits.
class TextureJob {
public:
    ~TextureJob() {
        cancel_ = true;
        if (thread_.joinable()) thread_.join();
    }

    void start(const Vfs& vfs, std::string dir) {
        thread_ = std::thread([this, &vfs, keep = vfs.weak_from_this().lock(), dir = std::move(dir)] {
            run(vfs, dir);
            done_.store(true, std::memory_order_release);
        });
    }
    bool done() const { return done_.load(std::memory_order_acquire); }
    float progress() const { return progress_.load(std::memory_order_relaxed); }
    void cancel() { cancel_ = true; }
    bool cancelled() const { return cancel_; }
    // Once done.
    const std::string& message() const { return message_; }
    bool ok() const { return ok_; }

private:
    void run(const Vfs& vfs, const std::string& dir) {
        std::vector<std::string> paths;
        if (const Volume* v = vfs.base())
            for (const Volume::Entry& e : v->entries())
                if (e.size && texture_pack::dump_reads(e.path)) paths.push_back(e.path);
        texture_pack::Dump dump(dir);
        bool written = true;
        for (size_t i = 0; i < paths.size() && !cancel_; ++i) {
            progress_ = float(i) / float(paths.size());
            std::optional<Bytes> data = vfs.read(paths[i]);
            if (!data) continue;
            try {
                dump.add_file(paths[i], *data, &written);
            } catch (const std::exception& e) {
                LOG_WARN("Textures: %s: %s", paths[i].c_str(), e.what());
            }
        }
        if (cancel_) {
            message_ = "Stopped saving textures.";
            return;
        }
        written = dump.finish() && written;
        ok_ = written;
        message_ = "Saved " + std::to_string(dump.saved()) + " textures to " + dir +
                   (written ? "." : " (some could not be written).");
    }

    std::thread thread_;
    std::atomic<bool> done_{false}, cancel_{false};
    std::atomic<float> progress_{0};
    std::string message_;
    bool ok_ = false;
};

std::string with_version(const std::string& name, const std::string& version) {
    return version.empty() ? name : name + " v" + version;
}

// Only mods declaring an overlay get this page. Approval is separate from installing a
// package, since a single ZIP can also contain ordinary textures, cars and courses.
class OverlayScreen : public Screen {
public:
    explicit OverlayScreen(const ModInfo& m)
        : id_(m.id), title_(m.name), standalone_(overlay::standalone(m)), enabled_(m.enabled) {}
    bool landscape_ui() const override { return true; }
    bool clickable(float x, float y) const override { return choices_.active() || back_.contains(x, y) || rows_.at(x, y) >= 0; }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }
    void cancel_contact() override { pointer_.clear(); rows_.cancel(); }

    void update(App& app, double dt) override {
        const auto* ext = app.overlays.find(id_);
        if (!ext) return app.pop();
        const auto actions = pointer_.take();
        auto& menu = app.menu();
        if (choices_.active()) {
            const int choice = choices_.update(menu, actions, dt);
            if (choice < 0) return;
            if (!rows_.selected) {
                const bool on = choice == 1;
                ext->allow(app.config(), on);
                if (standalone_ && enabled_ != on) {
                    enabled_ = on;
                    return app.set_mod_enabled(id_, on); // Saves and reloads both choices together.
                }
            } else ext->set(app.config(), size_t(rows_.selected - 1), choice);
            app.save_config();
            app.overlays.reload(app.vfs(), app.config());
            return;
        }
        if (menu.pressed(PadButton::Triangle)) return app.pop();
        for (const auto& a : actions)
            if (a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && back_.contains(a.x, a.y)))
                return app.pop();
        const int i = rows_.update(menu, actions, dt, int(ext->settings.size()) + 1);
        if (i < 0 || !ext->available()) return;
        if (i == 0) return choices_.open(overlay::menu_labels(*ext).action, {"Off", "On"}, on(*ext));
        const auto& s = ext->settings[size_t(i - 1)];
        std::vector<std::string> names;
        for (int j = 0; j < s.count(); ++j) names.push_back(s.text(j));
        choices_.open(s.label, std::move(names), (s.value - s.min) / s.step);
    }

    void render(App& app, Ui& ui) override {
        const auto* ext = app.overlays.find(id_);
        if (!ext) return;
        const auto labels = overlay::menu_labels(*ext);
        menu_header(ui, title_, labels.section, &back_);
        auto body = menu_body(ui);
        if (!ext->error.empty()) body = menu_message(ui, body, ext->error, true);
        else if (!on(*ext)) body = menu_message(ui, body, overlay::trust_notice);
        else if (!ext->active) body = menu_message(ui, body, "Enable the mod in Mods to use this feature.");
        if (ext->available()) body = menu_message(ui, body, ext->permissions());
        rows_.draw(ui, body, 1 + int(ext->settings.size()), [&](int i, UiRect r, bool selected, bool pressed) {
            if (i == 0) {
                menu_row(ui, r, labels.action, on(*ext) ? "On" : "Off", selected, true, ext->available(), pressed);
                return;
            }
            const auto& s = ext->settings[size_t(i - 1)];
            menu_row(ui, r, s.label, s.text((s.value - s.min) / s.step), selected, true, true, pressed);
        }, true);
        ui.footer("{Cross} Choose   {Triangle} Back");
        choices_.draw(ui);
    }

private:
    bool on(const overlay::Extension& e) const { return e.approved && (!standalone_ || enabled_); }
    std::string id_, title_;
    bool standalone_, enabled_;
    PointerInput pointer_;
    UiRect back_{};
    MenuList rows_;
    MenuChoices choices_;
};

class ModsScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool clickable(float x, float y) const override {
        if (confirm_) return yes_.contains(x, y) || no_.contains(x, y);
        if (texture_job_) return stop_.contains(x, y);
        return !job_ && (tools_.active() || controls_.at(x, y) != nullptr || list_.at(x, y) >= 0);
    }
    void cancel_contact() override {
        pointer_.clear();
        list_.cancel();
        details_.stop();
        question_.stop();
    }

    void on_event(App& app, const SDL_Event& e) override {
        if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && is_zip_name(e.drop.data)) {
            if (!job_ && !confirm_) begin_install(app, e.drop.data);
            return;
        }
        // Back from the Files app or a file manager: show what was copied in or deleted.
        if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) rescan_ = true;
        pointer_.event(e, true);
    }

    void update(App& app, double dt) override {
        const auto actions = pointer_.take();
        const bool was_asking = bool(confirm_);
        const bool busy = job_ || texture_job_;
        // Testing and screenshots: GT3R_MOD_ZIP=<archive> installs it as if picked;
        // GT3R_PCSX2_PACK=<folder> registers that PCSX2 pack as if picked; GT3R_SAVE_TEXTURES=1 saves
        // every texture as if confirmed.
        if (!env_done_) {
            env_done_ = true;
            if (const char* zip = SDL_getenv("GT3R_MOD_ZIP"); zip && *zip) begin_install(app, zip);
            else if (const char* pack = SDL_getenv("GT3R_PCSX2_PACK"); pack && *pack && app.vfs()) register_pack(app, pack);
            else if (const char* save = SDL_getenv("GT3R_SAVE_TEXTURES"); save && *save == '1' && app.vfs()) {
                start_texture_job(app, dump_dir(app));
                scripted_ = true; // no file manager window at the end
            }
        }
        poll_pick(app);
        poll_job(app);
        poll_texture_job(app);
        poll_pack_pick(app);
        const MenuInput& m = app.menu();
        if (texture_job_) {
            if (m.pressed(PadButton::Triangle)) texture_job_->cancel();
            for (const auto& a : actions)
                if (a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && stop_.contains(a.x, a.y))) texture_job_->cancel();
            return;
        }
        if (confirm_) {
            if (!was_asking) {
                question_ = {};
                return; // the file picker response or previous press cannot confirm
            }
            question_.tick(dt);
            if (m.vertical()) question_.jump(question_.offset() + float(m.vertical()) * 38);
            if (m.horizontal()) confirm_.focus_yes = m.horizontal() > 0;
            for (const auto& a : actions) {
                if (question_.input(a)) continue;
                if (a.kind == MenuAction::Kind::Back) return answer(app, false);
                if (a.kind != MenuAction::Kind::Click && a.kind != MenuAction::Kind::Hover) continue;
                if (yes_.contains(a.x, a.y)) confirm_.focus_yes = true;
                else if (no_.contains(a.x, a.y)) confirm_.focus_yes = false;
                else continue;
                if (a.kind == MenuAction::Kind::Click) return answer(app, confirm_.focus_yes);
            }
            if (m.pressed(PadButton::Cross)) answer(app, confirm_.focus_yes);
            else if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) answer(app, false);
            return;
        }
        if (job_ || busy) return;
        if (rescan_) {
            rescan_ = false;
            rescan(app);
        }
        if (tools_.active()) {
            const int choice = tools_.update(m, actions, dt);
            if (choice == 0) ask_add_pack(app);
            else if (choice == 1) ask_save_textures(app);
            else if (choice == 2) app.push(make_new_livery_screen());
            return;
        }
        const int n = int(app.vfs()->mods().size());
        const int before = list_.selected;
        const int clicked = list_.update({}, actions, dt, n);
        details_.tick(dt);
        for (const auto& a : actions) {
            if (details_.input(a)) continue;
            if (a.kind == MenuAction::Kind::Back) return app.pop();
            if (a.kind != MenuAction::Kind::Click) continue;
            if (const auto* h = controls_.at(a.x, a.y)) {
                switch (h->id) {
                case Back: return app.pop();
                case Install: return pick(app);
                case Open: return open_folder(app);
                case Tools: return tools_.open("Mod tools", {"Add PCSX2 texture pack", "Save textures", "New livery"});
                case Remove: if (n) ask_remove(app, list_.selected); return;
                case Toggle: if (n) toggle(app, list_.selected); return;
                case Overlay: if (n) app.push(std::make_unique<OverlayScreen>(app.vfs()->mods()[size_t(list_.selected)])); return;
                }
            }
        }
        if (clicked >= 0) {
            reading_ = false;
            for (const auto& a : actions)
                if (a.kind == MenuAction::Kind::Click && a.x >= toggle_x_ && list_.at(a.x, a.y) == clicked) return toggle(app, clicked);
        }
        if (m.horizontal()) reading_ = m.horizontal() > 0 && n > 0;
        if (m.vertical() && n) {
            if (reading_) details_.jump(details_.offset() + float(m.vertical()) * 38);
            else list_.focus(std::clamp(list_.selected + m.vertical(), 0, n - 1));
        }
        if (list_.selected != before) details_.jump(0);
        if (m.pressed(PadButton::Cross) && n) {
            const auto& mod = app.vfs()->mods()[size_t(list_.selected)];
            if (reading_ && app.overlays.find(mod.id)) app.push(std::make_unique<OverlayScreen>(mod));
            else toggle(app, list_.selected);
        }
        else if (m.pressed(PadButton::Square) && n) ask_remove(app, list_.selected);
        else if (m.pressed(PadButton::Start)) pick(app);
        else if (m.pressed(PadButton::Select) && can_open_folder()) open_folder(app);
        else if (m.pressed(PadButton::Circle) && can_install()) ask_save_textures(app);
        else if (m.pressed(PadButton::R1)) ask_add_pack(app);
        else if (m.pressed(PadButton::L1) && can_install()) app.push(make_new_livery_screen());
        else if (m.pressed(PadButton::Triangle)) {
            if (reading_) reading_ = false;
            else app.pop();
        }
    }

    void render(App& app, Ui& ui) override {
        app.vfs()->list_textures(); // Include counts for disabled packs when the player opens Mods.
        const auto& mods = app.vfs()->mods();
        const auto safe = ui.safe();
        controls_.clear();
        UiRect back;
        const float actions = (can_install() ? 178.0f : 0) + (can_open_folder() ? 108.0f : 0);
        float x = safe.right() - actions;
        menu_header(ui, "Mods", mods.empty() ? "" : std::to_string(mods.size()) + " installed", &back, "Back", x);
        controls_.add(back, Back);
        const auto button = [&](int id, std::string_view text, float w) {
            const UiRect r{x, safe.y, w, ui.header_height()};
            menu_button(ui, r, text, false, id == Install);
            controls_.add(r, id);
            x += w;
        };
        if (can_open_folder()) button(Open, "Open folder", 108);
        if (can_install()) {
            button(Tools, "Tools", 74);
            button(Install, "Install ZIP", 104);
        }
        const UiRect body = menu_message(ui, menu_body(ui), message_, message_bad_);
        if (mods.empty()) {
            const float half = body.y + body.h / 2;
            ui.label({body.x, half - 38, body.w, 34}, "No installed mods", 22, ui.palette().ink, .5f, FontFace::Title);
            ui.label({body.x, half, body.w, 26}, can_install() ? "Install a ZIP file or copy a mod to the mods folder." :
                     "Mod installation is unavailable in this build.", 16, ui.palette().muted, .5f);
            ui.label({body.x, half + 27, body.w, 24}, app.mods_dir(), 15, ui.palette().muted, .5f);
        } else {
            const UiRect left{body.x, body.y, body.w * .39f, body.h};
            toggle_x_ = left.right() - 63;
            list_.draw(ui, left, int(mods.size()), [&](int i, UiRect r, bool selected, bool pressed) {
                const auto& mod = mods[size_t(i)];
                const bool on = selected && !reading_;
                const auto* ext = app.overlays.find(mod.id);
                const char* status = !mod.for_disc ? "Other disc" : !mod.enabled ? "Off" :
                                     ext && !ext->error.empty() ? "Error" :
                                     ext && overlay::standalone(mod) && !ext->active ? "Off" : "On";
                menu_row(ui, r, mod.name, status, on, false, mod.for_disc, pressed);
                if (selected && reading_) ui.fill(r.x, r.y, 4, r.h, ui.palette().edge);
                if (mod.for_disc) ui.fill(toggle_x_, r.y + 6, 1, r.h - 12, Color{178,180,235,74});
            }, false, ui.touch() ? 48.0f : 35.0f);
            render_details(app, ui, mods[size_t(list_.selected)], {left.right(), body.y, body.right() - left.right(), body.h});
        }
        const auto* selected = mods.empty() ? nullptr : &mods[size_t(list_.selected)];
        if (reading_ && selected && app.overlays.find(selected->id))
            ui.footer("{Up/Down} Scroll   {Left} Mods   {Cross} Settings   {Square} Remove   {Triangle} Back");
        else if (selected && selected->for_disc && overlay::standalone(*selected))
            ui.footer("{Cross} Settings   {Right} Details   {Square} Remove   {Start} Install   {Select} Folder   {Circle} Textures   {R1} Pack   {L1} Livery   {Triangle} Back");
        else ui.footer(reading_ ? "{Up/Down} Scroll   {Left} Mods   {Cross} On/off   {Square} Remove   {Triangle} Back" :
                  "{Cross} On/off   {Right} Details   {Square} Remove   {Start} Install   {Select} Folder   {Circle} Textures   {R1} Pack   {L1} Livery   {Triangle} Back");
        tools_.draw(ui);
        if (job_ && !confirm_) render_progress(ui);
        if (texture_job_) render_progress(ui);
        if (confirm_) menu_dialog(ui, confirm_.title, confirm_.lines, "Cancel", confirm_.yes, confirm_.focus_yes, no_, yes_, &question_);
    }

    bool takes_dropped_file(const std::string& path) const override { return can_install() && is_zip_name(path); }

private:
    enum Action { Back = 1, Install, Open, Tools, Toggle, Remove, Overlay };
    struct Confirm {
        enum Kind { None, Remove, Replace, SaveTextures, Convert } kind = None;
        std::string title, yes;
        std::vector<std::string> lines;
        std::string mod_id; // Remove
        bool focus_yes = false;
        explicit operator bool() const { return kind != None; }
    };

    // --- actions ---

    void toggle(App& app, int i) {
        const ModInfo& mod = app.vfs()->mods()[size_t(i)];
        if (!mod.for_disc) {
            say(mod.name + " is made for other discs (" + discs_text(mod) + "): it stays off on this one.", true);
            return;
        }
        if (overlay::standalone(mod)) return app.push(std::make_unique<OverlayScreen>(mod));
        app.set_mod_enabled(mod.id, !mod.enabled);
        cars_loaded_ = false;
    }

    // mod.ini's discs, as written ("not <disc>" for a disc it excludes).
    static std::string discs_text(const ModInfo& mod) {
        std::string out;
        for (const std::string& d : mod.discs) out += (out.empty() ? "" : ", ") + (d.rfind('!', 0) == 0 ? "not " + d.substr(1) : d);
        return out;
    }

    void rescan(App& app) {
        const auto& mods = app.vfs()->mods();
        const std::string keep = list_.selected < int(mods.size()) ? mods[size_t(list_.selected)].id : std::string();
        app.rescan_mods();
        cars_loaded_ = false;
        select(app, keep);
    }

    void select(App& app, const std::string& id) {
        const auto& mods = app.vfs()->mods();
        for (size_t i = 0; i < mods.size(); ++i)
            if (mods[i].id == id) list_.focus(int(i));
        list_.focus(std::clamp(list_.selected, 0, std::max(0, int(mods.size()) - 1)));
        details_.jump(0);
    }

    void say(std::string text, bool bad) {
        message_ = std::move(text);
        message_bad_ = bad;
    }

    void open_folder(App& app) {
        SDL_CreateDirectory(app.mods_dir().c_str());
        if (platform::open_user_folder(app.mods_dir(), app.data_dir())) return;
#if defined(SDL_PLATFORM_ANDROID)
        say("No app could open the folder. Open the Files app: GT3 Revisited is listed with the other places there.", true);
#elif defined(SDL_PLATFORM_IOS)
        say("Could not open the Files app. The folder is there under On My iPhone > GT3 Revisited > mods.", true);
#else
        say("Could not open " + app.mods_dir(), true);
#endif
    }

    void pick(App& app) {
        if (!can_install() || pick_ || job_ || platform::windowless()) return; // (windowless: no dialog; GT3R_MOD_ZIP)
        pick_ = std::make_shared<PickSlot>();
        // iOS: the system's document picker (SDL has no file dialog there).
        if (platform::show_document_picker(app.window(), kZipFilters, SDL_arraysize(kZipFilters),
                                           [slot = pick_](std::string path) {
                                               std::lock_guard lock(slot->mutex);
                                               slot->path = std::move(path);
                                               slot->answered = true;
                                           }))
            return;
        platform::FileWindowRequest request; // SDL's window, or the game's own browser (platform/file_window.h)
        request.extensions = platform::filter_extensions(kZipFilters, int(SDL_arraysize(kZipFilters)));
        request.title = "Choose a mod (.zip)";
        platform::show_file_window(app.window(), request, kZipFilters, int(SDL_arraysize(kZipFilters)),
                                   [slot = pick_](std::string path, std::string error) {
                                       std::lock_guard lock(slot->mutex);
                                       slot->path = std::move(path), slot->error = std::move(error);
                                       slot->answered = true;
                                   });
    }

    void poll_pick(App& app) {
        if (!pick_) return;
        std::string path, error;
        {
            std::lock_guard lock(pick_->mutex);
            if (!pick_->answered) return;
            path = pick_->path, error = pick_->error;
        }
        pick_.reset();
        if (!error.empty()) say("Could not show the file picker: " + error, true);
        else if (!path.empty()) begin_install(app, path);
    }

    void begin_install(App& app, const std::string& path) {
        job_name_ = platform::picked_file_name(path);
        say("", false);
        job_ = std::make_unique<InstallJob>();
        job_->read(path, job_name_, app.mods_dir());
    }

    // Unpacked in a hidden folder beside mods/ (same storage, so the move into place is a rename).
    static std::string staging_dir(App& app) { return app.data_dir() + ".mod-install"; }

    void poll_job(App& app) {
        if (!job_ || confirm_) return;
        switch (job_->stage()) {
        case InstallJob::Stage::Reading:
        case InstallJob::Stage::Installing: return;
        case InstallJob::Stage::Planned: {
            const ModArchivePlan& plan = job_->plan();
            std::vector<std::string> replaced;
            for (const ArchiveMod& m : plan.mods)
                if (m.replaces)
                    replaced.push_back(with_version(m.installed_name.empty() ? m.id : m.installed_name, m.installed_version) +
                                       " is installed; the archive has " +
                                       (m.version == m.installed_version ? std::string("the same version")
                                        : m.version.empty()              ? std::string("a copy without a version")
                                                                         : "v" + m.version) +
                                       ".");
            if (replaced.empty()) {
                job_->install(app.mods_dir(), staging_dir(app));
                return;
            }
            confirm_ = Confirm{};
            question_ = {};
            confirm_.kind = Confirm::Replace;
            confirm_.title = plan.mods.size() == 1 ? "Replace " + plan.mods[0].name + "?" : "Replace installed mods?";
            confirm_.lines = std::move(replaced);
            confirm_.lines.insert(confirm_.lines.begin(), "Replacing these mods deletes all local changes.");
            confirm_.yes = "Replace";
            confirm_.focus_yes = false;
            return;
        }
        case InstallJob::Stage::Done: {
            const ModArchivePlan& plan = job_->plan();
            for (const ArchiveMod& m : plan.mods) app.config().set("mods", m.id, "on"); // installing = wanting it
            app.save_config();
            app.rescan_mods();
            cars_loaded_ = false;
            select(app, plan.mods.front().id);
            if (plan.mods.size() == 1) {
                const ArchiveMod& m = plan.mods.front();
                say((m.replaces ? "Updated " : "Installed ") + with_version(m.name, m.version) + ".", false);
            } else {
                std::string names;
                for (const ArchiveMod& m : plan.mods) names += (names.empty() ? "" : ", ") + m.name;
                say("Installed " + std::to_string(plan.mods.size()) + " mods: " + names + ".", false);
            }
            break;
        }
        case InstallJob::Stage::Failed: say("Could not install " + job_name_ + ": " + job_->error(), true); break;
        }
        job_.reset();
    }

    void ask_remove(App& app, int i) {
        const ModInfo& mod = app.vfs()->mods()[size_t(i)];
        confirm_ = Confirm{};
        question_ = {};
        confirm_.kind = Confirm::Remove;
        confirm_.title = "Remove " + with_version(mod.name, mod.version) + "?";
        confirm_.lines = {"This deletes mods/" + mod.id + " and all its files."};
        confirm_.yes = "Remove";
        confirm_.mod_id = mod.id;
        confirm_.focus_yes = false; // Cross on its own does not delete
    }

    void answer(App& app, bool yes) {
        Confirm c = std::move(confirm_);
        confirm_ = Confirm{};
        question_ = {};
        if (c.kind == Confirm::SaveTextures) {
            if (yes) start_texture_job(app, dump_dir(app));
            return;
        }
        if (c.kind == Confirm::Convert) {
            if (!yes) return;
            pack_pick_ = platform::start_folder_pick(app.window(), "", platform::FolderUse::Saves);
            if (!pack_pick_) say("Could not show the folder picker.", true);
            return;
        }
        if (c.kind == Confirm::Replace) {
            if (yes) job_->install(app.mods_dir(), staging_dir(app));
            else job_.reset();
            return;
        }
        if (c.kind != Confirm::Remove || !yes) return;
        std::string name = c.mod_id, err;
        for (const ModInfo& m : app.vfs()->mods())
            if (m.id == c.mod_id) name = m.name;
        if (!remove_mod_folder(app.mods_dir(), c.mod_id, &err)) {
            say("Could not remove " + name + ": " + err, true);
            return;
        }
        for (const IniDocument::Section& sec : app.config().sections()) // [mods] and every disc's [mods.<disc key>]
            if (sec.name == "mods" || sec.name.rfind("mods.", 0) == 0) app.config().remove(sec.name, c.mod_id);
        app.save_config();
        rescan(app);
        say("Removed " + name + ".", false);
    }

    // --- texture packs ---

    static std::string dump_dir(App& app) {
        return app.data_dir() + texture_pack::dump_folder(app.disc() ? app.disc()->info().serial : std::string());
    }

    void ask_save_textures(App& app) {
        if (!can_install() || !app.vfs() || texture_job_ || job_) return;
        confirm_ = Confirm{};
        question_ = {};
        confirm_.kind = Confirm::SaveTextures;
        confirm_.title = "Save every texture?";
        confirm_.lines = {"Exports about 400 MB of PNG files with texture pack filenames.",
                          "Folder: " + dump_dir(app)};
        confirm_.yes = "Save";
        confirm_.focus_yes = true;
    }

    void ask_add_pack(App& app) {
        if (!can_install() || !app.vfs() || texture_job_ || job_ || pack_pick_) return;
        confirm_ = Confirm{};
        question_ = {};
        confirm_.kind = Confirm::Convert;
        confirm_.title = "Add a PCSX2 texture pack?";
        confirm_.lines = {"Choose the pack folder. The game loads replacements from that folder.",
                          "Keep the folder available while the mod is enabled."};
        confirm_.yes = "Pick folder";
        confirm_.focus_yes = true;
    }

    void poll_pack_pick(App& app) {
        if (!pack_pick_) return;
        std::optional<platform::FolderAnswer> a = platform::take_folder_pick();
        if (!a) return;
        pack_pick_ = false;
        if (a->kind != platform::FolderAnswer::Picked && a->kind != platform::FolderAnswer::Cancelled)
            say("Could not keep access to the selected folder.", true);
        if (a->kind == platform::FolderAnswer::Picked && app.vfs()) register_pack(app, a->path);
    }

    void register_pack(App& app, const std::string& picked) {
        std::string error;
        const std::string serial = app.disc() ? texture_pack::pcsx2_serial(app.disc()->info().serial) : std::string();
        const std::string id = texture_pack::register_pcsx2_pack(app.mods_dir(), picked, serial, error);
        if (id.empty()) return say(error, true);
        app.config().set(app.vfs()->mods_section(), id, "on");
        app.save_config();
        rescan(app);
        select(app, id);
        say("Texture pack added.", false);
    }

    void start_texture_job(App& app, const std::string& dir) {
        say("", false);
        texture_job_ = std::make_unique<TextureJob>();
        texture_job_->start(*app.vfs(), dir);
    }

    void poll_texture_job(App& app) {
        if (!texture_job_ || !texture_job_->done()) return;
        std::unique_ptr<TextureJob> job = std::move(texture_job_);
        say(job->message(), !job->ok() && !job->cancelled());
        if (job->ok() && can_open_folder() && !scripted_) {
            platform::open_user_folder(dump_dir(app), app.data_dir());
        }
    }

    void detail_line(Ui& ui, float x, float& y, float w, const std::string& text, Color color, bool heading = false) {
        const float pitch = heading ? 24.0f : 19.0f;
        const float em = heading ? 17.0f : 15.0f;
        for (const auto& line : Ui::wrap(text, w * Ui::kBodyEm / em)) {
            if (y + pitch > details_.view().y && y < details_.view().bottom()) {
                ui.label({x, y, w, pitch}, line, em, color, 0, heading ? FontFace::Title : FontFace::Body);
            }
            y += pitch;
        }
    }

    void render_details(App& app, Ui& ui, const ModInfo& mod, UiRect box) {
        const auto& p = ui.palette();
        const float bh = ui.touch() ? 48.0f : 40.0f;
        const float w = box.w - 28, x = box.x + 13;
        const UiRect view{box.x, box.y, box.w, box.h - bh};
        ui.fill(view.x, view.y, view.w, view.h, p.paper);
        ui.fill(box.x, view.bottom(), box.w, bh, p.dark);
        const auto* overlay = app.overlays.find(mod.id);
        const bool single = overlay && overlay::standalone(mod);
        const float bw = box.w / (overlay && !single ? 3 : 2);
        const UiRect toggle_button{box.x, view.bottom(), bw, bh};
        const UiRect remove{box.right() - bw, view.bottom(), bw, bh};
        if (overlay) {
            const UiRect settings{single ? box.x : toggle_button.right(), view.bottom(), bw, bh};
            menu_button(ui, settings, "Settings", reading_);
            controls_.add(settings, Overlay);
        }
        if (mod.for_disc && !single) {
            menu_button(ui, toggle_button, mod.enabled ? "Disable" : "Enable", reading_ && !overlay);
            controls_.add(toggle_button, Toggle);
        } else if (!mod.for_disc) ui.label(inset(toggle_button, 8), "Other disc", 15, p.muted, .5f);
        menu_button(ui, remove, "Remove");
        controls_.add(remove, Remove);
        if (mod.id != current_mod_) {
            current_mod_ = mod.id;
            details_.jump(0);
        }
        MenuClip clip(ui, view);
        details_.layout(view, detail_height_, 24);
        float y = view.y + 9 - details_.offset();
        auto line = [&](const std::string& text, Color color, bool heading = false) {
            detail_line(ui, x, y, w, text, color, heading);
        };
        line(with_version(mod.name, mod.version), p.key, true);
        if (!mod.author.empty()) line(mod.author, p.faint);
        if (!mod.description.empty()) {
            y += 6;
            line(mod.description, p.text);
        }
        y += 7;
        std::string what;
        auto count = [&](size_t n, const char* one, const char* many) {
            if (n) what += (what.empty() ? "" : ", ") + std::to_string(n) + (n == 1 ? one : many);
        };
        count(mod.files.size(), " game file", " game files");
        count(mod.cars.size(), " car", " cars");
        count(mod.makers.size(), " maker", " makers");
        count(mod.wheels.size(), " wheel", " wheels");
        count(mod.events.size(), " event", " events");
        count(mod.texture_count(), " texture", " textures");
        count(mod.liveries.size(), " paint or livery", " paints and liveries");
        if (overlay) {
            what += (what.empty() ? std::string() : ", ") + overlay::menu_labels(*overlay).section;
            if (!overlay->error.empty()) line(overlay->error, p.danger);
            else if (!overlay->approved || (single && !mod.enabled))
                line(single ? "Choose Settings to turn this mod on." : "Optional features are off. Review them in Settings.", p.faint);
        }
        count(mod.shaders.size(), " shader pass", " shader passes");
        line((what.empty() ? std::string("Nothing to load") : what) + "   priority " + std::to_string(mod.priority) +
                 (!mod.for_disc ? "" : mod.enabled ? "" : "   (off on this disc)"),
             ui.palette().faint);
        line(mod.discs.empty() ? std::string("For every disc")
                               : "For " + discs_text(mod) + (mod.for_disc ? "" : " (not this disc)"),
             mod.for_disc ? ui.palette().faint : ui.palette().danger);
        line("Folder: mods/" + mod.id, ui.palette().faint);
        // Its shader passes that are not drawn, each with the first of the compiler's messages (all of them in the log).
        if (render::ModShaders* shaders = app.gpu() ? app.gpu()->mod_shaders() : nullptr; shaders && mod.active())
            for (const render::ModShaders::Error& e : shaders->errors()) {
                if (std::find(mod.shaders.begin(), mod.shaders.end(), e.path) == mod.shaders.end()) continue;
                const size_t slash = e.path.find_last_of("/\\");
                const std::string file = slash == std::string::npos ? e.path : e.path.substr(slash + 1);
                line(file + " is not drawn:", ui.palette().danger);
                line(e.message.substr(0, e.message.find('\n')), ui.palette().danger);
            }
        if (!mod.cars.empty()) {
            y += 5;
            render_cars(app, ui, mod, x, w, y);
        }
        if (!mod.wheels.empty()) {
            y += 5;
            render_wheels(app, ui, mod, x, w, y);
        }
        if (!mod.events.empty()) {
            y += 5;
            render_events(app, ui, mod, x, w, y);
        }
        detail_height_ = y - view.y + details_.offset() + 10;
        details_.layout(view, detail_height_, 24);
        details_.draw(ui, true);
    }

    // The mod's GT Mode events (mods/<id>/events/*.ini): each with its races, or why it is not in the game, and under it what
    // of its file this game leaves out or changes.
    void render_events(App& app, Ui& ui, const ModInfo& mod, float x, float w, float& y) {
        if (!cars_loaded_) {
            cars_loaded_ = true;
            db_ok_ = db_.load(*app.vfs());
        }
        detail_line(ui, x, y, w, mod.active() ? "Events" : "Events (the mod is off)", ui.palette().key, true);
        for (const std::string& file : mod.events) {
            const std::string base = file.substr(file.find_last_of('/') + 1);
            std::string err;
            for (const std::string& e : db_.mod_car_errors())
                if (e.rfind(file + ": ", 0) == 0) err = e.substr(file.size() + 2);
            const data::ModEvent* ev = nullptr;
            for (const data::ModEvent& e : db_.mod_events())
                if (e.def.file == file) ev = &e;
            std::string text = base;
            Color c = ui.palette().faint;
            if (db_ok_ && ev) {
                const size_t n = ev->races.size();
                text = data::mod_event_title(ev->def, app.language()) + ": " + (ev->def.championship ? "championship, " : "") + std::to_string(n) + (n == 1 ? " race" : " races");
                c = colors::kGood;
            } else if (db_ok_ && !err.empty()) {
                text = base + ": " + err, c = ui.palette().danger;
            } else if (db_ok_ && mod.active()) {
                text = base + ": replaced by another mod";
            }
            detail_line(ui, x + 8, y, w - 8, text, c);
            if (db_ok_)
                for (const std::string& wn : db_.mod_car_warnings()) {
                    if (wn.rfind(file + ": ", 0) != 0) continue;
                    detail_line(ui, x + 16, y, w - 16, wn.substr(file.size() + 2), ui.palette().key);
                }
        }
    }

    // The mod's cars (mods/<id>/cars/*.ini): what loaded, and why the others did not. The
    // database is reloaded whenever the mod set changes.
    void render_cars(App& app, Ui& ui, const ModInfo& mod, float x, float w, float& y) {
        if (!cars_loaded_) {
            cars_loaded_ = true;
            db_ok_ = db_.load(*app.vfs());
            dealer_warnings_.clear();
            if (db_ok_ && !db_.mod_cars().empty())
                if (std::optional<Bytes> mb = app.vfs()->read("menu/gt_mode.mbl")) try {
                        dealer_warnings_ = game::mod_car_dealer_warnings(db_, menu::MblFile::parse(*mb));
                    } catch (const std::exception& e) {
                        LOG_INFO("mods: menu/gt_mode.mbl: %s", e.what());
                    }
        }
        detail_line(ui, x, y, w, mod.active() ? "Cars" : "Cars (the mod is off)", ui.palette().key, true);
        for (const std::string& file : mod.cars) {
            const std::string base = file.substr(file.find_last_of('/') + 1);
            std::string err;
            for (const std::string& e : db_.mod_car_errors())
                if (e.rfind(file + ": ", 0) == 0) err = e.substr(file.size() + 2);
            const data::ModCar* car = nullptr;
            for (const data::ModCar& c : db_.mod_cars())
                if (c.file == file) car = &c;
            std::string text = base;
            Color c = ui.palette().faint;
            if (db_ok_ && car) {
                const data::Car* dc = db_.car(car->label);
                auto sm = dc ? db_.summarize(*dc) : data::CarDatabase::Summary{};
                char buf[200];
                // (The names are game text: UTF-8 for this font.)
                const std::string maker = text::game_text_to_utf8(sm.maker, nullptr);
                const std::string name = text::game_text_to_utf8(sm.name, nullptr);
                std::snprintf(buf, sizeof(buf), "%s %s %u, %s%s %.0f kW %u kg, shell %s", maker.c_str(), name.c_str(),
                              sm.year, sm.drive.c_str(), car->electric ? " EV" : "", sm.power_ps / 1.35962, sm.weight_kg,
                              car->donor.c_str());
                text = buf, c = colors::kGood;
            } else if (db_ok_ && !err.empty()) {
                text = base + ": " + err, c = ui.palette().danger;
            } else if (db_ok_ && mod.active()) {
                text = base + ": replaced by another mod";
            }
            detail_line(ui, x + 8, y, w - 8, text, c);
            if (db_ok_ && car) { // (body textures it draws white; where it is sold)
                for (const std::string& wn : db_.mod_car_warnings()) {
                    if (wn.rfind(file + ": ", 0) != 0) continue;
                    detail_line(ui, x + 16, y, w - 16, wn.substr(file.size() + 2), ui.palette().key);
                }
                for (const auto& [label, wn] : dealer_warnings_) {
                    if (label != car->label) continue;
                    detail_line(ui, x + 16, y, w - 16, wn, ui.palette().key);
                }
            }
        }
    }

    // The mod's wheels (mods/<id>/wheels/*.ini, vfs/mod_wheels.h): where each one is sold, or why it
    // does not load.
    void render_wheels(App& app, Ui& ui, const ModInfo& mod, float x, float w, float& y) {
        detail_line(ui, x, y, w, mod.active() ? "Wheels" : "Wheels (the mod is off)", ui.palette().key, true);
        for (const std::string& file : mod.wheels) {
            const std::string base = file.substr(file.find_last_of('/') + 1);
            const ModWheelDef* d = nullptr;
            for (const ModWheelDef& m : app.vfs()->mod_wheels())
                if (m.file == file) d = &m;
            std::string text = base;
            Color c = ui.palette().faint;
            if (d && !d->error.empty()) text = base + ": " + d->error, c = ui.palette().danger;
            else if (d) {
                text = d->label + (d->for_sale ? ", at the wheel shop: " + d->brand : ", for mod cars only");
                c = colors::kGood;
            }
            detail_line(ui, x + 8, y, w - 8, text, c);
        }
    }

    void render_progress(Ui& ui) {
        const bool reading = job_ && (job_->stage() == InstallJob::Stage::Reading || job_->stage() == InstallJob::Stage::Planned);
        const UiRect s = ui.safe();
        const float w = std::min(465.0f, s.w - 24), h = texture_job_ ? 132.0f : 84.0f;
        const UiRect box{s.x + (s.w - w) / 2, s.y + (s.h - h) / 2, w, h};
        const auto& p = ui.palette();
        ui.fill(0, 0, ui.width(), ui.height(), Color{0,0,0,170});
        ui.fill(box.x, box.y, box.w, box.h, p.panel);
        const std::string title = texture_job_ ? "Saving textures" : (reading ? "Reading " : "Installing ") + job_name_;
        ui.label({box.x + 14, box.y + 5, w - 28, 36}, title, 19, p.ink, 0, FontFace::Title);
        if (reading) {
            ui.label({box.x + 14, box.y + 42, w - 28, 28}, "Checking archive", 16, p.muted);
        } else {
            const float progress = texture_job_ ? texture_job_->progress() : job_->progress();
            ui.bar(box.x + 14, box.y + 51, w - 86, 8, progress, p.edge);
            ui.label({box.right() - 70, box.y + 42, 56, 26}, std::to_string(int(progress * 100)) + "%", 16, p.ink, 1);
        }
        stop_ = {};
        if (texture_job_) {
            if (texture_job_->cancelled()) ui.label({box.x + 14, box.y + 77, w - 28, 44}, "Stopping...", 16, p.muted);
            else {
                stop_ = {box.right() - 132, box.bottom() - 53, 124, 48};
                menu_button(ui, stop_, "Stop", true);
            }
        }
    }

    MenuList list_;
    MenuScroll details_, question_;
    PointerInput pointer_;
    HitList controls_;
    MenuChoices tools_;
    UiRect stop_{}, no_{}, yes_{};
    bool reading_ = false;
    std::string current_mod_;
    float toggle_x_ = 0, detail_height_ = 0;
    bool rescan_ = false;
    bool env_done_ = false;

    std::shared_ptr<PickSlot> pick_;
    std::unique_ptr<InstallJob> job_;
    std::unique_ptr<TextureJob> texture_job_;
    bool pack_pick_ = false; // the PCSX2 pack's folder picker is open
    bool scripted_ = false;  // GT3R_SAVE_TEXTURES started the save
    std::string job_name_;
    Confirm confirm_;
    std::string message_;
    bool message_bad_ = false;

    data::CarDatabase db_;
    std::vector<std::pair<std::string, std::string>> dealer_warnings_; // (game::mod_car_dealer_warnings)
    bool cars_loaded_ = false, db_ok_ = false;
};

} // namespace

std::unique_ptr<Screen> make_mods_screen() { return std::make_unique<ModsScreen>(); }

GT3R_REGISTER_PLAYER_SCREEN(mods, "mods", "Mods", "Install, turn on and off, or remove mods.", 5,
                            [] { return make_mods_screen(); });

} // namespace gt3r
