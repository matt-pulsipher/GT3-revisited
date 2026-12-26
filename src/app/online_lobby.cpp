#include "app/online_lobby.h"

#include "base/config.h"
#include "base/log.h"
#include "net/join_link.h"
#include "net/rendezvous.h"
#include "net/socket.h"

#include <SDL3/SDL_clipboard.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace gt3r {

namespace {

constexpr int kRosterVisible = 8; // one line a player
constexpr float kRosterRowH = 14;
constexpr float kRosterLineH = 13; // the second line's offset (two lines a player)
constexpr UiRect kRosterView{30, 60, 289, kRosterVisible * kRosterRowH};

// Ghost above this round trip (0 = always collide).
constexpr u16 kGhostMs[] = {0, 80, 100, 150, 200, 300};
constexpr int kGhostSteps = int(sizeof(kGhostMs) / sizeof(kGhostMs[0]));
std::string ghost_text(u16 ms) { return ms ? "Above " + std::to_string(ms) + " ms ping" : "Never"; }

enum StartFooter { kFootChoose, kFootBack };
enum LobbyFooter { kFootLeave };

// Host: the players that can be removed (everyone but us), and their warnings.
std::vector<const net::Player*> kickable(const net::Session& ns) {
    std::vector<const net::Player*> out;
    for (const net::Player& p : ns.players())
        if (p.id != 0) out.push_back(&p);
    return out;
}
std::string warnings_of(const net::Session& ns, u8 id) {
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

LaunchSession& launch_session() {
    static LaunchSession s;
    return s;
}

} // namespace

bool read_launch_session(const std::vector<std::string>& args, size_t& i, LaunchSession& out) {
    if (args[i] == "--host") {
        out = {LaunchSession::Kind::Host, {}, {}};
        return true;
    }
    if (args[i] == "--join" && i + 1 < args.size()) {
        out = {LaunchSession::Kind::Join, args[++i], {}};
        return true;
    }
    std::string server, code;
    if (net::parse_join_link(args[i], server, code)) { // gt3r://join/<CODE> (net/join_link.h)
        out = {LaunchSession::Kind::Join, code, server, true};
        return true;
    }
    return false;
}

void request_launch_session(LaunchSession s) { launch_session() = std::move(s); }
bool launch_session_requested() { return launch_session().kind != LaunchSession::Kind::None; }

LobbyRow lobby_row_of(int id, std::string label, std::string value, bool enabled, bool arrows, std::string hint) {
    LobbyRow r;
    r.id = id, r.label = std::move(label), r.value = std::move(value), r.enabled = enabled, r.arrows = arrows;
    r.hint = std::move(hint);
    return r;
}

OnlineLobby::~OnlineLobby() {
    if (editing_) stop_text_input(text_window_);
    net::online().close(); // leaving the lobby ends the session
}

// ---- The side's defaults: the session's own.

bool OnlineLobby::open_host(u16 port, std::string* error) {
    return net::online().host(port, name_, roster_label(), roster_paint(), error);
}

void OnlineLobby::poll_session() {
    net::Session& ns = net::online();
    ns.poll();
    while (std::optional<net::Event> e = ns.next_event())
        if (!session_event(*e)) return;
}

void OnlineLobby::back_from_race() {
    net::Session& ns = net::online();
    if (ns.is_host() && !ns.in_lobby()) ns.lobby();
    if (ns.active()) ns.set_ready(false);
}

std::string OnlineLobby::shown_course() const { return net::online().course(); }
int OnlineLobby::shown_laps() const { return net::online().laps(); }
u16 OnlineLobby::shown_ghost_ms() const { return ghost_ms_; }

bool OnlineLobby::my_ready() const {
    const net::Session& ns = net::online();
    const net::Player* me = ns.my_id() >= 0 ? ns.player(u8(ns.my_id())) : nullptr;
    return me && me->ready && !ns.is_host();
}
void OnlineLobby::set_my_ready(bool ready) { net::online().set_ready(ready); }
bool OnlineLobby::everyone_ready() const { return net::online().all_ready(); }
bool OnlineLobby::in_lobby() const { return net::online().in_lobby(); }
void OnlineLobby::start() { net::online().load(); }

void OnlineLobby::prepare_course(net::Settings& settings) {
    settings.course = course_label();
    settings.course_mod.reset();
    course_error_.clear();
    if (auto library = course_library()) course_error_ = game::offer_course(net::online(), settings, *library);
    if (!course_error_.empty()) {
        settings.course.clear(); // never announce an unshareable mod as a disc course
        LOG_WARN("Online: %s", course_error_.c_str());
    }
}

std::string OnlineLobby::course_problem() const {
    return course_error_.empty() ? net::online().course_problem() : course_error_;
}

void OnlineLobby::course_frame(MenuInput& m) {
    net::Session& ns = net::online();
    if (!ns.joined() || ns.is_host() || ns.course_ready()) {
        if (course_download_.prompting()) pointer_.clear(), m.suppress();
        course_download_ = {};
        return;
    }
    const std::string previous = course_download_.prompt();
    const auto& mod = *ns.settings().course_mod;
    const bool downloading = ns.download(mod.hash) != nullptr;
    auto library = course_library();
    const std::string why = library ? course_download_.update(ns, *library) : "course downloads are unavailable";
    if (!why.empty()) {
        LOG_WARN("Online: left the lobby: %s", why.c_str());
        leave();
        status("Left the lobby: " + why, true);
        m.suppress();
        return;
    }
    if (previous != course_download_.prompt()) {
        // A change while picking a car or answering a different question cannot borrow that input.
        pointer_.clear();
        m.suppress();
    }
    if (ns.course_ready()) {
        course_sel_ = find_course(ns.course(), course_sel_);
        if (downloading) status("Installed " + mod.name, false);
        return;
    }
    if (my_ready()) set_my_ready(false);
    if (course_download_.prompting() && previous != course_download_.prompt()) {
        close_side_page();
        back_to_lobby();
    }
}

// ---- Each frame.

void OnlineLobby::lobby_update(MenuInput& m) {
    net::Session& ns = net::online();
    if (in_race_) { // back from the race
        in_race_ = false;
        m.suppress();
        pointer_.clear();
        back_from_race();
    }
    poll_session();
    if (in_race_) return; // the race began
    course_frame(m);
    lan_frame();
    side_frame();
    // Another player's car that cannot race here (another region's disc): not ready while
    // it is in the lobby.
    // Nor while our own car breaks the rules (the host changed them, e.g. disallowed our tires).
    if (!ns.is_host() && in_lobby() && my_ready()) {
        std::string why = remote_problem();
        if (why.empty())
            if (std::string mine = ready_problem(); !mine.empty()) why = "Your car: " + mine;
        if (!why.empty()) {
            set_my_ready(false);
            status(why, true);
        }
    }
    // Waiting for the relay's link slots needs everyone still ready (the race starts by itself).
    if (ns.is_host() && ns.relay_wait().waiting && !everyone_ready()) {
        ns.cancel_start();
        status("Start cancelled: not everyone is ready", true);
    }
    if (page_ != kPageStart && !ns.active()) to_start();
    open_launch_session();
    announce_session();
    run_script();
    discord_frame();
    if (discord_) {
        update_discord_prompt(m);
        return;
    }
    if (editing_) { // text entry has the keyboard (lobby_event); a click elsewhere finishes it
        if (!keyboard_.is_open()) edit_pointer(m);
        else if (TextKeyboard::Result r = keyboard_.update(m, pointer_.take(), edit_target()); r != TextKeyboard::Result::None)
            end_edit(m, r == TextKeyboard::Result::Done);
        return;
    }
    if (page_ != kPageStart && course_download_.prompting()) {
        const std::optional<bool> yes = accept_course_script() ? std::optional(true) : download_answer(m);
        if (!yes) return;
        if (*yes) course_download_.accept(ns);
        else leave();
        return;
    }
    if (page_ != kPageStart && modal_open()) {
        modal_update(m);
        return;
    }
    if (page_ == kPageStart) update_start(m);
    else if (page_ == kPageLobby) update_lobby(m);
    else side_page_update(m);
}

bool OnlineLobby::session_event(const net::Event& e) {
    net::Session& ns = net::online();
    using K = net::Event::Kind;
    switch (e.kind) {
    case K::Joined: status("Joined the session", false); break;
    case K::Rejected:
    case K::Disconnected:
        if (ns.update_required()) { // the relay server: this game is below its min_online
            note_update_required(*ns.update_required());
            open_update_dialog();
            status(update_text(), true);
        } else {
            status((e.kind == K::Rejected ? "The host refused: " : "Disconnected: ") + e.text, true);
        }
        to_start();
        break;
    case K::Retire:
        if (const net::Player* p = ns.player(e.player)) status(p->name + " left", false);
        else status("A player left", false);
        break;
    case K::Settings: course_sel_ = find_course(e.course, course_sel_); break;
    case K::Link:
        if (const net::Player* p = ns.player(e.player)) {
            net::Link l = ns.link(e.player);
            status(p->name + (l.direct ? ": direct connection" : l.relay ? ": through the relay server"
                                                                       : ": relayed through the host"),
                   false);
        }
        break;
    case K::Load:
        if (start_race(e)) begin_race();
        return false;
    case K::Queue:
        if (ns.update_required()) {
            note_update_required(*ns.update_required());
            open_update_dialog();
        }
        status("Relay server: " + e.text, true);
        break;
    default: break;
    }
    on_session_event(e);
    return true;
}

void OnlineLobby::begin_race() {
    in_race_ = true;
    page_ = kPageLobby; // a page of the side's left open closes for the race
    close_side_page();
}

void OnlineLobby::lobby_render(Ui& ui) {
    net::Session& ns = net::online();
    ui.clear();
    hits_.clear();
    if (page_ == kPageStart) render_start(ui);
    else if (page_ == kPageLobby) render_lobby(ui, ns);
    else side_page_render(ui);
    if (keyboard_.is_open()) keyboard_.draw(ui, edit_target());
    const auto& mod = ns.settings().course_mod;
    if (page_ != kPageStart && course_download_.prompting() && mod) {
        const net::Player* host = ns.player(0);
        render_download_question(ui, {DownloadKind::Course, host ? host->name : "Host", mod->name, mod->size});
    } else if (page_ != kPageStart && modal_open()) modal_render(ui);
    if (discord_) render_discord_prompt(ui);
    if (mod && !ns.is_host() && ns.download(mod->hash))
        render_download_progress(ui, mod->name, ns.download(mod->hash)->received, mod->size);
    else if (page_ != kPageStart) render_overlay(ui);
    if (!course_error_.empty())
        ui.text_center(Ui::kHeight - 32, Ui::clip(course_error_, Ui::kWidth - 40), colors::kBad);
    else if (!status_.empty())
        ui.text_center(Ui::kHeight - 32, Ui::clip(status_, Ui::kWidth - 40), status_bad_ ? colors::kBad : colors::kGood);
}

bool OnlineLobby::lobby_clickable(float x, float y) const {
    if (page_ >= kFirstSidePage)
        if (std::optional<bool> c = side_page_clickable(x, y)) return *c;
    if (keyboard_.is_open()) return keyboard_.clickable(x, y);
    const HitArea* h = hits_.at(x, y);
    if (h && (discord_ || (page_ != kPageStart && (course_download_.prompting() || modal_open()))))
        return h->id == kHitPromptYes || h->id == kHitPromptNo;
    return h != nullptr;
}

void OnlineLobby::lobby_event(MenuInput& m, const SDL_Event& e) {
    // Pointers go to the page on screen (the side's pages may keep their own).
    if (page_ < kFirstSidePage || !side_page_event(e)) pointer_.event(e);
    if (!editing_) return;
    // Over the VR keyboard a real keyboard's letters only type (W is also Cross, Space Circle, ...);
    // the arrows still move between its keys.
    if (keyboard_.is_open() && e.type == SDL_EVENT_KEY_DOWN && e.key.key != SDLK_UP && e.key.key != SDLK_DOWN &&
        e.key.key != SDLK_LEFT && e.key.key != SDLK_RIGHT)
        m.suppress();
    if (const TextKeyboard::Result r = text_field_event(e, edit_target(), !keyboard_.is_open()); r != TextKeyboard::Result::None)
        end_edit(m, r == TextKeyboard::Result::Done);
}

// ---- The lobby's settings.

void OnlineLobby::load_lobby_config(const std::string& course) {
    IniDocument& cfg = config();
    auto num = [&](const char* key, const std::string& def, int lo, int hi) {
        return std::clamp(std::atoi(cfg.get("online", key).value_or(def).c_str()), lo, hi);
    };
    name_ = cfg.get("online", "name").value_or(default_name());
    clean_name(name_);
    address_ = cfg.get("online", "address").value_or("");
    server_ = cfg.get("online", "server").value_or(default_server());
    code_ = cfg.get("online", "code").value_or("");
    port_ = u16(num("port", std::to_string(default_port()), 1, 65535));
    course_sel_ = find_course(cfg.get("online", "course").value_or(course), 0);
    laps_ = num("laps", "2", 1, 99);
    ghost_ms_ = u16(num("ghost_ms", "150", 0, 1000));
}

void OnlineLobby::remember() {
    IniDocument& cfg = config();
    cfg.set("online", "name", name_);
    cfg.set("online", "address", address_);
    cfg.set("online", "server", server_);
    cfg.set("online", "code", code_);
    cfg.set("online", "course", course_label());
    cfg.set("online", "laps", std::to_string(laps_));
    cfg.set("online", "ghost_ms", std::to_string(ghost_ms_));
    remember_side(cfg);
    save_config();
}

int OnlineLobby::find_course(const std::string& label, int fallback) const {
    for (size_t i = 0; i < courses_.size(); ++i)
        if (courses_[i].label == label || courses_[i].label == "_" + label) return int(i);
    return fallback;
}

const std::string& OnlineLobby::course_label() const {
    static const std::string none;
    return courses_.empty() ? none : courses_[size_t(std::clamp(course_sel_, 0, int(courses_.size()) - 1))].label;
}

// ---- Drawing.

void OnlineLobby::themed_header(Ui& ui, std::string_view title, std::string_view hint, const MenuTint& tint) {
    ui.header(title, hint);
    ui.fill(0, 19, ui.width(), 1, tint.edge);
}

void OnlineLobby::lobby_panel(Ui& ui, const UiRect& rect, const MenuTint& tint) {
    ui.fill_round(rect.x, rect.y, rect.w, rect.h, 5, kLobbyPanel);
    ui.fill_round(rect.x + 1, rect.y + 1, rect.w - 2, 15, 4, tint.fill);
    ui.frame_round(rect.x, rect.y, rect.w, rect.h, 5, 1, kLobbyBorder);
}

void OnlineLobby::draw_row(Ui& ui, int r, float y, bool focused, const std::string& label, const std::string& value,
                           bool enabled, bool arrows, float vx, float right, float indent, const std::string& hint,
                           Color hint_color, float left, const LobbyRowLook& look) {
    const MenuTint& tint = *look.tint;
    if (focused) {
        ui.fill_round(left, y - 3, right - left, 14, 3, tint.fill);
        ui.fill(left + 2, y - 1, 2, 10, tint.edge);
    }
    hits_.add({left, y - 3, right - left, 14}, kHitRow, r);
    if (look.button) {
        const MenuTint& action = enabled ? *look.button : kMuted;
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
        const MenuTint& button = look.stepper ? (id == kHitLeft ? kRed : kGreen) : hot ? tint : kMuted;
        ui.fill_round(a.x, a.y + 1, a.w - 3, a.h - 2, 3, button.fill);
        ui.frame_round(a.x, a.y + 1, a.w - 3, a.h - 2, 3, 1, hot || look.stepper ? button.edge : kLobbyBorder);
        ui.text(ax, y, glyph, hot ? colors::kAccent : vc);
        hits_.add(a, id, r);
    };
    if (arrows) arrow(x, look.stepper ? "-" : "<", kHitLeft), x += 12;
    x += indent;
    const float room = right - x - (arrows ? 20 : 6);
    const std::string v = Ui::clip(value, room);
    ui.text(x, y, v, vc);
    x += Ui::text_width(v) + 6;
    if (arrows) arrow(x, look.stepper ? "+" : ">", kHitRight), x += 16;
    if (!hint.empty() && x < right - 20) ui.text(x, y, Ui::clip(hint, right - x - 6), hint_color);
}

void OnlineLobby::copy_code() {
    const net::Session& ns = net::online();
    std::string code = net::format_code(ns.is_host() ? ns.code() : net::normalize_code(code_));
    if (code.empty()) return;
    SDL_SetClipboardText(code.c_str());
    status("Session code " + code + " copied", false);
}

// While typing: a click on another row finishes the text (as Enter).
void OnlineLobby::edit_pointer(MenuInput& m) {
    for (const PointerInput::Action& a : pointer_.take()) {
        if (a.kind != PointerInput::Action::Kind::Click) continue;
        const HitArea* h = hits_.at(a.x, a.y);
        if (h && h->id == kHitRow && h->arg == edit_row()) continue;
        end_edit(m, true);
        return;
    }
}

// ---- A session asked for at launch.

void OnlineLobby::open_launch_session() {
    if (page_ != kPageStart || editing_ || discord_ || net::online().active() || !launch_session_requested()) return;
    const LaunchSession s = std::exchange(launch_session(), {});
    // Too old for the relay: the update dialog, as the start page's rows (direct IP stays open).
    if (update_required() && !server_.empty()) {
        open_update_dialog();
        if (s.kind == LaunchSession::Kind::Join) code_ = s.code, sel_ = kJoinCode;
        return;
    }
    if (s.link && other_server(s.server)) { // (a join link through somebody else's relay server)
        discord_ = DiscordPrompt{s.server, net::normalize_code(s.code), true};
        return;
    }
    if (s.kind == LaunchSession::Kind::Join && !s.server.empty()) { // (a Join from Discord: the friend's relay server)
        join_through(s.server, net::normalize_code(s.code));
        return;
    }
    if (s.kind == LaunchSession::Kind::Join) {
        code_ = s.code;
        sel_ = kJoinCode;
        join_code();
        return;
    }
    announce_ = true;
    if (server_.empty()) {
        sel_ = kHostIp;
        host();
    } else {
        sel_ = kCreate;
        create();
    }
}

void OnlineLobby::announce_session() {
    if (!announce_) return;
    const net::Session& ns = net::online();
    if (!ns.active() || !ns.is_host()) {
        announce_ = false; // (it did not open, or it closed before the code came)
        return;
    }
    std::string line;
    if (!ns.code().empty()) line = "Session code: " + net::format_code(ns.code());
    else if (server_.empty()) {
        std::string where;
        for (const std::string& a : net::local_addresses()) where += (where.empty() ? "" : ", ") + a;
        line = "Hosting on port " + std::to_string(ns.port()) + (where.empty() ? "" : " (LAN address " + where + ")");
    } else return; // (waiting for the relay's code)
    announce_ = false;
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    LOG_INFO("Online: %s", line.c_str());
}

// ---- The start page.

// Back to the start page (left, refused or disconnected) on the row the session came from,
// so a failed join is one Cross from editing its code.
void OnlineLobby::to_start() {
    page_ = kPageStart, sel_ = start_row_;
    course_download_ = {};
    course_error_.clear();
    pointer_.clear();
}

// The lobbies of the local network: asked for while the start page is open, answered for while a session hosted by address is.
void OnlineLobby::lan_frame() {
    const std::optional<Lan> side = lan();
    const net::Session& ns = net::online();
    const bool answers = side && ns.is_host() && ns.active() && !ns.via_server(), asks = side && page_ == kPageStart && !ns.active();
    if (!answers) lan_answer_.reset();
    else {
        if (!lan_answer_) {
            lan_answer_ = std::make_unique<net::Discovery>(side->wire);
            lan_answer_->host(side->loopback);
        }
        net::Discovery::Answer a;
        a.port = ns.port(), a.name = name_, a.disc = side->disc;
        a.players = int(ns.players().size()), a.limit = side->limit, a.open = ns.in_lobby();
        lan_answer_->poll(a);
    }
    const size_t before = lan_found_.size();
    std::vector<net::FoundLobby> found;
    if (!asks) lan_search_.reset();
    else {
        if (!lan_search_) {
            lan_search_ = std::make_unique<net::Discovery>(side->wire);
            lan_search_->search(side->loopback);
        }
        lan_search_->poll();
        for (net::FoundLobby& f : lan_search_->found())
            if (f.disc == side->disc && found.size() < size_t(kLanRows)) found.push_back(std::move(f));
    }
    lan_found_ = std::move(found);
    // The cursor keeps its row when the rows above it come and go.
    if (page_ == kPageStart && lan_found_.size() != before && sel_ > kServer) {
        if (sel_ > kServer + int(before)) sel_ += int(lan_found_.size()) - int(before);
        else sel_ = std::min(sel_, kServer + int(lan_found_.size()));
    }
}

std::vector<LobbyRow> OnlineLobby::extra_rows() {
    std::vector<LobbyRow> rows;
    for (size_t i = 0; i < lan_found_.size(); ++i) {
        const net::FoundLobby& f = lan_found_[i];
        rows.push_back(lobby_row_of(kLanRowId - int(i), "Join " + f.name + "'s lobby",
                                    std::to_string(f.players) + " of " + std::to_string(f.limit) + (f.open ? "" : ", racing"), true, false));
    }
    for (LobbyRow& r : start_rows()) rows.push_back(std::move(r));
    return rows;
}

void OnlineLobby::extra_action(int id, int h) {
    if (id > kLanRowId) return start_row_action(id, h);
    const size_t i = size_t(kLanRowId - id);
    if (h || i >= lan_found_.size()) return;
    address_ = lan_found_[i].address;
    join();
}

void OnlineLobby::update_start(MenuInput& m) {
    const std::vector<LobbyRow> extra = extra_rows();
    const int rows = start_row_count(extra);
    bool changed = false;
    row_pointer(sel_, [&](int row, int, bool) {
        changed = true;
        if (row == -1 - kFootBack) leave_screen();
        else start_action(row < 0 ? sel_ : row, false);
        return false;
    }, rows);
    if (changed) return;
    sel_ = (sel_ + m.vertical() + rows) % rows;
    if (m.pressed(PadButton::Triangle)) {
        leave_screen();
        return;
    }
    const int k = sel_ - (kServer + 1);
    if (int h = m.horizontal(); h && k >= 0 && k < int(extra.size()) && extra[size_t(k)].arrows) {
        extra_action(extra[size_t(k)].id, h);
        remember();
        return;
    }
    bool circle = m.pressed(PadButton::Circle);
    if (m.pressed(PadButton::Cross) || circle) start_action(sel_, circle);
}

// Cross (or a click) on a start row; Circle only edits a join row's text.
void OnlineLobby::start_action(int row, bool circle) {
    sel_ = row;
    // Below the relay's min_online: no sessions through it; the update dialog again (direct-IP
    // and offline play stay open).
    const bool blocked = update_required() && (sel_ == kCreate || (sel_ == kJoinCode && !circle));
    if (blocked && !server_.empty()) {
        open_update_dialog();
        return;
    }
    const std::vector<LobbyRow> extra = extra_rows();
    switch (sel_) {
    case kCreate:
        if (server_.empty()) begin_edit(Edit::Server);
        else create();
        return;
    // Cross opens the last code / address for editing, Enter there joins; Circle only edits.
    case kJoinCode: begin_edit(Edit::Code, circle ? After::Nothing : After::JoinCode); return;
    case kHostIp: host(); return;
    case kJoinIp: begin_edit(Edit::Address, circle ? After::Nothing : After::JoinAddress); return;
    case kName: begin_edit(Edit::Name); return;
    case kServer: begin_edit(Edit::Server); return;
    default: break;
    }
    const int k = sel_ - (kServer + 1);
    if (k >= 0 && k < int(extra.size())) {
        const int id = extra[size_t(k)].id;
        extra_action(id, 0);
        if (id > kLanRowId) remember(); // (a lobby's own row: join keeps what it changes)
        return;
    }
    leave_screen();
}

// Through the relay server: a session code, no port forward.
void OnlineLobby::create() {
    std::string err;
    net::Session& ns = net::online();
    if (!ns.host_via(server_, name_, roster_label(), roster_paint(), &err)) {
        status("Cannot create a session: " + err, true);
        return;
    }
    session_opened(true);
    to_lobby(kCreate, true);
    status_.clear();
    remember();
}

void OnlineLobby::join_code() {
    std::string err;
    net::Session& ns = net::online();
    if (!ns.join_code(server_, code_, name_, roster_label(), roster_paint(), &err)) {
        status("Cannot join: " + err, true);
        return;
    }
    session_opened(false);
    to_lobby(kJoinCode, false);
    status("Looking for session " + net::format_code(net::normalize_code(code_)) + "...", false);
    remember();
}

void OnlineLobby::host() {
    std::string err;
    net::Session& ns = net::online();
    if (!open_host(port_, &err)) {
        status("Cannot host: " + err, true);
        return;
    }
    session_opened(true);
    to_lobby(kHostIp, true);
    std::string where;
    for (const std::string& a : net::local_addresses()) where += (where.empty() ? "" : ", ") + a;
    status("Hosting on port " + std::to_string(ns.port()) + (where.empty() ? "" : " - LAN address " + where), false);
    remember();
}

void OnlineLobby::join() {
    std::string err;
    net::Session& ns = net::online();
    if (!ns.join(join_address(address_), name_, roster_label(), roster_paint(), &err)) {
        status("Cannot join: " + err, true);
        return;
    }
    session_opened(false);
    to_lobby(kJoinIp, false);
    status("Connecting to " + address_ + "...", false);
    remember();
}

// ---- Joining from Discord.

void OnlineLobby::discord_frame() {
    if (discord_ || editing_) return;
    net::Session& ns = net::online();
    if (std::optional<std::string> secret = take_discord_join()) {
        std::string server, code;
        const bool link = net::parse_join_link(*secret, server, code);
        if (!link && !net::parse_join_secret(*secret, server, code))
            status("Discord: that invitation is not for this game", true);
        else if (ns.active() && ns.session_code() == code) status("You're already in that session", false);
        else if (ns.active() || (link && other_server(server))) discord_ = DiscordPrompt{server, code, link};
        else join_through(server, code);
    }
}

bool OnlineLobby::other_server(const std::string& server) const {
    // "host" is "host:<the relay servers' port>", in any case.
    const auto plain = [](const std::string& s) {
        std::string t;
        for (char c : s) t += char(std::tolower(u8(c)));
        const std::string port = ":" + std::to_string(net::kDefaultRelayPort);
        if (t.size() > port.size() && t.ends_with(port)) t.resize(t.size() - port.size());
        return t;
    };
    return !server.empty() && plain(server) != plain(server_);
}

void OnlineLobby::join_through(const std::string& server, const std::string& code) {
    if (update_required()) {
        status(update_text(), true);
        open_update_dialog();
        return;
    }
    if (net::online().active()) net::online().close();
    // The friend's relay server for this session only: the player's own stays as it was.
    const std::string own_server = server_, own_code = code_;
    server_ = server.empty() ? own_server : server, code_ = code; // (a join link without a server: the player's own)
    join_code();
    server_ = own_server, code_ = own_code;
    remember();
}

void OnlineLobby::update_discord_prompt(MenuInput& m) {
    bool yes = m.pressed(PadButton::Cross), no = m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle);
    using K = PointerInput::Action::Kind;
    for (const PointerInput::Action& a : pointer_.take())
        if (a.kind == K::Click)
            if (const HitArea* h = hits_.at(a.x, a.y)) {
                yes = yes || h->id == kHitPromptYes;
                no = no || h->id == kHitPromptNo;
            }
    if (!yes && !no) return;
    const DiscordPrompt p = *discord_;
    discord_.reset();
    m.suppress();
    if (yes) join_through(p.server, p.code);
    else status(net::online().active() ? "Stayed in this session" : "Did not join", false);
}

