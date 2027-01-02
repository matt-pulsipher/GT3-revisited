// The online lobby without a game (app/online_lobby.h): a side of its own, built with the engine and the UI alone.

#include "test_framework.h"

#include "app/lobby_pickers.h"
#include "app/online_lobby.h"
#include "app/online_race_ui.h"
#include "app/opponent_grid.h"
#include "base/config.h"
#include "base/sha256.h"
#include "vfs/vfs.h"
#include "net/discovery.h"
#include "net/rendezvous.h"
#include "net/relay_server.h"
#include "net/session.h"
#include "net/socket.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

#include <SDL3/SDL_render.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>

using namespace gt3r;

namespace {

class TestSide : public OnlineLobby {
public:
    IniDocument cfg;
    int saves = 0, start_actions = 0;
    // Discord's side: a Join's secret, taken once.
    std::optional<std::string> discord_join;
    std::optional<OnlineLobby::Lan> network; // the local network's lobbies: none listed unless a test asks

    explicit TestSide(const std::string& server = {}) {
        if (!server.empty()) cfg.set("online", "server", server);
        set_courses({{"one", "Course One"}, {"two", "Course Two"}});
        load_lobby_config("two");
    }

protected:
    IniDocument& config() override { return cfg; }
    void save_config() override { ++saves; }
    SDL_Window* window() const override { return nullptr; }
    bool game_keyboard() const override { return false; }
    void leave_screen() override {}
    std::vector<LobbyRow> start_rows() override {
        return {lobby_row_of(7, "Lights", "On", true, true), lobby_row_of(8, "Horn", "Off", true, false)};
    }
    void start_row_action(int, int) override { ++start_actions; }
    Layout lobby_layout() const override { return {{}, {1}, {2, 3}}; }
    LobbyRow lobby_row(int id) override { return lobby_row_of(id, "Row " + std::to_string(id), "", true, false); }
    void row_action(int, int, bool) override {}
    std::optional<Lan> lan() const override { return network; }
    std::optional<std::string> take_discord_join() override { return std::exchange(discord_join, std::nullopt); }

public:
    using OnlineLobby::Lan;
    using OnlineLobby::course_label;
    using OnlineLobby::remember;
    using OnlineLobby::status_text;
    const std::string& code() const { return code_; }
};

// A software renderer drawing into its own w x h surface (the lobby drawn in memory); both destroyed with it.
struct SoftwareCanvas {
    SDL_Surface* surface;
    SDL_Renderer* renderer;
    SoftwareCanvas(int w, int h)
        : surface(SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32)), renderer(surface ? SDL_CreateSoftwareRenderer(surface) : nullptr) {}
    ~SoftwareCanvas() {
        if (renderer) SDL_DestroyRenderer(renderer);
        if (surface) SDL_DestroySurface(surface);
    }
};

} // namespace

TEST(online_lobby_start_page) {
    TestSide side;
    CHECK(side.page() == OnlineLobby::kPageStart);
    CHECK(side.course_label() == "two"); // the default course when none is kept
    // Drawn in memory (a software renderer on a surface).
    const SoftwareCanvas canvas(Ui::kWidth, Ui::kHeight);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (!renderer) return;
    {
        Ui ui(renderer);
        ui.set_layout(640, 360, {0, 0, 640, 360}, true);
        side.lobby_render(ui);
    }
    // Back, the server, public races and both private session actions fit alongside Driver.
    CHECK(side.lobby_clickable(35, 22));
    CHECK(side.lobby_clickable(100, 90));
    CHECK(side.lobby_clickable(460, 90));
    CHECK(side.lobby_clickable(100, 136));
    CHECK(side.lobby_clickable(100, 182));
    CHECK(side.lobby_clickable(100, 225));
    CHECK(!side.lobby_clickable(100, 270));
    CHECK(side.lobby_clickable(460, 136)); // Join by address
    CHECK(side.lobby_clickable(460, 230)); // Player name
}

TEST(online_lobby_remembers) {
    TestSide side;
    side.remember();
    CHECK(side.saves == 1);
    CHECK(side.cfg.get("online", "course").value_or("") == "two");
    CHECK(side.cfg.get("online", "laps").value_or("") == "2");
    CHECK(side.cfg.get("online", "ghost_ms").value_or("") == "150");
    CHECK(side.cfg.get("online", "hud_overlays") == "off");
    CHECK(side.cfg.get("online", "name").value_or("") == "Player");
}

TEST(online_lobby_launch_session) {
    // --host and --join <code> among the arguments.
    std::vector<std::string> args = {"disc.iso", "--join", "abcd-efgh", "--host", "--join"};
    LaunchSession s;
    size_t i = 0;
    CHECK(!read_launch_session(args, i, s));
    i = 1;
    CHECK(read_launch_session(args, i, s));
    CHECK(s.kind == LaunchSession::Kind::Join && s.code == "abcd-efgh" && i == 2);
    i = 3;
    CHECK(read_launch_session(args, i, s));
    CHECK(s.kind == LaunchSession::Kind::Host && i == 3);
    i = 4;
    CHECK(!read_launch_session(args, i, s)); // --join without a code
    // The next lobby takes a join once, with the code on its start page (whether the join gets through depends on the
    // machine's network: not checked).
    request_launch_session({LaunchSession::Kind::Join, "abcd-efgh", {}});
    CHECK(launch_session_requested());
    TestSide side;
    MenuInput m;
    side.lobby_update(m);
    CHECK(!launch_session_requested());
    CHECK(side.code() == "abcd-efgh");
    CHECK(!net::online().active() || !net::online().is_host());
    net::online().close();
}

namespace {

// One frame of the lobby with `b` pressed (none: nothing).
void lobby_frame(OnlineLobby& l, MenuInput& m, std::optional<PadButton> b = std::nullopt) {
    PadState up;
    m.update(up, 1.0 / 60);
    if (b) {
        PadState down;
        down.buttons = u16(1u << unsigned(*b));
        m.update(down, 1.0 / 60);
    }
    l.lobby_update(m);
}

} // namespace

TEST(online_lobby_saved_servers) {
    TestSide side("club.example");
    MenuInput m;
    auto press = [&](PadButton b) { lobby_frame(side, m, b); };
    press(PadButton::Up); // Community servers
    press(PadButton::Cross); // opens on the saved club
    press(PadButton::Up);
    press(PadButton::Up); // Official
    press(PadButton::Cross);
    CHECK(side.cfg.get("online", "server") == "gt3r.gameversions.com");
    CHECK(side.cfg.get("community_servers", "server") == "club.example");
    press(PadButton::Up); // confirming returned to Create session
    press(PadButton::Up); // Community servers
    press(PadButton::Cross); // reopen on Official
    press(PadButton::Down);
    press(PadButton::Down);
    press(PadButton::Cross);
    CHECK(side.cfg.get("online", "server") == "club.example");
    press(PadButton::Up); // confirming returned to Public races
    press(PadButton::Cross);
    press(PadButton::Down); // Add server
    press(PadButton::Down);
    press(PadButton::Cross); // Remove selected server
    press(PadButton::Down);
    press(PadButton::Cross);
    CHECK(side.cfg.get("online", "server") == "gt3r.gameversions.com");
    CHECK(!side.cfg.get("community_servers", "server"));
}

TEST(online_lobby_public_race) {
    net::online().close();
    net::RelayServer relay;
    relay.set_community("Weekend Club");
    if (!relay.open(0)) SKIP("no UDP sockets here");
    const auto address = "127.0.0.1:" + std::to_string(relay.port());
    net::Session host;
    CHECK(host.host_via(address, "Host", "a", 0));
    net::Settings settings;
    settings.course = "one";
    host.set_settings(settings);
    struct Side : TestSide {
        using TestSide::TestSide;
        using OnlineLobby::load_lobby_config;
    } side("127.0.0.1:7650");
    side.cfg.set("community_servers", "server", address);
    side.cfg.set("online", "code", "ABCD2345");
    side.load_lobby_config("two");
    MenuInput m;
    lobby_frame(side, m, PadButton::Up);
    lobby_frame(side, m, PadButton::Cross); // saved servers, on the old club
    lobby_frame(side, m, PadButton::Up); // highlight another saved server
    CHECK(side.cfg.get("online", "server") == "127.0.0.1:7650");
    lobby_frame(side, m, PadButton::Cross);
    CHECK(side.cfg.get("online", "server") == address && side.code().empty());
    side.load_lobby_config("two"); // same choice when the lobby reopens
    const auto until = [&](auto ready) {
        for (int i = 0; i < 2000; ++i) {
            host.poll();
            relay.step(0);
            lobby_frame(side, m);
            if (ready()) return true;
            SDL_Delay(2);
        }
        return false;
    };
    CHECK(until([&] { return !host.code().empty(); }));
    host.list_publicly(true, 6);
    CHECK(until([&] { return side.cfg.get("community_names", "server") == address + " Weekend Club"; }));
    lobby_frame(side, m, PadButton::Cross); // Public races from Online battle
    lobby_frame(side, m, PadButton::Triangle); // back to the same row
    lobby_frame(side, m, PadButton::Cross);
    lobby_frame(side, m, PadButton::Cross); // no intervening picker
    CHECK(until([&] { return net::online().joined(); }));
    CHECK(net::online().session_code().empty());
    CHECK(side.page() == OnlineLobby::kPageLobby);
    CHECK(net::online().server_text() == address);
    net::online().close();
    lobby_frame(side, m); // disconnected back to Public races
    lobby_frame(side, m, PadButton::Triangle); // Online battle
    lobby_frame(side, m, PadButton::Down);
    lobby_frame(side, m, PadButton::Cross); // Create session
    CHECK(net::online().is_host() && net::online().server_text() == address);
    CHECK(side.cfg.get("online", "server") == address);
    net::online().close();
    lobby_frame(side, m);
    lobby_frame(side, m, PadButton::Down);
    lobby_frame(side, m, PadButton::Cross); // Join with code
    SDL_Event e{};
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = host.code().c_str();
    side.lobby_event(m, e);
    lobby_frame(side, m, PadButton::Start);
    CHECK(until([&] { return net::online().joined(); }));
    CHECK(net::online().session_code() == host.code() && net::online().server_text() == address);
    net::online().close();
}

