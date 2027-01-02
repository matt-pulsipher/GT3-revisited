#include "app/online_lobby.h"

#include "app/lobby_pickers.h"

#include "base/config.h"
#include "vfs/vfs.h"

#include "base/log.h"
#include "net/join_link.h"
#include "net/saved_servers.h"
#include "net/rendezvous.h"
#include "net/start_delay.h"
#include "net/socket.h"

#include <SDL3/SDL_clipboard.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace gt3r {

namespace {

// Ghost above this round trip (0 = always collide).
constexpr u16 kGhostMs[] = {0, 80, 100, 150, 200, 300};
constexpr int kGhostSteps = int(sizeof(kGhostMs) / sizeof(kGhostMs[0]));
std::string ghost_text(u16 ms) { return ms ? "Above " + std::to_string(ms) + " ms ping" : "Never"; }

// The same rule and labels in every game's lobby. This never installs or
// approves a script on another player's machine.
struct OverlayChoice { const char* key; const char* label; const char* hint; };
constexpr OverlayChoice kOverlays[] = {
    {"off", "Off", "Race display mods are off for everyone."},
    {"player", "Player only", "Mods can show your own gauges and lap times."},
    {"full", "Full", "Mods can also show opponents on a radar or leaderboard."},
};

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

LobbyRow lobby_paint_row(int id, std::span<const PaintInfo> paints, int paint, bool garage, bool ready) {
    const int count = int(paints.size());
    if (!count) return lobby_row_of(id, "Color", "-", false, false);
    const int current = garage ? 0 : std::clamp(paint, 0, count - 1);
    std::string value = paints[size_t(current)].name;
    if (garage || count == 1) {
        if (value.empty()) value = garage ? "Garage paint" : "Fixed finish";
    } else {
        if (!value.empty()) value += "  ";
        value += std::to_string(current + 1) + " of " + std::to_string(count);
    }
    const bool editable = !ready && !garage && count > 1;
    auto row = lobby_row_of(id, "Color", std::move(value), editable, editable);
    row.indent = 26;
    return row;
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
    net::start_delay().watch(ns);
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
    const std::string why = library ? course_download_.update(ns, *library, external_course_source()) : "course downloads are unavailable";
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
        prompt_ = {};
        m.suppress();
    }
    if (ns.course_ready()) {
        course_sel_ = find_course(ns.course(), course_sel_);
        if (downloading) status("Installed " + mod.name, false);
        return;
    }
    if (my_ready()) set_my_ready(false);
    if (course_download_.prompting() && previous != course_download_.prompt()) back_to_lobby();
}

// ---- Each frame.

void OnlineLobby::lobby_update(MenuInput& m) {
    if (page_ == kPageLobby && notice_seconds_ > 0) notice_seconds_ -= m.dt();
    net::Session& ns = net::online();
    if (in_race_) { // back from the race
        in_race_ = false;
        m.suppress();
        pointer_.clear();
        back_from_race();
    }
    const int previous_page = page_;
    opening_frame();
    poll_session();
    if (in_race_) return; // the race began
    if (ns.active() && ns.no_mods()) {
        if (has_mods()) {
            leave();
            status("Stock server. Disable all mods for this disc and reconnect.", true);
            return;
        }
        if (!stock_applied_ && ns.joined()) {
            stock_applied_ = true;
            if (ns.is_host()) settings_changed();
            status("Server rules: mods and race overlays disabled", false);
        }
    }
    if (auto result = ns.take_report_status(); !result.empty()) status(result, false);
    const bool prompt_before = discord_.has_value(), download_before = modal_open();
    course_frame(m);
    lan_frame(m);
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
    // A disconnect or a roster change can dismiss a picker mid-input. Never
    // apply that press to the page that just replaced it.
    if (page_ != previous_page) {
        pointer_.clear();
        m.suppress();
        return;
    }
    open_launch_session();
    announce_session();
    run_script();
    discord_frame();
    if (discord_) {
        if (!prompt_before) {
            pointer_.clear();
            prompt_ = {};
            return;
        }
        update_discord_prompt(m);
        return;
    }
    if (editing_) { // text entry has the keyboard (lobby_event); a click outside its dialog does nothing
        if (!keyboard_.is_open()) edit_pointer(m);
        else if (TextKeyboard::Result r = keyboard_.update(m, pointer_.take(), edit_target()); r != TextKeyboard::Result::None)
            end_edit(m, r == TextKeyboard::Result::Done);
        return;
    }
    if (page_ != kPageStart && course_download_.prompting()) {
        const std::optional<bool> yes = accept_course_script() ? std::optional(true) : download_answer(m, true);
        if (!yes) return;
        m.suppress();
        if (*yes) course_download_.accept(ns);
        else leave();
        return;
    }
    if (page_ != kPageStart && modal_open()) {
        if (!download_before) {
            pointer_.clear();
            prompt_ = {};
            return;
        }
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
    case K::Joined:
        // The grid already shows who joined and how each player connects.
        // Retire the connection progress without covering the previews.
        if (!status_bad_) status_.clear();
        break;
    case K::Rejected:
    case K::Disconnected:
        if (ns.update_required() && !net::official_server(ns.server_text())) {
            status("This server requires another game version. Check for updates in Settings.", true);
        } else if (ns.update_required()) {
            note_update_required(*ns.update_required());
            open_update_dialog();
            status(update_text(), true);
        } else {
            status((e.kind == K::Rejected ? "The host refused: " : "Disconnected: ") + e.text, true);
        }
        to_start();
        break;
    case K::Retire:
        if (e.player == kicking_id_) kick_ = {};
        if (const net::Player* p = ns.player(e.player)) status(p->name + " left", false);
        else status("A player left", false);
        break;
    case K::Settings: course_sel_ = find_course(e.course, course_sel_); break;
    case K::Link: break;
    case K::Load:
        if (start_race(e)) begin_race();
        return false;
    case K::Queue:
        if (ns.update_required() && net::official_server(ns.server_text())) {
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
    if (has_overview()) reset_views();
    in_race_ = true;
    page_ = kPageLobby; // a page of the side's left open closes for the race
    close_side_page();
}

void OnlineLobby::lobby_render(Ui& ui) {
    net::Session& ns = net::online();
    ui.clear();
    hits_.clear();
    if (page_ != last_page_) {
        last_page_ = page_;
        follow_ = true;
    }
    // Use the device for this frame, including a controller picked up mid-edit.
    if (editing_ && !keyboard_.is_open() && (game_keyboard() || ui.touch() || ui.menu_device() == MenuDevice::Controller)) {
        keyboard_.open(edit_title(), edit_confirm(), edit_ == Edit::Code || edit_ == Edit::Invitation || edit_ == Edit::Link);
    }
    if (page_ == kPageStart) {
        render_start(ui);
        if (choices_.active()) choices_.draw(ui);
    }
    else if (page_ == kPageLobby) render_lobby(ui, ns);
    else side_page_render(ui);
    if (overlay_busy() && page_ == kPageLobby) render_overlay(ui);
    if (keyboard_.is_open()) keyboard_.draw(ui, edit_target());
    const auto& mod = ns.settings().course_mod;
    if (page_ != kPageStart && course_download_.prompting() && mod) {
        const net::Player* host = ns.player(0);
        render_download_question(ui, {DownloadKind::Course, host ? host->name : "Host", mod->name, mod->size});
    } else if (page_ != kPageStart && modal_open()) modal_render(ui);
    if (discord_) render_discord_prompt(ui);
    if (mod && !ns.is_host() && ns.download(mod->hash))
        render_download_progress(ui, mod->name, ns.download(mod->hash)->received, mod->size);
}

bool OnlineLobby::lobby_clickable(float x, float y) const {
    const HitArea* h = hits_.at(x, y);
    if (!discord_ && download_sources_.active()) return download_sources_.clickable(x, y);
    if (discord_ || (page_ != kPageStart && (course_download_.prompting() || modal_open()))) return h && (h->id == kHitPromptYes || h->id == kHitPromptNo);
    if (keyboard_.is_open()) return keyboard_.clickable(x, y);
    if (kick_.active()) return kick_.clickable(x, y);
    if (choices_.active()) return choices_.clickable(x, y);
    if (page_ >= kFirstSidePage) {
        if (std::optional<bool> c = side_page_clickable(x, y)) return *c;
        return h || side_table_.clickable(x, y);
    }
    return h || primary_.clickable(x, y) || secondary_.clickable(x, y);
}

void OnlineLobby::lobby_event(MenuInput& m, const SDL_Event& e) {
    if (discord_ || (page_ != kPageStart && (course_download_.prompting() || modal_open()))) {
        pointer_.event(e, true);
        return;
    }
    if (page_ < kFirstSidePage || !side_page_event(e)) pointer_.event(e, true);
    if (!editing_) return;
    // Letters only type (W is also Cross, Space Circle, ...). The arrows
    // still move between keys on the on-screen keyboard.
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key != SDLK_UP && e.key.key != SDLK_DOWN &&
        e.key.key != SDLK_LEFT && e.key.key != SDLK_RIGHT)
        m.suppress();
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_V && (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) &&
        (edit_ == Edit::Invitation || edit_ == Edit::Link || edit_ == Edit::Server || edit_ == Edit::Code)) {
        auto value = paste_session_text();
        if (!value.empty()) edit_target() = std::move(value);
        return;
    }
    if (const TextKeyboard::Result r = text_field_event(e, edit_target(), false); r != TextKeyboard::Result::None)
        end_edit(m, r == TextKeyboard::Result::Done);
}

// ---- The lobby's settings.

net::HudPolicy host_hud_policy(const IniDocument& cfg) {
    const auto policy = cfg.get("online", "hud_overlays");
    for (size_t i = 0; i < std::size(kOverlays); ++i)
        if (policy == kOverlays[i].key) return net::HudPolicy(i);
    return net::HudPolicy::Off;
}

void OnlineLobby::load_lobby_config(const std::string& course) {
    IniDocument& cfg = config();
    auto num = [&](const char* key, const std::string& def, int lo, int hi) {
        return std::clamp(std::atoi(cfg.get("online", key).value_or(def).c_str()), lo, hi);
    };
    name_ = cfg.get("online", "name").value_or(default_name());
    clean_name(name_);
    address_ = cfg.get("online", "address").value_or("");
    server_ = cfg.get("online", "server").value_or(default_server());
    server_choices_ = net::SavedServers(cfg).addresses;
    if (page_ == kPageStart && start_view_ == StartView::Home) sel_ = community_selected() ? kPublic : kCreate;
    server_names_.clear();
    if (const auto* section = cfg.find("community_names")) {
        for (const auto& [field, value] : section->entries) {
            const auto sep = value.find(' ');
            if (field == "server" && sep != value.npos && sep + 1 < value.size())
                server_names_[value.substr(0, sep)] = value.substr(sep + 1);
        }
    }
    code_ = cfg.get("online", "code").value_or("");
    port_ = u16(num("port", std::to_string(default_port()), 1, 65535));
    course_sel_ = find_course(cfg.get("online", "course").value_or(course), 0);
    laps_ = num("laps", "2", 1, 99);
    ghost_ms_ = u16(num("ghost_ms", "150", 0, 1000));
    hud_overlays_ = host_hud_policy(cfg);
}

