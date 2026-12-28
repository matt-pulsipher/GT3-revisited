// Player-made GT Mode events (game/data/mod_events.h, game/gt_mode_events_menu.cpp) and the .zip the
// Event creator exports (vfs/mod_archive.h write_zip). Synthetic tests run everywhere; the disc tests
// need $GT3R_DISC (NTSC-U).

#include "test_framework.h"

#include "base/file.h"
#include "base/game_random.h"
#include "disc/volume.h"
#include "formats/menu/mbl.h"
#include "formats/png_writer.h"
#include "formats/text/charset.h"
#include "game/data/car_database.h"
#include "game/data/mod_events.h"
#include "game/gt_mode.h"
#include "game/gt_mode_mods.h"
#include "game/gt_parts.h"
#include "race/exact_setup.h"
#include "sim/exact/params_build.h"
#include "race/pool_draw.h"
#include "race/results.h"
#include "menu/flow/menu_set.h"
#include "vfs/mod_archive.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <set>

using namespace gt3r;
using namespace gt3r::test;

namespace {

const char* kChampionship = R"(
[event]
title = Hot Hatch Cup      ; a comment
description = Three rounds for front-wheel-drive hatchbacks.
picture = pictures/hatch.png
icon = pictures/hatch_icon.png
league = r/beginner/beginner
championship = yes
prizes = 5000, 3000, 2000, 1000, 500, 250
bonus = 10000
prize_car = r34_gtr_v_99

[entry]
license = ib
drivetrain = ff
aspiration = na
cars = stock
allowed = vitz_euro_00, demio_glx_00, no_such_car_here

[field]
opponents = vitz_euro_00:{VITZ2}, mira_tr_xx_avar_97, demio_glx_00:0:1   ; (a third field, from older files, is ignored)

[race1]
course = trialmt
laps = 2
[race2]
course = midfield
laps = 3
skill = hard
catch_up = off
[race3]
course = rome
laps = 4
catch_up = on
grid = listed
place = 2
)";

const char* kSingles = R"(
[event]
title = Sunday Sprint
league = r/nowhere/nowhere
prizes = 2000, 1000, 500, 0, 0, 0
prize_car = vitz_euro_00

[field]
opponents = vitz_euro_00:0:0, mira_tr_xx_avar_97:0:0, tune:hot_vitz, sun_e_demio_glx_00, sun_e_beetle_20_00, demio_glx_00

[tune:hot_vitz]
car = vitz_euro_00
parts = sus_racing, muf_racing, wtr_3, tir_soft, no_such_part

[race1]
course = super
laps = 1
cars = 3
[race2]
course = trialmt
laps = 1
opponents = r34_gtr_v_99:{R34_1}, no_such_car_here:0
)";

