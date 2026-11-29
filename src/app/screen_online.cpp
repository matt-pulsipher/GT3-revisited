// Online battle lobby: the arcade menu's i.LINK Battle, over IP (docs/dev/ONLINE.md).
//
// Start page: host a battle (UDP port [online] port, default 47630) or join one by
// address; the player name; ASM and TCS. Lobby page: the players (name, car, ready, ping),
// the course, laps and tire wear (the host chooses), the car rules (their own page, with the
// allowed tires on a page of their own), the CPU cars on the grid's empty places (their own page,
// docs/dev/ONLINE.md "CPU cars"), your car, colour, tires, settings (their own page),
// gearbox, ASM and TCS, Ready / Start. The host starts when everyone is ready; every
// player's race screen loads, and the countdown starts for all at once. After the race
// everyone comes back here.
//
// Every page takes the pad, the keyboard and pointers (mouse, touch, the VR controller's
// pointer): rows follow a hovering pointer and act on a click (a finger's first tap
// focuses), the "<" ">" around a value are buttons, the footer's actions are buttons, and
// a click on the session code copies it. In a VR headset the code, name, address and relay
// server are typed on the game's own keyboard (app/text_keyboard.h).
//
// Scripted runs (tests, two instances on one machine):
//   GT3R_ONLINE="host,players=2,course=trialmt,laps=1,car=r34_gtr_v_99"
//   GT3R_ONLINE="join=127.0.0.1,car=nsx_type_r_02,name=Two"
// readies at once; the host starts when `players` are in and ready. `page=cars`,
// `page=makers`, `page=classes`, `page=courses` or `page=rules` opens that page once in the
// lobby (screenshots; no auto start then); `page=tires` and `page=tuning` too. The host's
// rules: `class=B` (C, B, A, S, rally), `category=production|race`, `drive=FF|FR|4WD|MR|RR`,
// `aspiration=na|turbo`, `maxps=300`, `stock=1`, `mods=0`, `allowtires=0+1+7` (the tire types
// allowed, game::kTireTypes), `stocksettings=1`, `wear=1` (tire wear). `car=` also takes an arcade car label
// ("arm_tt_00"); `tires=7` puts it on that tire type. The host's CPU cars: `cpu=3` (how many),
// `skill=easy|normal|hard|pro` (all of them; a Gran Turismo Concept disc's levels normal|pro|ace), `cpuplace=0` (how many start ahead of the players);
// `page=cpu` opens their page.

#include "app/screen_online.h"

#include "app/app.h"
#include "app/presence.h"
#include "app/online_pickers.h"
#include "app/opponent_grid.h"
#include "app/screen_registry.h"
#include "app/text_keyboard.h"
#include "app/updates.h"
#include "app/ui.h"
#include "base/log.h"
#include "game/data/car_database.h"
#include "game/gt_mode.h"
#include "game/concept_game.h"
#include "game/gt_mode_menu.h"
#include "disc/disc.h"
#include "game/gt_setting.h"
#include "game/gt_state.h"
#include "game/livery_package.h"
#include "game/wheel_package.h"
#include "game/net_car.h"
#include "race/custom_paints.h"
#include "game/mod_package.h"
#include "menu/flow/options.h"
#include "base/sha256.h"
#include "menu/flow/menu_set.h"
#include "menu/flow/game_hooks.h"
#include "net/session.h"
#include "race/exact_setup.h"
#include "race/paint.h"
#include "vfs/vfs.h"