TEST(online_lobby_paste_invitation) {
    net::online().close();
    net::RelayServer relay;
    relay.set_community("Private Club");
    const auto dir = test::temp_dir("lobby_invitation");
    const std::string invite = "A8CMZP3NQ6";
    net::CommunityRules rules;
    std::string error;
    CHECK(net::CommunityRules::parse("mods=on\nmembership=invite\ninvite=" + invite, rules, error));
    CHECK(rules.load_claims(dir / "claims", error));
    CHECK(relay.apply_rules(rules));
    if (!relay.open(0)) SKIP("no UDP sockets here");
    struct Side : TestSide {
        using TestSide::TestSide;
        int pastes = 0;
        std::string data;
        std::string community_data_dir() const override { return data; }
        std::string paste_session_text() override {
            return ++pastes == 1 ? "ABCD-2345" : " a8cmz-P3n q6 ";
        }
    } side("127.0.0.1:" + std::to_string(relay.port()));
    side.data = dir.string();
    MenuInput m;
    auto until = [&](auto ready) {
        for (int i = 0; i < 1500; ++i) {
            relay.step(0);
            lobby_frame(side, m);
            if (ready()) return true;
            SDL_Delay(2);
        }
        return false;
    };
    CHECK(until([&] { return side.cfg.get("community_names", "server").has_value(); }));
    lobby_frame(side, m, PadButton::Down); // Membership
    lobby_frame(side, m, PadButton::Cross);
    lobby_frame(side, m, PadButton::Down); // Paste invitation
    CHECK(side.pastes == 0);
    lobby_frame(side, m, PadButton::Cross);
    CHECK(side.pastes == 1 && side.status_text() == "Invalid invitation");
    const auto claim = dir / "claims" / net::invite_label(invite);
    CHECK(!std::filesystem::exists(claim));
    lobby_frame(side, m, PadButton::Cross);
    CHECK(side.pastes == 2);
    CHECK(until([&] { return std::filesystem::exists(claim) && side.status_text().empty(); }));
    std::filesystem::remove_all(dir);
}

TEST(online_lobby_required_course) {
    struct Side : TestSide {
        Vfs vfs{nullptr};
        std::string mods = test::temp_dir("lobby_courses").generic_string();
        std::optional<game::CourseLibrary> course_library() override {
            return game::CourseLibrary{vfs, game::gt3_course_format(), mods,
                                       [](const std::string&) { return game::CourseLibrary::Kind::Missing; },
                                       [] { CHECK(false); }}; // nothing in this test may reach installation
        }
        void connect(u16 port) {
            address_ = "127.0.0.1:" + std::to_string(port);
            join();
        }
    };
    net::Session host;
    if (!host.host(0, "Host", "", 0)) SKIP("no UDP sockets here");
    net::Session& guest = net::online();
    guest.close();
    Side side;
    MenuInput m;
    auto until = [&](auto done) {
        for (int i = 0; i < 1500; ++i) {
            host.poll();
            lobby_frame(side, m);
            if (done()) return true;
            SDL_Delay(2);
        }
        return false;
    };
    auto select = [&](const std::string& label) {
        net::Settings st;
        st.course = label;
        st.hud_overlays = net::HudPolicy::Full;
        if (label != "one") {
            const Bytes bad(2048, u8(label[0])); // the hash is good but the contents are not a course
            st.course_mod = net::CourseMod{sha256_hex(bad), u32(bad.size()), label};
            host.offer_package(st.course_mod->hash, bad);
        }
        host.set_settings(st);
    };
    select("alpha");
    side.connect(host.port());
    CHECK(until([&] { return guest.joined() && !guest.course_ready(); }));
    const std::string first = host.settings().course_mod->hash;
    CHECK(!guest.download(first) && !host.course_ready());
    // Joining a room must not overwrite the guest's own hosting preference.
    CHECK(guest.settings().hud_overlays == net::HudPolicy::Full);
    side.remember();
    CHECK(host_hud_policy(side.cfg) == net::HudPolicy::Off);
    // A new question while one is open replaces it. No input goes through to the lobby.
    select("bravo");
    CHECK(until([&] { return guest.course() == "bravo"; }));
    CHECK(!guest.download(first));
    const SoftwareCanvas canvas(Ui::kWidth, Ui::kHeight);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer);
    if (renderer) {
        Ui ui(renderer);
        side.lobby_render(ui);
        CHECK(side.lobby_clickable(230, 240) && side.lobby_clickable(410, 240));
        CHECK(!side.lobby_clickable(100, 56));
    }
    lobby_frame(side, m, PadButton::Circle);
    CHECK(!guest.active() && side.page() == OnlineLobby::kPageStart);
    CHECK(until([&] { return host.players().size() == 1; }));

    // Going back to a disc course takes the question down. A later mod needs fresh consent.
    side.connect(host.port());
    CHECK(until([&] { return guest.joined() && !guest.course_ready(); }));
    select("one");
    CHECK(until([&] { return guest.course() == "one" && guest.course_ready(); }));
    CHECK(side.page() == OnlineLobby::kPageLobby && host.course_ready());
    select("alpha");
    CHECK(until([&] { return guest.course() == "alpha"; }));
    CHECK(!guest.download(first));
    lobby_frame(side, m, PadButton::Cross);
    CHECK(guest.download(first));
    CHECK(until([&] { return !guest.active(); }));
    CHECK(side.page() == OnlineLobby::kPageStart && std::filesystem::is_empty(side.mods));
    guest.close();
}

TEST(online_lobby_edit_device_switch) {
    net::online().close();
    struct Side : TestSide {
        int left = 0;
        void leave_screen() override { ++left; }
    } side;
    MenuInput m;
    const SoftwareCanvas canvas(832, 468);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (renderer) {
        Ui ui(renderer);
        auto draw = [&](MenuDevice device) {
            ui.landscape_layout(832, 468, 832, 468, {0, 0, 832, 468}, device, 1);
            side.lobby_render(ui);
        };
        for (int i = 0; i < 4; ++i) lobby_frame(side, m, PadButton::Down); // Player name
        for (MenuDevice device : {MenuDevice::Keyboard, MenuDevice::Controller, MenuDevice::Touch}) {
            lobby_frame(side, m, PadButton::Cross);
            draw(device);
            CHECK(side.keyboard_open() == (device != MenuDevice::Keyboard));
            SDL_Event e{};
            e.type = SDL_EVENT_TEXT_INPUT;
            e.text.text = "x";
            side.lobby_event(m, e);
            const int before = side.saves;
            // Also covers Triangle as the very first controller input in a desktop dialog.
            lobby_frame(side, m, PadButton::Triangle);
            CHECK(!side.keyboard_open());
            CHECK(side.saves == before + 1);
            CHECK(side.cfg.get("online", "name").value_or("") == "Player");
        }
        lobby_frame(side, m, PadButton::Cross);
        draw(MenuDevice::Keyboard);
        // GT4 and TT dispatch both the mouse event and a mapped Triangle.
        SDL_Event click{};
        click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        click.button.button = SDL_BUTTON_RIGHT;
        side.lobby_event(m, click);
        lobby_frame(side, m, PadButton::Triangle);
        lobby_frame(side, m);
        CHECK(side.left == 0);
        lobby_frame(side, m, PadButton::Cross);
        draw(MenuDevice::Keyboard);
        draw(MenuDevice::Controller);
        CHECK(side.keyboard_open());
        lobby_frame(side, m, PadButton::Start);
        CHECK(!side.keyboard_open());
    }
}

TEST(online_lobby_interrupted_picker) {
    struct Room : TestSide {
        int closed = 0, left = 0;
        using OnlineLobby::open_page;
        void close_side_page() override { ++closed; }
        void leave_screen() override { ++left; }
    } room;
    MenuInput m;
    net::online().close();
    room.open_page(OnlineLobby::kFirstSidePage);
    // The session ended behind the picker. Its Back must not leave Online as well.
    lobby_frame(room, m, PadButton::Triangle);
    CHECK(room.page() == OnlineLobby::kPageStart);
    CHECK(room.closed == 1 && room.left == 0);
    lobby_frame(room, m, PadButton::Triangle);
    CHECK(room.closed == 1 && room.left == 1);
}

TEST(online_lobby_paint_row) {
    std::vector<PaintInfo> paints;
    auto row = lobby_paint_row(1, paints, 1, false, false);
    CHECK(!row.enabled && !row.arrows && row.indent == 0);
    paints.push_back({0, ""});
    row = lobby_paint_row(1, paints, 0, false, false);
    CHECK(!row.enabled && !row.arrows && row.value == "Fixed finish");
    paints.front().name = "Silver";
    row = lobby_paint_row(1, paints, 0, false, false);
    CHECK(!row.enabled && row.value == "Silver" && row.indent > 0);
    paints.push_back({0, "Blue"});
    row = lobby_paint_row(1, paints, 1, false, false);
    CHECK(row.enabled && row.arrows && row.value == "Blue  2 of 2");
    row = lobby_paint_row(1, paints, 1, false, true);
    CHECK(!row.enabled && !row.arrows && row.value == "Blue  2 of 2");
    row = lobby_paint_row(1, paints, 1, true, false);
    CHECK(!row.enabled && !row.arrows && row.value == "Silver");
}

TEST(online_lobby_host_shortcuts) {
    class Host : public TestSide {
    public:
        int course = 0, row = -1, starts = 0;
        bool ready = false;
        bool open_host(u16, std::string* error) override { return OnlineLobby::open_host(0, error); }
        void open_course_page() override { ++course; }
        void row_action(int id, int, bool cross) override { if (cross) row = id; }
        bool everyone_ready() const override { return ready; }
        void start() override { ++starts; }
    } host;
    MenuInput m;
    auto& ns = net::online();
    ns.close();
    request_launch_session({LaunchSession::Kind::Host, {}, {}});
    lobby_frame(host, m);
    CHECK(ns.active() && ns.is_host() && host.page() == OnlineLobby::kPageLobby);
    lobby_frame(host, m, PadButton::Cross);
    CHECK(host.course == 1);
    lobby_frame(host, m, PadButton::Square);
    CHECK(host.row == 2);
    lobby_frame(host, m, PadButton::Start);
    CHECK(host.starts == 0);
    lobby_frame(host, m, PadButton::Cross);
    CHECK(host.starts == 0); // normal readiness check still applies
    host.ready = true;
    lobby_frame(host, m, PadButton::Start);
    CHECK(host.starts == 0);
    lobby_frame(host, m, PadButton::Cross);
    CHECK(host.starts == 1);
    ns.close();
}