bool write_text(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    return write_host_file(p.generic_string(), ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

} // namespace

TEST(mod_event_starting_places_keep_entry_ids) {
    CHECK(data::mod_event_places(0, 0) == std::vector<int>{0});
    CHECK(data::mod_event_places(3, 0) == (std::vector<int>{3, 0, 1, 2}));
    CHECK(data::mod_event_places(3, 7) == (std::vector<int>{3, 0, 1, 2}));
    CHECK(data::mod_event_places(5, 3) == (std::vector<int>{2, 0, 1, 3, 4, 5}));
    CHECK(data::mod_event_places(31, 1).back() == 31);
}

// The files with colour ids in place of their {NAME}s.
std::string with_colors(std::string text, u32 vitz2, u32 r34_1) {
    auto put = [&](const std::string& key, u32 v) {
        if (size_t i = text.find(key); i != std::string::npos) text.replace(i, key.size(), std::to_string(v));
    };
    put("{VITZ2}", vitz2);
    put("{R34_1}", r34_1);
    return text;
}

TEST(mod_event_parse) {
    std::string err;
    std::vector<std::string> warns;
    const std::string champ = with_colors(kChampionship, 1234, 77), singles = with_colors(kSingles, 1234, 77);
    auto d = data::parse_mod_event(champ, "hatch", &err, &warns);
    CHECK(d.has_value());
    if (!d) return;
    CHECK(d->id == "hatch" && d->title == "Hot Hatch Cup" && d->picture == "pictures/hatch.png" && d->icon == "pictures/hatch_icon.png");
    CHECK(d->league == "r/beginner/beginner" && d->championship);
    CHECK(d->prizes[0] == 5000 && d->prizes[5] == 250 && d->bonus == 10000 && d->prize_cars.size() == 1 &&
          d->prize_cars[0].car == "r34_gtr_v_99" && d->prize_cars[0].paint == -1); // (a file before the roulette: prize_car)
    CHECK(d->license == 3 && d->drivetrain == 1 && d->aspiration == 1 && d->car_class == 3);
    CHECK(d->allowed.size() == 3 && d->allowed[1] == "demio_glx_00");
    CHECK(d->field.size() == 3 && d->field[0].color == 1234 && d->field[1].label == "mira_tr_xx_avar_97");
    CHECK(d->field[1].color == 0xFFFFFFFFu && d->field[2].color == 0);
    CHECK(d->races.size() == 3 && d->races[2].course == "rome" && d->races[2].laps == 4);
    CHECK(d->races[0].skill == -1 && d->races[1].skill == 2);
    CHECK(d->races[0].catch_up == -1 && d->races[1].catch_up == 0 && d->races[2].catch_up == 1);
    CHECK(d->races[0].grid == 0 && d->races[0].place == 0 && d->races[2].grid == 1 && d->races[2].place == 2);
    CHECK(warns.empty());
    // What the creator writes reads back the same.
    auto again = data::parse_mod_event(data::format_mod_event(*d), "hatch", &err);
    CHECK(again.has_value());
    if (again) {
        CHECK(again->title == d->title && again->description == d->description && again->league == d->league);
        CHECK(again->picture == d->picture && again->icon == d->icon);
        CHECK(again->prizes == d->prizes && again->bonus == d->bonus && again->prize_cars.size() == 1 &&
              again->prize_cars[0].car == "r34_gtr_v_99");
        CHECK(again->license == d->license && again->drivetrain == d->drivetrain && again->car_class == d->car_class);
        CHECK(again->allowed == d->allowed);
        CHECK(again->field.size() == 3 && again->field[2].label == "demio_glx_00" && again->field[0].color == 1234 &&
              again->field[1].color == 0xFFFFFFFFu);
        CHECK(again->races.size() == 3 && again->races[1].laps == 3 && again->races[1].skill == 2 && again->races[0].skill == -1);
        CHECK(again->races[0].catch_up == -1 && again->races[1].catch_up == 0 && again->races[2].catch_up == 1);
        CHECK(again->races[0].grid == 0 && again->races[0].place == 0 && again->races[2].grid == 1 && again->races[2].place == 2);
    }
    // A race of its own lineup, its place "last" by default.
    auto s = data::parse_mod_event(singles, "sprint", &err);
    CHECK(s && !s->championship && s->races[1].opponents.size() == 2 && s->races[1].opponents[0].color == 77);
    CHECK(s && s->picture.empty() && s->icon.empty() && data::format_mod_event(*s).find("icon") == std::string::npos);
    // Unknown words are warnings; no race is an error.
    warns.clear();
    CHECK(data::parse_mod_event("[event]\ntitle = x\n[entry]\nlicense = q\n[race1]\ncourse = rome\n", "x", &err, &warns));
    CHECK(warns.size() == 1);
    CHECK(!data::parse_mod_event("[event]\ntitle = x\n", "x", &err) && !err.empty());
    // A race's count of opponents: none without `cars` (as many as the pool has), 0 the player alone; both read back.
    auto solo = data::parse_mod_event("[event]\ntitle = x\n[race1]\ncourse = rome\ncars = 0\n[race2]\ncourse = rome\n", "x", &err);
    CHECK(solo && solo->races.size() == 2 && solo->races[0].cars == 0 && solo->races[1].cars == -1);
    if (solo) {
        auto back = data::parse_mod_event(data::format_mod_event(*solo), "x", &err);
        CHECK(back && back->races.size() == 2 && back->races[0].cars == 0 && back->races[1].cars == -1);
    }
}

TEST(mod_event_series_names) {
    CHECK(data::mod_event_series("my_events", "hatch_cup") == "Xmy_events_hatch_cup");
    CHECK(data::mod_event_series("My Mod", "Cup-1") == "Xmy_mod_cup_1");
    const std::string a = data::mod_event_series("a_very_long_mod_name_for_events", "an_even_longer_event_file_name");
    const std::string b = data::mod_event_series("a_very_long_mod_name_for_events", "an_even_longer_event_file_name_2");
    CHECK(a.size() <= 40 && b.size() <= 40 && a != b && a[0] == data::kModEventPrefix);
}

TEST(write_zip_installs) {
    // The creator's export: a mod folder in a .zip, read back by the Mods screen's installer.
    std::vector<std::pair<std::string, Bytes>> files;
    const std::string ini = "[event]\ntitle = Zip Cup\n[race1]\ncourse = rome\n";
    Bytes picture(5000);
    for (size_t i = 0; i < picture.size(); ++i) picture[i] = u8(i * 7);
    files.emplace_back("zip_cup/mod.ini", Bytes{'[', 'm', 'o', 'd', ']', '\n'});
    files.emplace_back("zip_cup/events/zip_cup.ini", Bytes(ini.begin(), ini.end()));
    files.emplace_back("zip_cup/pictures/zip_cup.png", picture);
    const std::filesystem::path zip = temp_path("zip_cup.zip");
    CHECK(write_host_file(zip.generic_string(), write_zip(files)));
    std::string err;
    std::unique_ptr<ZipArchive> z = ZipArchive::open(zip.generic_string(), &err);
    CHECK(z != nullptr);
    if (!z) return;
    CHECK(z->entries().size() == 3);
    for (size_t i = 0; i < files.size(); ++i) {
        CHECK(z->entries()[i].name == files[i].first);
        std::optional<Bytes> b = z->read_all(z->entries()[i], 1 << 20, &err);
        CHECK(b && *b == files[i].second);
    }
    const std::filesystem::path mods = temp_dir("zip_cup_mods");
    std::optional<ModArchivePlan> plan = plan_mod_install(*z, "zip_cup.zip", mods.generic_string(), &err);
    CHECK(plan && plan->mods.size() == 1 && plan->mods[0].id == "zip_cup");
    if (plan) CHECK(install_mod_archive(*z, *plan, mods.generic_string(), temp_path("zip_cup_stage").generic_string(), nullptr, &err));
    CHECK(std::filesystem::exists(mods / "zip_cup" / "events" / "zip_cup.ini"));
    // A folder with only events/ (no mod.ini) is a mod too.
    const std::filesystem::path bare = temp_path("bare.zip");
    CHECK(write_host_file(bare.generic_string(), write_zip({{"events/cup.ini", Bytes(ini.begin(), ini.end())}})));
    std::unique_ptr<ZipArchive> zb = ZipArchive::open(bare.generic_string(), &err);
    CHECK(zb && plan_mod_install(*zb, "bare.zip", mods.generic_string(), &err).has_value());
}

namespace {

// GT Mode data from the disc with two events in a mod of the test's own, the menus' flow patched as the
// game patches it (the events on their league pages).
struct EventWorld {
    std::shared_ptr<game::GtData> data;
    menu::MblFile flow;
    menu::flow::FileReader read;
    std::string error;
};

u32 g_vitz2 = 0, g_r34_1 = 0; // the colour ids the files name (the Vitz's third paint, the R34's second)

// `extra`: more event files of the mod (name, text), after the championship and the sprint.
EventWorld event_world(Disc& disc, const std::vector<std::pair<std::string, std::string>>& extra = {}) {
    EventWorld w;
    // The game's own file names for the disc's region (paramdb_jp.db ...): a Vfs over it.
    auto vfs = std::make_shared<Vfs>(&disc.volume());
    {
        game::GtData plain;
        plain.load([vfs](const std::string& p) { return vfs->read(p); });
        g_vitz2 = plain.color_id("vitz_euro_00", 2), g_r34_1 = plain.color_id("r34_gtr_v_99", 1);
    }
    const std::filesystem::path mod = temp_dir("mod_events_disc") / "my_events";
    write_text(mod / "events" / "hatch.ini", with_colors(kChampionship, g_vitz2, g_r34_1));
    write_text(mod / "events" / "sprint.ini", with_colors(kSingles, g_vitz2, g_r34_1));
    // The championship's pictures (the sprint has none): a full-screen picture and a strip icon.
    std::filesystem::create_directories(mod / "pictures");
    write_host_file((mod / "pictures" / "hatch.png").generic_string(), encode_png(640, 448, std::vector<u32>(640 * 448, 0xFF0000FFu)));
    write_host_file((mod / "pictures" / "hatch_icon.png").generic_string(), encode_png(204, 108, std::vector<u32>(204 * 108, 0xFF00FF00u)));
    std::string list = "my_events\t" + (mod / "events" / "hatch.ini").generic_string() + "\nmy_events\t" +
                       (mod / "events" / "sprint.ini").generic_string() + "\n";
    for (const auto& [name, text] : extra) {
        write_text(mod / "events" / (name + ".ini"), text);
        list += "my_events\t" + (mod / "events" / (name + ".ini")).generic_string() + "\n";
    }
    menu::flow::FileReader read = [vfs, list](const std::string& p) -> std::optional<Bytes> {
        if (p == Vfs::kModCarsList) return Bytes(list.begin(), list.end());
        return vfs->read(p);
    };
    game::install_mod_menu_patches();
    game::forget_mod_menu_plan();
    w.data = std::make_shared<game::GtData>();
    if (!w.data->load(read)) w.error = w.data->error();
    if (std::optional<Bytes> mb = read("menu/gt_mode.mbl")) {
        w.flow = menu::MblFile::parse(*mb);
        menu::flow::menu_patches().flow("gt_mode", read, w.flow);
    }
    w.read = read;
    return w;
}

const menu::MblPage* page(const menu::MblFile& f, const std::string& name) {
    int i = f.find_page(name);
    return i < 0 ? nullptr : &f.pages[size_t(i)];
}

bool has_item(const menu::MblPage* p, const std::string& name) {
    return p && std::any_of(p->items.begin(), p->items.end(), [&](const menu::MblItem& it) { return it.name == name; });
}

} // namespace

TEST(mod_event_disc_records) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    CHECK(w.error.empty());
    const data::CarDatabase& db = w.data->db;
    CHECK(db.mod_events().size() == 2);
    const data::ModEvent* hatch = db.mod_event("Xmy_events_hatch_0502");
    CHECK(hatch && hatch->champ == "Xmy_events_hatch_0500" && hatch->races.size() == 3);
    const data::ModEvent* sprint = db.mod_event("Xmy_events_sprint_0001");
    CHECK(sprint && sprint->champ.empty() && sprint->races.size() == 2);
    if (!hatch || !sprint) return;
    // A car this disc lacks drops out of the lineup.
    CHECK(sprint->def.races[1].opponents.size() == 1);
    game::GtMode gt(w.data);
    std::optional<game::EventRules> r = gt.rules("Xmy_events_hatch_0502");
    CHECK(r.has_value());
    if (!r) return;
    CHECK(r->course == "midfield" && r->laps == 3 && r->cars == 4);
    CHECK(r->prize[0] == 5000 && r->prize[5] == 300 && r->champ_bonus == 10000); // (stored in hundreds, rounded: 250 -> 300)
    CHECK(r->required_license == 3 && r->drivetrain == 1 && r->aspiration == 1 && r->car_class == 3 && !r->dirt_tires);
    CHECK(r->league == 0);
    CHECK(r->regulation == "Xmy_events_hatch_reg"); // (the cars this disc has: two)
    // A race's skill: the arcade race's driving (event +0x19C .. +0x1B3), else the base race's.
    const data::Event* hard = db.event("AHST0001");
    const data::Event* r2 = db.event("Xmy_events_hatch_0502");
    const data::Event* r1 = db.event("Xmy_events_hatch_0501");
    const data::Event* base = db.event(hatch->def.base.empty() ? "Galtezza_e_0501" : hatch->def.base);
    CHECK(hard && r2 && r1);
    if (hard && r2 && r1) {
        CHECK(std::equal(r2->bytes.begin() + 0x19C, r2->bytes.begin() + 0x1B4, hard->bytes.begin() + 0x19C));
        if (base && r1->bytes.size() >= 0x1B4) {
            const Bytes a(r1->bytes.begin() + 0x19C, r1->bytes.begin() + 0x1B4);
            bool from_base = false;
            for (const data::Event& e : db.events()) // (the loader's base: a G race of the disc)
                if (!e.label.empty() && e.label[0] == 'G' && e.bytes.size() >= 0x1B4 &&
                    Bytes(e.bytes.begin() + 0x19C, e.bytes.begin() + 0x1B4) == a)
                    from_base = true;
            CHECK(from_base);
        }
    }
    // A race's catch-up (the rubber band, event +0x1B7 .. +0x1BC): none, the arcade Normal race's, else the base race's.
    const data::Event* normal = db.event("ANST0001");
    const data::Event* r3 = db.event("Xmy_events_hatch_0503");
    CHECK(normal && r3);
    if (normal && r1 && r2 && r3) {
        CHECK(std::all_of(r2->bytes.begin() + 0x1B7, r2->bytes.begin() + 0x1BD, [](u8 v) { return v == 0; }));
        CHECK(std::equal(r3->bytes.begin() + 0x1B7, r3->bytes.begin() + 0x1BD, normal->bytes.begin() + 0x1B7));
        bool from_base = false; // (race 1: the base race's driving and rubber band, both)
        for (const data::Event& e : db.events())
            if (!e.label.empty() && e.label[0] == 'G' && e.bytes.size() >= 0x1BD &&
                std::equal(e.bytes.begin() + 0x19C, e.bytes.begin() + 0x1B4, r1->bytes.begin() + 0x19C) &&
                std::equal(e.bytes.begin() + 0x1B7, e.bytes.begin() + 0x1BD, r1->bytes.begin() + 0x1B7))
                from_base = true;
        CHECK(from_base);
        CHECK(std::any_of(r3->bytes.begin() + 0x1B7, r3->bytes.begin() + 0x1BD, [](u8 v) { return v != 0; }));
    }
    // Its own lineup: race 2 of the sprint has two cars racing (the player and the R34).
    CHECK(gt.rules("Xmy_events_sprint_0002")->cars == 2);
    CHECK(w.data->result_code("Xmy_events_hatch_0500") && w.data->result_code("Xmy_events_sprint_0002"));
    CHECK(!game::GtMode::gt_mode_code("Xmy_events_sprint_0001")); // (no league, ending or completion counts it)
}

