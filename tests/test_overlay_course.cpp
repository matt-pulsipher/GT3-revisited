// f.course_data for Lua HUD mods: the table a script gets, the shared line rules, GT3's own courses (GT3R_DISC) and the
// Course Map example.

#include "disc_fixtures.h"
#include "test_framework.h"

#include "base/config.h"
#include "base/file.h"
#include "net/session.h"
#include "overlay/course_sheet.h"
#include "overlay/overlay.h"
#include "race/course_sheet.h"
#include "sim/exact/program_data.h"
#include "sim/exact/race.h"
#include "track/track.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <set>

using namespace gt3r;

namespace {

struct Mods {
    std::filesystem::path root = test::temp_dir("course_overlays");
    IniDocument config;
    Vfs fs{nullptr};
    overlay::Host host;

    void add(const std::string& id, std::string_view source, std::string_view ini = "[extension]\napi=2\ntype=hud\n") {
        std::filesystem::create_directories(root / id);
        auto write = [&](const char* path, std::string_view data) {
            CHECK(write_host_file((root / id / path).string(), {reinterpret_cast<const u8*>(data.data()), data.size()}));
        };
        write("mod.ini", ini);
        write("main.lua", source);
    }
    void allow(const std::string& id) {
        fs.scan_mods(root.string(), &config);
        host.reload(&fs, config);
        const auto* e = host.find(id);
        CHECK(e && e->available());
        if (e) e->allow(config, true);
        host.reload(&fs, config);
    }
    bool clean(const std::string& id) const {
        const std::string& error = host.find(id)->error;
        if (!error.empty()) std::printf("  %s: %s\n", id.c_str(), error.c_str());
        return error.empty();
    }
};

// A circle `length` metres round, clockwise from above, from (r, 0).
std::shared_ptr<overlay::CourseSheet> circle(float length, bool loop = true) {
    auto s = std::make_shared<overlay::CourseSheet>();
    s->loop = loop;
    const float r = length / (2 * std::numbers::pi_v<float>);
    overlay::course_line(*s, 0, length, [&](float d, overlay::CourseSheet::Point& p) {
        p = {r * std::cos(d / r), d / 100, r * std::sin(d / r), 12};
        return true;
    });
    return s;
}

bool has(const std::vector<overlay::Command>& commands, std::string_view text) {
    return std::any_of(commands.begin(), commands.end(), [&](const auto& c) { return c.text == text; });
}

std::vector<overlay::Command> draw(Mods& m, const overlay::Hud& h) {
    const auto c = m.host.draw(h);
    return {c.begin(), c.end()};
}

} // namespace

TEST(overlay_course_line) {
    auto s = circle(2000);
    CHECK(s->line.size() == 200 && s->line_step == 10);
    s = circle(2000, false); // the end has a point of its own
    CHECK(s->line.size() == 201 && s->line_step == 10);
    s = circle(20832);
    CHECK(s->line.size() == size_t(overlay::kMaxCoursePoints - 1) && s->line_step > 20 && s->line_step < 21);
    overlay::course_line(*s, 0, 500, [](float d, overlay::CourseSheet::Point&) { return d < 300; });
    CHECK(s->line.empty());
    s->loop = false;
    overlay::course_line(*s, 0, 500, [](float d, overlay::CourseSheet::Point&) { return d < 300; });
    CHECK(s->line.size() == 30 && s->line_step == 10);
    CHECK(overlay::on_lap(2100, 2000) == 100 && overlay::on_lap(-100, 2000) == 1900 && overlay::on_lap(1900, 2000) == 1900);
}