TEST(online_lobby_overview_panels) {
    class Host : public TestSide {
    public:
        bool open_host(u16, std::string* error) override { return OnlineLobby::open_host(0, error); }
        bool has_overview() const override { return true; }
        void update_overview(MenuInput& m, int) override {
            if (m.pressed(PadButton::Cross)) show_panel(RoomPanel::Race);
            if (m.pressed(PadButton::Square)) show_panel(RoomPanel::Vehicle);
        }
        void row_action(int id, int, bool cross) override { if (cross) row = id; }
        bool everyone_ready() const override { return true; }
        void start() override { ++starts; }
        int row = -1, starts = 0;
    } host;
    MenuInput m;
    auto& ns = net::online();
    ns.close();
    request_launch_session({LaunchSession::Kind::Host, {}, {}});
    lobby_frame(host, m);
    CHECK(ns.is_host());
    const auto press = [&](PadButton b) { lobby_frame(host, m, b); };
    press(PadButton::Cross);
    press(PadButton::Right);
    CHECK(host.cfg.get("online", "laps") == "3");
    press(PadButton::Up); // Wrap to the side's last rule.
    press(PadButton::Cross);
    CHECK(host.row == 1);
    press(PadButton::Triangle);
    press(PadButton::Square);
    press(PadButton::Cross);
    CHECK(host.row == 2);
    press(PadButton::Down);
    press(PadButton::Cross);
    CHECK(host.row == 3);
    press(PadButton::Triangle);
    CHECK(host.page() == OnlineLobby::kPageLobby);
    press(PadButton::Start);
    CHECK(host.starts == 0);
    press(PadButton::Cross);
    CHECK(host.starts == 1);
    ns.close();
}

TEST(online_lobby_host_controls_hud_overlays) {
    using net::HudPolicy;
    class Host : public TestSide {
    public:
        bool open_host(u16, std::string* error) override { return OnlineLobby::open_host(0, error); }
        void settings_changed() override {
            auto& ns = net::online();
            net::Settings st = ns.settings();
            st.hud_overlays = hud_overlays_;
            ns.set_settings(st);
        }
        HudPolicy read_config() { load_lobby_config("two"); return hud_overlays_; }
    } host;
    host.cfg.set("online", "hud_overlays", "unknown");
    CHECK(host.read_config() == HudPolicy::Off);
    MenuInput m;
    auto& ns = net::online();
    ns.close();
    request_launch_session({LaunchSession::Kind::Host, {}, {}});
    lobby_frame(host, m);
    if (!ns.is_host()) SKIP("no UDP sockets here");
    for (int i = 0; i < 3; ++i) lobby_frame(host, m, PadButton::Down);
    lobby_frame(host, m, PadButton::Right);
    CHECK(ns.settings().hud_overlays == HudPolicy::Player);
    CHECK(host.cfg.get("online", "hud_overlays") == "player");
    lobby_frame(host, m, PadButton::Cross);
    lobby_frame(host, m, PadButton::Down);
    lobby_frame(host, m, PadButton::Cross);
    CHECK(ns.settings().hud_overlays == HudPolicy::Full);
    CHECK(host.read_config() == HudPolicy::Full);
    net::Session guest;
    CHECK(guest.join("127.0.0.1:" + std::to_string(ns.port()), "Guest", "car", 0));
    auto until = [&](auto done) {
        for (int i = 0; i < 1500; ++i) {
            guest.poll();
            lobby_frame(host, m);
            if (done()) return true;
            SDL_Delay(2);
        }
        return false;
    };
    CHECK(until([&] { return guest.settings().hud_overlays == HudPolicy::Full; }));
    // Recheck the lock when applying a choice if someone readies up with the picker open.
    lobby_frame(host, m, PadButton::Cross);
    lobby_frame(host, m, PadButton::Up);
    guest.set_ready(true);
    CHECK(until([&] { return ns.all_ready(); }));
    lobby_frame(host, m, PadButton::Cross);
    lobby_frame(host, m, PadButton::Left);
    CHECK(ns.settings().hud_overlays == HudPolicy::Full);
    guest.set_ready(false);
    CHECK(until([&] { return !ns.all_ready(); }));
    lobby_frame(host, m, PadButton::Left);
    CHECK(until([&] { return guest.settings().hud_overlays == HudPolicy::Player; }));
    ns.close();
}

TEST(online_lobby_previews_and_touch_sections) {
    class Room : public TestSide {
    public:
        SDL_FRect course{}, car{};
        int opened = -1, step = 0, extras = 0, first = -1;
        bool locked = false;
        std::string copied;
        bool open_host(u16, std::string* error) override { return OnlineLobby::open_host(0, error); }
        Layout lobby_layout() const override { return {{10}, {11, 12, 13, 14}, {20, 21, 22, 23, 24, 25, 26}}; }
        LobbyRow lobby_row(int id) override { return lobby_row_of(id, "Row", "Value", id != 20 || !locked, id == 10); }
        void row_action(int id, int h, bool) override { opened = id; step = h; }
        void open_course_page() override { opened = 1; }
        int roster_extra_count() const override { return extras; }
        std::vector<RosterExtra> roster_extras(int i, int) override { first = i; return {}; }
        void draw_course_preview(const std::string& label, const SDL_FRect& r) override {
            CHECK(label == "two");
            course = r;
        }
        void draw_vehicle_preview(Ui&, const SDL_FRect& r) override { car = r; }
        bool copy_session_text(const std::string& text) override { copied = text; return true; }
    } room;
    auto& ns = net::online();
    ns.close();
    MenuInput m;
    request_launch_session({LaunchSession::Kind::Host, {}, {}});
    lobby_frame(room, m);
    if (!ns.is_host()) SKIP("no UDP sockets here");
    const SoftwareCanvas canvas(832, 468);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (renderer) {
        Ui ui(renderer);
        const auto draw = [&] { room.lobby_render(ui); };
        const auto tap = [&](float x, float y) {
            SDL_Event e{};
            e.tfinger.touchID = 7;
            e.tfinger.fingerID = 1;
            e.tfinger.x = x;
            e.tfinger.y = y;
            e.type = SDL_EVENT_FINGER_DOWN;
            room.lobby_event(m, e);
            e.type = SDL_EVENT_FINGER_UP;
            room.lobby_event(m, e);
            lobby_frame(room, m);
            draw();
        };
        ui.set_layout(800, 360, {0, 0, 800, 360}, true);
        draw();
        const auto before = room.car;
        room.extras = 5;
        draw();
        CHECK(room.car.y == before.y && room.car.h == before.h);
        CHECK(room.course.y == room.car.y && room.course.h == room.car.h);
        CHECK(room.course.w > 160 && room.car.h > 44);
        tap(704, 69); // Your car: just switch sections, never invoke the first row
        CHECK(room.opened == -1);
        tap(535, 115);
        CHECK(room.opened == 20);
        tap(503, 69); // Race rules
        CHECK(room.opened == 20);
        tap(535, 115);
        CHECK(room.opened == 1);
        tap(room.car.x + 10, room.car.y + 10);
        CHECK(room.opened == 20);
        tap(room.course.x + 10, room.course.y + 10);
        CHECK(room.opened == 1);
        room.locked = true;
        draw();
        CHECK(!room.lobby_clickable(room.car.x + 8, room.car.y + 8));
        tap(room.car.x + 8, room.car.y + 8);
        CHECK(room.opened == 1);
        tap(190, 339); // CPU + and - have distinct targets
        CHECK(room.opened == 10 && room.step == 1);
        tap(144, 339);
        CHECK(room.opened == 10 && room.step == -1);
        tap(52, 339);
        CHECK(room.opened == 10 && room.step == 0);
        CHECK(!room.lobby_clickable(300, 339)); // nobody to remove

        // A narrow landscape display stacks the two controls. Both step
        // targets and the rest of the CPU row still do separate things.
        ui.set_layout(520, 390, {0, 0, 520, 390}, true);
        draw();
        CHECK(room.course.h > 0 && room.car.h == room.course.h);
        tap(252, 323);
        CHECK(room.opened == 10 && room.step == 1);
        tap(212, 323);
        CHECK(room.opened == 10 && room.step == -1);
        tap(63, 323);
        CHECK(room.opened == 10 && room.step == 0);
        CHECK(!room.lobby_clickable(63, 367));
        tap(306, 161); // Laps, in the right pane
        CHECK(room.lobby_clickable(260, 170));
        CHECK(!room.lobby_clickable(12, 25)); // dialog owns the pointer
        lobby_frame(room, m, PadButton::Triangle);
        draw();
        CHECK(room.lobby_clickable(12, 25));
        tap(63, 323);

        ui.landscape_layout(832, 468, 832, 468, {0, 0, 832, 468}, MenuDevice::Controller, 1);
        room.extras = 15;
        draw();
        CHECK(room.first == 0);
        lobby_frame(room, m, PadButton::R2);
        draw();
        CHECK(room.first == 6); // 8th entry, after the host
        lobby_frame(room, m, PadButton::R2);
        draw();
        CHECK(room.first == 8);
        lobby_frame(room, m, PadButton::L2);
        draw();
        CHECK(room.first == 6);
        room.opened = -1;
        lobby_frame(room, m, PadButton::Cross);
        CHECK(room.opened == 10); // paging left focus on CPU cars
        CHECK(room.lobby_clickable(560, 455 - ui.footer_height())); // the last setting is visible
        if (!net::local_addresses().empty()) {
            lobby_frame(room, m, PadButton::Select);
            draw();
            if (room.copied.empty()) lobby_frame(room, m, PadButton::Cross);
            CHECK(room.copied.ends_with(":" + std::to_string(ns.port())));
        }
    }
    ns.close();
}

TEST(online_lobby_two_line_grid) {
    class Room : public TestSide {
    public:
        int extras = 5, first = -1, end = -1;
        bool open_host(u16, std::string* error) override { return OnlineLobby::open_host(0, error); }
        bool roster_two_lines() const override { return true; }
        RosterCar roster_car(const net::Player&) override { return {"Host car", 0x224488, false, "280 PS  /  1350 kg"}; }
        int roster_extra_count() const override { return extras; }
        std::vector<RosterExtra> roster_extras(int from, int until) override {
            first = from, end = until;
            std::vector<RosterExtra> rows;
            for (int i = from; i < until; ++i)
                rows.push_back({"CPU " + std::to_string(i + 1), "A very long car name that needs clipping", "Professional",
                                0x885544, false, "998 PS  /  1500 kg"});
            return rows;
        }
    } room;
    auto& ns = net::online();
    ns.close();
    MenuInput m;
    request_launch_session({LaunchSession::Kind::Host, {}, {}});
    lobby_frame(room, m);
    if (!ns.is_host()) SKIP("no UDP sockets here");
    const SoftwareCanvas canvas(928, 522);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (renderer) {
        Ui ui(renderer);
        const auto draw = [&] { room.lobby_render(ui); };
        ui.set_layout(928, 522, {0, 0, 928, 522}, false);
        draw();
        CHECK(room.first == 0 && room.end == 3); // host plus three CPU cars
        lobby_frame(room, m, PadButton::R2);
        draw();
        CHECK(room.first == 1 && room.end == 5);
        lobby_frame(room, m, PadButton::L2);
        draw();
        CHECK(room.first == 0 && room.end == 3);

        ui.set_layout(520, 390, {0, 0, 520, 390}, true);
        draw();
        CHECK(room.first == 0 && room.end > 0 && room.end <= 3);
        lobby_frame(room, m, PadButton::R2);
        draw();
        CHECK(room.end == 5);
        room.extras = 1;
        draw();
        CHECK(room.first == 0 && room.end == 1); // shrink while scrolled to the end
    }
    ns.close();
}

