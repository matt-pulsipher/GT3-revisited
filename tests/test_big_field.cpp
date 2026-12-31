// Fields bigger than GT3's (race::FieldConfig::made_grid, sim::exact::kMaxCars): Quick race's custom race, mod events and
// online races of up to 32 cars, the grid places past the course's own made along its main line. A race of the course's own
// grid size races as before with the switch on; a 32-car field starts with its cars apart and on the road on every course, races, and practises.

#include "test_framework.h"
#include "disc_fixtures.h"

#include "disc/core_image.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "game/data/mod_events.h"
#include "sim/exact/exact_snapshot.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "race/exact_setup.h"
#include "race/hud.h"
#include "race/net_race.h"
#include "race/results.h"
#include "sim/course_collision.h"
#include "sim/exact/race.h"
#include "sim/exact/race_record.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>
#include <memory>

using namespace gt3r;
namespace ex = gt3r::sim::exact;

namespace {

struct BigField {
    std::unique_ptr<race::RaceTrack> track;
    std::unique_ptr<race::RaceField> field;
    const ex::ExactRace* race = nullptr;
};

// The event's race (on `course`; "": its own) with `opponents` CPU cars (its entries in turn), the player behind them; `made`:
// FieldConfig::made_grid. `grid`: FieldConfig::grid_slots. `remote`: other players' cars on the places behind (online).
BigField make_field(const std::string& event, int opponents, bool made, std::string course = "",
                    ex::Conductor kind = ex::Conductor::SinglePlayer, std::vector<int> grid = {}, int remote = 0,
                    float section_start = -1, float section_finish = 0) {
    BigField out;
    data::CarDatabase& db = test::test_disc() ? *test::database() : *test::any_region::database();
    const data::Event* ev = db.event(event);
    CHECK(ev != nullptr);
    if (!ev || ev->entries.empty()) return out;
    if (course.empty()) course = ev->course;
    Disc* disc = test::any_region_disc();
    const Volume::Entry* e = disc->volume().find(test::course_dir(disc) + course);
    CHECK(e != nullptr);
    if (!e) return out;
    const Bytes file = disc->volume().read(*e);
    Vfs vfs(&disc->volume());
    out.track = race::make_track(vfs, file, course);
    race::FieldConfig cfg;
    cfg.event = event;
    for (int k = 0; k < opponents; ++k) cfg.opponents.push_back(ev->entries[size_t(k) % ev->entries.size()]);
    cfg.max_opponents = opponents;
    cfg.made_grid = made;
    cfg.grid_slots = std::move(grid);
    for (int k = 0; k < remote; ++k) cfg.remote.push_back({"r34_gtr_v_99", opponents + 1 + k, {}, {}, std::nullopt});
    race::ExactFieldOptions o;
    o.data = test::test_disc() ? test::program() : test::any_region::program();
    o.course_file = std::make_shared<const Bytes>(file);
    o.course = course;
    o.kind = kind;
    o.laps = kind == ex::Conductor::FreePractice ? 0 : ev->laps;
    o.player.car = {"r34_gtr_v_99"};
    if (section_start >= 0) o.section = true, o.section_start = section_start, o.section_finish = section_finish;
    cfg.exact = o;
    std::string err;
    out.field = race::RaceField::create(*out.track, db, cfg, &err);
    if (!out.field) std::printf("  %s: %s\n", event.c_str(), err.c_str());
    CHECK(out.field != nullptr);
    if (out.field) out.race = race::exact_race_of(*out.field);
    return out;
}

// Steps the race with the player's car standing (the CPU cars drive), one native tick per step.
void run(BigField& f, int steps) {
    for (int k = 0; k < steps; ++k) f.field->player().step(sim::ControlInputs{}, 1.0 / 60.0);
}

} // namespace

// A race of the course's own size races exactly as before with the switch on (no grid place is made).
TEST(big_field_small_race_unchanged) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    BigField a = make_field("Gsunday_e_0001", 5, false), b = make_field("Gsunday_e_0001", 5, true);
    CHECK(a.race && b.race);
    if (!a.race || !b.race) return;
    CHECK(a.race->size() == 6 && b.race->size() == 6);
    CHECK(ex::race_hash(*a.race) == ex::race_hash(*b.race));
    run(a, 1800), run(b, 1800);
    CHECK(ex::race_hash(*a.race) == ex::race_hash(*b.race));
}