void OnlineLobby::remember() {
    IniDocument& cfg = config();
    cfg.set("online", "name", name_);
    cfg.set("online", "address", address_);
    net::SavedServers saved(cfg);
    saved.select(cfg, server_);
    server_choices_ = std::move(saved.addresses);
    cfg.set("online", "code", code_);
    cfg.set("online", "course", course_label());
    cfg.set("online", "laps", std::to_string(laps_));
    cfg.set("online", "ghost_ms", std::to_string(ghost_ms_));
    cfg.set("online", "hud_overlays", kOverlays[size_t(hud_overlays_)].key);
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

void OnlineLobby::reset_views() {
    panel_ = RoomPanel::Overview;
    overview_sel_ = 1;
    primary_.reset();
    secondary_.reset();
    side_table_.reset();
    follow_ = true;
    roster_ = {};
    choices_.close();
    kick_ = {};
    hits_.clear();
    pointer_.clear();
}

OnlineLobby::Tap OnlineLobby::input(const MenuInput& m, MenuTable& primary, MenuTable* secondary, MenuScroll* roster) {
    primary.tick(m.dt());
    if (secondary) secondary->tick(m.dt());
    if (roster) roster->tick(m.dt());
    using K = MenuAction::Kind;
    using Hit = MenuFields::Kind;
    for (const auto& a : pointer_.take()) {
        if (a.kind == K::Back) return {-1, 0, true};
        if (a.kind == K::Click) {
            if (const auto* hit = hits_.at(a.x, a.y)) {
                if (hit->id == kHitBack) return {-1, 0, true};
                if (hit->id == kHitCode || hit->id == kHitLink) {
                    copy_code(hit->id == kHitLink);
                    return {};
                }
                if (hit->id == kHitSection) return {hit->arg, 0, false, false, true};
                if (hit->id == kHitRow) return {hit->arg};
            }
        }
        auto h = primary.input(a);
        if (secondary) {
            const auto s = secondary->input(a);
            if (s.kind != Hit::None) h = s;
        }
        if (roster) roster->input(a);
        if (h.kind == Hit::Hover && page_ == kPageStart && start_view_ == StartView::Races && h.row >= kRoom)
            sel_ = h.row;
        if (h.kind == Hit::None || h.kind == Hit::Hover) continue;
        return {h.row, h.kind == Hit::Less ? -1 : h.kind == Hit::More ? 1 : 0, false, h.value};
    }
    return {};
}

bool OnlineLobby::copy_session_text(const std::string& text) { return SDL_SetClipboardText(text.c_str()); }

std::string OnlineLobby::paste_session_text() {
    char* text = SDL_GetClipboardText();
    if (!text) return {};
    const auto value = trim(text);
    std::string result;
    if (value.size() <= TextKeyboard::kMaxLength && value.find_first_of("\r\n") == value.npos) result = value;
    SDL_free(text);
    return result;
}

void OnlineLobby::copy_address(int i) {
    if (i < 0 || size_t(i) >= lan_addresses_.size()) return;
    if (copy_session_text(lan_addresses_[size_t(i)])) status("LAN address copied", false);
    else status("Could not copy to the clipboard", true);
}

void OnlineLobby::copy_code(bool link) {
    const net::Session& ns = net::online();
    if (!ns.via_server() && ns.is_host() && !lan_addresses_.empty()) {
        if (lan_addresses_.size() == 1) return copy_address(0);
        choice_ = Choice::Address;
        return choices_.open("Copy LAN address", lan_addresses_, 0);
    }
    if (!ns.via_server() || ns.session_code().empty() || (link && !can_invite())) return;
    const std::string code = net::format_code(ns.session_code());
    const std::string text = link ? net::join_link(net::join_link_config().scheme, code, ns.server_text()) : code;
    if (text.empty() || !copy_session_text(text)) return status("Could not copy to the clipboard", true);
    status(link ? "Invite link copied" : "Session code " + code + " copied", false);
}

// Only explicit confirmation can join a session. A right click cancels; a click off the two buttons does nothing.
void OnlineLobby::edit_pointer(MenuInput& m) {
    // The first controller press can arrive before its keyboard is drawn.
    if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return end_edit(m, false);
    if (m.pressed(PadButton::Start)) return end_edit(m, true);
    for (const auto& a : pointer_.take()) {
        if (a.kind == MenuAction::Kind::Back) return end_edit(m, false);
        if (a.kind != MenuAction::Kind::Click) continue;
        const auto* h = hits_.at(a.x, a.y);
        if (h && h->id == kHitPromptYes) return end_edit(m, true);
        if (h && h->id == kHitPromptNo) return end_edit(m, false);
    }
}

// ---- A session asked for at launch.

void OnlineLobby::open_launch_session() {
    if (page_ != kPageStart || editing_ || discord_ || opening_ || net::online().active() || !launch_session_requested()) return;
    const LaunchSession s = std::exchange(launch_session(), {});
    // Too old for the relay: the update dialog, as the start page's rows (direct IP stays open).
    if (update_required() && net::official_server(s.server.empty() ? server_ : s.server)) {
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
    if (!announce_ || opening_) return;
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
    if (page_ >= kFirstSidePage) close_side_page();
    page_ = kPageStart;
    start_view_ = start_row_ == kPublic ? StartView::Races : StartView::Home;
    sel_ = start_row_ == kPublic ? kRefresh : start_row_;
    browser_.reset(); // discard stale results after a session
    browser_server_.clear();
    course_download_ = {};
    course_error_.clear();
    reset_views();
}

// The lobbies of the local network: asked for while the start page is open, answered for while a session hosted by address is.
void OnlineLobby::lan_frame(const MenuInput& m) {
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
    std::vector<net::FoundLobby> found;
    if (!asks) lan_search_.reset();
    else {
        if (!lan_search_) {
            lan_search_ = std::make_unique<net::Discovery>(side->wire);
            lan_search_->search(side->loopback);
        }
        lan_search_->poll();
        // Resolve a tap or confirmation against the rows the player saw. Discovery
        // keeps running through a press, a drag or a dialog over the list.
        if (pointer_.contact_pending() || m.pressed(PadButton::Cross) || m.pressed(PadButton::Circle)) return;
        for (net::FoundLobby& f : lan_search_->found())
            if (f.disc == side->disc && found.size() < size_t(kLanRows)) found.push_back(std::move(f));
    }
    if (page_ == kPageStart && sel_ >= kLan && sel_ < kAid) {
        const size_t i = size_t(sel_ - kLan);
        const auto host = std::find_if(found.begin(), found.end(), [&](const auto& f) {
            return i < lan_found_.size() && f.address == lan_found_[i].address;
        });
        const int next = host == found.end() ? kJoinIp : kLan + int(host - found.begin());
        if (next != sel_) sel_ = next, follow_ = true;
    }
    lan_found_ = std::move(found);
}

bool OnlineLobby::community_selected() const {
    return !server_.empty() && !net::official_server(server_);
}

int OnlineLobby::active_server_row() const {
    const auto key = net::server_key(server_);
    for (size_t i = 0; i < server_choices_.size(); ++i)
        if (net::server_key(server_choices_[i]) == key) return kSaved + int(i);
    return kServer;
}

std::string OnlineLobby::server_label(const std::string& address) const {
    if (address.empty()) return "No relay";
    const auto key = net::server_key(address);
    if (key == net::kOfficialServer) return "Revisited Official";
    const auto it = server_names_.find(key);
    return it == server_names_.end() ? address : it->second;
}

void OnlineLobby::show_start(StartView view, int row) {
    start_view_ = view;
    sel_ = row;
    status("", false);
    reset_views();
}

void OnlineLobby::select_server(std::string address) {
    if (net::server_key(address) != net::server_key(server_)) code_.clear();
    server_ = std::move(address);
    remember();
    show_start(StartView::Home, community_selected() ? kPublic : kCreate);
}

OnlineLobby::StartList OnlineLobby::start_page() {
    StartList page;
    auto add = [&](int id, std::string label, std::string value = {}, std::string heading = {}, std::string hint = {}) {
        page.push_back({lobby_row_of(id, std::move(label), std::move(value), true, false, std::move(hint)), std::move(heading)});
    };
    if (start_view_ == StartView::Servers) {
        const auto key = net::server_key(server_);
        for (size_t i = 0; i < server_choices_.size(); ++i) {
            const auto& address = server_choices_[i];
            add(kSaved + int(i), server_label(address), net::server_key(address) == key ? "Selected" : "",
                i == 0 ? "Servers" : "", address);
        }
        add(kServer, "Add server", "+", "Manage");
        if (community_selected()) add(kRemove, "Remove selected server");
        return page;
    }

    const auto* b = browser_server_ == server_ ? browser_.get() : nullptr;
    const bool known = b && !b->name.empty();
    const bool locked = known && b->locked;
    const bool disabled = b && b->disabled;
    if (start_view_ == StartView::Home) {
        add(kCommunity, "Community servers", server_label(server_), "Sessions");
        std::string races;
        if (!community_selected()) races = "Choose a community";
        else if (disabled) races = "Game unsupported";
        else if (locked) races = "Members only";
        else if (!known || b->refreshing) races = b && !b->refreshing ? "Unavailable" : "Checking...";
        else if (b->rooms.empty()) races = "No open races";
        else races = std::to_string(b->rooms.size()) + (b->next ? "+ open" : " open");
        add(kPublic, "Public races", races);
        if (!locked && !disabled) {
            add(kCreate, "Create session", server_.empty() ? "Choose server" : "Invite only");
            add(kJoinCode, "Join with code", net::format_code(net::normalize_code(code_)));
        }
        if (locked || (known && b->can_link)) {
            std::string access;
            if (locked) access = b->requested ? "Awaiting approval" : b->invite_only ? "Enter invitation" : "Request access";
            add(kMembership, "Membership", access);
        }
        add(kHostIp, "Host a race", "UDP " + std::to_string(port_), "Direct connection");
        add(kJoinIp, "Join by address", address_);
        for (size_t i = 0; i < lan_found_.size(); ++i) {
            const auto& f = lan_found_[i];
            add(kLan + int(i), "Join " + f.name + "'s lobby",
                std::to_string(f.players) + " of " + std::to_string(f.limit) + (f.open ? "" : ", racing"), i ? "" : "On this network");
        }
        add(kName, "Player name", name_, "Driver");
        int aid = kAid;
        for (auto& row : start_rows()) {
            row.id = aid++;
            page.push_back({std::move(row), {}});
        }
        return page;
    }

    if (disabled || !known) {
        const bool pending = !b || b->refreshing;
        add(kRefresh, pending ? "Checking..." : "Retry", disabled ? "Game unsupported" : pending ? "" : "Unavailable");
        return page;
    }
    if (start_view_ == StartView::Races && !locked) {
        std::string heading = "Open races";
        for (size_t i = 0; i < b->rooms.size(); ++i) {
            const auto& room = b->rooms[i];
            const int c = find_course(room.course, -1);
            add(kRoom + int(i), c < 0 ? room.course : courses_[size_t(c)].name,
                std::to_string(room.players) + " / " + std::to_string(room.limit) + " drivers",
                std::exchange(heading, {}));
        }
        if (b->next) add(kNext, "Next page", {}, std::exchange(heading, {}));
        add(kRefresh, b->refreshing ? "Refreshing..." : "Refresh",
            b->rooms.empty() && !b->refreshing && !b->next ? "No open races" : "", heading);
        return page;
    }

    if (locked) {
        if (b->requested) {
            const auto ref = b->identity ? "Request " + net::application_reference(b->identity->player()) : "";
            add(kAccess, "Check status", ref, "Awaiting approval");
        } else if (b->invite_only) {
            add(kAccess, "Enter invitation", {}, "Invite only");
            add(kPasteInvite, "Paste invitation");
        } else add(kAccess, "Request membership", {}, "Approval required");
    }
    if (b->can_link) {
        const bool issued = !b->displayed_code.empty();
        if (issued) {
            auto code = b->displayed_code;
            for (size_t i = 4; i < code.size(); i += 5) code.insert(i, 1, '-');
            add(kCopyLink, "Copy link code", code, "Devices");
        }
        if (!locked) add(kIssue, issued ? "Replace link code" : "Link another device", {},
                          issued ? "" : "Devices", "Get a 5-minute code");
        add(kRedeem, "Enter link code", {}, locked ? "Already a member?" : "");
    }
    return page;
}

void OnlineLobby::join_lan(size_t i) {
    if (!lan_search_ || i >= lan_found_.size()) return;
    const auto side = lan();
    const auto current = lan_search_->found();
    const auto& target = lan_found_[i];
    if (!side || std::none_of(current.begin(), current.end(), [&](const auto& f) {
            return f.address == target.address && f.disc == side->disc;
        })) {
        status("Session no longer available", true);
        return;
    }
    address_ = target.address;
    join();
}

// Remember only names learned from a selected server. Never contact saved
// addresses in the background. The address remains visible on focus.
void OnlineLobby::remember_server_name(const std::string& name) {
    auto& entries = config().get_or_add("community_names").entries;
    const auto key = net::server_key(server_);
    if (name.empty()) server_names_.erase(key);
    else server_names_[key] = name;
    const auto prefix = key + " ";
    const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
        return entry.first == "server" && entry.second.starts_with(prefix);
    });
    if (name.empty()) {
        if (it != entries.end()) entries.erase(it);
    } else if (it == entries.end()) entries.emplace_back("server", prefix + name);
    else if (it->second != prefix + name) it->second = prefix + name;
    else return;
    if (!name.empty()) save_config();
}