TEST(online_lobby_guest_focus) {
    class Guest : public TestSide {
    public:
        int action = 0;
        SDL_FRect vehicle{};
        void draw_vehicle_preview(Ui&, const SDL_FRect& area) override { vehicle = area; }
        Layout lobby_layout() const override { return {{4}, {1, 5}, {2, 3}}; }
        LobbyRow lobby_row(int id) override {
            // Read-only race rule and locked paint. The restrictions
            // (5) and CPU lineup (4) still open for inspection.
            return lobby_row_of(id, "Row", "", id != 1 && id != 3, false);
        }
        void row_action(int id, int, bool cross) override { if (cross) action = id; }
    } guest;
    MenuInput m;
    auto& ns = net::online();
    ns.close();
    guest.discord_join = "ABCD2345|127.0.0.1:7650";
    lobby_frame(guest, m);
    if (!ns.active()) SKIP("no UDP sockets here");
    CHECK(!ns.is_host() && guest.page() == OnlineLobby::kPageLobby);
    const SoftwareCanvas canvas(800, 360);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (renderer) {
        Ui ui(renderer);
        ui.set_layout(800, 360, {0, 0, 800, 360}, true);
        guest.lobby_render(ui);
        CHECK(guest.vehicle.w > 0);
        CHECK(!guest.lobby_clickable(25, guest.vehicle.y + 5)); // course is set by the host
        CHECK(guest.lobby_clickable(guest.vehicle.x + 5, guest.vehicle.y + 5));
        CHECK(guest.lobby_clickable(470, 70)); // guests can still inspect the rules
    }
    const auto open = [&](int id) {
        guest.action = 0;
        lobby_frame(guest, m, PadButton::Cross);
        CHECK(guest.action == id);
    };
    open(2);
    lobby_frame(guest, m, PadButton::Up);
    open(5);
    lobby_frame(guest, m, PadButton::Up); // skip the locked rules and course
    open(4);
    lobby_frame(guest, m, PadButton::Down);
    open(5);
    lobby_frame(guest, m, PadButton::Start);
    lobby_frame(guest, m, PadButton::Up); // skip the locked paint
    open(2);
    ns.close();
}

TEST(online_lobby_joins_from_discord) {
    // A Join from Discord: the session through the friend's relay server, the player's own server kept.
    net::online().close();
    TestSide side("mine.example.org");
    MenuInput m;
    side.discord_join = "ABCD2345|127.0.0.1:7650";
    lobby_frame(side, m);
    net::Session& ns = net::online();
    if (!ns.active()) SKIP("no UDP sockets here");
    CHECK(ns.session_code() == "ABCD2345" && ns.server_text() == "127.0.0.1:7650");
    CHECK(side.page() == OnlineLobby::kPageLobby);
    CHECK(side.cfg.get("online", "server").value_or("") == "mine.example.org");

    // Another session's Join while in one: asked first; Circle stays.
    side.discord_join = "EFGH2345|127.0.0.1:7650";
    lobby_frame(side, m);
    const SoftwareCanvas canvas(Ui::kWidth, Ui::kHeight);
    SDL_Renderer* renderer = canvas.renderer;
    if (renderer) {
        Ui ui(renderer);
        side.lobby_render(ui);
        CHECK(side.lobby_clickable(Ui::kWidth / 2 - 90, 116 + 86)); // the prompt's buttons, nothing behind it
        CHECK(!side.lobby_clickable(30, 60));
    }
    lobby_frame(side, m, PadButton::Circle);
    CHECK(ns.session_code() == "ABCD2345");
    // Cross joins it.
    side.discord_join = "EFGH2345|127.0.0.1:7650";
    lobby_frame(side, m);
    lobby_frame(side, m, PadButton::Cross);
    CHECK(ns.session_code() == "EFGH2345");
    // The same session again: nothing to ask.
    side.discord_join = "EFGH-2345|127.0.0.1:7650";
    lobby_frame(side, m);
    lobby_frame(side, m, PadButton::Circle);
    CHECK(ns.session_code() == "EFGH2345");
    net::online().close();

    // A Join from Discord taken in the menus: the next lobby's start page joins through the friend's relay server.
    {
        TestSide fresh;
        const std::string before = fresh.cfg.get("online", "server").value_or(""); // (none: the default, "")
        request_launch_session({LaunchSession::Kind::Join, "abcd-2345", "127.0.0.1:7651"});
        lobby_frame(fresh, m);
        CHECK(fresh.page() == OnlineLobby::kPageLobby && ns.session_code() == "ABCD2345" && ns.server_text() == "127.0.0.1:7651");
        CHECK(fresh.cfg.get("online", "server").value_or("") == before);
        net::online().close();
    }
}

TEST(online_lobby_link_through_another_server) {
    // A join link through a relay server that is not the player's own asks first; one through the player's own does not.
    net::online().close();
    net::Session& ns = net::online();
    MenuInput m;
    const std::string link = "gt3r://join/ABCD-2345?server=127.0.0.1:7650";
    TestSide side; // (no relay server of its own)
    side.discord_join = link;
    lobby_frame(side, m);
    CHECK(!ns.active() && side.page() == OnlineLobby::kPageStart);
    const SoftwareCanvas canvas(Ui::kWidth, Ui::kHeight);
    SDL_Renderer* renderer = canvas.renderer;
    if (renderer) {
        Ui ui(renderer);
        side.lobby_render(ui);
        CHECK(side.lobby_clickable(Ui::kWidth / 2 - 90, 116 + 102)); // the prompt's buttons, nothing behind it
        CHECK(!side.lobby_clickable(100, 46));
    }
    lobby_frame(side, m, PadButton::Circle); // not joined, and not asked again
    lobby_frame(side, m);
    CHECK(!ns.active() && side.page() == OnlineLobby::kPageStart);
    // As the game starts with it, or opens it from the menus: the same question.
    request_launch_session({LaunchSession::Kind::Join, "ABCD2345", "127.0.0.1:7650", true});
    lobby_frame(side, m);
    CHECK(!ns.active() && !launch_session_requested());
    lobby_frame(side, m, PadButton::Cross);
    if (!ns.active()) SKIP("no UDP sockets here");
    CHECK(ns.session_code() == "ABCD2345" && ns.server_text() == "127.0.0.1:7650");
    net::online().close();
    // The player's own server, in any case and with the port understood: joined at once.
    TestSide own("localhost");
    own.discord_join = "gt3r://join/ABCD-2345?server=LocalHost:" + std::to_string(net::kDefaultRelayPort);
    lobby_frame(own, m);
    CHECK(own.status_text() == "Looking for session ABCD-2345..."); // joining, not asking
    for (int i = 0; i < 2000 && !ns.active(); ++i) lobby_frame(own, m), SDL_Delay(5);
    CHECK(ns.active() && ns.session_code() == "ABCD2345");
    net::online().close();
}

namespace {

// Names looked up by the test: each lookup of a name waits until the test answers it. "<name>.fail" cannot be found, any
// other name is this machine. Addresses in numbers are answered at once and not counted.
class Names {
public:
    Names() {
        std::lock_guard lock(mu_);
        asked_ = answered_ = left_ = 0, on_test_thread_ = false, test_thread_ = std::this_thread::get_id();
        net::set_resolver(&resolve);
    }
    ~Names() { // every lookup ends before the system's names are back
        answer(1000);
        std::unique_lock lock(mu_);
        cv_.wait(lock, [] { return left_ == asked_; });
        net::set_resolver(nullptr);
    }
    static void answer(int count = 1) { // the oldest lookups still waiting
        std::lock_guard lock(mu_);
        answered_ += count;
        cv_.notify_all();
    }
    static int asked() {
        std::lock_guard lock(mu_);
        return asked_;
    }
    static bool on_test_thread() {
        std::lock_guard lock(mu_);
        return on_test_thread_;
    }

private:
    static bool resolve(const std::string& text, u16 port, net::Address& out, std::string* error) {
        if (net::parse_address(text, port, out)) return true;
        std::unique_lock lock(mu_);
        if (std::this_thread::get_id() == test_thread_) {
            on_test_thread_ = true; // (and never waits here)
        } else {
            const int turn = asked_++;
            cv_.notify_all();
            cv_.wait(lock, [&] { return answered_ > turn; });
            ++left_;
            cv_.notify_all();
        }
        if (!text.ends_with(".fail")) return net::parse_address("127.0.0.1:9", port, out); // (nobody there)
        if (error) *error = "cannot resolve " + text + ": unknown";
        return false;
    }
    static inline std::mutex mu_;
    static inline std::condition_variable cv_;
    static inline int asked_ = 0, answered_ = 0, left_ = 0;
    static inline bool on_test_thread_ = false;
    static inline std::thread::id test_thread_;
};

struct NamedSide : TestSide {
    int left = 0;
    explicit NamedSide(const std::string& server) : TestSide(server) {}
    void leave_screen() override { ++left; }
    void begin(int how, const std::string& to) { // 0 create, 1 by code, 2 by address
        code_ = "ABCD2345";
        (how == 2 ? address_ : server_) = to;
        if (how == 0) create();
        else if (how == 1) join_code();
        else join();
    }
};

template <class Done> bool lobby_frames_until(OnlineLobby& l, MenuInput& m, Done done) {
    for (int i = 0; i < 4000 && !done(); ++i) {
        lobby_frame(l, m);
        if (!done()) SDL_Delay(2);
    }
    return done();
}

} // namespace