// 32 cars: every one on the grid apart from the others, on the road, facing on along the lap; after a minute of racing every
// CPU car has driven on (none stuck in a wall at its start) and the ranking holds all 32.
TEST(big_field_32_cars) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    for (const char* event : {"Gsunday_e_0001", "Dr_tahitimaze_0001"}) {
        BigField f = make_field(event, 31, true);
        CHECK(f.race != nullptr);
        if (!f.race) continue;
        CHECK(f.race->size() == 32);
        const std::span<const ex::Car> cars = f.race->cars();
        float closest = 1e9f;
        for (size_t i = 0; i < cars.size(); ++i) {
            CHECK(std::isfinite(cars[i].pos.z.host()));
            for (size_t j = i + 1; j < cars.size(); ++j)
                closest = std::min(closest, std::hypot(cars[i].pos.x.host() - cars[j].pos.x.host(),
                                                       cars[i].pos.y.host() - cars[j].pos.y.host()));
        }
        std::printf("  %s: 32 cars, closest two %.2f m apart at the start\n", event, double(closest));
        CHECK(closest > 2.5f);
        std::vector<ex::Vec3> start;
        for (const ex::Car& c : cars) start.push_back(c.pos);
        run(f, 60 * 75); // (the countdown and a minute)
        int moved = 0;
        float least = 1e9f;
        for (size_t i = 1; i < cars.size(); ++i) {
            const float d = std::hypot(cars[i].pos.x.host() - start[i].x.host(), cars[i].pos.y.host() - start[i].y.host());
            least = std::min(least, d);
            moved += d > 150.0f;
            CHECK(std::isfinite(cars[i].speed.host()));
        }
        std::printf("  %s: %d of 31 CPU cars 150 m on or more after a minute (least %.0f m)\n", event, moved, double(least));
        CHECK(moved == 31);
        std::vector<bool> seen(32, false);
        for (size_t k = 0; k < 32; ++k) {
            const s32 car = f.race->order()[k];
            CHECK(car >= 0 && car < 32);
            if (car >= 0 && car < 32) seen[size_t(car)] = true;
        }
        CHECK(std::all_of(seen.begin(), seen.end(), [](bool s) { return s; }));
    }
}

// Every race course's 32-car grid: each made place behind the table's and the one before it, short of the line and on its first
// lap (on courses with long straights or a part of the lap beside the grid too), and clear of the walls: nothing pushes a car
// in the two seconds it stands there. On the courses whose grid runs past a pit lane's mouth every CPU car drives away from it.
TEST(big_field_grid_every_course) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    const std::vector<std::string> drive = {"apricot", "deepforest", "midfield", "route11", "r_apricot", "r_midfield", "r_route11"};
    int courses = 0;
    for (const Volume::Entry& e : test::test_disc()->volume().entries()) {
        if (e.path.rfind("courses/US/", 0) != 0) continue;
        const std::string name = e.path.substr(11);
        if (name.empty() || name[0] == '.' || name.find('/') != std::string::npos || name.rfind("L_", 0) == 0) continue; // (a licence test's)
        BigField f = make_field("Gsunday_e_0001", 31, true, name);
        if (!f.race) continue;
        ++courses;
        CHECK(f.race->size() == 32);
        const std::span<const ex::Car> cars = f.race->cars();
        const float lap = f.race->course().query->lap_length().host();
        const size_t table = f.race->course().query->grid().size();
        std::vector<ex::Vec3> start;
        for (const ex::Car& c : cars) start.push_back(c.pos);
        // (the cars by grid slot: the opponents on slots 0 .. 30, the player on the last)
        auto behind = [&](size_t slot) { return lap - cars[slot == 31 ? 0 : slot + 1].f3e4.host(); };
        bool fine = true;
        for (size_t s = 0; s < 32; ++s) {
            const ex::Car& c = cars[s == 31 ? 0 : s + 1];
            fine = fine && c.laps == 0 && behind(s) > 0 && behind(s) < 1000;
            if (s >= table) fine = fine && behind(s) > behind(s - 1) + 2;
        }
        if (!fine) std::printf("  %s: the grid is not in line behind the start\n", name.c_str());
        CHECK(fine);
        const bool drives = std::find(drive.begin(), drive.end(), name) != drive.end();
        run(f, 120);
        for (size_t i = 0; i < 32; ++i) {
            const float moved = std::hypot(cars[i].pos.x.host() - start[i].x.host(), cars[i].pos.y.host() - start[i].y.host());
            if (moved > 0.02f) std::printf("  %s: car %zu pushed %.2f m where it stands\n", name.c_str(), i, double(moved));
            CHECK(moved <= 0.02f);
        }
        if (!drives) continue;
        run(f, 60 * 28);
        for (size_t i = 1; i < 32; ++i) {
            const float moved = std::hypot(cars[i].pos.x.host() - start[i].x.host(), cars[i].pos.y.host() - start[i].y.host());
            if (moved < 50) std::printf("  %s: car %zu only %.0f m from its place after 30 s\n", name.c_str(), i, double(moved));
            CHECK(moved >= 50);
        }
    }
    std::printf("  %d courses\n", courses);
    CHECK(courses > 30);
}

