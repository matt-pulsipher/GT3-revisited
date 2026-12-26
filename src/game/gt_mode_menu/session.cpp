// GT-mode menu bindings: the session (GtModeSession: the disc data and the game being played),
// the save library, the snapshot a save page saves, and the saves the race screens write before
// the menus record a run from its GameResult (a copy of the game with the run recorded).

#include "game/gt_mode_menu/internal.h"

#include "game/concept_game.h"
#include "game/concept_menu.h"

#include "base/file.h"
#include "base/log.h"
#include "game/gt_save.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cstdlib>

namespace gt3r::game {

using namespace gt_menu;

GtModeSession::GtModeSession(std::shared_ptr<const GtData> data, std::string path)
    : gt_(std::move(data)), save_path_(std::move(path)) {}

bool GtModeSession::save(std::string* error) { return write_save(save_path_, gt_.state(), error); }

bool GtModeSession::load(std::string* error) {
    std::string err;
    std::optional<GameState> s = read_save(save_path_, &err);
    if (error) *error = err;
    if (!s) {
        // A save that is there but cannot be read (damaged, or from a newer version) is set
        // aside before the new game that starts in its place autosaves over it.
        if (saving_enabled() && host_path_exists(save_path_)) {
            std::string why;
            if (std::string kept = set_aside_save(save_path_, &why); !kept.empty())
                LOG_WARN("gt mode: cannot read %s (%s); kept as %s", save_path_.c_str(), err.c_str(), kept.c_str());
            else
                LOG_WARN("gt mode: cannot read %s (%s) nor keep it: %s", save_path_.c_str(), err.c_str(), why.c_str());
        }
        return false;
    }
    gt_.own_stock_goods(*s);
    gt_.state() = std::move(*s);
    return true;
}

GtModeSession* gt_mode_session() { return S(); }

void retain_gt_mode_session_once() { menu_state().keep_session_once = menu_state().session != nullptr; }

bool gt_menu::start_session(const GtData::Reader& read, std::string* data_error, bool* loaded) {
    MenuState& ms = menu_state();
    if (ms.session && std::exchange(ms.keep_session_once, false)) return true;
    if (!ms.data) {
        auto d = std::make_shared<GtData>();
        if (!d->load(read)) {
            if (data_error) *data_error = d->error();
            return false;
        }
        ms.data = d;
    }
    ms.session = std::make_unique<GtModeSession>(ms.data, current_save_path());
    std::string err;
    const bool ok = ms.session->load(&err);
    if (!ok) LOG_INFO("gt mode: new game (%s)", err.c_str());
    if (loaded) *loaded = ok;
    return true;
}

bool ensure_gt_mode_session(const std::function<std::optional<Bytes>(const std::string&)>& read) {
    MenuState& ms = menu_state();
    if (!ms.reader) ms.reader = read;
    if (ms.session) return true;
    return start_session(read, nullptr);
}

SaveLibrary& save_library() {
    MenuState& ms = menu_state();
    // The disc's library (its disc key's); made again when GT3R_GTMODE_SAVE changes (tests).
    const char* env = std::getenv("GT3R_GTMODE_SAVE");
    const Region region = region_data(ms.reader).region;
    const std::string key = disc_key_of(ms.reader);
    const std::string want = key + "|" + (env ? env : "");
    if (ms.library && want != ms.library_env) ms.library.reset();
    ms.library_env = want;
    if (!ms.library) {
        if (const char* p = env; p && *p) {
            std::string dir = p;
            size_t sl = dir.find_last_of("/\\");
            dir = sl == std::string::npos ? std::string(".") : dir.substr(0, sl);
            ms.library = std::make_unique<SaveLibrary>(dir, false);
        } else {
            ms.library = std::make_unique<SaveLibrary>(SaveLibrary::user_dir(key));
            if (saving_enabled() && key == region_key(Region::America)) // earlier versions played NTSC-U data only
                if (int n = ms.library->migrate(SaveLibrary::legacy_path()); n > 0)
                    LOG_INFO("gt mode: %d save(s) copied into %s", n, ms.library->dir().c_str());
            // Versions up to 0.3 kept a PAL disc's games in saves/ too (on the NTSC-U data set,
            // which the PAL set extends): the PAL library starts with copies of them, once.
            if (saving_enabled() && key == region_key(Region::Europe))
                if (int n = ms.library->copy_library(SaveLibrary::user_dir(Region::America)); n > 0)
                    LOG_INFO("gt mode: %d save(s) copied into %s", n, ms.library->dir().c_str());
            // A disc of its own (a modified copy under another serial, another game on the
            // engine): earlier versions kept its games in its region's library, which its own
            // starts with copies of, once.
            // (Not a Gran Turismo Concept disc: its games are its own, never Gran Turismo 3's.)
            if (saving_enabled() && key != region_key(region) && region_data(ms.reader).game == GameKind::Gt3)
                if (int n = ms.library->copy_library(SaveLibrary::user_dir(region)); n > 0)
                    LOG_INFO("gt mode: %d save(s) copied into %s", n, ms.library->dir().c_str());
        }
    }
    return *ms.library;
}

std::string current_save_path() {
    if (const char* p = std::getenv("GT3R_GTMODE_SAVE"); p && *p) return p;
    SaveLibrary& lib = save_library();
    if (std::string c = lib.current(); !c.empty()) return c;
    for (const SaveInfo& f : lib.list())
        if (f.state) return f.path;
    // Nothing in the library yet: an earlier version's save when it was not migrated
    // (writes disabled), else the new game's file.
    if (!saving_enabled() && region_data(menu_state().reader).region == Region::America &&
        host_path_exists(SaveLibrary::legacy_path()))
        return SaveLibrary::legacy_path();
    return lib.dir() + "gtmode.sav";
}

bool select_saved_game(const std::string& path, std::string& error) {
    auto& lib = save_library();
    if (!saving_enabled() || !lib.tracked()) {
        error = "This session uses a fixed save or has saving disabled.";
        return false;
    }
    auto next = read_save(path, &error);
    if (!next) return false;
    GtModeSession* session = S();
    if (session && same_save_file(session->save_path(), path)) return true;
    if (session && !session->save(&error)) return false;
    if (!lib.set_current(path)) {
        error = "Could not change the current game. Check the save folder.";
        return false;
    }
    if (session) {
        session->gt().own_stock_goods(*next);
        session->gt().state() = std::move(*next);
        session->setting_work.reset();
        session->set_save_path(path);
    }
    return true;
}

std::optional<GameState> editable_save(const std::string& path, std::string* error) {
    if (GtModeSession* s = S(); s && same_save_file(path, s->save_path())) return s->gt().state();
    return read_save(path, error);
}

bool store_edited_save(const std::string& path, const GameState& st, std::string* error) {
    if (saving_enabled() && !write_save(path, st, error)) return false;
    if (GtModeSession* s = S(); s && same_save_file(path, s->save_path())) s->gt().state() = st;
    return true;
}

void begin_snapshot_save(GameState s) { menu_state().snapshot = std::move(s); }

void end_race_game_save() { menu_state().snapshot.reset(); }

const GameState* snapshot_save() {
    const std::optional<GameState>& snapshot = menu_state().snapshot;
    return snapshot ? &*snapshot : nullptr;
}

void save_race_run(const GameResult& r) {
    GtModeSession* s = S();
    if (!s || !saving_enabled() || r.mode != "go_race" || !r.started || !r.finished || r.position <= 0) return;
    if (s->gt().state().championship.active()) return;
    GtMode copy(s->gt().data_ptr());
    copy.state() = s->gt().state();
    copy.set_prize_cars(false); // the live result's car_get rolls the prize car
    copy.record_race(r.event.empty() ? r.race_code : r.event, r.position - 1);
    std::string err;
    if (!write_save(s->save_path(), copy.state(), &err)) LOG_WARN("gt mode: save failed: %s", err.c_str());
    else LOG_INFO("gt mode: race %s place %d saved", r.race_code.c_str(), r.position);
}

bool begin_race_game_save(const GameResult& r) {
    GtModeSession* s = S();
    if (!s) return false;
    GtMode copy(s->gt().data_ptr());
    copy.state() = s->gt().state();
    copy.set_prize_cars(false);
    // What on_result() will record for the round: the engine condition, the car's dirt, the place.
    apply_condition(copy, r);
    if (r.car_dirt >= 0)
        if (GarageCar* ride = copy.state().ride_car()) ride->cond.dirt = float(std::clamp(r.car_dirt, 0.0, 0.8));
    if (r.mode == "go_race" && copy.state().championship.active() && r.started) {
        std::vector<int> order;
        for (int o : r.order) order.push_back(o + 1);
        copy.record_round(r.finished && r.position > 0 ? r.position - 1 : -1, order);
    }
    begin_snapshot_save(std::move(copy.state()));
    return true;
}

void save_license_run(const std::string& code, int medal, double seconds) {
    if (concept_save_license_run(code, medal, seconds)) return; // a Concept course license: its own record
    GtModeSession* s = S();
    if (!s || medal < 0 || !saving_enabled()) return;
    // A copy: the live state is recorded when the result reaches the menus.
    GtMode copy(s->gt().data_ptr());
    copy.state() = s->gt().state();
    copy.set_prize_cars(false);
    copy.record_license_medal(code, Medal(std::min(medal, 2)), seconds);
    std::string err;
    if (!write_save(s->save_path(), copy.state(), &err)) LOG_WARN("gt mode: save failed: %s", err.c_str());
    else LOG_INFO("gt mode: license %s %s saved", code.c_str(), medal_name(Medal(std::min(medal, 2))));
}

bool begin_records(const std::string& key) {
    GtModeSession* s = S();
    if (!s) return false;
    s->records_key = key;
    s->records_cursor = 0; // (the first place)
    return true;
}

bool begin_setting(const std::string& event) {
    GtModeSession* s = S();
    if (!s || !s->gt().state().ride_car()) return false;
    s->setting_work = *s->gt().state().ride_car();
    s->setting_event = event;
    s->setting_entry.clear();
    s->setting_committed = false;
    // Gran Turismo Concept (0x155F10): an arcade race's tires are fixed when its course is a dirt course.
    s->setting_dirt = false;
    if (concept_active())
        if (const std::optional<GameRequest>& rq = menu_state().last_request)
            s->setting_dirt = s->gt().arcade_course_dirt(rq->course);
    return true;
}

std::string setting_start_page() {
    GtModeSession* s = S();
    const GarageCar* c = s ? s->gt().state().ride_car() : nullptr;
    return c && concept_active() && !concept_car_normal(s->gt(), *c) ? "custom" : "root";
}

} // namespace gt3r::game
