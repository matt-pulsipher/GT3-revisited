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
#include "overlay/car_sheet.h"
#include "overlay/overlay.h"
#include "overlay/sound_queue.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <future>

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
    e.gtauto = e.results = e.camera = true;
    CHECK(overlay::menu_labels(e).section == "GT Auto, cameras and results");
    CHECK(overlay::menu_labels(e).action == "Allow GT Auto, cameras and results");
    CHECK(e.permissions() == "Can offer to replace your current car for credits in GT Auto, change the camera's lens and position and replace your saved race "
                             "report offline. Can also show race information.");
    e.results = false;
    CHECK(overlay::menu_labels(e).action == "Allow GT Auto changes and camera changes");
    e.camera = false;
    CHECK(overlay::menu_labels(e).action == "Allow GT Auto changes");
    CHECK(e.permissions() == "Can offer to replace your current car for credits in GT Auto offline. Can also show race information.");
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

namespace {
constexpr const char* car_ini = "[extension]\napi=2\ntype=hud\n";
std::shared_ptr<overlay::CarSheet> sample_car() {
    auto c = std::make_shared<overlay::CarSheet>();
    c->mass = 690, c->idle = 900, c->rev_limit = 9000, c->upshift = 8500, c->turbo = true;
    // Flat to 5,000 rpm, then falling: the best shift point is well below the limiter.
    for (int rpm = 1000; rpm <= 9000; rpm += 100) c->torque.push_back({float(rpm), rpm <= 5000 ? 100.f : 100.f - float(rpm - 5000) * .02f});
    c->ratios = {15, 10, 7.5f}, c->reverse = 14;
    return c;
}
} // namespace

