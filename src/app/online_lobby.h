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

#include "app/menu_widgets.h"
#include "app/text_keyboard.h"
#include "app/ui.h"
#include "game/wheel_offer.h"
#include "game/course_package.h"
#include "net/discovery.h"
#include "net/session.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

struct SDL_Window;

namespace gt3r {

class IniDocument;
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

struct LobbyCourse {
    std::string label, name;
};

// A player's car as the grid shows it.
struct RosterCar {
    std::string text;
    std::optional<u32> rgb; // its paint chip
    bool blocked = false;   // it cannot race on this machine (drawn in red)
    std::string figures{}; // the grid's second line (OnlineLobby::roster_two_lines): the car's figures, at the right
};

// A row of the grid after the players (the host's CPU cars).
struct RosterExtra {
    std::string name, car, status;
    std::optional<u32> rgb;
    bool blocked = false;
    std::string figures{}; // as RosterCar's
};

// The online pages' colors: a highlight's fill and its edge.
struct MenuTint {
    Color fill, edge;
};
namespace lobby_tint {
inline constexpr MenuTint kBlue{{24, 65, 119}, {94, 163, 242}};
inline constexpr MenuTint kRed{{105, 34, 46}, {241, 112, 125}};
inline constexpr MenuTint kGreen{{23, 76, 57}, {101, 211, 151}};
inline constexpr MenuTint kMuted{{32, 43, 61}, {94, 117, 150}};
} // namespace lobby_tint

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

// How OnlineLobby::draw_row draws a row: its highlight's tint, as a button of a tint, "-" "+" for its arrows.
struct LobbyRowLook {
    const MenuTint* tint = &lobby_tint::kRed;
    const MenuTint* button = nullptr;
    bool stepper = false;
};

class OnlineLobby {
public:
    static constexpr MenuTint kBlue = lobby_tint::kBlue, kRed = lobby_tint::kRed, kGreen = lobby_tint::kGreen,
                              kMuted = lobby_tint::kMuted;
    static constexpr Color kLobbyPanel{17, 27, 43}, kLobbyStripe{22, 34, 53}, kLobbyBorder{55, 81, 117};

    // Pointer areas (arg: the row; footer: the action).
    enum Hit { kHitRow, kHitLeft, kHitRight, kHitFooter, kHitCode, kHitPromptYes, kHitPromptNo };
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
    virtual void save_config() = 0;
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
    // The preview cards: the course's picture, our car's (its name; "" : no car).
    virtual void draw_course_card(Ui&, const std::string& label, const SDL_FRect& r) {}
    virtual std::string car_card_name() const { return ""; }
    virtual void draw_car_card(Ui&, const SDL_FRect& r) {}
    // The grid.
    virtual RosterCar roster_car(const net::Player& p) { return {p.car, std::nullopt, false}; }
    virtual std::string roster_extra_title() const { return ""; } // after "GRID / 2 players"
    virtual int roster_extra_count() const { return 0; }
    virtual std::vector<RosterExtra> roster_extras(int first, int end) { return {}; }
    // Two lines a player: the driver, the status and the link above; the car and its figures below.
    virtual bool roster_two_lines() const { return false; }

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
    void status(std::string s, bool bad) { status_ = std::move(s), status_bad_ = bad; }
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
    // A row (start, lobby and side pages): `label`, then `value` (with "<" ">" buttons around it when `arrows`) and a dim
    // `hint` after it. The row and its arrows go to hits_. `indent`: room after "<" the caller fills (an icon, a paint
    // chip). `look`: its tint, and whether it is a button.
    using RowLook = LobbyRowLook;
    void draw_row(Ui& ui, int r, float y, bool focused, const std::string& label, const std::string& value, bool enabled,
                  bool arrows, float vx, float right, float indent = 0, const std::string& hint = {},
                  Color hint_color = colors::kDim, float left = 20, const LobbyRowLook& look = {});
    // Hover focuses a row; a click on an arrow steps its value, on the row confirms it (a finger's first tap only focuses).
    // `act(row, h, cross)` does it (a footer action: row -1 - its arg); false = the page changed.
    template <class Act>
    void row_pointer(int& sel, Act&& act, int rows, bool* back = nullptr, float* scroll = nullptr,
                     const UiRect* scroll_area = nullptr, float wheel_step = 42);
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
    // A list of kListVisible rows at a time (the car's settings), L1 / R1 ten steps of a row's value.
    static constexpr int kListVisible = 16;
    struct ListPage {
        std::string title, hint, text;
        std::vector<PageRow> rows;
        std::string empty, warning; // under the rows ("" : none)
        std::string keys, back;
        float value_x = 250;
    };
    void render_list_page(Ui& ui, const ListPage& p, int& sel, int& top);
    template <class Act> void update_list_page(const MenuInput& m, int& sel, int& top, int rows, Act&& act);
    static float list_row_height();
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
    void render_download_question(Ui& ui, const DownloadQuestion& q);
    std::optional<bool> download_answer(const MenuInput& m);
    void render_download_progress(Ui& ui, const std::string& name, u32 received, u32 total);

    static void themed_header(Ui& ui, std::string_view title, std::string_view hint, const MenuTint& tint);
    static void lobby_panel(Ui& ui, const UiRect& rect, const MenuTint& tint);

