#include "test_framework.h"

#include "base/app_identity.h"
#include "base/config.h"
#include "base/file.h"
#include "net/session.h"
#include "overlay/overlay.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

using namespace gt3r;
namespace {
constexpr const char* hud_ini = "[extension]\napi=1\ntype=hud\n";

struct Mods {
    std::filesystem::path root = test::temp_dir("scripted_overlays");
    IniDocument config;
    Vfs fs{nullptr};
    overlay::Host host;

    void add(const std::string& id, std::string_view source, std::string_view ini = hud_ini) {
        std::filesystem::create_directories(root / id);
        auto write = [&](const char* path, std::string_view data) {
            CHECK(write_host_file((root / id / path).string(), {reinterpret_cast<const u8*>(data.data()), data.size()}));
        };
        write("mod.ini", ini);
        write("main.lua", source);
    }
    void load() {
        fs.scan_mods(root.string(), &config);
        host.reload(&fs, config);
    }
    void allow(const std::string& id) {
        const auto* e = host.find(id);
        CHECK(e && e->available());
        if (e) e->allow(config, true);
        host.reload(&fs, config);
    }
};

struct Game {
    AppIdentity saved = app_identity();
    explicit Game(const std::string& stem) { set_app_identity({"Test", "1", stem}); }
    ~Game() { set_app_identity(saved); }
};
} // namespace

TEST(overlay_manifest) {
    auto valid = [](std::string_view s) { return overlay::manifest(IniDocument::parse(s)).error.empty(); };
    CHECK(valid(hud_ini));
    CHECK(!valid("[extension]\napi=2\ntype=hud"));
    CHECK(!valid("[extension]\napi=1\ntype=physics"));
    for (auto file : {"../x.lua", "/tmp/x.lua", "x.luac", "foo\\x.lua", "a:b.lua", ".lua"})
        CHECK(!valid(std::string(hud_ini) + "script=" + file));
    const std::string slider = std::string(hud_ini) + "[settings.x]\ntype=slider\nmin=5\nmax=15\n";
    CHECK(valid(slider + "default=10\nstep=5"));
    CHECK(!valid(slider + "default=99"));
    CHECK(!valid(slider + "default=8\nstep=5"));
    CHECK(!valid(slider + "default=10\nstep=0"));
    CHECK(!valid(slider + "default=10\nstep=3"));
    CHECK(!valid(slider + "default=10x"));
    CHECK(!valid(slider + "default=10\n[settings.x]\ntype=toggle"));
    CHECK(!valid(std::string(hud_ini) + "[settings.a]\ntype=toggle\ndefault=yes"));
}

TEST(overlay_activation_settings_and_restart) {
    Mods m;
    m.add("a", R"(
        local n = 0
        function on_hud(f)
            assert(settings.show and settings.range == 15)
            n = n + 1
            draw.text(20, 30, n, "#face80")
        end)", std::string(hud_ini) + R"(
[settings.range]
type=slider
min=5
max=20
step=5
default=10
[settings.show]
type=toggle
default=off
)");
    m.config.set("mods", "a", "on"); // the ZIP installer's default
    m.load();
    CHECK(!m.host.active(overlay::Hook::Hud));
    const auto* a = m.host.find("a");
    CHECK(a && a->settings.size() == 2);
    if (!a || a->settings.size() != 2) return;
    a->set(m.config, 0, 2);
    a->set(m.config, 1, 1);
    m.allow("a");
    m.config = IniDocument::parse(m.config.serialize());
    m.load();
    overlay::Hud h;
    CHECK(m.host.active(overlay::Hook::Hud));
    auto c = m.host.draw(h);
    CHECK(c.size() == 1 && c[0].text == "1" && c[0].color == 0xface80ff);
    m.load(); // opening the Mods page retains a healthy script's state as well
    c = m.host.draw(h);
    CHECK(c.size() == 1 && c[0].text == "2");
    m.host.begin_race();
    c = m.host.draw(h);
    CHECK(c.size() == 1 && c[0].text == "1");
    m.host.reload(&m.fs, m.config, "other-disc");
    CHECK(m.host.draw(h).empty());
    m.fs.set_mod_enabled("a", false);
    m.host.reload(&m.fs, m.config);
    CHECK(m.host.draw(h).empty());
    m.add("a", "function on_hud(f) draw.circle(0,0,1) end");
    m.load();
    CHECK(m.host.find("a") && !m.host.find("a")->approved);
    CHECK(m.host.draw(h).empty());
    m.allow("a");
    CHECK(m.host.draw(h).size() == 1);
    m.host.find("a")->allow(m.config, false);
    m.load();
    CHECK(m.host.draw(h).empty());
}