TEST(online_lobby_slow_name) {
    // Creating a session, joining by code and joining by address go on drawing while the name is looked up.
    net::online().close();
    net::Session& ns = net::online();
    const std::string progress[] = {"Connecting...", "Looking for session ABCD-2345...", "Connecting to slow.test..."};
    for (int how = 0; how < 3; ++how) {
        Names names;
        MenuInput m;
        NamedSide side("");
        side.begin(how, "slow.test");
        // The start page, showing what it waits for. The lookup keeps the rows from doing anything.
        for (PadButton b : {PadButton::Cross, PadButton::Down, PadButton::Circle, PadButton::Cross}) lobby_frame(side, m, b);
        CHECK(!ns.active() && side.page() == OnlineLobby::kPageStart && side.status_text() == progress[how]);
        CHECK(lobby_frames_until(side, m, [&] { return names.asked() == 1; }));
        CHECK(side.saves == 0 && side.start_actions == 0 && side.left == 0);
        names.answer();
        if (!lobby_frames_until(side, m, [&] { return ns.active(); })) SKIP("no UDP sockets here");
        CHECK(side.page() == OnlineLobby::kPageLobby && side.saves == 1 && ns.is_host() == (how == 0));
        CHECK(side.status_text() == (how ? progress[how] : ""));
        CHECK(ns.server_text() == (how == 2 ? "" : "slow.test") && ns.via_server() == (how != 2));
        CHECK(names.asked() == 1 && !names.on_test_thread());
        ns.close();
    }
}

TEST(online_lobby_name_not_found) {
    // The lookup fails: the start page says why, nothing is kept, and the next try starts over.
    net::online().close();
    net::Session& ns = net::online();
    for (int how = 0; how < 3; ++how) {
        Names names;
        MenuInput m;
        NamedSide side("");
        for (int tries = 1; tries <= 2; ++tries) {
            side.begin(how, "gone.fail");
            const std::string waiting = side.status_text();
            CHECK(waiting.ends_with("..."));
            names.answer();
            CHECK(lobby_frames_until(side, m, [&] { return side.status_text() != waiting; }));
            CHECK(side.status_text() == std::string(how ? "Cannot join: " : "Cannot create a session: ") + "cannot resolve gone.fail: unknown");
            CHECK(!ns.active() && side.page() == OnlineLobby::kPageStart && side.saves == 0 && names.asked() == tries);
        }
        lobby_frame(side, m, PadButton::Triangle); // nothing is waited for: Back leaves the page
        CHECK(side.left == 1);
    }
}

TEST(online_lobby_name_given_up) {
    // Back gives up. What the abandoned lookup finds opens nothing, whether it ends before or after the next one.
    net::online().close();
    net::Session& ns = net::online();
    Names names;
    MenuInput m;
    {
        NamedSide side("");
        side.begin(1, "first.test");
        CHECK(lobby_frames_until(side, m, [&] { return names.asked() == 1; }));
        lobby_frame(side, m, PadButton::Triangle);
        CHECK(side.left == 0 && side.page() == OnlineLobby::kPageStart && side.status_text() == "Left the session");
        side.begin(0, "second.test");
        CHECK(lobby_frames_until(side, m, [&] { return names.asked() == 2; }));
        names.answer(); // the first
        for (int i = 0; i < 20; ++i) lobby_frame(side, m), SDL_Delay(1);
        CHECK(!ns.active() && side.status_text() == "Connecting...");
        names.answer();
        if (!lobby_frames_until(side, m, [&] { return ns.active(); })) SKIP("no UDP sockets here");
        CHECK(ns.is_host() && ns.server_text() == "second.test");
        ns.close();
        lobby_frame(side, m);
        side.begin(2, "third.test"); // the page goes while this one runs
        CHECK(lobby_frames_until(side, m, [&] { return names.asked() == 3; }));
    }
    names.answer(100);
    CHECK(!ns.active());
}

TEST(online_lobby_no_lookup_needed) {
    // An address in numbers opens at once, and a code that cannot be one is refused at once.
    net::online().close();
    net::Session& ns = net::online();
    Names names;
    for (int how = 0; how < 3; ++how)
        for (const char* to : {"127.0.0.1:7650", "[::1]:7650"}) {
            NamedSide side("");
            side.begin(how, to);
            if (!ns.active() && to[0] == '[') continue; // no IPv6 here
            if (!ns.active()) SKIP("no UDP sockets here");
            CHECK(side.page() == OnlineLobby::kPageLobby);
            ns.close();
        }
    struct Typo : TestSide {
        Typo() : TestSide("slow.test") {
            code_ = "ABC";
            join_code();
        }
    } typo;
    CHECK(!ns.active() && typo.status_text() == "Cannot join: a session code is 8 letters and digits");
    CHECK(names.asked() == 0 && !names.on_test_thread());
}

TEST(online_lobby_slow_name_from_discord) {
    // A Join taken in another session leaves it for the start page while the friend's server is looked up; the player's own
    // server and code stay theirs. A session asked for at launch waits its turn.
    net::online().close();
    net::Session& ns = net::online();
    Names names;
    MenuInput m;
    NamedSide side("127.0.0.1:7650");
    side.discord_join = "ABCD2345|127.0.0.1:7650";
    lobby_frame(side, m);
    if (!ns.active()) SKIP("no UDP sockets here");
    side.discord_join = "EFGH2345|friend.test";
    lobby_frame(side, m);
    lobby_frame(side, m, PadButton::Cross); // leaves this session
    CHECK(!ns.active() && side.page() == OnlineLobby::kPageStart);
    CHECK(side.status_text() == "Looking for session EFGH-2345...");
    request_launch_session({LaunchSession::Kind::Join, "WXYZ2345", "other.test"});
    CHECK(lobby_frames_until(side, m, [&] { return names.asked() == 1; }));
    for (int i = 0; i < 5; ++i) lobby_frame(side, m);
    CHECK(launch_session_requested() && names.asked() == 1);
    names.answer();
    CHECK(lobby_frames_until(side, m, [&] { return ns.active(); }));
    CHECK(ns.session_code() == "EFGH2345" && ns.server_text() == "friend.test" && side.page() == OnlineLobby::kPageLobby);
    CHECK(side.cfg.get("online", "server").value_or("") == "127.0.0.1:7650" && side.code().empty());
    request_launch_session({});
    ns.close();
}

TEST(online_lobby_lan) {
    // A lobby of the local network is a row of the start page after direct connections; Cross joins it by its address.
    net::online().close();
    net::DiscoveryWire wire;
    wire.port = 47660; // (the test's own ports: a game running on this machine is not heard)
    net::Discovery host(wire), other(wire);
    if (!host.host(true) || !other.host(true)) SKIP("no free discovery port");
    net::Discovery::Answer ours, foreign;
    ours.port = 47699, ours.name = "Friend", ours.disc = "disc-a", ours.players = 2, ours.limit = 12;
    foreign.port = 47698, foreign.name = "Stranger", foreign.disc = "disc-b";

    struct Side : TestSide {
        int left = 0, last = -1;
        void leave_screen() override { ++left; }
        void start_row_action(int id, int h) override {
            last = id;
            TestSide::start_row_action(id, h);
        }
    } side;
    side.network = TestSide::Lan{wire, "disc-a", 12, true};
    MenuInput m;
    const SoftwareCanvas canvas(Ui::kWidth, Ui::kHeight);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (!renderer) return;
    const auto session_rows = [&](int count) {
        Ui ui(renderer);
        ui.set_layout(960, 540, {0, 0, 960, 540}, true);
        side.lobby_render(ui);
        const float y = ui.header_height() + 3 * 29 + 5.5f * ui.row_height();
        return side.lobby_clickable(620, y) == (count == 6) && !side.lobby_clickable(620, y + ui.row_height());
    };
    lobby_frame(side, m);
    CHECK(session_rows(5));
    lobby_frame(side, m, PadButton::Up);
    lobby_frame(side, m, PadButton::Up);
    lobby_frame(side, m, PadButton::Up); // second driving aid
    bool listed = false;
    for (int t = 0; t < 2000 && !listed; t += 5) {
        host.poll(ours), other.poll(foreign);
        lobby_frame(side, m);
        listed = session_rows(6); // the other disc's is not listed
        SDL_Delay(5);
    }
    CHECK(listed);
    // Losing a discovered room while tapping Back must not swallow the tap.
    SDL_Event e{};
    e.tfinger.touchID = 7;
    e.tfinger.fingerID = 1;
    e.tfinger.x = 35;
    e.tfinger.y = 22;
    e.type = SDL_EVENT_FINGER_DOWN;
    side.lobby_event(m, e);
    lobby_frame(side, m);
    side.network->disc = "no matches";
    e.type = SDL_EVENT_FINGER_UP;
    side.lobby_event(m, e);
    lobby_frame(side, m);
    CHECK(side.left == 1);
    lobby_frame(side, m);
    CHECK(session_rows(5));
    // A room appears between pressing and releasing the second driving aid.
    // The new row must not take its action or shift the selection.
    e.tfinger.x = 620;
    e.tfinger.y = 90 + 4 * 46 + 29;
    e.type = SDL_EVENT_FINGER_DOWN;
    side.lobby_event(m, e);
    lobby_frame(side, m);
    side.network->disc = "disc-a";
    lobby_frame(side, m);
    CHECK(session_rows(5));
    e.type = SDL_EVENT_FINGER_UP;
    side.lobby_event(m, e);
    lobby_frame(side, m);
    CHECK(side.last == 8);
    lobby_frame(side, m);
    CHECK(session_rows(6));
    // The cursor stayed on the side's second row.
    const int before = side.start_actions;
    lobby_frame(side, m, PadButton::Cross);
    CHECK(side.start_actions == before + 1 && side.last == 8);
    // The selected host disappears before confirmation. Never join a stale
    // address or a different host now occupying that row.
    for (int i = 0; i < 3; ++i) lobby_frame(side, m, PadButton::Up);
    side.network->disc = "no matches";
    lobby_frame(side, m, PadButton::Cross);
    CHECK(!net::online().active() && side.page() == OnlineLobby::kPageStart);
    lobby_frame(side, m);
    CHECK(session_rows(5));
    side.network->disc = "disc-a";
    lobby_frame(side, m);
    CHECK(session_rows(6));
    // Focus fell back to Join by address. The returned host is one step down.
    lobby_frame(side, m, PadButton::Down);
    lobby_frame(side, m, PadButton::Cross);
    net::Session& ns = net::online();
    CHECK(side.start_actions == before + 1); // (the lobby's row, not the side's)
    CHECK(ns.active() && !ns.is_host() && !ns.via_server() && side.page() == OnlineLobby::kPageLobby);
    net::online().close();
}