void OnlineLobby::render_discord_prompt(Ui& ui) {
    const DiscordPrompt& p = *discord_;
    const bool leaves = net::online().active(), other = p.link && other_server(p.server);
    const float more = leaves && other ? 18.0f : 0.0f; // (the two reasons to ask, one under the other)
    const float w = 440, h = 112 + (other ? 16 : 0) + more, x = (Ui::kWidth - w) / 2, y = 116;
    ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, Color{0, 0, 0, 120}); // modal
    ui.fill_round(x, y, w, h, 8, colors::kPanel);
    ui.frame_round(x, y, w, h, 8, 1, colors::kOutline);
    ui.text_center_in(x, w, y + 14, p.link ? "Join link" : "Discord", colors::kDim);
    ui.text_center_in(x, w, y + 32, "Join session " + net::format_code(p.code) + "?", colors::kText);
    float line = y + 50;
    if (other) {
        // (the name's end is what says whose server it is: a long one loses its start)
        std::string server = p.server;
        if (Ui::text_width(server) > w - 40) {
            while (!server.empty() && Ui::text_width("..." + server) > w - 40) server.erase(0, 1);
            server = "..." + server;
        }
        ui.text_center_in(x, w, line, "This link uses another relay server, not yours:", colors::kDim);
        ui.text_center_in(x, w, line + 16, server, colors::kAccent);
        line += 16 + more;
    }
    if (leaves) ui.text_center_in(x, w, line, "You leave the session you're in now.", colors::kDim);
    const UiRect yes{x + w / 2 - 170, y + h - 38, 160, 24}, no{x + w / 2 + 10, y + h - 38, 160, 24};
    ui.button(yes, "{Cross}: join", hovering(pointer_, yes), false, true);
    ui.button(no, leaves ? "{Circle}: stay" : "{Circle}: cancel", hovering(pointer_, no), false);
    hits_.add({0, 0, Ui::kWidth, Ui::kHeight}, -1); // nothing behind the prompt
    hits_.add(yes, kHitPromptYes);
    hits_.add(no, kHitPromptNo);
}