TEST(overlay_frame_and_isolation) {
    Mods m;
    m.add("a", R"(
        assert(io == nil and os == nil and package == nil and require == nil and debug == nil)
        assert(load == nil and dofile == nil and loadfile == nil and collectgarbage == nil)
        assert(coroutine == nil and pcall == nil and xpcall == nil and setmetatable == nil)
        function on_hud(f)
            local other = f.opponents[1]
            assert(other.right == 3 and other.forward == -4 and other.distance == 5)
            assert(math.abs(other.relative_heading - math.pi/2) < .001)
            local x, y = hud.anchor("bottom_center", 5, -60)
            draw.sprite("vehicle", x, y, other.width, other.length, other.relative_heading, "#1245fe80")
            f.opponents[1].right = -1
            private = 42
        end)");
    m.add("b", R"(
        function on_hud(f)
            assert(private == nil and f.opponents[1].right == 3)
            draw.rect(1,2,3,4,0xffff00ff)
        end)");
    m.load();
    m.allow("a");
    m.allow("b");
    overlay::Hud h;
    h.width = 640, h.height = 360;
    h.player = {10, 2, 1, 0, 0, 1, 2, 4};
    h.opponents.push_back({6, 5, 0, 1, -1, 0, 2, 5});
    const auto c = m.host.draw(h);
    CHECK(c.size() == 2);
    if (c.size() != 2) return;
    CHECK(c[0].kind == overlay::Command::Sprite && c[0].x == 325 && c[0].y == 300 && c[0].color == 0x1245fe80);
    CHECK(c[1].kind == overlay::Command::Rect && c[1].color == 0xffff00ff);
}

TEST(overlay_limits_and_failure_recovery) {
    Mods m;
    m.add("b", "function on_hud(f) draw.circle(1,2,3) end");
    m.load();
    m.allow("b");
    for (const char* bad : {
             "not valid lua", "\x1bLua", "function on_something_else() end", "while true do end",
             "function on_hud(f) draw.rect(0,0,1,1) error('broken') end",
             "function on_hud(f) while true do end end",
             "function on_hud(f) draw.circle(0/0,0,1) end",
             "function on_hud(f) hud.anchor('top_typo') end",
             "function on_hud(f) draw.text(0,0,{},0) end",
             "function on_hud(f) for i=1,257 do draw.line(1,2,3,4) end end",
             "function on_hud(f) for i=1,103 do draw.text(1,2,'1234567890') end end",
             "function on_hud(f) local s='a' for i=1,30 do s=s..s end end"}) {
        m.add("a", bad);
        m.load();
        m.allow("a");
        auto c = m.host.draw(overlay::Hud{});
        CHECK(c.size() == 1 && c.front().kind == overlay::Command::Circle);
        const auto* a = m.host.find("a");
        CHECK(a && !a->active && !a->error.empty());
        CHECK(m.host.draw(overlay::Hud{}).size() == 1);
    }
    m.add("a", std::string(65537, ' '));
    m.load();
    CHECK(m.host.find("a") && !m.host.find("a")->available());
}

TEST(overlay_offline_callbacks_require_no_active_session) {
    Game game("gt4r");
    Mods m;
    m.add("clock", "local n=0 function on_hud(f) n=n+1 draw.text(1,2,n) end");
    m.add("chart", "function on_engine_curve(g) draw.circle(0,0,1) end",
          "[extension]\napi=1\ntype=engine_curve\n");
    m.load();
    m.allow("clock");
    m.allow("chart");
    auto& session = net::online();
    if (!session.host(0, "Host", "test", 0)) SKIP("no UDP sockets here");
    CHECK(m.host.draw(overlay::Hud{}).empty());
    CHECK(m.host.draw(overlay::Graph{}).empty());
    session.close();
    const auto c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 1 && c.front().text == "1");
    CHECK(m.host.draw(overlay::Graph{}).size() == 1);
}

