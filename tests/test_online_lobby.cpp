// The online lobby without a game (app/online_lobby.h): a side of its own, built with the engine and the UI alone.

#include "test_framework.h"

#include "app/online_lobby.h"
#include "base/config.h"
#include "net/rendezvous.h"
#include "net/session.h"

#include <utility>

#include <SDL3/SDL_render.h>
#include <SDL3/SDL_surface.h>

using namespace gt3r;

namespace {

class TestSide : public OnlineLobby {
public:
    IniDocument cfg;
    int saves = 0, start_actions = 0;
    // Discord's side: a Join's secret, taken once.
    std::optional<std::string> discord_join;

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
    std::optional<std::string> take_discord_join() override { return std::exchange(discord_join, std::nullopt); }

public:
    using OnlineLobby::course_label;
    using OnlineLobby::remember;
    const std::string& code() const { return code_; }
};

} // namespace

TEST(online_lobby_start_page) {
    TestSide side;
    CHECK(side.page() == OnlineLobby::kPageStart);
    CHECK(side.course_label() == "two"); // the default course when none is kept
    // Drawn in memory (a software renderer on a surface).
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    CHECK(renderer != nullptr);
    if (!renderer) return;
    {
        Ui ui(renderer);
        side.lobby_render(ui);
    }
    // The rows: create, join with a code, host, join by address, name, relay server (46 + 24 per row, 10 more from the
    // name on), the side's two, then Back.
    CHECK(side.lobby_clickable(100, 46));
    CHECK(side.lobby_clickable(100, 46 + 6 * 24 + 10)); // the side's first
    CHECK(side.lobby_clickable(100, 46 + 8 * 24 + 10)); // Back
    CHECK(!side.lobby_clickable(100, 46 + 9 * 24 + 10));
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
}

TEST(online_lobby_remembers) {
    TestSide side;
    side.remember();
    CHECK(side.saves == 1);
    CHECK(side.cfg.get("online", "course").value_or("") == "two");
    CHECK(side.cfg.get("online", "laps").value_or("") == "2");
    CHECK(side.cfg.get("online", "ghost_ms").value_or("") == "150");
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

TEST(online_lobby_joins_from_discord) {
    // A Join from Discord: the session through the friend's relay server, the player's own server kept.
    net::online().close();
    TestSide side;
    MenuInput m;
    side.cfg.set("online", "server", "mine.example.org");
    side.discord_join = "ABCD2345|127.0.0.1:7650";
    lobby_frame(side, m);
    net::Session& ns = net::online();
    if (!ns.active()) SKIP("no UDP sockets here");
    CHECK(ns.session_code() == "ABCD2345" && ns.server_text() == "127.0.0.1:7650");
    CHECK(side.page() == OnlineLobby::kPageLobby);
    CHECK(side.cfg.get("online", "server").value_or("") != "127.0.0.1:7650");

    // Another session's Join while in one: asked first; Circle stays.
    side.discord_join = "EFGH2345|127.0.0.1:7650";
    lobby_frame(side, m);
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    if (renderer) {
        Ui ui(renderer);
        side.lobby_render(ui);
        CHECK(side.lobby_clickable(Ui::kWidth / 2 - 90, 116 + 86)); // the prompt's buttons, nothing behind it
        CHECK(!side.lobby_clickable(30, 60));
        SDL_DestroyRenderer(renderer);
    }
    if (surface) SDL_DestroySurface(surface);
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
        request_launch_session({LaunchSession::Kind::Join, "abcd-2345", "127.0.0.1:7651"});
        lobby_frame(fresh, m);
        CHECK(fresh.page() == OnlineLobby::kPageLobby && ns.session_code() == "ABCD2345" && ns.server_text() == "127.0.0.1:7651");
        CHECK(fresh.cfg.get("online", "server").value_or("") != "127.0.0.1:7651");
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
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    if (renderer) {
        Ui ui(renderer);
        side.lobby_render(ui);
        CHECK(side.lobby_clickable(Ui::kWidth / 2 - 90, 116 + 102)); // the prompt's buttons, nothing behind it
        CHECK(!side.lobby_clickable(100, 46));
        SDL_DestroyRenderer(renderer);
    }
    if (surface) SDL_DestroySurface(surface);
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
    CHECK(ns.active() && ns.session_code() == "ABCD2345");
    net::online().close();
}