void OnlineLobby::server_action(int row) {
    if (row >= kSaved) return select_server(server_choices_.at(size_t(row - kSaved)));
    if (row == kRemove) {
        choice_ = Choice::RemoveServer;
        return choices_.open("Remove " + server_ + "?", {"Cancel", "Remove server"}, 0);
    }
    if (!browser_ || browser_server_ != server_ || browser_->refreshing) return;
    if (row == kRefresh && browser_->name.empty()) {
        browser_.reset(); // retry the address lookup too
        return;
    }
    auto& b = *browser_;
    if (row >= kRoom) {
        const auto i = size_t(row - kRoom);
        if (i < b.rooms.size()) open_session({kJoinCode, server_, {}, b.rooms[i].id});
    } else if (row == kRefresh || row == kNext) {
        b.page(row == kNext ? b.next : 0);
        primary_.reset();
        sel_ = kRefresh;
    } else if (row == kPasteInvite) {
        redeem_invitation(paste_session_text());
    } else if (row == kAccess) {
        if (b.invite_only) return begin_edit(Edit::Invitation);
        if (b.requested) {
            b.page(0);
            return status("Checking...", false);
        }
        b.apply();
        status("Requesting membership...", false);
    } else if (row == kRedeem) begin_edit(Edit::Link);
    else if (row == kIssue) {
        if (!b.link(true)) return status("Unable to create link code", true);
        status("Creating link code...", false);
    } else if (row == kCopyLink) {
        const bool ok = !b.displayed_code.empty() && copy_session_text(b.displayed_code);
        status(ok ? "Link code copied" : "Could not copy to clipboard", !ok);
    }
}

void OnlineLobby::redeem_invitation(std::string code) {
    code = trim(code);
    code = net::normalize_code(code);
    if (!browser_ || browser_server_ != server_ || net::invite_label(code).empty())
        return status("Invalid invitation", true);
    browser_->apply(std::move(code));
    status("Checking invitation...", false);
}

void OnlineLobby::update_start(MenuInput& m) {
    if (!opening_ && notice_seconds_ > 0 && (notice_seconds_ -= m.dt()) <= 0) status("", false);
    if (choices_.active()) {
        if (choices_.update(m, pointer_.take(), m.dt()) == 1 && choice_ == Choice::RemoveServer) {
            net::SavedServers saved(config());
            remember_server_name({});
            std::erase_if(saved.addresses, [&](const auto& a) { return net::server_key(a) == net::server_key(server_); });
            code_.clear();
            config().set("online", "code", code_);
            server_ = net::kOfficialServer;
            saved.select(config(), server_);
            server_choices_ = std::move(saved.addresses);
            save_config();
            sel_ = kSaved;
            reset_views();
        }
        return;
    }
    if (browser_server_ != server_) {
        browse_after_ = net::now_ms() + 500; // settle selection before looking up a community
        browser_.reset();
        browser_server_ = server_;
    }
    if (!browser_ && !opening_ && community_selected() &&
        net::now_ms() >= browse_after_ && server_ == config().get("online", "server").value_or("")) {
        browser_ = std::make_unique<net::CommunityBrowser>(server_);
        browser_->identity = net::CommunityIdentity::load(community_data_dir(), net::server_key(server_));
        browser_->page(0);
    }
    if (browser_ && !opening_ && !pointer_.contact_pending() && !m.pressed(PadButton::Cross)) {
        const bool pending = browser_->refreshing;
        const bool was_locked = browser_->locked;
        const auto index = size_t(sel_ - kRoom);
        const auto selected = index < browser_->rooms.size() ? browser_->rooms[index].id : 0;
        const auto previous_name = browser_->name;
        browser_->poll(net::online());
        if (!browser_->name.empty() && previous_name != browser_->name) remember_server_name(browser_->name);
        if (selected) {
            const auto& rooms = browser_->rooms;
            const auto it = std::find_if(rooms.begin(), rooms.end(), [&](const auto& r) { return r.id == selected; });
            sel_ = it == rooms.end() ? kRefresh : kRoom + int(it - rooms.begin());
        }
        if (!browser_->error.empty()) return status(std::exchange(browser_->error, {}), true);
        if (was_locked && !browser_->locked && !browser_->disabled) {
            if (start_view_ == StartView::Membership) show_start(StartView::Home, kPublic);
            else if (start_view_ == StartView::Races)
                show_start(StartView::Races, browser_->rooms.empty() ? kRefresh : kRoom);
            m.suppress();
        }
        if (!browser_->notice.empty()) {
            if (start_view_ == StartView::Membership && !browser_->displayed_code.empty()) sel_ = kCopyLink, follow_ = true;
            return status(std::exchange(browser_->notice, {}), false);
        }
        if (browser_->disabled && pending) return status("This community does not support this game.", true);
        if (pending && !browser_->refreshing) {
            if (browser_->requested) return status("", false);
            if (browser_->locked) return;
            if (browser_->name.empty()) return status("The server did not answer.", true);
            status("", false);
            if (start_view_ == StartView::Races && sel_ == kRefresh) {
                sel_ = browser_->rooms.empty() ? kRefresh : kRoom;
                follow_ = true;
            }
        }
    }
    if (start_view_ == StartView::Membership && browser_ && !browser_->locked && !browser_->can_link)
        show_start(StartView::Home, kPublic);
    const auto list = start_page();
    const auto locate = [&](int id) {
        return std::find_if(list.begin(), list.end(), [id](const auto& item) { return item.row.id == id; });
    };
    const auto at = locate(sel_);
    if (at == list.end() && !opening_) {
        sel_ = list.front().row.id;
        follow_ = true;
        pointer_.clear();
        return;
    }
    const auto tap = input(m, primary_, &secondary_);
    if (opening_) {
        if (tap.back || m.pressed(PadButton::Triangle)) leave();
        return;
    }
    if (tap.back || m.pressed(PadButton::Triangle)) {
        if (start_view_ == StartView::Servers) return show_start(StartView::Home, kCommunity);
        if (start_view_ == StartView::Membership) return show_start(StartView::Home, kMembership);
        if (start_view_ == StartView::Races) {
            if (browser_ && browser_->on_later_page()) browser_->page(0);
            return show_start(StartView::Home, kPublic);
        }
        return leave_screen();
    }
    const auto adjust = [&](int row, int h) {
        if (row < kAid || row >= kRoom) return false;
        const auto aids = start_rows();
        const auto i = size_t(row - kAid);
        if (i >= aids.size() || !aids[i].arrows) return false;
        start_row_action(aids[i].id, h);
        remember();
        return true;
    };
    if (tap.row >= 0) {
        if (locate(tap.row) == list.end()) return;
        sel_ = tap.row;
        if (!tap.step || !adjust(sel_, tap.step)) start_action(sel_, false);
        return;
    }
    if (int v = m.vertical()) {
        const int n = int(list.size());
        sel_ = list[size_t((int(at - list.begin()) + v + n) % n)].row.id;
        follow_ = true;
    }
    if (int h = m.horizontal(); h && adjust(sel_, h)) return;
    const bool circle = m.pressed(PadButton::Circle);
    if (m.pressed(PadButton::Cross) || (circle && (sel_ == kJoinCode || sel_ == kJoinIp))) start_action(sel_, circle);
}

// Cross (or a click) on a start row; Circle only edits a join row's text.
void OnlineLobby::start_action(int row, bool circle) {
    sel_ = row;
    // Below the relay's min_online: no sessions through it; the update dialog again (direct-IP
    // and offline play stay open).
    const bool blocked = update_required() && (sel_ == kCreate || (sel_ == kJoinCode && !circle));
    if (blocked && net::official_server(server_)) {
        open_update_dialog();
        return;
    }
    if (row == kCommunity || (server_.empty() && (row == kCreate || row == kJoinCode)) ||
        (row == kPublic && !community_selected()))
        return show_start(StartView::Servers, active_server_row());
    const auto* b = browser_server_ == server_ ? browser_.get() : nullptr;
    switch (sel_) {
    case kPublic:
        if (b && b->locked) return show_start(StartView::Races, kAccess);
        return show_start(StartView::Races, b && !b->rooms.empty() ? kRoom : kRefresh);
    case kMembership:
        return show_start(StartView::Membership, b && b->locked ? kAccess : kIssue);
    case kCreate: return create();
    // Cross opens the last code / address for editing, Enter there joins; Circle only edits.
    case kJoinCode: begin_edit(Edit::Code, circle ? After::Nothing : After::JoinCode); return;
    case kHostIp: host(); return;
    case kJoinIp: begin_edit(Edit::Address, circle ? After::Nothing : After::JoinAddress); return;
    case kName: begin_edit(Edit::Name); return;
    case kServer: begin_edit(Edit::Server); return;
    default: break;
    }
    if (row >= kLan && row < kAid) return join_lan(size_t(row - kLan));
    if (row >= kAid && row < kRoom) {
        const auto aids = start_rows();
        if (size_t(row - kAid) < aids.size()) {
            start_row_action(aids[size_t(row - kAid)].id, 0);
            remember();
        }
        return;
    }
    server_action(row);
}