TEST(overlay_host_enforces_online_hud_policy) {
    using net::HudPolicy;
    Game game("gt4r");
    Mods m;
    m.add("meter", R"(
        local n = 0
        function on_hud(f)
            n = n + 1
            assert(f.online and f.player.width == 2 and f.rpm == 5000)
            if f.opponents_available then
                assert(#f.opponents == 1 and f.opponents[1].right == 4)
                draw.text(0, 0, "radar " .. n)
            else
                assert(#f.opponents == 0 and next(f.opponents) == nil)
                draw.text(0, 0, "meter " .. n)
            end
        end)");
    m.add("unapproved", "function on_hud(f) draw.text(0,0,'no') end");
    m.add("chart", "function on_engine_curve(g) draw.circle(0,0,1) end",
          "[extension]\napi=1\ntype=engine_curve\n");
    m.load();
    m.allow("meter");
    m.allow("chart");
    auto& session = net::online();
    session.close();
    if (!session.host(0, "Host", "test", 0)) SKIP("no UDP sockets here");
    overlay::Hud frame;
    frame.online = true;
    frame.player.width = 2;
    frame.rpm = 5000;
    frame.opponents.push_back({4, 0});
    for (auto policy : {HudPolicy::Off, HudPolicy::Full, HudPolicy::Player, HudPolicy::Off}) {
        net::Settings rules;
        rules.hud_overlays = policy;
        session.set_settings(rules);
        m.host.begin_race();
        CHECK(m.host.draw(frame).empty()); // lobby
        session.load();
        CHECK(m.host.draw(frame).empty()); // loading
        session.loaded();
        session.go(1);
        CHECK(m.host.draw(overlay::Hud{}).empty()); // an offline view while connected
        CHECK(m.host.draw(overlay::Graph{}).empty());
        CHECK(m.host.active(overlay::Hook::Hud, true) == (policy != HudPolicy::Off));
        auto commands = m.host.draw(frame);
        if (policy == HudPolicy::Off) CHECK(commands.empty());
        else {
            CHECK(commands.size() == 1);
            if (!commands.empty()) CHECK(commands.front().text == (policy == HudPolicy::Full ? "radar 1" : "meter 1"));
        }
        CHECK(m.host.find("meter") && m.host.find("meter")->error.empty());
        session.lobby();
        CHECK(m.host.draw(frame).empty());
    }
    session.close();
    CHECK(m.host.draw(frame).empty()); // a lost online race never gains offline access
}

TEST(overlay_failure_survives_mod_rescan) {
    Mods m;
    m.add("broken", "function on_hud(f) error('bad widget') end");
    m.load();
    m.allow("broken");
    CHECK(m.host.draw(overlay::Hud{}).empty());
    m.load();
    const auto* e = m.host.find("broken");
    CHECK(e && e->approved && !e->active && e->error.find("bad widget") != std::string::npos);
    if (!e) return;
    e->allow(m.config, false);
    m.load();
    m.allow("broken");
    e = m.host.find("broken");
    CHECK(e && e->active && e->error.empty());
}

TEST(overlay_priorities_and_slot_limit) {
    Mods m;
    for (int i = 0; i < 9; ++i) {
        const auto id = std::to_string(i);
        m.add(id, "function on_hud(f) draw.text(1,2," + id + ") end",
              std::string(hud_ini) + "[mod]\npriority=" + std::to_string(10-i));
    }
    m.load();
    for (int i = 0; i < 9; ++i) m.allow(std::to_string(i));
    auto c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 8 && c.front().text == "7" && c.back().text == "0");
    const auto* last = m.host.find("8");
    CHECK(last && !last->active && !last->error.empty());
    m.fs.set_mod_enabled("0", false);
    m.host.reload(&m.fs, m.config);
    c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 8 && c.front().text == "8" && c.back().text == "1");
}