TEST(mod_event_disc_menus) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    std::string map;
    const std::vector<std::string> leagues = game::league_pages(w.flow, &map);
    CHECK(map == "r/r" && leagues.size() >= 5 && leagues.front() == "r/beginner/beginner");
    // The championship on the Beginner League: its item, then its series and entry pages.
    CHECK(has_item(page(w.flow, "r/beginner/beginner"), "Xmy_events_hatch_0500"));
    const menu::MblPage* s = page(w.flow, "r/beginner/xmy_events_hatch");
    CHECK(s && s->back == "r/beginner/beginner");
    CHECK(has_item(s, "Xmy_events_hatch_0500") && has_item(s, "Xmy_events_hatch_0501_info") && has_item(s, "Xmy_events_hatch_0503"));
    CHECK(!has_item(s, "Xmy_events_hatch_0504"));
    if (s)
        for (const menu::MblItem& it : s->items)
            if (it.action == "set_race_code") CHECK(it.link == "r/beginner/xmy_events_hatch_entry");
    CHECK(page(w.flow, "r/beginner/xmy_events_hatch_entry") != nullptr);
    // The other names a league this disc does not have: the Custom Events league, on the race map.
    CHECK(has_item(page(w.flow, "r/custom/custom"), "Xmy_events_sprint_0001"));
    CHECK(has_item(page(w.flow, "r/r"), "custom_events"));
    CHECK(page(w.flow, "r/custom/xmy_events_sprint") != nullptr);
    // GT Mode's catalog sees the championship (start_championship needs it).
    const game::RaceSeries* rs = w.data->catalog.series_for("Xmy_events_hatch_0501");
    CHECK(rs && rs->championship() && rs->races.size() == 3);
}

// The league page's strip shows an event's icon and its flyer the picture; an event without
// either shows neither.
TEST(mod_event_disc_icon) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    menu::flow::MenuSet set(w.read, "gt_mode", "US");
    auto size_of = [](const menu::MenuScene& sc, const menu::Element& e) {
        return e.image && e.image->image < sc.images().size() ? std::make_pair(sc.images()[e.image->image].width, sc.images()[e.image->image].height)
                                                               : std::make_pair(0u, 0u);
    };
    const menu::flow::MenuSet::PageRef lg = set.page("r/beginner/beginner");
    CHECK(lg && lg.flow);
    if (!lg || !lg.flow) return;
    const menu::Element* strip = nullptr;
    for (const menu::Element& e : lg.layout().items)
        if (e.name == "Xmy_events_hatch_0500") strip = &e;
    CHECK(strip && size_of(*lg.scene, *strip) == std::make_pair(204u, 108u));
    if (strip)
        for (const menu::Element& a : strip->alt) CHECK(size_of(*lg.scene, a) == std::make_pair(204u, 108u)); // (its focused look too)
    std::string m;
    for (const menu::MblItem& it : lg.flow->items)
        if (it.name == "Xmy_events_hatch_0500") m = it.str40;
    bool flyer = false;
    for (const menu::Layer& l : lg.layout().layers)
        if (l.name == m)
            for (const std::vector<menu::Element>* v : {&l.elements, &l.widgets})
                for (const menu::Element& e : *v)
                    if (e.image && e.w >= 600 && e.h >= 400) flyer = size_of(*lg.scene, e) == std::make_pair(640u, 448u);
    CHECK(!m.empty() && flyer);
    // The sprint (Custom Events): no picture, no icon.
    const menu::flow::MenuSet::PageRef cu = set.page("r/custom/custom");
    CHECK(cu);
    if (cu)
        for (const menu::Element& e : cu.layout().items)
            if (e.name == "Xmy_events_sprint_0001") CHECK(!e.image);
}

TEST(mod_event_disc_results) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    game::GtMode gt(w.data);
    const float completion = gt.completion();
    // The championship's field is drawn from its pool as a disc championship's: every car of it, in the
    // draw's order; each in its entry's paint (the Vitz's third; the others' drawn at the race start).
    CHECK(gt.start_championship("Xmy_events_hatch_0501"));
    const game::Championship& ch = gt.state().championship;
    std::vector<std::string> field = ch.entrants;
    std::sort(field.begin(), field.end());
    CHECK(field == std::vector<std::string>({"demio_glx_00", "mira_tr_xx_avar_97", "vitz_euro_00"}));
    const std::vector<int> paints = gt.pool_paints("Xmy_events_hatch_0501", ch.entrants);
    CHECK(paints.size() == 3);
    for (size_t i = 0; i < paints.size() && i < ch.entrants.size(); ++i)
        CHECK(paints[i] == (ch.entrants[i] == "vitz_euro_00" ? 2 : -1));
    // A race with its own lineup draws it the same way, its paint with it.
    std::vector<int> drawn;
    CHECK(gt.pick_opponents("Xmy_events_sprint_0002", "go_race", race_info_random(), &drawn) == std::vector<std::string>({"r34_gtr_v_99"}));
    CHECK(drawn == std::vector<int>({1}));
    const s64 credits = gt.state().credits;
    game::Award a;
    for (int round = 0; round < 3; ++round) a = gt.record_round(0, {0, 1, 2, 3});
    CHECK(a.championship_over && a.champion && a.bonus == 10000);
    CHECK(gt.state().credits == credits + 3 * 5000 + 10000);
    CHECK(a.new_cars.size() == 1);
    if (!a.new_cars.empty()) CHECK(gt.state().garage[size_t(a.new_cars[0])].car == "r34_gtr_v_99");
    CHECK(gt.state().best_position("Xmy_events_hatch_0500") == 0);
    // Once only.
    CHECK(gt.start_championship("Xmy_events_hatch_0501"));
    for (int round = 0; round < 3; ++round) a = gt.record_round(0, {0, 1, 2, 3});
    CHECK(a.champion && a.new_cars.empty());
    // Single races: the prize car comes with the last race won.
    CHECK(gt.record_race("Xmy_events_sprint_0001", 0).new_cars.empty());
    a = gt.record_race("Xmy_events_sprint_0002", 0);
    CHECK(a.money == 2000 && a.new_cars.size() == 1);
    // No completion, league or ending from them.
    CHECK(gt.completion() == completion);
    CHECK(!gt.league_complete("beginner"));
    for (const game::RaceSeries& s : w.data->catalog.series) {
        if (s.tier != "beginner" || s.races.front()[0] == data::kModEventPrefix) continue;
        if (s.championship()) gt.state().race_best[s.races.front().substr(0, s.races.front().size() - 2) + "00"] = 0;
        else
            for (const std::string& code : s.races) gt.state().race_best[code] = 0;
    }
    gt.state().race_best.erase("Xmy_events_hatch_0500");
    CHECK(gt.league_complete("beginner")); // (the mod championship on its page is not the league's)
}

TEST(mod_event_disc_entry) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    game::GtMode gt(w.data);
    const data::CarDatabase& db = w.data->db;
    // GT3's own entry check on the event's record and regulation: the list (a car the disc lacks left out), the
    // drivetrain, the engine and the car type.
    auto garage = [&](const std::string& label) {
        game::GarageCar g;
        g.car = label;
        if (const data::Car* c = db.car(label)) g.parts = c->parts;
        return g;
    };
    const game::EntryResult r34 = gt.check_entry("Xmy_events_hatch_0501", garage("r34_gtr_v_99"));
    CHECK(r34.regulation && r34.drivetrain && r34.aspiration);
    CHECK(!gt.check_entry("Xmy_events_hatch_0501", garage("vitz_euro_00")).regulation);
    CHECK(gt.check_entry("Xmy_events_hatch_0501", garage("mira_tr_xx_avar_97")).regulation); // (not on the list)
}

// The disc's own GT Mode races fix no paint in their pools (+0x110): their opponents' paints stay the race start's draw,
// as before pool paints were read (pick_opponents leaves `paints` empty for them). The records that fix paints are other
// kinds of event (demos, tests).
TEST(gtmode_pool_paints_disc) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    game::GtMode gt(w.data);
    int races = 0, other = 0;
    for (const data::Event& e : w.data->db.events()) {
        if (e.label.empty() || e.bytes.size() < 0x190 || e.label[0] == data::kModEventPrefix) continue;
        bool fixed = false;
        for (int k = 0; k < 32; ++k) fixed = fixed || race::pool_color_id(e, k) != 0xFFFFFFFFu;
        if (!w.data->result_code(e.label)) {
            other += fixed;
            continue;
        }
        ++races;
        GameRandom rng{GameRandom::kBootSeed};
        std::vector<int> paints;
        const std::vector<std::string> field = gt.pick_opponents(e.label, "go_race", rng, &paints);
        CHECK(!fixed && paints.empty());
        CHECK(gt.pool_paints(e.label, field).empty());
    }
    std::printf("  %d GT Mode races, none with pool paints; %d other events with them\n", races, other);
    CHECK(races > 300 && other > 0);
}