void OnlineLobby::leave() {
    net::online().close();
    to_start();
    status("Left the session", false);
}

void OnlineLobby::to_lobby(int from, bool host) {
    page_ = kPageLobby, start_row_ = from;
    const Layout l = lobby_layout();
    sel_ = host || l.car.empty() ? row_of(Slot::Course) : row_of(Slot::Car, l.car.front());
    roster_scroll_ = 0;
    drag_scroll_ = -1;
    pointer_.clear();
}

void OnlineLobby::render_start(Ui& ui) {
    themed_header(ui, "ONLINE BATTLE", start_hint(), kBlue);
    const std::vector<LobbyRow> extra = extra_rows();
    const int rows = start_row_count(extra);
    const float step = std::min(24.0f, 230.0f / float(rows - 1)); // (closer together when the page is full)
    for (int i = 0; i < rows; ++i) {
        float y = 46 + i * step + (i >= kName ? 10 : 0);
        bool f = i == sel_;
        if (f) ui.fill_round(40, y - 6, 560, 21, 4, colors::kHighlight);
        else if (hovering(pointer_, {40, y - 6, 560, 21})) ui.frame_round(40, y - 6, 560, 21, 4, 1, colors::kOutline);
        hits_.add({40, y - 6, 560, 21}, kHitRow, i);
        std::string label, v;
        switch (i) {
        case kCreate: label = "Create a session", v = server_.empty() ? "Needs a relay server" : "Get a code to share"; break;
        case kJoinCode:
            label = "Join with a code", v = code_.empty() ? "Enter a code" : net::format_code(net::normalize_code(code_));
            break;
        case kHostIp: label = "Host by address (LAN / port forward)", v = "UDP port " + std::to_string(port_); break;
        case kJoinIp: label = "Join by address", v = address_.empty() ? "Enter an address" : address_; break;
        case kName: label = "Name", v = name_; break;
        case kServer: label = "Relay server", v = server_.empty() ? "None" : server_; break;
        default:
            if (const int k = i - (kServer + 1); k < int(extra.size())) label = extra[size_t(k)].label, v = extra[size_t(k)].value;
            else label = "Back";
            break;
        }
        ui.text(56, y, label, f ? colors::kAccent : colors::kText);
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
    ui.text_center(Ui::kHeight - 62, "Codes need no port forwarding. Players connect directly when they can,", colors::kDim);
    ui.text_center(Ui::kHeight - 50, "or through the relay server.", colors::kDim);
}

// ---- Text entry.

std::string& OnlineLobby::edit_target() {
    switch (edit_) {
    case Edit::Address: return address_;
    case Edit::Name: return name_;
    case Edit::Code: return code_;
    default: return server_;
    }
}

int OnlineLobby::edit_row() const {
    switch (edit_) {
    case Edit::Address: return kJoinIp;
    case Edit::Name: return kName;
    case Edit::Code: return kJoinCode;
    default: return kServer;
    }
}

void OnlineLobby::begin_edit(Edit which, After then) {
    edit_ = which;
    after_edit_ = then;
    editing_ = true;
    edit_backup_ = edit_target();
    if (which == Edit::Server && server_.empty()) server_ = suggested_server(); // (Esc leaves none)
    const bool ours = game_keyboard();
    text_window_ = window();
    start_text_input(text_window_, ours);
    static const char* const kTitles[] = {"Address", "Name", "Session code", "Relay server"};
    if (ours) keyboard_.open(kTitles[int(which)], then == After::Nothing ? "OK" : "Join", which == Edit::Code);
}

void OnlineLobby::end_edit(MenuInput& m, bool keep) {
    if (!keep) edit_target() = edit_backup_;
    if (edit_ == Edit::Name) {
        clean_name(name_);
        if (name_.empty()) name_ = default_name();
    }
    editing_ = false;
    keyboard_.close();
    stop_text_input(text_window_);
    m.suppress(); // the keys typed are no menu input
    remember();
    const After then = std::exchange(after_edit_, After::Nothing);
    if (!keep) return;
    if (then == After::JoinCode && !code_.empty()) {
        if (!server_.empty()) join_code();
        else if (edit_ != Edit::Server) begin_edit(Edit::Server, After::JoinCode); // then the relay server
    } else if (then == After::JoinAddress && !address_.empty()) {
        join();
    }
}

// ---- The lobby page.

std::vector<OnlineLobby::Row> OnlineLobby::rows() const {
    const Layout l = lobby_layout();
    std::vector<Row> r{{Slot::Roster}};
    for (int id : l.grid) r.push_back({Slot::Grid, id});
    r.push_back({Slot::Course});
    r.push_back({Slot::Laps});
    r.push_back({Slot::Ghost});
    for (int id : l.rules) r.push_back({Slot::Rules, id});
    for (int id : l.car) r.push_back({Slot::Car, id});
    r.push_back({Slot::Go});
    r.push_back({Slot::Kick});
    return r;
}

int OnlineLobby::row_of(Slot s, int id) const {
    const std::vector<Row> r = rows();
    for (size_t i = 0; i < r.size(); ++i)
        if (r[i].slot == s && (s != Slot::Grid && s != Slot::Rules && s != Slot::Car ? true : r[i].id == id)) return int(i);
    return 0;
}

void OnlineLobby::open_page(int page) {
    page_ = page;
    pointer_.clear();
}

void OnlineLobby::back_to_lobby(int row_id) {
    page_ = kPageLobby;
    const std::vector<Row> r = rows();
    for (size_t i = 0; i < r.size(); ++i)
        if ((r[i].slot == Slot::Grid || r[i].slot == Slot::Rules || r[i].slot == Slot::Car) && r[i].id == row_id) sel_ = int(i);
    pointer_.clear();
}

void OnlineLobby::back_to_lobby() {
    page_ = kPageLobby;
    pointer_.clear();
}

int OnlineLobby::roster_rows(const OnlineLobby& l) {
    return int(net::online().players().size()) + l.roster_extra_count();
}

float OnlineLobby::roster_row_h() const { return roster_two_lines() ? 2 * kRosterRowH : kRosterRowH; }
int OnlineLobby::roster_visible() const { return roster_two_lines() ? kRosterVisible / 2 : kRosterVisible; }

void OnlineLobby::clamp_roster_scroll() {
    const float limit = float(std::max(0, roster_rows(*this) - roster_visible())) * roster_row_h();
    roster_scroll_ = std::clamp(roster_scroll_, 0.0f, limit);
}

void OnlineLobby::update_lobby(MenuInput& m) {
    const std::vector<Row> r = rows();
    const int n = int(r.size());
    row_pointer(sel_, [&](int row, int h, bool cross) {
        if (row < 0) leave(); // the footer
        else lobby_action(row, h, cross);
        return page_ == kPageLobby;
    }, n, nullptr, &roster_scroll_, &kRosterView, 3 * roster_row_h());
    if (page_ != kPageLobby) return;
    const net::Session& ns = net::online();
    clamp_roster_scroll();
    const int first = roster_rows(*this) > roster_visible() ? 0 : 1;
    const int last = ns.is_host() ? n - 1 : n - 2;
    const int before = sel_;
    sel_ = std::clamp(sel_, first, last);
    const int count = last - first + 1;
    sel_ = first + (sel_ - first + m.vertical() + count) % count;
    if (sel_ != before) kick_armed_ = false;
    if (m.pressed(PadButton::Triangle)) {
        leave();
        return;
    }
    int h = m.horizontal();
    if (m.pressed(PadButton::L1)) h = -10;
    if (m.pressed(PadButton::R1)) h = 10;
    bool cross = m.pressed(PadButton::Cross);
    if (h || cross) lobby_action(sel_, h, cross);
    if (page_ != kPageLobby) drag_scroll_ = -1;
}

// Left / Right (`h`, or an arrow) and Cross (or a click) on a lobby row.
void OnlineLobby::lobby_action(int index, int h, bool cross) {
    net::Session& ns = net::online();
    const std::vector<Row> all = rows();
    if (index < 0 || index >= int(all.size())) return;
    const Row row = all[size_t(index)];
    switch (row.slot) {
    case Slot::Roster:
        roster_scroll_ += float(h) * roster_row_h();
        clamp_roster_scroll();
        return;
    case Slot::Grid:
    case Slot::Rules:
    case Slot::Car: row_action(row.id, h, cross); break;
    case Slot::Course:
        if (!ns.is_host() || courses_.empty()) break;
        if (cross) { // the course page
            open_course_page();
            break;
        }
        if (!h) break;
        course_sel_ = (course_sel_ + h % int(courses_.size()) + int(courses_.size())) % int(courses_.size());
        settings_changed();
        break;
    case Slot::Laps:
        if (!ns.is_host() || !h) break;
        laps_ = std::clamp(laps_ + (h > 0 ? 1 : -1), 1, 99);
        settings_changed();
        break;
    case Slot::Ghost: {
        if (!ns.is_host() || !h) break;
        int k = 0;
        for (int j = 0; j < kGhostSteps; ++j)
            if (kGhostMs[j] == ghost_ms_) k = j;
        ghost_ms_ = kGhostMs[std::clamp(k + (h > 0 ? 1 : -1), 0, kGhostSteps - 1)];
        settings_changed();
        break;
    }
    case Slot::Go:
        if (!cross) break;
        if (ns.is_host() && ns.relay_wait().waiting) { // in the relay's queue: give up waiting
            ns.cancel_start();
            status("Stopped waiting for the relay server", false);
        } else if (ns.is_host()) {
            if (std::string why = course_problem(); !why.empty()) status(why, true);
            else if (std::string why = start_problem(); !why.empty()) status(why, true);
            else if (everyone_ready()) start();
            else status(ns.players().size() < 2 ? "Waiting for players to join" : "Not everyone is ready", true);
        } else if (ns.joined()) {
            const bool ready = my_ready();
            std::string why = ready_problem(), not_here = remote_problem();
            if (!ready && !ns.course_ready()) status(ns.course_problem(), true);
            else if (!ready && !why.empty()) status("Your car: " + why, true);
            else if (!ready && !not_here.empty()) status(not_here, true);
            else set_my_ready(!ready);
        }
        return;
    case Slot::Kick: {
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
    }
    remember();
}

void OnlineLobby::render_roster(Ui& ui, const net::Session& ns) {
    const int count = roster_rows(*this);
    const int humans = int(ns.players().size());
    const bool two = roster_two_lines();
    const float row_h = roster_row_h();
    const int visible = roster_visible();
    ui.text(33, 36, "GRID  /  " + std::to_string(humans) + (humans == 1 ? " player" : " players") + roster_extra_title(),
            colors::kText);
    ui.text(33, 49, "Driver", colors::kDim);
    if (!two) {
        ui.text(115, 49, "Car", colors::kDim);
        ui.text(224, 49, "Status", colors::kDim);
        ui.text_right(309, 49, "Link (ms)", colors::kDim);
    }
    clamp_roster_scroll();
    const int first = int(roster_scroll_ / row_h);
    int index = 0;
    float y = kRosterView.y + 3;
    const int end = first + visible;
    auto stripe = [&] {
        if (index % 2) ui.fill_round(28, y - 3, 283, row_h, 3, kLobbyStripe);
    };
    // The car: beside the driver (one line a player), or on the second line with its figures at the right.
    auto car_cell = [&](const std::string& text, const std::optional<u32>& rgb, bool blocked, const std::string& figures) {
        if (!two) {
            if (rgb) draw_paint_chip(ui, 103, y, 8, 8, *rgb, false);
            ui.text(115, y, Ui::clip(text, 105), blocked ? colors::kBad : colors::kText); // cannot race here
            return;
        }
        const float line = y + kRosterLineH;
        float right = 309;
        if (!figures.empty()) {
            ui.text_right(right, line, figures, colors::kDim);
            right -= Ui::text_width(figures) + 10;
        }
        if (rgb) draw_paint_chip(ui, 41, line, 8, 8, *rgb, false);
        ui.text(53, line, Ui::clip(text, std::max(0.0f, right - 53)), blocked ? colors::kBad : colors::kText);
    };
    const u16 gms = shown_ghost_ms();
    for (const net::Player& p : ns.players()) {
        if (index >= end) break;
        if (index++ < first) continue;
        stripe();
        const bool me = int(p.id) == ns.my_id();
        // Our row: a lighter stripe, not the selection's blue and yellow (the grid's rows are not chosen).
        if (me) ui.fill_round(28, y - 3, 283, row_h, 3, Color{33, 50, 78});
        const std::string name = Ui::clip(p.name, two ? 170 : 62);
        ui.text(33, y, name, colors::kText);
        const RosterCar car = roster_car(p);
        car_cell(car.text, car.rgb, car.blocked, car.figures);
        if (ns.is_host())
            for (const net::Session::FlagRecord& f : ns.flags())
                if (f.suspect == p.id) {
                    // has warnings (details on "Remove a player")
                    ui.text(two ? 33 + Ui::text_width(name) + 4 : 94, y, "!", colors::kBad);
                    break;
                }
        const bool course = ns.is_host() && p.id && ns.settings().course_mod && !p.course_ready;
        const bool confirmed = p.id == 0 || (!course && player_ready(p));
        const char* st = p.id == 0 ? "HOST" : course ? "Course" : confirmed ? "Ready" : "Waiting";
        if (confirmed) ui.fill_round(221, y - 2, Ui::text_width(st) + 6, 13, 3, kGreen.fill);
        ui.text(224, y, st, confirmed ? Color{187, 250, 211} : colors::kDim);
        if (!me) {
            net::Link l = ns.link(p.id);
            if (l.known) {
                std::string t = std::string(l.direct ? "P2P " : l.relay ? "Relay " : "Host ") + std::to_string(int(l.rtt_ms + 0.5));
                bool ghost = gms && l.rtt_ms > gms;
                ui.text_right(309, y, Ui::clip(t, 52), ghost ? colors::kBad : l.direct ? colors::kGood : colors::kDim);
            }
        }
        y += row_h;
    }
    // The side's rows after the players.
    int k = std::max(0, first - humans);
    for (const RosterExtra& c : roster_extras(k, std::max(0, end - humans))) {
        index = humans + k + 1;
        stripe();
        ui.text(33, y, two ? Ui::clip(c.name, 170) : c.name, colors::kDim);
        car_cell(c.car.empty() ? "Loading..." : c.car, c.rgb, c.blocked, c.figures);
        ui.text(224, y, c.status, colors::kDim);
        y += row_h;
        ++k;
    }
    if (!ns.joined()) ui.text(33, y, "Connecting...", colors::kDim);
    ui.scrollbar(kRosterView, float(count) * row_h, float(first) * row_h);
    if (count > visible) {
        const std::string range =
            std::to_string(first + 1) + "-" + std::to_string(std::min(count, first + visible)) + " of " + std::to_string(count);
        draw_row(ui, 0, kRosterView.y + kRosterView.h + 5, sel_ == 0, "Scroll grid", range, true, true, 196, 312, 0, "",
                 colors::kDim, 23, {&kBlue});
    }
}

void OnlineLobby::render_lobby(Ui& ui, const net::Session& ns) {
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
            ui.text_right(head_right, 6, "Getting a code...", colors::kDim);
            head_right -= Ui::text_width("Getting a code...") + 12;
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
    const bool ready = my_ready();
    const bool host = ns.is_host();
    const std::string course_id = host ? course_label() : shown_course();
    std::string course = course_id;
    for (const LobbyCourse& e : courses_)
        if (e.label == course_id) course = e.name;
    if (!host && !ns.course_ready()) course = ns.settings().course_mod->name + " (mod)";

    const std::vector<Row> all = rows();
    const Layout layout = lobby_layout();
    const float row_height = layout.rules.size() + layout.car.size() > 10 ? 13 : 14; // (a side with more rows: closer together)
    constexpr float rules_top = 30;
    const float rules_h = 18 + row_height * float(3 + layout.rules.size()) - 1;
    const float car_top = rules_top + rules_h + 6;
    const float car_h = 18 + row_height * float(layout.car.size()) - 1;
    const float session_top = car_top + car_h + 6;
    const float session_row_y = session_top + 20;
    constexpr float session_row_step = 18;
    lobby_panel(ui, {20, 30, 306, 280}, kBlue);
    lobby_panel(ui, {336, rules_top, 284, rules_h}, kBlue);
    lobby_panel(ui, {336, car_top, 284, car_h}, kRed);
    lobby_panel(ui, {336, session_top, 284, 34 + (host ? session_row_step : 0)}, kBlue);
    render_roster(ui, ns);
    ui.text(347, rules_top + 5, "RACE RULES", colors::kText);
    ui.text_right(609, rules_top + 5, host ? "Host controls" : "Set by host", colors::kText);
    ui.text(347, car_top + 5, "YOUR CAR", colors::kText);
    ui.text(347, session_top + 4, "SESSION", colors::kText);

    auto preview_card = [&](const UiRect& rect, const char* title, const std::string& name, int row, bool interactive,
                            const MenuTint& tint) {
        const bool hot = interactive && (sel_ == row || hovering(pointer_, rect));
        ui.fill_round(rect.x, rect.y, rect.w, rect.h, 4, hot ? tint.fill : kLobbyStripe);
        ui.frame_round(rect.x, rect.y, rect.w, rect.h, 4, 1, hot ? tint.edge : kLobbyBorder);
        ui.text(rect.x + 7, rect.y + 5, title, hot ? colors::kText : colors::kDim);
        ui.text(rect.x + 7, rect.bottom() - 13, Ui::clip(name, rect.w - 14), colors::kText);
        if (interactive) hits_.add(rect, kHitRow, row);
        return SDL_FRect{rect.x + 4, rect.y + 17, rect.w - 8, rect.h - 32};
    };
    if (!course.empty()) {
        const SDL_FRect still = preview_card({28, 193, 130, 81}, "COURSE", course, row_of(Slot::Course), host, kBlue);
        draw_course_card(ui, course_id, still);
    }
    if (const std::string car = car_card_name(); !car.empty() && !layout.car.empty()) {
        const SDL_FRect view = preview_card({164, 193, 148, 81}, "YOUR CAR", car, row_of(Slot::Car, layout.car.front()), !ready, kRed);
        draw_car_card(ui, view);
    }

    const float personal_y = car_top + 18;
    constexpr float value_x = 461;
    std::string detail;
    Color detail_color = colors::kDim;
    // The row at `index` of all: where its panel puts it.
    int grid_k = 0, rules_k = 0, car_k = 0, session_k = 0;
    auto row = [&](int index, const LobbyRow& r, const MenuTint* button = nullptr) {
        const Slot slot = all[size_t(index)].slot;
        float y = 0, left = 340, right = 616, vx = value_x;
        LobbyRowLook look{&kBlue};
        switch (slot) {
        case Slot::Grid:
            y = 287 + row_height * float(grid_k++), left = 26, right = 312, vx = 153;
            look.button = &kBlue, look.stepper = true;
            break;
        case Slot::Car: y = personal_y + row_height * float(car_k++), look.tint = &kRed; break;
        case Slot::Go:
        case Slot::Kick:
            y = session_row_y + session_row_step * float(session_k++), left = 342, right = 614;
            look.button = button;
            break;
        default: y = rules_top + 18 + row_height * float(rules_k++); break;
        }
        draw_row(ui, index, y, index == sel_, r.label, r.value, r.enabled, r.arrows, vx, right, r.indent,
                 r.opens && r.enabled ? ">" : "", index == sel_ ? colors::kAccent : colors::kDim, left, look);
        if (r.indent > 0 || slot == Slot::Grid || slot == Slot::Rules || slot == Slot::Car)
            draw_row_extra(ui, all[size_t(index)].id, y, vx, r.arrows);
        if (index == sel_ && !r.hint.empty()) detail = r.hint, detail_color = r.hint_color;
    };
    for (size_t i = 0; i < all.size(); ++i) {
        const Row& rw = all[i];
        LobbyRow r;
        switch (rw.slot) {
        case Slot::Roster: continue; // (drawn with the grid)
        case Slot::Grid:
        case Slot::Rules:
        case Slot::Car: r = lobby_row(rw.id); break;
        case Slot::Course: r = lobby_row_of(0, "Course", course, host, host, host ? "{Cross}: choose a course" : ""); break;
        case Slot::Laps: r = lobby_row_of(0, "Laps", std::to_string(host ? laps_ : shown_laps()), host, host); break;
        case Slot::Ghost: r = lobby_row_of(0, "Ghost cars", ghost_text(shown_ghost_ms()), host, host); break;
        case Slot::Go: {
            // "Relay busy: 2nd in line, about 3 min" while the race waits for the relay's link slots.
            const std::string wait = net::relay_wait_text(ns.relay_wait());
            const std::string problem = course_problem();
            const bool on = !wait.empty() || (ns.joined() && problem.empty() && (!host || everyone_ready()));
            if (!wait.empty())
                r = lobby_row_of(0, host ? "Cancel start" : ready ? "Unready" : "Ready", wait, true, false,
                                 wait + " - the race starts by itself");
            else if (!problem.empty())
                r = lobby_row_of(0, host ? "Start race" : "Ready", host ? "Waiting for course" : "Course required", false, false, problem);
            else
                r = lobby_row_of(0, host ? "Start race" : ready ? "Unready" : "Ready",
                                 host ? (everyone_ready() ? "Everyone is ready" : "Waiting for players") : ready ? "Waiting for host" : "",
                                 on, false);
            row(int(i), r, r.label == "Cancel start" ? &kRed : &kGreen);
            continue;
        }
        case Slot::Kick: {
            if (!host) continue;
            std::vector<const net::Player*> k = kickable(ns);
            if (k.empty()) r = lobby_row_of(0, "Remove a player", "No other players", false, false);
            else {
                const net::Player* p = k[size_t(std::clamp(kick_sel_, 0, int(k.size()) - 1))];
                r = lobby_row_of(0, kick_armed_ ? "Confirm removal" : "Remove a player", p->name, true, true, warnings_of(ns, p->id));
            }
            row(int(i), r, &kRed);
            continue;
        }
        }
        row(int(i), r);
    }
    // The car's problem: a short mark on the YOUR CAR bar whatever row is chosen, the reason below while one of
    // its rows is (or no row has a hint of its own).
    const std::string not_here = ns.joined() ? remote_problem() : "";
    const std::string warning = car_warning();
    if (!warning.empty()) {
        ui.text_right(609, car_top + 5, "! Not allowed in this lobby", Color{255, 196, 196}); // (kBad is lost on the red bar)
        if (sel_ >= 0 && sel_ < int(all.size()) && all[size_t(sel_)].slot == Slot::Car) detail = warning, detail_color = colors::kBad;
    }
    if (!not_here.empty()) detail = not_here, detail_color = colors::kBad;
    else if (!warning.empty() && detail.empty()) detail = warning, detail_color = colors::kBad;
    if (sel_ == 0 && roster_rows(*this) > roster_visible() && detail.empty())
        detail = "{Left/Right}: scroll grid   {L1}/{R1}: jump ten rows";
    if (!overlay_busy() && (host || ns.course_ready()) && !detail.empty()) ui.text_center(316, Ui::clip(detail, 600), detail_color);
    footer_actions(ui, "{Up/Down}: choose   {Left/Right}: change   {Cross}: confirm", {{"{Triangle}: leave", kFootLeave}}, hits_,
                   kHitFooter, pointer_);
    ui.fill(0, ui.height() - 16, ui.width(), 1, kLobbyBorder);
}

} // namespace gt3r