// Through the relay server: a session code, no port forward.
void OnlineLobby::create() { open_session({kCreate, server_}); }
void OnlineLobby::join_code() { open_session({kJoinCode, server_, code_}); }
void OnlineLobby::join() { open_session({kJoinIp, join_address(address_)}); }

// The server's or the host's name is looked up first, with the start page showing what it waits for (opening_frame goes on
// from there). An address in numbers opens at once, and a code that cannot be one is refused at once.
void OnlineLobby::open_session(Opening o) {
    opening_.reset();
    const u16 port = o.row == kJoinIp ? net::kDefaultPort : net::kDefaultRelayPort;
    net::Address numbers;
    if (net::parse_address(o.server, port, numbers) || (o.row == kJoinCode && !o.listing && !net::valid_code(net::normalize_code(o.code))))
        return open_session_at(o, {});
    start_row_ = o.listing ? kPublic : int(o.row);
    if (page_ != kPageStart) to_start(); // (a Join from Discord in another session, now closed)
    status(opening_text(o), false);
    o.lookup.emplace(o.server, port);
    opening_ = std::move(o);
}

void OnlineLobby::opening_frame() {
    if (!opening_) return;
    const std::optional<net::Lookup::Result> found = opening_->lookup->take();
    if (!found) return;
    const Opening o = std::move(*std::exchange(opening_, std::nullopt));
    open_session_at(o, found->address, found->error);
}

bool OnlineLobby::has_mods() const {
    const Vfs* vfs = online_vfs();
    if (!vfs) return true; // a client without a disc cannot certify a stock setup
    return std::any_of(vfs->mods().begin(), vfs->mods().end(), [](const auto& m) { return m.active(); });
}

void OnlineLobby::open_session_at(const Opening& o, const net::Address& at, std::string err) {
    net::Session& ns = net::online();
    const bool host = o.row == kCreate;
    const auto open = [&] {
        if (host) return ns.host_via(o.server, name_, roster_label(), roster_paint(), &err, at);
        if (o.row == kJoinCode) return ns.join_code(o.server, o.code, name_, roster_label(), roster_paint(), &err, at, o.listing);
        return ns.join(o.server, name_, roster_label(), roster_paint(), &err, at);
    };
    if (!err.empty() || !open()) {
        status((host ? "Cannot create a session: " : "Cannot join: ") + err, true);
        return;
    }
    if (o.row != kJoinIp && !net::official_server(o.server))
        ns.set_profile(net::CommunityIdentity::load(community_data_dir(), net::server_key(o.server)), has_mods());
    stock_applied_ = false;
    public_room_ = false;
    session_opened(host);
    to_lobby(o.listing ? kPublic : int(o.row), host);
    if (host) status_.clear();
    else status(opening_text(o), false);
    remember();
}

std::string OnlineLobby::opening_text(const Opening& o) const {
    if (o.row == kCreate || o.listing) return "Connecting...";
    if (o.row == kJoinCode) return "Looking for session " + net::format_code(net::normalize_code(o.code)) + "...";
    return "Connecting to " + address_ + "...";
}

void OnlineLobby::host() {
    std::string err;
    if (!open_host(port_, &err)) {
        status("Cannot host: " + err, true);
        return;
    }
    session_opened(true);
    to_lobby(kHostIp, true);
    for (const auto& address : net::local_addresses())
        lan_addresses_.push_back(address + ":" + std::to_string(net::online().port()));
    status_.clear();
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
    if (update_required() && net::official_server(server.empty() ? server_ : server)) {
        status(update_text(), true);
        open_update_dialog();
        return;
    }
    if (net::online().active()) net::online().close();
    // The friend's relay server for this session only: the player's own stays as it was.
    open_session({kJoinCode, server.empty() ? server_ : server, code}); // (a join link without a server: the player's own)
    remember();
}

void OnlineLobby::update_discord_prompt(MenuInput& m) {
    const std::optional<bool> answer = prompt_answer(m);
    if (!answer) return;
    const DiscordPrompt p = *discord_;
    discord_.reset();
    m.suppress();
    if (*answer) join_through(p.server, p.code);
    else status(net::online().active() ? "Stayed in this session" : "Did not join", false);
}

void OnlineLobby::render_discord_prompt(Ui& ui) {
    const DiscordPrompt& p = *discord_;
    const bool leaves = net::online().active(), other = p.link && other_server(p.server);
    std::vector<std::string> details;
    if (other) {
        details.emplace_back("This link uses a different relay server.");
        details.push_back(p.server);
    }
    if (leaves) details.emplace_back("Joining will leave your current session.");
    UiRect no, yes;
    menu_dialog(ui, "Join session " + net::format_code(p.code) + "?", details, leaves ? "Stay" : "Cancel", "Join", true, no, yes, &prompt_);
    hits_.clear();
    hits_.add(yes, kHitPromptYes);
    hits_.add(no, kHitPromptNo);
    menu_footer(ui, "{Cross} Join    {Circle} Cancel");
}

void OnlineLobby::leave() {
    opening_.reset(); // (a lookup still running ends by itself)
    net::online().close();
    to_start();
    status("Left the session", false);
}

void OnlineLobby::to_lobby(int from, bool host) {
    page_ = kPageLobby, start_row_ = from;
    const Layout l = lobby_layout();
    const auto network = lan();
    room_limit_ = network ? network->limit : net::kMaxPlayers;
    lan_addresses_.clear();
    personal_ = !host && !l.car.empty();
    sel_ = personal_ ? row_of(Slot::Car, l.car.front()) : row_of(Slot::Course);
    reset_views();
}

void OnlineLobby::render_start(Ui& ui) {
    const auto& palette = ui.palette();
    const auto page = start_page();
    const bool pad = ui.menu_device() == MenuDevice::Controller;
    UiRect back;
    const bool home = start_view_ == StartView::Home;
    const auto* b = browser_server_ == server_ ? browser_.get() : nullptr;
    const bool membership = start_view_ == StartView::Membership || (start_view_ == StartView::Races && b && b->locked);
    const char* title = home ? "Online battle" : start_view_ == StartView::Servers ? "Community servers" :
                        membership ? "Membership" : "Public races";
    std::string detail = home ? start_hint() : server_label(server_);
    if (b && !b->name.empty() && b->stock && start_view_ != StartView::Servers)
        detail = home ? "No mods" : detail + "  /  No mods";
    menu_header(ui, title, detail, pad ? nullptr : &back);
    if (!pad) hits_.add(back, kHitBack);
    std::string help = status_;
    for (const auto& item : page)
        if (item.row.id == sel_ && help.empty()) help = item.row.hint;
    const auto body = menu_message(ui, menu_body(ui), help, status_bad_, 2);
    const float cap = 29;
    const bool races = start_view_ == StartView::Races && b && !b->rooms.empty();
    const float pitch = ui.touch() ? ui.row_height() : races ? 56.f :
                        std::clamp(std::floor((body.h - 3 * cap - 18) / (home ? 10 : 8)), 30.f, 43.f);
    const auto column = [&](MenuTable& table, UiRect area, const auto& items) {
        int focus = -1;
        for (size_t i = 0; i < items.size(); ++i)
            if (items[i].row.id == sel_) focus = int(i);
        table.draw(ui, area, int(items.size()), focus, follow_,
            [&](int i) { return pitch + (items[size_t(i)].heading.empty() ? 0 : cap); },
            [&](int i, UiRect r, bool on, bool held) {
                const auto& item = items[size_t(i)];
                if (!item.heading.empty()) {
                    ui.fill(r.x, r.y, r.w, cap, palette.chrome);
                    ui.label(inset({r.x, r.y, r.w, cap}, 13), item.heading, 17, palette.ink, 0, FontFace::Title);
                    r.y += cap;
                    r.h -= cap;
                }
                const auto& row = item.row;
                MenuField field{row.arrows ? MenuField::Style::Choice : MenuField::Style::Action, row.label, row.value};
                field.enabled = row.enabled && !opening_;
                field.steps = row.arrows && !pad;
                auto place = field.draw(ui, r, on, held, row.id);
                if (field.enabled) table.add(place);
            });
    };
    if (home && ui.touch()) {
        const float width = std::floor(body.w * .5f);
        const auto rows = std::span(page);
        const auto direct = std::find_if(rows.begin(), rows.end(), [](const auto& item) { return item.row.id == kHostIp; });
        const auto split = size_t(direct - rows.begin());
        column(primary_, {body.x, body.y, width, body.h}, rows.first(split));
        column(secondary_, {body.x + width + 6, body.y, body.w - width - 6, body.h}, rows.subspan(split));
    } else {
        secondary_.reset();
        // Show one locally known course at a time. The disc picker caches one still.
        const float w = std::min(body.w - 24, std::round(menu_body(ui).h * (races ? 1.88f : 1.42f)));
        float h = 0;
        for (const auto& item : page) h += pitch + (item.heading.empty() ? 0 : cap);
        const float art = races ? std::floor(w * .42f) : 0;
        h = std::min(h, body.h);
        const float x = body.x + std::floor((body.w - w) / 2), y = body.y + std::floor((body.h - h) / 2);
        column(primary_, {x, y, w - art, h}, page);
        if (races) {
            const auto index = size_t(sel_ - kRoom);
            const auto& room = b->rooms[index < b->rooms.size() ? index : 0];
            const int course = find_course(room.course, -1);
            const UiRect area{x + w - art, y, art, h};
            ui.fill(area.x, area.y, area.w, area.h, palette.chrome);
            if (course >= 0) draw_course_preview(courses_[size_t(course)].label, {area.x, area.y, area.w, area.h});
            else ui.label(inset(area, 12), room.course, 19, palette.ink, .5f, FontFace::Title);
        }
    }
    follow_ = false;
    if (editing_ && !keyboard_.is_open()) {
        std::string value = edit_target();
        if (edit_ == Edit::Invitation || edit_ == Edit::Link) {
            value = net::normalize_code(value);
            const size_t group = edit_ == Edit::Invitation ? 5 : 4;
            for (size_t i = group; i < value.size(); i += group + 1) value.insert(i, 1, '-');
        }
        value += "_";
        UiRect no, yes;
        menu_dialog(ui, edit_title(), std::span(&value, 1), "Cancel", edit_confirm(), true, no, yes);
        hits_.clear();
        hits_.add(no, kHitPromptNo);
        hits_.add(yes, kHitPromptYes);
        menu_footer(ui, "Enter  Confirm    Esc  Cancel");
    } else if (opening_) {
        menu_footer(ui, "{Triangle} Back");
    } else {
        std::string hint = "{Up/Down} Select    {Cross} Choose";
        if (sel_ == kJoinCode || sel_ == kJoinIp) hint += "    {Circle} Edit";
        if (sel_ >= kAid && sel_ < kRoom) hint += "    {Left/Right} Change";
        menu_footer(ui, hint + "    {Triangle} Back");
    }
}