namespace {

// A game's pictures and facts for the pages: no picture at all, two paints a car.
class TestPictures : public PickerSide {
public:
    SDL_Renderer* r = nullptr;
    MenuInput input;
    int cars_drawn = 0;
    SDL_Renderer* renderer() override { return r; }
    const MenuInput& menu() override { return input; }
    void sound(const char*) override {}
    std::vector<PaintInfo> paints(const PickerCar& c) override {
        if (c.garage >= 0) return {{0x0000FF, "Red"}};
        return {{0x0000FF, "Red"}, {0xFF0000, "Blue"}};
    }
    bool car_icon(const PickerCar&, const SDL_FRect&, float, float) override { return false; }
    bool draw_car(Ui&, const SDL_FRect&, const PickerCar&, int) override { return ++cars_drawn, false; }
    std::vector<std::pair<std::string, std::string>> specs(const PickerCar&) override { return {{"Power", "100 HP"}, {"Weight", ""}}; }
    std::vector<std::string> favorites; // the player's favorite cars
    bool favorite(const PickerCar& c) override { return std::find(favorites.begin(), favorites.end(), c.label) != favorites.end(); }
    bool can_change_favorites() const override { return true; }
    void set_favorite(const PickerCar& c, bool on) override {
        if (on) favorites.push_back(c.label);
        else favorites.erase(std::find(favorites.begin(), favorites.end(), c.label));
    }
    int classes() const override { return 4; }
    std::string class_name(int k) const override { return "Class " + std::to_string(k); }
    std::vector<int> badges;
    bool class_logo(int k, const SDL_FRect&, float) override { return badges.push_back(k), false; }
    std::vector<std::string> makers; // the names on the maker index
    std::string maker_title(const std::string& m) override { return makers.push_back(m), m; }
    void press(std::optional<PadButton> b = std::nullopt) {
        input.update(PadState{}, 1.0 / 60);
        if (!b) return;
        PadState down;
        down.buttons = u16(1u << unsigned(*b));
        input.update(down, 1.0 / 60);
    }
};

PickerCar picker_car(const char* label, const char* maker, int garage = -1) {
    PickerCar c;
    c.label = label, c.name = label, c.maker = maker, c.garage = garage;
    return c;
}

} // namespace

TEST(lobby_maker_entry_and_paint) {
    TestPictures side;
    const SoftwareCanvas canvas(800, 360);
    side.r = canvas.renderer;
    CHECK(side.r != nullptr);
    if (!side.r) return;
    {
        Ui ui(side.r);
        ui.set_layout(800, 360, {0, 0, 800, 360}, true);
        using Result = CarPages::Result;
        CarPages pages;
        const std::vector<PickerCar> cars{picker_car("a", "One"), picker_car("b", "Two"), picker_car("c", "Two")};
        const auto open = [&](int i) {
            pages.open(side, cars, i, 1, {}, {}, CarPages::Entry::Makers);
            pages.render(ui);
        };
        const auto frame = [&](std::optional<PadButton> b = std::nullopt) {
            side.press(b);
            auto result = pages.update();
            pages.render(ui);
            return result;
        };
        const auto tap = [&](float x, float y) {
            SDL_Event e{};
            e.button.button = SDL_BUTTON_LEFT;
            e.button.x = x;
            e.button.y = y;
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            pages.event(e);
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            pages.event(e);
            return frame();
        };
        open(2);
        CHECK(frame(PadButton::Triangle) == Result::Cancelled); // one Back on entry
        open(2);
        CHECK(frame(PadButton::Cross) == Result::None); // current maker and its second model
        CHECK(pages.car() == 2 && pages.paint() == 1);
        frame(PadButton::Up);
        CHECK(pages.car() == 1 && pages.paint() == 0);
        CHECK(frame(PadButton::Triangle) == Result::None); // models -> makers
        CHECK(pages.car() == 2 && pages.paint() == 1);
        frame(PadButton::Left);
        CHECK(frame(PadButton::Cross) == Result::None);
        CHECK(pages.car() == 0 && pages.paint() == 0);
        frame(PadButton::Down); // only one model, so the list steps through finishes
        CHECK(pages.paint() == 1);
        CHECK(frame(PadButton::Start) == Result::None); // no second paint dialog
        CHECK(frame(PadButton::Cross) == Result::Chosen);
        open(0);
        CHECK(tap(48, 118) == Result::None); // first maker under the pinned choice
        CHECK(pages.paint() == 1);
        CHECK(tap(70, 106) == Result::None && pages.paint() == 0);
        CHECK(tap(32, 24) == Result::None && pages.paint() == 1); // restore the committed paint
        CHECK(tap(32, 24) == Result::Cancelled);
        open(0);
        frame(PadButton::Cross);
        CHECK(tap(70, 106) == Result::None);
        CHECK(tap(70, 106) == Result::Chosen && pages.paint() == 0);
        // A rule change while browsing can remove the model. Never confirm
        // the stale selection, even if the single-model paint list was open.
        bool allow = true;
        pages.open(side, cars, 0, 1, {}, [&](int) { return allow; }, CarPages::Entry::Makers);
        frame(PadButton::Cross);
        allow = false;
        pages.refresh();
        CHECK(frame(PadButton::Cross) == Result::None);
        CHECK(frame(PadButton::Triangle) == Result::Cancelled);
    }
}

TEST(creator_picker_filter_sort_and_paint) {
    struct Side : TestPictures {
        int reads = 0;
        PickerStats stock(const PickerCar& car) override {
            ++reads;
            PickerStats s;
            s.category("Country", car.label == "D" ? "USA" : "Japan");
            s.category("Drive", car.label == "B" ? "FR" : "4WD");
            s.unit = "HP";
            s.power = car.label == "A" ? 90 : car.label == "E" ? 0 : 250;
            s.weight = car.label == "A" ? 1200 : 900;
            return s;
        }
    } side;
    const SoftwareCanvas canvas(800, 360);
    side.r = canvas.renderer;
    CHECK(side.r != nullptr);
    if (!side.r) return;
    Ui ui(side.r);
    ui.landscape_layout(800, 360, 800, 360, {0, 0, 800, 360}, MenuDevice::Controller, 1);
    const std::vector<PickerCar> cars{picker_car("A", "One"), picker_car("B", "One"), picker_car("C", "Two"),
                                      picker_car("D", "Three"), picker_car("E", "Two")};
    using Result = CarPages::Result;
    using B = PadButton;
    PickerFilter filter;
    CarPages pages({"Opponent", false, true, &filter});
    const auto press = [&](B button) {
        side.press(button);
        const auto result = pages.update();
        pages.render(ui);
        return result;
    };
    pages.open(side, cars, 1, 1, {});
    pages.render(ui);
    // Japan AND 4WD, highest power first. Cancel a nested choice first.
    press(B::Square);
    press(B::Cross);
    press(B::Triangle);
    press(B::Cross);
    press(B::Down);
    press(B::Cross);
    press(B::Down);
    press(B::Cross);
    press(B::Down);
    press(B::Cross);
    press(B::Down);
    press(B::Cross);
    for (int i = 0; i < 3; ++i) press(B::Down);
    press(B::Cross);
    CHECK(!filter.active());
    press(B::Down);
    CHECK(press(B::Cross) == Result::None);
    CHECK(filter.selected.size() == 2 && filter.order == PickerFilter::Order::Power && filter.descending);
    CHECK(pages.car() == 2 && pages.paint() == 0);
    press(B::Right);
    CHECK(press(B::Cross) == Result::Chosen && pages.car() == 2 && pages.paint() == 1);
    press(B::Down);
    CHECK(pages.car() == 0);
    press(B::Down);
    CHECK(pages.car() == 4); // unpublished power sorts last
    press(B::Down);
    CHECK(pages.car() == 4 && side.reads == 5);
    press(B::Triangle);
    CHECK(pages.car() == 1 && pages.paint() == 1);
    CHECK(press(B::Triangle) == Result::Cancelled);

    // Another slot reuses the filters. A new sort keeps the preview and paint.
    pages.open(side, cars, 2, 1, {});
    press(B::Square);
    press(B::Down);
    press(B::Down);
    press(B::Cross);
    press(B::Up);
    press(B::Cross);
    press(B::Down);
    press(B::Cross);
    CHECK(!filter.descending && pages.car() == 2 && pages.paint() == 1);
    press(B::Up);
    CHECK(pages.car() == 0);
    press(B::Down);
    press(B::Down);
    CHECK(pages.car() == 4);

    // An empty intersection cannot confirm the pinned car. Reset restores all.
    filter.selected = {{"Country", "USA"}, {"Drive", "FR"}};
    pages.open(side, cars, 1, 1, {});
    CHECK(press(B::Cross) == Result::None);
    press(B::Square);
    for (int i = 0; i < 4; ++i) press(B::Down);
    press(B::Cross);
    press(B::Triangle);
    CHECK(filter.active());
    press(B::Square);
    for (int i = 0; i < 4; ++i) press(B::Down);
    press(B::Cross);
    press(B::Cross);
    CHECK(!filter.active() && pages.car() == 1 && pages.paint() == 1);
    CHECK(press(B::Cross) == Result::Chosen);
}

TEST(makers_first_catalog_and_empty_slots) {
    TestPictures side;
    const SoftwareCanvas canvas(800, 360);
    side.r = canvas.renderer;
    CHECK(side.r != nullptr);
    if (!side.r) return;
    {
        using Result = CarPages::Result;
        Ui ui(side.r);
        const std::vector<PickerCar> cars{picker_car("alpha", "A"), picker_car("beta", "B"), picker_car("gamma", "B")};
        for (const auto device : {MenuDevice::Keyboard, MenuDevice::Controller, MenuDevice::Touch}) {
            ui.landscape_layout(800, 360, 800, 360, {0, 0, 800, 360}, device, 1);
            for (bool bikes : {false, true}) {
                CarPages pages({bikes ? "Your bike" : "Your car", bikes, true});
                const auto press = [&](PadButton button) {
                    side.press(button);
                    const Result result = pages.update();
                    pages.render(ui);
                    return result;
                };
                // Even a one-model maker has an index. Down selects a paint,
                // and Back restores the original before canceling the picker.
                pages.open(side, cars, 0, 1, {});
                pages.render(ui);
                CHECK(press(PadButton::Triangle) == Result::Cancelled);
                pages.open(side, cars, 0, 1, {});
                CHECK(press(PadButton::Cross) == Result::None && pages.paint() == 1);
                CHECK(press(PadButton::Up) == Result::None && pages.paint() == 0);
                CHECK(press(PadButton::Triangle) == Result::None && pages.paint() == 1);
                CHECK(press(PadButton::Triangle) == Result::Cancelled);

                // The aggregate list must not steal the current maker or the
                // current model. Re-entering it restores the saved finish.
                pages.open(side, cars, 2, 1, {});
                CHECK(press(PadButton::Cross) == Result::None && pages.car() == 2 && pages.paint() == 1);
                CHECK(press(PadButton::Up) == Result::None && pages.car() == 1);
                CHECK(press(PadButton::Up) == Result::None && pages.car() == 1);
                CHECK(press(PadButton::Triangle) == Result::None && pages.car() == 2);
                CHECK(press(PadButton::Cross) == Result::None && pages.car() == 2 && pages.paint() == 1);
                CHECK(press(PadButton::Left) == Result::None && pages.paint() == 0);
                CHECK(press(PadButton::Cross) == Result::Chosen && pages.car() == 2 && pages.paint() == 0);

                // An empty slot has no current vehicle to display. All makers
                // is the first row and includes cars from both manufacturers.
                side.cars_drawn = 0;
                pages.open(side, cars, -1, 0, {});
                pages.render(ui);
                CHECK(side.cars_drawn == 0);
                CHECK(press(PadButton::Cross) == Result::None && pages.car() == 0);
                CHECK(press(PadButton::Down) == Result::None && pages.car() == 1);
                CHECK(press(PadButton::Triangle) == Result::None);
                CHECK(press(PadButton::Right) == Result::None);
                CHECK(press(PadButton::Cross) == Result::None && pages.car() == 0);
                CHECK(press(PadButton::Down) == Result::None && pages.paint() == 1);
                CHECK(press(PadButton::Cross) == Result::Chosen && pages.car() == 0);

                // A restriction can leave a catalog with no entries.
                const std::vector<PickerCar> empty;
                pages.open(side, empty, -1, 0, {});
                CHECK(press(PadButton::Cross) == Result::None);
                CHECK(press(PadButton::Triangle) == Result::Cancelled);
            }
        }
    }
}