// A tuned opponent: a variant record whose settings are the ones the car gets with those parts; a pool bigger than the
// field: the race draws its number of cars from it.
TEST(mod_event_disc_tunes_pools) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    const data::CarDatabase& db = w.data->db;
    // variant_record reads back as the stock build of its parts, for every car with each upgrade the shops sell it.
    int checked = 0;
    for (const data::Car& c : db.cars()) {
        if (db.mod_car(c.label)) continue;
        for (const game::ShopItem& si : game::shop_items()) {
            std::optional<game::PartOffer> p = game::find_part(db, c.label, si.goods);
            const int slot = game::part_slot(game::goods_info(si.goods).table);
            if (!p || slot < 0) continue;
            std::array<u64, 27> parts = c.parts;
            parts[size_t(slot)] = p->id;
            const Bytes rec = sim::exact::variant_record(db, "test_variant", c.label, parts);
            data::CarVariant v;
            v.label = "test_variant", v.car = c.label, v.parts = parts, v.bytes = rec;
            const sim::exact::Equipment a = sim::exact::variant_equipment(db, v), b = sim::exact::stock_equipment(db, c.label, parts);
            CHECK(a.car == b.car && a.part == b.part && a.setting == b.setting);
            if (a.setting != b.setting) {
                for (size_t k = 0; k < a.setting.size(); ++k)
                    if (a.setting[k] != b.setting[k])
                        std::printf("  %s + %s: EQ +0x%zX %d != %d\n", c.label.c_str(), si.item, 0xF0 + 4 * k, a.setting[k], b.setting[k]);
                return;
            }
            ++checked;
        }
    }
    std::printf("  %d car and part pairs\n", checked);
    CHECK(checked > 1000);
    // The event's tune: a variant of the Vitz with the parts it names (an unknown one left out).
    const data::ModEvent* sprint = db.mod_event("Xmy_events_sprint_0001");
    CHECK(sprint != nullptr);
    if (!sprint) return;
    const data::CarVariant* hot = db.variant("Xmy_events_sprint_hot_vitz");
    CHECK(hot && hot->car == "vitz_euro_00");
    if (hot) {
        const data::Car* vitz = db.car("vitz_euro_00");
        int changed = 0;
        for (size_t i = 0; i < hot->parts.size(); ++i) changed += hot->parts[i] != vitz->parts[i];
        CHECK(changed == 5); // suspension, muffler, weight, front and rear tyres
    }
    CHECK(sprint->def.field.size() == 6 && sprint->def.field[2].label == "Xmy_events_sprint_hot_vitz");
    // Race 1 draws 3 of the 6; race 2 its own pool's one.
    game::GtMode gt(w.data);
    CHECK(gt.rules("Xmy_events_sprint_0001")->cars == 4);
    CHECK(gt.rules("Xmy_events_sprint_0002")->cars == 2);
    GameRandom rng{GameRandom::kBootSeed};
    const std::vector<std::string> drawn = gt.pick_opponents("Xmy_events_sprint_0001", "go_race", rng);
    CHECK(drawn.size() == 3);
    for (const std::string& d : drawn)
        CHECK(std::any_of(sprint->def.field.begin(), sprint->def.field.end(), [&](const data::ModEventCar& c) { return c.label == d; }));
    // The tuned car races as built: its spec is the variant's.
    CHECK(race::exact_equipment(db, {"Xmy_events_sprint_hot_vitz"}).has_value());
}

// More opponents than the pool has (issue 417): a one-make race from a pool of one car. GT3's draw repeats its cars once
// every entry is taken; each repeat keeps its entry's paint.
TEST(mod_event_disc_one_make) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    CHECK(w.error.empty());
    data::ModEventDef def;
    def.id = "one_make", def.mod = "my_events", def.title = "One make";
    def.field = {{"vitz_euro_00", 0xFFFFFFFFu}, {"r34_gtr_v_99", g_r34_1}};
    data::ModEventRace one;
    one.course = "trialmt", one.laps = 1, one.cars = 5, one.opponents = {{"r34_gtr_v_99", g_r34_1}};
    data::ModEventRace two;
    two.course = "midfield", two.laps = 1, two.cars = 5; // the field's two cars
    data::ModEventRace plain;
    plain.course = "midfield", plain.laps = 1; // no count: as many as the pool has
    data::ModEventRace alone;
    alone.course = "midfield", alone.laps = 1, alone.cars = 0; // the player alone
    def.races = {one, two, plain, alone};
    std::string err;
    CHECK(data::add_mod_event(w.data->db, def, &err));
    w.data->db.rebuild();
    game::GtMode gt(w.data);
    CHECK(gt.rules("Xmy_events_one_make_0001")->cars == 6);
    CHECK(gt.rules("Xmy_events_one_make_0002")->cars == 6);
    CHECK(gt.rules("Xmy_events_one_make_0003")->cars == 3);
    CHECK(gt.rules("Xmy_events_one_make_0004")->cars == 1);
    {
        GameRandom rng{1};
        CHECK(gt.pick_opponents("Xmy_events_one_make_0004", "go_race", rng).empty());
    }
    for (u32 seed = 1; seed < 50; ++seed) {
        GameRandom rng{seed};
        std::vector<int> paints;
        CHECK(gt.pick_opponents("Xmy_events_one_make_0001", "go_race", rng, &paints) == std::vector<std::string>(5, "r34_gtr_v_99"));
        CHECK(paints == std::vector<int>(5, 1));
        CHECK(gt.pool_paints("Xmy_events_one_make_0001", std::vector<std::string>(5, "r34_gtr_v_99")) == std::vector<int>(5, 1));
        const std::vector<std::string> drawn = gt.pick_opponents("Xmy_events_one_make_0002", "go_race", rng);
        CHECK(drawn.size() == 5);
        // Both cars in the first two draws, then either.
        CHECK(std::set<std::string>(drawn.begin(), drawn.begin() + 2) == std::set<std::string>({"vitz_euro_00", "r34_gtr_v_99"}));
        for (const std::string& d : drawn) CHECK(d == "vitz_euro_00" || d == "r34_gtr_v_99");
    }
}

// A race with its grid as listed: the pool's cars in its order, from its top again past its end, each in its entry's paint.
TEST(mod_event_disc_listed_grid) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    EventWorld w = event_world(*disc);
    CHECK(w.error.empty());
    data::ModEventDef def;
    def.id = "listed", def.mod = "my_events", def.title = "Listed";
    def.field = {{"r34_gtr_v_99", g_r34_1}, {"vitz_euro_00", 0xFFFFFFFFu}, {"no_such_car_here", 0xFFFFFFFFu}, {"demio_glx_00", 0xFFFFFFFFu}};
    data::ModEventRace listed;
    listed.course = "midfield", listed.laps = 1, listed.cars = 5, listed.grid = 1, listed.place = 2;
    data::ModEventRace drawn = listed;
    drawn.grid = 0;
    def.races = {listed, drawn};
    std::string err;
    CHECK(data::add_mod_event(w.data->db, def, &err));
    w.data->db.rebuild();
    game::GtMode gt(w.data);
    const data::ModEvent* me = w.data->db.mod_event("Xmy_events_listed_0001");
    CHECK(me && me->race_of("Xmy_events_listed_0001") && me->race_of("Xmy_events_listed_0001")->place == 2);
    CHECK(me && me->race_of("Xmy_events_listed_0002") && me->race_of("Xmy_events_listed_0002")->grid == 0 && !me->race_of("Xother_0001"));
    const std::vector<std::string> order = {"r34_gtr_v_99", "vitz_euro_00", "demio_glx_00", "r34_gtr_v_99", "vitz_euro_00"};
    bool drawn_differs = false;
    for (u32 seed = 1; seed < 20; ++seed) {
        GameRandom rng{seed};
        std::vector<int> paints;
        CHECK(gt.pick_opponents("Xmy_events_listed_0001", "go_race", rng, &paints) == order);
        CHECK(paints.size() == 5 && paints[0] == 1 && paints[3] == 1 && paints[1] == -1);
        drawn_differs = drawn_differs || gt.pick_opponents("Xmy_events_listed_0002", "go_race", rng) != order;
    }
    CHECK(drawn_differs); // (GT3's draw: in its own order)
    // Quick race's launch of the race (public issue 569) lines up the same field.
    std::vector<u32> ids;
    const data::Event* ev = w.data->db.event("Xmy_events_listed_0001");
    CHECK(ev && race::listed_opponents(w.data->db, *ev, 5, &ids) == order);
    CHECK(ids.size() == 5 && ids[0] == g_r34_1 && ids[3] == g_r34_1 && ids[1] == 0xFFFFFFFFu);
}