// ---- Text entry.

const char* OnlineLobby::edit_title() const {
    static constexpr const char* titles[] = {"Address", "Name", "Session code", "Add server", "Invitation", "Link code"};
    return titles[int(edit_)];
}

const char* OnlineLobby::edit_confirm() const {
    if (after_edit_ != After::Nothing || edit_ == Edit::Invitation) return "Join";
    if (edit_ == Edit::Link) return "Link";
    if (edit_ == Edit::Server) return "Add";
    return "Done";
}

std::string& OnlineLobby::edit_target() {
    switch (edit_) {
    case Edit::Address: return address_;
    case Edit::Name: return name_;
    case Edit::Code: return code_;
    case Edit::Link:
    case Edit::Invitation: return invitation_;
    default: return new_server_;
    }
}

void OnlineLobby::begin_edit(Edit which, After then) {
    edit_ = which;
    after_edit_ = then;
    editing_ = true;
    edit_backup_ = edit_target();
    if (which == Edit::Server) new_server_.clear();
    text_window_ = window();
    start_text_input(text_window_, game_keyboard());
}

void OnlineLobby::end_edit(MenuInput& m, bool keep) {
    if (keep && edit_ == Edit::Server) {
        new_server_ = trim(new_server_);
        if (!net::SavedServers::valid(new_server_)) {
            status("Enter a server address, with an optional port.", true);
            keep = false;
        }
    }
    if (!keep) edit_target() = edit_backup_;
    if (edit_ == Edit::Name) {
        clean_name(name_);
        if (name_.empty()) name_ = default_name();
    }
    editing_ = false;
    pointer_.clear(); // a right-click can also arrive as Triangle in the same frame
    keyboard_.close();
    stop_text_input(text_window_);
    m.suppress(); // the keys typed are no menu input
    const After then = std::exchange(after_edit_, After::Nothing);
    if (edit_ == Edit::Server) {
        if (keep) select_server(std::exchange(new_server_, {}));
        return;
    }
    remember();
    if (!keep) return;
    if (edit_ == Edit::Link) {
        auto code = std::exchange(invitation_, {});
        if (!browser_ || !browser_->link(false, code))
            return status("Invalid link code", true);
        return status("Linking membership...", false);
    }
    if (edit_ == Edit::Invitation) return redeem_invitation(std::exchange(invitation_, {}));
    if (then == After::JoinCode && !code_.empty()) {
        join_code();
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
    r.push_back({Slot::Overlays});
    if (net::online().can_list()) r.push_back({Slot::Visibility});
    if (net::online().moderated()) r.push_back({Slot::Report});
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
    if (page != kPageLobby) side_table_.reset();
    pointer_.clear();
    hits_.clear();
    choices_.close();
}

void OnlineLobby::back_to_lobby(int row_id) {
    back_to_lobby();
    const std::vector<Row> r = rows();
    for (size_t i = 0; i < r.size(); ++i)
        if ((r[i].slot == Slot::Grid || r[i].slot == Slot::Rules || r[i].slot == Slot::Car) && r[i].id == row_id) sel_ = int(i);
}

void OnlineLobby::back_to_lobby() {
    if (page_ >= kFirstSidePage) close_side_page();
    page_ = kPageLobby;
    pointer_.clear();
}

int OnlineLobby::roster_rows(const OnlineLobby& l) {
    return int(net::online().players().size()) + l.roster_extra_count();
}

// The overview already has the course and vehicle pickers. The two panels contain
// the rest of the normal lobby rows and use exactly the same actions and locks.
std::vector<int> OnlineLobby::panel_rows(const std::vector<Row>& all) const {
    std::vector<int> out;
    for (int i = 0; i < int(all.size()); ++i) {
        const Slot s = all[size_t(i)].slot;
        if (panel_ == RoomPanel::Race && (s == Slot::Laps || s == Slot::Ghost || s == Slot::Overlays || s == Slot::Visibility || s == Slot::Report || s == Slot::Rules)) out.push_back(i);
        if (panel_ == RoomPanel::Vehicle && s == Slot::Car) out.push_back(i);
    }
    return out;
}

void OnlineLobby::show_panel(RoomPanel panel) {
    panel_ = panel;
    primary_.reset();
    secondary_.reset();
    hits_.clear();
    pointer_.clear();
    follow_ = true;
    const auto indices = panel_rows(rows());
    sel_ = indices.empty() ? 0 : indices.front();
}

std::string OnlineLobby::player_warnings(u8 id) const { return warnings_of(net::online(), id); }

void OnlineLobby::confirm_removal(u8 id) {
    const auto& ns = net::online();
    const auto* p = ns.player(id);
    if (!ns.is_host() || !id || !p) return;
    kicking_name_ = p->name;
    kicking_id_ = id;
    kick_.ask("Remove player?", p->name + " will leave this session.", "Remove");
}

void OnlineLobby::update_lobby(MenuInput& m) {
    const auto r = rows();
    const int n = int(r.size());
    net::Session& ns = net::online();
    if (kick_.active()) {
        if (kick_.update(m, pointer_.take()) && ns.is_host()) {
            const auto* player = ns.player(u8(kicking_id_));
            if (player && player->id && player->name == kicking_name_) {
                ns.kick(player->id);
                status("Removed " + kicking_name_, false);
            } else status("The player has left", false);
        }
        return;
    }
    if (choices_.active()) {
        const int i = choices_.update(m, pointer_.take(), m.dt());
        if (i >= 0 && choice_ == Choice::Subject && size_t(i) < subjects_.size()) {
            subject_ = i;
            choice_ = Choice::Reason;
            choices_.open("Report to server operator", {"Cancel", "Player name", "Livery", "Conduct", "Cheating"});
            return;
        }
        if (choice_ == Choice::Reason && i > 0) {
            const auto& [id, name] = subjects_.at(size_t(subject_));
            if (auto* player = ns.player(id); player && player->name == name) {
                ns.report(id, net::ReportReason(i));
                status("Sending report...", false);
            } else status("That player has left.", true);
            return;
        }
        if (i >= 0 && ns.is_host()) {
            if (choice_ == Choice::Address) return copy_address(i);
            if (choice_ == Choice::Visibility) {
                if (!ns.can_list()) return;
                public_room_ = i == 1;
                ns.list_publicly(public_room_, room_limit_);
                status(public_room_ ? "Anyone on this server can join" : "Invite code only", false);
                return;
            }
            if (choice_ == Choice::Laps) laps_ = std::clamp(i + 1, 1, 99);
            else if (choice_ == Choice::Ghost && i < kGhostSteps) ghost_ms_ = kGhostMs[i];
            else if (choice_ == Choice::Overlays && size_t(i) < std::size(kOverlays) && can_change_overlays())
                hud_overlays_ = net::HudPolicy(i);
            else return;
            settings_changed();
            remember();
        }
        return;
    }
    const auto tap = input(m, primary_, &secondary_, &roster_);
    if (has_overview()) {
        if (panel_ == RoomPanel::Overview) {
            if (tap.back || m.pressed(PadButton::Triangle)) return leave();
            if (m.pressed(PadButton::Select)) return copy_code();
            if (m.pressed(PadButton::Circle) && can_invite()) return copy_code(true);
            if (m.pressed(PadButton::Start)) {
                overview_sel_ = 0;
                return;
            }
            if (tap.row == 0 || (overview_sel_ == 0 && m.pressed(PadButton::Cross))) {
                overview_sel_ = 0;
                return lobby_action(row_of(Slot::Go), 0, true);
            }
            return update_overview(m, tap.row);
        }
        if (tap.back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return show_panel(RoomPanel::Overview);
        const auto indices = panel_rows(r);
        if (indices.empty()) return;
        if (tap.row >= 0) {
            if (std::find(indices.begin(), indices.end(), tap.row) == indices.end()) return;
            sel_ = tap.row;
        } else if (const int v = m.vertical()) {
            const int count = int(indices.size());
            const int at = int(std::find(indices.begin(), indices.end(), sel_) - indices.begin());
            sel_ = indices[size_t((at + v + count) % count)];
            follow_ = true;
        }
        const int h = tap.row >= 0 ? tap.step : m.horizontal();
        const bool cross = tap.row >= 0 ? !tap.step : m.pressed(PadButton::Cross);
        if (std::find(indices.begin(), indices.end(), sel_) == indices.end()) return;
        const Row row = r[size_t(sel_)];
        if (!h && !cross) return;
        if ((row.slot == Slot::Car || row.slot == Slot::Rules) && !lobby_row(row.id).enabled) return;
        lobby_action(sel_, h, cross);
        return;
    }
    if (tap.back || m.pressed(PadButton::Triangle)) return leave();
    if (tap.row >= 0 && tap.row < n) {
        sel_ = tap.row;
        if (tap.section) {
            secondary_.reset();
            follow_ = true;
            return;
        }
        lobby_action(sel_, tap.step, !tap.step);
        return;
    }
    // Start only moves focus. Cross still has to confirm and pass all the
    // normal host / ready checks. Paging the grid never changes the row.
    if (m.pressed(PadButton::Start)) {
        sel_ = row_of(Slot::Go);
        follow_ = true;
        return;
    }
    if (m.pressed(PadButton::Square) && !my_ready()) {
        const auto car = std::find_if(r.begin(), r.end(), [](const Row& row) { return row.slot == Slot::Car; });
        if (car != r.end() && lobby_row(car->id).enabled) {
            sel_ = int(car - r.begin());
            lobby_action(sel_, 0, true);
            return;
        }
    }
    if (m.pressed(PadButton::Select)) return copy_code();
    if (m.pressed(PadButton::Circle) && can_invite()) return copy_code(true);
    if (roster_.limit() > 0 && (m.pressed(PadButton::L2) || m.pressed(PadButton::R2))) {
        const int direction = m.pressed(PadButton::R2) ? 1 : -1;
        roster_.page(direction);
        return;
    }
    const int first = roster_.limit() > 0 ? 0 : 1;
    const int last = ns.is_host() && !kickable(ns).empty() ? n - 1 : n - 2;
    sel_ = std::clamp(sel_, first, last);
    if (const int v = m.vertical()) {
        const int count = last - first + 1;
        // Match the pointer targets. Guests can inspect the lineup and
        // restrictions, but cannot edit host-only values or locked setups.
        const auto focusable = [&](const Row& row) {
            switch (row.slot) {
            case Slot::Grid: case Slot::Rules: case Slot::Car: return lobby_row(row.id).enabled;
            case Slot::Course: case Slot::Laps: case Slot::Ghost: return ns.is_host();
            case Slot::Visibility: return ns.is_host();
            case Slot::Overlays: return can_change_overlays();
            default: return true; // Start / Ready is always present.
            }
        };
        do {
            sel_ = first + (sel_ - first + v + count) % count;
        } while (!focusable(r[size_t(sel_)]));
        follow_ = true;
    }
    int h = m.horizontal();
    if (m.pressed(PadButton::L1)) h = -10;
    if (m.pressed(PadButton::R1)) h = 10;
    const bool cross = m.pressed(PadButton::Cross);
    if (h || cross) lobby_action(sel_, h, cross);
}

// Once a guest is ready, keep the policy they agreed to. Some games
// track readiness in their own lobby records instead of Player::ready.
bool OnlineLobby::can_change_overlays() const {
    const auto& ns = net::online();
    if (ns.no_mods() || !ns.is_host() || !ns.in_lobby() || ns.relay_wait().waiting) return false;
    for (const auto& p : ns.players())
        if (p.id != 0 && player_ready(p)) return false;
    return true;
}

// Left / Right (`h`, or an arrow) and Cross (or a click) on a lobby row.
void OnlineLobby::lobby_action(int index, int h, bool cross) {
    net::Session& ns = net::online();
    const std::vector<Row> all = rows();
    if (index < 0 || index >= int(all.size())) return;
    const Row row = all[size_t(index)];
    if (cross && ns.is_host() && (row.slot == Slot::Laps || row.slot == Slot::Ghost)) {
        std::vector<std::string> options;
        choice_ = row.slot == Slot::Laps ? Choice::Laps : Choice::Ghost;
        if (row.slot == Slot::Laps) {
            for (int i = 1; i <= 99; ++i) options.push_back(std::to_string(i));
            choices_.open("Laps", std::move(options), laps_ - 1);
        } else {
            int current = 0;
            for (u16 ms : kGhostMs) {
                if (ms == ghost_ms_) current = int(options.size());
                options.push_back(ghost_text(ms));
            }
            choices_.open("Ghost cars", std::move(options), current);
        }
        return;
    }
    if (row.slot == Slot::Report && cross && ns.moderated()) {
        subjects_.clear();
        std::vector<std::string> labels;
        for (const auto& player : ns.players()) {
            if (player.id == ns.my_id()) continue;
            subjects_.emplace_back(player.id, player.name);
            labels.push_back(player.name + (player.id ? "" : " (host)"));
        }
        if (labels.empty()) return status("No other players to report", false);
        choice_ = Choice::Subject;
        return choices_.open("Report player", std::move(labels));
    }
    switch (row.slot) {
    case Slot::Report: return;
    case Slot::Visibility:
        if (ns.can_list() && cross) {
            choice_ = Choice::Visibility;
            choices_.open("Who can join?", {"Invite code only", "Anyone on this server"}, public_room_ ? 1 : 0);
        }
        return;
    case Slot::Roster:
        roster_.jump(roster_.offset() + float(h) * roster_.row(0).h);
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
    case Slot::Overlays: {
        if (!can_change_overlays()) return;
        if (cross) {
            choice_ = Choice::Overlays;
            std::vector<std::string> options;
            for (const auto& opt : kOverlays) options.emplace_back(opt.label);
            choices_.open("Race display mods", std::move(options), int(hud_overlays_));
            return;
        }
        if (!h) return;
        const int next = std::clamp(int(hud_overlays_) + (h > 0 ? 1 : -1), 0, int(std::size(kOverlays)) - 1);
        hud_overlays_ = net::HudPolicy(next);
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
            else if (std::string problem = start_problem(); !problem.empty()) status(problem, true);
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
        }
        kick_sel_ = std::clamp(kick_sel_, 0, int(k.size()) - 1);
        if (cross) confirm_removal(k[size_t(kick_sel_)]->id);
        break;
    }
    }
    remember();
}

namespace {

constexpr Color kReady{145, 239, 202};
constexpr Color kProblem{255, 157, 151};

Color vehicle_bar(const Ui& ui) {
    switch (ui.title()) {
    case MenuTitle::GT3: return {104, 33, 46};
    case MenuTitle::TT: return {119, 27, 34};
    default: return {111, 40, 57};
    }
}

void lobby_heading(Ui& ui, UiRect r, std::string_view label, std::string_view detail, bool focused, bool vehicle = false) {
    const auto& p = ui.palette();
    if (focused) ui.selection(r);
    else if (vehicle) ui.gradient(r, vehicle_bar(ui), p.dark);
    else ui.gradient(r, p.chrome, p.surface);
    const float gap = 11;
    const float w = detail.empty() ? 0 : std::min(Ui::measure(detail, 14) + 12, r.w * .52f);
    ui.label({r.x + gap, r.y, r.w - 2 * gap - w, r.h}, label, 17, p.ink, 0, FontFace::Title);
    ui.label({r.right() - gap - w, r.y, w, r.h}, detail, 14, focused ? p.ink : Color{205,222,240}, 1);
}

} // namespace

void OnlineLobby::render_room_header(Ui& ui, const net::Session& ns, int waiting, bool blocked, int go) {
    const auto& p = ui.palette();
    const auto safe = ui.safe();
    const bool pad = ui.menu_device() == MenuDevice::Controller;
    const bool host = ns.is_host(), ready = my_ready(), queued = host && ns.relay_wait().waiting;
    const bool invite = can_invite();
    const bool small = safe.w < (ui.title() == MenuTitle::TT ? 710 : 610);
    const std::string code = ns.via_server() ? net::format_code(ns.session_code()) : "";
    // Keep the primary action anchored to the right, even while a code is
    // pending or an invitation becomes unavailable when the room fills.
    const float launch_w = small ? 98 : ui.touch() ? 114 : 132;
    const UiRect launch{safe.right() - launch_w, safe.y, launch_w, ui.header_height()};
    const float copy_w = small ? 127 : pad ? 188 : 149;
    const float link_w = !invite ? 0 : pad ? 110 : 84;
    const float room = safe.w - launch_w - copy_w - link_w - (pad ? 0 : 81);
    const float status_w = room < 175 ? 0 : std::clamp(room - 118, 95.0f, 156.0f);
    const UiRect status{launch.x - status_w, safe.y, status_w, launch.h};
    const UiRect copy{status.x - copy_w, safe.y, copy_w, launch.h};
    const UiRect link{copy.x - link_w, safe.y, link_w, launch.h};
    UiRect leave;
    menu_header(ui, {}, {}, pad ? nullptr : &leave, "Leave");
    if (!pad) hits_.add(leave, kHitBack);
    const float x = pad ? safe.x + 14 : leave.right() + 15;
    const float space = link.x - x - 5;
    std::string role = host ? "Hosting" : "Guest";
    if (!host && ns.rtt_ms() > 0 && space > 234) role += "   " + std::to_string(int(ns.rtt_ms() + .5)) + " ms";
    const bool full = space >= 161 && status.w > 0;
    const std::string title = full ? (ns.via_server() ? server_label(ns.server_text()) : "Online battle") : role;
    const float title_w = std::min(Ui::measure(title, 20, FontFace::Title), full ? space - 74 : space);
    ui.label({x, safe.y, full ? title_w + 2 : space, status.w ? launch.h : launch.h * .55f}, title, 20, p.ink, 0, FontFace::Title);
    if (full) ui.label({x + title_w + 13, safe.y, space - title_w - 13, launch.h}, role, 16, p.bright);

    if (!code.empty()) {
        const auto box = inset(copy, 1, 5);
        ui.fill_round(box.x, box.y, box.w, box.h, 3, hovering(pointer_, copy) ? p.chrome : p.deep);
        const float label = small ? 39 : pad ? 68 : 50;
        ui.label({box.x + 3, box.y, label, box.h}, pad ? small ? "{Select}" : "{Select} Copy" : "Copy", 14, p.muted, .5f);
        ui.label({box.x + label, box.y, box.w - label - 5, box.h}, code, small ? 16 : 19, p.edge, .5f, FontFace::Title);
        hits_.add(copy, kHitCode);
        if (invite) {
            menu_button(ui, link, pad ? "{Circle} Copy link" : "Copy link", hovering(pointer_, link));
            hits_.add(link, kHitLink);
        }
    } else if (host && !lan_addresses_.empty()) {
        const float start = x + title_w + (full ? 78 : 8);
        const float width = std::min(258.0f, status.x - start - 4);
        const UiRect addresses{status.x - width, safe.y, width, launch.h};
        const UiRect box = inset(addresses, 1, 5);
        ui.fill_round(box.x, box.y, box.w, box.h, 3, hovering(pointer_, addresses) ? p.chrome : p.deep);
        const std::string text = (pad ? "{Select}  " : "") + lan_addresses_.front() + (lan_addresses_.size() > 1 ? "   >" : "");
        ui.label(inset(box, 4), text, 15, p.ink, .5f);
        hits_.add(addresses, kHitCode);
    } else {
        const auto connection = ns.via_server() ? (host ? "Getting code..." : "Public race")
                                                : host ? "UDP " + std::to_string(ns.port()) : address_;
        ui.label(inset(copy, 3), connection, 14, p.muted, .5f);
    }

    const bool can_go = queued || (host ? everyone_ready() && !blocked : ns.joined() && (ready || !blocked));
    std::string message;
    if (queued) message = "Relay queue";
    else if (!ns.joined()) message = "Connecting...";
    else if (!host && !ns.course_ready()) message = "Need course";
    else if (blocked) message = "Check setup";
    else if (host && can_go) message = small ? "All ready" : "Everyone ready";
    else if (host && ns.players().size() < 2) message = small ? "Waiting" : "Waiting for players";
    else if (ready) message = small ? "Ready" : "Waiting for host";
    else if (!host) message = "Not ready";
    else if (waiting) message = "Waiting for " + std::to_string(waiting);
    else message = "Waiting for players";
    const Color state = blocked ? kProblem : (ready || (host && can_go)) ? kReady : p.edge;
    if (status.w) ui.label(inset(status, 4), message, small ? 13 : 15, state, .5f);
    else ui.label({x, safe.y + launch.h * .5f, space, launch.h * .5f}, message, 13, state);
    const auto face = inset(launch, 2, 4);
    const bool focused = (has_overview() ? overview_sel_ : sel_) == go;
    if (focused || hovering(pointer_, launch)) ui.selection(face);
    else ui.fill(face.x, face.y, face.w, face.h, can_go ? p.primary : p.panel);
    const std::string action = host ? queued ? "Cancel start" : "Start race" : ready ? "Unready" : "Ready";
    const std::string prompt = ui.touch() ? "" : focused ? "{Cross}  " : "{Start}  ";
    ui.label(inset(face, 3), prompt + action, 17, focused || can_go ? p.ink : p.muted, .5f, FontFace::Title);
    // A blocked attempt still explains the actual problem. Only the action
    // handler may validate the field, publish settings or start a race.
    hits_.add(launch, kHitRow, go);
}

void OnlineLobby::render_roster(Ui& ui, const net::Session& ns, UiRect box, int waiting) {
    const auto& p = ui.palette();
    const int humans = int(ns.players().size());
    const int count = roster_rows(*this);
    const bool narrow = box.w < 372, tiny = box.w < 307;
    const bool two = roster_two_lines();
    const float cap = ui.touch() ? 25 : 27, labels = two ? 0 : ui.touch() ? 19 : 21;
    const UiRect area{box.x, box.y + cap + labels, box.w, std::max(1.0f, box.h - cap - labels)};
    // Page in complete entries. Keep the pitch stable when players join or leave.
    const int min_pitch = two ? (ui.touch() ? 31 : 38) : (ui.touch() ? 15 : 21);
    const int capacity = std::max(1, int(area.h / min_pitch));
    const int visible = std::min(two ? 4 : room_limit_ <= 6 ? 6 : 7, capacity);
    const float pitch = area.h / float(visible);
    roster_.layout(area, count <= visible ? area.h : float(count) * pitch, pitch);
    const int first = roster_.first(), end = std::min(count, roster_.end());
    std::string title = "Grid   /   " + std::to_string(humans) + " of " + std::to_string(room_limit_);
    if (roster_extra_count() || ui.title() == MenuTitle::TT) title += roster_extra_title();
    std::string detail;
    if (roster_.limit() > 0) detail = std::to_string(first + 1) + " - " + std::to_string(end) + "  /  " + std::to_string(count);
    else if (!ns.is_host() && waiting) detail = std::to_string(waiting) + " waiting";
    lobby_heading(ui, {box.x, box.y, box.w, cap}, title, detail, sel_ == 0);

    const float margin = tiny ? 6 : 11;
    const float chip = box.x + std::round(box.w * .235f);
    const float em = tiny ? 12 : 13.5f;
    const float state_w = tiny ? 46 : narrow ? 53 : 60;
    // Without column headings the link includes its units. Leave room for the route and latency.
    const float tail = two ? state_w + 12 + Ui::measure(tiny ? "9999 ms" : "Relay 9999 ms", em)
                           : (tiny ? 90 : narrow ? 116 : 126);
    const float state_x = box.right() - tail;
    const float link_x = state_x + state_w + 2;
    const float link_w = box.right() - link_x - (tiny ? 5 : 9);
    const float head_y = area.y - labels;
    const bool bike = ui.title() == MenuTitle::TT;
    ui.fill(box.x, head_y, box.w, labels + area.h, p.dark);
    if (!two) {
        ui.label({box.x + margin, head_y, chip - box.x - margin, labels}, bike ? "Rider" : "Driver", em, p.muted);
        ui.label({chip, head_y, state_x - chip, labels}, bike ? "Bike" : "Car", em, p.muted);
        ui.label({state_x, head_y, state_w, labels}, "Status", em, p.muted, .5f);
        ui.label({link_x, head_y, link_w, labels}, tiny ? "ms" : "Link (ms)", em, p.muted, 1);
    }

    MenuClip clip(ui, area);
    if (!ns.joined() && !humans) ui.label(area, "Connecting...", 16, p.muted, .5f);
    const auto row = [&](int i, const std::string& name, const std::string& car, std::string_view figures,
                         std::optional<u32> rgb, bool blocked, std::string_view state, std::string_view link, bool slow, bool ready, bool me) {
        const auto r = roster_.row(i);
        if (me || i % 2) ui.fill(r.x, r.y, r.w, r.h, me ? p.panel : p.deep);
        if (me) ui.fill(r.x, r.y, 3, r.h, p.bright);
        const float size = tiny ? 12.5f : narrow ? 13.5f : 15;
        const float line = two ? r.h / 2 : r.h;
        const float name_end = two ? state_x : chip;
        ui.label({r.x + margin, r.y, name_end - r.x - margin - 4, line}, name, size, p.ink);
        const float car_y = two ? r.y + line : r.y;
        const float paint_x = two ? r.x + margin : chip;
        const float paint_w = tiny ? 9 : 13;
        if (rgb) draw_paint_chip(ui, paint_x, car_y + (line - 9) * .5f, paint_w, 9, *rgb, false);
        const float start = paint_x + (rgb ? paint_w + 6 : 0);
        float right = two ? box.right() - margin : state_x - 3;
        if (two && !figures.empty()) {
            const float w = Ui::measure(figures, em);
            ui.label({right - w, car_y, w, line}, figures, em, p.bright, 1);
            right -= w + 8;
        }
        ui.label({start, car_y, right - start, line}, car, two ? em : size, blocked ? kProblem : p.ink);
        const bool host = state == "Host";
        const float h = std::min(18.0f, line - 2);
        if (ready) ui.fill_round(state_x + 2, r.y + (line - h) / 2, state_w - 4, h, 3,
                                 host ? p.chrome : Color{19,77,67});
        // CPU opponents have no latency. Let a long skill name use that
        // space while keeping shorter labels centered under Status.
        const float width = i < humans ? state_w : std::clamp(Ui::measure(state, em) + 4, state_w, box.right() - state_x - margin);
        ui.label({state_x, r.y, width, line}, state, em, host ? p.ink : ready ? kReady : blocked ? kProblem : p.muted, .5f);
        if (!link.empty()) ui.label({link_x, r.y, link_w, line}, link, em, slow ? kProblem : p.muted, 1);
    };
    int i = 0;
    for (const auto& player : ns.players()) {
        if (i >= end) break;
        if (i++ < first) continue;
        const auto car = roster_car(player);
        const bool me = int(player.id) == ns.my_id();
        std::string name = player.name + (me ? "  (you)" : ""), link;
        if (ns.is_host())
            for (const auto& f : ns.flags()) if (f.suspect == player.id) { name = "!  " + name; break; }
        bool slow = false;
        if (!me) {
            const auto l = ns.link(player.id);
            if (l.known) {
                link = std::to_string(int(l.rtt_ms + 0.5));
                if (two) link += " ms";
                if (!tiny) link.insert(0, l.direct ? "P2P " : l.relay ? "Relay " : "Host ");
                slow = shown_ghost_ms() && l.rtt_ms > shown_ghost_ms();
            }
        }
        const bool missing = ns.is_host() && player.id && ns.settings().course_mod && !player.course_ready;
        const bool ready = !player.id || (!missing && player_ready(player));
        row(i - 1, name, car.text, car.figures, car.rgb, car.blocked, !player.id ? "Host" : missing ? "Course" : ready ? "Ready" : "Waiting", link, slow, ready, me);
    }
    int k = std::max(0, first - humans);
    if (end > humans) {
        for (const auto& c : roster_extras(k, end - humans))
            row(humans + k++, c.name, c.car.empty() ? "Loading..." : c.car, c.figures, c.rgb, c.blocked, c.status, {}, false, false, false);
    }
    roster_.draw(ui);
}

void OnlineLobby::render_preview(Ui& ui, UiRect tile, int index, const LobbyRow& item, bool vehicle, const std::string& course) {
    const auto& p = ui.palette();
    const float h = std::clamp(std::round(tile.h * .23f), 21.0f, 28.0f);
    const UiRect image{tile.x, tile.y, tile.w, tile.h - h};
    const UiRect caption{tile.x, image.bottom(), tile.w, h};
    if (image.h > 0) {
        const SDL_FRect area{image.x, image.y, image.w, image.h};
        if (vehicle) {
            ui.gradient(image, {192,210,230}, {240,244,249}, true);
            draw_vehicle_preview(ui, area);
        } else {
            ui.fill(image.x, image.y, image.w, image.h, p.panel);
            if (!course.empty()) draw_course_preview(course, area);
        }
    }
    if (item.enabled && (sel_ == index || hovering(pointer_, tile))) ui.selection(caption);
    else ui.fill(caption.x, caption.y, caption.w, caption.h, vehicle ? vehicle_bar(ui) : p.chrome);
    ui.label({tile.x + 10, caption.y, tile.w - (item.enabled ? 35 : 18), h}, item.value, 15, p.ink);
    if (item.enabled) {
        ui.label({tile.right() - 23, caption.y, 14, h}, ">", 16, p.ink, 1);
        hits_.add(tile, kHitRow, index);
    }
}

// Put the value under the label when side by side text would break words.
// Keep each step as large as on the regular setting rows.
void OnlineLobby::render_compact_field(Ui& ui, MenuTable& table, UiRect box, int index, const LobbyRow& item, bool remove) {
    const auto& p = ui.palette();
    const bool active = item.enabled && (sel_ == index || table.pressed() == index);
    if (active) ui.selection(box, table.pressed() == index);
    else {
        ui.fill(box.x, box.y, box.w, box.h, p.panel);
        ui.fill(box.x + 5, box.bottom() - 1, box.w - 10, 1, Color{166,187,225,42});
    }
    MenuField::Place place{box, {}, {}, {}, {}, {}, index};
    float end = box.right();
    const auto step = [&](UiRect& button, const char* text) {
        end -= 44;
        button = {end, box.y, 44, box.h};
        ui.fill(end, box.y + 5, 1, box.h - 10, Color{170,194,222,100});
        ui.label(button, text, 19, active ? p.ink : p.bright, .5f);
    };
    if (item.enabled && item.arrows) {
        step(place.forward, remove ? ">" : "+");
        step(place.back, remove ? "<" : "-");
    } else if (item.enabled) {
        end -= 25;
        ui.label({end, box.y, 20, box.h}, ">", 18, p.bright, .5f);
    }
    const float gap = box.w < 180 ? 5 : 10;
    const auto label = remove && end - box.x < 94 ? "Remove" : item.label;
    UiRect text{box.x + gap, box.y + 2, end - box.x - gap - 3, 21};
    ui.label(text, label, 15, item.enabled ? p.ink : p.muted);
    text.y += 19;
    if (item.indent > 0) {
        draw_row_extra(ui, item.id, text.y + 6, text.x, false);
        text.x += item.indent;
        text.w -= item.indent;
    }
    ui.label(text, item.value, 14, active ? p.ink : item.enabled ? p.bright : p.muted);
    if (item.enabled) table.add(place);
}

void OnlineLobby::render_lobby(Ui& ui, const net::Session& ns) {
    const auto& p = ui.palette();
    const bool host = ns.is_host(), touch = ui.touch();
    const bool pad = ui.menu_device() == MenuDevice::Controller;
    const bool bike = ui.title() == MenuTitle::TT;
    const auto all = rows();
    const std::string label = host ? course_label() : shown_course();
    std::string course = label;
    for (const auto& c : courses_) if (c.label == label) { course = c.name; break; }
    const std::string wait = net::relay_wait_text(ns.relay_wait());
    const std::string remote = ns.joined() ? remote_problem() : "";
    const std::string warning = car_warning();
    const std::string problem = course_problem();
    if (!host && !ns.course_ready() && ns.settings().course_mod) course = ns.settings().course_mod->name + " (mod)";
    const bool blocked = !problem.empty() || !remote.empty() || !warning.empty();
    int waiting = 0;
    for (const auto& player : ns.players())
        if (player.id && !player_ready(player)) ++waiting;

    std::string detail = wait.empty() ? notice_seconds_ > 0 ? status_ : "" : wait;
    bool bad = wait.empty() && status_bad_ && !detail.empty();
    if (blocked && !bad) {
        detail = !problem.empty() ? problem : !remote.empty() ? remote : warning;
        bad = true;
    }
    if (has_overview() && panel_ == RoomPanel::Overview) {
        render_room_header(ui, ns, waiting, blocked, 0);
        UiRect body = menu_body(ui);
        if (overlay_busy()) body.h -= 31;
        else if (touch && !detail.empty()) body = menu_message(ui, body, detail, bad, 1);
        render_overview(ui, body, course);
        if (!touch && !detail.empty() && !overlay_busy())
            menu_note(ui, {body.x, body.bottom(), body.w, ui.footer_height()}, detail, bad);
        choices_.draw(ui);
        kick_.draw(ui);
        return;
    }
    std::vector<LobbyRow> values(all.size());
    std::vector<int> grid, settings;
    int course_index = -1, first_car = -1, go = -1;
    for (int i = 1; i < int(all.size()); ++i) {
        const Row& rw = all[size_t(i)];
        auto& r = values[size_t(i)];
        switch (rw.slot) {
        case Slot::Roster: continue;
        case Slot::Go: go = i; continue;
        case Slot::Car:
            if (first_car < 0) first_car = i;
            [[fallthrough]];
        case Slot::Grid:
        case Slot::Rules: r = lobby_row(rw.id); break;
        case Slot::Course:
            course_index = i;
            r = lobby_row_of(0, "Course", course, host && !courses_.empty(), false);
            r.opens = r.enabled;
            break;
        case Slot::Laps: r = lobby_row_of(0, "Laps", std::to_string(host ? laps_ : shown_laps()), host, host); break;
        case Slot::Report:
            r = lobby_row_of(0, "Report player", "Server operator", true, false);
            r.opens = true;
            break;
        case Slot::Visibility:
            r = lobby_row_of(0, "List publicly", public_room_ ? "Yes" : "No", host, false);
            r.opens = true;
            break;
        case Slot::Ghost: r = lobby_row_of(0, bike ? "Ghost bikes" : "Ghost cars", ghost_text(shown_ghost_ms()), host, host); break;
        case Slot::Overlays: {
            const auto& opt = kOverlays[size_t(host && !ns.no_mods() ? hud_overlays_ : ns.settings().hud_overlays)];
            const bool edit = can_change_overlays();
            r = lobby_row_of(0, "Race display mods", opt.label, edit, edit,
                             ns.no_mods() ? "Disabled by this server." : host && !edit ? "Locked while guests are ready." : opt.hint);
            break;
        }
        case Slot::Kick: {
            if (!host) continue;
            const auto targets = kickable(ns);
            if (targets.empty()) r = lobby_row_of(0, "Remove player", "No other players", false, false);
            else {
                const auto* target = targets[size_t(std::clamp(kick_sel_, 0, int(targets.size()) - 1))];
                r = lobby_row_of(0, "Remove player", target->name, true, true, warnings_of(ns, target->id));
            }
            break;
        }
        }
        if (sel_ == i && !r.hint.empty() && detail.empty() && r.hint.find('{') == std::string::npos) {
            const bool problem = r.hint_color.r == colors::kBad.r && r.hint_color.g == colors::kBad.g;
            if (!touch || problem || rw.slot == Slot::Kick) {
                detail = r.hint;
                bad = problem;
            }
        }
        (rw.slot == Slot::Grid || rw.slot == Slot::Kick ? grid : settings).push_back(i);
    }
    const auto paint = [&](MenuTable& table, UiRect box, int i, bool selected, bool held) {
        const auto& item = values[size_t(i)];
        if (touch && box.w < 300)
            return render_compact_field(ui, table, box, i, item, all[size_t(i)].slot == Slot::Kick);
        MenuField field{item.opens || !item.arrows ? MenuField::Style::Action : MenuField::Style::Choice, item.label, item.value};
        field.enabled = item.enabled;
        field.steps = item.arrows && !pad;
        auto place = field.draw(ui, box, selected, held, i, false);
        if (item.indent > 0) {
            const float em = touch ? 16.5f : 16;
            const float text = std::max(place.value.x, place.value.right() - Ui::measure(item.value, em));
            if (text - box.x > Ui::measure(item.label, em) + item.indent + 17)
                draw_row_extra(ui, all[size_t(i)].id, box.y + box.h / 2 - 4, text - item.indent, false);
        }
        if (item.enabled) table.add(place);
    };
    if (has_overview()) {
        const bool race = panel_ == RoomPanel::Race;
        UiRect back;
        menu_header(ui, race ? "Race rules" : "Car setup", race && !host ? "Set by host" : "", &back);
        hits_.add(back, kHitBack);
        UiRect body = menu_body(ui);
        if (overlay_busy()) body.h -= 31;
        else if (!detail.empty()) body = menu_message(ui, body, detail, bad, 2);
        const auto indices = panel_rows(all);
        const int at = int(std::find(indices.begin(), indices.end(), sel_) - indices.begin());
        primary_.draw(ui, body, int(indices.size()), at, std::exchange(follow_, false),
            [&](int) { return touch ? ui.row_height() : 39.f; },
            [&](int k, UiRect box, bool on, bool held) { paint(primary_, box, indices[size_t(k)], on, held); }, false);
        menu_footer(ui, "{Up/Down} Select    {Left/Right} Change    {Cross} Confirm    {Triangle} Back");
        choices_.draw(ui);
        return;
    }
    render_room_header(ui, ns, waiting, blocked, go);

    // The roster has a fixed viewport. Joining, changing a setup and
    // reading a status message must never move the controls under a finger.
    UiRect body = menu_body(ui);
    if (overlay_busy()) body.h -= 31;
    const float left_w = std::round(body.w * (touch ? .525f : .515f));
    const UiRect left{body.x, body.y, left_w, body.h};
    UiRect right{left.right() + 4, body.y, body.right() - left.right() - 4, body.h};
    // Two independent steppers need 88 units apiece before their text.
    // Stack the controls on narrower tablets.
    const bool pair = touch && grid.size() == 2 && left.w >= 310;
    const int control_rows = pair ? 1 : int(grid.size());
    const float grid_h = float(control_rows) * ui.row_height();
    const float space = left.h - grid_h - (touch ? 44 : 48);
    const float max_cards = touch ? std::clamp(space - 6 * 15, 55.0f, 174.0f) : 174.0f;
    const float cards = std::round(std::min(space * (touch ? .425f : .45f), max_cards));
    const UiRect roster{left.x, left.y, left.w, left.h - grid_h - cards};
    render_roster(ui, ns, roster, waiting);
    const float half = first_car < 0 ? left.w : std::floor((left.w - 3) / 2);
    const UiRect course_tile{left.x, roster.bottom() + 3, half, cards - 6};
    render_preview(ui, course_tile, course_index, values[size_t(course_index)], false, label);
    if (first_car >= 0) {
        const float x = course_tile.right() + 3;
        render_preview(ui, {x, course_tile.y, left.right() - x, course_tile.h}, first_car, values[size_t(first_car)], true, label);
    }

    const auto locate = [&](const std::vector<int>& v) {
        auto it = std::find(v.begin(), v.end(), sel_);
        return it == v.end() ? -1 : int(it - v.begin());
    };
    const UiRect controls{left.x, left.bottom() - grid_h, left.w, grid_h};
    primary_.draw(ui, controls, control_rows, pair ? -1 : locate(grid), follow_,
        [&](int) { return ui.row_height(); },
        [&](int k, UiRect box, bool on, bool held) {
            if (!pair) return paint(primary_, box, grid[size_t(k)], on, held);
            box.w /= 2;
            render_compact_field(ui, primary_, box, grid[0], values[size_t(grid[0])], false);
            box.x += box.w;
            render_compact_field(ui, primary_, box, grid[1], values[size_t(grid[1])], true);
            ui.fill(box.x, box.y + 4, 1, box.h - 8, p.muted);
        }, false);

    const char* personal_title = bike ? "Your bike" : "Your car";
    const bool tabs = touch && first_car >= 0;
    if (sel_ >= course_index && sel_ < go) personal_ = first_car >= 0 && sel_ >= first_car;
    if (tabs) {
        const auto tab = [&](bool personal, const char* title, int target) {
            const float w = right.w / 2;
            const UiRect r{right.x + (personal ? w : 0), right.y, w, 44};
            const bool active = personal == personal_;
            ui.fill(r.x, r.y, r.w, r.h, !active ? p.deep : personal ? vehicle_bar(ui) : p.chrome);
            if (active) ui.fill(r.x, r.bottom() - 3, r.w, 3, p.edge);
            ui.label(inset(r, 5), title, 17, active ? p.ink : p.muted, .5f, FontFace::Title);
            hits_.add(r, kHitSection, target);
        };
        tab(false, "Race rules", course_index);
        tab(true, personal_title, first_car);
        right.y += 44;
        right.h -= 44;
        std::erase_if(settings, [&](int i) { return (i >= first_car) != personal_; });
    }

    const auto title = [&](int i) { return !tabs && (i == first_car || i == course_index); };
    const float cap = 27;
    const float room = right.h - (first_car < 0 ? cap : 2 * cap);
    const float row_h = touch ? ui.row_height() : std::clamp(room / float(settings.size()), 21.0f, 34.0f);
    secondary_.draw(ui, right, int(settings.size()), locate(settings), follow_,
        [&](int k) {
            const float h = std::round(row_h * float(k + 1)) - std::round(row_h * float(k));
            return h + (title(settings[size_t(k)]) ? cap : 0);
        },
        [&](int k, UiRect box, bool on, bool held) {
            const int i = settings[size_t(k)];
            if (title(i)) {
                const bool personal = i == first_car;
                lobby_heading(ui, {box.x, box.y, box.w, cap}, personal ? personal_title : "Race rules",
                              personal ? "" : host ? "Host controls" : "Set by host", false, personal);
                box.y += cap;
                box.h -= cap;
            }
            paint(secondary_, box, i, on, held);
        }, false);
    follow_ = false;

    std::string hint = "{Up/Down} Select    {Left/Right} Change    {Cross} Confirm";
    if (first_car >= 0 && values[size_t(first_car)].enabled) hint += bike ? "    {Square} Bike" : "    {Square} Car";
    if (roster_.limit() > 0) hint += "    {L2}/{R2} Grid";
    menu_footer(ui, hint + "    {Triangle} Leave");
    if (!detail.empty() && !overlay_busy()) {
        if (touch) {
            // There is no touch footer. Use the stills, never the choices,
            // as the backdrop for a notice or an eligibility warning.
            const auto lines = Ui::wrap(detail, (left.w - 20) * Ui::kBodyEm / 14);
            const float h = lines.size() > 1 ? 38 : 23;
            ui.fill(left.x, course_tile.y, left.w, h, Color{p.deep.r, p.deep.g, p.deep.b, 230});
            for (size_t i = 0; i < std::min<size_t>(lines.size(), 2); ++i)
                ui.label({left.x + 10, course_tile.y + 2 + float(i) * 17, left.w - 20, 18}, lines[i], 14, bad ? kProblem : p.ink);
        } else {
            menu_note(ui, {body.x, body.bottom(), body.w, ui.footer_height()}, detail, bad);
        }
    }
    choices_.draw(ui);
    kick_.draw(ui);
}

} // namespace gt3r