// Free practice (QUALIFY) with a bigger field: every one of the race's cars runs it, apart on the line behind (on a lap too
// short for 200 m a car as well), and the grid its times leave (race::practice_grid) fits the race.
TEST(big_field_practice) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    for (const int opponents : {9, 31}) {
        BigField f = make_field("Gsunday_e_0001", opponents, true, "", ex::Conductor::FreePractice); // (Super Speedway: 2,404 m)
        CHECK(f.race != nullptr);
        if (!f.race) continue;
        const size_t n = size_t(opponents) + 1;
        CHECK(size_t(f.race->size()) == n);
        const std::span<const ex::Car> cars = f.race->cars();
        float closest = 1e9f;
        for (size_t i = 0; i < n; ++i)
            for (size_t j = i + 1; j < n; ++j)
                closest = std::min(closest, std::hypot(cars[i].pos.x.host() - cars[j].pos.x.host(), cars[i].pos.y.host() - cars[j].pos.y.host()));
        std::printf("  practice of %zu cars: the closest two %.1f m apart\n", n, double(closest));
        CHECK(closest > 20.0f);
        run(f, 60 * 150);
        std::vector<u32> best = race::exact_best_laps(*f.field).car;
        CHECK(best.size() == n);
        int timed = 0;
        for (size_t k = 1; k < best.size(); ++k) timed += best[k] < race::kPracticeNoTime;
        std::printf("  %d of %d CPU cars with a lap after 150 s\n", timed, opponents);
        CHECK(timed >= opponents - 1);
        if (best.size() != n) continue;
        best[0] = 1; // (the player fastest)
        CHECK(race::practice_regrids(best));
        BigField r = make_field("Gsunday_e_0001", opponents, true, "", ex::Conductor::SinglePlayer, race::practice_grid(best));
        CHECK(r.race != nullptr);
        if (r.race) CHECK(r.race->order()[0] == 0);
    }
    // A field GT3 could run practises as before with the switch on.
    BigField a = make_field("Gsunday_e_0001", 5, false, "", ex::Conductor::FreePractice), b = make_field("Gsunday_e_0001", 5, true, "", ex::Conductor::FreePractice);
    CHECK(a.race && b.race);
    if (!a.race || !b.race) return;
    run(a, 1800), run(b, 1800);
    CHECK(ex::race_hash(*a.race) == ex::race_hash(*b.race));
}

// An online race (the i.LINK battle's conductor, issue 453) of 32 cars: the CPU cars on the first places, the player and two
// other players behind them past the course's grid.
TEST(big_field_online) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    for (const char* course : {"midfield", "route11"}) {
        BigField f = make_field("Gsunday_e_0001", 29, true, course, ex::Conductor::BattleMP, {}, 2);
        CHECK(f.race != nullptr);
        if (!f.race) continue;
        CHECK(f.race->size() == 32);
        for (const ex::Car& c : f.race->cars()) {
            CHECK(c.laps == 0);
            CHECK(f.race->course().query->lap_length().host() - c.f3e4.host() < 400.0f);
        }
        // As the same places of a single race: every machine of an online race, whatever its own car, builds one grid.
        BigField s = make_field("Gsunday_e_0001", 31, true, course);
        CHECK(s.race != nullptr);
        if (s.race) CHECK(std::abs(s.race->cars()[0].f3e4.host() - f.race->cars()[31].f3e4.host()) < 0.5f);
    }
}