// The prize cars (public issues 473 / 474), the points (472), the start (483) and the tire wear (503): the file's
// new keys, and the older prize_car's.
TEST(mod_event_parse_roulette_points_start_wear) {
    std::string err;
    std::vector<std::string> warns;
    const char* text = R"(
[event]
title = Endurance
championship = yes
prize_cars = r34_gtr_v_99:3, vitz_euro_00, r34_gtr_v_99, demio_glx_00, mira_tr_xx_avar_97
points = 20, 15, 12, 10, 8, 6, 4, 3, 2, 1, 5000
[race1]
course = rome
start = rolling
tire_wear = on
[race2]
course = midfield
start = standing
tire_wear = off
[race3]
course = trialmt
)";
    auto d = data::parse_mod_event(text, "endurance", &err, &warns);
    CHECK(d.has_value());
    if (!d) return;
    CHECK(d->prize_cars.size() == 4 && d->prize_cars[0].car == "r34_gtr_v_99" && d->prize_cars[0].paint == 3 &&
          d->prize_cars[1].paint == -1 && d->prize_cars[3].car == "demio_glx_00");
    CHECK(warns.size() == 1); // (the fifth prize car)
    CHECK(d->points.size() == 11 && d->points[0] == 20 && d->points[9] == 1 && d->points[10] == data::ModEventDef::kMaxPointsValue);
    CHECK(d->races[0].start == 1 && d->races[0].wear == 1 && d->races[1].start == 0 && d->races[1].wear == 0);
    CHECK(d->races[2].start == -1 && d->races[2].wear == -1);
    auto again = data::parse_mod_event(data::format_mod_event(*d), "endurance", &err);
    CHECK(again.has_value());
    if (!again) return;
    CHECK(again->prize_cars.size() == 4 && again->prize_cars[0].paint == 3 && again->prize_cars[2].car == "r34_gtr_v_99");
    CHECK(again->points == d->points);
    CHECK(again->races[0].start == 1 && again->races[0].wear == 1 && again->races[1].start == 0 && again->races[1].wear == 0);
    CHECK(again->races[2].start == -1 && again->races[2].wear == -1);
    CHECK(data::format_mod_event(*d).find("tire_wear = on") != std::string::npos);
    // Single races keep no points (only a championship scores them).
    d->championship = false;
    CHECK(data::format_mod_event(*d).find("points") == std::string::npos);
    // The room for prize cars: four, one for single races of more than one race.
    CHECK(d->prize_room() == 1);
    d->races.resize(1);
    CHECK(d->prize_room() == 4);
}

TEST(mod_event_parse_section) {
    std::string err;
    std::vector<std::string> warns;
    const char* text = R"(
[event]
title = Sprints
[race1]
course = trialmt
section = true
section_start = 0.8
section_finish = 0.25
[race2]
course = rome
section = yes
section_start = 0.5
section_finish = 0.5
[race3]
course = midfield
section_start = 0.3
)";
    auto d = data::parse_mod_event(text, "sprints", &err, &warns);
    CHECK(d.has_value());
    if (!d) return;
    CHECK(d->races[0].section && d->races[0].section_start == 0.8f && d->races[0].section_finish == 0.25f);
    CHECK(!d->races[1].section && warns.size() == 1); // (the same point: laps)
    CHECK(!d->races[2].section);
    const std::string out = data::format_mod_event(*d);
    CHECK(out.find("section = true") != std::string::npos && out.find("section_start = 0.8") != std::string::npos);
    auto again = data::parse_mod_event(out, "sprints", &err);
    CHECK(again.has_value());
    if (!again) return;
    CHECK(again->races[0].section && again->races[0].section_start == 0.8f && again->races[0].section_finish == 0.25f);
    CHECK(!again->races[1].section && !again->races[2].section);
}

TEST(championship_points_table) {
    CHECK(race::championship_points(0) == 10 && race::championship_points(5) == 1 && race::championship_points(6) == 0);
    const std::vector<int> own = {25, 18, 15, 12, 10, 8, 6, 4, 2, 1};
    CHECK(race::championship_points(0, own) == 25 && race::championship_points(9, own) == 1 && race::championship_points(10, own) == 0);
    std::vector<int> totals;
    const std::vector<int> before = {0, 30, 0, 0, 0, 0, 0, 0};
    const std::vector<size_t> order = race::total_points_order(before, totals, own);
    CHECK(totals[1] == 48 && totals[7] == 4 && order[0] == 1 && order[1] == 0);
}

namespace {

const char* kRoulette = R"(
[event]
title = Roulette Cup
championship = yes
prizes = 1000, 0, 0, 0, 0, 0
prize_cars = {A}, {B}
points = 1, 1, 1, 1, 1, 1, 9
[field]
opponents = {A}, {B}, {C}, {D}, {E}, {F}, {A}
[race1]
course = trialmt
cars = 7
start = rolling
tire_wear = on
[race2]
course = super
start = standing
tire_wear = off
)";

const char* kOneRace = R"(
[event]
title = One Race
prizes = 1000, 0, 0, 0, 0, 0
prize_cars = {A}, {A}, {B}
[field]
opponents = {B}
[race1]
course = trialmt
)";

const char* kTwoRaces = R"(
[event]
title = Two Races
prizes = 1000, 0, 0, 0, 0, 0
prize_cars = {A}, {B}
[field]
opponents = {B}
[race1]
course = trialmt
[race2]
course = super
)";

// A template with {A}..{F} as cars of the open disc (any region: the car labels differ).
std::string with_cars(std::string text, const std::vector<std::string>& cars) {
    for (size_t k = 0; k < 6; ++k) {
        const std::string key = std::string("{") + char('A' + k) + "}";
        for (size_t i; (i = text.find(key)) != std::string::npos;) text.replace(i, key.size(), cars[k % cars.size()]);
    }
    return text;
}

// Six cars the disc's own GT Mode races field (dealer cars, so prize cars too).
std::vector<std::string> disc_cars(Disc& disc) {
    Vfs vfs(&disc.volume());
    game::GtData plain;
    plain.load([&vfs](const std::string& p) { return vfs.read(p); });
    std::vector<std::string> cars;
    for (const data::Event& e : plain.db.events())
        if (!e.label.empty() && e.label[0] == 'G')
            for (const std::string& l : e.entries) {
                const data::CarVariant* v = plain.db.variant(l); // (pools hold variants: their cars)
                const std::string car = v ? v->car : l;
                if (cars.size() < 6 && plain.db.car(car) && std::find(cars.begin(), cars.end(), car) == cars.end()) cars.push_back(car);
            }
    return cars;
}

} // namespace

// A race's start and tire wear are a disc race's bytes: an endurance race's rolling start and wear, a series race's
// standing start and none; a race that asks for neither keeps its base race's.
TEST(mod_event_disc_start_wear) {
    Disc* disc = any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const std::vector<std::string> cars = disc_cars(*disc);
    if (cars.empty()) SKIP("no GT Mode races on this disc"); // (GT Concept)
    CHECK(cars.size() == 6);
    if (cars.size() < 6) return;
    EventWorld w = event_world(*disc, {{"roulette", with_cars(kRoulette, cars)}});
    CHECK(w.error.empty());
    const data::CarDatabase& db = w.data->db;
    const data::Event* r1 = db.event("Xmy_events_roulette_0501");
    const data::Event* r2 = db.event("Xmy_events_roulette_0502");
    const data::Event* endurance = nullptr;
    for (const data::Event& e : db.events())
        if (!endurance && !e.label.empty() && e.label[0] == 'E' && e.bytes.size() >= 0x1F8) endurance = &e;
    CHECK(r1 && r2 && endurance);
    if (!r1 || !r2 || !endurance) return;
    CHECK(r1->bytes[0x1F3] == 3 && r1->bytes[0x198] == 0 && endurance->bytes[0x1F3] == 3);
    CHECK(std::equal(r1->bytes.begin() + 0x1BD, r1->bytes.begin() + 0x1C4, endurance->bytes.begin() + 0x1BD));
    CHECK(r1->bytes[0x1BD] != 0); // (wear on: its maximum wear, physics §8.1; 21 on the GT3 discs)
    CHECK(r2->bytes[0x1F3] == 2 && r2->bytes[0x1BD] == 0); // (off: a maximum of 0, as a race without wear has)
    // The others keep their base race's: the Beginner championship's, standing and without wear.
    if (const data::Event* h1 = test_disc() ? db.event("Xmy_events_hatch_0501") : nullptr) // (the NTSC-U disc's Beginner race)
        CHECK(h1->bytes[0x1F3] == 2 && h1->bytes[0x1BD] == 0);
    // The race information shows it as GT3 does its own: wear on, the start rolling.
    game::GtMode gt(w.data);
    std::optional<game::EventRules> r = gt.rules("Xmy_events_roulette_0501");
    CHECK(r && r->cars == 8);
}

