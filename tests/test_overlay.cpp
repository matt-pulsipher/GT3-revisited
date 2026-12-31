#include "test_framework.h"

#include "app/overlay_settings.h"
#include "app/vehicle_catalog.h"
#include "base/app_identity.h"
#include "base/config.h"
#include "base/file.h"
#include "formats/json.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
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

TEST(overlay_player_controls_match_the_requested_features) {
    overlay::Extension e;
    auto action = [&] { return overlay::menu_labels(e).action; };
    CHECK(action() == "Show during races");
    e.broadcast = true;
    CHECK(action() == "Show during races");
    e.director = true;
    CHECK(action() == "Allow camera changes");
    e.results = true;
    CHECK(action() == "Allow camera changes and save results");
    e.director = false;
    CHECK(action() == "Save race results");
    e = {};
    e.hook = overlay::Hook::EngineCurve;
    CHECK(action() == "Show on Engine Curve");

    ModInfo mod;
    CHECK(!overlay::standalone(mod));
    mod.overlay = std::make_shared<overlay::Manifest>();
    CHECK(overlay::standalone(mod));
    mod.enabled = false;
    CHECK(overlay::standalone(mod));
    for (auto field : {&ModInfo::files, &ModInfo::cars, &ModInfo::makers, &ModInfo::courses, &ModInfo::events,
                       &ModInfo::liveries, &ModInfo::wheels, &ModInfo::shaders}) {
        (mod.*field).push_back("example");
        CHECK(!overlay::standalone(mod));
        (mod.*field).clear();
    }
    mod.pcsx2_registered = true;
    CHECK(!overlay::standalone(mod));
    mod.pcsx2_registered = false;
    mod.textures.emplace_back(0, "paint");
    CHECK(!overlay::standalone(mod));
}

// One switch allows all a mod asks for: the switch, the mod's page and the notice name each permission.
TEST(overlay_permissions_are_all_listed) {
    overlay::Extension e;
    e.broadcast = true;
    e.events = e.results = e.camera = true;
    CHECK(overlay::menu_labels(e).section == "Events, cameras and results");
    CHECK(overlay::menu_labels(e).action == "Allow events, cameras and results");
    CHECK(e.permissions() == "Can add races to existing events, change the camera's lens and position and replace your saved race "
                             "report offline. Can also show race information.");
    e.results = false;
    CHECK(overlay::menu_labels(e).action == "Allow event changes and camera changes");
    e.camera = false;
    CHECK(overlay::menu_labels(e).action == "Allow event changes");
    CHECK(e.permissions() == "Can add races to existing events offline. Can also show race information.");
    // Any mix: nothing asked for is left out, nothing else is named.
    const auto list = overlay::permission_list();
    for (unsigned mix = 0; mix < 1u << list.size(); ++mix) {
        overlay::Extension m;
        m.broadcast = true;
        for (size_t i = 0; i < list.size(); ++i) m.*list[i].on = (mix >> i & 1) != 0;
        const auto labels = overlay::menu_labels(m);
        const std::string notice = m.permissions();
        const bool several = (mix & (mix - 1)) != 0;
        for (const auto& p : list) {
            const std::string topic = std::string(p.topic).substr(1); // (its first letter may be a capital)
            bool asked = false;
            for (const auto& q : list) asked |= std::string_view(q.topic) == p.topic && m.*q.on;
            if (several) CHECK((notice.find(p.ability) != notice.npos) == m.*p.on);
            else if (m.*p.on) CHECK(notice == p.summary);
            if (several || !asked) CHECK((labels.section.find(topic) != labels.section.npos) == asked);
        }
    }
}

