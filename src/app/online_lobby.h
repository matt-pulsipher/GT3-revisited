#pragma once

// The online battle's lobby, without a game (docs/dev/ONLINE.md "The lobby and a game's side"): the start page (create a
// session, join with a code, host or join by address, the name, the relay server), text entry, the session's events, and
// the lobby page: the grid of players, the race rules, your car and the session (Ready / Start, Remove a player). A game
// derives its screen from OnlineLobby and fills in its side: its courses, its rows of the rules and of the car, the
// players' cars, its own pages (car and course pickers, rules pages) and the race. It is built by every game on this
// engine, so it includes nothing of a game, of the app's App or of the race.
//
// The derived screen calls lobby_update / lobby_render / lobby_clickable / lobby_event from its Screen's update, render,
// clickable and on_event. Pages of the side are page numbers from kFirstSidePage; while one is open the lobby hands it
// the frame (side_page_update / side_page_render).

#include "app/course_pages.h"
#include "app/menu_widgets.h"
#include "app/menu_table.h"
#include "app/text_keyboard.h"
#include "app/ui.h"
#include "game/wheel_offer.h"
#include "game/course_package.h"
#include "net/discovery.h"
#include "net/community_browser.h"
#include "net/lookup.h"
#include "net/session.h"

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct SDL_Window;

namespace gt3r {

class IniDocument;
class Vfs;
class OpponentGrid;

// A row of the lobby page that the side fills.
struct LobbyRow {
    int id = 0; // the side's
    std::string label, value;
    bool enabled = true;
    bool arrows = false; // "<" ">" around the value; on the start page: Left / Right act on the row
    bool opens = false;  // Cross opens a page of the side's (a ">" after the value)
    float indent = 0;    // room after "<" that draw_row_extra fills (a paint chip)
    std::string hint;    // the detail line while the row is chosen
    Color hint_color = colors::kDim;
};

// A row of built-in values (the rest as a LobbyRow's).
LobbyRow lobby_row_of(int id, std::string label, std::string value, bool enabled, bool arrows, std::string hint = {});

struct PaintInfo;
LobbyRow lobby_paint_row(int id, std::span<const PaintInfo> paints, int paint, bool garage, bool ready);

using LobbyCourse = PickerCourse;

// A player's car as the grid shows it.
struct RosterCar {
    std::string text;
    std::optional<u32> rgb; // its paint chip
    bool blocked = false;   // it cannot race on this machine (drawn in red)
    std::string figures{}; // right of the car on a two-line grid
};

// A row of the grid after the players (the host's CPU cars).
struct RosterExtra {
    std::string name, car, status;
    std::optional<u32> rgb;
    bool blocked = false;
    std::string figures{};
};

// The saved room rule for hosts, including races started without the lobby.
net::HudPolicy host_hud_policy(const IniDocument& cfg);

// A session the app was started to open (`--host`, `--join <code>`; a Join from Discord): the next lobby to reach its start page opens it,
// once, as if the player had chosen Create session (Host (IP) when no relay server is set) or Join with a code.
// A host's session code goes to standard output and the log ("Session code: ABCD-EFGH") once the relay gives it.
struct LaunchSession {
    enum class Kind { None, Host, Join };
    Kind kind = Kind::None;
    std::string code;   // Join
    std::string server; // Join: through this relay server for this session only ("" : the player's own)
    bool link = false;  // Join: from a join link (net/join_link.h), which asks first when `server` is not the player's own
};
// Reads `--host`, `--join <code>` or a join link (net/join_link.h: gt3r://join/<CODE>) at args[i] (i moves past the
// code); false: none of them (or --join without a code).
bool read_launch_session(const std::vector<std::string>& args, size_t& i, LaunchSession& out);
void request_launch_session(LaunchSession s);
bool launch_session_requested();

class OnlineLobby {
public:
    enum Hit { kHitRow, kHitBack, kHitCode, kHitLink, kHitSection, kHitPromptYes, kHitPromptNo };
    // Pages: the start page, the lobby, then the side's own.
    static constexpr int kPageStart = 0, kPageLobby = 1, kFirstSidePage = 2;