// The course's grid table is measured once for all of a start's cars: every car of a full start stands exactly where a start of
// its own puts it, whichever car's place is made first and whatever start ran before (another course, its reverse, a wet or a
// dirt one, a section, v0.8.0's grid, an online race).
TEST(big_field_grid_measured_once) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    const data::CarDatabase& db = *test::database();
    const data::Event* ev = db.event("Gsunday_e_0001");
    CHECK(ev != nullptr);
    if (!ev) return;
    const std::optional<ex::Equipment> eq = race::exact_equipment(db, race::ExactCarSource{"r34_gtr_v_99"});
    CHECK(eq.has_value());
    if (!eq) return;
    struct Case {
        const char* course;
        ex::MadeGrid made = ex::MadeGrid::On;
        float section = -1; // (its start, a share of the lap)
        ex::Conductor kind = ex::Conductor::SinglePlayer;
    };
    const Case cases[] = {{"midfield"}, {"r_midfield"}, {"midfield", ex::MadeGrid::V080}, {"midfield", ex::MadeGrid::On, 0.3f},
                          {"midfield", ex::MadeGrid::On, 0.7f}, {"midfield", ex::MadeGrid::On, -1, ex::Conductor::BattleMP},
                          {"trialmt"}, {"smtnorth"}, {"route5"}, {"midfield"}};
    std::vector<ex::StartRace> races;
    std::vector<std::shared_ptr<const ex::RaceCourse>> courses;
    for (const Case& c : cases) {
        const Volume::Entry* e = test::test_disc()->volume().find("courses/US/" + std::string(c.course));
        if (!e) std::printf("  no course %s\n", c.course);
        CHECK(e != nullptr);
        if (!e) return;
        courses.push_back(ex::RaceCourse::load(test::test_disc()->volume().read(*e), *test::program()));
        const ex::RaceCourse& k = *courses.back();
        ex::StartRace r;
        r.db = &db, r.course = k.query.get(), r.ai = &k.ai, r.sets = &k.sets, r.data = test::program().get();
        r.rules = ex::race_config(ev->bytes), r.category = race::exact_course_category(db, c.course), r.kind = c.kind;
        r.wear = ex::wear_params(r.rules, *test::program(), false);
        r.made_grid = c.made, r.walls = k.collision.get();
        r.section = c.section >= 0, r.section_start = ex::F(c.section * k.query->lap_length().host());
        races.push_back(r);
    }
    auto start = [&](const ex::StartRace& r, std::span<const int> slots) {
        std::vector<ex::StartEntry> entries;
        for (const int s : slots) entries.emplace_back().eq = *eq, entries.back().grid_slot = s;
        return ex::start_cars(r, entries).records;
    };
    // The record's place: the car's position and axes, its road segment, its race progress.
    auto same_place = [](const ex::Record& a, const ex::Record& b) {
        ex::Car x{}, y{};
        ex::load_image(x, a.data()), ex::load_image(y, b.data());
        auto same = [](const ex::Vec3& u, const ex::Vec3& v) { return u.x.bits == v.x.bits && u.y.bits == v.y.bits && u.z.bits == v.z.bits; };
        return same(x.pos, y.pos) && same(x.fwd, y.fwd) && x.road_seg == y.road_seg && x.f3e4.bits == y.f3e4.bits;
    };
    std::vector<int> up(ex::kMaxCars), down;
    for (size_t s = 0; s < up.size(); ++s) up[s] = int(s);
    down.assign(up.rbegin(), up.rend());
    std::vector<std::vector<ex::Record>> alone;
    for (const ex::StartRace& r : races) {
        alone.emplace_back();
        for (const int s : up) alone.back().push_back(start(r, std::span(&s, 1))[0]);
    }
    for (size_t c = 0; c < races.size(); ++c) {
        const std::vector<ex::Record> a = start(races[c], up), b = start(races[c], down);
        int off = 0;
        for (size_t s = 0; s < up.size(); ++s)
            off += !same_place(a[s], alone[c][s]) || !same_place(b[up.size() - 1 - s], alone[c][s]);
        if (off) std::printf("  case %zu (%s): %d places differ from a start of their own\n", c, cases[c].course, off);
        CHECK(off == 0);
    }
    // The first made place follows this course's own last one, which the start reads from the course file: a table measured for
    // another start would put it elsewhere on the lap (as v0.8.0's grid does on some courses, this one too).
    for (size_t c = 0; c < races.size(); ++c) {
        if (races[c].section || races[c].made_grid == ex::MadeGrid::V080) continue;
        const float lap = races[c].course->lap_length().host();
        auto behind = [&](size_t slot) {
            ex::Car x{};
            ex::load_image(x, alone[c][slot].data());
            return lap - x.f3e4.host();
        };
        const size_t table = races[c].course->grid().size();
        float last = 0;
        for (size_t s = 0; s < table; ++s) last = std::max(last, behind(s));
        const float gap = behind(table) - last;
        std::printf("  case %zu (%s): the first made place %.1f m behind the course's last\n", c, cases[c].course, double(gap));
        CHECK(gap > 5 && gap < 10); // (6 to 8 m along the line; the checkpoints it is read from do not all stand square to it)
    }
    // (the cases are not all one grid)
    for (size_t c = 1; c + 1 < races.size(); ++c)
        if (cases[c].kind == ex::Conductor::SinglePlayer) CHECK(!same_place(alone[c].back(), alone[0].back()));
}

// A held vertex on the other car must let go too. At exit, crossing outlines can
// overlap even with every vertex outside. A small sideways gap then suffices.
TEST(big_field_pit_exit) {
    namespace cx = sim::collide::exact;
    using ex::F;
    std::vector<cx::Body> bodies(2);
    for (int i = 0; i < 2; ++i) {
        auto& b = bodies[size_t(i)];
        cx::build(b, F(2.f), F(2.f), F(1.6f), F(1200.f), F(200.f), i);
        b.dt_in = F(1.f / 60.f);
        b.enabled = true;
    }
    cx::pair_tables(bodies);
    auto& a = bodies[0];
    auto& b = bodies[1];
    a.pit_lane = true;
    b.p[0].flags = 2;
    b.p[0].other = 0;
    b.ch = F(1.5707963f);
    cx::step_all(bodies);
    CHECK(!a.enabled && b.enabled && !(b.p[0].flags & 2));
    a.pit_lane = false;
    cx::step_all(bodies);
    CHECK(a.pit_ghost && !a.enabled && !a.car_hit && !b.car_hit);
    b.have_points = false;
    b.cx = F(2.9f); // inside the radius sum, clear of the actual outlines
    cx::step_all(bodies);
    CHECK(!a.pit_ghost && a.enabled);
    a.ghost = a.pit_lane = true;
    cx::step_all(bodies);
    a.pit_lane = false;
    cx::step_all(bodies);
    CHECK(!a.pit_ghost && !a.enabled);
}