// Two or more prize cars: the roulette, on every championship win and every win of a one-race event; single races of
// more than one race give one car, once. The points: the event's, past 6th too.
TEST(mod_event_disc_roulette_points) {
    Disc* disc = any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const std::vector<std::string> cars = disc_cars(*disc);
    if (cars.empty()) SKIP("no GT Mode races on this disc"); // (GT Concept)
    CHECK(cars.size() == 6);
    if (cars.size() < 6) return;
    EventWorld w = event_world(*disc, {{"roulette", with_cars(kRoulette, cars)}, {"one", with_cars(kOneRace, cars)},
                                       {"two", with_cars(kTwoRaces, cars)}});
    CHECK(w.error.empty());
    const game::PrizeSet* champ = w.data->prize_set("Xmy_events_roulette_0500");
    const game::PrizeSet* one = w.data->prize_set("Xmy_events_one_0001");
    const game::PrizeSet* two = w.data->prize_set("Xmy_events_two_0000");
    CHECK(champ && champ->cars.size() == 2 && one && one->cars.size() == 3 && two && two->cars.size() == 1);
    if (!champ || !one || !two) return;
    game::GtMode gt(w.data);
    CHECK(gt.points_table("Xmy_events_roulette_0501") == std::vector<int>({1, 1, 1, 1, 1, 1, 9}));
    CHECK(gt.points_table("Xmy_events_two_0001").empty());
    // A championship of 8 cars: the player 7th in both rounds (9 points each), the others 1 or none.
    for (int title = 0; title < 2; ++title) {
        CHECK(gt.start_championship("Xmy_events_roulette_0501"));
        const size_t n = gt.state().championship.points.size();
        CHECK(n == 8);
        std::vector<int> order = {1, 2, 3, 4, 5, 6, 0, 7};
        game::Award a = gt.record_round(6, order);
        CHECK(gt.state().championship.points[0] == 9 && gt.state().championship.points[7] == 0);
        a = gt.record_round(6, order);
        CHECK(a.championship_over && a.champion);
        CHECK(a.new_cars.size() == 1); // (every title: the roulette's set)
        if (!a.new_cars.empty()) {
            const std::string& car = gt.state().garage[size_t(a.new_cars[0])].car;
            CHECK(car == cars[0] || car == cars[1]);
        }
    }
    // A one-race event's roulette: every win.
    for (int k = 0; k < 2; ++k) CHECK(gt.record_race("Xmy_events_one_0001", 0).new_cars.size() == 1);
    // Two single races: one car, once.
    gt.record_race("Xmy_events_two_0001", 0);
    CHECK(gt.record_race("Xmy_events_two_0002", 0).new_cars.size() == 1);
    gt.record_race("Xmy_events_two_0001", 0);
    CHECK(gt.record_race("Xmy_events_two_0002", 0).new_cars.empty());
}

// A car pack and an event pack: a mod car not for sale (`[dealer] for_sale = no`) is at no dealer, and an event of
// another mod names it as its prize car; winning the event gives the car.
TEST(mod_event_disc_prize_car_of_another_mod) {
    Disc* disc = any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const std::vector<std::string> cars = disc_cars(*disc);
    if (cars.empty()) SKIP("no GT Mode races on this disc"); // (GT Concept)
    auto vfs = std::make_shared<Vfs>(&disc->volume());
    const std::filesystem::path root = temp_dir("mod_event_prize_car");
    const std::filesystem::path car_ini = root / "car_pack" / "cars" / "earned.ini", event_ini = root / "event_pack" / "events" / "earn.ini";
    CHECK(write_text(car_ini, "[car]\nlabel = test_earned_car\nname = Earned Car\ndonor = " + cars[0] +
                                  "\nprice = 50000\n[dealer]\nfor_sale = no\n"));
    {
        // (One prize car: the car pack's.)
        std::string text = with_cars(kOneRace, cars);
        const size_t at = text.find("prize_cars = ");
        text.replace(at, text.find('\n', at) - at, "prize_cars = test_earned_car");
        CHECK(write_text(event_ini, text));
    }
    const std::string list = "car_pack\t" + car_ini.generic_string() + "\nevent_pack\t" + event_ini.generic_string() + "\n";
    menu::flow::FileReader read = [vfs, list](const std::string& p) -> std::optional<Bytes> {
        if (p == Vfs::kModCarsList) return Bytes(list.begin(), list.end());
        return vfs->read(p);
    };
    game::install_mod_menu_patches();
    game::forget_mod_menu_plan();
    auto data = std::make_shared<game::GtData>();
    CHECK(data->load(read));
    CHECK(data->db.car("test_earned_car") != nullptr);
    for (const std::string& e : data->db.mod_car_errors()) std::printf("    %s\n", e.c_str());
    // At no dealer.
    std::optional<Bytes> mb = read("menu/gt_mode.mbl");
    CHECK(mb.has_value());
    if (mb) {
        menu::MblFile flow = menu::MblFile::parse(*mb);
        menu::flow::menu_patches().flow("gt_mode", read, flow);
        bool at_dealer = false;
        for (const menu::MblPage& pg : flow.pages)
            for (const menu::MblItem& it : pg.items) at_dealer = at_dealer || it.name == "test_earned_car";
        CHECK(!at_dealer);
    }
    // The event's prize (one car: the series' set, given once every race is won): the car; winning gives it.
    std::string event;
    for (const data::Event& e : data->db.events())
        if (e.label.rfind("Xevent_pack_earn_", 0) == 0 && e.label.size() > 4 && e.label.compare(e.label.size() - 4, 4, "0000") != 0) event = e.label;
    std::printf("  the event's race: %s\n", event.c_str());
    const game::PrizeSet* prize = data->prize_set("Xevent_pack_earn_0000");
    CHECK(prize && prize->cars.size() == 1 && prize->cars[0].car == "test_earned_car");
    game::GtMode gt(data);
    const game::Award a = gt.record_race(event, 0);
    CHECK(a.new_cars.size() == 1);
    if (!a.new_cars.empty()) CHECK(gt.state().garage[size_t(a.new_cars[0])].car == "test_earned_car");
    game::forget_mod_menu_plan();
    std::filesystem::remove_all(root);
}

// The limits ([entry] tires .. country, [raceN] time_limit): the same keys and values in every game that reads the format;
// GT3 holds the dirt-tire rule and time limits up to 255 minutes, and leaves the rest out with a warning.
TEST(mod_event_parse_limits) {
    std::vector<std::string> warnings;
    std::string error;
    const std::optional<data::ModEventDef> d = data::parse_mod_event(
        "[event]\ntitle = T\n[entry]\ntires = Dirt\nyears = -1979 ; classics\nmin_power = 304\nmax_weight = 1000\nmax_length = 3400\n"
        "country = europe\n[race1]\ncourse = tsukuba\nlaps = 2\n[race2]\ncourse = mini\ntime_limit = 240\n",
        "t", &error, &warnings);
    CHECK(d && warnings.empty());
    if (!d) return;
    const data::ModEventLimits& l = d->limits;
    CHECK(l.tires == 3 && l.year_from == 0 && l.year_to == 1979 && l.min_power == 300 && l.max_weight == 1000 && l.max_length == 3400);
    CHECK(l.country == 7 && l.time_limit(0) == 0 && l.time_limit(1) == 240 && l.time_limit(5) == 0);
    // Written and read back.
    const std::optional<data::ModEventDef> again = data::parse_mod_event(data::format_mod_event(*d), "t", &error);
    CHECK(again && again->limits.year_to == 1979 && again->limits.year_from == 0 && again->limits.time_limit(1) == 240 &&
          again->limits.tires == 3 && again->limits.country == 7 && again->limits.min_power == 300);
    // Values it does not take: left out, each with a warning.
    warnings.clear();
    const std::optional<data::ModEventDef> bad = data::parse_mod_event(
        "[event]\ntitle = T\n[entry]\ntires = racing\nyears = 1990-1980\nmax_length = 99999\n[race1]\ncourse = tsukuba\ntime_limit = 2000\n"
        "[race2]\ncourse = mini\nsection = true\nsection_start = 0.2\nsection_finish = 0.6\ntime_limit = 10\n",
        "t", &error, &warnings);
    CHECK(bad && warnings.size() == 5 && !bad->limits.any_entry() && bad->limits.time_limit(0) == 0 && bad->limits.time_limit(1) == 0);
    // An open-ended range and a single year.
    const std::optional<data::ModEventDef> from = data::parse_mod_event("[entry]\nyears = 1990-\n[race1]\ncourse = x\n", "t", &error);
    const std::optional<data::ModEventDef> one = data::parse_mod_event("[entry]\nyears = 1985\n[race1]\ncourse = x\n", "t", &error);
    CHECK(from && from->limits.year_from == 1990 && from->limits.year_to == 0 && one && one->limits.year_from == 1985 && one->limits.year_to == 1985);

    // The tire rule's three states: no key (-1), `any` (0) and a rule; each written back as it was read.
    const std::optional<data::ModEventDef> no_key = data::parse_mod_event("[race1]\ncourse = x\n", "t", &error);
    const std::optional<data::ModEventDef> any = data::parse_mod_event("[entry]\ntires = Any\n[race1]\ncourse = x\n", "t", &error);
    CHECK(no_key && no_key->limits.tires == -1 && !no_key->limits.any_entry());
    CHECK(any && any->limits.tires == 0 && !any->limits.any_entry());
    if (no_key && any) {
        const std::string no_key_text = data::format_mod_event(*no_key), any_text = data::format_mod_event(*any);
        CHECK(no_key_text.find("tires") == std::string::npos && any_text.find("tires = any") != std::string::npos);
        const std::optional<data::ModEventDef> no_key2 = data::parse_mod_event(no_key_text, "t", &error),
                                               any2 = data::parse_mod_event(any_text, "t", &error);
        CHECK(no_key2 && no_key2->limits.tires == -1 && any2 && any2->limits.tires == 0);
    }
    CHECK(bad && bad->limits.tires == -1); // an unknown rule: as no key
    CHECK(data::mod_event_limits_summary(any ? any->limits : data::ModEventLimits{}).empty());

    // What GT3's records hold: dirt tires and up to 255 minutes.
    warnings.clear();
    data::ModEventLimits all = d->limits;
    all.time_limits = {300, 120};
    const data::ModEventLimits gt3 = data::mod_event_limits_held(all, data::kGt3LimitsHeld, &warnings);
    CHECK(gt3.tires == 3 && !gt3.year_to && !gt3.min_power && !gt3.max_weight && !gt3.max_length && !gt3.country);
    CHECK(gt3.time_limit(0) == 255 && gt3.time_limit(1) == 120);
    CHECK(warnings.size() == 6);
    CHECK(std::find(warnings.begin(), warnings.end(), "[entry] min_power: this game has no power limit") != warnings.end());
    data::ModEventLimits snow;
    snow.tires = 4;
    warnings.clear();
    CHECK(data::mod_event_limits_held(snow, data::kGt3LimitsHeld, &warnings).tires == 0 && warnings.size() == 1 &&
          warnings[0] == "[entry] tires: this game has no rule for snow tires");

    // The creator's words.
    const std::vector<std::string> summary = data::mod_event_limits_summary(d->limits);
    CHECK(summary.size() == 6 && summary[0] == "dirt tires" && summary[1] == "Europe" && summary[2] == "300 PS or more" &&
          summary[5] == "up to 1979");
    CHECK(data::mod_event_time_limit_name(0) == "None (laps)" && data::mod_event_time_limit_name(45) == "45 minutes" &&
          data::mod_event_time_limit_name(120) == "2 hours" && data::mod_event_time_limit_name(60) == "1 hour");
    const std::vector<int> times = data::mod_event_time_limit_choices(255, 100);
    CHECK(times.front() == 0 && times.back() == 240 && std::find(times.begin(), times.end(), 100) != times.end() &&
          std::is_sorted(times.begin(), times.end()));
}