TEST(overlay_manifest) {
    auto valid = [](std::string_view s) { return overlay::manifest(IniDocument::parse(s)).error.empty(); };
    CHECK(valid(hud_ini));
    CHECK(valid("[extension]\napi=2\ntype=hud"));
    CHECK(!valid("[extension]\napi=3\ntype=hud"));
    CHECK(!valid("[extension]\napi=2\ntype=engine_curve"));
    CHECK(!valid("[extension]\napi=2\ntype=hud\ndirector=yes"));
    CHECK(!valid("[extension]\napi=2\ntype=hud\n[images]\nx=../foo.png"));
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
    auto edit = read_mod_settings(m.root.string(), "a");
    edit.fields[1].value = "15";
    edit.fields[2].value = "on";
    save_mod_settings(m.root.string(), "a", edit, false);
    m.load();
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

TEST(overlay_vehicle_database_uses_the_visible_chart_in_all_three_titles) {
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surface(
        SDL_CreateSurface(640, 360, SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer(
        SDL_CreateSoftwareRenderer(surface.get()), SDL_DestroyRenderer);
    CHECK(renderer);
    if (!renderer) return;
    for (const auto title : {MenuTitle::GT3, MenuTitle::GT4, MenuTitle::TT}) {
        Game game(title == MenuTitle::GT3 ? "gt3r" : title == MenuTitle::GT4 ? "gt4r" : "ttr");
        Mods m;
        m.add("chart", R"(
            local calls = 0
            function on_engine_curve(g)
                if #g.points == 0 then draw.text(0, 0, tostring(calls)) return end
                calls = calls + 1
                assert(g.kind == (calls == 1 and "torque" or "power"))
                assert(g.min_rpm == 1000 and g.max_rpm == 10000 and g.width == 384)
                assert(math.abs(g.points[2].x - 0.5) < 0.0001)
                local peak = g.points[g.kind == "power" and 3 or 2]
                assert(math.abs(g.height * (1 - peak.y) - 8) < 0.001)
                draw.circle(peak.x*g.width, 8, 2, g.color)
            end)", "[extension]\napi=1\ntype=engine_curve\n");
        m.load();
        m.allow("chart");
        Ui ui(renderer.get(), title);
        ui.set_layout(640, 360, {0, 0, 640, 360}, true);
        VehicleSheet sheet;
        sheet.curve = CatalogCurve{{1000, 5500, 9500}, {8, 110, 120}, {40, 85, 72}, 10000, "HP", "Nm"};
        MenuScroll scroll;
        sheet.draw_facts(ui, {120, 20, 480, 300}, scroll, title == MenuTitle::TT, &m.host);
        // A below-the-fold chart should not execute code until scrolled into view.
        for (int i = 0; i < 12; ++i) sheet.row("Label", "Value");
        sheet.draw_facts(ui, {120, 20, 480, 100}, scroll, true, &m.host);
        const auto commands = m.host.draw(overlay::Graph{});
        CHECK(commands.size() == 1 && commands[0].text == "2");
    }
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
    auto edit = read_mod_settings(m.root.string(), "one");
    edit.fields[1].value = "7";
    save_mod_settings(m.root.string(), "one", edit, false);
    m.load();
    auto c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 2 && c[0].text == "7" && c[1].text == "3");
    edit = read_mod_settings(m.root.string(), "one");
    edit.fields[1].value = "6";
    bool rejected = false;
    try { save_mod_settings(m.root.string(), "one", edit, false); }
    catch (const FormatError&) { rejected = true; }
    CHECK(rejected);
    edit.reset();
    save_mod_settings(m.root.string(), "one", edit, false);
    m.load();
    c = m.host.draw(overlay::Hud{});
    CHECK(c.size() == 2 && c[0].text == "3" && c[1].text == "3");
    m.host.reload(nullptr, m.config);
    CHECK(!m.host.find("one") && !m.host.active(overlay::Hook::Hud));
}

TEST(overlay_typed_settings_share_values_and_stay_local) {
    Mods m;
    m.add("combined", R"(
        function on_hud(f)
            assert(settings["show-rpm"] == false and math.type(settings.count) == "integer")
            assert(settings.requires == nil and settings.priority == nil and settings.approved == nil)
            assert(type(settings.tint) == "string" and type(settings.amount) == "number")
            draw.text(1, 2, settings.tint .. settings.amount)
            settings.tint = "local"
        end)", std::string(hud_ini) + R"(
[settings.show-rpm]
type=toggle
[settings.count]
type=slider
min=1
max=10
default=2
[setting.tint]
type=choice
options=Warm,Cool
default=Warm
[settings.amount]
type=slider
min=0
max=1
step=0.25
default=0.5
shader=amount
[settings.requires]
files/test=tint:Cool
)");
    m.load();
    m.allow("combined");
    auto draw = [&] {
        const auto commands = m.host.draw(overlay::Hud{});
        return commands.empty() ? std::string() : commands.front().text;
    };
    CHECK(draw() == "Warm0.5");
    CHECK(draw() == "local0.5");
    auto edit = read_mod_settings(m.root.string(), "combined");
    CHECK(edit.fields.size() == 5);
    if (edit.fields.size() != 5) return;
    CHECK(edit.fields[3].value == "Warm");
    edit.fields[3].value = "Cool";
    edit.fields[4].value = "0.75";
    save_mod_settings(m.root.string(), "combined", edit, false);
    m.load();
    CHECK(draw() == "Cool0.75");
    const auto& mod = m.fs.mods().front();
    CHECK(mod.settings.at("tint") == "Cool" && mod.excluded.empty());
    CHECK(mod.shader_params.size() == 1 && mod.shader_params.front().second == .75f);
    CHECK(!overlay::manifest(IniDocument::parse(std::string(hud_ini) +
        "[settings.x]\ntype=toggle\n[setting.x]\ntype=toggle\n")).error.empty());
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
        auto gauge = read_mod_settings(m.root.string(), "shift_gauge");
        for (auto& field : gauge.fields) {
            if (field.name == "lights") field.value = "off";
            if (field.name == "units") field.value = "Percent";
            if (field.name == "scale") field.value = "1.15";
        }
        save_mod_settings(m.root.string(), "shift_gauge", gauge, false);
        m.load();
        c = m.host.draw(h);
        CHECK(std::any_of(c.begin(), c.end(), [](const auto& cmd) { return cmd.text == "79%"; }));
        const auto* e = m.host.find("engine_peaks");
        CHECK(e && e->available());
        if (!e || !e->available()) continue;
        m.allow("engine_peaks");
        const overlay::Graph::Point points[] = {{0, .25f}, {.75f, 1}, {1, .85f}};
        c = m.host.draw(overlay::Graph{points, 400, 200, 1000, 7000, true, 0xff3421ff});
        CHECK(!c.empty() && c.back().text == "5500 rpm" && c.back().color == 0xff3421ff);
    }
}

namespace {
constexpr const char* broadcast_ini = "[extension]\napi=2\ntype=hud\ndirector=on\nresults=on\n";
overlay::Race sample_race() {
    overlay::Race r;
    r.started = true;
    r.length = 1000;
    r.laps = 3;
    r.course = "example";
    r.focus = 2;
    r.standings.resize(2);
    r.standings[0].id = 9;
    r.standings[0].name = "Example \"R\"\n";
    auto& me = r.standings[1];
    me.id = 2;
    me.player = true;
    me.position = 2;
    me.distance = -10;
    me.fuel = 55;
    me.tires = {1, .8f, .7f, .6f};
    me.front = "medium";
    me.category = "GT";
    return r;
}
} // namespace

TEST(overlay_trackside_shots) {
    overlay::Entry car;
    car.offer_shot(1, 980, 1020, 15, 1000);
    car.offer_shot(2, 980, 1020, 20, 1000);
    car.offer_shot(3, 2000, 2025, 20, 1000);
    car.offer_shot(4, 20, 20, 20, 1000);
    car.offer_shot(5, 10, 25, 20, 0);
    CHECK(car.shots.size() == 2 && car.shots[0] == 1 && car.shots[1] == 3);
}

TEST(overlay_penalty_classification_is_not_a_pass) {
    overlay::RaceFeed feed;
    auto r = sample_race();
    feed.observe(r, true);
    feed.consume();
    std::swap(r.standings[0], r.standings[1]);
    r.standings[0].finished = true;
    r.standings[1].finished = true;
    r.standings[1].penalty = 5;
    r.elapsed += 1;
    feed.observe(r, true);
    CHECK(feed.events().size() == 3);
    for (const auto& e : feed.events()) CHECK(std::string_view(e.type) != "pass");
}

TEST(overlay_laps_service_and_driver) {
    overlay::RaceFeed feed;
    auto r = sample_race();
    auto& a = r.standings.front();
    a.stops = -1;
    a.driver = "First";
    feed.observe(r, true);
    a.pit = true;
    feed.observe(r, true);
    a.pit = false;
    feed.observe(r, true);
    CHECK(feed.race().standings.front().stops == 0);
    feed.consume();
    a.pit = a.servicing = true;
    a.driver = "Second";
    a.penalty = 3;
    feed.observe(r, true);
    CHECK(feed.events().size() == 4);
    feed.consume();
    feed.observe(r, true);
    CHECK(feed.events().empty());
    a.pit = a.servicing = false;
    a.laps = 1;
    a.last_lap = r.elapsed = 80;
    feed.observe(r, true);
    a.last_lap = -1;
    feed.observe(r, true);
    CHECK(feed.race().standings.front().stops == 1 && feed.race().standings.front().last_lap == 80);
}

TEST(overlay_race_feed_events_and_intervals) {
    overlay::RaceFeed feed;
    auto r = sample_race();
    feed.observe(r, true);
    auto has = [&](std::string_view type, int id, int other = 0) {
        return std::any_of(feed.events().begin(), feed.events().end(), [&](const auto& e) {
            return type == e.type && id == e.id && other == e.other;
        });
    };
    CHECK(has("start", 0));
    CHECK(feed.race().standings[1].gap < 0);
    r.elapsed = 1;
    r.standings[0].distance = 20;
    r.standings[1].distance = 5;
    feed.observe(r, true);
    CHECK(feed.race().standings[1].interval == .75);
    CHECK(feed.race().standings[1].gap_m == 15);
    r.elapsed = 2;
    std::swap(r.standings[0], r.standings[1]);
    auto& e = r.standings[0];
    e.distance = 40;
    e.contact = 2;
    e.other = 9;
    e.off_track = true;
    e.pit = true;
    feed.observe(r, true);
    CHECK(has("pass", 2, 9));
    CHECK(has("contact", 2, 9));
    CHECK(has("off_track", 2));
    CHECK(has("pit_in", 2));
    feed.consume();
    feed.observe(r, true);
    CHECK(feed.events().empty());
    e.laps = 1;
    e.last_lap = 67.125;
    e.pit = false;
    e.finished = true;
    e.finish_time = r.elapsed = 67.125;
    feed.observe(r, true);
    CHECK(has("pit_out", 2) && has("lap", 2) && has("finish", 2));
    CHECK(feed.events().front().lap_time == 67.125);
    r.standings[1].finished = true;
    r.standings[1].finish_time = r.elapsed = 68;
    feed.observe(r, true);
    CHECK(feed.race().standings.back().gap == .875);
    r.elapsed = 10; // seek back
    feed.observe(r, true);
    CHECK(feed.events().empty());
    CHECK(json::Value::parse(feed.summary())["results"][size_t(0)]["lap_times"].size() == 0);
}

TEST(overlay_broadcast_images_cuts_results_and_approval) {
    Mods m;
    const char* code = R"(
        function on_hud(f)
            local me=f.standings[2]
            assert(me.id==2 and me.player and me.fuel==55 and #me.tires==4 and me.tire_front=="medium")
            assert(me.class=="GT" and f.course=="example" and f.total_laps==3 and f.time_limit==0 and f.focus==2)
            assert(f.started and f.events[1].type=="start")
            assert(f.mode=="watch" and f.can_direct and f.cameras==3)
            assert(#f.standings[1].shots==1 and not hud.cut(9,1))
            assert(not hud.cut(9,4) and not hud.cut(8) and hud.cut(9,2))
            hud.hide("order")
            hud.hide("map")
            assert(hud.save_results())
            draw.image("flag", 1, 2, 3, 4)
        end)";
    m.add("tv", code);
    m.load();
    m.allow("tv");
    m.add("tv", code, std::string(broadcast_ini) + "[images]\nflag=logo.png\n");
    CHECK(write_host_file((m.root / "tv/logo.png").string(), encode_png(3, 2, std::vector<u32>(6, 0xffff0000))));
    m.load();
    CHECK(!m.host.find("tv")->approved);
    m.allow("tv");
    m.host.begin_race(m.root.string());
    auto r = sample_race();
    r.mode = overlay::Mode::Watch;
    r.can_direct = true;
    r.cameras = 3;
    r.standings.front().shots = {2};
    m.host.observe(r);
    overlay::Hud h;
    h.mode = r.mode;
    const auto out = m.host.draw(h);
    CHECK(out.size() == 1 && out[0].image && out[0].image->width == 3);
    CHECK(m.host.cut().id == 9 && m.host.cut().camera == 2);
    CHECK(m.host.hidden() == (overlay::Order | overlay::Map));
    const auto file = (m.root / "race-results.json").string();
    CHECK(!host_path_exists(file));
    r.complete = true;
    r.standings[1].laps = 1;
    r.standings[1].last_lap = r.elapsed = 70;
    r.standings[1].stops = 1;
    m.host.observe(r);
    auto bytes = read_host_file(file);
    CHECK(bytes);
    if (!bytes) return;
    auto result = json::Value::parse(std::string(bytes->begin(), bytes->end()));
    CHECK(result["results"][size_t(0)]["name"].string() == r.standings[0].name);
    CHECK(result["results"][1]["stops"].integer() == 1);
    CHECK(result["results"][1]["lap_times"][size_t(0)].number() == 70);
    r.standings[0].finished = true;
    r.standings[0].finish_time = r.elapsed = 81;
    r.standings[0].penalty = 10;
    m.host.observe(r);
    bytes = read_host_file(file);
    CHECK(bytes);
    if (bytes) {
        result = json::Value::parse(std::string(bytes->begin(), bytes->end()));
        CHECK(result["results"][size_t(0)]["finish_time"].number() == 81);
        CHECK(result["results"][size_t(0)]["penalty_s"].integer() == 10);
    }
    m.add("tv", code, "[extension]\napi=2\ntype=hud\nresults=on\n");
    m.load();
    CHECK(!m.host.find("tv")->approved);
}

TEST(overlay_broadcast_effects_are_transactional) {
    Mods m;
    m.add("broken", R"(
        function on_hud(f)
            assert(hud.cut(2))
            hud.save_results()
            hud.hide("timing")
            draw.rect(0,0,1,1)
            error("rollback")
        end)", broadcast_ini);
    m.add("old", "function on_hud(f) error('API 1 should stay in driving views') end");
    m.load();
    m.allow("broken");
    m.allow("old");
    auto r = sample_race();
    r.mode = overlay::Mode::Watch;
    r.can_direct = true;
    r.complete = true;
    m.host.begin_race(m.root.string());
    m.host.observe(r);
    overlay::Hud h;
    h.mode = r.mode;
    CHECK(m.host.draw(h).empty());
    CHECK(m.host.hidden() == 0 && !m.host.cut().id);
    CHECK(m.host.find("broken")->error.find("rollback") != std::string::npos);
    CHECK(m.host.find("old")->active);
    CHECK(!host_path_exists((m.root / "race-results.json").string()));
}

TEST(overlay_broadcast_host_policy) {
    using net::HudPolicy;
    Mods m;
    m.add("tv", R"(
        function on_hud(f)
            assert(f.online and not f.can_direct and not hud.cut(2) and not hud.save_results())
            if f.opponents_available then
                assert(#f.standings==2 and f.standings[2].id==2)
            else
                local p=f.standings[1]
                assert(#f.standings==1 and p.player and p.id==1 and p.position==2 and p.gap_m==nil)
                assert(f.focus==1 and #f.opponents==0)
                for _, event in ipairs(f.events) do
                    assert(event.other==nil and event.type~="pass")
                end
            end
            draw.text(0,0,#f.standings)
        end)", broadcast_ini);
    m.load();
    m.allow("tv");
    auto& s = net::online();
    s.close();
    if (!s.host(0, "Host", "test", 0)) SKIP("no UDP sockets here");
    overlay::Hud h;
    h.online = true;
    for (auto policy : {HudPolicy::Off, HudPolicy::Full, HudPolicy::Player}) {
        net::Settings cfg;
        cfg.hud_overlays = policy;
        s.set_settings(cfg);
        s.load();
        s.loaded();
        s.go(1);
        m.host.begin_race(m.root.string());
        auto r = sample_race();
        r.online = r.can_direct = r.complete = true;
        m.host.observe(r);
        r.standings[1].contact = 2;
        r.standings[1].other = 9;
        m.host.observe(r);
        auto out = m.host.draw(h);
        if (policy == HudPolicy::Off) CHECK(out.empty());
        else CHECK(out.size() == 1 && out.front().text == (policy == HudPolicy::Full ? "2" : "1"));
        CHECK(!m.host.cut().id);
        s.lobby();
    }
    s.close();
    CHECK(m.host.draw(h).empty());
    CHECK(!host_path_exists((m.root / "race-results.json").string()));
}

TEST(overlay_broadcast_examples_large_grid) {
    for (const auto* title : {"gt3r", "gt4r", "ttr"}) {
        Game game(title);
        Mods m;
        for (auto* id : {"tv_timing", "race_report", "race_director"}) {
            const auto folder = std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods" / id;
            std::filesystem::copy(folder, m.root / id, std::filesystem::copy_options::recursive);
        }
        m.load();
        for (auto* id : {"tv_timing", "race_report", "race_director"}) m.allow(id);
        overlay::Hud frame;
        frame.mode = overlay::Mode::Replay;
        frame.width = 640;
        frame.height = 360;
        auto r = sample_race();
        r.mode = frame.mode;
        r.can_direct = true;
        r.standings.clear();
        for (int i = 0; i < 32; ++i) {
            auto& e = r.standings.emplace_back();
            e.id = i + 1;
            e.name.assign(150, 'A');
            e.distance = -5 * i;
        }
        r.focus = 31;
        r.time_limit = 300;
        for (int step = 0; step < 240; ++step) {
            r.elapsed = step / 60.;
            for (auto& e : r.standings) e.distance += .25;
            m.host.observe(r);
            auto c = m.host.draw(frame);
            CHECK(c.size() >= 30 && c[1].image);
            if (step == 0) CHECK(m.host.cut().id == 1);
            if (step == 60) CHECK(c.size() > 2 && c[2].text == "TIME  4:59");
            CHECK((m.host.hidden() & overlay::Order) != 0);
            if (c.empty()) break;
        }
    }
}

namespace {
constexpr const char* camera_ini = "[extension]\napi=2\ntype=hud\ncamera=on\n";
// A chase view 6 m behind a car at the origin facing -z, lens 60 degrees across the 4:3 width.
overlay::Camera chase_view() {
    overlay::Camera c;
    c.view = "chase";
    c.time = 10;
    c.eye = {0, 1, 6};
    c.view_matrix = render::translate({0, -1, -6});
    c.fov = 60 * 3.14159265f / 180;
    c.focus = 1;
    c.box_lo = {-1, 0, -2}, c.box_hi = {1, 1, 2};
    c.velocity = {0, 0, -20};
    return c;
}
} // namespace

TEST(overlay_camera_hook) {
    Mods m;
    m.add("lens", R"(
        local calls = 0
        function on_camera(v)
            calls = calls + 1
            assert(v.view == "chase" and v.mode == "drive" and v.focus == 1)
            assert(math.abs(v.fov - 60) < 1e-3 and math.abs(v.speed - 19 - calls) < 1e-3 and v.zoom == 1)
            assert(v.box and not v.behind and math.abs(v.distance - math.sqrt(37)) < 1e-4)
            if calls == 1 then
                assert(v.cut and v.dt == 0 and v.accel.forward == 0)
            else
                assert(not v.cut and math.abs(v.dt - 0.5) < 1e-6 and math.abs(v.accel.forward - 2) < 1e-4)
            end
            return {widen = 1.25, back = 0.1, right = 9}
        end)", camera_ini);
    m.add("ignored", "function on_hud(f) end function on_camera(v) error('not a camera mod') end",
          "[extension]\napi=2\ntype=hud\n");
    m.load();
    const auto in = chase_view();
    overlay::CameraPose out;
    out.fov = -1;
    CHECK(!m.host.camera_active() && !m.host.camera(in, out) && out.fov == -1);
    CHECK(std::string(m.host.find("lens")->permissions()).find("lens") != std::string::npos);
    CHECK(std::string(overlay::menu_labels(*m.host.find("lens")).action) == "Allow camera changes");
    m.allow("ignored");
    CHECK(!m.host.camera_active());
    m.allow("lens");
    CHECK(m.host.camera_active() && m.host.camera(in, out));
    CHECK(std::fabs(std::tan(out.fov / 2) - std::tan(in.fov / 2) * 1.25f) < 1e-5f);
    // The eye moves 0.1 m back and at most 0.5 m right; the aim stays.
    CHECK(std::fabs(out.eye.x - .5f) < 1e-6f && std::fabs(out.eye.y - 1) < 1e-6f && std::fabs(out.eye.z - 6.1f) < 1e-6f);
    const auto moved = out.view.transform_point({0.5f, 1, 6.1f});
    CHECK(std::fabs(moved.x) < 1e-5f && std::fabs(moved.y) < 1e-5f && std::fabs(moved.z) < 1e-5f);
    auto next = chase_view();
    next.time = 10.5, next.velocity = {0, 0, -21};
    CHECK(m.host.camera(next, out));
    CHECK(m.host.find("lens")->active && m.host.find("ignored")->active);

    // The approval belongs to the camera permission.
    m.add("lens", "function on_camera(v) return {widen = 1.25} end", "[extension]\napi=2\ntype=hud\n");
    m.load();
    CHECK(!m.host.find("lens")->approved);

    auto& session = net::online();
    m.add("lens", "function on_camera(v) return {widen = 2} end", camera_ini);
    m.load();
    m.allow("lens");
    CHECK(m.host.camera_active());
    if (session.host(0, "Host", "test", 0)) {
        CHECK(!m.host.camera_active() && !m.host.camera(in, out));
        session.close();
    }
    CHECK(m.host.camera(in, out));
}

// The wheels, the cut and dt: dt is the race time since the last picture (0 while paused, all of a
// skip at once); only the game's cut or time going back starts the view again.
TEST(overlay_camera_wheels_cut_and_time) {
    Mods m;
    m.add("wheels", R"(
        local calls, first, front_left = 0, nil, nil
        local want = {
            {cut = true, dt = 0, speed = 0},
            {cut = false, dt = 0.25, speed = 0.08},   -- 15 steps in one picture
            {cut = false, dt = 0, speed = 0.08},      -- paused
            {cut = false, dt = 0.05, speed = 0.08},   -- between two steps: the travel held
            {cut = false, dt = 0.1, speed = 0},       -- held longer than a step: still
            {cut = false, dt = 1.6, speed = 0.04 / 1.75}, -- a skip ahead
            {cut = true, dt = 0, speed = 0},          -- time went back
            {cut = true, dt = 0, speed = 0},          -- the game's cut
        }
        function on_camera(v)
            calls = calls + 1
            if calls == 1 then first, front_left = v, v.wheels[1] end
            if calls == 9 then assert(v.wheels == nil) return nil end
            local w = want[calls]
            assert(v == first and v.wheels[1] == front_left, "the same tables every picture")
            assert(v.cut == w.cut and math.abs(v.dt - w.dt) < 1e-9, "cut or dt " .. calls)
            assert(math.abs(v.wheels[1].speed - w.speed) < 1e-4, "speed " .. calls)
            assert(v.wheels[2].speed == 0 and v.wheels[4].speed == 0)
            assert(math.abs(v.wheels[3].travel + 0.01) < 1e-6 and v.wheels[3].ground and not v.wheels[4].ground)
            v.wheels[2] = "changed by the script"
            v.box = nil
            return nil
        end)", camera_ini);
    m.load();
    m.allow("wheels");
    overlay::CameraPose out;
    auto in = chase_view();
    in.has_wheels = true;
    in.wheels = {{{0.01f, true}, {0.02f, true}, {-0.01f, true}, {0, false}}};
    const auto run = [&](double time, float front_left, bool cut = false) {
        in.time = time, in.wheels[0].travel = front_left, in.cut = cut;
        CHECK(!m.host.camera(in, out));
        CHECK(m.host.find("wheels")->error.empty());
    };
    run(10, 0.01f);
    run(10.25, 0.03f);
    run(10.25, 0.03f);
    run(10.3, 0.03f);
    run(10.4, 0.03f);
    run(12, 0.07f);
    run(11, 0.07f);
    run(11.1, 0.07f, true);
    in.has_wheels = false;
    run(11.2, 0.07f);
    CHECK(m.host.find("wheels")->active);
}

// accel is the world's change of velocity along the car's axes: a car turning at a steady speed
// pulls across, though its speed along its own length stays the same.
TEST(overlay_camera_turn_accel) {
    Mods m;
    m.add("turn", R"(
        local calls = 0
        function on_camera(v)
            calls = calls + 1
            if calls == 2 then
                assert(math.abs(v.speed - 20) < 1e-3, "speed")
                assert(v.accel.right > 19 and v.accel.right < 21 and math.abs(v.accel.forward) < 1.5, "accel")
            end
        end)", camera_ini);
    m.load();
    m.allow("turn");
    overlay::CameraPose out;
    auto in = chase_view();
    CHECK(!m.host.camera(in, out));
    // 0.1 s later the car and its velocity have turned 0.1 rad right: 2 m/s across at 20 m/s.
    const float a = 0.1f, fx = std::sin(a), fz = -std::cos(a);
    in.time += 0.1, in.velocity = render::Vec3{fx, 0, fz} * 20.0f;
    in.body.at(0, 0) = -fz, in.body.at(2, 0) = fx; // right
    in.body.at(0, 2) = -fx, in.body.at(2, 2) = -fz; // back (the model's front is at -z)
    CHECK(!m.host.camera(in, out));
    CHECK(m.host.find("turn")->active && m.host.find("turn")->error.empty());
}

TEST(overlay_camera_box_bounds_and_errors) {
    Mods m;
    m.add("frame", R"(
        function on_camera(v)
            if v.view == "trackside" then
                assert(not v.box and v.behind)
                return nil
            end
            local b = v.box
            -- 2 m wide at 4 m (front face) over a 60 degree lens: tan 30 = 0.57735.
            assert(math.abs(b.right - 1 / 4 / 0.57735) < 1e-3 and math.abs(b.left + b.right) < 1e-5)
            -- The roof is level with the eye; the road 1 m below it at 4 m, the picture's height 3/4 of its width.
            assert(math.abs(b.top) < 1e-5 and math.abs(b.bottom + 1 / 4 / (0.75 * 0.57735)) < 1e-3)
            if v.view == "far_chase" then return {widen = 100} end
            if v.view == "bumper" then return {widen = 1e-6} end
            if v.view == "roof" then return {widen = 0.99999, up = 0} end
            return {widen = "wide"}
        end)", camera_ini);
    m.load();
    m.allow("frame");
    overlay::CameraPose out;
    auto in = chase_view();
    in.view = "far_chase";
    CHECK(m.host.camera(in, out) && std::fabs(out.fov - overlay::kMaxFov) < 1e-5f);
    in.view = "bumper";
    CHECK(m.host.camera(in, out) && std::fabs(std::tan(out.fov / 2) - std::tan(in.fov / 2) * overlay::kMinWiden) < 1e-5f);
    in.view = "trackside";
    in.eye = {0, 1, 1};
    in.view_matrix = render::translate({0, -1, -1}); // (the eye inside the box)
    CHECK(!m.host.camera(in, out));
    in = chase_view();
    in.view = "chase";
    CHECK(!m.host.camera(in, out));
    CHECK(!m.host.find("frame")->active && m.host.find("frame")->error.find("widen") != std::string::npos);
    CHECK(!m.host.camera_active());
}

TEST(overlay_camera_manifest) {
    const auto read = [](std::string_view s) { return overlay::manifest(IniDocument::parse(s)); };
    CHECK(read(camera_ini).camera && read(camera_ini).error.empty());
    CHECK(!read("[extension]\napi=2\ntype=hud\ncamera=yes\n").error.empty());
    CHECK(!read("[extension]\napi=1\ntype=hud\ncamera=on\n").camera);
    // The original view when no mod changes it.
    const auto in = chase_view();
    const auto p = overlay::apply(in, {});
    CHECK(p.fov == in.fov && p.eye.x == in.eye.x && p.eye.z == in.eye.z && p.view.m == in.view_matrix.m);
}

// The two camera examples: Sense of Speed widens a fast chase view by at most a fifth and leaves replays alone; Car
// Framing opens a trackside shot until the car fits its share at once on a cut, and holds while the car is beside the eye.
TEST(overlay_camera_example_mods) {
    namespace fs = std::filesystem;
    const auto src = fs::path(GT3R_SOURCE_DIR) / "examples/mods";
    for (const auto* game : {"gt3r", "gt4r", "ttr"}) {
        Game app(game);
        Mods m;
        for (const auto* id : {"sense_of_speed", "car_framing"}) fs::copy(src / id, m.root / id, fs::copy_options::recursive);
        m.load();
        m.allow("sense_of_speed");
        auto in = chase_view();
        in.velocity = {0, 0, -60};
        overlay::CameraPose out;
        float widen = 1;
        for (int i = 0; i < 120; ++i, in.time += 1.0 / 60) {
            CHECK(m.host.camera(in, out) || i == 0);
            widen = std::tan(out.fov / 2) / std::tan(in.fov / 2);
        }
        CHECK(widen > 1.19f && widen < 1.2001f); // (the lens goes through tan and atan: a last bit over 1.2 on some libraries)
        // The shake grows when the wheels move: all four 2 cm up, then down, every step.
        in.has_wheels = true;
        float shake[2] = {};
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i < 60; ++i, in.time += 1.0 / 60) {
                for (auto& w : in.wheels) w = {pass && i % 2 ? 0.02f : 0.0f, true};
                in.cut = i == 0;
                CHECK(m.host.camera(in, out) || i == 0);
                if (i >= 30) shake[pass] = std::max(shake[pass], render::length(out.eye - in.eye - render::Vec3{0, 0, out.eye.z - in.eye.z}));
            }
        in.cut = false;
        CHECK(shake[1] > 1.5f * shake[0] && shake[1] < 0.006f);
        in.mode = overlay::Mode::Replay;
        CHECK(!m.host.camera(in, out));
        m.host.find("sense_of_speed")->allow(m.config, false);
        m.allow("car_framing");
        in = chase_view();
        in.view = "trackside";
        in.mode = overlay::Mode::Replay;
        in.fov = 20 * 3.14159265f / 180; // (the car fills more than the whole picture)
        CHECK(m.host.camera(in, out));
        // The car (2 m wide at 4 m) takes the default 65% of the 4:3 width.
        const float half = std::tan(out.fov / 2);
        CHECK(std::fabs(2 * (1.0f / 4) / (2 * half) - 0.65f) < 0.01f);
        in.time += 1.0 / 60;
        in.eye = {0, 1, 1}, in.view_matrix = render::translate({0, -1, -1}); // (beside the eye: held)
        CHECK(m.host.camera(in, out) && std::fabs(std::tan(out.fov / 2) - half) < 1e-4f);
        in.view = "in_car";
        CHECK(!m.host.camera(in, out));
        CHECK(m.host.find("car_framing")->active && m.host.find("car_framing")->error.empty());
    }
}

namespace {
constexpr const char* effects_ini = "[extension]\napi=2\ntype=hud\neffects=on\n";
}

TEST(overlay_contact_permission_and_step_budget) {
    Mods m;
    const char* source = R"(
        function on_contact(c)
            assert(c.entry == 2 and c.other == 3 and c.kind == "vehicle" and c.held)
            assert(c.normal.x == 1 and c.sliding_speed == 12 and c.impulse == 0)
            effects.emit("sparks", {count=20, position=c.position, velocity=c.velocity})
            draw.rect(1,2,3,4)
        end)";
    m.add("fx", source, "[extension]\napi=2\ntype=hud\n");
    m.load();
    m.allow("fx");
    m.add("fx", source, effects_ini);
    m.load();
    CHECK(!m.host.find("fx")->approved && !m.host.effects_active());
    CHECK(std::string_view(overlay::menu_labels(*m.host.find("fx")).action) == "Allow particle effects");
    CHECK(!overlay::manifest(IniDocument::parse("[extension]\napi=2\ntype=hud\neffects=yes")).error.empty());
    const overlay::Contact c{2, 3, {2, 3, 1}, {1, 0, 0}, {0, 0, 8}, 0, 12, true};
    const std::array step{c, c, c};
    CHECK(m.host.contacts(step).empty());
    m.allow("fx");
    CHECK(m.host.effects_active());
    auto emitted = m.host.contacts(step);
    CHECK(emitted.size() == 2 && emitted[0].count == 20 && emitted[1].count == 12);
    CHECK(!emitted.empty() && emitted[0].position.y == 3 && emitted[0].velocity.z == 8);
    CHECK(m.host.contacts({}).empty());
    auto& session = net::online();
    if (session.host(0, "Host", "test", 0)) {
        CHECK(!m.host.effects_active() && m.host.contacts(step).empty());
        session.close();
    }
    CHECK(m.host.contacts(step).size() == 2);
}

TEST(overlay_contact_discards_failed_batch) {
    Mods m;
    m.add("broken", R"(function on_contact(c)
        effects.emit("sparks", {})
        effects.emit("sparks", {velocity={x=0,y=1,z=0/0}})
    end)", effects_ini);
    m.add("ok", "function on_contact(c) effects.emit('sparks', {count=3}) end", effects_ini);
    m.load();
    m.allow("broken");
    m.allow("ok");
    const auto emitted = m.host.contacts(std::array{overlay::Contact{}});
    CHECK(emitted.size() == 1 && emitted[0].count == 3);
    CHECK(!m.host.find("broken")->active && m.host.find("ok")->active);
}

TEST(overlay_collision_sparks_example) {
    Game app("gt4r");
    Mods m;
    std::filesystem::copy(std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods/collision_sparks",
                          m.root / "collision_sparks", std::filesystem::copy_options::recursive);
    m.load();
    m.allow("collision_sparks");
    overlay::Contact c{1, 0, {10, 2, 1}, {1, 0, 0}, {-2, 0, 50}};
    auto emit = [&] { return m.host.contacts({&c, 1}); };
    CHECK(emit().empty());
    c.impulse = 10000;
    auto hit = emit();
    CHECK(hit.size() == 1 && hit[0].count == 8 && hit[0].position.x == 10 && hit[0].velocity.x > 0);
    c.impulse = 0;
    c.held = true;
    c.sliding_speed = 50;
    auto scrape = emit();
    CHECK(scrape.size() == 1 && scrape[0].count == 3);
    c.sliding_speed = 2;
    CHECK(emit().empty()); // slow drift along a wall
    c.other = 2;
    CHECK(emit().size() == 1); // a sideswipe at the same relative speed
    c.sliding_speed = 0;
    CHECK(emit().empty());
    c.sliding_speed = 10;
    CHECK(emit().size() == 1);
    CHECK(m.host.find("collision_sparks")->active);
}

TEST(overlay_contact_callback_scope) {
    Mods m;
    m.add("hud", "function on_hud(f) assert(effects == nil) end");
    m.add("init", "effects.emit('sparks', {}) function on_contact(c) end", effects_ini);
    m.add("missing", "function on_hud(f) end", effects_ini);
    m.add("unknown", "function on_contact(c) effects.emit('unknown', {}) end", effects_ini);
    m.add("outside", R"(
        function on_contact(c) effects.emit("sparks", {}) end
        function on_hud(f) effects.emit("sparks", {}) end)", effects_ini);
    m.load();
    for (const auto* id : {"hud", "init", "missing", "unknown", "outside"}) m.allow(id);
    CHECK(m.host.contacts(std::array{overlay::Contact{}}).size() == 1);
    for (const auto* id : {"init", "missing", "unknown"}) CHECK(!m.host.find(id)->active);
    CHECK(m.host.find("outside")->active);
    m.host.observe({});
    m.host.draw(overlay::Hud{});
    CHECK(m.host.find("hud")->active && !m.host.find("outside")->active);
}

namespace {
constexpr const char* events_ini = "[extension]\napi=2\ntype=hud\nevents=on\n";
bool has_tsukuba(std::string_view label) { return label == "tsukuba"; }
} // namespace

TEST(overlay_event_races_permission_and_scope) {
    Mods m;
    const char* source = R"(function on_events_load()
        assert(not events.has_course("nowhere"))
        if events.has_course("tsukuba") then events.add_race("am_sunday", {id="club", course="tsukuba", laps=3}) end
        events.add_race("am_sunday", {id="city-2", course="mini"})
        events.add_race("am_ff", {id="club", course="mini"})
    end)";
    m.add("races", source, "[extension]\napi=2\ntype=hud\n");
    m.add("ok", source, events_ini);
    m.add("partial", R"(function on_events_load()
        events.add_race("am_sunday", {id="a", course="mini"})
        events.add_race("am_sunday", {id="b", course="mini", laps=100})
    end)", events_ini);
    m.add("many", "function on_events_load() for i=1,33 do events.add_race('am_sunday', {id='r'..i, course='mini'}) end end", events_ini);
    m.add("missing", "function on_hud(f) end", events_ini);
    m.add("outside", "function on_events_load() end function on_hud(f) events.add_race('am_sunday', {id='a', course='mini'}) end", events_ini);
    m.load();
    CHECK(!overlay::manifest(IniDocument::parse("[extension]\napi=2\ntype=hud\nevents=yes")).error.empty());
    CHECK(overlay::menu_labels(*m.host.find("ok")).action == "Allow event changes");
    CHECK(!m.host.events_active() && m.host.collect_event_races(has_tsukuba).empty()); // (nothing before the player's approval)
    for (const auto* id : {"ok", "partial", "many", "missing", "outside"}) m.allow(id);
    CHECK(m.host.events_active());
    const auto races = m.host.collect_event_races(has_tsukuba);
    CHECK(races.size() == 3); // (a script that fails adds none of its races)
    if (races.size() == 3) {
        CHECK(races[0].mod == "ok" && races[0].series == "am_sunday" && races[0].id == "club" && races[0].course == "tsukuba" && races[0].laps == 3);
        CHECK(races[1].id == "city-2" && races[1].course == "mini" && races[1].laps == 0);
        CHECK(races[2].id == "club" && races[2].series == "am_ff"); // (the id is the event's)
    }
    for (const auto* id : {"partial", "many", "missing"}) CHECK(!m.host.find(id)->active);
    CHECK(m.host.collect_event_races(has_tsukuba).size() == 3); // (the same again)
    auto& session = net::online();
    if (session.host(0, "Host", "test", 0)) {
        CHECK(!m.host.events_active() && m.host.collect_event_races(has_tsukuba).empty());
        session.close();
    }
    m.host.observe({});
    m.host.draw(overlay::Hud{});
    CHECK(m.host.find("ok")->active && !m.host.find("outside")->active);
}

TEST(overlay_event_race_ids) {
    Mods m;
    const std::pair<const char*, const char*> bad[] = {
        {"none", "{course='mini'}"}, {"empty", "{id='', course='mini'}"}, {"capital", "{id='Club', course='mini'}"},
        {"space", "{id='a b', course='mini'}"}, {"slash", "{id='a/b', course='mini'}"}, {"number", "{id=1, course='mini'}"},
        {"long", "{id='x23456789_123456789_123456789_123', course='mini'}"}, {"again", "{id='same', course='mini'}"}, {"where", "{id='a'}"}};
    for (const auto& [id, race] : bad)
        m.add(id, std::string("function on_events_load() events.add_race('am_sunday', {id='same', course='mini'}) "
                              "events.add_race('am_sunday', ") + race + ") end", events_ini);
    m.load();
    for (const auto& [id, race] : bad) {
        m.allow(id);
        CHECK(m.host.collect_event_races(has_tsukuba).empty());
        const auto* e = m.host.find(id);
        CHECK(!e->active && !e->error.empty());
        if (std::string_view(id) == "again") CHECK(e->error.find("repeated race id") != std::string::npos);
        e->allow(m.config, false); // (eight at most are on at once)
    }
}

TEST(overlay_event_race_example) {
    Game app("gt4r");
    Mods m;
    std::filesystem::copy(std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods/extra_sunday_race", m.root / "extra_sunday_race",
                          std::filesystem::copy_options::recursive);
    m.load();
    m.allow("extra_sunday_race");
    const auto races = m.host.collect_event_races(has_tsukuba);
    CHECK(races.size() == 1 && races[0].series == "am_sunday" && races[0].id == "tsukuba" && races[0].course == "tsukuba" && races[0].laps == 3);
    CHECK(m.host.collect_event_races([](std::string_view) { return false; }).empty());
    CHECK(m.host.find("extra_sunday_race")->active);
}

TEST(overlay_gtauto_items_and_requests) {
    constexpr const char* ini = "[extension]\napi=2\ntype=hud\ngtauto=on\n";
    Mods m;
    const char* source = R"(
        function on_gtauto_items() return {{id="work", label="Work\nshop", tooltip="Tip"}, {id="other", label="Other"}} end
        function on_gtauto_select(id, g)
            assert(g.car == "road" and g.car_name == "Road Car" and g.credits == 500 and not g.has_car("nowhere"))
            if id == "other" then return nil end
            if not g.has_car("race") then return {message="No"} end
            return {replace_car="race", cost=400, paint=2, done_message="All\ndone"}
        end)";
    const std::string rest = " function on_gtauto_select() end", offer = "function on_gtauto_items() end function on_gtauto_select() return ";
    m.add("off", source, "[extension]\napi=2\ntype=hud\n");
    m.add("shop", source, ini);
    m.add("unnamed", "function on_gtauto_items() return {{id='x', label='X'}, {id='y'}} end" + rest, ini);
    m.add("twice", "function on_gtauto_items() return {{id='x', label='X'}, {id='x', label='Y'}} end" + rest, ini);
    m.add("many", "function on_gtauto_items() local t={} for i=1,9 do t[i]={id='i'..i, label='X'} end return t end" + rest, ini);
    m.add("missing", "function on_gtauto_items() end", ini);
    m.add("costly", offer + "{replace_car='race', cost=-1} end", ini);
    m.add("wordy", offer + "{replace_car='race', title='123456789 123456789 123456789 123456789 123456789 123456789 123456789 123456789 1'} end", ini);
    m.load();
    CHECK(!overlay::manifest(IniDocument::parse("[extension]\napi=2\ntype=hud\ngtauto=yes")).error.empty());
    CHECK(overlay::menu_labels(*m.host.find("shop")).action == "Allow GT Auto changes");
    CHECK(m.host.find("shop")->digest != m.host.find("off")->digest);
    CHECK(!m.host.gtauto_active() && m.host.collect_gtauto_items().empty()); // (nothing before the player's approval)
    m.allow("shop");
    const auto items = m.host.collect_gtauto_items();
    CHECK(items.size() == 2);
    if (items.size() == 2) CHECK(items[0].mod == "shop" && items[0].id == "work" && items[0].label == "Work shop" && items[0].tooltip == "Tip");
    for (const auto* id : {"unnamed", "twice", "many", "missing"}) {
        m.allow(id);
        CHECK(m.host.collect_gtauto_items().size() == 2); // (a script that fails adds none of its buttons)
        CHECK(!m.host.find(id)->active && !m.host.find(id)->error.empty());
    }
    const std::function<bool(std::string_view)> none = [](std::string_view) { return false; };
    const std::function<bool(std::string_view)> race = [](std::string_view car) { return car == "race"; };
    auto select = [&](const char* mod, const char* item, const std::function<bool(std::string_view)>& has) {
        return m.host.select_gtauto_item(mod, item, "road", "Road Car", 500, has);
    };
    CHECK(select("shop", "work", none).message == "No" && select("shop", "work", none).replace_car.empty());
    CHECK(select("shop", "other", race).replace_car.empty() && select("nobody", "work", race).replace_car.empty());
    const auto r = select("shop", "work", race);
    CHECK(r.replace_car == "race" && r.cost == 400 && r.paint == 2 && r.done_message == "All done");
    // A request out of range is dropped whole and stops the script.
    for (const auto* id : {"costly", "wordy"}) {
        m.allow(id);
        CHECK(select(id, "work", race).replace_car.empty() && !m.host.find(id)->active);
    }
    auto& session = net::online();
    if (session.host(0, "Host", "test", 0)) {
        CHECK(!m.host.gtauto_active() && m.host.collect_gtauto_items().empty() && select("shop", "work", race).replace_car.empty());
        session.close();
    }
    CHECK(m.host.find("shop")->active);
}

TEST(overlay_gtauto_example) {
    Game app("gt4r");
    Mods m;
    std::filesystem::copy(std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods/racing_modification", m.root / "racing_modification",
                          std::filesystem::copy_options::recursive);
    m.load();
    m.allow("racing_modification");
    const auto items = m.host.collect_gtauto_items();
    CHECK(items.size() == 1 && m.host.find_image("racing_modification", items[0].icon) && !m.host.find_image("other", items[0].icon));
    auto select = [&](const char* car, bool there) {
        return m.host.select_gtauto_item("racing_modification", items[0].id, car, car, 0, [there](std::string_view) { return there; });
    };
    const auto r = select("s2000_e_99", true);
    CHECK(r.replace_car == "s2000_lm_race_00" && r.cost == 200'000 && m.host.find_image("racing_modification", r.title));
    CHECK(select("s2000_e_99", false).replace_car.empty() && !select("civic_sir2_92", true).message.empty());
    CHECK(m.host.find("racing_modification")->active);
}