#include <SDL3/SDL_clipboard.h>

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {

namespace {

using Entry = PickerCar;

struct Script {
    bool have = false, host = false;
    std::string join, name, car, course, server, code, codefile, page;
    int laps = 0, players = 2, paint = -1;
    bool accept = false;
    // The host's rules (-1 = as configured).
    int car_class = -1, category = -1, drive = -1, aspiration = -1, max_ps = -1, stock = -1, mods = -1;
    // The host's CPU cars (-1 = as configured): how many, every one's skill, how many start ahead of the players.
    int cpu = -1, cpu_skill = -1, cpu_place = -1;
    int allow_tires = -1, wear = -1, stock_settings = -1; // the tire types allowed (a mask), tire wear, the settings rule
    int tires = -1;                  // our car's tire type
};

int index_of(const std::string& v, std::initializer_list<const char*> names) {
    int i = 0;
    for (const char* n : names) {
        std::string a = v, b = n;
        for (char& c : a) c = char(std::tolower(u8(c)));
        for (char& c : b) c = char(std::tolower(u8(c)));
        if (a == b) return i;
        ++i;
    }
    return -1;
}

Script read_script() {
    Script s;
    const char* env = SDL_getenv("GT3R_ONLINE");
    if (!env) return s;
    s.have = true;
    std::string all = env;
    size_t pos = 0;
    while (pos <= all.size()) {
        size_t end = all.find(',', pos);
        if (end == std::string::npos) end = all.size();
        std::string kv = all.substr(pos, end - pos);
        pos = end + 1;
        size_t eq = kv.find('=');
        std::string k = kv.substr(0, eq), v = eq == std::string::npos ? "" : kv.substr(eq + 1);
        if (k == "host") s.host = true;
        else if (k == "join") s.join = v;
        else if (k == "name") s.name = v;
        else if (k == "car") s.car = v;
        else if (k == "course") s.course = v;
        else if (k == "laps") s.laps = std::atoi(v.c_str());
        else if (k == "players") s.players = std::max(2, std::atoi(v.c_str()));
        else if (k == "paint") s.paint = std::atoi(v.c_str());
        else if (k == "server") s.server = v;
        else if (k == "accept") s.accept = v != "0"; // answer download prompts with yes (tests)
        else if (k == "code") s.code = v;
        else if (k == "codefile") s.codefile = v; // host: write the code here; client: read it (tests)
        else if (k == "page") s.page = v;
        else if (k == "class") s.car_class = index_of(v, {"any", "c", "b", "a", "s", "rally"});
        else if (k == "category") s.category = index_of(v, {"any", "production", "race"});
        else if (k == "drive") s.drive = index_of(v, {"any", "ff", "fr", "4wd", "mr", "rr"});
        else if (k == "aspiration") s.aspiration = index_of(v, {"any", "na", "turbo"});
        else if (k == "maxps") s.max_ps = std::atoi(v.c_str());
        else if (k == "stock") s.stock = v != "0";
        else if (k == "mods") s.mods = v != "0";
        else if (k == "cpu") s.cpu = std::clamp(std::atoi(v.c_str()), 0, net::kMaxCpuCars);
        else if (k == "skill") s.cpu_skill = index_of(v, {"easy", "normal", "hard", "pro", "ace"});
        else if (k == "cpuplace") s.cpu_place = std::max(0, std::atoi(v.c_str()));
        else if (k == "wear") s.wear = v != "0";
        else if (k == "stocksettings") s.stock_settings = v != "0";
        else if (k == "tires") s.tires = std::atoi(v.c_str());
        else if (k == "allowtires") { // "0+1+7"
            s.allow_tires = 0;
            for (size_t a = 0; a < v.size();) {
                const size_t b = std::min(v.find('+', a), v.size());
                if (const int t = std::atoi(v.substr(a, b - a).c_str()); t >= 0 && t < game::kTireTypes) s.allow_tires |= 1 << t;
                a = b + 1;
            }
        }
    }
    return s;
}

// Database names may hold non-ASCII bytes (e.g. "V.spec"); the UI font is ASCII.
std::string ascii(const std::string& s) {
    std::string out;
    for (unsigned char c : s)
        if (c < 0x80) out += char(c);
        else if ((c & 0xC0) == 0xC0) out += '-';
    return out;
}

bool has_course(const Vfs& vfs, const std::string& label) { return !course_file_path(vfs, label).empty(); }

const game::GtData* gt_data() {
    game::GtModeSession* gs = game::gt_mode_session();
    return gs ? &gs->gt().data() : nullptr;
}

class OnlineScreen : public Screen {
public:
    OnlineScreen() : script_(read_script()) {}

    ~OnlineScreen() override {
        if (editing_) stop_text_input(window_);
        net::online().close(); // leaving the lobby ends the session
    }

    void update(App& app, double) override {
        if (!init_) init(app);
        net::Session& ns = net::online();
        if (in_race_) { // back from the race
            in_race_ = false;
            app.menu().suppress();
            pointer_.clear();
            if (ns.is_host() && !ns.in_lobby()) ns.lobby();
            if (ns.active()) ns.set_ready(false);
        }
        ns.poll();
        while (std::optional<net::Event> e = ns.next_event()) {
            using K = net::Event::Kind;
            switch (e->kind) {
            case K::Joined: status("Joined the session", false); break;
            case K::Rejected:
            case K::Disconnected:
                if (ns.update_required()) { // the relay server: this game is below its min_online
                    updates().note_required(app, *ns.update_required());
                    updates().open_dialog(net::UpdatePrompt::Required);
                    status(update_text(), true);
                } else {
                    status((e->kind == K::Rejected ? "The host refused: " : "Disconnected: ") + e->text, true);
                }
                to_start();
                break;
            case K::Retire:
                if (const net::Player* p = ns.player(e->player)) status(p->name + " left", false);
                else status("A player left", false);
                break;
            case K::Roster:
                if (ns.is_host()) refresh_cpu(); // (a player came or went: the room left for CPU cars)
                break;
            case K::CarInfo:
                if (!ns.is_host() && net::is_cpu_id(e->player)) sync_cpu_view();
                break;
            case K::Settings:
                if (!ns.is_host()) sync_cpu_view();
                course_sel_ = find_course(e->course, course_sel_);
                if (page_ == Page::Cars) { // the rules or the course changed
                    assign_classes();
                    car_picker_.refresh(app);
                }
                break;
            case K::Link:
                if (const net::Player* p = ns.player(e->player)) {
                    net::Link l = ns.link(e->player);
                    status(p->name + (l.direct ? ": direct connection" : l.relay ? ": through the relay server"
                                                                                 : ": relayed through the host"),
                           false);
                }
                break;
            case K::Load: start_race(app, *e); return;
            case K::Queue:
                if (ns.update_required()) {
                    updates().note_required(app, *ns.update_required());
                    updates().open_dialog(net::UpdatePrompt::Required);
                }
                status("Relay server: " + e->text, true);
                break;
            case K::PackageDone: install_download(app, e->text); break;
            case K::PackageFailed:
                if (auto it = downloading_.find(e->text); it != downloading_.end()) {
                    status("Download of " + it->second.name + " failed: " + e->course, true);
                    downloading_.erase(it);
                }
                break;
            default: break;
            }
        }
        if (page_ != Page::Start && page_ != Page::Cars && page_ != Page::Courses) offer_downloads(ns);
        // Another player's car that cannot race here (another region's disc): not ready while
        // it is in the lobby.
        // Nor while our own car breaks the rules (the host changed them, e.g. disallowed our tires).
        if (!ns.is_host() && ns.in_lobby())
            if (const net::Player* me = ns.my_id() >= 0 ? ns.player(u8(ns.my_id())) : nullptr; me && me->ready) {
                std::string why = remote_car_problem(ns);
                if (why.empty())
                    if (std::string mine = rule_problem(ns); !mine.empty()) why = "Your car: " + mine;
                if (!why.empty()) {
                    ns.set_ready(false);
                    status(why, true);
                }
            }
        // Waiting for the relay's link slots needs everyone still ready (the race starts by itself).
        if (ns.is_host() && ns.relay_wait().waiting && !ns.all_ready()) {
            ns.cancel_start();
            status("Start cancelled: not everyone is ready", true);
        }
        if (page_ != Page::Start && !ns.active()) to_start();
        if (script_.have) run_script(app);
        if (editing_) { // text entry has the keyboard (on_event); a click elsewhere finishes it
            if (!keyboard_.is_open()) edit_pointer(app);
            else if (TextKeyboard::Result r = keyboard_.update(app.menu(), pointer_.take(), edit_target());
                     r != TextKeyboard::Result::None)
                end_edit(app, r == TextKeyboard::Result::Done);
            return;
        }
        if (page_ != Page::Start && page_ != Page::Cars && page_ != Page::Courses && !prompts_.empty()) {
            update_prompt(app);
            return;
        }
        if (page_ == Page::Start) update_start(app);
        else if (page_ == Page::Cars) update_car_picker(app);
        else if (page_ == Page::Courses) update_course_picker(app);
        else if (page_ == Page::Rules) update_rules(app);
        else if (page_ == Page::Cpu) update_cpu(app);
        else if (page_ == Page::Tires) update_tires_page(app);
        else if (page_ == Page::Tuning) update_tuning(app);
        else update_lobby(app);
    }

    // The Discord status (app/presence.h): the lobby and its players.
    bool presence(App&, PresenceText& t) override {
        net::Session& s = net::online();
        if (page_ == Page::Start || !s.joined()) {
            t.details = "Online battle";
            t.state = "Finding a race";
            return true;
        }
        t.details = "Online battle lobby";
        t.state = s.is_host() ? "Hosting" : "Waiting for the race";
        t.party_size = int(s.players().size());
        t.party_max = net::kMaxPlayers;
        return true;
    }

    // (the game's keyboard is tapped directly: no pad over its keys)
    TouchLayout touch_layout() const override { return keyboard_.is_open() ? TouchLayout::None : TouchLayout::Menu; }

    bool clickable(float x, float y) const override {
        if (page_ == Page::Cars) return car_picker_.clickable(x, y);
        if (page_ == Page::Courses) return course_picker_.clickable(x, y);
        if (keyboard_.is_open()) return keyboard_.clickable(x, y);
        const HitArea* h = hits_.at(x, y);
        if (h && page_ != Page::Start && !prompts_.empty()) return h->id == kHitPromptYes || h->id == kHitPromptNo;
        return h != nullptr;
    }

    void on_event(App& app, const SDL_Event& e) override {
        // Pointers go to the page on screen (the pickers keep their own).
        if (page_ == Page::Cars) car_picker_.event(e);
        else if (page_ == Page::Courses) course_picker_.event(e);
        else pointer_.event(e);
        if (!editing_) return;
        // Over the VR keyboard a real keyboard's letters only type (W is also Cross, Space Circle, ...);
        // the arrows still move between its keys.
        if (keyboard_.is_open() && e.type == SDL_EVENT_KEY_DOWN && e.key.key != SDLK_UP && e.key.key != SDLK_DOWN &&
            e.key.key != SDLK_LEFT && e.key.key != SDLK_RIGHT)
            app.menu().suppress();
        if (const TextKeyboard::Result r = text_field_event(e, edit_target(), !keyboard_.is_open()); r != TextKeyboard::Result::None)
            end_edit(app, r == TextKeyboard::Result::Done);
    }

    void render(App& app, Ui& ui) override {
        net::Session& ns = net::online();
        ui.clear();
        hits_.clear();
        if (page_ == Page::Start) render_start(ui);
        else if (page_ == Page::Cars) car_picker_.render(app, ui);
        else if (page_ == Page::Courses) course_picker_.render(app, ui, art_);
        else if (page_ == Page::Rules) render_rules(ui, ns);
        else if (page_ == Page::Cpu) render_cpu(app, ui, ns);
        else if (page_ == Page::Tires) render_tires_page(ui, ns);
        else if (page_ == Page::Tuning) render_tuning(ui, ns);
        else render_lobby(app, ui, ns);
        if (keyboard_.is_open()) keyboard_.draw(ui, edit_target());
        if (page_ != Page::Start && page_ != Page::Cars && page_ != Page::Courses && !prompts_.empty()) render_prompt(ui);
        for (const auto& [hash, d] : downloading_) // progress of the downloads
            if (const net::Session::Download* dl = ns.download(hash); dl && dl->total) {
                std::string t = "Downloading " + d.name + ": " + std::to_string(int(100.0 * dl->received / dl->total)) + " %";
                ui.text_center(Ui::kHeight - 48, t, colors::kAccent);
                break;
            }
        if (!status_.empty())
            ui.text_center(Ui::kHeight - 32, Ui::clip(status_, Ui::kWidth - 40), status_bad_ ? colors::kBad : colors::kGood);
    }

private:
    enum class Page { Start, Lobby, Cars, Courses, Rules, Tires, Tuning, Cpu };
    // Pointer areas of the start, lobby and rules pages (arg: the row; footer: the action).
    enum Hit { kHitRow, kHitLeft, kHitRight, kHitFooter, kHitCode, kHitPromptYes, kHitPromptNo };

    void init(App& app) {
        init_ = true;
        // Online races run on the exact core (GT3's own race step, with this disc's program tables): a machine without it can
        // be in a lobby but cannot race (docs/dev/ONLINE.md "Model").
        core_problem_.clear();
        std::string err;
        program_ = app.vfs() ? race::exact_program_data(*app.vfs(), &err) : nullptr;
        if (!program_)
            core_problem_ = "This disc cannot race online yet (GT3's own physics: " + (err.empty() ? std::string("no program") : err) + ")";
        // Players race together only on matching discs: the host turns the others away.
        const net::OnlineDisc disc = game::online_disc(app.disc() ? &app.disc()->info() : nullptr,
                                                       app.vfs() ? app.vfs()->region().game : GameKind::Gt3);
        LOG_INFO("Online: this disc races as %s (%s)", disc.name.c_str(), disc.id.c_str());
        net::online().set_disc(disc);
        // Too old for the relay: say so at once (every time Online battle opens).
        if (updates().required() && !script_.have) updates().open_dialog(net::UpdatePrompt::Required);
        app_ = &app;
        window_ = app.window();
        if (app.vfs()) {
            db_.load(*app.vfs());
            car_picker_.set_database(db_);
            colors_.load(*app.vfs());
            build_car_list(app);
            for (const data::Course& c : db_.courses())
                if (c.label.rfind("L_", 0) != 0 && has_course(*app.vfs(), c.label))
                    courses_.push_back({c.label, ascii(c.name.empty() ? c.label : c.name)});
        }
        IniDocument& cfg = app.config();
        auto num = [&](const char* key, const char* def, int lo, int hi) {
            return std::clamp(std::atoi(cfg.get("online", key).value_or(def).c_str()), lo, hi);
        };
        name_ = cfg.get("online", "name").value_or("Player");
        address_ = cfg.get("online", "address").value_or("");
        server_ = cfg.get("online", "server").value_or(kDefaultServer);
        code_ = cfg.get("online", "code").value_or("");
        port_ = u16(num("port", "47630", 1, 65535));
        car_sel_ = find(cars_, cfg.get("online", "car").value_or("r34_gtr_v_99"), 0);
        course_sel_ = find_course(cfg.get("online", "course").value_or("trialmt"), 0);
        laps_ = num("laps", "2", 1, 99);
        paint_ = std::max(0, std::atoi(cfg.get("online", "paint").value_or("0").c_str()));
        manual_ = cfg.get("online", "gearbox").value_or("at") == "mt";
        asm_on_ = menu::flow::option_value(&cfg, "assist_asm") != "off";
        tcs_on_ = menu::flow::option_value(&cfg, "assist_tcs") != "off";
        rules_.allow_mods = cfg.get("online", "mods").value_or("on") != "off";
        ghost_ms_ = u16(num("ghost_ms", "150", 0, 1000));
        rules_.stock_only = cfg.get("online", "stock_only").value_or("off") == "on";
        rules_.max_ps = num("max_ps", "0", 0, 2000);
        rules_.car_class = num("car_class", "0", 0, game::kArcadeClasses);
        rules_.category = num("category", "0", 0, game::kCategoryRules);
        rules_.drive = num("drive", "0", 0, game::kDriveRules);
        rules_.aspiration = num("aspiration", "0", 0, game::kAspirationRules);
        // The CPU cars (the host's; saved like Quick race's lineup): none at first.
        // A label's place on the list: the class pages' arcade car or the car itself, else an event entry's car (its variant's
        // base car), as Quick race's lineup finds them.
        auto find_cpu = [this](const std::string& label) {
            auto find = [&](const std::string& l) {
                for (size_t i = 0; i < cars_.size(); ++i)
                    if (cpu_car_ok(int(i)) && car_key(cars_[i]) == l) return int(i);
                return -1;
            };
            if (const int k = find(label); k >= 0) return k;
            for (const std::string& l : {label, "_" + label}) {
                if (db_.car(l)) return find(l);
                if (const data::CarVariant* v = db_.variant(l)) return find(v->car);
                for (const data::CarVariant& v : db_.arcade_cars())
                    if (v.label == l && db_.car(v.car)) return find(v.car);
            }
            return -1;
        };
        for (OpponentGrid* g : {&cpu_grid_, &cpu_view_}) {
            g->attach(cars_, art_, car_picker_, find_cpu);
            g->set_min(0);
            g->set_texts("CPU cars", "Players start", "The players");
        }
        cpu_view_.set_read_only(true);
        // A Gran Turismo Concept disc: the CPU cars' skills are its single-race levels (game::concept_cpu_driver).
        for (OpponentGrid* g : {&cpu_grid_, &cpu_view_}) g->set_concept_levels(concept_disc());
        cpu_grid_.read(cfg, "online_cpu");
        if (!cars_.empty()) {
            const int saved = cpu_grid_.count();
            const data::Event* field = db_.event(OpponentGrid::skill_race(1, false)); // (the arcade's Normal race's cars)
            int fallback = 0;
            while (fallback + 1 < int(cars_.size()) && !cpu_car_ok(fallback)) ++fallback;
            cpu_grid_.fill(app, field ? field->entries : std::vector<std::string>{}, fallback, 0);
            cpu_grid_.set_count(saved);
        }
        rules_.tires = u16(num("tires", std::to_string(game::kAllTires).c_str(), 0, game::kAllTires));
        tire_wear_ = cfg.get("online", "tire_wear").value_or("off") == "on";
        rules_.stock_settings = cfg.get("online", "stock_settings").value_or("off") == "on";
        car_picker_.set_by_class(cfg.get("online", "car_page").value_or("makers") == "classes");
        car_picker_.set_allowed_only(cfg.get("online", "car_page_filter").value_or("allowed") != "all");
        if (script_.have) {
            if (!script_.name.empty()) name_ = script_.name;
            if (!script_.car.empty()) {
                car_sel_ = find(cars_, script_.car, -1);
                if (car_sel_ < 0) LOG_WARN("Online: no car '%s' on this disc", script_.car.c_str()), car_sel_ = 0;
            }
            if (!script_.course.empty()) course_sel_ = find_course(script_.course, course_sel_);
            if (script_.laps > 0) laps_ = script_.laps;
            if (script_.paint >= 0) paint_ = script_.paint;
            if (script_.car_class >= 0) rules_.car_class = script_.car_class;
            if (script_.category >= 0) rules_.category = script_.category;
            if (script_.drive >= 0) rules_.drive = script_.drive;
            if (script_.aspiration >= 0) rules_.aspiration = script_.aspiration;
            if (script_.max_ps >= 0) rules_.max_ps = script_.max_ps;
            if (script_.stock >= 0) rules_.stock_only = script_.stock != 0;
            if (script_.mods >= 0) rules_.allow_mods = script_.mods != 0;
            if (script_.cpu >= 0) cpu_grid_.set_count(script_.cpu);
            if (script_.cpu_place >= 0) cpu_grid_.set_player_place(script_.cpu_place);
            if (script_.cpu_skill >= 0)
                for (int k = 0; k < OpponentGrid::kMaxCars; ++k) {
                    OpponentGrid::Car c = cpu_grid_.car(k);
                    // (a Concept disc's levels: easy and normal Normal, hard and pro Professional, ace Ace)
                    static constexpr int kConceptLevel[] = {0, 0, 1, 1, 2};
                    c.skill = concept_disc() ? kConceptLevel[script_.cpu_skill] : std::min(script_.cpu_skill, OpponentGrid::kSkills - 1);
                    cpu_grid_.set_place(k, c);
                }
            if (script_.allow_tires >= 0) rules_.tires = u16(script_.allow_tires);
            if (script_.wear >= 0) tire_wear_ = script_.wear != 0;
            if (script_.stock_settings >= 0) rules_.stock_settings = script_.stock_settings != 0;
        }
        load_tune(app);
        if (script_.have && script_.tires >= 0) {
            game::OnlineCar c = car_at(car_sel_, paint_);
            if (game::set_online_car_tires(db_, c, script_.tires)) lobby_tires_ = script_.tires;
            else LOG_WARN("Online: the car has no tire type %d", script_.tires);
        }
        if (cars_.empty()) status("No cars found on the disc", true);
    }

    // GT Mode garage cars first (with their parts and settings), then every disc and mod car,
    // then the arcade's class lists (the car page's classes: the cars as the arcade races them).
    // Nothing is locked: every car of the disc and its class lists is offered.
    void build_car_list(App& app) {
        cars_.clear();
        game::GtModeSession* gs = nullptr;
        if (game::ensure_gt_mode_session(menu::flow::vfs_reader(*app.vfs()))) gs = game::gt_mode_session();
        if (gs) {
            const std::vector<game::GarageCar>& g = gs->gt().state().garage;
            for (size_t i = 0; i < g.size(); ++i) {
                const data::Car* c = db_.car(g[i].car);
                if (!c) continue;
                Entry e{g[i].car, "Garage: " + ascii(c->latin_name.empty() ? c->label : c->latin_name), gs->gt().model_of(g[i]),
                        int(i), db_.mod_car(g[i].car) != nullptr, c->maker, g[i].color, g[i].wheel, {}, 0, {}};
                cars_.push_back(e);
            }
        }
        size_t garage = cars_.size();
        for (const data::Car& c : db_.cars()) {
            std::string model = db_.model_of(c);
            if (model.empty() || !app.vfs()->exists("cars/day/" + model)) continue;
            Entry e{c.label, ascii(c.name.empty() ? c.label : c.name), model, -1, db_.mod_car(c.label) != nullptr, c.maker, 0, {}, {}, 0, {}};
            if (e.mod) e.name += " (mod)";
            cars_.push_back(e);
        }
        std::sort(cars_.begin() + ptrdiff_t(garage), cars_.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
        if (gs) add_arcade_cars(app, db_, gs->gt().data(), cars_);
        facts_.assign(cars_.size(), std::nullopt);
        tire_choices_.assign(cars_.size(), std::nullopt);
        lobby_facts_.reset();
        lobby_car_key_.clear();
        here_.clear(); // the database changed
    }

    // The car page's classes for this course.
    void assign_classes() {
        assign_car_classes(cars_, rules_of(net::online()).dirt_course, [this](int i) -> const game::CarFacts& { return facts_at(i); });
    }

    // "Class A: Skyline GT-R V-spec II (R34)" for an arcade car.
    static std::string entry_name(const Entry& e) {
        return e.arcade.empty() ? e.name : std::string(game::arcade_class_name(e.arcade_class)) + ": " + e.name;
    }

    // The chosen car as the lobby sends it (its lobby tires and settings), with the digest of its parameter block as this
    // machine builds it.
    game::OnlineCar current_car() const {
        game::OnlineCar c = lobby_car();
        if (program_) c.digest = game::online_car_digest(db_, *program_, c);
        return c;
    }
    // The chosen car with its lobby tires and settings (docs/dev/ONLINE.md "Tires and settings"); built once per change.
    const game::OnlineCar& lobby_car() const {
        std::string key = std::to_string(car_sel_) + "/" + std::to_string(paint_) + "/" + std::to_string(lobby_tires_) + "/" +
                          (lobby_tune_ ? game::settings_text(*lobby_tune_) : std::string());
        if (key != lobby_car_key_) {
            game::OnlineCar c = car_at(car_sel_, paint_);
            if (lobby_tires_ >= 0) game::set_online_car_tires(db_, c, lobby_tires_);
            if (lobby_tune_) game::set_online_car_settings(db_, c, *lobby_tune_);
            lobby_car_ = std::move(c);
            lobby_car_key_ = std::move(key);
        }
        return lobby_car_;
    }
    game::OnlineCar car_at(int index, int paint) const {
        if (cars_.empty() || index < 0 || size_t(index) >= cars_.size()) return {};
        const Entry& e = cars_[size_t(index)];
        if (e.garage >= 0)
            if (game::GtModeSession* gs = game::gt_mode_session())
                if (size_t(e.garage) < gs->gt().state().garage.size())
                    return game::online_car_from_garage(db_, gs->gt().state().garage[size_t(e.garage)]);
        game::OnlineCar oc = !e.arcade.empty() ? game::online_car_from_arcade(db_, e.arcade, u8(paint))
                                               : game::online_car_from_db(db_, e.label, u8(paint));
        game::set_online_car_paint(db_, oc, paint); // (a custom colour: its colour and finish)
        return oc;
    }
    bool garage_selected() const { return !cars_.empty() && cars_[size_t(car_sel_)].garage >= 0; }

    // Tells the session our car (label for the roster, the full descriptor for everyone).
    void announce_car() {
        net::Session& ns = net::online();
        game::OnlineCar oc = current_car();
        const bool mod = oc.kind == game::OnlineCar::Kind::Mod || (oc.kind == game::OnlineCar::Kind::Garage && db_.mod_car(oc.car));
        if (mod && app_ && app_->vfs()) offer_own_package(oc); // (a garage mod car's package travels after the digest)
        if (oc.kind != game::OnlineCar::Kind::Garage && app_ && app_->vfs() && !cars_.empty()) offer_own_livery(oc, paint_);
        ns.set_car(oc.car, oc.paint);
        ns.set_car_info(game::encode_online_car(oc));
        ns.set_car_extra(game::encode_online_car_extra(app_ && app_->vfs() ? own_wheel(oc) : game::OnlineCarExtra{}));
    }

    // --- mod wheels (docs/dev/ONLINE.md "Mod wheels") ---

    // The mod wheel our car wears (a garage car's fitted one, a mod car's own) with its package, built once per wheel and
    // offered to the session; none when it wears a disc wheel (or its wheel cannot be shared: others see the car's own).
    game::OnlineCarExtra own_wheel(const game::OnlineCar& oc) {
        game::OnlineCarExtra e;
        std::string wheel = oc.kind == game::OnlineCar::Kind::Garage ? oc.wheel : std::string();
        if (wheel.empty())
            if (const data::ModCar* m = db_.mod_car(oc.car)) wheel = m->wheel;
        const Vfs& vfs = *app_->vfs();
        if (wheel.empty() || vfs.source_of("wheel/" + wheel) == "disc" || vfs.source_of("wheel/" + wheel).empty()) return e;
        auto it = own_packages_.find("wheel:" + wheel);
        if (it == own_packages_.end()) {
            std::string err;
            std::optional<Bytes> blob = game::build_wheel_package(vfs, wheel, &err);
            std::optional<game::ModPackage> pkg = blob ? game::parse_wheel_package(*blob, &err) : std::nullopt;
            if (!pkg || !game::validate_wheel_package(*pkg, vfs, wheel, &err)) { // others would refuse it too
                LOG_WARN("Online: wheel %s cannot be shared: %s", wheel.c_str(), err.c_str());
                status("Your wheel " + wheel + " cannot be shared (" + err + "); others see the car's own", true);
                own_packages_["wheel:" + wheel] = {};
                return e;
            }
            OwnPackage op{sha256_hex(*blob), u32(blob->size())};
            LOG_INFO("Online: wheel %s shared (%u bytes)", wheel.c_str(), op.size);
            net::online().offer_package(op.hash, std::move(*blob));
            it = own_packages_.emplace("wheel:" + wheel, op).first;
        }
        if (it->second.hash.empty()) return e;
        e.wheel = wheel;
        e.wheel_package = it->second.hash;
        e.wheel_package_size = it->second.size;
        return e;
    }

    // --- mod car downloads (docs/dev/ONLINE.md "Mod cars") ---

    // Our mod car's package (from the car list or the garage): built once per car, offered to the session, its hash in
    // our descriptor.
    void offer_own_package(game::OnlineCar& oc) {
        auto it = own_packages_.find(oc.car);
        if (it == own_packages_.end()) {
            std::string err;
            std::optional<Bytes> blob = game::build_mod_package(db_, *app_->vfs(), oc.car, &err);
            std::optional<game::ModPackage> pkg = blob ? game::parse_mod_package(*blob, &err) : std::nullopt;
            if (!pkg || !game::validate_mod_package(*pkg, db_, oc.car, &err)) { // others would refuse it too
                LOG_WARN("Online: %s cannot be shared: %s", oc.car.c_str(), err.c_str());
                status(oc.name + " cannot be shared (" + err + "); others see a stand-in", true);
                own_packages_[oc.car] = {};
                return;
            }
            OwnPackage op{sha256_hex(*blob), u32(blob->size())};
            net::online().offer_package(op.hash, std::move(*blob));
            it = own_packages_.emplace(oc.car, op).first;
        }
        oc.package = it->second.hash;
        oc.package_size = it->second.size;
        // Not shareable: others use a stand-in (a garage car keeps its kind, without a package).
        if (oc.package.empty() && oc.kind == game::OnlineCar::Kind::Mod) oc.kind = game::OnlineCar::Kind::Disc;
    }

    // Our car's livery (race/custom_paints.h): its package, built once per livery (only what was painted,
    // game/livery_package.h), offered to the session, its hash in our descriptor. One that cannot be shared: others see
    // its paint.
    void offer_own_livery(game::OnlineCar& oc, int paint) {
        const std::string model = game::online_paint_key(db_, oc);
        const std::shared_ptr<const race::CustomPaints> custom = race::custom_paints();
        const race::CustomPaint* lp = custom->at(model, paint);
        if (!lp || !lp->pictures) return;
        auto it = own_packages_.find("livery:" + lp->id);
        if (it == own_packages_.end()) {
            std::string err;
            std::optional<Bytes> blob = game::build_livery_package(*lp, *app_->vfs(), &err, &db_);
            std::optional<game::LiveryPackage> pkg = blob ? game::parse_livery_package(*blob, &err) : std::nullopt;
            if (!pkg || !game::validate_livery_package(*pkg, *app_->vfs(), model, &err, &db_)) { // others would refuse it too
                LOG_WARN("Online: livery %s cannot be shared: %s", lp->id.c_str(), err.c_str());
                status(lp->name + " cannot be shared (" + err + "); others see its paint", true);
                own_packages_["livery:" + lp->id] = {};
                return;
            }
            OwnPackage op{sha256_hex(*blob), u32(blob->size())};
            race::note_livery_hash(op.hash, lp->id);
            LOG_INFO("Online: livery %s shared (%u bytes)", lp->id.c_str(), op.size);
            net::online().offer_package(op.hash, std::move(*blob));
            it = own_packages_.emplace("livery:" + lp->id, op).first;
        }
        oc.livery = it->second.hash;
        oc.livery_size = it->second.size;
    }

    // Other players' liveries we lack: Settings -> Online -> Other players' liveries ([online] liveries = show | ask |
    // off; ask by default) downloads them, asks once per livery, or leaves their cars in the livery's paint.
    static std::string livery_setting(App& app) {
        const std::string v = to_lower(app.config().get("online", "liveries").value_or("ask"));
        return v == "show" || v == "off" ? v : "ask";
    }
    bool livery_installed(const game::OnlineCar& oc) const {
        const std::string model = game::online_paint_key(db_, oc);
        if (model.empty()) return true; // (no car here to wear it: a mod car's waits until the car is installed)
        std::string id = race::livery_id_for_hash(oc.livery);
        if (id.empty()) id = game::downloaded_livery_id(oc.livery);
        return race::custom_paints()->index_of_livery(model, id) >= 0;
    }

    // Other players' mod cars we lack (from their car list or garage) whose donor car is on this disc: ask once per
    // package (when the lobby allows mods). Their liveries as the setting says.
    void offer_downloads(const net::Session& ns) {
        const std::string liveries = app_ ? livery_setting(*app_) : "off";
        for (const net::Player& p : ns.players()) {
            if (int(p.id) == ns.my_id()) continue;
            const Bytes* info = ns.car_info(p.id);
            std::optional<game::OnlineCar> oc = info ? game::decode_online_car(*info) : std::nullopt;
            if (!oc) continue;
            if (!oc->livery.empty() && liveries != "off" && !downloading_.count(oc->livery) && !livery_installed(*oc) &&
                asked_.insert(oc->livery).second) {
                if (liveries == "show") start_download(p.id, p.name, *oc, true);
                else prompts_.push_back({p.id, p.name, *oc, true, std::nullopt});
            }
            if (!ns.settings().allow_mods) continue;
            // Their mod wheel, when we lack it (a mod car's own wheel too: it comes with the car's).
            if (const Bytes* ex = ns.car_extra(p.id))
                if (std::optional<game::OnlineCarExtra> w = game::decode_online_car_extra(*ex);
                    w && !w->wheel_package.empty() && app_ && !app_->vfs()->exists("wheel/" + w->wheel) &&
                    !downloading_.count(w->wheel_package) && asked_.insert(w->wheel_package).second)
                    prompts_.push_back({p.id, p.name, *oc, false, w});
            if (!game::mod_download_offered(db_, *oc)) continue;
            if (!asked_.insert(oc->package).second) continue;
            prompts_.push_back({p.id, p.name, *oc, false, std::nullopt});
        }
    }

    void start_download(u8 player, const std::string& from, const game::OnlineCarExtra& wheel) {
        Download& d = downloading_[wheel.wheel_package];
        d.name = from + "'s wheel " + wheel.wheel, d.label = wheel.wheel, d.from = from, d.wheel = true;
        net::online().request_package(wheel.wheel_package, player);
        status("Downloading " + d.name + "...", false);
    }

    void start_download(u8 player, const std::string& from, const game::OnlineCar& car, bool livery) {
        const std::string& hash = livery ? car.livery : car.package;
        const std::string name = car.name.empty() ? car.car : car.name;
        downloading_[hash] = {livery ? from + "'s livery" : name, car.car, from, livery, livery ? game::online_paint_key(db_, car) : ""};
        net::online().request_package(hash, player);
        status("Downloading " + downloading_[hash].name + (livery ? "" : " from " + from) + "...", false);
    }

    void update_prompt(App& app) {
        const MenuInput& m = app.menu();
        bool yes = m.pressed(PadButton::Cross) || (script_.have && script_.accept);
        bool no = m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle);
        using K = PointerInput::Action::Kind;
        for (const PointerInput::Action& a : pointer_.take())
            if (a.kind == K::Click)
                if (const HitArea* h = hits_.at(a.x, a.y)) {
                    yes = yes || h->id == kHitPromptYes;
                    no = no || h->id == kHitPromptNo;
                }
        Prompt p = prompts_.front();
        if (yes) {
            prompts_.pop_front();
            if (p.wheel) start_download(p.player, p.name, *p.wheel);
            else start_download(p.player, p.name, p.car, p.livery);
        } else if (no) {
            prompts_.pop_front();
            if (p.wheel) status(p.name + "'s car will show on its own wheels", false);
            else status(p.livery ? p.name + "'s car will show in the livery's paint" : p.name + "'s car will show as a stand-in", false);
        }
    }

    void render_prompt(Ui& ui) {
        const Prompt& p = prompts_.front();
        float w = 440, h = 112, x = (Ui::kWidth - w) / 2, y = 116;
        ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, Color{0, 0, 0, 120}); // modal
        ui.fill_round(x, y, w, h, 8, colors::kPanel);
        ui.frame_round(x, y, w, h, 8, 1, colors::kOutline);
        std::string car = p.wheel ? p.wheel->wheel : p.car.name.empty() ? p.car.car : p.car.name;
        char size[32];
        const double bytes = double(p.wheel    ? p.wheel->wheel_package_size
                                    : p.livery ? p.car.livery_size
                                               : p.car.package_size);
        if (bytes < 1024.0 * 1024.0) std::snprintf(size, sizeof size, "%.0f KB", std::max(1.0, bytes / 1024.0));
        else std::snprintf(size, sizeof size, "%.1f MB", bytes / (1024.0 * 1024.0));
        ui.text_center_in(x, w, y + 14, p.wheel    ? p.name + "'s car is on mod wheels you don't have:"
                                        : p.livery ? p.name + "'s car wears a livery you don't have:"
                                                   : p.name + " is racing a mod car you don't have:", colors::kText);
        ui.text_center_in(x, w, y + 32, Ui::clip(car, w - 40) + "  (" + size + ")", colors::kAccent);
        ui.text_center_in(x, w, y + 50, p.livery ? "Download it? It is checked, then kept with your liveries."
                                                 : "Download them? They are checked, then added to your mods.", colors::kDim);
        const UiRect yes{x + w / 2 - 170, y + 74, 160, 24}, no{x + w / 2 + 10, y + 74, 160, 24};
        ui.button(yes, "{Cross}: download", hovering(pointer_, yes), false, true);
        ui.button(no, p.livery || p.wheel ? "{Circle}: skip" : "{Circle}: no (a stand-in)", hovering(pointer_, no), false);
        hits_.add({0, 0, Ui::kWidth, Ui::kHeight}, -1); // nothing behind the prompt
        hits_.add(yes, kHitPromptYes);
        hits_.add(no, kHitPromptNo);
    }

    void install_download(App& app, const std::string& hash) {
        auto it = downloading_.find(hash);
        std::optional<Bytes> blob = net::online().take_package(hash);
        if (it == downloading_.end() || !blob) return;
        Download d = it->second;
        downloading_.erase(it);
        std::string err;
        if (d.wheel) {
            std::optional<game::ModPackage> pkg = game::parse_wheel_package(*blob, &err);
            if (!pkg || !game::validate_wheel_package(*pkg, *app.vfs(), d.label, &err)) {
                LOG_WARN("Online: refused %s: %s", d.name.c_str(), err.c_str());
                status("Refused " + d.name + ": " + err, true);
                return;
            }
            std::optional<std::string> dir = game::install_mod_package(*pkg, hash, app.mods_dir(), "Wheel " + d.label, d.from, &err);
            if (!dir) {
                status("Could not install " + d.name + ": " + err, true);
                return;
            }
            LOG_INFO("Online: installed %s in %s", d.name.c_str(), dir->c_str());
            app.rescan_mods(); // (the race reads wheel/<label> through the mods)
            status("Installed " + d.name, false);
            return;
        }
        if (d.livery) {
            std::optional<game::LiveryPackage> lp = game::parse_livery_package(*blob, &err);
            if (!lp || !game::validate_livery_package(*lp, *app.vfs(), d.model, &err, &db_)) {
                LOG_WARN("Online: refused %s: %s", d.name.c_str(), err.c_str());
                status("Refused " + d.name + ": " + err, true);
                return;
            }
            std::optional<std::string> dir = game::install_livery_package(*lp, hash, app.mods_dir(), d.from, &err);
            if (!dir) {
                status("Could not install " + d.name + ": " + err, true);
                return;
            }
            LOG_INFO("Online: installed %s in %s", d.name.c_str(), dir->c_str());
            app.rescan_mods(); // (the race picks it up by its hash)
            status("Installed " + d.name, false);
            return;
        }
        std::optional<game::ModPackage> pkg = game::parse_mod_package(*blob, &err);
        if (!pkg || !game::validate_mod_package(*pkg, db_, d.label, &err)) {
            LOG_WARN("Online: refused %s's package for %s: %s", d.from.c_str(), d.label.c_str(), err.c_str());
            status("Refused " + d.name + ": " + err, true);
            return;
        }
        std::optional<std::string> dir = game::install_mod_package(*pkg, hash, app.mods_dir(), d.name, d.from, &err);
        if (!dir) {
            status("Could not install " + d.name + ": " + err, true);
            return;
        }
        LOG_INFO("Online: installed %s from %s in %s", d.label.c_str(), d.from.c_str(), dir->c_str());
        // Mount it and reload the cars (the race screen loads its own database from the VFS).
        std::string keep = cars_.empty() ? "" : car_key(cars_[size_t(car_sel_)]);
        int keep_garage = cars_.empty() ? -1 : cars_[size_t(car_sel_)].garage;
        app.rescan_mods();
        db_ = data::CarDatabase{};
        db_.load(*app.vfs());
        build_car_list(app);
        for (size_t i = 0; i < cars_.size(); ++i)
            if (car_key(cars_[i]) == keep && cars_[i].garage == keep_garage) car_sel_ = int(i);
        status("Installed " + d.name + " (from " + d.from + ")", false);
    }

    // The label an entry is remembered by: an arcade car's own, else its car's.

    static int find(const std::vector<Entry>& v, const std::string& label, int fallback) {
        for (size_t i = 0; i < v.size(); ++i)
            if (!v[i].arcade.empty() && (v[i].arcade == label || v[i].arcade == "_" + label)) return int(i);
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].label == label || v[i].label == "_" + label || v[i].model == label) return int(i);
        return fallback;
    }
    int find_course(const std::string& label, int fallback) const {
        for (size_t i = 0; i < courses_.size(); ++i)
            if (courses_[i].label == label || courses_[i].label == "_" + label) return int(i);
        return fallback;
    }
    const std::string& car_label() const { static const std::string none; return cars_.empty() ? none : cars_[size_t(car_sel_)].label; }
    const std::string& course_label() const { static const std::string none; return courses_.empty() ? none : courses_[size_t(course_sel_)].label; }
    int paint_count() const {
        if (cars_.empty()) return 1;
        return app_ ? int(car_picker_.paints(*app_, cars_[size_t(car_sel_)]).size()) : 1;
    }
    void status(std::string s, bool bad) { status_ = std::move(s), status_bad_ = bad; }
    // ASM / TCS are the game's Options (arcade single race, free run and 2P read them too).
    void toggle_aid(bool asm_row) {
        bool& on = asm_row ? asm_on_ : tcs_on_;
        on = !on;
    }

    void remember(App& app) {
        IniDocument& cfg = app.config();
        cfg.set("online", "name", name_);
        cfg.set("online", "address", address_);
        cfg.set("online", "server", server_);
        cfg.set("online", "code", code_);
        cfg.set("online", "car", cars_.empty() ? std::string() : car_key(cars_[size_t(car_sel_)]));
        cfg.set("online", "course", course_label());
        cfg.set("online", "laps", std::to_string(laps_));
        cfg.set("online", "paint", std::to_string(paint_));
        cfg.set("online", "gearbox", manual_ ? "mt" : "at");
        cfg.set("options", "assist_asm", asm_on_ ? "on" : "off"); // the game's Options page shows them too
        cfg.set("options", "assist_tcs", tcs_on_ ? "on" : "off");
        cfg.set("online", "mods", rules_.allow_mods ? "on" : "off");
        cfg.set("online", "ghost_ms", std::to_string(ghost_ms_));
        cfg.set("online", "stock_only", rules_.stock_only ? "on" : "off");
        cfg.set("online", "max_ps", std::to_string(rules_.max_ps));
        cfg.set("online", "car_class", std::to_string(rules_.car_class));
        cfg.set("online", "category", std::to_string(rules_.category));
        cfg.set("online", "drive", std::to_string(rules_.drive));
        cfg.set("online", "aspiration", std::to_string(rules_.aspiration));
        cfg.set("online", "tires", std::to_string(rules_.tires));
        cfg.set("online", "tire_wear", tire_wear_ ? "on" : "off");
        cfg.set("online", "stock_settings", rules_.stock_settings ? "on" : "off");
        store_tune(cfg);
        cfg.set("online", "car_page", car_picker_.by_class() ? "classes" : "makers");
        cfg.set("online", "car_page_filter", car_picker_.allowed_only() ? "allowed" : "all");
        cpu_grid_.write(cfg, "online_cpu");
        app.save_config();
    }

    // --- pointers on the start, lobby and rules pages ---

    struct MenuTint { Color fill, edge; };
    static constexpr MenuTint kBlue{{24, 65, 119}, {94, 163, 242}};
    static constexpr MenuTint kRed{{105, 34, 46}, {241, 112, 125}};
    static constexpr MenuTint kGreen{{23, 76, 57}, {101, 211, 151}};
    static constexpr MenuTint kMuted{{32, 43, 61}, {94, 117, 150}};
    static constexpr Color kLobbyPanel{17, 27, 43}, kLobbyStripe{22, 34, 53}, kLobbyBorder{55, 81, 117};

    static void themed_header(Ui& ui, std::string_view title, std::string_view hint, const MenuTint& tint) {
        ui.header(title, hint);
        ui.fill(0, 19, ui.width(), 1, tint.edge);
    }

    static void lobby_panel(Ui& ui, const UiRect& rect, const MenuTint& tint) {
        ui.fill_round(rect.x, rect.y, rect.w, rect.h, 5, kLobbyPanel);
        ui.fill_round(rect.x + 1, rect.y + 1, rect.w - 2, 15, 4, tint.fill);
        ui.frame_round(rect.x, rect.y, rect.w, rect.h, 5, 1, kLobbyBorder);
    }

    // A row: `label`, then `value` (with "<" ">" buttons around it when `arrows`) and a dim
    // `hint` after it. The row and its arrows go to hits_. `indent`: room after "<" the
    // caller fills (an icon, a paint chip).
    void draw_row(Ui& ui, int r, float y, bool focused, const std::string& label, const std::string& value, bool enabled,
                  bool arrows, float vx, float right, float indent = 0, const std::string& hint = {},
                  Color hint_color = colors::kDim, float left = 20) {
        const bool lobby = page_ == Page::Lobby;
        const bool personal = lobby && r >= kCar && r <= kTcs;
        const MenuTint& tint = (lobby && !personal) || page_ == Page::Start ? kBlue : kRed;
        if (focused) {
            ui.fill_round(left, y - 3, right - left, 14, 3, tint.fill);
            ui.fill(left + 2, y - 1, 2, 10, tint.edge);
        }
        hits_.add({left, y - 3, right - left, 14}, kHitRow, r);
        if (lobby && (r == kCpu || r == kGo || r == kKick)) {
            const MenuTint& action = !enabled ? kMuted : r == kKick || (r == kGo && label == "Cancel start") ? kRed : r == kGo ? kGreen : kBlue;
            const UiRect button{left + 8, y - 3, vx - left - 13, 14};
            ui.fill_round(button.x, button.y, button.w, button.h, 3, action.fill);
            ui.frame_round(button.x, button.y, button.w, button.h, 3, 1, focused ? colors::kText : action.edge);
        }
        ui.text(left + 16, y, Ui::clip(label, vx - left - 20), !enabled ? colors::kDim : focused ? colors::kAccent : colors::kText);
        const Color vc = enabled ? colors::kText : colors::kDim;
        float x = vx;
        auto arrow = [&](float ax, const char* glyph, int id) {
            const UiRect a{ax - 4, y - 3, 14, 14};
            const bool hot = hovering(pointer_, a);
            const bool cpu_step = lobby && r == kCpu;
            const MenuTint& button = cpu_step ? (id == kHitLeft ? kRed : kGreen) : hot ? tint : kMuted;
            ui.fill_round(a.x, a.y + 1, a.w - 3, a.h - 2, 3, button.fill);
            ui.frame_round(a.x, a.y + 1, a.w - 3, a.h - 2, 3, 1, hot || cpu_step ? button.edge : kLobbyBorder);
            ui.text(ax, y, glyph, hot ? colors::kAccent : vc);
            hits_.add(a, id, r);
        };
        if (arrows) arrow(x, lobby && r == kCpu ? "-" : "<", kHitLeft), x += 12;
        x += indent;
        const float room = right - x - (arrows ? 20 : 6);
        const std::string v = Ui::clip(value, room);
        ui.text(x, y, v, vc);
        x += Ui::text_width(v) + 6;
        if (arrows) arrow(x, lobby && r == kCpu ? "+" : ">", kHitRight), x += 16;
        if (!hint.empty() && x < right - 20) ui.text(x, y, Ui::clip(hint, right - x - 6), hint_color);
    }

    // Hover focuses a row; a click on an arrow steps its value, on the row confirms it (a
    // finger's first tap only focuses). `act(row, h, cross)` does it; false = the page changed
    // (the remaining actions are for a page no longer on screen).
    template <class Act>
    void row_pointer(int& sel, Act&& act, int rows, bool* back = nullptr, float* scroll = nullptr,
                     const UiRect* scroll_area = nullptr, float wheel_step = 3 * OpponentGrid::kCarH) {
        using K = PointerInput::Action::Kind;
        for (const PointerInput::Action& a : pointer_.take()) {
            if (a.kind == K::Back && back) *back = true;
            if (scroll) { // (a page whose rows scroll: a drag or the wheel moves them)
                if (a.kind == K::DragEnd) drag_scroll_ = -1;
                else if (a.kind == K::Drag && (!scroll_area || scroll_area->contains(a.sx, a.sy))) {
                    if (drag_scroll_ < 0) drag_scroll_ = *scroll;
                    *scroll = std::max(0.0f, drag_scroll_ - (a.y - a.sy));
                } else if (a.kind == K::Wheel && (!scroll_area || scroll_area->contains(a.x, a.y)))
                    *scroll = std::max(0.0f, *scroll - a.wheel * wheel_step);
            }
            if (a.kind != K::Hover && a.kind != K::Click) continue;
            const HitArea* h = hits_.at(a.x, a.y);
            if (!h || h->id < 0) continue;
            if (h->id == kHitFooter) {
                if (a.kind == K::Click && !act(-1 - h->arg, 0, true)) return;
                continue;
            }
            if (h->id == kHitCode) {
                if (a.kind == K::Click) copy_code();
                continue;
            }
            if (h->id != kHitRow && h->id != kHitLeft && h->id != kHitRight) continue;
            if (h->arg < 0 || h->arg >= rows) continue;
            if (a.kind == K::Hover) {
                if (sel != h->arg) sel = h->arg, kick_armed_ = false;
                continue;
            }
            const bool focused = sel == h->arg;
            if (!focused) kick_armed_ = false;
            sel = h->arg;
            if (h->id != kHitRow) {
                if (!act(h->arg, h->id == kHitLeft ? -1 : 1, false)) return;
            } else if (focused || !a.finger) {
                if (!act(h->arg, 0, true)) return;
            }
        }
    }

    void copy_code() {
        const net::Session& ns = net::online();
        std::string code = net::format_code(ns.is_host() ? ns.code() : net::normalize_code(code_));
        if (code.empty()) return;
        SDL_SetClipboardText(code.c_str());
        status("Session code " + code + " copied", false);
    }

    // While typing: a click on another row finishes the text (as Enter).
    void edit_pointer(App& app) {
        for (const PointerInput::Action& a : pointer_.take()) {
            if (a.kind != PointerInput::Action::Kind::Click) continue;
            const HitArea* h = hits_.at(a.x, a.y);
            if (h && h->id == kHitRow && h->arg == edit_row()) continue;
            end_edit(app, true);
            return;
        }
    }

    // --- start page ---

    enum StartRow { kCreate, kJoinCode, kHostIp, kJoinIp, kName, kServer, kStartAsm, kStartTcs, kBack, kStartRows };
    int start_row_ = kCreate; // the row the session was started from

    // Back to the start page (left, refused or disconnected) on the row the session came from,
    // so a failed join is one Cross from editing its code.
    void to_start() {
        page_ = Page::Start, sel_ = start_row_;
        pointer_.clear();
    }

    // "Update required to play online: version 0.2.0" (the update check, or a relay's refusal).
    static std::string update_text() {
        const net::GameVersion& v = updates().latest();
        return "Update required to play online" + (v.known() ? ": version " + v.number() : std::string());
    }

    void update_start(App& app) {
        const MenuInput& m = app.menu();
        bool changed = false;
        row_pointer(sel_, [&](int row, int, bool) {
            changed = true;
            if (row == -1 - kFootBack) app.pop();
            else start_action(app, row < 0 ? sel_ : row, false);
            return false;
        }, kStartRows);
        if (changed) return;
        sel_ = (sel_ + m.vertical() + kStartRows) % kStartRows;
        if (m.pressed(PadButton::Triangle)) {
            app.pop();
            return;
        }
        if (m.horizontal() && (sel_ == kStartAsm || sel_ == kStartTcs)) {
            start_action(app, sel_, false);
            return;
        }
        bool circle = m.pressed(PadButton::Circle);
        if (m.pressed(PadButton::Cross) || circle) start_action(app, sel_, circle);
    }

    // Cross (or a click) on a start row; Circle only edits a join row's text.
    void start_action(App& app, int row, bool circle) {
        sel_ = row;
        // Below the relay's min_online: no sessions through it; the update dialog again (direct-IP
        // and offline play stay open).
        const bool blocked = updates().required() && (sel_ == kCreate || (sel_ == kJoinCode && !circle));
        if (blocked && !server_.empty()) {
            updates().open_dialog(net::UpdatePrompt::Required);
            return;
        }
        switch (sel_) {
        case kCreate:
            if (server_.empty()) begin_edit(Edit::Server);
            else create(app);
            break;
        // Cross opens the last code / address for editing, Enter there joins; Circle only edits.
        case kJoinCode: begin_edit(Edit::Code, circle ? After::Nothing : After::JoinCode); break;
        case kHostIp: host(app); break;
        case kJoinIp: begin_edit(Edit::Address, circle ? After::Nothing : After::JoinAddress); break;
        case kName: begin_edit(Edit::Name); break;
        case kServer: begin_edit(Edit::Server); break;
        case kStartAsm:
        case kStartTcs:
            toggle_aid(sel_ == kStartAsm);
            remember(app);
            break;
        default: app.pop(); break;
        }
    }

    // Through the relay server: a session code, no port forward.
    void create(App& app) {
        std::string err;
        net::Session& ns = net::online();
        if (!ns.host_via(server_, name_, car_label(), u8(paint_), &err)) {
            status("Cannot create a session: " + err, true);
            return;
        }
        push_settings();
        announce_car();
        to_lobby(kCreate, kCourse);
        status_.clear();
        remember(app);
    }

    void join_code(App& app) {
        std::string err;
        net::Session& ns = net::online();
        if (!ns.join_code(server_, code_, name_, car_label(), u8(paint_), &err)) {
            status("Cannot join: " + err, true);
            return;
        }
        announce_car();
        to_lobby(kJoinCode, kCar);
        status("Looking for session " + net::format_code(net::normalize_code(code_)) + "...", false);
        remember(app);
    }

    void host(App& app) {
        std::string err;
        net::Session& ns = net::online();
        if (!ns.host(port_, name_, car_label(), u8(paint_), &err)) {
            status("Cannot host: " + err, true);
            return;
        }
        push_settings();
        announce_car();
        to_lobby(kHostIp, kCourse);
        std::string where;
        for (const std::string& a : net::local_addresses()) where += (where.empty() ? "" : ", ") + a;
        status("Hosting on port " + std::to_string(ns.port()) + (where.empty() ? "" : " - LAN address " + where), false);
        remember(app);
    }

    void join(App& app) {
        std::string err;
        net::Session& ns = net::online();
        if (!ns.join(address_, name_, car_label(), u8(paint_), &err)) {
            status("Cannot join: " + err, true);
            return;
        }
        announce_car();
        to_lobby(kJoinIp, kCar);
        status("Connecting to " + address_ + "...", false);
        remember(app);
    }

    void to_lobby(int from, int row) {
        page_ = Page::Lobby, start_row_ = from;
        sel_ = row;
        roster_scroll_ = 0;
        drag_scroll_ = -1;
        pointer_.clear();
    }

    enum StartFooter { kFootChoose, kFootBack };

    void render_start(Ui& ui) {
        themed_header(ui, "ONLINE BATTLE", "i.LINK Battle over the internet or a LAN", kBlue);
        const char* labels[kStartRows] = {"Create a session",        "Join with a code",       "Host by address (LAN / port forward)",
                                          "Join by address",         "Name",                   "Relay server",
                                          "Stability control (ASM)", "Traction control (TCS)", "Back"};
        for (int i = 0; i < kStartRows; ++i) {
            float y = 46 + i * 24.0f + (i >= kName ? 10 : 0);
            bool f = i == sel_;
            if (f) ui.fill_round(40, y - 6, 560, 21, 4, colors::kHighlight);
            else if (hovering(pointer_, {40, y - 6, 560, 21})) ui.frame_round(40, y - 6, 560, 21, 4, 1, colors::kOutline);
            hits_.add({40, y - 6, 560, 21}, kHitRow, i);
            ui.text(56, y, labels[i], f ? colors::kAccent : colors::kText);
            std::string v;
            if (i == kCreate) v = server_.empty() ? "(set the relay server first)" : "you get a code to share";
            if (i == kJoinCode) v = code_.empty() ? "(enter the code)" : net::format_code(net::normalize_code(code_));
            if (i == kHostIp) v = "UDP port " + std::to_string(port_);
            if (i == kJoinIp) v = address_.empty() ? "(enter address)" : address_;
            if (i == kName) v = name_;
            if (i == kServer) v = server_.empty() ? "(none)" : server_;
            if (i == kStartAsm) v = asm_on_ ? "On" : "Off";
            if (i == kStartTcs) v = tcs_on_ ? "On" : "Off";
            bool edit = editing_ && i == edit_row();
            if (edit) v = edit_target() + "_";
            if (!v.empty()) ui.text(330, y, Ui::clip(v, 260), edit ? colors::kAccent : colors::kDim);
        }
        const bool joins = after_edit_ != After::Nothing;
        if (editing_ && !keyboard_.is_open()) // (the VR keyboard has its own)
            ui.footer(joins ? "Type, Enter to join, Esc to cancel (pad: up/down letter, right add, left delete, A join)"
                            : "Type, Enter to finish, Esc to cancel (pad: up/down letter, right add, left delete, A done)");
        else if (!editing_)
            footer_actions(ui, "{Up/Down}: choose", {{"{Cross}: choose", kFootChoose}, {"{Triangle}: back", kFootBack}}, hits_,
                           kHitFooter, pointer_);
        ui.text_center(Ui::kHeight - 62, "With a code nobody forwards ports: players connect directly when they can,",
                       colors::kDim);
        ui.text_center(Ui::kHeight - 50, "otherwise through the relay server.", colors::kDim);
    }

    // --- text entry ---

    enum class Edit { Address, Name, Code, Server } edit_ = Edit::Address;
    // What confirming the text does next (a join row's Cross: edit, then join).
    enum class After { Nothing, JoinCode, JoinAddress } after_edit_ = After::Nothing;
    bool editing_ = false;
    std::string edit_backup_;
    TextKeyboard keyboard_; // in a headset, on a phone or tablet (use_game_keyboard)
    std::string& edit_target() {
        switch (edit_) {
        case Edit::Address: return address_;
        case Edit::Name: return name_;
        case Edit::Code: return code_;
        default: return server_;
        }
    }
    int edit_row() const {
        switch (edit_) {
        case Edit::Address: return kJoinIp;
        case Edit::Name: return kName;
        case Edit::Code: return kJoinCode;
        default: return kServer;
        }
    }

    void begin_edit(Edit which, After then = After::Nothing) {
        edit_ = which;
        after_edit_ = then;
        editing_ = true;
        edit_backup_ = edit_target();
        const bool ours = app_ && use_game_keyboard(*app_);
        start_text_input(window_, ours);
        static const char* const kTitles[] = {"Address", "Name", "Session code", "Relay server"};
        if (ours) keyboard_.open(kTitles[int(which)], then == After::Nothing ? "OK" : "Join", which == Edit::Code);
    }

    void end_edit(App& app, bool keep) {
        if (!keep) edit_target() = edit_backup_;
        if (edit_ == Edit::Name && name_.empty()) name_ = "Player";
        editing_ = false;
        keyboard_.close();
        stop_text_input(window_);
        app.menu().suppress(); // the keys typed are no menu input
        remember(app);
        const After then = std::exchange(after_edit_, After::Nothing);
        if (!keep) return;
        if (then == After::JoinCode && !code_.empty()) {
            if (!server_.empty()) join_code(app);
            else if (edit_ != Edit::Server) begin_edit(Edit::Server, After::JoinCode); // then the relay server
        } else if (then == After::JoinAddress && !address_.empty()) {
            join(app);
        }
    }

    // --- lobby page ---

    enum Row {
        kRoster, kCpu, kCourse, kLaps, kGhost, kWear, kRules, kAllowedTires,
        kCar, kColour, kTires, kTuning, kGearbox, kAsm, kTcs, kGo, kKick, kRows
    };
    static constexpr int kRosterVisible = 8;
    static constexpr float kRosterRowH = 14;
    static constexpr UiRect kRosterView{30, 60, 289, kRosterVisible * kRosterRowH};
    float roster_scroll_ = 0;
    Page tires_return_ = Page::Rules;

    static int roster_count(const net::Session& ns) {
        return int(ns.players().size() + ns.settings().cpu.size());
    }
    void clamp_roster_scroll(const net::Session& ns) {
        const float limit = std::max(0, roster_count(ns) - kRosterVisible) * kRosterRowH;
        roster_scroll_ = std::clamp(roster_scroll_, 0.0f, limit);
    }
    void open_tire_rules(App& app) {
        tires_return_ = page_;
        page_ = Page::Tires;
        tires_sel_ = 0;
        pointer_.clear();
        picker_sound(app, "ok");
    }
    static std::string tire_rule_summary(const game::CarRules& rules) {
        if (rules.dirt_course) return "Dirt tires";
        int allowed = 0;
        for (int t = 0; t < game::kTireTypes; ++t) allowed += (rules.tires >> t) & 1;
        return allowed == game::kTireTypes ? "All types" :
            std::to_string(allowed) + " of " + std::to_string(game::kTireTypes) + " types";
    }
    enum LobbyFooter { kFootLeave };

    // Host: the players that can be removed (everyone but us), and their warnings.
    std::vector<const net::Player*> kickable(const net::Session& ns) const {
        std::vector<const net::Player*> out;
        for (const net::Player& p : ns.players())
            if (p.id != 0) out.push_back(&p);
        return out;
    }
    static std::string warnings_of(const net::Session& ns, u8 id) {
        std::string t;
        int n = 0;
        for (const net::Session::FlagRecord& f : ns.flags())
            if (f.suspect == id) {
                ++n;
                if (t.size() < 80) t += (t.empty() ? "" : "; ") + std::string(net::flag_text(f.kind)) + " (seen by " +
                                        (f.reporter_name.empty() ? "?" : f.reporter_name) + ")";
            }
        return n ? std::to_string(n) + (n == 1 ? " warning: " : " warnings: ") + t : "";
    }
    static constexpr int kPowerSteps[] = {0, 200, 250, 300, 350, 400, 450, 500, 600, 700};
    static constexpr int kPowerCount = int(sizeof(kPowerSteps) / sizeof(kPowerSteps[0]));

    // The lobby's rules: the host's own, everyone else's from the host's settings; the course's
    // surface for the arcade classes.
    game::CarRules rules_of(const net::Session& ns) const {
        game::CarRules r = rules_;
        if (!ns.is_host()) {
            const net::Settings& st = ns.settings();
            r.allow_mods = st.allow_mods, r.stock_only = st.stock_only, r.max_ps = st.max_ps;
            r.car_class = st.car_class, r.category = st.category, r.drive = st.drive, r.aspiration = st.aspiration;
            r.tires = st.tires;
            r.stock_settings = st.stock_settings;
        }
        const std::string course = ns.is_host() ? course_label() : ns.course();
        for (const data::Course& c : db_.courses())
            if (c.label == course) r.dirt_course = c.surface == 2;
        return r;
    }

    // What the rules look at for car list entry `index`, built once per car list.
    const game::CarFacts& facts_at(int index) const {
        std::optional<game::CarFacts>& f = facts_[size_t(index)];
        if (!f) f = game::online_car_facts(db_, gt_data(), car_at(index, 0));
        return *f;
    }
    // Entry `index` against the lobby's rules ("" = allowed): the chosen car with its lobby tires and settings; any other with
    // its own settings, on any tire type it has that the rules allow.
    std::string car_problem(const net::Session& ns, int index) const {
        if (index < 0 || size_t(index) >= cars_.size()) return "";
        std::string why;
        if (index == car_sel_) {
            const game::OnlineCar c = lobby_car();
            return game::car_meets_rules(c, lobby_facts(c), rules_of(ns), &why) ? std::string() : why;
        }
        game::CarRules r = rules_of(ns);
        if (!r.dirt_course && allowed_tires(index, r.tires).empty()) return "none of its tires are allowed";
        r.tires = game::kAllTires;
        return game::car_meets_rules(car_at(index, 0), facts_at(index), r, &why) ? std::string() : why;
    }
    // The chosen car's facts with its lobby tires and settings (rebuilt when they change). The key adds the tires and
    // settings: the descriptor carries a disc, mod or arcade car's only after a digest, which lobby_car() has none of.
    const game::CarFacts& lobby_facts(const game::OnlineCar& c) const {
        Bytes key = game::encode_online_car(c);
        key.push_back(u8(c.tires));
        if (c.tune) {
            const std::string s = game::settings_text(*c.tune);
            key.insert(key.end(), s.begin(), s.end());
        }
        if (!lobby_facts_ || lobby_facts_->first != key) lobby_facts_ = {std::move(key), game::online_car_facts(db_, gt_data(), c)};
        return lobby_facts_->second;
    }
    // Entry `index`'s tire types (game::online_tire_choices, found once per car list) that `mask` allows.
    std::vector<int> allowed_tires(int index, u16 mask) const {
        if (index < 0 || size_t(index) >= cars_.size()) return {};
        if (tire_choices_.size() != cars_.size()) tire_choices_.assign(cars_.size(), std::nullopt);
        std::optional<std::vector<int>>& all = tire_choices_[size_t(index)];
        if (!all) all = game::online_tire_choices(db_, car_at(index, 0));
        std::vector<int> out;
        for (int t : *all)
            if (mask & (1u << t)) out.push_back(t);
        return out;
    }
    std::string rule_problem(const net::Session& ns) const { return car_problem(ns, car_sel_); }

    // Another player's car on this machine (game::online_car_here), by its descriptor, and why it is not a legal setup.
    struct Here {
        game::CarHere h = game::CarHere::Ok;
        std::string why;
    };
    const Here& car_here(const Bytes& info) const {
        auto it = here_.find(info);
        if (it != here_.end()) return it->second;
        Here h; // a descriptor this game cannot read: nothing to check
        if (std::optional<game::OnlineCar> oc = game::decode_online_car(info))
            h.h = game::online_car_here(
                db_, program_.get(), *oc,
                [this](const std::string& model) { return app_ && app_->vfs() && app_->vfs()->exists("cars/day/" + model); },
                &h.why);
        return here_[info] = std::move(h);
    }
    bool car_blocked(const net::Session& ns, const net::Player& p) const {
        const Bytes* info = int(p.id) == ns.my_id() ? nullptr : ns.car_info(p.id);
        return info && game::car_here_blocks(car_here(*info).h);
    }
    // Why this machine cannot race the lobby: no exact core here, or the first other player's car that cannot race here
    // ("Bob's car has no model on this disc", "Bob's car is not a legal setup: front spring rate out of range").
    std::string remote_car_problem(const net::Session& ns) const {
        if (!core_problem_.empty()) return core_problem_;
        for (const net::Player& p : ns.players())
            if (car_blocked(ns, p)) {
                const Here& h = car_here(*ns.car_info(p.id));
                return p.name + "'s car " + game::car_here_text(h.h) + (h.why.empty() ? "" : ": " + h.why);
            }
        // The host's CPU cars race here as the host's machine builds them (docs/dev/ONLINE.md "CPU cars").
        if (!ns.is_host())
            for (size_t k = 0; k < ns.settings().cpu.size(); ++k) {
                const Bytes* info = ns.car_info(u8(net::kCpuId + k));
                if (!info) return "Waiting for the host's CPU cars";
                if (const Here& h = car_here(*info); game::car_here_blocks(h.h))
                    return "CPU car " + std::to_string(k + 1) + " " + game::car_here_text(h.h) + (h.why.empty() ? "" : ": " + h.why);
            }
        return {};
    }

    // Ghost above this round trip (0 = always collide).
    static constexpr u16 kGhostMs[] = {0, 80, 100, 150, 200, 300};
    static constexpr int kGhostSteps = int(sizeof(kGhostMs) / sizeof(kGhostMs[0]));
    static std::string ghost_text(u16 ms) { return ms ? "above " + std::to_string(ms) + " ms round trip" : "never (always contact)"; }

    void push_settings() {
        net::Settings st;
        st.course = course_label();
        st.laps = laps_;
        st.allow_mods = rules_.allow_mods;
        st.ghost_ping_ms = ghost_ms_;
        st.stock_only = rules_.stock_only;
        st.max_ps = u16(rules_.max_ps);
        st.car_class = u8(rules_.car_class), st.category = u8(rules_.category);
        st.drive = u8(rules_.drive), st.aspiration = u8(rules_.aspiration);
        cpu_settings(st);
        st.tires = rules_.tires;
        st.tire_wear = tire_wear_;
        st.stock_settings = rules_.stock_settings;
        net::online().set_settings(st);
        if (page_ == Page::Cars && app_) {
            assign_classes();
            car_picker_.refresh(*app_);
        }
    }

    void update_lobby(App& app) {
        const MenuInput& m = app.menu();
        row_pointer(sel_, [&](int row, int h, bool cross) {
            if (row < 0) leave(); // the footer
            else lobby_action(app, row, h, cross);
            return page_ == Page::Lobby;
        }, kRows, nullptr, &roster_scroll_, &kRosterView, 3 * kRosterRowH);
        if (page_ != Page::Lobby) return;
        const net::Session& ns = net::online();
        clamp_roster_scroll(ns);
        const int first = roster_count(ns) > kRosterVisible ? kRoster : kCpu;
        const int last = ns.is_host() ? kKick : kGo;
        const int before = sel_;
        sel_ = std::clamp(sel_, first, last);
        const int rows = last - first + 1;
        sel_ = first + (sel_ - first + m.vertical() + rows) % rows;
        if (sel_ != before) kick_armed_ = false;
        if (m.pressed(PadButton::Triangle)) {
            leave();
            return;
        }
        int h = m.horizontal();
        if (m.pressed(PadButton::L1)) h = -10;
        if (m.pressed(PadButton::R1)) h = 10;
        bool cross = m.pressed(PadButton::Cross);
        if (h || cross) lobby_action(app, sel_, h, cross);
        if (page_ != Page::Lobby) drag_scroll_ = -1;
    }

    void leave() {
        net::online().close();
        to_start();
        status("Left the session", false);
    }

    // Left / Right (`h`, or an arrow) and Cross (or a click) on a lobby row.
    void lobby_action(App& app, int row, int h, bool cross) {
        net::Session& ns = net::online();
        const net::Player* me = ns.my_id() >= 0 ? ns.player(u8(ns.my_id())) : nullptr;
        bool ready = me && me->ready && !ns.is_host();
        switch (row) {
        case kRoster:
            roster_scroll_ += h * kRosterRowH;
            clamp_roster_scroll(ns);
            return;
        case kAllowedTires:
            if (cross) open_tire_rules(app);
            return;
        case kCourse:
            if (!ns.is_host() || courses_.empty()) break;
            if (cross) { // the course page
                course_picker_.open(courses_, course_sel_, [this](const std::string& c) { return course_length(c); });
                page_ = Page::Courses;
                picker_sound(app, "ok");
                break;
            }
            if (!h) break;
            course_sel_ = (course_sel_ + h % int(courses_.size()) + int(courses_.size())) % int(courses_.size());
            push_settings();
            break;
        case kLaps:
            if (!ns.is_host() || !h) break;
            laps_ = std::clamp(laps_ + (h > 0 ? 1 : -1), 1, 99);
            push_settings();
            break;
        case kGhost: {
            if (!ns.is_host() || !h) break;
            int k = 0;
            for (int j = 0; j < kGhostSteps; ++j)
                if (kGhostMs[j] == ghost_ms_) k = j;
            ghost_ms_ = kGhostMs[std::clamp(k + (h > 0 ? 1 : -1), 0, kGhostSteps - 1)];
            push_settings();
            break;
        }
        case kWear:
            if (!ns.is_host() || (!h && !cross)) break;
            tire_wear_ = !tire_wear_;
            push_settings();
            break;
        case kRules: // the rules page (everyone sees it; the host changes it)
            if (!cross) break;
            page_ = Page::Rules;
            rules_sel_ = 0;
            pointer_.clear();
            picker_sound(app, "ok");
            break;
        case kCpu: // the CPU cars' page (everyone sees it; the host changes it); Left / Right: how many
            if (cross) {
                if (!ns.is_host()) sync_cpu_view();
                page_ = Page::Cpu;
                cpu_sel_ = 0;
                cpu_scroll_ = 0;
                drag_scroll_ = -1;
                pointer_.clear();
                picker_sound(app, "ok");
                break;
            }
            if (!ns.is_host() || !h) break;
            cpu_grid_.set_limit(cpu_limit(ns));
            if (cpu_grid_.limit() == 0) break;
            cpu_grid_.set_count(std::clamp(cpu_grid_.shown() + (h > 0 ? 1 : -1), 0, cpu_grid_.limit()));
            push_settings();
            break;
        case kCar:
            if (cars_.empty() || ready) break;
            if (cross) { // the car page
                open_car_picker(app);
                picker_sound(app, "ok");
                break;
            }
            if (!h) break;
            car_sel_ = (car_sel_ + h % int(cars_.size()) + int(cars_.size())) % int(cars_.size());
            paint_ = 0;
            load_tune(app);
            announce_car();
            break;
        case kTires: {
            if (cars_.empty() || ready || (!h && !cross)) break;
            const std::vector<int> ok = allowed_tires(car_sel_, rules_of(ns).tires);
            if (ok.empty()) {
                status("The host allows none of this car's tires", true);
                break;
            }
            // The next allowed type after the car's (Cross steps forward); from a type not allowed, the first or the last.
            const int cur = game::online_car_tires(db_, lobby_car());
            auto at = std::find(ok.begin(), ok.end(), cur);
            int k = at == ok.end() ? (h < 0 ? int(ok.size()) - 1 : 0)
                                   : (int(at - ok.begin()) + (h < 0 ? -1 : 1) + int(ok.size())) % int(ok.size());
            set_lobby_tires(ok[size_t(k)]);
            announce_car();
            break;
        }
        case kTuning:
            if (!cross || cars_.empty()) break;
            if (!game::online_car_tunable(db_, car_at(car_sel_, paint_)) || !game::gt_mode_session()) {
                status("An arcade car races with the arcade's settings", true);
                break;
            }
            page_ = Page::Tuning;
            tune_sel_ = tune_top_ = 0;
            drag_scroll_ = -1;
            pointer_.clear();
            picker_sound(app, "ok");
            break;
        case kColour:
            if (!h || ready || garage_selected()) break; // a garage car keeps its own paint
            paint_ = (paint_ + (h > 0 ? 1 : -1) + paint_count()) % paint_count();
            announce_car();
            break;
        case kGearbox:
            if (h || cross) manual_ = !manual_;
            break;
        case kAsm:
        case kTcs: // our own car's, Ready or not
            if (h || cross) toggle_aid(row == kAsm);
            break;
        case kGo:
            if (!cross) break;
            if (ns.is_host() && ns.relay_wait().waiting) { // in the relay's queue: give up waiting
                ns.cancel_start();
                status("Stopped waiting for the relay server", false);
            } else if (ns.is_host()) {
                // Every car the host can rebuild against the rules (a mod car it lacks: its owner's check).
                std::string rule_breaker;
                for (const net::Player& p : ns.players())
                    if (const Bytes* info = ns.car_info(p.id))
                        if (auto oc = game::decode_online_car(*info)) {
                            std::string why;
                            if (!game::car_meets_rules(*oc, game::online_car_facts(db_, gt_data(), *oc), rules_of(ns), &why))
                                rule_breaker = (int(p.id) == ns.my_id() ? std::string("Your car") : p.name + "'s car") + ": " + why;
                        }
                // The CPU cars too, and room on the course's grid for everyone.
                push_settings(); // (the CPU cars that fit the players there are now)
                if (rule_breaker.empty()) rule_breaker = cpu_rules_problem(ns);
                if (const int slots = grid_size(course_label()); slots > 0 && int(ns.players().size()) > slots)
                    rule_breaker = "This course's grid has room for " + std::to_string(slots) + " cars";
                // And every other player's car must race here as its owner races it.
                std::string not_here = remote_car_problem(ns);
                // Tire wear needs every player's game to know it (an older one would race without it).
                std::string old_game;
                if (tire_wear_)
                    for (const net::Player& p : ns.players())
                        if (!(p.caps & net::kCapTireWear)) old_game = p.name + "'s game is too old for tire wear (they need to update)";
                if (!rule_breaker.empty()) status(rule_breaker, true);
                else if (!old_game.empty()) status(old_game, true);
                else if (!not_here.empty()) status(not_here, true);
                else if (ns.all_ready()) ns.load();
                else status(ns.players().size() < 2 ? "Waiting for players to join" : "Not everyone is ready", true);
            } else if (ns.joined()) {
                std::string why = rule_problem(ns), not_here = remote_car_problem(ns);
                if (!ready && !why.empty()) status("Your car: " + why, true);
                else if (!ready && !not_here.empty()) status(not_here, true);
                else ns.set_ready(!ready);
            }
            break;
        case kKick: {
            if (!ns.is_host()) break;
            std::vector<const net::Player*> k = kickable(ns);
            if (k.empty()) break;
            if (h) {
                kick_sel_ = (kick_sel_ + (h > 0 ? 1 : -1) + int(k.size())) % int(k.size());
                kick_armed_ = false;
            }
            kick_sel_ = std::clamp(kick_sel_, 0, int(k.size()) - 1);
            if (cross) {
                const net::Player* p = k[size_t(kick_sel_)];
                if (!kick_armed_) {
                    kick_armed_ = true;
                    status("Press {Cross} again to remove " + p->name, true);
                } else {
                    std::string name = p->name;
                    ns.kick(p->id);
                    kick_armed_ = false;
                    status("Removed " + name, false);
                }
            }
            break;
        }
        default: break;
        }
        if (row != kGo) remember(app);
    }

    // A player's paint: the colour of paint index `paint` of database car `car` (nullopt = unknown).
    std::optional<u32> paint_rgb(App& app, const std::string& car, int paint) {
        const data::Car* c = db_.car(car);
        if (!c) return std::nullopt;
        Entry e{car, "", db_.model_of(*c), -1, false, {}, 0, {}, {}, 0, {}};
        std::vector<PaintInfo> p = car_picker_.paints(app, e);
        if (paint < 0 || size_t(paint) >= p.size()) return std::nullopt;
        return p[size_t(paint)].rgb;
    }

    void render_roster(App& app, Ui& ui, const net::Session& ns) {
        const int count = roster_count(ns);
        const int humans = int(ns.players().size());
        ui.text(33, 36, "GRID  /  " + std::to_string(humans) + (humans == 1 ? " player" : " players") +
                           "  +  " + std::to_string(ns.settings().cpu.size()) + " CPU", colors::kText);
        ui.text(33, 49, "Driver", colors::kDim);
        ui.text(115, 49, "Car", colors::kDim);
        ui.text(224, 49, "Status", colors::kDim);
        ui.text_right(309, 49, "Link (ms)", colors::kDim);
        clamp_roster_scroll(ns);
        const int first = int(roster_scroll_ / kRosterRowH);
        int index = 0;
        float y = kRosterView.y + 3;
        const int end = first + kRosterVisible;
        auto stripe = [&] {
            if (index % 2) ui.fill_round(28, y - 3, 283, kRosterRowH, 3, kLobbyStripe);
        };
        const game::GtData* gd = gt_data();
        for (const net::Player& p : ns.players()) {
            if (index >= end) break;
            if (index++ < first) continue;
            stripe();
            const bool me = int(p.id) == ns.my_id();
            // Our row: a lighter stripe, not the selection's blue and yellow (the grid's rows are not chosen).
            if (me) ui.fill_round(28, y - 3, 283, kRosterRowH, 3, Color{33, 50, 78});
            ui.text(33, y, Ui::clip(p.name, 62), colors::kText);
            std::string car = p.car;
            for (const Entry& e : cars_)
                if (e.label == p.car && e.garage < 0 && e.arcade.empty()) car = e.name;
            const Bytes* info = ns.car_info(p.id);
            const auto oc = info ? game::decode_online_car(*info) : std::nullopt;
            if (oc) {
                car = oc->name.empty() ? oc->car : oc->name;
                if (oc->kind == game::OnlineCar::Kind::Garage) car = "Garage: " + car;
                if (game::online_car_is_mod(*oc)) car += db_.car(oc->car) ? " (mod)" : " (mod, not installed)";
                if (oc->kind == game::OnlineCar::Kind::Arcade)
                    if (int k = gd ? game::arcade_class_of(*gd, oc->arcade) : 0)
                        car = std::string(game::arcade_class_name(k)) + ": " + car;
            }
            const std::optional<u32> rgb = oc && oc->color ? oc->color : paint_rgb(app, p.car, p.paint);
            if (rgb) draw_paint_chip(ui, 103, y, 8, 8, *rgb, false);
            ui.text(115, y, Ui::clip(car, 105), car_blocked(ns, p) ? colors::kBad : colors::kText); // cannot race here
            if (ns.is_host())
                for (const net::Session::FlagRecord& f : ns.flags())
                    if (f.suspect == p.id) {
                        ui.text(94, y, "!", colors::kBad); // has warnings (details on "Remove a player")
                        break;
                    }
            const char* st = p.id == 0 ? "HOST" : p.ready ? "Ready" : "Waiting";
            const bool confirmed = p.id == 0 || p.ready;
            if (confirmed) ui.fill_round(221, y - 2, Ui::text_width(st) + 6, 13, 3, kGreen.fill);
            ui.text(224, y, st, confirmed ? Color{187, 250, 211} : colors::kDim);
            if (!me) {
                net::Link l = ns.link(p.id);
                if (l.known) {
                    std::string t = std::string(l.direct ? "P2P " : l.relay ? "Relay " : "Host ") +
                                    std::to_string(int(l.rtt_ms + 0.5));
                    u16 gms = ns.settings().ghost_ping_ms;
                    bool ghost = gms && l.rtt_ms > gms;
                    ui.text_right(309, y, Ui::clip(t, 52), ghost ? colors::kBad : l.direct ? colors::kGood : colors::kDim);
                }
            }
            y += kRosterRowH;
        }
        // The host's CPU cars after the players.
        for (const CpuRow& c : cpu_rows(ns, std::max(0, first - humans), std::max(0, end - humans))) {
            index = humans + c.k + 1;
            stripe();
            ui.text(33, y, "CPU " + std::to_string(c.k + 1), colors::kDim);
            if (c.rgb) draw_paint_chip(ui, 103, y, 8, 8, *c.rgb, false);
            ui.text(115, y, Ui::clip(c.car.empty() ? "Loading..." : c.car, 105), c.blocked ? colors::kBad : colors::kText);
            ui.text(224, y, OpponentGrid::skill_name(c.skill, concept_disc()), colors::kDim);
            y += kRosterRowH;
        }
        if (!ns.joined()) ui.text(33, y, "Connecting...", colors::kDim);
        ui.scrollbar(kRosterView, count * kRosterRowH, first * kRosterRowH);
        if (count > kRosterVisible) {
            const std::string range = std::to_string(first + 1) + "-" +
                std::to_string(first + kRosterVisible) + " of " + std::to_string(count);
            draw_row(ui, kRoster, kRosterView.y + kRosterView.h + 5, sel_ == kRoster, "Scroll grid", range, true, true, 196, 312, 0, "", colors::kDim, 23);
        }
    }

    void render_lobby(App& app, Ui& ui, const net::Session& ns) {
        std::string head = ns.via_server() ? (ns.is_host() ? "Hosting" : "Joined")
                           : ns.is_host() ? "Hosting - port " + std::to_string(ns.port())
                                          : "Joined";
        if (!ns.is_host() && ns.rtt_ms() > 0) head += " - ping " + std::to_string(int(ns.rtt_ms())) + " ms";
        // The session code in the header bar, for the host to read out (a click copies it).
        const std::string code = ns.via_server() ? net::format_code(ns.is_host() ? ns.code() : net::normalize_code(code_)) : "";
        themed_header(ui, "ONLINE BATTLE", ns.via_server() ? "" : head, kBlue);
        if (ns.via_server()) {
            float head_right = Ui::kWidth - 12;
            if (code.empty()) {
                ui.text_right(head_right, 6, "getting a code...", colors::kDim);
                head_right -= Ui::text_width("getting a code...") + 12;
            } else {
                const float w = Ui::text_width(code, 2);
                const UiRect r{Ui::kWidth - 20 - w - 76, 1, w + 84, 17};
                const bool hot = hovering(pointer_, r);
                ui.fill_round(r.x, r.y, r.w, r.h, 4, hot ? kBlue.fill : kLobbyPanel);
                ui.frame_round(r.x, r.y, r.w, r.h, 4, 1, hot ? kBlue.edge : kLobbyBorder);
                ui.text(r.x + 7, 6, hot ? "Click to copy" : "SESSION CODE", colors::kDim);
                ui.text_big(r.right() - 7 - w, 2, code, 2, colors::kAccent);
                hits_.add(r, kHitCode);
                head_right = r.x - 10;
            }
            const float head_left = 16 + Ui::text_width("ONLINE BATTLE") + 16;
            if (head_right - head_left > 16) ui.text_right(head_right, 6, Ui::clip(head, head_right - head_left), colors::kDim);
        }
        const net::Player* meP = ns.my_id() >= 0 ? ns.player(u8(ns.my_id())) : nullptr;
        bool ready = meP && meP->ready && !ns.is_host();
        const bool host = ns.is_host();
        std::string course = host ? course_label() : ns.course();
        for (const PickerCourse& e : courses_)
            if (e.label == course) course = e.name;

        constexpr float rules_top = 30, car_top = 137, session_top = 258;
        constexpr float session_row_y = session_top + 20;
        constexpr float session_row_step = 18;
        lobby_panel(ui, {20, 30, 306, 280}, kBlue);
        lobby_panel(ui, {336, rules_top, 284, 101}, kBlue);
        lobby_panel(ui, {336, car_top, 284, 115}, kRed);
        lobby_panel(ui, {336, session_top, 284, 34 + (host ? session_row_step : 0)}, kBlue);
        render_roster(app, ui, ns);
        ui.text(347, rules_top + 5, "RACE RULES", colors::kText);
        ui.text_right(609, rules_top + 5, host ? "Host controls" : "Set by host", colors::kText);
        ui.text(347, car_top + 5, "YOUR CAR", colors::kText);
        ui.text(347, session_top + 4, "SESSION", colors::kText);

        auto preview_card = [&](const UiRect& rect, const char* title, const std::string& name,
                                int row, bool interactive, const MenuTint& tint) {
            const bool hot = interactive && (sel_ == row || hovering(pointer_, rect));
            ui.fill_round(rect.x, rect.y, rect.w, rect.h, 4, hot ? tint.fill : kLobbyStripe);
            ui.frame_round(rect.x, rect.y, rect.w, rect.h, 4, 1, hot ? tint.edge : kLobbyBorder);
            ui.text(rect.x + 7, rect.y + 5, title, hot ? colors::kText : colors::kDim);
            ui.text(rect.x + 7, rect.bottom() - 13, Ui::clip(name, rect.w - 14), colors::kText);
            if (interactive) hits_.add(rect, kHitRow, row);
            return SDL_FRect{rect.x + 4, rect.y + 17, rect.w - 8, rect.h - 32};
        };
        if (!course.empty()) {
            const SDL_FRect still = preview_card({28, 193, 130, 81}, "COURSE", course, kCourse, host, kBlue);
            const std::string label = host ? course_label() : ns.course();
            if (!art_.course_still(app, label, still, true))
                art_.course_icon(app, label, still);
        }
        if (!cars_.empty()) {
            const Entry& car = cars_[size_t(car_sel_)];
            const SDL_FRect view = preview_card({164, 193, 148, 81}, "YOUR CAR", car.name, kCar, !ready, kRed);
            const int paint = car.garage >= 0 ? car.paint : paint_;
            if (!lobby_preview_.draw(app, view, db_, car, paint, art_))
                if (!art_.car_icon(app, car_icon_name(car), view))
                    art_.car_icon(app, car.label, view);
        }

        constexpr float personal_y = car_top + 18;
        constexpr float row_height = 14;
        constexpr float value_x = 461;
        std::string detail;
        Color detail_color = colors::kDim;
        auto row = [&](int r, const std::string& label, const std::string& value, bool enabled, bool arrows,
                       float indent = 0, const std::string& hint = {}, Color hint_color = colors::kDim) {
            const float y = r == kCpu ? 287 : r < kCar ? rules_top + 18 + row_height * (r - kCourse) :
                            r < kGo ? personal_y + row_height * (r - kCar) : session_row_y + session_row_step * (r - kGo);
            const float left = r == kCpu ? 26 : r >= kGo ? 342 : 340;
            const bool opens = enabled && (r == kRules || r == kAllowedTires || r == kTuning);
            const float right = r == kCpu ? 312 : r >= kGo ? 614 : 616;
            draw_row(ui, r, y, r == sel_, label, value, enabled, arrows, r == kCpu ? 153 : value_x, right,
                     indent, opens ? ">" : "", r == sel_ ? colors::kAccent : colors::kDim, left);
            if (r == sel_ && !hint.empty()) detail = hint, detail_color = hint_color;
        };
        row(kCpu, host ? "Manage CPU cars" : "View CPU cars", cpu_summary(ns), true, host && cpu_limit(ns) > 0, 0,
            host ? "{Cross}: edit lineup   {Left/Right}: remove / add CPU cars" : "{Cross}: view lineup");
        row(kCourse, "Course", course, host, host, 0, host ? "({Cross}: course page)" : "");
        row(kLaps, "Laps", std::to_string(host ? laps_ : ns.laps()), host, host);
        u16 gms = host ? ghost_ms_ : ns.settings().ghost_ping_ms;
        row(kGhost, "Ghost cars", ghost_text(gms), host, host);
        const game::CarRules lobby_rules = rules_of(ns);
        const bool wear = host ? tire_wear_ : ns.settings().tire_wear;
        row(kWear, "Tire wear", wear ? "On" : "Off", host, host, 0,
            wear && lobby_rules.dirt_course ? "(none on dirt courses)" : wear ? "(pit for fresh tires)" : "");
        game::CarRules car_restrictions = lobby_rules;
        car_restrictions.tires = game::kAllTires; // the next row shows the tire restrictions
        const std::string car_rules = game::car_rules_summary(car_restrictions);
        row(kRules, "Car rules", car_rules, true, false, 0, car_rules +
            (host ? "   {Cross}: edit car rules" : "   {Cross}: view car rules"));
        row(kAllowedTires, "Allowed tires", tire_rule_summary(lobby_rules), true, false, 0,
            host ? "{Cross}: set lobby tire restrictions" : "{Cross}: view lobby tire restrictions");
        std::string problem = ns.joined() ? rule_problem(ns) : "";
        std::string car_warning = problem; // shown on the YOUR CAR bar whatever row is chosen
        if (cars_.empty()) row(kCar, "Change car", "-", false, false);
        else {
            const Entry& e = cars_[size_t(car_sel_)];
            row(kCar, "Change car", entry_name(e), !ready, !ready, 0, problem.empty() ?
                (ready ? "Unready to change your car" : "{Cross}: choose a car") : problem,
                problem.empty() ? colors::kDim : colors::kBad);
        }
        {
            std::vector<PaintInfo> pal = cars_.empty() ? std::vector<PaintInfo>{} : car_picker_.paints(app, cars_[size_t(car_sel_)]);
            int cur = garage_selected() ? 0 : std::clamp(paint_, 0, std::max(0, int(pal.size()) - 1));
            float ry = personal_y + row_height * (kColour - kCar);
            bool arrows = !ready && !garage_selected();
            std::string pname = pal.empty() ? "" : pal[size_t(cur)].name;
            if (garage_selected()) row(kColour, "Colour", (pname.empty() ? "" : pname + "  ") + "(the garage car's own)", false, false, 26);
            else
                row(kColour, "Colour",
                    (pname.empty() ? "" : pname + "  ") + std::to_string(paint_ + 1) + " of " + std::to_string(paint_count()),
                    !ready, arrows, 26);
            if (!pal.empty()) draw_paint_chip(ui, value_x + (arrows ? 12 : 0), ry - 1, 18, 9, pal[size_t(cur)].rgb, false);
        }
        if (cars_.empty()) {
            row(kTires, "My tires", "-", false, false);
            row(kTuning, "Car setup", "-", false, false);
        } else {
            const game::OnlineCar c = lobby_car();
            const game::CarFacts& f = lobby_facts(c);
            std::string tires = f.tires >= 0 ? game::tire_type_name(f.tires) : "?";
            if (f.tires_rear >= 0 && f.tires_rear != f.tires)
                tires = std::string(game::tire_type_name(f.tires)) + " / " + game::tire_type_name(f.tires_rear) + " (rear)";
            const bool tire_ok = lobby_rules.dirt_course || [&] {
                for (int t : {f.tires, f.tires_rear})
                    if (t >= 0 && !(lobby_rules.tires & (1u << t))) return false;
                return true;
            }();
            row(kTires, "My tires", tires, !ready, !ready, 0,
                lobby_rules.dirt_course ? "Every car uses dirt tires on this course" : !tire_ok ? "These tires are restricted by the host" :
                ready ? "Unready to change your tires" : "{Left/Right}: choose among the allowed tires for your car",
                tire_ok ? colors::kDim : colors::kBad);
            const bool tunable = game::online_car_tunable(db_, c);
            if (car_warning.empty() && !tire_ok) car_warning = "These tires are not allowed here";
            if (car_warning.empty() && tunable && lobby_rules.stock_settings && f.settings_changed)
                car_warning = "The host allows stock settings only";
            row(kTuning, "Car setup", tunable ? tuning_text(c) : "the arcade's", tunable, false, 0,
                !tunable                         ? ""
                : lobby_rules.stock_settings && f.settings_changed ? "the host allows stock settings only"
                                                                   : "({Cross}: set up the car)",
                lobby_rules.stock_settings && f.settings_changed ? colors::kBad : colors::kDim);
        }
        row(kGearbox, "Transmission", manual_ ? "Manual" : "Automatic", true, true);
        row(kAsm, "Stability (ASM)", asm_on_ ? "On" : "Off", true, true);
        row(kTcs, "Traction (TCS)", tcs_on_ ? "On" : "Off", true, true);
        // "Relay busy: 2nd in line, about 3 min" while the race waits for the relay's link slots.
        std::string wait = net::relay_wait_text(ns.relay_wait());
        const std::string not_here = ns.joined() ? remote_car_problem(ns) : "";
        if (!wait.empty())
            row(kGo, host ? "Cancel start" : ready ? "Unready" : "Ready",
                wait, true, false, 0, wait + " - the race starts by itself");
        else
            row(kGo, host ? "Start race" : ready ? "Unready" : "Ready",
                host ? (ns.all_ready() ? "Everyone is ready" : "Waiting for players") :
                       ready ? "Waiting for host" : "", ns.joined() && (!host || ns.all_ready()), false);
        if (host) {
            std::vector<const net::Player*> k = kickable(ns);
            if (k.empty()) row(kKick, "Remove a player", "(nobody else here)", false, false);
            else {
                const net::Player* p = k[size_t(std::clamp(kick_sel_, 0, int(k.size()) - 1))];
                row(kKick, kick_armed_ ? "Confirm removal" : "Remove a player", p->name, true, true, 0, warnings_of(ns, p->id));
            }
        }
        // The car's problem: a short mark on the YOUR CAR bar whatever row is chosen, the reason below while one of
        // its rows is (or no row has a hint of its own).
        if (!car_warning.empty()) {
            ui.text_right(609, car_top + 5, "! Not allowed in this lobby", Color{255, 196, 196}); // (kBad is lost on the red bar)
            if (sel_ >= kCar && sel_ <= kTcs) detail = car_warning, detail_color = colors::kBad;
        }
        if (!not_here.empty()) detail = not_here, detail_color = colors::kBad;
        else if (!car_warning.empty() && detail.empty()) detail = car_warning, detail_color = colors::kBad;
        if (sel_ == kRoster && roster_count(ns) > kRosterVisible && detail.empty())
            detail = "{Left/Right}: scroll grid   {L1}/{R1}: jump ten rows";
        if (downloading_.empty() && !detail.empty())
            ui.text_center(316, Ui::clip(detail, 600), detail_color);
        footer_actions(ui, "{Up/Down}: choose   {Left/Right}: change   {Cross}: confirm", {{"{Triangle}: leave", kFootLeave}}, hits_,
                       kHitFooter, pointer_);
        ui.fill(0, ui.height() - 16, ui.width(), 1, kLobbyBorder);
    }

    // --- rules page ---

    enum RulesRow { kRMods, kRTuning, kRSettings, kRTires, kRClass, kRCategory, kRDrive, kRAspiration, kRPower, kRReset, kRBack, kRRows };
    static constexpr float kRulesY = 52, kRulesH = 18;
    enum RulesFooter { kFootRulesBack };
    int rules_sel_ = 0;

    void update_rules(App& app) {
        const MenuInput& m = app.menu();
        bool back = false; // the pointer's right button too (it only leaves this page)
        row_pointer(rules_sel_, [&](int row, int h, bool cross) {
            if (row < 0) row = kRBack, cross = true; // the footer: back
            rules_action(app, row, h, cross);
            return page_ == Page::Rules;
        }, kRRows, &back);
        if (page_ != Page::Rules) return;
        rules_sel_ = (rules_sel_ + m.vertical() + kRRows) % kRRows;
        if (back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return rules_action(app, kRBack, 0, true);
        int h = m.horizontal();
        bool cross = m.pressed(PadButton::Cross);
        if (h || cross) rules_action(app, rules_sel_, h, cross);
    }

    // Left / Right (or an arrow) and Cross (or a click) on a rules row; only the host changes them.
    void rules_action(App& app, int row, int h, bool cross) {
        net::Session& ns = net::online();
        if (row == kRBack) {
            if (!cross) return;
            page_ = Page::Lobby;
            sel_ = kRules;
            pointer_.clear();
            picker_sound(app, "cancel");
            return;
        }
        if (row == kRTires) { // the tire types' page (everyone sees it; the host changes it)
            if (cross) open_tire_rules(app);
            return;
        }
        if (!ns.is_host() || (!h && !cross)) return;
        const int step = h ? (h > 0 ? 1 : -1) : 1; // Cross steps forward
        auto cycle = [&](int& v, int n) { v = (v + step + n + 1) % (n + 1); };
        game::CarRules& r = rules_;
        switch (row) {
        case kRMods: r.allow_mods = !r.allow_mods; break;
        case kRTuning: r.stock_only = !r.stock_only; break;
        case kRSettings: r.stock_settings = !r.stock_settings; break;
        case kRClass: cycle(r.car_class, game::kArcadeClasses); break;
        case kRCategory: cycle(r.category, game::kCategoryRules); break;
        case kRDrive: cycle(r.drive, game::kDriveRules); break;
        case kRAspiration: cycle(r.aspiration, game::kAspirationRules); break;
        case kRPower: {
            int k = 0;
            for (int j = 0; j < kPowerCount; ++j)
                if (kPowerSteps[j] == r.max_ps) k = j;
            r.max_ps = kPowerSteps[std::clamp(k + step, 0, kPowerCount - 1)];
            break;
        }
        case kRReset:
            if (!cross) return;
            r = game::CarRules{};
            break;
        default: return;
        }
        picker_sound(app, "cursor");
        push_settings();
        remember(app);
    }

    void render_rules(Ui& ui, const net::Session& ns) {
        const bool host = ns.is_host();
        ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
        themed_header(ui, "CAR RULES", host ? "Which cars may race in your lobby" : "The host sets them", kRed);
        const game::CarRules r = rules_of(ns);
        ui.text(24, 30, host ? "Every player's car must meet these rules before Ready and the start."
                             : "Your car must meet these rules before you can be ready.",
                colors::kDim);
        const char* labels[kRRows] = {"Mod cars", "Tuned cars", "Car settings", "Tires", "Class", "Type", "Drivetrain",
                                      "Aspiration", "Power limit", "Any car", "Back to the lobby"};
        auto value = [&](int row) -> std::string {
            switch (row) {
            case kRMods: return r.allow_mods ? "allowed (others are offered the download)" : "not allowed";
            case kRTuning: return r.stock_only ? "stock cars only (no tuned garage cars)" : "allowed";
            case kRSettings: return r.stock_settings ? "stock settings only" : "allowed";
            case kRTires: {
                int n = 0;
                for (int t = 0; t < game::kTireTypes; ++t) n += (r.tires >> t) & 1;
                return (n == game::kTireTypes ? std::string("all") : std::to_string(n) + " of " + std::to_string(game::kTireTypes)) +
                       (host ? "  ({Cross}: choose)" : "  ({Cross}: see them)");
            }
            case kRClass: return r.car_class ? game::arcade_class_name(r.car_class) + std::string(" only") : "any";
            case kRCategory: return game::category_rule_name(r.category) + std::string(r.category ? " only" : "");
            case kRDrive: return game::drive_rule_name(r.drive) + std::string(r.drive ? " only" : "");
            case kRAspiration: return game::aspiration_rule_name(r.aspiration) + std::string(r.aspiration ? " only" : "");
            case kRPower: return r.max_ps ? "at most " + std::to_string(r.max_ps) + " PS" : "no limit";
            case kRReset: return host ? "({Cross}: clear every rule)" : "";
            default: return "";
            }
        };
        static const char* const kHelp[kRRows] = {
            "Cars added by mods. Players who lack one are offered it.",
            "GT Mode garage cars with parts off the stock car's (GT3's own test). Tires count apart.",
            "Settings off the stock ones the car's parts give (GT Mode's settings, or changed in the lobby).",
            "The tire types players may choose. On dirt courses every car races on dirt tires.",
            "",
            "Production cars, or the race and rally cars (as GT3's own events tell them apart).",
            "The car's drivetrain.",
            "NA engines, or turbocharged ones.",
            "Peak power at the crank, from the car as it is built (garage parts and engine wear count).",
            "",
            ""};
        for (int i = 0; i < kRRows; ++i) {
            const bool setting = i < kRReset && i != kRTires;
            const float y = kRulesY + float(i) * kRulesH + (i >= kRReset ? 6 : 0);
            draw_row(ui, i, y, i == rules_sel_, labels[i], value(i), host || i == kRBack || i == kRTires, host && setting, 160, 620);
        }
        const float y = kRulesY + float(kRRows) * kRulesH + 14;
        if (kHelp[rules_sel_][0]) ui.text(36, y, Ui::clip(kHelp[rules_sel_], 580), colors::kDim);
        if (r.dirt_course)
            ui.text(36, y + 14, "A dirt course: of the classes, only the rally cars (as the arcade's class page).", colors::kDim);
        // Your cars under these rules.
        if (!cars_.empty() && ns.joined()) {
            int allowed = 0;
            for (size_t i = 0; i < cars_.size(); ++i) allowed += car_problem(ns, int(i)).empty();
            std::string why = rule_problem(ns);
            ui.text(36, y + 32, std::to_string(allowed) + " of your " + std::to_string(cars_.size()) + " cars are allowed.",
                    colors::kText);
            ui.text(36, y + 46, "Your car: " + Ui::clip(entry_name(cars_[size_t(car_sel_)]), 300) +
                                    (why.empty() ? std::string(" - allowed") : " - " + why),
                    why.empty() ? colors::kGood : colors::kBad);
        }
        footer_actions(ui, host ? "{Up/Down}: choose   {Left/Right}: change" : "{Up/Down}: choose",
                       {{"{Triangle}: back to the lobby", kFootRulesBack}}, hits_, kHitFooter, pointer_);
    }

    // --- tire types page (the rules' allowed tires) ---

    enum TiresRow { kTAll = game::kTireTypes, kTBack, kTRows };
    int tires_sel_ = 0;

    void update_tires_page(App& app) {
        const MenuInput& m = app.menu();
        bool back = false;
        row_pointer(tires_sel_, [&](int row, int h, bool cross) {
            if (row < 0) row = kTBack, cross = true; // the footer: back
            tires_action(app, row, h, cross);
            return page_ == Page::Tires;
        }, kTRows, &back);
        if (page_ != Page::Tires) return;
        tires_sel_ = (tires_sel_ + m.vertical() + kTRows) % kTRows;
        if (back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return tires_action(app, kTBack, 0, true);
        int h = m.horizontal();
        bool cross = m.pressed(PadButton::Cross);
        if (h || cross) tires_action(app, tires_sel_, h, cross);
    }

    void tires_action(App& app, int row, int h, bool cross) {
        net::Session& ns = net::online();
        if (row == kTBack) {
            if (!cross) return;
            page_ = tires_return_;
            rules_sel_ = kRTires;
            pointer_.clear();
            picker_sound(app, "cancel");
            return;
        }
        if (!ns.is_host() || (!h && !cross)) return;
        if (row == kTAll) {
            if (!cross) return;
            rules_.tires = game::kAllTires;
        } else if (row >= 0 && row < game::kTireTypes) {
            rules_.tires ^= u16(1u << row);
        } else {
            return;
        }
        picker_sound(app, "cursor");
        push_settings();
        remember(app);
    }

    void render_tires_page(Ui& ui, const net::Session& ns) {
        const bool host = ns.is_host();
        ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
        themed_header(ui, "ALLOWED TIRES", host ? "Which tires players may choose" : "The host sets them", kRed);
        const game::CarRules r = rules_of(ns);
        ui.text(24, 30, r.dirt_course ? "A dirt course: every car races on dirt tires, whatever is chosen here."
                                      : "Every player's car must race on allowed tires before Ready and the start.",
                colors::kDim);
        std::vector<int> mine;
        if (!cars_.empty()) mine = allowed_tires(car_sel_, game::kAllTires);
        const int cur = cars_.empty() ? -1 : lobby_facts(lobby_car()).tires;
        for (int i = 0; i < kTRows; ++i) {
            const float y = kRulesY + float(i) * kRulesH + (i >= kTAll ? 6 : 0);
            std::string value, hint;
            if (i < game::kTireTypes) {
                value = (r.tires >> i) & 1 ? "allowed" : "not allowed";
                if (i == cur) hint = "your car's";
                else if (std::find(mine.begin(), mine.end(), i) != mine.end()) hint = "your car has them";
            } else if (i == kTAll) {
                value = host ? "({Cross}: allow every tire type)" : "";
            }
            const char* label = i < game::kTireTypes ? game::tire_type_name(i) : i == kTAll ? "All tires" : tires_return_ == Page::Lobby ? "Back to the lobby" : "Back to the rules";
            draw_row(ui, i, y, i == tires_sel_, label, value, host || i == kTBack, host && i < game::kTireTypes, 250, 620, 0, hint);
        }
        footer_actions(ui, host ? "{Up/Down}: choose   {Left/Right} or {Cross}: allow or not" : "{Up/Down}: choose",
                       {{tires_return_ == Page::Lobby ? "{Triangle}: back to the lobby" : "{Triangle}: back to the rules", 0}}, hits_, kHitFooter, pointer_);
    }

    // --- the car's settings page (docs/dev/ONLINE.md "Tires and settings") ---

    struct TuneItem {
        const char* label;
        const char* item; // the GT Mode settings page's slider (game::slider_range)
        const char* cls;  // its value widget (game::setting_text)
    };
    static const std::vector<TuneItem>& tune_items() {
        static const std::vector<TuneItem> k = {
            {"Spring rate (front)", "slider_rate_f", "spring_rate_f"},
            {"Spring rate (rear)", "slider_rate_r", "spring_rate_r"},
            {"Ride height (front)", "slider_height_f", "spring_height_f"},
            {"Ride height (rear)", "slider_height_r", "spring_height_r"},
            {"Shock absorbers (front)", "slider_damper_f", "spring_damper_f"},
            {"Shock absorbers (rear)", "slider_damper_r", "spring_damper_r"},
            {"Bound (front)", "slider_bound_f", "spring_bound_f"},
            {"Bound (rear)", "slider_bound_r", "spring_bound_r"},
            {"Rebound (front)", "slider_rebound_f", "spring_rebound_f"},
            {"Rebound (rear)", "slider_rebound_r", "spring_rebound_r"},
            {"Camber (front)", "slider_camber_f", "spring_camber_f"},
            {"Camber (rear)", "slider_camber_r", "spring_camber_r"},
            {"Toe (front)", "slider_toe_f", "spring_toe_f"},
            {"Toe (rear)", "slider_toe_r", "spring_toe_r"},
            {"Stabilizers (front)", "slider_stabilizer_f", "spring_stabilizer_f"},
            {"Stabilizers (rear)", "slider_stabilizer_r", "spring_stabilizer_r"},
            {"Brake balance (front)", "slider_brake_f", "spring_brake_f"},
            {"Brake balance (rear)", "slider_brake_r", "spring_brake_r"},
            {"LSD initial torque (front)", "slider_lsd_init_f", "lsd_int_f"},
            {"LSD initial torque (rear)", "slider_lsd_init_r", "lsd_int_r"},
            {"LSD acceleration (front)", "slider_lsd_accl_f", "lsd_acl_f"},
            {"LSD acceleration (rear)", "slider_lsd_accl_r", "lsd_acl_r"},
            {"LSD braking (front)", "slider_lsd_decl_f", "lsd_dec_f"},
            {"LSD braking (rear)", "slider_lsd_decl_r", "lsd_dec_r"},
            {"AYC", "slider_elec_aycc", "elec_aycc"},
            {"Final gear", "slider_gear_ratio_final", "gear_ratio_final"},
            {"Auto setting", "slider_gear_auto_level", "gear_ratio_auto"},
            {"1st gear", "slider_gear_ratio_1", "gear_ratio_1"},
            {"2nd gear", "slider_gear_ratio_2", "gear_ratio_2"},
            {"3rd gear", "slider_gear_ratio_3", "gear_ratio_3"},
            {"4th gear", "slider_gear_ratio_4", "gear_ratio_4"},
            {"5th gear", "slider_gear_ratio_5", "gear_ratio_5"},
            {"6th gear", "slider_gear_ratio_6", "gear_ratio_6"},
            {"7th gear", "slider_gear_ratio_7", "gear_ratio_7"},
            {"Downforce (front)", "slider_aero_f", "aero_f"},
            {"Downforce (rear)", "slider_aero_r", "aero_r"},
            {"ASM", "slider_elec_ascc", "elec_ascc"},
            {"TCS", "slider_elec_tcsc", "elec_tcsc"},
            {"VCD (front torque)", "slider_elec_vcdc", "elec_vcdc"},
        };
        return k;
    }
    static constexpr int kTuneVisible = 16;  // rows on screen (above the status line)
    static constexpr float kTuneY = 52, kTuneH = 15;
    int tune_sel_ = 0, tune_top_ = 0;

    // The chosen car for the settings page as GT Mode's settings pages take it: `real` as it comes (a garage car's own setup,
    // else its stock settings) on its lobby tires, `work` with its lobby settings.
    bool tuning_cars(game::GarageCar& real, game::GarageCar& work) const {
        if (cars_.empty()) return false;
        const game::OnlineCar& lc = lobby_car();
        if (!game::online_car_tunable(db_, lc)) return false;
        const std::optional<std::array<u64, 27>> parts = game::online_car_parts(db_, lc);
        if (!parts) return false;
        // The car's own settings: a garage car's, else the parts' stock ones.
        const game::OnlineCar own = car_at(car_sel_, paint_);
        const sim::CarSettings settings = own.kind == game::OnlineCar::Kind::Garage ? own.settings
                                                                                    : sim::stock_settings(db_, lc.car, *parts);
        real = {};
        const Entry& e = cars_[size_t(car_sel_)];
        if (e.garage >= 0)
            if (game::GtModeSession* gs = game::gt_mode_session(); gs && size_t(e.garage) < gs->gt().state().garage.size())
                real = gs->gt().state().garage[size_t(e.garage)];
        real.car = lc.car, real.parts = *parts, real.settings = settings;
        work = real;
        if (lobby_tune_) work.settings = *lobby_tune_;
        return true;
    }
    // The settings page's rows: the sliders the car's parts open (as GT Mode's pages), then stock settings, the garage car's
    // own (a garage car) and back.
    enum TuneAction { kTuneStock = -1, kTuneGarage = -2, kTuneBack = -3 };
    std::vector<int> tune_rows(const game::GarageCar& real, const game::GarageCar& work) const {
        std::vector<int> out;
        if (game::GtModeSession* gs = game::gt_mode_session()) {
            const std::vector<TuneItem>& items = tune_items();
            for (size_t i = 0; i < items.size(); ++i) {
                if (!game::slider_enabled(gs->gt(), real, items[i].item)) continue;
                const std::optional<game::SliderRange> r = game::slider_range(gs->gt(), real, work, items[i].item);
                const std::optional<std::string> t = game::setting_text(gs->gt(), real, work, items[i].cls);
                if (r && !r->fixed() && t && *t != "----") out.push_back(int(i));
            }
        }
        out.push_back(kTuneStock);
        if (cars_[size_t(car_sel_)].garage >= 0) out.push_back(kTuneGarage);
        out.push_back(kTuneBack);
        return out;
    }

    void update_tuning(App& app) {
        const MenuInput& m = app.menu();
        game::GarageCar real, work;
        if (!tuning_cars(real, work)) return close_tuning(app);
        const std::vector<int> rows = tune_rows(real, work);
        const int n = int(rows.size());
        tune_sel_ = std::clamp(tune_sel_, 0, n - 1);
        bool back = false;
        // A drag or the wheel moves the list by rows (the chosen row stays on screen).
        float scroll = float(tune_top_) * kTuneH;
        const float scroll_before = scroll;
        row_pointer(tune_sel_, [&](int row, int h, bool cross) {
            if (row < 0) row = n - 1, cross = true; // the footer: back
            tune_action(app, rows[size_t(row)], h, cross);
            return page_ == Page::Tuning;
        }, n, &back, &scroll, nullptr, 3 * kTuneH);
        if (page_ != Page::Tuning) return;
        if (scroll != scroll_before) {
            tune_top_ = std::clamp(int(scroll / kTuneH + 0.5f), 0, std::max(0, n - kTuneVisible));
            tune_sel_ = std::clamp(tune_sel_, tune_top_, std::min(n, tune_top_ + kTuneVisible) - 1);
        }
        tune_sel_ = (tune_sel_ + m.vertical() + n) % n;
        if (back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return close_tuning(app);
        int h = m.horizontal();
        if (m.pressed(PadButton::L1)) h = -10;
        if (m.pressed(PadButton::R1)) h = 10;
        const bool cross = m.pressed(PadButton::Cross);
        if (h || cross) tune_action(app, rows[size_t(tune_sel_)], h, cross);
    }

    void close_tuning(App& app) {
        page_ = Page::Lobby;
        sel_ = kTuning;
        pointer_.clear();
        picker_sound(app, "cancel");
    }

    // Left / Right on a slider row moves it (L1 / R1 by ten), Cross on the other rows does them.
    void tune_action(App& app, int row, int h, bool cross) {
        if (row == kTuneBack) {
            if (cross) close_tuning(app);
            return;
        }
        net::Session& ns = net::online();
        const net::Player* me = ns.my_id() >= 0 ? ns.player(u8(ns.my_id())) : nullptr;
        if (me && me->ready && !ns.is_host()) return; // Ready: the car is fixed
        game::GtModeSession* gs = game::gt_mode_session();
        game::GarageCar real, work;
        if (!gs || !tuning_cars(real, work)) return;
        if (row == kTuneStock || row == kTuneGarage) {
            if (!cross) return;
            if (row == kTuneStock) work.settings = sim::stock_settings(db_, real.car, real.parts);
            else work.settings = real.settings;
        } else {
            if (!h || row < 0 || size_t(row) >= tune_items().size()) return;
            const char* item = tune_items()[size_t(row)].item;
            const std::optional<game::SliderRange> r = game::slider_range(gs->gt(), real, work, item);
            if (!r || r->fixed()) return;
            const int v = std::clamp(r->value + h, r->lo(), r->hi());
            if (v == r->value || !game::slider_set(gs->gt(), real, work, item, v, "")) return;
        }
        // The car's own settings again: nothing to send or keep.
        if (game::settings_text(work.settings) == game::settings_text(real.settings)) lobby_tune_.reset();
        else lobby_tune_ = work.settings;
        picker_sound(app, "cursor");
        announce_car();
        remember(app);
    }

    void render_tuning(Ui& ui, const net::Session& ns) {
        ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
        game::GtModeSession* gs = game::gt_mode_session();
        game::GarageCar real, work;
        if (!gs || !tuning_cars(real, work)) return;
        const Entry& e = cars_[size_t(car_sel_)];
        themed_header(ui, "CAR SETTINGS", entry_name(e), kRed);
        const net::Player* me = ns.my_id() >= 0 ? ns.player(u8(ns.my_id())) : nullptr;
        const bool ready = me && me->ready && !ns.is_host();
        ui.text(24, 30, ready ? "You are ready: the car is fixed until you press Ready again."
                        : e.garage >= 0 ? "For online races only: the garage car keeps its own settings."
                                        : "For online races only.",
                colors::kDim);
        const std::vector<int> rows = tune_rows(real, work);
        const int n = int(rows.size());
        tune_sel_ = std::clamp(tune_sel_, 0, n - 1);
        if (tune_sel_ < tune_top_) tune_top_ = tune_sel_;
        if (tune_sel_ >= tune_top_ + kTuneVisible) tune_top_ = tune_sel_ - kTuneVisible + 1;
        tune_top_ = std::clamp(tune_top_, 0, std::max(0, n - kTuneVisible));
        const sim::CarSettings stock = sim::stock_settings(db_, real.car, real.parts);
        for (int i = tune_top_; i < n && i < tune_top_ + kTuneVisible; ++i) {
            const float y = kTuneY + float(i - tune_top_) * kTuneH + (rows[size_t(i)] < 0 ? 6 : 0);
            const int row = rows[size_t(i)];
            if (row == kTuneStock) {
                const bool is = game::settings_text(work.settings) == game::settings_text(stock);
                draw_row(ui, i, y, i == tune_sel_, "Stock settings", is ? "(these are)" : "({Cross}: back to them)", !ready, false, 250, 620);
            } else if (row == kTuneGarage) {
                const bool is = !lobby_tune_;
                draw_row(ui, i, y, i == tune_sel_, "The garage car's settings", is ? "(these are)" : "({Cross}: back to them)", !ready,
                         false, 250, 620);
            } else if (row == kTuneBack) {
                draw_row(ui, i, y, i == tune_sel_, "Back to the lobby", "", true, false, 250, 620);
            } else {
                const TuneItem& t = tune_items()[size_t(row)];
                std::string v = game::setting_text(gs->gt(), real, work, t.cls).value_or("-");
                // The game's degree sign (its text encoding's) is not in the UI font.
                for (size_t k; (k = v.find("\xA1\xEB")) != std::string::npos;) v.replace(k, 2, " deg");
                draw_row(ui, i, y, i == tune_sel_, t.label, v, !ready, !ready, 250, 620);
            }
        }
        if (n > kTuneVisible)
            ui.text_right(Ui::kWidth - 24, kTuneY + float(kTuneVisible) * kTuneH + 8,
                          std::to_string(tune_top_ + 1) + "-" + std::to_string(std::min(n, tune_top_ + kTuneVisible)) + " of " +
                              std::to_string(n),
                          colors::kDim);
        if (rows.size() <= 3)
            ui.text(36, kTuneY + float(n) * kTuneH + 14, "This car's parts have no adjustable settings.", colors::kDim);
        if (rules_of(ns).stock_settings && game::settings_text(work.settings) != game::settings_text(stock))
            ui.text(36, kTuneY + float(std::min(n, kTuneVisible)) * kTuneH + 24, "The host allows stock settings only.", colors::kBad);
        footer_actions(ui, "{Up/Down}: choose   {Left/Right}: change   {L1}/{R1}: by ten", {{"{Triangle}: back to the lobby", 0}}, hits_,
                       kHitFooter, pointer_);
    }

    // --- the car's lobby tires and settings, kept per car ([online_tune]) ---

    // The config key of entry `index`: "garage3.r34_gtr_v_99", "arcade.nsx_s_zero_97_290", else its label.
    std::string tune_key(int index) const {
        if (index < 0 || size_t(index) >= cars_.size()) return {};
        const Entry& e = cars_[size_t(index)];
        if (e.garage >= 0) return "garage" + std::to_string(e.garage) + "." + e.label;
        if (!e.arcade.empty()) return "arcade." + e.arcade;
        return e.label;
    }

    // The chosen car's tires and settings as last kept ("tires=7;settings=..."): dropped when the car no longer has those
    // tires, or those settings are not ones GT Mode can give it now (a garage car changed since).
    void load_tune(App& app) {
        lobby_tires_ = -1;
        lobby_tune_.reset();
        if (cars_.empty()) return;
        const std::string v = app.config().get("online_tune", tune_key(car_sel_)).value_or("");
        for (std::string_view part : split(v, ';')) {
            const std::string kv(trim(part));
            if (kv.rfind("tires=", 0) == 0) {
                game::OnlineCar c = car_at(car_sel_, paint_);
                const int t = std::atoi(kv.c_str() + 6);
                if (game::set_online_car_tires(db_, c, t)) lobby_tires_ = t;
            } else if (kv.rfind("settings=", 0) == 0) {
                lobby_tune_ = game::settings_from_text(kv.substr(9));
            }
        }
        if (lobby_tune_) {
            game::OnlineCar c = lobby_car();
            if (!game::online_car_facts(db_, gt_data(), c).setup.empty()) {
                LOG_INFO("Online: the kept settings for %s no longer fit it", tune_key(car_sel_).c_str());
                lobby_tune_.reset();
            }
        }
    }
    void store_tune(IniDocument& cfg) const {
        if (cars_.empty()) return;
        const std::string key = tune_key(car_sel_);
        if (lobby_tires_ < 0 && !lobby_tune_) return cfg.remove("online_tune", key);
        std::string v;
        if (lobby_tires_ >= 0) v = "tires=" + std::to_string(lobby_tires_);
        if (lobby_tune_) v += (v.empty() ? "" : ";") + std::string("settings=") + game::settings_text(*lobby_tune_);
        cfg.set("online_tune", key, v);
    }
    // Puts the chosen car on tire type `t` (none kept when it is the car's own).
    void set_lobby_tires(int t) {
        lobby_tires_ = t == game::online_car_tires(db_, car_at(car_sel_, paint_)) ? -1 : t;
    }
    // The Settings row: "Stock", "The garage car's" or "Changed in the lobby".
    std::string tuning_text(const game::OnlineCar& c) const {
        const std::optional<std::array<u64, 27>> parts = game::online_car_parts(db_, c);
        const std::optional<sim::CarSettings> st = game::online_car_settings(db_, c);
        if (!parts || !st) return "-";
        if (game::settings_text(*st) == game::settings_text(sim::stock_settings(db_, c.car, *parts))) return "Stock";
        return lobby_tune_ ? "Changed in the lobby" : "The garage car's";
    }

    // --- CPU cars (docs/dev/ONLINE.md "CPU cars") ---

    // A car the computer may drive: a car of the disc or of the arcade's lists (a garage car races only as its owner's car;
    // a mod car needs every machine to have it).
    bool cpu_car_ok(int i) const {
        return i >= 0 && size_t(i) < cars_.size() && cars_[size_t(i)].garage < 0 && !cars_[size_t(i)].mod;
    }
    std::string cpu_car_problem(const net::Session& ns, int i) const {
        if (i < 0 || size_t(i) >= cars_.size()) return "no such car";
        if (cars_[size_t(i)].garage >= 0) return "garage cars can't be CPU cars";
        if (cars_[size_t(i)].mod) return "mod cars can't be CPU cars";
        return car_problem(ns, i);
    }
    // How many cars a course's grid holds (0: unknown).
    int grid_size(const std::string& course) {
        auto [it, fresh] = grid_sizes_.try_emplace(course, 0);
        if (fresh && app_ && app_->vfs()) it->second = course_field_size(*app_->vfs(), course);
        return it->second;
    }
    int grid_size(const std::string& course) const { return const_cast<OnlineScreen*>(this)->grid_size(course); }
    // Room for CPU cars: the course's field (course_field_size: up to 32 cars) less the players.
    int cpu_limit(const net::Session& ns) const {
        const int slots = grid_size(ns.is_host() ? course_label() : ns.course());
        const int cars = std::min(net::kMaxRaceCars, slots > 0 ? slots : net::kMaxRaceCars);
        return std::clamp(cars - int(ns.players().size()), 0, net::kMaxCpuCars);
    }
    // A Gran Turismo Concept disc: CPU skills are its single-race levels.
    static bool concept_disc() {
        const game::GtData* gd = gt_data();
        return gd && gd->game == GameKind::Concept;
    }
    // Host: the lineup as the lobby sends it (as many CPU cars as fit), each car's descriptor out to everyone.
    void cpu_settings(net::Settings& st) {
        net::Session& ns = net::online();
        if (!ns.is_host()) return;
        cpu_grid_.set_limit(cpu_limit(ns));
        const bool dirt = rules_of(ns).dirt_course;
        for (int k = 0; k < cpu_grid_.shown(); ++k) {
            const OpponentGrid::Car& c = cpu_grid_.car(k);
            if (!cpu_car_ok(c.car)) break; // (a car not on this disc's list: none from here on)
            net::Settings::CpuCar cc;
            game::OnlineCar oc = car_at(c.car, c.paint);
            cc.paint = oc.paint, cc.skill = u8(c.skill); // (a custom colour: its finish; the colour is in its descriptor)
            // GT3: the arcade race of the skill's difficulty; a Concept disc: the car's own single race at the level.
            const game::GtData* gd = gt_data();
            const std::optional<std::array<u8, 16>> driver =
                concept_disc() && gd ? game::concept_cpu_driver(*gd, oc.kind == game::OnlineCar::Kind::Arcade ? oc.arcade : std::string(),
                                                                oc.car, c.skill, dirt)
                                     : OpponentGrid::skill_driver(db_, c.skill, dirt);
            cc.driver = driver.value_or(std::array<u8, 16>{});
            st.cpu.push_back(cc);
            if (program_) oc.digest = game::online_car_digest(db_, *program_, oc);
            ns.set_cpu_car_info(k, game::encode_online_car(oc));
        }
        st.cpu_place = u8(std::min(cpu_grid_.player_place(), int(st.cpu.size())));
    }
    // Host: a player came or went: the lineup again when what fits changed.
    void refresh_cpu() {
        net::Session& ns = net::online();
        net::Settings st = ns.settings();
        st.cpu.clear();
        cpu_settings(st);
        if (st.cpu != ns.settings().cpu || st.cpu_place != ns.settings().cpu_place) push_settings();
    }
    // Everyone else: the host's lineup on the page (read-only).
    void sync_cpu_view() {
        const net::Session& ns = net::online();
        const net::Settings& st = ns.settings();
        cpu_view_.set_limit(OpponentGrid::kMaxCars);
        cpu_view_.set_count(int(st.cpu.size()));
        cpu_view_.set_player_place(st.cpu_place);
        for (size_t k = 0; k < st.cpu.size() && k < size_t(OpponentGrid::kMaxCars); ++k) {
            OpponentGrid::Car c;
            if (const Bytes* info = ns.car_info(u8(net::kCpuId + k)))
                if (std::optional<game::OnlineCar> oc = game::decode_online_car(*info))
                    c.label = oc->kind == game::OnlineCar::Kind::Arcade ? oc->arcade : oc->car;
            c.paint = st.cpu[k].paint, c.skill = std::clamp(int(st.cpu[k].skill), 0, cpu_view_.skills() - 1);
            cpu_view_.set_place(int(k), c);
        }
    }
    OpponentGrid& cpu_page_grid() { return net::online().is_host() ? cpu_grid_ : cpu_view_; }
    // The CPU cars as the lobby's player list shows them.
    struct CpuRow {
        int k = 0, skill = 1;
        std::string car;
        std::optional<u32> rgb;
        bool blocked = false;
    };
    std::vector<CpuRow> cpu_rows(const net::Session& ns, int first, int end) {
        std::vector<CpuRow> out;
        const game::GtData* gd = gt_data();
        for (size_t k = size_t(first); k < std::min(size_t(end), ns.settings().cpu.size()); ++k) {
            const net::Settings::CpuCar& c = ns.settings().cpu[k];
            CpuRow r;
            r.k = int(k), r.skill = c.skill;
            if (const Bytes* info = ns.car_info(u8(net::kCpuId + k)))
                if (std::optional<game::OnlineCar> oc = game::decode_online_car(*info)) {
                    r.car = oc->name.empty() ? oc->car : oc->name;
                    if (oc->kind == game::OnlineCar::Kind::Arcade)
                        if (int cls = gd ? game::arcade_class_of(*gd, oc->arcade) : 0)
                            r.car = std::string(game::arcade_class_name(cls)) + ": " + r.car;
                    if (app_) r.rgb = oc->color ? oc->color : paint_rgb(*app_, oc->car, c.paint);
                    r.blocked = !ns.is_host() && game::car_here_blocks(car_here(*info).h);
                }
            out.push_back(r);
        }
        return out;
    }
    // "None", "3 - Hard", "2 - mixed skills".
    std::string cpu_summary(const net::Session& ns) const {
        const std::vector<net::Settings::CpuCar>& cpu = ns.settings().cpu;
        if (cpu.empty()) return ns.is_host() && cpu_limit(ns) == 0 ? "None (the grid is full)" : "None";
        const bool same = std::all_of(cpu.begin(), cpu.end(), [&](const net::Settings::CpuCar& c) { return c.skill == cpu[0].skill; });
        return std::to_string(cpu.size()) + " - " + (same ? OpponentGrid::skill_name(cpu[0].skill, concept_disc()) : "mixed skills");
    }
    // Host: a CPU car against the lobby's car rules ("" = all allowed).
    std::string cpu_rules_problem(const net::Session& ns) const {
        for (int k = 0; k < cpu_grid_.shown() && k < int(ns.settings().cpu.size()); ++k)
            if (std::string why = cpu_car_problem(ns, cpu_grid_.car(k).car); !why.empty())
                return "CPU car " + std::to_string(k + 1) + ": " + why;
        return {};
    }

    enum CpuFooter { kFootCpuBack };
    static constexpr float kCpuX = 40, kCpuR = 600, kCpuY = 50, kCpuBottom = 292; // (the lineup scrolls between Y and Bottom)
    int cpu_sel_ = 0;
    float cpu_scroll_ = 0, drag_scroll_ = -1; // the CPU cars' lineup scrolled by (UI units); where a drag began (-1 none)
    // The CPU cars' lineup scrolled into its column (`follow`: the focused row in view).
    void clamp_cpu_scroll(const OpponentGrid& g, bool follow) {
        float top = 0, at = 0, h = 0;
        for (int r = 0; r < g.rows(); ++r) {
            if (r == cpu_sel_) at = top, h = g.row_h(r);
            top += g.row_h(r);
        }
        const float view = kCpuBottom - kCpuY;
        if (follow && h > 0) {
            if (at < cpu_scroll_) cpu_scroll_ = at;
            else if (at + h > cpu_scroll_ + view) cpu_scroll_ = at + h - view;
        }
        cpu_scroll_ = std::clamp(cpu_scroll_, 0.0f, std::max(0.0f, top - view));
    }

    void update_cpu(App& app) {
        const MenuInput& m = app.menu();
        net::Session& ns = net::online();
        OpponentGrid& g = cpu_page_grid();
        if (ns.is_host()) g.set_limit(cpu_limit(ns));
        const int rows = g.rows();
        bool back = false;
        row_pointer(cpu_sel_, [&](int row, int h, bool cross) {
            if (row < 0) {
                back = true;
                return false;
            }
            cpu_action(app, row, h, cross);
            return page_ == Page::Cpu;
        }, rows, &back, &cpu_scroll_);
        if (back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) {
            page_ = Page::Lobby;
            sel_ = kCpu;
            pointer_.clear();
            picker_sound(app, "cancel");
            return;
        }
        if (page_ != Page::Cpu || rows == 0) return;
        if (int v = m.vertical()) {
            cpu_sel_ = (cpu_sel_ + v + rows) % rows;
            picker_sound(app, "cursor");
            clamp_cpu_scroll(g, true);
        }
        cpu_sel_ = std::clamp(cpu_sel_, 0, rows - 1);
        int h = m.horizontal();
        const bool cross = m.pressed(PadButton::Cross);
        if (h || cross) cpu_action(app, cpu_sel_, h, cross);
    }

    // Left / Right (or an arrow) and Cross (or a click) on a row of the CPU cars' page; only the host changes them.
    void cpu_action(App& app, int row, int h, bool cross) {
        net::Session& ns = net::online();
        if (!ns.is_host() || (!h && !cross)) return;
        const int who = cpu_grid_.action(row, h, cross);
        if (who >= 0 && who != OpponentGrid::kPlayer) { // its car page
            picking_cpu_ = who;
            const OpponentGrid::Car& c = cpu_grid_.car(who);
            assign_classes();
            car_picker_.open(app, art_, db_, cars_, std::max(0, c.car), c.paint,
                             [this](int i, int) {
                                 const std::string why = cpu_car_problem(net::online(), i);
                                 return why.empty() ? std::string() : "Not for CPU cars here: " + why;
                             },
                             [this](int i) { return cpu_car_problem(net::online(), i).empty(); });
            page_ = Page::Cars;
            picker_sound(app, "ok");
            return;
        }
        if (who == OpponentGrid::kPlayer) return;
        picker_sound(app, "cursor");
        push_settings();
        remember(app);
    }

    void render_cpu(App& app, Ui& ui, const net::Session& ns) {
        const bool host = ns.is_host();
        OpponentGrid& g = cpu_page_grid();
        if (host) g.set_limit(cpu_limit(ns));
        g.set_texts(host ? "Add / remove CPU cars" : "CPU cars", "Players start", "The players (" + std::to_string(ns.players().size()) + ")");
        ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
        themed_header(ui, "CPU CARS", host ? "Manage the grid and individual opponents" : "Set by host", kBlue);
        lobby_panel(ui, {24, 27, 592, 272}, kBlue);
        ui.text(kCpuX + 6, 31, "GRID SETTINGS & CPU LINEUP", colors::kText);
        ui.text_right(kCpuR, 31, std::to_string(g.shown()) + " CPU cars", colors::kText);
        constexpr ValueArrowStyle previous{kMuted.fill, kLobbyBorder, kBlue.fill, kBlue.edge, "<"};
        constexpr ValueArrowStyle next{kMuted.fill, kLobbyBorder, kBlue.fill, kBlue.edge, ">"};
        clamp_cpu_scroll(g, false);
        float y = kCpuY - cpu_scroll_;
        if (g.rows() == 0) {
            ui.text(kCpuX, kCpuY, "No room for CPU cars: the course's grid is full.", colors::kDim);
        }
        float content = 0;
        for (int r = 0; r < g.rows(); ++r) {
            const UiRect rect{kCpuX, y, kCpuR - kCpuX, g.row_h(r)};
            if (rect.y >= kCpuY - 0.5f && rect.y + rect.h <= kCpuBottom + 0.5f) {
                OpponentGrid::RowTheme theme{
                    r < OpponentGrid::kLineup ? kMuted.fill : r % 2 ? kLobbyPanel : kLobbyStripe,
                    kBlue.fill, kBlue.edge, previous, next
                };
                if (r == OpponentGrid::kCountRow) {
                    theme.left = {kRed.fill, kRed.edge, kRed.fill, colors::kText, "-"};
                    theme.right = {kGreen.fill, kGreen.edge, kGreen.fill, colors::kText, "+"};
                }
                g.render_row(app, ui, r, rect, r == cpu_sel_, {hits_, pointer_, kHitRow, kHitLeft, kHitRight, r}, &theme);
            }
            y += g.row_h(r);
            content += g.row_h(r);
        }
        ui.scrollbar(UiRect{kCpuX, kCpuY, kCpuR - kCpuX + 8, kCpuBottom - kCpuY}, content, cpu_scroll_);
        y = std::min(y, kCpuBottom);
        // What the row under the cursor does.
        std::string help;
        const int rows = g.rows();
        const int row = rows ? std::clamp(cpu_sel_, 0, rows - 1) : -1;
        if (row == OpponentGrid::kCountRow)
            help = host ? "This course's grid has room for " + std::to_string(cpu_limit(ns)) + " CPU cars beside the players"
                        : "The host's CPU cars";
        else if (row == OpponentGrid::kPlaceRow) help = "Where the players start among the CPU cars";
        else if (row == OpponentGrid::kSkillRow) help = "Sets every CPU car's skill at once";
        else if (row >= OpponentGrid::kLineup && g.who(row) != OpponentGrid::kPlayer)
            help = host ? "{Cross}: the car and its color   {Left/Right}: its skill" : "";
        if (!help.empty()) ui.text(kCpuX + 6, std::max(y + 6, 300.0f), Ui::clip(help, kCpuR - kCpuX), colors::kDim);
        footer_actions(ui, host ? "{Up/Down}: choose   {Left/Right}: change" : "{Up/Down}: choose",
                       {{"{Triangle}: back to the lobby", kFootCpuBack}}, hits_, kHitFooter, pointer_);
        ui.fill(0, ui.height() - 16, ui.width(), 1, kLobbyBorder);
    }

    // --- pickers ---

    void open_car_picker(App& app) {
        assign_classes();
        car_picker_.open(app, art_, db_, cars_, car_sel_, paint_, [this](int i, int paint) { return car_note(i, paint); },
                         [this](int i) { return car_problem(net::online(), i).empty(); });
        page_ = Page::Cars;
    }

    void update_car_picker(App& app) {
        CarPicker::Result r = car_picker_.update(app);
        if (r == CarPicker::Result::None) return;
        if (picking_cpu_ >= 0) { // a CPU car's (the host's CPU cars page)
            const int k = std::exchange(picking_cpu_, -1);
            page_ = Page::Cpu;
            pointer_.clear();
            if (r == CarPicker::Result::Chosen && net::online().is_host() && cpu_car_ok(car_picker_.car())) {
                cpu_grid_.set_car(k, car_picker_.car(), car_picker_.paint());
                push_settings();
            }
            remember(app);
            return;
        }
        page_ = Page::Lobby;
        pointer_.clear();
        remember(app); // the page's view and filter
        const net::Player* me = net::online().my_id() >= 0 ? net::online().player(u8(net::online().my_id())) : nullptr;
        if (r != CarPicker::Result::Chosen || (me && me->ready && !net::online().is_host())) return;
        car_sel_ = car_picker_.car();
        paint_ = cars_[size_t(car_sel_)].garage >= 0 ? 0 : car_picker_.paint();
        load_tune(app);
        announce_car();
        remember(app);
    }

    void update_course_picker(App& app) {
        CoursePicker::Result r = course_picker_.update(app);
        if (r == CoursePicker::Result::None) return;
        page_ = Page::Lobby;
        pointer_.clear();
        if (r != CoursePicker::Result::Chosen || !net::online().is_host()) return;
        course_sel_ = course_picker_.course();
        push_settings();
        remember(app);
    }

    // A car on the car page against the lobby's rules ("" = fine).
    std::string car_note(int index, int) const {
        const net::Session& ns = net::online();
        if (!ns.joined()) return "";
        std::string why = car_problem(ns, index);
        return why.empty() ? "" : "Not allowed here: " + why;
    }

    // A course's length in metres from the arcade course lists (0 = unknown).
    u32 course_length(const std::string& label) const {
        if (game::GtModeSession* gs = game::gt_mode_session())
            for (const auto& [game_name, list] : gs->gt().data().arcade_courses)
                for (const game::GtData::ArcadeCourse& c : list)
                    if (c.course == label && c.length_m) return c.length_m;
        return 0;
    }

    // --- race ---

    void start_race(App& app, const net::Event& e) {
        if (!app.vfs()) return;
        OnlineLaunch l;
        l.course = e.course;
        l.laps = e.laps;
        game::OnlineCar oc = current_car();
        l.car = oc.car;
        l.paint = game::online_car_local_paint(db_, oc); // (a custom colour: its index here)
        l.car_info = game::encode_online_car(oc);
        l.manual = manual_;
        l.asm_on = asm_on_, l.tcs_on = tcs_on_;
        LOG_INFO("Online: race on %s, %d laps, %zu cars, ASM %s, TCS %s", l.course.c_str(), l.laps, e.grid.size(),
                 l.asm_on ? "on" : "off", l.tcs_on ? "on" : "off");
        in_race_ = true;
        page_ = Page::Lobby; // a picker or the rules page left open closes for the race
        picking_cpu_ = -1;
        app.push(make_online_race_screen(l));
    }

    // --- scripted runs ---

    void run_script(App& app) {
        net::Session& ns = net::online();
        if (!ns.active() && !script_connected_) {
            if (!script_.server.empty()) server_ = script_.server;
            if (script_.host && !script_.server.empty()) {
                script_connected_ = true;
                create(app);
            } else if (script_.host) {
                script_connected_ = true;
                host(app);
            } else if (!script_.code.empty() || !script_.codefile.empty()) {
                std::string code = script_.code;
                if (code.empty()) { // wait for the host's code file
                    if (FILE* f = std::fopen(script_.codefile.c_str(), "r")) {
                        char buf[16] = {};
                        if (std::fgets(buf, sizeof buf, f)) code = buf;
                        std::fclose(f);
                    }
                    while (!code.empty() && (code.back() == '\n' || code.back() == '\r')) code.pop_back();
                    if (code.empty()) return;
                }
                script_connected_ = true;
                code_ = code;
                join_code(app);
            } else if (!script_.join.empty()) {
                script_connected_ = true;
                address_ = script_.join;
                join(app);
            }
            return;
        }
        if (ns.is_host() && !ns.code().empty() && !script_.codefile.empty() && !script_code_written_) {
            script_code_written_ = true;
            if (FILE* f = std::fopen(script_.codefile.c_str(), "w")) std::fprintf(f, "%s\n", ns.code().c_str()), std::fclose(f);
        }
        if (!ns.joined()) return;
        if (!script_.page.empty()) { // a page for screenshots
            if (!script_page_opened_ && page_ == Page::Lobby) {
                script_page_opened_ = true;
                if (script_.page == "cars" || script_.page == "makers" || script_.page == "classes") {
                    open_car_picker(app);
                    if (script_.page != "cars") {
                        car_picker_.set_by_class(script_.page == "classes");
                        car_picker_.refresh(app);
                        car_picker_.show_groups();
                    }
                } else if (script_.page == "courses") {
                    course_picker_.open(courses_, course_sel_, [this](const std::string& c) { return course_length(c); });
                    page_ = Page::Courses;
                } else if (script_.page == "rules") {
                    page_ = Page::Rules;
                    rules_sel_ = kRClass;
                } else if (script_.page == "cpu") {
                    if (!ns.is_host()) sync_cpu_view();
                    page_ = Page::Cpu;
                } else if (script_.page == "tires") {
                    tires_return_ = Page::Rules;
                    page_ = Page::Tires;
                } else if (script_.page == "tuning") {
                    page_ = Page::Tuning;
                }
            }
            return;
        }
        const net::Player* me = ns.player(u8(ns.my_id()));
        if (!ns.is_host() && me && !me->ready && ns.in_lobby() && prompts_.empty() && downloading_.empty() &&
            remote_car_problem(ns).empty())
            ns.set_ready(true);
        if (ns.is_host() && !script_started_ && int(ns.players().size()) >= script_.players && ns.all_ready()) {
            script_started_ = true;
            ns.load();
        }
    }

    App* app_ = nullptr;
    SDL_Window* window_ = nullptr;
    bool init_ = false, in_race_ = false;
    std::string core_problem_; // this machine cannot run online races (init)
    std::shared_ptr<const sim::exact::ProgramData> program_; // this disc's program tables (the cars' digests)
    Script script_;
    bool script_connected_ = false, script_started_ = false, script_code_written_ = false, script_page_opened_ = false;
    data::CarDatabase db_;
    race::CarColors colors_;
    std::vector<Entry> cars_;
    mutable std::vector<std::optional<game::CarFacts>> facts_; // per cars_ entry, built on use
    mutable std::map<Bytes, Here> here_;                       // other players' cars, by descriptor
    std::vector<PickerCourse> courses_;
    PickerArt art_;
    CarTurntable lobby_preview_;
    CarPicker car_picker_;
    CoursePicker course_picker_;
    PointerInput pointer_;
    HitList hits_;
    Page page_ = Page::Start;
    int sel_ = 0;
    std::string name_, address_, server_, code_;
    u16 port_ = net::kDefaultPort;
    int car_sel_ = 0, course_sel_ = 0, laps_ = 2, paint_ = 0;
    bool manual_ = false;
    bool asm_on_ = true, tcs_on_ = true; // the game's Options ASM / TCS
    struct OwnPackage {
        std::string hash; // empty: the car cannot be shared
        u32 size = 0;
    };
    std::map<std::string, OwnPackage> own_packages_; // by car label
    struct Prompt {
        u8 player = 0;
        std::string name;
        game::OnlineCar car;
        bool livery = false; // its livery, not a mod car
        std::optional<game::OnlineCarExtra> wheel; // its mod wheel, not a mod car
    };
    std::deque<Prompt> prompts_;
    std::set<std::string> asked_; // package hashes already offered to the user
    struct Download {
        std::string name, label, from;
        bool livery = false;
        std::string model; // a livery's: the body it must be for
        bool wheel = false; // a mod wheel (label: the wheel's)
    };
    std::map<std::string, Download> downloading_; // by package hash
    game::CarRules rules_; // the host's rules (as set here; without dirt_course)
    OpponentGrid cpu_grid_; // the host's CPU cars (as set here, kept in [online_cpu])
    OpponentGrid cpu_view_; // everyone else's view of the host's
    int picking_cpu_ = -1;  // the CPU car whose car page is open
    std::map<std::string, int> grid_sizes_; // by course label
    u16 ghost_ms_ = 150;
    bool tire_wear_ = false; // the host's
    // The chosen car's lobby tires (a tire type; -1: its own) and settings (none: its own), kept per car ([online_tune]).
    int lobby_tires_ = -1;
    std::optional<sim::CarSettings> lobby_tune_;
    mutable std::optional<std::pair<Bytes, game::CarFacts>> lobby_facts_;  // lobby_facts, by descriptor
    mutable game::OnlineCar lobby_car_;                                     // lobby_car, for lobby_car_key_
    mutable std::string lobby_car_key_;
    mutable std::vector<std::optional<std::vector<int>>> tire_choices_; // per cars_ entry: game::online_tire_choices
    int kick_sel_ = 0;
    bool kick_armed_ = false;
    std::string status_;
    bool status_bad_ = false;
};

} // namespace

std::unique_ptr<Screen> make_online_lobby_screen() { return std::make_unique<OnlineScreen>(); }

GT3R_REGISTER_PLAYER_SCREEN(online, "online", "Online battle", "Race other players over a LAN or the internet (i.LINK Battle).", 2,
                     [] { return make_online_lobby_screen(); });

} // namespace gt3r