// On the disc: a time limit is the record's minutes with no laps (as the 2-hour endurance races), `tires = dirt` the
// dirt-tire rule on a tarmac course too, which GT3's own entry check enforces; the limits GT3 has no field for change nothing.
TEST(mod_event_disc_time_limit_tires) {
    Disc* disc = any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const std::vector<std::string> cars = disc_cars(*disc);
    if (cars.empty()) SKIP("no GT Mode races on this disc"); // (GT Concept)
    const std::string text = with_cars(R"(
[event]
title = Timed
prizes = 1000, 0, 0, 0, 0, 0
[entry]
tires = dirt
years = -1979
min_power = 300
[field]
opponents = {A}, {B}
[race1]
course = trialmt
time_limit = 300
[race2]
course = super
laps = 2
[race3]
course = trialmt
time_limit = 30
)", cars);
    EventWorld w = event_world(*disc, {{"timed", text}});
    CHECK(w.error.empty());
    const data::CarDatabase& db = w.data->db;
    const data::Event* r1 = db.event("Xmy_events_timed_0001");
    const data::Event* r2 = db.event("Xmy_events_timed_0002");
    const data::Event* r3 = db.event("Xmy_events_timed_0003");
    CHECK(r1 && r2 && r3);
    if (!r1 || !r2 || !r3) return;
    CHECK(r1->bytes[0x199] == 0 && r1->bytes[0x1E4] == 255); // (300 minutes: GT3's byte holds 255)
    CHECK(r2->bytes[0x199] == 2 && r2->bytes[0x1E4] == 0);
    CHECK(r3->bytes[0x199] == 0 && r3->bytes[0x1E4] == 30);
    CHECK(r1->bytes[0x1D2] == 9 && r2->bytes[0x1D2] == 9);
    const race::EventStart st = race::event_start(*r3);
    CHECK(st.laps == 0 && st.time_limit_s == 30 * 60);
    const data::ModEvent* me = db.mod_event("Xmy_events_timed_0001");
    CHECK(me && !me->def.limits.year_to && !me->def.limits.min_power && me->def.limits.tires == 3);
    // What GT3 leaves out goes to the Mods screen under the file ("<file>: <warning>").
    if (me) {
        auto warned = [&](const std::string& w) {
            const auto& ws = db.mod_car_warnings();
            return std::find(ws.begin(), ws.end(), me->def.file + ": " + w) != ws.end();
        };
        CHECK(warned("[entry] min_power: this game has no power limit") && warned("[entry] years: this game has no model-year rule"));
        CHECK(warned("[race1] time_limit: 255 minutes at most in this game"));
    }
    // GT3's entry check: dirt tires owned, or the car is refused.
    game::GtMode gt(w.data);
    std::optional<game::EventRules> r = gt.rules("Xmy_events_timed_0002");
    CHECK(r && r->dirt_tires);
    game::GarageCar g;
    g.car = cars[0];
    if (const data::Car* c = db.car(g.car)) g.parts = c->parts;
    CHECK(gt.check_entry("Xmy_events_timed_0002", g).dirt_tires);
    g.owned.set(66);
    CHECK(gt.check_entry("Xmy_events_timed_0002", g).ok());
}

// A title and description per language, and Gran Turismo 4 Revisited's difficulty label: read, kept when the creator
// writes the file, and chosen for a language with the English and default fallbacks.
TEST(mod_event_parse_localized_level) {
    std::string err;
    std::vector<std::string> warns;
    auto d = data::parse_mod_event("[event]\ntitle = Edge\ntitle.es = Borde ; a comment\nTITLE.Gr = Rand\ntitle.US = \n"
                                   "title.xx = Nope\ndescription = Plain\ndescription.BR = British\nlevel = Hard\n"
                                   "[race1]\ncourse = rome\n",
                                   "edge", &err, &warns);
    CHECK(d.has_value());
    if (!d) return;
    CHECK(d->titles.size() == 2 && d->titles.at("ES") == "Borde" && d->titles.at("DE") == "Rand");
    CHECK(d->descriptions.size() == 1 && d->descriptions.at("GB") == "British");
    CHECK(d->level == "hard");
    CHECK(warns.size() == 1 && warns[0].find("unknown language 'xx'") != std::string::npos);
    // Either game's code finds its language; English falls back to the other English, then the default.
    CHECK(data::mod_event_title(*d, "SP") == "Borde" && data::mod_event_title(*d, "es") == "Borde");
    CHECK(data::mod_event_title(*d, "GR") == "Rand" && data::mod_event_title(*d, "DE") == "Rand");
    CHECK(data::mod_event_title(*d, "FR") == "Edge" && data::mod_event_title(*d, "") == "Edge" && data::mod_event_title(*d, "US") == "Edge");
    CHECK(data::mod_event_description(*d, "US") == "British" && data::mod_event_description(*d, "BR") == "British");
    CHECK(data::mod_event_description(*d, "JP") == "Plain");
    auto again = data::parse_mod_event(data::format_mod_event(*d), "edge", &err, &warns);
    CHECK(again && again->titles == d->titles && again->descriptions == d->descriptions && again->level == "hard");
    // An unknown level is left out with a warning; a file without the keys writes none of them.
    warns.clear();
    auto bad = data::parse_mod_event("[event]\ntitle = x\nlevel = extreme\n[race1]\ncourse = rome\n", "x", &err, &warns);
    CHECK(bad && bad->level.empty() && warns.size() == 1 && warns[0].find("unknown level 'extreme'") != std::string::npos);
    if (bad) {
        const std::string text = data::format_mod_event(*bad);
        CHECK(text.find("level") == std::string::npos && text.find("title.") == std::string::npos && text.find("description") == std::string::npos);
    }
    CHECK(data::mod_event_language("br") == "GB" && data::mod_event_language("SP") == "ES" && data::mod_event_language("EN").empty());
}

// Two files of one mod with the same codes ("dup_a" and "dup-a"): the first keeps them, the second is refused. A
// localized title shows on the league page in the menus' language.
TEST(mod_event_disc_duplicate_localized) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const char* kOne = "[event]\ntitle = First\ntitle.US = Coupé (US)\ndescription.US = Nürburgring\ntitle.SP = Primero\nlevel = easy\n[field]\nopponents = vitz_euro_00\n[race1]\ncourse = trialmt\nlaps = 1\n";
    const char* kTwo = "[event]\ntitle = Second\n[field]\nopponents = vitz_euro_00\n[race1]\ncourse = midfield\nlaps = 1\n";
    EventWorld w = event_world(*disc, {{"dup_a", kOne}, {"dup-a", kTwo}});
    CHECK(w.error.empty());
    const data::ModEvent* ev = w.data->db.mod_event("Xmy_events_dup_a_0001");
    CHECK(ev && ev->def.title == "First" && ev->def.file.find("dup_a.ini") != std::string::npos && ev->def.level == "easy");
    CHECK(std::any_of(w.data->db.mod_car_errors().begin(), w.data->db.mod_car_errors().end(), [](const std::string& e) {
        return e.find("dup-a.ini") != std::string::npos && e.find("Xmy_events_dup_a") != std::string::npos;
    }));
    CHECK(std::any_of(w.data->db.mod_car_warnings().begin(), w.data->db.mod_car_warnings().end(),
                      [](const std::string& e) { return e.find("dup_a.ini") != std::string::npos && e.find("level") != std::string::npos; }));
    menu::flow::MenuSet set(w.read, "gt_mode", "US");
    const menu::flow::MenuSet::PageRef cu = set.page("r/custom/custom");
    CHECK(cu);
    CHECK(ev && data::mod_event_title(ev->def, "US") == "Coupé (US)");
    bool us = false, description = false, plain = false;
    if (cu)
        for (const menu::Layer& l : cu.layout().layers)
            for (const std::vector<menu::Element>* v : {&l.elements, &l.widgets})
                for (const menu::Element& e : *v)
                    if (e.text) {
                        const std::string decoded = text::game_text_to_utf8(e.text->text, nullptr);
                        us |= decoded == "Coupé (US)";
                        description |= decoded == "Nürburgring";
                        plain |= decoded == "First";
                    }
    CHECK(us && description && !plain);
}