TEST(big_field_pit_rules) {
    if (!test::any_region::database() || !test::any_region::program()) SKIP("needs GT3R_DISC");
    for (const int opponents : {5, 6}) {
        BigField f = make_field("Gsunday_e_0001", opponents, true, "midfield");
        if (!f.race) return;
        auto& player = const_cast<ex::Car&>(f.race->cars()[0]);
        player.x535 = 8;
        player.driver_kind = 2;
        CHECK(!f.field->pit_ghost(-1)); // requested and approaching, still on track
        player.x535 |= 0x10;
        for (auto& g : player.g) g.flags = 0, g.miss = 0;
        for (auto& g : player.g) {
            CHECK(!f.field->pit_ghost(-1));
            g.flags = 3; // wet pit pavement
        }
        CHECK(f.field->pit_ghost(-1) == (opponents > 5));
        player.g[2].miss = 1; // a missed query can retain the previous flags
        CHECK(!f.field->pit_ghost(-1));
        player.x535 = 0;
        player.driver_kind = 3;
        CHECK(f.field->pit_ghost(-1) == (opponents > 5));
        player.driver_kind = 0;
        auto& a = const_cast<ex::Car&>(f.race->cars()[1]);
        auto& b = const_cast<ex::Car&>(f.race->cars()[size_t(opponents)]);
        a.driver_kind = b.driver_kind = 3;
        a.hold = b.hold = 100;
        b.pos = a.pos;
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1).none() == (opponents == 5));
        if (opponents == 5) continue;
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1)[5]); // same hold, lower index wins
        CHECK(race::exact_hidden_pit_opponents(*f.field, 5)[0]);
        b.hold = 50;
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1)[0]);
        b.hold = 0, b.driver_kind = 2;
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1)[5]);
        b.driver_kind = 4;
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1)[0]);
        CHECK(race::exact_hidden_pit_opponents(*f.field, 0)[5]);
        b.pos.x = a.pos.x + ex::F(10.f);
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1).none());
        b.pos = a.pos, b.pit_box = 3;
        CHECK(race::exact_hidden_pit_opponents(*f.field, -1).none());
        const auto rec = race::exact_recording(*f.field);
        CHECK(rec && rec->pit_ghosting);
        if (!rec) return;
        auto legacy = *rec;
        legacy.pit_ghosting = false;
        const auto* setup = race::exact_setup_of(*f.field);
        ex::ExactRace old(legacy.setup(*setup->data, *setup->db, setup->course));
        old.cars()[0].x535 |= 0x10;
        for (auto& g : old.cars()[0].g) g.flags = 1, g.miss = 0;
        CHECK(!old.in_ghost_zone(0));
        auto state = ex::capture_exact_snapshot(*f.race);
        state.bodies[1].enabled = false;
        state.bodies[1].pit_ghost = true;
        const auto saved = ex::parse_exact_snapshot(ex::encode_exact_snapshot(state, 0, 0));
        CHECK(saved.state.bodies[1].pit_ghost && !saved.state.bodies[1].enabled);
    }
}

TEST(big_field_pit_online) {
    if (!test::any_region::database() || !test::any_region::program()) SKIP("needs GT3R_DISC");
    BigField f = make_field("Gsunday_e_0001", 5, true, "midfield", ex::Conductor::BattleMP, {}, 1);
    if (!f.race) return;
    race::RemoteCar::Pose pose;
    ex::Car remote = f.race->cars()[6];
    pose.car = &remote;
    auto& player = const_cast<ex::Car&>(f.race->cars()[0]);
    const auto snapshot = [&] { return race::make_snapshot(*f.race, 0, {}, 0, 0, 0, nullptr, 0); };
    player.x535 |= 0x10;
    for (auto& g : player.g) g.flags = 1, g.miss = 0;
    player.g[3].flags = 0;
    CHECK(!snapshot().pit_surface);
    player.g[3].flags = 1;
    CHECK(snapshot().pit_surface);
    const auto before = player.vel.x;
    f.field->apply_player_impulse(0, 0, 12000, 0);
    CHECK(before == player.vel.x);
    player.x535 &= 0xEF;
    remote.x535 |= 0x10;
    for (auto& g : remote.g) g.flags = 0, g.miss = 0;
    remote.g[0].flags = 1;
    f.field->set_remote_pose(5, pose);
    CHECK(!f.field->pit_ghost(5)); // prediction alone has just one wheel in
    pose.pit_surface = true;
    f.field->set_remote_pose(5, pose);
    CHECK(f.field->pit_ghost(5) && !f.field->opponent_ghost(5));
    run(f, 1);
    CHECK(f.race->bodies()[6].pit_ghost && !f.race->bodies()[6].enabled);
    pose.pit_surface = false;
    f.field->set_remote_pose(5, pose);
    run(f, 1);
    CHECK(f.race->bodies()[6].pit_ghost); // the same wheel on exit keeps contact off
    remote.x535 &= 0xEF;
    remote.g[0].flags = 0;
    f.field->set_remote_pose(5, pose);
    run(f, 1);
    CHECK(!f.field->pit_ghost(5) && f.race->bodies()[6].enabled);
}