TEST(overlay_course_data) {
    Mods m;
    m.add("course", R"(
        local known, seen = nil, 0
        function on_hud(f)
            local c = f.course_data
            if not c then draw.text(0, 0, "none") return end
            if c ~= known then known, seen = c, seen + 1 end
            local n = c.line and #c.line or 0
            draw.text(0, 0, "course " .. seen .. " " .. n)
            if n == 0 then
                assert(c.loop == false and c.sectors == nil and c.pit == nil and c.line_step == nil and c.start == 100 and c.finish == 900)
                return
            end
            assert(c.loop == true and c.start == nil and c.finish == nil)
            assert(#c.sectors == 2 and c.sectors[1] == 500 and c.sectors[2] == 1200)
            assert(c.pit.entry == 1900 and c.pit.exit == 150)
            assert(c.line_start == 0 and c.line_step == 10)
            assert(c.line[11].y == 1 and c.line[11].width == 12 and c.line[1].x > 318 and c.line[1].z == 0)
        end)");
    m.add("plain", "function on_hud(f) assert(f.course_data == nil) draw.text(0,0,'plain') end", "[extension]\napi=1\ntype=hud\n");
    m.allow("course");
    m.allow("plain");
    m.host.begin_race();
    m.host.observe({});
    auto s = circle(2000);
    s->sectors = {500, 1200}, s->pit_entry = 1900, s->pit_exit = 150;
    overlay::Hud h;
    CHECK(has(draw(m, h), "none"));
    h.course = s;
    CHECK(has(draw(m, h), "course 1 200"));
    CHECK(has(draw(m, h), "course 1 200")); // the same table
    CHECK(has(draw(m, h), "plain"));
    // The next race starts the script again.
    m.host.begin_race();
    m.host.observe({});
    auto open = std::make_shared<overlay::CourseSheet>();
    open->loop = false, open->start = 100, open->finish = 900;
    h.course = open;
    CHECK(has(draw(m, h), "course 1 0"));
    CHECK(m.clean("course") && m.clean("plain"));
}

// Two scripts' copies are their own, and the longest line fits a script with room to spare.
TEST(overlay_course_data_copies) {
    Mods m;
    m.add("editor", R"(
        function on_hud(f)
            local c = f.course_data
            draw.text(0, 0, "editor " .. c.pit.entry)
            c.pit.entry = 5
            if not keep then
                keep = "x"
                for i = 1, 18 do keep = keep .. keep end -- a quarter of a megabyte of its own
            end
        end)");
    m.add("reader", "function on_hud(f) draw.text(0, 0, 'reader ' .. f.course_data.pit.entry .. ' ' .. #f.course_data.line) end");
    m.allow("editor");
    m.allow("reader");
    m.host.begin_race();
    m.host.observe({});
    auto s = circle(25000);
    s->pit_entry = 300, s->pit_exit = 600;
    overlay::Hud h;
    h.course = s;
    CHECK(has(draw(m, h), "editor 300.0"));
    const auto next = draw(m, h);
    CHECK(has(next, "editor 5") && has(next, "reader 300.0 999"));
    CHECK(m.clean("editor") && m.clean("reader"));
}

TEST(overlay_course_data_online_policy) {
    using net::HudPolicy;
    Mods m;
    m.add("course", R"(
        function on_hud(f)
            assert(f.online and f.course_data.pit.entry == 300)
            assert(#f.opponents == (f.opponents_available and 1 or 0))
            draw.text(0, 0, f.opponents_available and "full" or "player")
        end)");
    m.allow("course");
    auto& s = net::online();
    s.close();
    if (!s.host(0, "Host", "test", 0)) SKIP("no UDP sockets here");
    auto sheet = circle(2000);
    sheet->pit_entry = 300, sheet->pit_exit = 600;
    overlay::Hud h;
    h.online = true;
    h.course = sheet;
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
        const auto out = draw(m, h);
        if (policy == HudPolicy::Off) CHECK(out.empty());
        else CHECK(out.size() == 1 && out.front().text == (policy == HudPolicy::Full ? "full" : "player"));
        s.lobby();
    }
    s.close();
    CHECK(m.clean("course"));
}

TEST(overlay_course_map_example) {
    Mods m;
    std::filesystem::copy(std::filesystem::path(GT3R_SOURCE_DIR) / "examples/mods/course_map", m.root / "course_map",
                          std::filesystem::copy_options::recursive);
    m.allow("course_map");
    for (const float length : {2000.f, 25000.f}) {
        m.host.begin_race();
        overlay::Race r;
        r.length = length;
        auto& e = r.standings.emplace_back();
        e.id = 1, e.player = true;
        m.host.observe(r);
        auto s = circle(length);
        s->sectors = {500, 1200}, s->pit_entry = 100, s->pit_exit = 400;
        overlay::Hud h;
        h.width = 640, h.height = 360;
        h.course = s;
        // 145 m short of the finish line, the pit lane 100 m past it: the call counts in tens.
        h.progress = (length - 145) / length;
        auto c = draw(m, h);
        CHECK(has(c, "PIT ENTRY  250 m") && c.size() > 100);
        h.progress = 45 / length;
        CHECK(has(draw(m, h), "PIT ENTRY  60 m"));
        h.progress = 200 / length;
        c = draw(m, h);
        CHECK(!c.empty() && std::none_of(c.begin(), c.end(), [](const auto& x) { return x.kind == overlay::Command::Text; }));
        CHECK((m.host.hidden() & overlay::Map) != 0);
        // An open road counts no further than its end; a race without pit stops calls nothing.
        m.host.begin_race();
        m.host.observe(r);
        auto open = circle(length, false);
        open->pit_entry = 100, open->pit_exit = 400;
        h.course = open, h.progress = (length - 150) / length;
        c = draw(m, h);
        CHECK(!c.empty() && std::none_of(c.begin(), c.end(), [](const auto& x) { return x.kind == overlay::Command::Text; }));
    }
    CHECK(m.clean("course_map"));
}

namespace {

// docs/OVERLAYS.md "The course": what is left to the pit entry, by the remainder of the lap. Called once as it falls to 300 m.
const char* const kBoxCall = R"(
    local last
    function on_hud(f)
        local c = f.course_data
        local left = c.pit.entry - f.progress * f.track_length
        if c.loop then left = left % f.track_length end
        draw.text(0, 0, math.floor(left*10 + .5) // 1)
        if last and last > 300 and left <= 300 then draw.text(0, 20, "BOX IN 300 METRES") end
        last = left
    end)";

// Laps driven at `step` metres a draw from `from`: the distance shown is the road left at every one, and the call comes once
// before each time past the entry. `progress` answers the lap's share at a distance driven, as the race counts it.
template <class Progress>
void drive_box_call(Mods& m, const std::shared_ptr<const overlay::CourseSheet>& s, float length, float from, float step, int laps, float slack,
                    Progress progress) {
    m.host.begin_race();
    overlay::Race r;
    r.length = length;
    m.host.observe(r);
    overlay::Hud h;
    h.course = s;
    int calls = 0, wrong = 0, late = 0, before = 0, after = 0;
    float to = s->pit_entry - from; // the road to the next time past it
    while (to <= 300) to += length;
    for (float driven = 0; driven < float(laps) * length; driven += step) {
        while (to < driven) to += length;
        const float left = to - driven, at = std::fmod(from + driven, length);
        h.progress = progress(at);
        const auto c = draw(m, h);
        if (c.empty()) {
            ++wrong;
            break;
        }
        const float off = std::fabs(std::stof(c.front().text) / 10 - left);
        wrong += std::min(off, length - off) > slack;
        if (c.size() < 2) continue;
        ++calls;
        late += left > 300 + slack || left < 300 - step - slack;
        (at > s->pit_entry ? before : after)++;
    }
    CHECK(calls == laps && wrong == 0 && late == 0);
    // An entry in the lap's first 300 metres is called before the line, any other after it.
    CHECK(s->pit_entry < 300 ? before == laps : after == laps);
}

} // namespace

TEST(overlay_course_call_across_the_line) {
    Mods m;
    m.add("box", kBoxCall);
    m.allow("box");
    // Past the line, on it, either side of 300 metres and short of it; a layout and its reverse.
    struct Pit { float length, entry, exit; };
    for (const Pit p : {Pit{5000, 100, 400}, Pit{5000, 0, 300}, Pit{5000, 290, 600}, Pit{5000, 310, 600}, Pit{4963, 4651, 374}, Pit{4963, 4773, 336}}) {
        auto s = circle(p.length);
        s->pit_entry = p.entry, s->pit_exit = p.exit;
        drive_box_call(m, s, p.length, 1000, 1.7f, 3, .2f, [&](float at) { return at / p.length; });
    }
    CHECK(m.clean("box"));
}

// The same on GT3's circuits and their reverses: driven along the line given, placed by the race's own count.
TEST(overlay_course_call_reverse_of_the_disc) {
    namespace ex = sim::exact;
    Disc* disc = test::any_region_disc();
    if (!disc || !test::any_region::program()) SKIP("needs GT3R_DISC");
    Mods m;
    m.add("box", kBoxCall);
    m.allow("box");
    std::set<std::string> driven; // (the volume has them once a language)
    for (const auto& e : disc->volume().entries()) {
        const std::string name = e.path.substr(e.path.rfind('/') + 1);
        const bool wanted = name == "grandvalley" || name == "r_grandvalley" || name == "trialmt" || name == "r_trialmt";
        if (e.path.rfind("courses/", 0) != 0 || !wanted || !driven.insert(name).second) continue;
        const Bytes data = disc->volume().read(e);
        const auto t = track::Track::from_course_file(data, name);
        const auto course = ex::RaceCourse::load(data, *test::any_region::program());
        ex::RaceFlowInputs in;
        in.course = course->query.get();
        const auto real = race::course_sheet(*t, in, course->ai);
        CHECK(real->loop && real->pit_entry >= 0 && !real->line.empty());
        const float length = t->length();
        const auto progress = [&](float at) {
            const auto p = t->point_at(at);
            return course->query->progress(ex::F(p.x), ex::F(p.y), ex::F(p.z), -1).host() / length;
        };
        drive_box_call(m, real, length, 1000, 5, 2, 6, progress);
        auto past = std::make_shared<overlay::CourseSheet>(*real);
        past->pit_entry = 100;
        drive_box_call(m, past, length, 1000, 5, 2, 6, progress);
    }
    CHECK(driven.size() == 4);
    CHECK(m.clean("box"));
}

// GT3's courses: the distances are the ones its race counts by.
TEST(overlay_course_sheets_of_the_disc) {
    namespace ex = sim::exact;
    Disc* disc = test::any_region_disc();
    if (!disc || !test::any_region::program()) SKIP("needs GT3R_DISC");
    int courses = 0, pits = 0, lines = 0;
    for (const auto& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        const std::string name = e.path.substr(e.path.rfind('/') + 1);
        std::unique_ptr<track::Track> t;
        std::shared_ptr<const ex::RaceCourse> course;
        try {
            t = track::Track::from_course_file(data, name);
            course = ex::RaceCourse::load(data, *test::any_region::program());
        } catch (const std::exception&) {
            continue;
        }
        ex::RaceFlowInputs in;
        in.course = course->query.get();
        const auto s = race::course_sheet(*t, in, course->ai);
        const float length = t->length();
        ++courses, pits += s->pit_entry >= 0, lines += !s->line.empty();
        for (const float d : s->sectors) CHECK(d > 0 && d < length);
        CHECK(std::is_sorted(s->sectors.begin(), s->sectors.end()));
        int off = 0, checked = 0;
        for (size_t i = 0; i < s->line.size(); i += 7) {
            const auto& p = s->line[i];
            const float at = s->line_start + float(i) * s->line_step;
            const float apart = std::fabs(course->query->progress(ex::F(p.x), ex::F(p.y), ex::F(p.z), -1).host() - at);
            ++checked, off += std::min(apart, length - apart) > 5;
        }
        std::printf("  %-20s loop %d %.0f m, %zu sectors, pit %.0f to %.0f, %zu points, %d of %d at another distance\n", name.c_str(), s->loop,
                    double(length), s->sectors.size() + 1, double(s->pit_entry), double(s->pit_exit), s->line.size(), off, checked);
    }
    std::printf("  %d courses, %d with a pit lane, %d lines\n", courses, pits, lines);
    CHECK(courses > 40);
}