    virtual ~OnlineLobby();

    void lobby_update(MenuInput& m);
    void lobby_render(Ui& ui);
    bool lobby_clickable(float x, float y) const;
    void lobby_event(MenuInput& m, const SDL_Event& e);
    bool keyboard_open() const { return keyboard_.is_open(); }
    int page() const { return page_; }

protected:
    // ---- What the side gives the lobby.

    // The app.
    virtual IniDocument& config() = 0;
    virtual const Vfs* online_vfs() const { return nullptr; }
    bool has_mods() const;
    virtual void save_config() = 0;
    virtual std::string community_data_dir() const { return {}; }
    virtual SDL_Window* window() const = 0;
    virtual bool game_keyboard() const = 0; // the game's own keyboard for text (a headset, a phone or a tablet)
    virtual void leave_screen() = 0;        // the start page's Back
    // Too old for the relay server: whether it is known, its text, the update window; a relay that says so (its version).
    virtual bool update_required() const { return false; }
    virtual std::string update_text() const { return "Update required to play online"; }
    virtual void open_update_dialog() {}
    virtual void note_update_required(const net::UpdateRequired&) {}

    // The start page: the header's hint, the side's rows after the relay server (Left / Right act on those with arrows).
    virtual std::string start_hint() const { return ""; }
    virtual std::vector<LobbyRow> start_rows() { return {}; }
    virtual void start_row_action(int id, int h) {}
    // The lobbies of the local network (net/discovery.h): the start page lists the open ones of `disc` after the relay server,
    // and a session hosted by address answers for itself. nullopt: none listed, none answered.
    struct Lan {
        net::DiscoveryWire wire;
        std::string disc;                  // the disc's id; only lobbies of the same one are listed
        int limit = net::kMaxPlayers;      // the players a lobby holds
        bool loopback = false;             // this machine only (tests)
    };
    virtual std::optional<Lan> lan() const { return std::nullopt; }
    virtual u16 default_port() const { return net::kDefaultPort; }
    virtual std::string default_server() const { return ""; } // none until the player chooses one
    // Offered in the relay server's text when none is set (used only once the player confirms it).
    virtual std::string suggested_server() const { return ""; }
    // Some games also offer a link for sessions that can accept a player.
    virtual bool can_invite() const { return false; }
    virtual bool copy_session_text(const std::string& text);
    virtual std::string paste_session_text();
    virtual std::string default_name() const { return "Player"; }
    virtual void clean_name(std::string&) const {}
    // "host:port" for an address typed (the side adds its port when none is given).
    virtual std::string join_address(const std::string& address) const { return address; }

    // The session opened: our car named for the grid (label, paint) before, our part of the lobby after.
    virtual std::string roster_label() const { return ""; }
    virtual u8 roster_paint() const { return 0; }
    virtual bool open_host(u16 port, std::string* error);
    virtual void session_opened(bool host) {}
    // Each frame, before the lobby's pages: the session read (default: its events to on_session_event), the side's own
    // work (downloads offered), a scripted run.
    virtual void poll_session();
    virtual void side_frame() {}
    virtual void run_script() {}
    // An event of the session, for the lobby (a side that reads the session itself passes them on); false after the race
    // began.
    bool session_event(const net::Event& e);
    // An event the lobby has dealt with, for the side; Load: the race (true when it began).
    virtual void on_session_event(const net::Event&) {}
    virtual bool start_race(const net::Event&) { return false; }
    // Back from the race (the default: the host takes everyone back, nobody ready).
    virtual void back_from_race();