// The pit boxes: a stop line has boxes for six cars; a bigger field's other cars share them (but the player's), so every car
// sent in for tyres gets its stop and leaves the lane. A field of six keeps its own boxes.
TEST(big_field_pit_stops) {
    if (!test::any_region::database() || !test::any_region::program()) SKIP("needs GT3R_DISC");
    BigField f = make_field("Gsunday_e_0001", 31, true, "midfield");
    CHECK(f.race != nullptr);
    if (!f.race) return;
    const std::span<const ex::Car> cars = f.race->cars();
    const int boxes = int(f.race->course().ai.lines[4].size()) - 6;
    for (size_t i = 0; i < cars.size(); ++i) {
        if (int(i) < boxes) CHECK(cars[i].pit_box == boxes + 2 - int(i));
        else CHECK(cars[i].pit_box >= 3 && cars[i].pit_box < cars[0].pit_box);
    }
    const int hz = ex::steps_per_second(cars.front().behaviour);
    run(f, hz * 45);
    std::vector<bool> stopped(cars.size(), false);
    for (size_t i = 1; i < cars.size(); ++i) { // (every CPU car asks for its pit stop, a wheel to be changed)
        ex::Car& c = const_cast<ex::Car&>(cars[i]);
        c.x535 = u8(c.x535 | 8);
        for (ex::Wheel& w : c.w) w.x28 = 1;
    }
    bool shared = false;
    int contacts = 0, boundary = 0;
    std::array<bool, 32> protected_car{};
    for (int k = 0; k < hz * 220; ++k) {
        // Collision uses the wheel queries from the previous step. A partial entry is still solid.
        for (size_t i = 0; i < cars.size(); ++i) protected_car[i] = f.race->in_ghost_zone(i) || cars[i].hold;
        run(f, 1);
        if (!shared && race::exact_hidden_pit_opponents(*f.field, -1).any()) shared = true;
        for (const auto& hit : f.race->car_contacts()) {
            const auto a = size_t(hit.struck), b = size_t(hit.striker);
            if (protected_car[a] || protected_car[b]) ++contacts;
            if ((cars[a].x535 | cars[b].x535) & 0x10) ++boundary;
        }
        for (size_t i = 1; i < cars.size(); ++i) stopped[i] = stopped[i] || cars[i].hold != 0;
    }
    std::printf("  %d protected contacts, %d touching pit pavement, %td stops\n", contacts, boundary,
                std::count(stopped.begin(), stopped.end(), true));
    CHECK(shared);
    CHECK(contacts == 0);
    for (size_t i = 1; i < cars.size(); ++i) {
        if (!stopped[i]) std::printf("  car %zu had no stop\n", i);
        CHECK(stopped[i]);
        CHECK(cars[i].driver_kind < 2 || cars[i].driver_kind > 4); // (out of the lane again)
    }
}

// A race record of a big field: its cars and the made grid survive the file.
TEST(big_field_race_record) {
    ex::RaceRecord r;
    r.entries.resize(20);
    for (size_t i = 0; i < r.entries.size(); ++i) r.entries[i].grid_slot = int(i), r.entries[i].eq.car = 0x1000 + i;
    r.pads.assign(r.entries.size(), {});
    for (const ex::MadeGrid made : {ex::MadeGrid::Off, ex::MadeGrid::V080, ex::MadeGrid::On}) {
        r.made_grid = made, r.field_traffic = made == ex::MadeGrid::On;
        const Bytes file = r.serialize();
        CHECK(file[4] == ex::RaceRecord::kVersion);
        const ex::RaceRecord y = ex::RaceRecord::parse(file);
        CHECK(y.entries.size() == 20 && y.made_grid == made && y.field_traffic == r.field_traffic);
        CHECK(y.entries[19].grid_slot == 19 && y.entries[19].eq.car == 0x1000 + 19);
        if (!r.field_traffic) continue;
        Bytes old = file; // version 10: no traffic byte before the final hash, so GT3's drivers
        old[4] = 10, old.erase(old.end() - 9);
        CHECK(!ex::RaceRecord::parse(old).field_traffic);
        CHECK(!y.pit_ghosting);
        r.pit_ghosting = true;
        const auto current = r.serialize();
        CHECK(current[4] == ex::RaceRecord::kPitVersion);
        CHECK(ex::RaceRecord::parse(current).pit_ghosting);
        CHECK(ex::RaceRecord::parse(current).serialize() == current);
    }
}

// RaceSetup::field_traffic: six cars race the same with it and without, to the last bit; seven do not.
TEST(big_field_traffic) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    for (const int opponents : {5, 6}) {
        const BigField f = make_field("Gsunday_e_0001", opponents, true);
        CHECK(f.race != nullptr);
        if (!f.race) continue;
        const std::shared_ptr<const ex::RaceRecord> record = race::exact_recording(*f.field);
        CHECK(record != nullptr && record->field_traffic);
        if (!record) continue;
        const Volume& v = test::test_disc()->volume();
        const Bytes file = v.read(*v.find("courses/US/" + record->course));
        u64 hash[2];
        for (const bool on : {false, true}) {
            ex::RaceSetup s = record->setup(*test::program(), *test::database(), ex::RaceCourse::load(file, *test::program()));
            s.field_traffic = on;
            ex::ExactRace race(s);
            race.start_countdown();
            const std::vector<ex::PadFrame> pads(race.size());
            for (int k = 0; k < 60 * 90; ++k) race.step(pads);
            hash[on] = ex::race_hash(race);
        }
        CHECK((hash[0] == hash[1]) == (opponents == 5));
    }
}

