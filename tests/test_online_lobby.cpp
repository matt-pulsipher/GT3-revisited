// The online lobby without a game (app/online_lobby.h): a side of its own, built with the engine and the UI alone.

#include "test_framework.h"

#include "app/online_lobby.h"
#include "base/config.h"

#include <SDL3/SDL_render.h>
#include <SDL3/SDL_surface.h>

using namespace gt3r;

namespace {

class TestSide : public OnlineLobby {
public:
    IniDocument cfg;
    int saves = 0, start_actions = 0;

    TestSide() {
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
    request_launch_session({LaunchSession::Kind::Join, "abcd-efgh"});
    CHECK(launch_session_requested());
    TestSide side;
    MenuInput m;
    side.lobby_update(m);
    CHECK(!launch_session_requested());
    CHECK(side.code() == "abcd-efgh");
    CHECK(!net::online().active() || !net::online().is_host());
    net::online().close();
}