    // The lobby page.
    // The courses are set_courses'; the course page is the side's.
    virtual void open_course_page() {}
    virtual std::optional<game::CourseLibrary> course_library() { return std::nullopt; }
    virtual bool accept_course_script() const { return false; }
    // Host: publish a mod course only together with a checked offer. An unshareable
    // selection stays visible to the host and cannot start a race.
    void prepare_course(net::Settings& settings);
    std::string course_problem() const;
    // The two shortcuts show the race course and our own vehicle. Reuse
    // the side's disc art without opening a picker or changing its state.
    virtual void draw_course_preview(const std::string& course, const SDL_FRect& area) {}
    virtual void draw_vehicle_preview(Ui& ui, const SDL_FRect& area) {}
    // The settings the host changed (course, laps, ghost cars, or the side's): sent to everyone.
    virtual void settings_changed() {}
    // What a guest sees of the host's (default: the session's settings).
    virtual std::string shown_course() const;
    virtual int shown_laps() const;
    virtual u16 shown_ghost_ms() const;
    // The side's rows by panel: under the grid (a stepper of its own), the race rules after Course, Laps and Ghost cars,
    // your car. Ids only (each frame); lobby_row fills one (when drawn).
    struct Layout {
        std::vector<int> grid, rules, car;
    };
    virtual Layout lobby_layout() const = 0;
    virtual LobbyRow lobby_row(int id) = 0;
    virtual void row_action(int id, int h, bool cross) = 0;
    virtual void draw_row_extra(Ui&, int id, float y, float value_x, bool arrows) {}
    // A warning on the YOUR CAR bar ("" : none).
    virtual std::string car_warning() { return ""; }
    // The grid.
    virtual bool roster_two_lines() const { return false; }
    virtual RosterCar roster_car(const net::Player& p) { return {p.car, std::nullopt, false}; }
    virtual std::string roster_extra_title() const { return ""; } // after "GRID / 2 players"
    virtual int roster_extra_count() const { return 0; }
    virtual std::vector<RosterExtra> roster_extras(int first, int end) { return {}; }

    // A side can replace the room body with an overview. The shared header, session actions,
    // status messages and dialogs stay in the lobby. Use kHitRow with positive targets for
    // overview controls. Zero is the header's Start / Ready action. No tap is -1.
    virtual bool has_overview() const { return false; }
    virtual void render_overview(Ui&, UiRect body, const std::string& course) {}
    virtual void update_overview(MenuInput&, int tapped) {}
    int overview_sel_ = 1;
    enum class RoomPanel { Overview, Race, Vehicle };
    void show_panel(RoomPanel panel);
    std::string player_warnings(u8 id) const;
    void confirm_removal(u8 id);

    // Readiness and the start (the default: the session's own).
    virtual bool my_ready() const;
    virtual void set_my_ready(bool ready);
    virtual bool player_ready(const net::Player& p) const { return p.ready; }
    virtual bool everyone_ready() const;
    virtual bool in_lobby() const;
    virtual void start();
    // Why the host may not start ("" : it may; checked before everyone is ready), why our car may not race here, why this
    // machine cannot race the lobby (another player's car it cannot build).
    virtual std::string start_problem() { return ""; }
    virtual std::string ready_problem() const { return ""; }
    virtual std::string remote_problem() const { return ""; }

    // The side's pages (page() >= kFirstSidePage) and a window over the pages (a download asked for).
    virtual void side_page_update(MenuInput&) {}
    virtual void side_page_render(Ui&) {}
    virtual std::optional<bool> side_page_clickable(float x, float y) const { return std::nullopt; } // nullopt: the hits
    virtual bool side_page_event(const SDL_Event&) { return false; } // true: the page takes the pointer itself
    virtual void close_side_page() {}
    virtual bool modal_open() const { return false; }
    virtual void modal_update(MenuInput&) {}
    virtual void modal_render(Ui&) {}
    // Drawn above the status line ("Downloading ..."); while it is busy, the detail line gives way.
    virtual bool overlay_busy() const { return false; }
    virtual void render_overlay(Ui&) {}
    // Kept with the lobby's own settings (remember).
    virtual void remember_side(IniDocument&) {}
    // Joining from Discord (each game's Discord status; the default: none): the secret of a Join clicked or an invite
    // accepted on this computer (net::join_secret's), once.
    virtual std::optional<std::string> take_discord_join() { return std::nullopt; }

    // ---- What the lobby gives the side.