TEST(mod_event_optional_offline_rules) {
    std::string why;
    constexpr auto base = "[event]\ntitle=Endurance\n[race1]\ncourse=trialmt\nlaps=6\ngrid=listed\ntire_wear=on\n";
    const auto vanilla = data::parse_mod_event(base, "plain", &why);
    CHECK(vanilla && !vanilla->races.front().rules);
    const auto event = data::parse_mod_event(std::string(base) + R"(
[race1.rules]
mandatory_stops = 1
missed_stop_s = 45
off_track_s = 3
contact_s = 2
refuel_dl_s = 35
speed_pct = 96

[race1.car2]
driver = First
class = GT
relief = Second
change_at = 1
ballast_kg = 40
penalty_s = 5
brake_pct = 105
relief_speed_pct = 102

[race1.corner2]
car = 2
from_m = 920
to_m = 20
speed_pct = 89
kerb_pct = 60

[race1.corner1]
from_m = 900
to_m = 1000
speed_pct = 95
edge_cm = 50
care_pct = 130

[race2]
course = trialmt
laps = 2
)", "stints", &why);
    CHECK(event && why.empty());
    if (!event) return;
    const auto roundtrip = data::parse_mod_event(data::format_mod_event(*event), "copy", &why);
    CHECK(roundtrip && roundtrip->races.size() == 2 && !roundtrip->races[1].rules);
    if (!roundtrip || roundtrip->races.empty()) return;
    const auto& b = roundtrip->races.front().rules;
    CHECK(b);
    if (!b) return;
    CHECK(b->cars[1].ballast_kg == 40 && b->refuel_dl_s == 35 && b->cars[1].category == "GT");
    CHECK(b->profile(1, 19, 0).speed == 89 && b->profile(1, 20, 0).speed == 96);
    CHECK(b->profile(1, 20, 1).speed == 102 && b->profile(1, 925, 1).speed == 89);
    CHECK(b->profile(0, 940, 0).speed == 95 && b->profile(0, 940, 0).braking == 100);
    CHECK(b->profile(1, 940, 0).edge == 50 && b->profile(1, 940, 0).kerbs == 60);
    CHECK(b->profile(1, 940, 0).care == 130 && b->profile(1, 940, 0).braking == 105);
    CHECK(!b->due(1, 0, 2, 6) && b->due(1, 0, 3, 6) && !b->due(1, 1, 4, 6));
    rules::Steward s;
    CHECK(b->driver(1, s.stops) == "First");
    s.observe(*b, 1, 2000, true, true, false, false);
    s.observe(*b, 1, 2016, true, true, false, false);
    s.observe(*b, 1, 2032, false, false, false, false);
    s.observe(*b, 1, 2050, false, true, false, false);
    CHECK(s.seconds(*b, 1) == 10);
    s.observe(*b, 1, 5000, false, false, true, false);
    s.observe(*b, 1, 5100, false, false, true, false);
    CHECK(s.stops == 1 && b->driver(1, s.stops) == "Second");
    s.observe(*b, 1, 6000, false, false, false, true);
    CHECK(s.seconds(*b, 1) == 10);
    rules::Steward missed;
    missed.observe(*b, 1, 6000, false, false, false, true);
    missed.observe(*b, 1, 6016, false, false, false, true);
    CHECK(missed.seconds(*b, 1) == 50);
}

TEST(mod_event_long_championship_rule_scope) {
    std::string text = "[event]\ntitle=Tour\nchampionship=yes\n";
    for (int i = 1; i <= 11; ++i)
        text += "[race" + std::to_string(i) + "]\ncourse=mini\nlaps=3\n";
    text += "[race11.rules]\nmandatory_stops=1\n[race11.car2]\nballast_kg=21\n";
    std::string error;
    CHECK(!data::parse_mod_event(text, "tour", &error));
    CHECK(error.find("race11.rules") != error.npos);
    const auto tour = data::parse_mod_event(text, "tour", &error, nullptr, 99);
    CHECK(tour && tour->races.size() == 11);
    if (!tour || tour->races.size() != 11) return;
    CHECK(!tour->races[9].rules);
    const auto& last = tour->races[10];
    CHECK(last.rules && last.rules->cars[1].ballast_kg == 21 && last.wear == 1);
    text += "[race12.corner1]\nfrom_m=5\nto_m=45\nspeed_pct=95\n";
    CHECK(!data::parse_mod_event(text, "tour", &error, nullptr, 99));
    CHECK(error.find("race12.corner1") != error.npos);
}

TEST(mod_event_reject_invalid_offline_rules) {
    for (const auto* invalid : {
             "rules]\nmandatory_stops=3", "rules]\ncontact_s=-1", "rules]\nrefuel_dl_s=0",
             "rules]\ncare_pct=201", "rules]\nedge_cm=5m", "rules]\nbrake_pct=0",
             "car2]\nspeed_pct=nan", "car3]\nballast_kg=201", "car2]\nrelief_speed_pct=100",
             "rules]\nmandatory_stops=1\n[race3.rules]\ncontact_s=5", "rules]\ncare_pct=90\n[race01.car2]\npenalty_s=5",
             "car2]\nchange_at=1\ndriver=One", "car2]\nunknown=10", "car0]\npenalty_s=3",
             "car33]\nballast_kg=50", "car1]\nballast_kg=1\nballast_kg=1",
             "corner2]\nfrom_m=0\nto_m=0\ncare_pct=105", "corner1]\nfrom_m=2\nto_m=4",
             "corner2]\ncar=33\nfrom_m=10\nto_m=20\nedge_cm=55"}) {
        std::string error;
        const auto event = data::parse_mod_event(std::string("[event]\ntitle=Test\n[race1]\ncourse=trialmt\nlaps=3\n[race1.") +
                                                 invalid, "invalid", &error);
        CHECK(!event && !error.empty());
    }
}

TEST(mod_event_driver_line_clearance) {
    using rules::Surface;
    rules::Driving d;
    int probes = 0;
    auto road = [&](float x) { ++probes; return x < -.8f ? Surface::Outside : Surface::Road; };
    CHECK(rules::line_offset(d, 1, road) == 0 && probes == 0);
    d.edge = 50;
    CHECK(rules::line_offset(d, 1, road) >= .7f);
    auto kerb = [](float x) { return x > .8f ? Surface::Kerb : Surface::Road; };
    CHECK(rules::line_offset(d, 1, kerb) == 0);
    d.kerbs = 0;
    const float full = rules::line_offset(d, 1, kerb);
    CHECK(full <= -.7f);
    d.kerbs = 50;
    CHECK(rules::line_offset(d, 1, kerb) == full / 2);
    CHECK(rules::line_offset(d, 1, [](float) { return Surface::Outside; }) == 0);
}

TEST(mod_event_wear_and_fuel_scales) {
    std::string why;
    std::vector<std::string> warnings;
    const auto event = data::parse_mod_event(R"(
[event]
title = Scales
[race1]
course = trialmt
tire_wear_scale = 2X
fuel_usage_scale = 4x
[race2]
course = trialmt
tire_wear = off
tire_wear_scale = 1x
fuel_usage_scale = 3x
[race3]
course = trialmt
tire_wear_scale = default
)", "scales", &why, &warnings);
    CHECK(event && event->races.size() == 3);
    if (!event || event->races.size() != 3) return;
    const auto& r = event->races;
    CHECK(r[0].tire_wear_scale == 2 && r[0].fuel_usage_scale == 4);
    // (a scale turns wear on; a value not a choice warns and stays the race's own)
    CHECK(r[1].tire_wear_scale == 1 && r[1].wear == -1 && r[1].fuel_usage_scale == 0);
    CHECK(r[2].tire_wear_scale == 0 && r[2].fuel_usage_scale == 0);
    CHECK(warnings.size() == 2);
    const std::string text = data::format_mod_event(*event);
    CHECK(text.find("tire_wear_scale = 2x") != std::string::npos && text.find("fuel_usage_scale = 4x") != std::string::npos);
    CHECK(text.find("default") == std::string::npos); // (the race's own is left out)
    const auto copy = data::parse_mod_event(text, "copy", &why);
    CHECK(copy && copy->races.size() == 3 && copy->races[0].tire_wear_scale == 2 && copy->races[1].tire_wear_scale == 1 &&
          copy->races[0].fuel_usage_scale == 4 && copy->races[2].tire_wear_scale == 0);
    CHECK(data::mod_event_scale(" 4X ") == 4 && !data::mod_event_scale("8x") && !data::mod_event_scale(""));
    // Required stops need wear: a scale gives it.
    const auto stops = data::parse_mod_event(
        "[event]\ntitle=Stops\n[race1]\ncourse=trialmt\nlaps=4\ntire_wear_scale=4x\n[race1.rules]\nmandatory_stops=1\n", "stops", &why);
    CHECK(stops && stops->races.front().tire_wear_scale == 4);
}