TEST(overlay_settings_are_separate_and_revalidated) {
    Mods m;
    const std::string ini = std::string(hud_ini) + "[settings.n]\ntype=slider\nmin=1\nmax=11\nstep=2\ndefault=3\n";
    for (const char* id : {"one", "two"})
        m.add(id, "function on_hud(f) draw.text(1,2,settings.n) end", ini);
    m.load();
    m.allow("one");
    m.allow("two");
    const auto* first = m.host.find("one");
    if (!first) { CHECK(first); return; }
    first->set(m.config, 0, 3);
    m.load();
    auto c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 2 && c[0].text == "7" && c[1].text == "3");
    // The stored 6 is no longer on a step, and the new default takes effect.
    m.config.set(m.host.find("one")->section, "value.n", "6");
    m.load();
    c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 2 && c[0].text == "3" && c[1].text == "3");
    m.host.reload(nullptr, m.config);
    CHECK(!m.host.find("one") && !m.host.active(overlay::Hook::Hud));
}

TEST(overlay_example_mods) {
    namespace fs = std::filesystem;
    const auto src = fs::path(GT3R_SOURCE_DIR) / "examples/mods";
    for (const auto* game : {"gt3r", "gt4r", "ttr"}) {
        Game app(game);
        Mods m;
        for (const auto* id : {"engine_peaks", "proximity_radar", "shift_gauge", "lap_delta"})
            fs::copy(src / id, m.root / id, fs::copy_options::recursive);
        m.load();
        for (const auto* id : {"proximity_radar", "shift_gauge", "lap_delta"}) m.allow(id);
        overlay::Hud h;
        h.width = 640, h.height = 360;
        h.player.width = 2, h.player.length = 4;
        h.opponents.assign(31, {2, 1, 0, 1, 1, 0, 2, 4});
        h.rpm = 5500, h.redline = 7000;
        h.lap = 1, h.lap_time = 0, h.progress = .97f; // a rolling start, before the line
        m.host.draw(h);
        h.time = .05, h.progress = .999f;
        m.host.draw(h);
        h.time = .1, h.progress = 0; // lap one starts without a change in the displayed lap
        auto c = m.host.draw(h);
        const std::string_view icon = std::string_view(game) == "gt4r" ? "gt4.tire_diagram_car" : "vehicle";
        CHECK(std::count_if(c.begin(), c.end(), [icon](const auto& cmd) {
            return cmd.kind == overlay::Command::Sprite && cmd.text == icon;
        }) == 32);
        CHECK(std::any_of(c.begin(), c.end(), [](const auto& cmd) {
            return cmd.kind == overlay::Command::Line && (cmd.color >> 8) == 0xff4c40;
        }));
        CHECK(std::any_of(c.begin(), c.end(), [](const auto& cmd) { return cmd.text == "5500 RPM"; }));
        h.opponents.clear();
        for (int i = 1; i < 100; ++i) {
            h.time = h.lap_time = i;
            h.progress = i * .01f;
            m.host.draw(h);
        }
        h.lap = 2, h.progress = 0, h.lap_time = 0, h.time = 100;
        m.host.draw(h);
        h.progress = .01f, h.lap_time = .75, h.time = 100.75;
        c = m.host.draw(h);
        CHECK(std::any_of(c.begin(), c.end(), [](const auto& cmd) { return cmd.text == "-0.25"; }));
        for (const auto* id : {"proximity_radar", "shift_gauge", "lap_delta"}) CHECK(m.host.find(id)->active);
        const auto* e = m.host.find("engine_peaks");
        CHECK(e && e->available() == (std::string_view(game) == "gt4r"));
        if (!e || !e->available()) continue;
        m.allow("engine_peaks");
        const overlay::Graph::Point points[] = {{0, .25f}, {.75f, 1}, {1, .85f}};
        c = m.host.draw(overlay::Graph{points, 400, 200, 1000, 7000, true, 0xff3421ff});
        CHECK(!c.empty() && c.back().text == "5500 rpm" && c.back().color == 0xff3421ff);
    }
}