TEST(mod_event_race_record) {
    ex::RaceRecord r;
    r.entries.resize(2);
    r.pads.resize(2);
    auto plain = r.serialize();
    CHECK(plain[4] == ex::RaceRecord::kVersion);
    CHECK(!ex::RaceRecord::parse(plain).behavior);
    std::string error;
    r.behavior = rules::read(IniDocument::parse("[car2]\ndriver=Two\nballast_kg=50\n"), "", error);
    auto encoded = r.serialize();
    CHECK(encoded[4] == ex::RaceRecord::kEventVersion);
    const auto copy = ex::RaceRecord::parse(encoded);
    CHECK(copy.behavior && copy.behavior->cars[1].driver == "Two" && copy.behavior->cars[1].ballast_kg == 50);
    CHECK(copy.serialize() == encoded);
    r.pit_ghosting = true;
    const auto shared = ex::RaceRecord::parse(r.serialize());
    CHECK(shared.pit_ghosting && shared.behavior && shared.serialize() == r.serialize());
    r.pit_ghosting = false;
    r.behavior.reset();
    CHECK(r.serialize() == plain);
}

TEST(mod_event_race_service_replay_and_suspend) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    std::string error;
    auto def = data::parse_mod_event(R"(
[event]
title = Two stints
[field]
opponents = r34_gtr_v_99
[race1]
course = midfield
laps = 2
grid = listed
[race1.rules]
mandatory_stops = 1
[race1.car2]
driver = One
relief = Two
change_at = 1
ballast_kg = 45
penalty_s = 3
relief_speed_pct = 92
[race1.corner1]
from_m = 80
to_m = 500
speed_pct = 94
brake_pct = 110
edge_cm = 30
kerb_pct = 50
care_pct = 125
)", "stints_test", &error);
    CHECK(def && def->races.front().wear == 1);
    if (!def) return;
    CHECK(data::add_mod_event(*test::database(), *def, &error));
    test::database()->rebuild();
    const auto label = data::mod_event_series("", def->id) + "_0001";
    auto live = make_field(label, 1, true);
    if (!live.race) return;
    auto online = make_field(label, 1, true, "", ex::Conductor::BattleMP, {}, 1);
    CHECK(online.race && !online.race->behavior());
    const auto& race = *live.race;
    CHECK(race.behavior() && race.penalty(1) == 3);
    if (!race.behavior()) return;
    CHECK(std::abs(race.cars()[1].p.mass.host() - race.cars()[0].p.mass.host() - 45) < .1);
    for (int frame = 0; frame < 60 * 200 && race.steward(1).stops == 0; ++frame) run(live, 1);
    CHECK(race.steward(1).stops == 1 && race.steward(1).servicing);
    CHECK(race.behavior()->driver(1, race.steward(1).stops) == "Two");
    auto record = race::exact_recording(*live.field);
    CHECK(record && record->behavior);
    if (!record) return;
    const auto saved = ex::RaceRecord::parse(record->serialize());
    const auto& volume = test::test_disc()->volume();
    const auto* e = volume.find("courses/US/midfield");
    if (!e) return;
    const auto setup = saved.setup(*test::program(), *test::database(), ex::RaceCourse::load(volume.read(*e), *test::program()));
    ex::ExactRace replay(setup);
    ex::RacePlayback playback(&saved);
    while (playback.step(replay)) {}
    CHECK(ex::race_hash(replay) == ex::race_hash(race));
    const auto bytes = ex::encode_exact_snapshot(ex::capture_exact_snapshot(race), saved.frames, ex::race_hash(race));
    const auto loaded = ex::parse_exact_snapshot(bytes);
    CHECK(loaded.feature_flags & ex::suspend::kFeatureEventRules);
    ex::ExactRace resume(setup);
    ex::install_exact_snapshot(resume, loaded.state);
    CHECK(ex::race_hash(resume) == ex::race_hash(race));
    for (int i = 0; i < 360; ++i) {
        replay.step({});
        resume.step({});
    }
    CHECK(ex::race_hash(resume) == ex::race_hash(replay));
    CHECK(resume.steward(1).stops == 1);
}

// A mod event race's tire_wear_scale: its race runs on the wear curve the player's own Tire wear multiplier of the same
// factor gives (race::apply_wear_x), recorded for its replay; the same race without one keeps its own rules.
TEST(mod_event_race_tire_wear_scale) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    std::string error;
    std::vector<std::string> warnings;
    const char* text = R"(
[event]
title = Worn tires
[field]
opponents = r34_gtr_v_99
[race1]
course = midfield
laps = 2
tire_wear_scale = 2x
fuel_usage_scale = 4x
[race2]
course = midfield
laps = 2
)";
    auto def = data::parse_mod_event(text, "wear_scale_test", &error, &warnings);
    CHECK(def && def->races.size() == 2);
    if (!def || def->races.size() != 2) return;
    CHECK(def->races[0].tire_wear_scale == 2 && def->races[0].fuel_usage_scale == 4 && def->races[1].tire_wear_scale == 0);
    warnings.clear();
    CHECK(data::add_mod_event(*test::database(), *def, &error, &warnings));
    CHECK(std::any_of(warnings.begin(), warnings.end(), [](const std::string& w) { return w.find("fuel_usage_scale") != w.npos; }));
    test::database()->rebuild();
    const std::string series = data::mod_event_series("", def->id);
    auto rules_of = [](const std::string& label) -> std::optional<ex::RaceConfig> {
        auto f = make_field(label, 1, true);
        if (!f.race) return std::nullopt;
        auto record = race::exact_recording(*f.field);
        if (!record) return std::nullopt;
        return record->rules;
    };
    const auto scaled = rules_of(series + "_0001"), plain = rules_of(series + "_0002");
    CHECK(scaled && plain);
    if (!scaled || !plain) return;
    const data::Event* own = test::database()->event(series + "_0002");
    CHECK(own != nullptr);
    if (!own) return;
    ex::RaceConfig expected = ex::race_config(own->bytes);
    CHECK(*plain == expected);
    race::apply_wear_x(expected, 2, *test::database());
    CHECK(*scaled == expected && (*scaled)[0x2C] != 0);
}