    // The lobby's settings from the config (after set_courses; `course` when none is kept).
    void load_lobby_config(const std::string& course);
    // Keeps the lobby's settings and the side's (remember_side).
    void remember();
    void status(std::string s, bool bad) {
        status_ = std::move(s);
        status_bad_ = bad;
        notice_seconds_ = bad ? 6 : 3;
    }
    const std::string& status_text() const { return status_; }
    void set_courses(std::vector<LobbyCourse> courses) { courses_ = std::move(courses); }
    int find_course(const std::string& label, int fallback) const;
    const std::string& course_label() const;
    // The session opened by the side (scripted runs) or the start page.
    void create();
    void join_code();
    void host();
    void join();
    void to_start();
    void leave();
    // A page of the side's opened; back to the lobby on one of the side's rows (or on the row chosen before).
    void open_page(int page);
    void back_to_lobby(int row_id);
    void back_to_lobby();
    // A race begun outside Load (a side whose race comes another way).
    void begin_race();
    // ---- Pages every side has alike (online_lobby_pages.cpp). The side gives their rows and does what they ask.

    struct PageRow {
        std::string label, value{};
        std::string help{}; // under the rows while the row is chosen
        std::string hint{}; // after the value
        bool enabled = true, arrows = false;
        bool gap = false; // a little apart from the rows above it
    };
    struct PageNote {
        float y = 0; // below the help line
        std::string text;
        Color color = colors::kText;
        float x = 0; // from the rows' left
    };
    // A page of rows that all fit (the car rules, the allowed tires), the last one the way back (`back`: "back to the lobby").
    struct RowsPage {
        std::string title, hint, text; // the header and its hint, the line above the rows
        std::vector<PageRow> rows;
        std::vector<PageNote> notes;
        std::string keys, back; // the footer
        float value_x = 160;
    };
    void render_rows_page(Ui& ui, const RowsPage& p, int sel);
    // Its input: `act(row, h, cross)` does a row (the last one the way back, as the footer, Triangle and Circle do it) and may
    // leave the page.
    template <class Act> void update_rows_page(const MenuInput& m, int& sel, int rows, Act&& act);
    // The car's settings. L1 and R1 change a value by ten.
    struct ListPage {
        std::string title, hint, text;
        std::vector<PageRow> rows;
        std::string empty, warning; // under the rows ("" : none)
        std::string keys, back;
        float value_x = 250;
    };
    void render_list_page(Ui& ui, const ListPage& p, int& sel, int& top);
    template <class Act> void update_list_page(const MenuInput& m, int& sel, int& top, int rows, Act&& act);
    // The CPU cars' page over the side's grid (the host's, or a read-only one of what the host has).
    struct CpuAction {
        bool back = false, changed = false, moved = false;
        int pick = -1; // the car page is asked for CPU car `pick`
    };
    void reset_cpu_page();
    CpuAction update_cpu_page(const MenuInput& m, OpponentGrid& g);
    void render_cpu_page(Ui& ui, OpponentGrid& g, int room); // `room`: the CPU cars that fit the course's grid
    // Asked before another player's files are downloaded; the answer (none yet: nullopt).
    enum class DownloadKind { Car, Livery, Wheels, Course };
    struct DownloadQuestion {
        DownloadKind kind;
        std::string player, name;
        u32 bytes;
        bool pair = false;
    };
    void render_wheel_question(Ui& ui, const std::string& player, const game::WheelOffers& wheels);
    // A game can offer another source before accepting. A completed, verified package in
    // the session cache goes through the same request and installer as a peer transfer.
    virtual void render_download_question(Ui& ui, const DownloadQuestion& q);
    virtual std::optional<bool> download_answer(const MenuInput& m, bool course = false);
    bool course_prompting() const { return course_download_.prompting(); }
    virtual bool external_course_source() const { return false; }
    MenuChoices download_sources_;
    void render_download_progress(Ui& ui, const std::string& name, u32 received, u32 total);