// A maker's key: one for the ways the database spells it, one each for names in other letters.
TEST(lobby_maker_keys) {
    CHECK(gt3r::maker_key("ASTON MARTIN ") == "astonmartin" && gt3r::maker_key("aston_martin") == "astonmartin");
    const std::string toyota = "\xE3\x83\x88\xE3\x83\xA8\xE3\x82\xBF", nissan = "\xE6\x97\xA5\xE7\x94\xA3";
    CHECK(gt3r::maker_key(toyota) == toyota && gt3r::maker_key(nissan) == nissan);
    CHECK(gt3r::maker_key("RE" + nissan) == "re" + nissan);
}

TEST(lobby_car_and_course_pages) {
    TestPictures side;
    const SoftwareCanvas canvas(Ui::kWidth, Ui::kHeight);
    side.r = canvas.renderer;
    CHECK(side.r != nullptr);
    if (!side.r) return;
    const std::vector<PickerCar> cars = {picker_car("mine", "ONE", 0), picker_car("a1", "ONE"), picker_car("a2", "ONE"), picker_car("b1", "TWO")};
    CarPages pages;
    const auto frame = [&](std::optional<PadButton> b = std::nullopt) {
        side.press(b);
        const CarPages::Result r = pages.update();
        Ui ui(side.r);
        pages.render(ui);
        return r;
    };
    // Quick race opens on the maker of the current car. Confirming once
    // only opens its list. A garage car is in the garage alone.
    pages.open(side, cars, 1, 0, {});
    CHECK(frame() == CarPages::Result::None && side.cars_drawn == 1);
    CHECK(frame(PadButton::Cross) == CarPages::Result::None && pages.car() == 1);
    frame(PadButton::Down);
    CHECK(pages.car() == 2 && pages.paint() == 0);
    frame(PadButton::Right);
    CHECK(pages.paint() == 1);
    // Select makes the car a favorite and takes it away again; a garage car is none.
    frame(PadButton::Select);
    CHECK(side.favorites == std::vector<std::string>{"a2"});
    frame(PadButton::Select);
    CHECK(side.favorites.empty());
    CHECK(frame(PadButton::Cross) == CarPages::Result::Chosen);
    pages.open(side, cars, 0, 0, {});
    CHECK(frame(PadButton::Cross) == CarPages::Result::None && pages.car() == 0);
    frame(PadButton::Select);
    CHECK(side.favorites.empty());
    // The rules: the cars not allowed are not on the page.
    pages.open(side, cars, 1, 0, {}, [](int i) { return i != 2; });
    frame(PadButton::Down);
    CHECK(pages.car() == 1);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::Cancelled);

    // A filter that still includes the active car keeps its paint and
    // goes straight to the matching cars. Enter only accepts the filter.
    const auto type = [](auto& picker, const char* value) {
        SDL_Event e{};
        e.type = SDL_EVENT_TEXT_INPUT;
        e.text.text = value;
        picker.event(e);
        e = {};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.key = SDLK_RETURN;
        picker.event(e);
    };
    pages.open(side, cars, 2, 1, {});
    frame(PadButton::L2);
    type(pages, "a2");
    CHECK(frame(PadButton::Cross) == CarPages::Result::None);
    CHECK(pages.car() == 2 && pages.paint() == 1);
    CHECK(frame(PadButton::Cross) == CarPages::Result::Chosen);
    CHECK(frame(PadButton::Circle) == CarPages::Result::None);
    CHECK(frame(PadButton::Cross) == CarPages::Result::None); // from the maker index
    CHECK(pages.car() == 2 && pages.paint() == 1);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::None); // models -> makers
    CHECK(frame(PadButton::Triangle) == CarPages::Result::Cancelled); // makers -> caller

    // Matching several models at one maker keeps the currently equipped one.
    pages.open(side, cars, 2, 1, {});
    frame(PadButton::L2);
    type(pages, "a");
    CHECK(frame(PadButton::Cross) == CarPages::Result::None);
    CHECK(pages.car() == 2 && pages.paint() == 1);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::None);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::Cancelled);

    // A search from a model has the same parent as a search from Makers.
    pages.open(side, cars, 2, 1, {});
    CHECK(frame(PadButton::Cross) == CarPages::Result::None);
    frame(PadButton::L2);
    type(pages, "a2");
    CHECK(frame(PadButton::Cross) == CarPages::Result::None);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::None);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::Cancelled);

    // Standalone catalogs keep an all-makers index. The entry car
    // opens at its maker. Fixed-color requests cannot alter the paint.
    const std::vector<PickerCar> catalog = {picker_car("Alpha", "ONE"), picker_car("Beta", "TWO")};
    CarPages model_only({"Opponent", false, false});
    model_only.open(side, catalog, 0, 0, {});
    const auto browse = [&](PadButton b) {
        side.press(b);
        return model_only.update();
    };
    CHECK(browse(PadButton::Cross) == CarPages::Result::None);
    browse(PadButton::Right);
    browse(PadButton::Start);
    browse(PadButton::Down);
    CHECK(model_only.car() == 0 && model_only.paint() == 0);
    CHECK(browse(PadButton::Circle) == CarPages::Result::None);
    browse(PadButton::Left);
    CHECK(browse(PadButton::Cross) == CarPages::Result::None);
    browse(PadButton::Down);
    CHECK(model_only.car() == 1); // All makers includes both models
    CHECK(browse(PadButton::Cross) == CarPages::Result::Chosen);
    browse(PadButton::L2);
    type(model_only, "alph");
    CHECK(browse(PadButton::Cross) == CarPages::Result::None);
    CHECK(browse(PadButton::Cross) == CarPages::Result::Chosen && model_only.car() == 0);

    // A maker's name is its game's, letters beyond ASCII too; a control character or half a letter is left out.
    const std::vector<PickerCar> named = {picker_car("c1", "Citro\xC3\xABn"), picker_car("d1", "Two\x01\xC3")};
    side.makers.clear();
    pages.open(side, named, 0, 0, {});
    frame();
    CHECK(side.makers == (std::vector<std::string>{"Citro\xC3\xABn", "Two"}));

    // From the maker index, one Down on the class list goes to the next
    // populated class, even on a wide screen and without badge textures.
    std::vector<PickerCar> classes = {picker_car("a", "One"), picker_car("b", "Two"), picker_car("c", "Three")};
    classes[0].arcade_class = 1;
    classes[1].arcade_class = 3;
    classes[2].arcade_class = 4;
    pages.open(side, classes, 0, 0, {});
    frame();
    frame(PadButton::R1);
    CHECK(side.badges == (std::vector<int>{1, 3, 4}));
    frame(PadButton::Down);
    CHECK(frame(PadButton::Cross) == CarPages::Result::None && pages.car() == 1);
    CHECK(frame(PadButton::Cross) == CarPages::Result::Chosen);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::None && pages.by_class());
    CHECK(frame(PadButton::L1) == CarPages::Result::None && !pages.by_class());
    CHECK(frame(PadButton::Triangle) == CarPages::Result::Cancelled);

    const std::vector<PickerCourse> courses = {{"one", "Course One"}, {"two", "Course Two"}};
    CoursePages course;
    course.open(side, courses, 0, [](const std::string&) { return 1234u; });
    side.press(PadButton::Right);
    CHECK(course.update() == CoursePages::Result::None && course.course() == 1);
    {
        Ui ui(side.r);
        course.render(ui);
    }
    side.press(PadButton::Cross);
    CHECK(course.update() == CoursePages::Result::Chosen);
    const auto step = [&](PadButton button) {
        side.press(button);
        return course.update();
    };
    using R = CoursePages::Result;
    course.open(side, courses, 0, {});
    CHECK(step(PadButton::L2) == R::None);
    type(course, "two");
    CHECK(step(PadButton::Cross) == R::None && course.course() == 1);
    CHECK(step(PadButton::Cross) == R::Chosen && course.course() == 1);
    CHECK(step(PadButton::R2) == R::None && course.course() == 1);
    CHECK(step(PadButton::L2) == R::None);
    type(course, "missing");
    CHECK(step(PadButton::Cross) == R::None);
    CHECK(step(PadButton::Cross) == R::None); // no stale confirmation from an empty list
    CHECK(step(PadButton::R2) == R::None && course.course() == 1);
    CHECK(step(PadButton::Up) == R::None && course.course() == 0);
    CHECK(step(PadButton::Circle) == R::Cancelled);
}

