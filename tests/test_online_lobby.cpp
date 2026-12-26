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
#include "net/session.h"

#include <algorithm>
#include <cmath>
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
    bool two_lines = false; // the grid's rows
    int extras = 0;         // its rows after the players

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
    bool roster_two_lines() const override { return two_lines; }
    int roster_extra_count() const override { return extras; }
    std::vector<RosterExtra> roster_extras(int first, int end) override {
        std::vector<RosterExtra> out;
        for (int k = first; k < std::min(end, extras); ++k) {
            RosterExtra e;
            e.name = "CPU " + std::to_string(k + 1), e.car = "Car", e.figures = "280 PS   1270 kg";
            out.push_back(std::move(e));
        }
        return out;
    }
    std::optional<Lan> lan() const override { return network; }
    std::optional<std::string> take_discord_join() override { return std::exchange(discord_join, std::nullopt); }

public:
    using OnlineLobby::Lan;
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
    // A new question while one is open replaces it. No input goes through to the lobby.
    select("bravo");
    CHECK(until([&] { return guest.course() == "bravo"; }));
    CHECK(!guest.download(first));
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    CHECK(renderer);
    if (renderer) {
        Ui ui(renderer);
        side.lobby_render(ui);
        CHECK(side.lobby_clickable(230, 202) && side.lobby_clickable(410, 202));
        CHECK(!side.lobby_clickable(100, 56));
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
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

TEST(online_lobby_two_line_grid) {
    // With two lines a player, four players fit the grid (else eight); with more, its scroll row is there.
    net::online().close();
    TestSide side;
    MenuInput m;
    request_launch_session({LaunchSession::Kind::Host});
    lobby_frame(side, m);
    if (!net::online().active()) SKIP("no UDP sockets here");
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    CHECK(renderer != nullptr);
    if (renderer) {
        const auto scrolls = [&](bool two_lines, int extras) {
            side.two_lines = two_lines, side.extras = extras;
            Ui ui(renderer);
            side.lobby_render(ui);
            return side.lobby_clickable(250, 178);
        };
        CHECK(!scrolls(false, 7) && scrolls(false, 8));
        CHECK(!scrolls(true, 3) && scrolls(true, 4));
        SDL_DestroyRenderer(renderer);
    }
    if (surface) SDL_DestroySurface(surface);
    net::online().close();
}

TEST(online_lobby_lan) {
    // A lobby of the local network is a row of the start page after the relay server; Cross joins it by its address.
    net::online().close();
    net::DiscoveryWire wire;
    wire.port = 47660; // (the test's own ports: a game running on this machine is not heard)
    net::Discovery host(wire), other(wire);
    if (!host.host(true) || !other.host(true)) SKIP("no free discovery port");
    net::Discovery::Answer ours, foreign;
    ours.port = 47699, ours.name = "Friend", ours.disc = "disc-a", ours.players = 2, ours.limit = 12;
    foreign.port = 47698, foreign.name = "Stranger", foreign.disc = "disc-b";

    TestSide side;
    side.network = TestSide::Lan{wire, "disc-a", 12, true};
    MenuInput m;
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    CHECK(renderer != nullptr);
    if (!renderer) return;
    const auto rows_to = [&](int row) { // the start page is that long: its last row is Back
        Ui ui(renderer);
        side.lobby_render(ui);
        return side.lobby_clickable(100, 46 + float(row) * 24 + 10) && !side.lobby_clickable(100, 46 + float(row + 1) * 24 + 10);
    };
    lobby_frame(side, m);
    CHECK(rows_to(8));
    for (int k = 0; k < 7; ++k) lobby_frame(side, m, PadButton::Down); // the side's second row
    bool listed = false;
    for (int t = 0; t < 2000 && !listed; t += 5) {
        host.poll(ours), other.poll(foreign);
        lobby_frame(side, m);
        listed = rows_to(9); // the other disc's is not listed
        SDL_Delay(5);
    }
    CHECK(listed);
    // The cursor stayed on the side's second row.
    const int before = side.start_actions;
    lobby_frame(side, m, PadButton::Cross);
    CHECK(side.start_actions == before + 1);
    lobby_frame(side, m, PadButton::Up), lobby_frame(side, m, PadButton::Up);
    lobby_frame(side, m, PadButton::Cross);
    net::Session& ns = net::online();
    CHECK(side.start_actions == before + 1); // (the lobby's row, not the side's)
    CHECK(ns.active() && !ns.is_host() && !ns.via_server() && side.page() == OnlineLobby::kPageLobby);
    net::online().close();
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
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
    bool draw_car(const SDL_FRect&, const PickerCar&, int) override { return ++cars_drawn, false; }
    std::vector<std::pair<std::string, std::string>> specs(const PickerCar&) override { return {{"Power", "100 HP"}, {"Weight", ""}}; }
    std::vector<std::string> favorites; // the player's favorite cars
    bool favorite(const PickerCar& c) override { return std::find(favorites.begin(), favorites.end(), c.label) != favorites.end(); }
    bool can_change_favorites() const override { return true; }
    void set_favorite(const PickerCar& c, bool on) override {
        if (on) favorites.push_back(c.label);
        else favorites.erase(std::find(favorites.begin(), favorites.end(), c.label));
    }
    std::vector<std::string> makers; // those whose logo the pages asked for
    bool maker_logo(const std::string& m, const SDL_FRect&, float) override { return makers.push_back(m), false; }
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

// A maker's key: one for the ways the database spells it, one each for names in other letters.
TEST(lobby_maker_keys) {
    CHECK(gt3r::maker_key("ASTON MARTIN ") == "astonmartin" && gt3r::maker_key("aston_martin") == "astonmartin");
    const std::string toyota = "\xE3\x83\x88\xE3\x83\xA8\xE3\x82\xBF", nissan = "\xE6\x97\xA5\xE7\x94\xA3";
    CHECK(gt3r::maker_key(toyota) == toyota && gt3r::maker_key(nissan) == nissan);
    CHECK(gt3r::maker_key("RE" + nissan) == "re" + nissan);
}

TEST(lobby_car_and_course_pages) {
    SDL_Surface* surface = SDL_CreateSurface(Ui::kWidth, Ui::kHeight, SDL_PIXELFORMAT_RGBA32);
    TestPictures side;
    side.r = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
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
    // Opened on a car: Right goes along its maker's, Down to its next paint, Cross chooses; a garage car is in the garage alone.
    pages.open(side, cars, 1, 0, {});
    CHECK(frame() == CarPages::Result::None && side.cars_drawn == 1);
    frame(PadButton::Right);
    CHECK(pages.car() == 2);
    frame(PadButton::Down);
    CHECK(pages.paint() == 1);
    // Select makes the car a favorite and takes it away again; a garage car is none.
    frame(PadButton::Select);
    CHECK(side.favorites == std::vector<std::string>{"a2"});
    frame(PadButton::Select);
    CHECK(side.favorites.empty());
    CHECK(frame(PadButton::Cross) == CarPages::Result::Chosen);
    pages.open(side, cars, 0, 0, {});
    frame(PadButton::Select);
    CHECK(side.favorites.empty());
    // The rules: the cars not allowed are not on the page.
    pages.open(side, cars, 1, 0, {}, [](int i) { return i != 2; });
    frame(PadButton::Right);
    CHECK(pages.car() == 1);
    CHECK(frame(PadButton::Triangle) == CarPages::Result::Cancelled);

    // A maker's name is its game's, letters beyond ASCII too; a control character or half a letter is left out.
    const std::vector<PickerCar> named = {picker_car("c1", "Citro\xC3\xABn"), picker_car("d1", "Two\x01\xC3")};
    pages.open(side, named, 0, 0, {});
    pages.show_groups();
    side.makers.clear();
    frame();
    CHECK(side.makers == (std::vector<std::string>{"Citro\xC3\xABn", "Two"}));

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
    SDL_DestroyRenderer(side.r);
    SDL_DestroySurface(surface);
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
    for (int k = 0; k < 4; ++k) grid.action(OpponentGrid::kSkillRow, 1, false);
    CHECK(grid.car(0).skill >= 0 && grid.car(0).skill < 3 && grid.car(0).skill == grid.car(1).skill);
    IniDocument cfg;
    grid.write(cfg, "cpu");
    OpponentGrid again;
    again.attach(cars, side, [&](const std::string& l) { return l == "a" ? 0 : l == "b" ? 1 : -1; });
    again.set_skill_names({"Beginner", "Professional", "Extreme"}, 1);
    again.read(cfg, "cpu");
    CHECK(again.count() == 2 && again.car(1).label == "b" && again.car(1).skill == grid.car(1).skill);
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
    // Without set_tires (the online lobby's CPU cars) the lineup has no Tires rows.
    OpponentGrid plain;
    plain.attach(cars, side, find);
    plain.fill({"a", "b"}, 0, 2);
    CHECK(plain.rows() == OpponentGrid::kLineup + 3 && !plain.tire_row(OpponentGrid::kLineup + 1));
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