    int page_ = kPageStart;
    PointerInput pointer_;
    HitList hits_;
    std::vector<LobbyCourse> courses_;
    int course_sel_ = 0, laps_ = 2;
    u16 ghost_ms_ = 150;
    net::HudPolicy hud_overlays_ = net::HudPolicy::Off; // this machine's host preference
    std::string name_, address_, server_, code_;
    u16 port_ = net::kDefaultPort;

private:
    enum StartRow {
        kCreate, kJoinCode, kHostIp, kJoinIp, kName, kServer, kRemove, kRefresh, kNext,
        kCommunity, kPublic, kMembership, kAccess, kPasteInvite, kIssue, kRedeem, kCopyLink, kLan, kAid = kLan + 3,
        kRoom = 1000, kSaved = 2000
    };
    enum class Edit { Address, Name, Code, Server, Invitation, Link };
    enum class After { Nothing, JoinCode, JoinAddress };
    // The lobby page's rows: the grid's scroll, the side's under the grid, Course, Laps, Ghost cars, the side's rules,
    // the side's car rows, Start / Ready, Remove a player.
    enum class Slot { Roster, Grid, Course, Laps, Ghost, Overlays, Visibility, Report, Rules, Car, Go, Kick };
    struct Row {
        Slot slot;
        int id = 0; // the side's
    };

    struct Tap {
        int row = -1, step = 0;
        bool back = false, value = false, section = false;
    };
    Tap input(const MenuInput& m, MenuTable& primary, MenuTable* secondary = nullptr, MenuScroll* roster = nullptr);
    void render_form(Ui& ui, const std::string& title, const std::string& hint, const std::string& text,
                     const std::vector<PageRow>& rows, int sel, std::string note, bool warning);
    void reset_views();
    // A session asked for on the start page, by code or by address.
    struct Opening {
        StartRow row = kCreate;              // what asked for it
        std::string server, code{};          // the relay server or the host's address; the code to join
        u64 listing = 0;
        std::optional<net::Lookup> lookup{}; // of `server`'s name
    };
    void open_session(Opening o);
    void opening_frame();
    void open_session_at(const Opening& o, const net::Address& at, std::string err = {}); // `err`: why the lookup failed
    std::string opening_text(const Opening& o) const;
    void open_launch_session();
    void announce_session();
    // A Join from Discord or a join link that would leave this session, or a link through a relay server that is not the
    // player's own (anybody can write a link; the server sees who connects): asked over every page.
    struct DiscordPrompt {
        std::string server, code;
        bool link = false;
    };
    bool other_server(const std::string& server) const; // named, and not the player's own
    void discord_frame();
    void update_discord_prompt(MenuInput& m);
    // The yes/no prompt's answer this frame (no wins when both are pressed), or none.
    std::optional<bool> prompt_answer(const MenuInput& m);
    void render_discord_prompt(Ui& ui);
    void course_frame(MenuInput& m);
    game::CourseDownload course_download_;
    std::string course_error_;
    void join_through(const std::string& server, const std::string& code); // another relay server, the player's own kept