TEST(opponent_grid_skill_names) {
    // Another game's skills: its own names and default, the rows' arrows going through them.
    TestPictures side;
    const std::vector<PickerCar> cars = {picker_car("a", "ONE"), picker_car("b", "TWO")};
    OpponentGrid grid;
    grid.attach(cars, side, [&](const std::string& l) { return l == "a" ? 0 : l == "b" ? 1 : -1; });
    grid.set_skill_names({"Beginner", "Professional", "Extreme"}, 1);
    grid.set_min(0);
    grid.fill({"a", "b"}, 0, 0);
    CHECK(grid.skills() == 3 && grid.skill_text(2) == "Extreme" && grid.shown() == 0);
    grid.set_limit(5);
    grid.action(OpponentGrid::kCountRow, 1, false);
    grid.action(OpponentGrid::kCountRow, 1, false);
    CHECK(grid.shown() == 2 && grid.car(0).car == 0 && grid.car(1).car == 1 && grid.car(0).skill == 1);
    for (int want : {2, 0, 1, 2}) { // (round the three names)
        grid.action(OpponentGrid::kSkillRow, 1, false);
        CHECK(grid.car(0).skill == want && grid.car(1).skill == want);
    }
    IniDocument cfg;
    grid.write(cfg, "cpu");
    OpponentGrid again;
    again.attach(cars, side, [&](const std::string& l) { return l == "a" ? 0 : l == "b" ? 1 : -1; });
    again.set_skill_names({"Beginner", "Professional", "Extreme"}, 1);
    again.read(cfg, "cpu");
    CHECK(again.count() == 2 && again.car(1).label == "b" && again.car(1).skill == 2);
}

// The choices' two boxes: the kinds a car has (Default first), a kind's sets, a stage not among them read as Default, none on
// a dirt course; and a custom race's lineup keeping each car's choice in config.ini with "Tires for all" giving each car the
// choice where it has it.
TEST(quick_race_tire_choices) {
    namespace tc = tire_choice;
    const std::vector<int> ch = tc::choices({0, 2, 5, 8, 9, 10, 11, 12}, false);
    CHECK((ch == std::vector<int>{0, 2, 5, 8, 9, 10, 11}));
    CHECK(tc::choices({0, 9, 12}, true).empty());
    CHECK(tc::valid(1, ch) == -1 && tc::valid(9, ch) == 9);
    // Left / right: Default, Stock, Racing (on its first set), Simulation, Arcade, back to Default.
    std::vector<int> seen;
    for (int t = -1, k = 0; k < 6; ++k) seen.push_back(t = tc::step_kind(t, 1, ch));
    CHECK((seen == std::vector<int>{0, 2, 9, 10, -1, 0}));
    CHECK(tc::step_kind(-1, -1, ch) == 10);
    CHECK((tc::kinds(ch) == std::vector<int>{-1, 0, 2, 9, 10}));
    CHECK((tc::sets(5, ch) == std::vector<int>{2, 5, 8}));
    CHECK((tc::sets(11, ch) == std::vector<int>{10, 11}));
    // L1 / R1: the compound or the arcade set; nothing for a kind of one set.
    CHECK(tc::step_set(2, 1, ch) == 5 && tc::step_set(8, 1, ch) == 2 && tc::step_set(2, -1, ch) == 8);
    CHECK(tc::step_set(10, 1, ch) == 11 && tc::step_set(9, 1, ch) == 9);
    CHECK(tc::text(-1) == "Default" && tc::text(7) == "Racing Soft" && tc::text(11) == "Arcade Drift" && tc::text(9) == "Simulation");

    // The lineup: a Tires row under every car; car "a" has Simulation and the arcade sets, "b" Stock alone.
    TestPictures side;
    const std::vector<PickerCar> cars = {picker_car("a", "ONE"), picker_car("b", "TWO")};
    auto find = [](const std::string& l) { return l == "a" ? 0 : l == "b" ? 1 : -1; };
    auto stages = [](const std::string& l) { return l == "a" ? std::vector<int>{0, 9, 10, 11, 12} : std::vector<int>{0}; };
    OpponentGrid grid;
    grid.attach(cars, side, find);
    grid.set_tires(stages);
    grid.fill({"a", "b"}, 0, 2);
    grid.set_player(0, 0);
    grid.set_player_place(0);
    CHECK(grid.shown() == 2 && grid.rows() == OpponentGrid::kLineup + 6);
    CHECK(grid.who(OpponentGrid::kLineup) == OpponentGrid::kPlayer && grid.tire_row(OpponentGrid::kLineup + 1));
    CHECK(grid.who(OpponentGrid::kLineup + 3) == 0 && grid.tire_row(OpponentGrid::kLineup + 3));
    CHECK(grid.who_at(0) == OpponentGrid::kPlayer && grid.who_at(1) == 0 && grid.who_at(2) == 1);
    // Opponent 0 (car a): right twice, Stock then Simulation; R1 does nothing on a kind of one set. The others untouched.
    grid.action(OpponentGrid::kLineup + 3, 1, false);
    grid.action(OpponentGrid::kLineup + 3, 1, false);
    grid.action(OpponentGrid::kLineup + 3, 10, false);
    CHECK(grid.race_tires(0) == 9 && grid.race_tires(1) == -1 && grid.race_tires(OpponentGrid::kPlayer) == -1);
    CHECK(!grid.all_tires());
    // A shoulder button on Mixed must not reset the grid. Skip unavailable kinds, and keep cycling
    // past Simulation even though car b lacks it. The player can also be the one without that set.
    grid.step_all_tires(10);
    CHECK(grid.race_tires(0) == 9 && !grid.all_tires());
    grid.step_all_tires(1);
    CHECK(grid.all_tires() == 0);
    grid.step_all_tires(1);
    CHECK(grid.all_tires() == 9 && grid.race_tires(1) == -1);
    grid.set_player(1, 0);
    CHECK(grid.all_tires() == 9);
    grid.step_all_tires(1);
    CHECK(grid.all_tires() == 10 && grid.race_tires(OpponentGrid::kPlayer) == -1);
    grid.set_player(0, 0);
    grid.set_all_tires(10);
    grid.step_all_tires(10);
    CHECK(grid.all_tires() == 11);
    CHECK(grid.race_tires(OpponentGrid::kPlayer) == 11 && grid.race_tires(0) == 11 && grid.race_tires(1) == -1);
    // A dirt course: every car on the course's tires, nothing to choose; the choices come back on tarmac.
    grid.set_dirt(true);
    CHECK(grid.race_tires(0) == -1 && grid.tire_choices("a").empty());
    grid.set_dirt(false);
    CHECK(grid.race_tires(0) == 11);
    // Kept in the race's section: each opponent's choice after its skill, the player's as `tires`.
    IniDocument cfg;
    grid.write(cfg, "quickrace_custom");
    CHECK(cfg.get("quickrace_custom", "opponent1").value_or("") == "a:0:1:11");
    CHECK(cfg.get("quickrace_custom", "opponent2").value_or("") == "b:1:1");
    CHECK(cfg.get("quickrace_custom", "tires").value_or("") == "11");
    OpponentGrid again;
    again.attach(cars, side, find);
    again.set_tires(stages);
    again.read(cfg, "quickrace_custom");
    again.set_player(0, 0);
    CHECK(again.race_tires(OpponentGrid::kPlayer) == 11 && again.race_tires(0) == 11 && again.race_tires(1) == -1);
    CHECK(OpponentGrid::parse("a:2:3").tires == -1 && OpponentGrid::parse("a:2:3:9").tires == 9);
    // Direct selection follows the displayed order, without modifying the driver's skill.
    grid.set_order({1, 0});
    const int tires = OpponentGrid::kLineup + 5;
    CHECK(grid.who(tires) == 0 && grid.who_at(2) == 0);
    grid.set_car_tires(grid.who(tires), 10);
    grid.choose(tires, 3);
    CHECK(grid.race_tires(0) == 10 && grid.car(0).skill == 1 && grid.race_tires(1) == -1);
    grid.set_dirt(true);
    grid.set_car_tires(0, 9);
    grid.set_dirt(false);
    CHECK(grid.race_tires(0) == 10);
    // Without set_tires (the online lobby's CPU cars) the lineup has no Tires rows.
    OpponentGrid plain;
    plain.attach(cars, side, find);
    plain.fill({"a", "b"}, 0, 2);
    CHECK(plain.rows() == OpponentGrid::kLineup + 3 && !plain.tire_row(OpponentGrid::kLineup + 1));
}

TEST(quick_race_tire_fields) {
    const SoftwareCanvas canvas(800, 360);
    SDL_Renderer* renderer = canvas.renderer;
    CHECK(renderer != nullptr);
    if (renderer) {
        Ui ui(renderer);
        for (auto device : {MenuDevice::Touch, MenuDevice::Controller, MenuDevice::Keyboard}) {
            ui.landscape_layout(800, 360, 800, 360, {0, 0, 800, 360}, device, 1);
            const UiRect box{10, 60, 320, ui.row_height()};
            MenuScroll scroll;
            scroll.layout(box, box.h, box.h);
            MenuFields fields;
            auto tap = [&](float x) { return fields.input({MenuAction::Kind::Click, x, 75}, scroll); };
            for (int stage : {4, 11, 9, -1}) {
                fields.places = {tire_choice::draw(ui, box, 7, true, false, "Tires", stage, true, false)};
                CHECK(tap(100).kind == MenuFields::Kind::Activate);
                const auto right = tap(310);
                CHECK(right.row == 7);
                CHECK(right.kind == (stage == 4 || stage == 11 ? MenuFields::Kind::Options : MenuFields::Kind::Activate));
            }
        }
    }
}

// The race's list of players keeps ours in sight however many cars race, and a name is placed over its car.
TEST(online_race_list_and_names) {
    CHECK(gt3r::online_list_first(6, 5, 12) == 0);
    CHECK(gt3r::online_list_first(32, 0, 12) == 0);
    CHECK(gt3r::online_list_first(32, 16, 12) == 10);
    CHECK(gt3r::online_list_first(32, 31, 12) == 20);
    const render::Mat4 proj = render::perspective(1.0f, 16.0f / 9, 0.1f, 1000);
    const SDL_FRect rect{0, 0, 640, 360};
    const gt3r::OnlineRaceLabel ahead = gt3r::online_race_label(3, {0, 0, -20}, render::Mat4::identity(), proj, rect);
    CHECK(ahead.seen && ahead.car == 3);
    CHECK(std::fabs(ahead.x - 320) < 0.01f);
    CHECK(std::fabs(ahead.y - 180) < 0.01f);
    CHECK(std::fabs(ahead.distance - 20) < 0.01f);
    const gt3r::OnlineRaceLabel right = gt3r::online_race_label(0, {4, 2, -20}, render::Mat4::identity(), proj, rect);
    CHECK(right.seen && right.x > 320 && right.y < 180);
    CHECK(!gt3r::online_race_label(0, {0, 0, 20}, render::Mat4::identity(), proj, rect).seen);   // behind
    CHECK(!gt3r::online_race_label(0, {60, 0, -20}, render::Mat4::identity(), proj, rect).seen); // beside the picture
}