    int page_ = kPageStart;
    PointerInput pointer_;
    HitList hits_;
    std::vector<LobbyCourse> courses_;
    int course_sel_ = 0, laps_ = 2;
    u16 ghost_ms_ = 150;
    std::string name_, address_, server_, code_;
    u16 port_ = net::kDefaultPort;
    float drag_scroll_ = -1; // where a drag began (-1 none)

private:
    enum StartRow { kCreate, kJoinCode, kHostIp, kJoinIp, kName, kServer };
    enum class Edit { Address, Name, Code, Server };
    enum class After { Nothing, JoinCode, JoinAddress };
    // The lobby page's rows: the grid's scroll, the side's under the grid, Course, Laps, Ghost cars, the side's rules,
    // the side's car rows, Start / Ready, Remove a player.
    enum class Slot { Roster, Grid, Course, Laps, Ghost, Rules, Car, Go, Kick };
    struct Row {
        Slot slot;
        int id = 0; // the side's
    };

    void clamp_cpu_scroll(const OpponentGrid& g, bool follow);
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
    void render_discord_prompt(Ui& ui);
    void course_frame(MenuInput& m);
    game::CourseDownload course_download_;
    std::string course_error_;
    void join_through(const std::string& server, const std::string& code); // another relay server, the player's own kept

    static constexpr int kLanRows = 3, kLanRowId = -1000; // (a lobby's row: kLanRowId - its place in lan_found_)
    void lan_frame();
    std::vector<LobbyRow> extra_rows(); // after the relay server: the lobbies found, then the side's
    void extra_action(int id, int h);

    void update_start(MenuInput& m);
    void start_action(int row, bool circle);
    int start_row_count(const std::vector<LobbyRow>& extra) const { return kServer + 1 + int(extra.size()) + 1; }
    void render_start(Ui& ui);
    void copy_code();
    void edit_pointer(MenuInput& m);
    std::string& edit_target();
    int edit_row() const;
    void begin_edit(Edit which, After then = After::Nothing);
    void end_edit(MenuInput& m, bool keep);
    void to_lobby(int from, bool host);
    std::vector<Row> rows() const;
    int row_of(Slot s, int id = 0) const;
    static int roster_rows(const OnlineLobby& l);
    float roster_row_h() const;   // a player's height on the grid
    int roster_visible() const;   // the players the grid's view holds
    void clamp_roster_scroll();
    void update_lobby(MenuInput& m);
    void lobby_action(int row, int h, bool cross);
    void render_roster(Ui& ui, const net::Session& ns);
    void render_lobby(Ui& ui, const net::Session& ns);

    std::unique_ptr<net::Discovery> lan_search_, lan_answer_;
    std::vector<net::FoundLobby> lan_found_; // the lobbies listed
    int sel_ = 0;
    int start_row_ = kCreate; // the row the session was started from
    Edit edit_ = Edit::Address;
    After after_edit_ = After::Nothing;
    bool editing_ = false;
    std::string edit_backup_;
    TextKeyboard keyboard_;
    float roster_scroll_ = 0;
    int kick_sel_ = 0;
    bool kick_armed_ = false;
    bool in_race_ = false;
    SDL_Window* text_window_ = nullptr; // where text is typed (begin_edit)
    std::string status_;
    bool status_bad_ = false;
    bool announce_ = false; // a launch's host: print the session code once it is known
    std::optional<DiscordPrompt> discord_;
    int cpu_sel_ = 0;
    float cpu_scroll_ = 0; // the CPU cars' lineup scrolled by (UI units)
};

template <class Act> void OnlineLobby::update_rows_page(const MenuInput& m, int& sel, int rows, Act&& act) {
    const int page = page_;
    bool back = false; // the pointer's right button too (it only leaves this page)
    row_pointer(sel, [&](int row, int h, bool cross) {
        if (row < 0) row = rows - 1, cross = true; // the footer: back
        act(row, h, cross);
        return page_ == page;
    }, rows, &back);
    if (page_ != page) return;
    sel = (sel + m.vertical() + rows) % rows;
    if (back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return act(rows - 1, 0, true);
    const int h = m.horizontal();
    const bool cross = m.pressed(PadButton::Cross);
    if (h || cross) act(sel, h, cross);
}

template <class Act> void OnlineLobby::update_list_page(const MenuInput& m, int& sel, int& top, int rows, Act&& act) {
    const int page = page_;
    sel = std::clamp(sel, 0, rows - 1);
    bool back = false;
    // A drag or the wheel moves the list by rows (the chosen row stays on screen).
    const float row_h = list_row_height();
    float scroll = float(top) * row_h;
    const float before = scroll;
    row_pointer(sel, [&](int row, int h, bool cross) {
        if (row < 0) row = rows - 1, cross = true; // the footer: back
        act(row, h, cross);
        return page_ == page;
    }, rows, &back, &scroll, nullptr, 3 * row_h);
    if (page_ != page) return;
    if (scroll != before) {
        top = std::clamp(int(scroll / row_h + 0.5f), 0, std::max(0, rows - kListVisible));
        sel = std::clamp(sel, top, std::min(rows, top + kListVisible) - 1);
    }
    sel = (sel + m.vertical() + rows) % rows;
    if (back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return act(rows - 1, 0, true);
    int h = m.horizontal();
    if (m.pressed(PadButton::L1)) h = -10;
    if (m.pressed(PadButton::R1)) h = 10;
    const bool cross = m.pressed(PadButton::Cross);
    if (h || cross) act(sel, h, cross);
}

template <class Act>
void OnlineLobby::row_pointer(int& sel, Act&& act, int rows, bool* back, float* scroll, const UiRect* scroll_area,
                              float wheel_step) {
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

} // namespace gt3r