    static constexpr int kLanRows = kAid - kLan;
    void lan_frame(const MenuInput& m);
    void join_lan(size_t index);
    struct StartItem {
        LobbyRow row;
        std::string heading;
    };
    using StartList = std::vector<StartItem>;
    enum class StartView { Home, Servers, Races, Membership };
    StartView start_view_ = StartView::Home;
    bool community_selected() const;
    void select_server(std::string address);
    int active_server_row() const;
    std::string server_label(const std::string& address) const;
    void show_start(StartView view, int row);
    StartList start_page();
    void redeem_invitation(std::string code);
    void update_start(MenuInput& m);
    void server_action(int row);
    void remember_server_name(const std::string& name);
    std::map<std::string, std::string> server_names_;
    std::string browser_server_, new_server_, invitation_;
    std::unique_ptr<net::CommunityBrowser> browser_;
    std::vector<std::string> server_choices_;
    bool public_room_ = false;
    double browse_after_ = 0;
    void start_action(int row, bool circle);
    void render_start(Ui& ui);
    void copy_code(bool link = false);
    void copy_address(int i);
    void edit_pointer(MenuInput& m);
    const char* edit_title() const;
    const char* edit_confirm() const;
    std::string& edit_target();
    void begin_edit(Edit which, After then = After::Nothing);
    void end_edit(MenuInput& m, bool keep);
    void to_lobby(int from, bool host);
    std::vector<Row> rows() const;
    int row_of(Slot s, int id = 0) const;
    static int roster_rows(const OnlineLobby& l);
    void update_lobby(MenuInput& m);
    RoomPanel panel_ = RoomPanel::Overview;
    std::vector<int> panel_rows(const std::vector<Row>& all) const;
    bool can_change_overlays() const;
    void lobby_action(int row, int h, bool cross);
    void render_room_header(Ui& ui, const net::Session& ns, int waiting, bool blocked, int go);
    void render_compact_field(Ui& ui, MenuTable& table, UiRect box, int index, const LobbyRow& item, bool remove);
    void render_roster(Ui& ui, const net::Session& ns, UiRect area, int waiting);
    void render_preview(Ui& ui, UiRect tile, int index, const LobbyRow& item, bool vehicle, const std::string& course);
    void render_lobby(Ui& ui, const net::Session& ns);

    std::unique_ptr<net::Discovery> lan_search_, lan_answer_;
    std::vector<net::FoundLobby> lan_found_; // the lobbies listed
    int sel_ = 0;
    int start_row_ = kCreate; // the row the session was started from
    std::optional<Opening> opening_; // waiting for its lookup
    Edit edit_ = Edit::Address;
    After after_edit_ = After::Nothing;
    bool editing_ = false;
    std::string edit_backup_;
    TextKeyboard keyboard_;
    MenuTable primary_, secondary_, side_table_;
    MenuScroll roster_, prompt_;
    MenuConfirm kick_;
    std::string kicking_name_;
    int kicking_id_ = -1;
    bool follow_ = true;
    bool personal_ = false; // the touch section while focus is on the grid or Start
    int room_limit_ = net::kMaxPlayers;
    std::vector<std::string> lan_addresses_; // direct host, including the actual bound port
    double notice_seconds_ = 0;
    int last_page_ = -1;
    MenuChoices choices_;
    enum class Choice { Laps, Ghost, Overlays, Address, RemoveServer, Visibility, Subject, Reason };
    std::vector<std::pair<u8, std::string>> subjects_;
    int subject_ = -1;
    bool stock_applied_ = false;
    Choice choice_ = Choice::Laps;
    int kick_sel_ = 0;
    bool in_race_ = false;
    SDL_Window* text_window_ = nullptr; // where text is typed (begin_edit)
    std::string status_;
    bool status_bad_ = false;
    bool announce_ = false; // a launch's host: print the session code once it is known
    std::optional<DiscordPrompt> discord_;
    int cpu_sel_ = 0;
    int choice_row_ = -1; // CPU grid row that opened the current list

};

template <class Act> void OnlineLobby::update_rows_page(const MenuInput& m, int& sel, int rows, Act&& act) {
    int top = -1;
    update_list_page(m, sel, top, rows, std::forward<Act>(act));
}

template <class Act> void OnlineLobby::update_list_page(const MenuInput& m, int& sel, int& top, int rows, Act&& act) {
    if (!rows) return;
    const auto tap = input(m, side_table_);
    if (tap.back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return act(rows - 1, 0, true);
    if (tap.row >= 0 && tap.row < rows) {
        sel = tap.row;
        return act(sel, tap.step, !tap.step);
    }
    sel = std::clamp(sel, 0, rows - 1);
    if (const int v = m.vertical()) sel = (sel + v + rows) % rows, follow_ = true;
    int h = m.horizontal();
    if (top >= 0 && m.pressed(PadButton::L1)) h = -10;
    if (top >= 0 && m.pressed(PadButton::R1)) h = 10;
    bool cross = m.pressed(PadButton::Cross);
    if (h || cross) act(sel, h, cross);
}

} // namespace gt3r