// A point-to-point section (issue 707): the grid behind its start on the racing line, apart and close to it; the CPU cars
// finish at its finish, each once, with their time from the green light, ahead of the cars still racing; the start line on
// the way (a section over it) counts no lap and ends nothing.
TEST(point_to_point_section) {
    if (!test::database() || !test::program()) SKIP("needs GT3R_DISC");
    struct Case {
        float start, finish;
    };
    for (const Case s : {Case{0.3f, 0.6f}, Case{0.85f, 0.15f}}) {
        BigField f = make_field("Gsunday_e_0001", 7, true, "", ex::Conductor::SinglePlayer, {}, 0, s.start, s.finish);
        CHECK(f.race != nullptr);
        if (!f.race) continue;
        const std::span<const ex::Car> cars = f.race->cars();
        const ex::RaceFlowInputs& in = f.race->flow_inputs();
        CHECK(in.section);
        const float lap = in.course->lap_length().host(), start = s.start * lap;
        float closest = 1e9f;
        for (size_t i = 0; i < cars.size(); ++i) {
            const float d = ex::section_distance(cars[i], in.course->lap_length()).host();
            std::printf("  section %.2f..%.2f: car %zu %.0f m behind the start\n", double(s.start), double(s.finish), i,
                        double(start - d));
            CHECK(d < start && start - d < 150.0f);
            for (size_t j = i + 1; j < cars.size(); ++j)
                closest = std::min(closest, std::hypot(cars[i].pos.x.host() - cars[j].pos.x.host(),
                                                       cars[i].pos.y.host() - cars[j].pos.y.host()));
        }
        CHECK(closest > 2.5f);
        // The screen's lap crossings: one per CPU car (opponent 0 up; the player's car, -1, stands), its finish, with its run's
        // time (the start line on the way none).
        std::vector<int> line_crossings(cars.size() - 1);
        for (int k = 0; k < 60 * 240; ++k) {
            run(f, 1);
            for (const race::RaceField::CarCrossing& x : f.field->last_crossings())
                if (x.crossing.line) {
                    const bool opponent = x.car >= 0 && size_t(x.car) < line_crossings.size();
                    CHECK(opponent);
                    if (opponent) ++line_crossings[size_t(x.car)];
                    CHECK(x.crossing.lap == 0 && x.crossing.split_ms > 0);
                }
        }
        CHECK((line_crossings == std::vector<int>(cars.size() - 1, 1)));
        int finished = 0;
        for (size_t i = 1; i < cars.size(); ++i)
            if (cars[i].finished != 0) {
                ++finished;
                CHECK(cars[i].x530 > 0 && f.field->opponent_lap_count(int(i) - 1) == 2);
            }
        std::printf("  section %.2f..%.2f: %d of %zu CPU cars finished\n", double(s.start), double(s.finish), finished,
                    cars.size() - 1);
        CHECK(finished == int(cars.size()) - 1);
        // The player's car stood: not finished, ranked last.
        CHECK(cars[0].finished == 0 && f.race->order()[cars.size() - 1] == 0);
    }
}

// A race record keeps its section.
TEST(point_to_point_race_record) {
    ex::RaceRecord r;
    r.entries.resize(2);
    r.pads.assign(r.entries.size(), {});
    r.section = true, r.section_start = 0.85f, r.section_finish = 0.15f;
    const ex::RaceRecord y = ex::RaceRecord::parse(r.serialize());
    CHECK(y.section && y.section_start == 0.85f && y.section_finish == 0.15f);
    r.section = false;
    CHECK(!ex::RaceRecord::parse(r.serialize()).section);
}

// The HUD's place past GT3's twelve strings, made of the same glyphs.
TEST(big_field_rank_ordinal) {
    CHECK(race::rank_ordinal(1) == "1st" && race::rank_ordinal(2) == "2nd" && race::rank_ordinal(3) == "3rd");
    CHECK(race::rank_ordinal(11) == "11th" && race::rank_ordinal(12) == "12th" && race::rank_ordinal(13) == "13th");
    CHECK(race::rank_ordinal(21) == "21st" && race::rank_ordinal(22) == "22nd" && race::rank_ordinal(23) == "23rd");
    CHECK(race::rank_ordinal(31) == "31st" && race::rank_ordinal(32) == "32nd");
}