TEST(overlay_car_data) {
    Mods m;
    m.add("car", R"(
        local known, seen = nil, 0
        function on_hud(f)
            assert(f.gauges == "dials")
            if not f.car then
                assert(f.tcs == nil and f.asm == nil and f.boost == nil and f.lateral_g == nil and f.clutch_closed == nil)
                draw.text(0, 0, "none")
                return
            end
            local c = f.car
            if c ~= known then known, seen = c, seen + 1 end
            assert(c.mass == 690 and c.idle == 900 and c.rev_limit == 9000 and c.upshift == 8500 and c.turbo == true)
            assert(c.gearbox == "stepped" and #c.ratios == 3 and c.ratios[2] == 10 and c.reverse == 14)
            assert(#c.torque == 81 and c.torque[1].rpm == 1000 and c.torque[81].rpm == 9000 and c.torque[1].torque == 100)
            assert(f.tcs == "active" and f.asm == "off" and f.clutch_closed == false)
            assert(f.boost == .5 and f.nitrous == nil and f.suggested_gear == nil and f.lateral_g == -1)
            draw.text(0, 0, "car " .. seen)
        end)", car_ini);
    m.add("plain", "function on_hud(f) assert(f.car == nil and f.tcs == nil and f.gauges == nil) draw.text(0,0,'plain') end");
    m.load();
    m.allow("car");
    m.allow("plain");
    m.host.begin_race();
    m.host.observe({}); // (broadcast scripts wait for the race's first sample)
    overlay::Hud h;
    h.gauges = "dials";
    h.car = sample_car();
    h.clutch_closed = false, h.tcs = 2, h.asm_ = 0, h.boost = .5f, h.lateral_g = -1;
    const auto has = [&](std::string_view text) {
        const auto c = m.host.draw(h);
        return std::any_of(c.begin(), c.end(), [&](const auto& cmd) { return cmd.text == text; });
    };
    CHECK(has("car 1"));
    CHECK(has("car 1")); // the same table while the car stays the same
    CHECK(has("plain")); // API 1 frames are as they were
    h.car = sample_car();
    CHECK(has("car 2"));
    h.car.reset();
    CHECK(has("none"));
    for (const auto* id : {"car", "plain"}) CHECK(m.host.find(id)->error.empty());
}

// A script's edit of f.car stays in its own table until the race ends. The next race has its own set-up's values.
TEST(overlay_car_data_next_race) {
    Mods m;
    m.add("editor", R"(
        function on_hud(f)
            draw.text(0, 0, "editor " .. f.car.ratios[1] .. " " .. #f.car.ratios)
            f.car.ratios[1] = 99
        end)", car_ini);
    m.add("reader", "function on_hud(f) draw.text(0, 0, 'reader ' .. f.car.ratios[1] .. ' ' .. #f.car.ratios) end", car_ini);
    m.load();
    m.allow("editor");
    m.allow("reader");
    const auto first = sample_car();
    auto second = sample_car();
    second->ratios = {12, 9, 7, 6};
    overlay::Hud h;
    const auto has = [&](std::string_view text) {
        const auto c = m.host.draw(h);
        return std::any_of(c.begin(), c.end(), [&](const auto& cmd) { return cmd.text == text; });
    };
    const auto race = [&](const std::shared_ptr<overlay::CarSheet>& car) {
        m.host.begin_race();
        m.host.observe({});
        h.car = car;
    };
    race(first);
    CHECK(has("editor 15.0 3"));
    CHECK(has("editor 99 3")); // (kept: the same table)
    CHECK(has("reader 15.0 3")); // (another mod's copy)
    CHECK(first->ratios[0] == 15); // (the host's sheet)
    race(second);
    CHECK(has("editor 12.0 4"));
    CHECK(has("reader 12.0 4"));
    race(second); // a restart with the same set-up
    CHECK(has("editor 12.0 4"));
    for (const auto* id : {"editor", "reader"}) CHECK(m.host.find(id)->error.empty());
}

TEST(overlay_car_data_online_policy) {
    using net::HudPolicy;
    Mods m;
    m.add("car", R"(
        function on_hud(f)
            assert(f.online and f.car.mass == 690 and f.tcs == "on")
            for _, o in ipairs(f.opponents) do assert(o.car == nil and o.mass == nil and o.ratios == nil) end
            for _, s in ipairs(f.standings) do assert(s.car == nil and s.mass == nil and s.ratios == nil) end
            draw.text(0, 0, (f.opponents_available and "full " or "player ") .. #f.opponents)
        end)", car_ini);
    m.load();
    m.allow("car");
    auto& s = net::online();
    s.close();
    if (!s.host(0, "Host", "test", 0)) SKIP("no UDP sockets here");
    overlay::Hud h;
    h.online = true;
    h.car = sample_car();
    h.tcs = 1;
    h.opponents.push_back({4, 0});
    overlay::Race r;
    r.online = true;
    for (auto policy : {HudPolicy::Off, HudPolicy::Player, HudPolicy::Full}) {
        net::Settings cfg;
        cfg.hud_overlays = policy;
        s.set_settings(cfg);
        s.load();
        s.loaded();
        s.go(1);
        m.host.begin_race();
        m.host.observe(r);
        const auto out = m.host.draw(h);
        if (policy == HudPolicy::Off) CHECK(out.empty());
        else CHECK(out.size() == 1 && out.front().text == (policy == HudPolicy::Full ? "full 1" : "player 0"));
        s.lobby();
    }
    s.close();
    CHECK(m.host.draw(h).empty());
    CHECK(m.host.find("car")->error.empty());
}

TEST(overlay_shift_point_example) {
    Mods m;
    std::filesystem::copy(std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods/shift_point", m.root / "shift_point",
                          std::filesystem::copy_options::recursive);
    m.load();
    m.allow("shift_point");
    m.host.begin_race();
    m.host.observe({});
    overlay::Hud h;
    h.width = 640, h.height = 360;
    h.car = sample_car();
    const auto aim = [&](int gear) {
        h.gear = gear;
        for (const auto& c : m.host.draw(h))
            if (c.kind == overlay::Command::Text) return c.text;
        return std::string();
    };
    // First gear: 15 (200 - rpm / 50) = 10 x 100 at 6,666 rpm, while second still pulls with the flat part's 100 N m.
    CHECK(aim(1) == "6700 RPM");
    CHECK(aim(2) == "6300 RPM");
    CHECK(aim(3).empty() && aim(0).empty()); // nothing to shift up to
    auto car = sample_car();
    car->gearbox = overlay::Gearbox::Stepless;
    h.car = car;
    CHECK(aim(1).empty());
    h.car.reset();
    CHECK(aim(1).empty());
    CHECK(m.host.find("shift_point")->error.empty());
}

TEST(overlay_car_sheet) {
    using sim::exact::F;
    sim::exact::Engine e;
    e.idle = 800, e.rev_limit = 7050;
    e.torque.n = 2;
    e.torque.x[0] = F(1000 * 0.10471976f), e.torque.x[1] = F(7000 * 0.10471976f);
    sim::exact::Driveline d;
    d.gears = 3, d.up_rpm = 6500;
    d.ratio[0] = F(-12.f), d.ratio[1] = F(12.f), d.ratio[2] = F(8.f), d.ratio[3] = F(6.f);
    auto s = overlay::car_sheet(e, d, 1000, [](float w) { return w; });
    CHECK(s->torque.size() == 62 && s->torque.front().rpm == 1000 && s->torque.back().rpm == 7050);
    CHECK(s->gearbox == overlay::Gearbox::Stepped && s->ratios == (std::vector<float>{12, 8, 6}) && s->reverse == 12 && !s->turbo);
    // Boxes of kinds 1 and 2 keep the later gears as shares of the first.
    d.ratio[2] = F(.5f), d.ratio[3] = F(.25f);
    d.kind = 1;
    s = overlay::car_sheet(e, d, 1000, [](float) { return 0.f; });
    CHECK(s->gearbox == overlay::Gearbox::Stepless && s->ratios == (std::vector<float>{12, 6, 3}));
    d.kind = 2;
    CHECK(overlay::car_sheet(e, d, 1000, [](float) { return 0.f; })->gearbox == overlay::Gearbox::Stepped);
    d.kind = 3, d.gears = 1;
    CHECK(overlay::car_sheet(e, d, 1000, [](float) { return 0.f; })->gearbox == overlay::Gearbox::Single);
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

TEST(overlay_section_events) {
    overlay::RaceFeed feed;
    auto r = sample_race();
    r.session.sections = 3;
    auto& me = r.standings[1];
    auto step = [&](double t, int section = 0, double at = -1, int lap = 1) {
        r.elapsed = t;
        me.section = section, me.section_lap = section ? lap : 0, me.section_time = at;
        feed.observe(r, true);
    };
    auto sections = [&] {
        return std::count_if(feed.events().begin(), feed.events().end(), [](const auto& e) { return std::string_view(e.type) == "section"; });
    };
    step(0);
    step(27.3, 1, 27.233);
    step(27.3, 1, 27.233); // the same step sampled again
    step(27.4);
    CHECK(sections() == 1);
    const auto& e = feed.events().back();
    CHECK(e.id == 2 && e.section == 1 && e.lap == 1 && e.lap_time == 27.233);
    feed.consume();
    step(20); // a rewind, then the same crossing once more
    step(27.3, 1, 27.233);
    CHECK(sections() == 1);
    feed.consume();
    step(27.4);
    step(49.5, 2, 49.466);
    me.laps = 1, me.last_lap = 65;
    step(65);
    CHECK(sections() == 1 && std::string_view(feed.events().back().type) == "lap");
    feed.consume();
    r.mode = overlay::Mode::Replay;
    step(65);
    step(300, 1, 27); // a seek landing on a split point
    CHECK(sections() == 0);
    // Player only: the local entry's own times, nobody else's.
    r = sample_race();
    r.online = true;
    feed.observe(r, false);
    for (auto& car : r.standings) car.section = car.section_lap = 1, car.section_time = 20 + car.id;
    r.elapsed = 22;
    feed.observe(r, false);
    CHECK(sections() == 1 && feed.events().back().id == 1 && feed.events().back().lap_time == 22);
}

TEST(overlay_session_fields) {
    Mods m;
    m.add("s", R"(
        function on_hud(f)
            local s, e = f.session, f.events[#f.events]
            if f.elapsed == 0 then
                assert(s.kind=="unknown" and not s.targets and not s.cones and not s.cones_total)
                assert(not s.sections and s.wrong_way==false and s.penalty_left==nil)
            else
                assert(s.kind=="license" and s.targets.gold==60.5 and s.targets.silver==62 and s.targets.bronze==nil)
                assert(s.cones==0 and s.cones_total==100 and s.sections==3 and s.wrong_way and s.penalty_left==0)
                assert(e.type=="section" and e.id==2 and e.section==1 and e.lap==1 and e.lap_time==27.25)
            end
            draw.rect(0,0,1,1)
        end)", "[extension]\napi=2\ntype=hud\n");
    m.add("old", "function on_hud(f) assert(f.session==nil and f.events==nil) draw.rect(0,0,1,1) end");
    m.load();
    m.allow("s");
    m.allow("old");
    m.host.begin_race();
    auto r = sample_race();
    m.host.observe(r);
    CHECK(m.host.draw(overlay::Hud{}).size() == 2);
    r.elapsed = 28;
    r.session = {"license", {60.5, 62, -1}, 0, 100, 3, true, 0};
    auto& me = r.standings[1];
    me.section = me.section_lap = 1, me.section_time = 27.25;
    m.host.observe(r);
    CHECK(m.host.draw(overlay::Hud{}).size() == 2);
    CHECK(m.host.find("s")->error.empty() && m.host.find("old")->error.empty());
}

TEST(overlay_section_times_example) {
    Mods m;
    std::filesystem::copy(std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods/section_times", m.root / "section_times", std::filesystem::copy_options::recursive);
    m.load();
    m.allow("section_times");
    m.host.begin_race();
    overlay::Hud h;
    h.width = 640, h.height = 360;
    auto r = sample_race();
    r.session.kind = "race", r.session.sections = 3;
    auto& me = r.standings[1];
    std::span<const overlay::Command> out;
    auto step = [&](double t, int section = 0, double at = -1) {
        r.elapsed = t;
        me.section = section, me.section_lap = section ? me.laps + 1 : 0, me.section_time = at;
        m.host.observe(r);
        out = m.host.draw(h);
    };
    auto shows = [&](std::string_view text) { return std::any_of(out.begin(), out.end(), [&](const auto& c) { return c.text == text; }); };
    step(0);
    CHECK(out.size() == 9 && shows("S3") && shows("--"));
    step(27.3, 1, 27.233);
    step(49.5, 2, 49.466);
    CHECK(shows("27.233") && shows("22.233"));
    me.laps = 1, me.last_lap = 65;
    step(65);
    CHECK(shows("15.534"));
    step(92, 1, 26.9);
    CHECK(shows("26.900") && shows("-0.333"));
    step(80); // a rewind
    CHECK(!shows("26.900"));
    r.session = {"license", {77, 81.11, 86.7}, -1, 0, 0, false, 0};
    h.lap_time = 78;
    step(81);
    CHECK(shows("GOLD") && shows("1'17.000") && shows("--") && shows("3.110") && shows("8.700"));
    CHECK(m.host.find("section_times")->error.empty());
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

namespace {
// A queue over a decoder that reads nothing, and the mixer it speaks on.
struct Speaker {
    std::atomic<int> decoded{0};
    VoiceMixer mixer;
    overlay::SoundQueue queue{[this](const std::string&) {
        ++decoded;
        auto frame = std::make_shared<Bytes>(16, u8(0));
        (*frame)[1] = 0x01;
        return overlay::DecodedSound{frame};
    }};

    // Ends what plays and returns the name of the file started after it.
    std::string next() {
        mixer.stop_all();
        queue.wait_decoded();
        queue.update(mixer);
        return std::filesystem::path(queue.playing()).stem().string();
    }
    std::string rest() {
        std::string said;
        for (auto name = next(); !name.empty(); name = next()) said += name + " ";
        return said;
    }
};
const std::string sounds_ini = std::string(broadcast_ini) + "[sounds]\na = a.wav\nb = b.wav\nc = c.wav\nd = d.wav\n";

std::string said(overlay::Host& host, overlay::SoundQueue* queue) {
    std::string out;
    for (const auto& c : host.draw(overlay::Hud{}, queue)) out += c.text;
    return out;
}
} // namespace

TEST(overlay_sounds_are_declared_and_queued) {
    Mods m;
    m.add("radio", R"(
        function on_hud(f)
            assert(not sound.busy())
            assert(sound.play("a") and sound.play({"b", "c"}, .5) and sound.busy())
        end)", sounds_ini);
    m.add("wrong", "function on_hud(f) sound.play('a') sound.play({'b', 'other'}) end", sounds_ini);
    m.add("quiet", "function on_hud(f) assert(sound == nil) end", broadcast_ini);
    m.add("outside", "function on_hud(f) end", std::string(broadcast_ini) + "[sounds]\nx = ../x.wav\n");
    m.load();
    CHECK(!m.host.find("outside")->error.empty());
    for (const auto* id : {"radio", "wrong", "quiet"}) m.allow(id);
    m.host.observe(sample_race());
    Speaker s;
    m.host.draw(overlay::Hud{}, &s.queue);
    CHECK(s.rest() == "a b c "); // (the failed script's are dropped)
    CHECK(m.host.find("radio")->error.empty() && m.host.find("quiet")->error.empty() && !m.host.find("wrong")->error.empty());
}

TEST(overlay_sounds_bad_requests_and_no_player) {
    Mods m;
    m.add("silent", "function on_hud(f) assert(not sound.play('a') and not sound.busy()) sound.stop() draw.text(0,0,'ok') end",
          sounds_ini);
    m.load();
    m.allow("silent");
    m.host.observe(sample_race());
    CHECK(said(m.host, nullptr) == "ok"); // a game that plays no sounds
    m.host.find("silent")->allow(m.config, false);
    Speaker s;
    for (const char* bad : {"{}", "{1}", "{'a', {}}", "'a', 2", "nil",
                            "{'a','a','a','a','a','a','a','a','a','a','a','a','a','a','a','a','a'}"}) {
        m.add("bad", "function on_hud(f) sound.play(" + std::string(bad) + ") end", sounds_ini);
        m.load();
        m.allow("bad");
        m.host.draw(overlay::Hud{}, &s.queue);
        CHECK(!m.host.find("bad")->error.empty());
        CHECK(!s.queue.busy("bad"));
    }
}

TEST(overlay_sounds_are_limited_across_frames) {
    Mods m;
    m.add("radio", "function on_hud(f) if sound.play('a') then draw.text(0,0,'y') end end", sounds_ini);
    m.load();
    m.allow("radio");
    m.host.observe(sample_race());
    Speaker s;
    std::string taken;
    for (int frame = 0; frame < 24; ++frame) taken += said(m.host, &s.queue);
    CHECK(taken.size() == overlay::kMaxSoundsWaiting && s.queue.room("radio") == 0);
    s.queue.wait_decoded();
    CHECK(s.decoded == int(overlay::kSoundsDecodedAhead));
    CHECK(s.next() == "a");
    CHECK(said(m.host, &s.queue) == "y" && said(m.host, &s.queue).empty());
}

TEST(overlay_sound_phrase_is_taken_or_refused_whole) {
    Mods m;
    m.add("radio", R"(
        local n = 0
        function on_hud(f)
            n = n + 1
            if n == 1 then
                for i = 1, 15 do assert(sound.play('a')) end
                assert(not sound.play({'b', 'c'}) and sound.play('d') and not sound.play('d'))
            else
                sound.stop()
                assert(not sound.busy() and sound.play({'a','b','c','d','a','b','c','d','a','b','c','d','a','b','c','d'}))
                assert(not sound.play('a'))
            end
        end)", sounds_ini);
    m.load();
    m.allow("radio");
    m.host.observe(sample_race());
    Speaker s;
    m.host.draw(overlay::Hud{}, &s.queue);
    CHECK(m.host.find("radio")->error.empty());
    CHECK(s.rest() == "a a a a a a a a a a a a a a a d ");
    for (int i = 0; i < 2; ++i) s.queue.add("radio", {{"a.wav"}});
    m.host.draw(overlay::Hud{}, &s.queue);
    CHECK(m.host.find("radio")->error.empty());
    CHECK(s.rest() == "a b c d a b c d a b c d a b c d ");
}

TEST(overlay_sound_mods_take_turns_and_stop_their_own) {
    Speaker s;
    s.queue.add("one", {{"a1"}, {"a2"}});
    s.queue.add("one", {{"a3"}});
    s.queue.add("one", {{"a4"}});
    CHECK(s.next() == "a1");
    s.queue.add("two", {{"b1"}, {"b2"}});
    s.queue.add("two", {{"b3"}});
    CHECK(s.rest() == "a2 b1 b2 a3 b3 a4 ");

    s.queue.add("one", {{"a1"}, {"a2"}});
    s.queue.add("two", {{"b1"}});
    s.queue.add("one", {{"a3"}});
    CHECK(s.next() == "a1");
    CHECK(s.queue.busy("one") && s.queue.busy("two"));
    s.queue.stop("two"); // does not cut the other
    CHECK(s.queue.playing() == "a1" && !s.queue.busy("two"));
    s.queue.add("two", {{"b1"}});
    s.queue.stop("one");
    CHECK(s.queue.playing().empty() && !s.queue.busy("one"));
    CHECK(s.rest() == "b1 ");
    CHECK(!s.queue.busy("two"));
}

TEST(overlay_sound_clear_keeps_current_phrase_and_other_mods) {
    Mods m;
    m.add("radio", R"(function on_hud()
        sound.clear()
        assert(sound.busy() and sound.play("c"))
        sound.clear()
        assert(sound.play("d"))
    end)", sounds_ini);
    m.load();
    m.allow("radio");
    m.host.observe(sample_race());
    Speaker s;
    s.queue.add("radio", {{"a.wav"}, {"b.wav"}});
    CHECK(s.next() == "a");
    for (int i = 0; i < 15; ++i) CHECK(s.queue.add("radio", {{"old.wav"}}));
    s.queue.add("other", {{"other.wav"}});
    m.host.draw(overlay::Hud{}, &s.queue);
    CHECK(m.host.find("radio")->error.empty());
    CHECK(s.rest() == "b other d ");
}

TEST(overlay_sound_clear_is_atomic_on_script_error) {
    Mods m;
    m.add("radio", "function on_hud() sound.clear() assert(not sound.busy()) error('stop') end", sounds_ini);
    m.load();
    m.allow("radio");
    m.host.observe(sample_race());
    Speaker s;
    s.queue.add("radio", {{"old.wav"}});
    m.host.draw(overlay::Hud{}, &s.queue);
    CHECK(!m.host.find("radio")->active && s.rest() == "old ");
}

TEST(overlay_sound_mod_can_be_muted) {
    Mods m;
    const char* script = R"(
        local n = 0
        function on_hud(f)
            n = n + 1
            draw.text(0, 0, n .. (sound.play('a') and 'y' or 'n') .. (sound.busy() and 'y' or 'n'))
        end)";
    m.add("radio", script, sounds_ini);
    m.add("other", "function on_hud(f) sound.play('b') end", sounds_ini);
    m.load();
    m.allow("radio");
    m.allow("other");
    m.host.observe(sample_race());
    Speaker s;
    CHECK(said(m.host, &s.queue) == "1yy");
    const auto digest = m.host.find("radio")->digest;
    m.host.find("radio")->mute(m.config, true);
    m.config = IniDocument::parse(m.config.serialize());
    m.load();
    const auto* radio = m.host.find("radio");
    CHECK(radio->muted && radio->approved && radio->digest == digest);
    CHECK(said(m.host, &s.queue) == "2nn"); // same script state
    CHECK(!s.queue.busy("radio") && s.queue.busy("other"));
    radio->mute(m.config, false);
    m.load();
    CHECK(said(m.host, &s.queue) == "3yy");
}

TEST(overlay_sound_clear_does_not_wait_for_a_file) {
    std::promise<void> reading, read;
    auto finish = read.get_future().share();
    VoiceMixer mixer;
    overlay::SoundQueue queue{[&](const std::string& path) {
        if (path == "slow") {
            reading.set_value();
            finish.wait();
        }
        auto frame = std::make_shared<Bytes>(16, u8(0));
        (*frame)[1] = 0x01;
        return overlay::DecodedSound{frame};
    }};
    queue.add("radio", {{"slow"}});
    reading.get_future().wait();
    queue.clear(); // returns with the file still being read
    CHECK(!queue.busy("radio"));
    queue.add("radio", {{"next"}});
    queue.update(mixer);
    CHECK(queue.playing().empty());
    read.set_value();
    queue.wait_decoded();
    queue.update(mixer);
    CHECK(queue.playing() == "next");
}

TEST(overlay_sound_file_that_is_missing) {
    CHECK(!overlay::decode_sound((test::temp_dir("overlay_sound") / "none.wav").string()).adpcm);
}

TEST(overlay_race_radio_example) {
    namespace fs = std::filesystem;
    Mods m;
    fs::copy(fs::path(GT3R_SOURCE_DIR) / "examples/mods/race_radio", m.root / "race_radio", fs::copy_options::recursive);
    m.load();
    m.allow("race_radio");
    const auto* mod = m.host.find("race_radio");
    CHECK(mod && mod->sounds.size() == 5);
    if (!mod) return;
    for (const auto& [name, file] : mod->sounds) CHECK(overlay::decode_sound(file).adpcm);
    CHECK(mod->after_finish);
    // The win is called only once nobody can take it.
    Speaker s;
    auto r = sample_race();
    std::swap(r.standings[0], r.standings[1]);
    r.standings[0].position = 1;
    r.standings[0].laps = 3; // (the other car a lap's end behind)
    r.standings[1].laps = 2;
    const auto draw = [&](double results_time) {
        m.host.observe(r);
        overlay::Hud h;
        h.results_time = results_time;
        m.host.draw(h, &s.queue);
        CHECK(m.host.find("race_radio")->error.empty());
        return s.rest();
    };
    CHECK(draw(-1) == "start ");
    r.elapsed = 100;
    r.standings[0].finished = true;
    r.standings[0].finish_time = 100; // (a penalty could put it later still)
    CHECK(draw(0).empty());
    r.elapsed = 100.5;
    CHECK(draw(.5) == "win ");
    r.elapsed = 101;
    CHECK(draw(1).empty());
}

TEST(overlay_position_is_final) {
    overlay::RaceFeed feed;
    auto r = sample_race();
    const auto final = [&] {
        auto next = r;
        feed.observe(next, true);
        return feed.race().position_final;
    };
    CHECK(!final());
    auto &other = r.standings[0], &me = r.standings[1];
    other.finished = true, other.laps = 3, other.finish_time = 99;
    r.elapsed = 100;
    me.finished = true, me.laps = 3;
    me.finish_time = 105; // with its penalty
    CHECK(!final());
    r.elapsed = 105;
    CHECK(!final());
    r.elapsed = 105.1;
    CHECK(final());
    r.online = true;
    CHECK(!final());
}

TEST(overlay_position_waits_for_running_cars) {
    // A timed race: finishing does not mean the same number of laps.
    overlay::RaceFeed feed;
    auto r = sample_race();
    r.laps = 0;
    r.time_limit = 600;
    r.elapsed = 620;
    std::swap(r.standings[0], r.standings[1]);
    auto &me = r.standings[0], &other = r.standings[1];
    me.finished = true, me.laps = 10, me.finish_time = 610;
    const auto final = [&](bool full = true) {
        auto next = r;
        feed.observe(next, full);
        return feed.race().position_final;
    };
    other.laps = 9; // the same lap, behind: it can only draw level, with a later time
    CHECK(final());
    CHECK(final(false));
    other.laps = 10; // as many laps: one more at the line puts it ahead
    CHECK(!final());
    CHECK(!final(false)); // (also where the rivals are not shown)
    other.finished = true, other.laps = 11, other.finish_time = 615;
    CHECK(final());

    // More laps and still on the road, ranked ahead of the lapped player.
    other.finished = false;
    std::swap(r.standings[0], r.standings[1]);
    CHECK(!final());
    r.standings[0].laps = 9; // ranked ahead is enough, whatever the laps say
    CHECK(!final());
}

TEST(overlay_position_after_a_penalty) {
    overlay::RaceFeed feed;
    auto r = sample_race();
    std::swap(r.standings[0], r.standings[1]);
    auto &me = r.standings[0], &other = r.standings[1];
    r.elapsed = 100;
    me.finished = true, me.laps = 3, me.finish_time = 130; // 30 s of penalty
    other.laps = 2;                                        // not there yet, but inside those 30 s
    const auto final = [&] {
        auto next = r;
        feed.observe(next, true);
        return feed.race().position_final;
    };
    CHECK(!final());
    other.finished = true, other.laps = 3, other.finish_time = 110;
    std::swap(r.standings[0], r.standings[1]); // it now ranks ahead
    r.elapsed = 110;
    CHECK(!final());
    r.elapsed = 130.1;
    CHECK(final());
}

TEST(overlay_finish_under_the_results) {
    Mods m;
    const char* script = R"(
        local n = 0
        function on_hud(f)
            n = n + 1
            for _, e in ipairs(f.events) do if e.type == "finish" and e.id == 2 then sound.play("%s") end end
            hud.hide("timing")
            draw.text(0, 0, n)
        end)";
    const auto with = [&](const char* name) {
        std::string s = script;
        s.replace(s.find("%s"), 2, name);
        return s;
    };
    m.add("plain", with("a"), sounds_ini);
    m.add("captions", with("b"), "[extension]\napi=2\ntype=hud\ndirector=on\nresults=on\nafter_finish=on\n[sounds]\nb=b.wav\n");
    m.load();
    m.allow("plain");
    m.allow("captions");
    Speaker s;
    auto r = sample_race();
    const auto draw = [&](double results_time) {
        m.host.observe(r);
        overlay::Hud h;
        h.results_time = results_time;
        std::string out;
        for (const auto& c : m.host.draw(h, &s.queue)) out += c.text + " ";
        return out;
    };
    CHECK(draw(-1).size() == 4);
    r.elapsed = 100;
    r.standings[0].finished = true; // another car: no call for the hidden HUD
    CHECK(draw(0) == "2 ");
    r.standings[1].finished = true;
    r.standings[1].finish_time = 100;
    CHECK(draw(.1) == "3 ");
    CHECK(m.host.hidden() == overlay::Timing);
    const std::string heard = s.rest();
    CHECK(heard == "a b " || heard == "b a ");
    CHECK(draw(1) == "4 ");
    CHECK(draw(overlay::kAfterFinishSeconds + overlay::kAfterFinishFade).empty() && m.host.hidden() == 0);
    CHECK(s.rest().empty());
    CHECK(draw(-1).size() == 4); // plain: 1, the finish, and this one
    r.elapsed = 0; // a restart
    CHECK(m.host.find("plain")->error.empty() && m.host.find("captions")->error.empty());
}

TEST(overlay_after_finish_keeps_the_approval) {
    Mods m;
    m.add("tv", "function on_hud(f) end", broadcast_ini);
    m.load();
    m.allow("tv");
    const auto digest = m.host.find("tv")->digest;
    m.add("tv", "function on_hud(f) end", std::string(broadcast_ini) + "after_finish=on\n");
    m.load();
    CHECK(m.host.find("tv")->digest == digest && m.host.find("tv")->approved && m.host.find("tv")->after_finish);
    CHECK(!overlay::manifest(IniDocument::parse(std::string(broadcast_ini) + "after_finish=yes")).error.empty());
}

TEST(overlay_language) {
    Mods m;
    m.add("words", "local at=language function on_hud(f) draw.text(0,0,at) end", broadcast_ini);
    m.load();
    m.allow("words");
    m.host.observe(sample_race());
    const auto said = [&](const char* code) {
        if (code) m.host.set_language(code);
        const auto out = m.host.draw(overlay::Hud{});
        return out.empty() ? std::string() : out[0].text;
    };
    CHECK(said(nullptr) == "en");
    CHECK(said("ES") == "es" && said("SP") == "es" && said("GB") == "en" && said("BR") == "en" && said("GR") == "de" && said("JP") == "ja");
    m.load();
    CHECK(said(nullptr) == "ja");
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

TEST(overlay_menu_hooks_require_game_support) {
    Mods m;
    m.add("menu", "function on_hud() end", "[extension]\napi=2\ntype=hud\ngtauto=on\n");
    m.load();
    CHECK(!m.host.find("menu")->available());
}
