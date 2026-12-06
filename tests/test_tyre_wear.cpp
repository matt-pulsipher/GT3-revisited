// The tyre wear multiplier setting (ours: Settings > General > Simulation mode > Tyre wear): the
// config values and which races it applies to.

#include "test_framework.h"
#include "car_db_synth.h"

#include "base/config.h"
#include "game/data/car_database.h"
#include "game/gt_mode.h"
#include "menu/flow/options.h"
#include "race/exact_field.h"
#include "sim/exact/race_inputs.h"

#include <cstdlib>
#include <string>
#include <utility>

using namespace gt3r;
using namespace gt3r::test;

TEST(tyre_wear_config_values) {
    IniDocument cfg;
    CHECK(menu::flow::option_tyre_wear_x(&cfg) == 0); // missing key -> 0 (By event)
    for (const char* v : {"0", "1", "2", "3", "4"}) { // stored verbatim
        cfg.set("options", "tyre_wear_x", v);
        CHECK(menu::flow::option_tyre_wear_x(&cfg) == std::atoi(v));
    }
    // Hand-edited: clamped to 0..4 (5..9: 4; non-numeric or negative: 0).
    const std::pair<const char*, int> edited[] = {
        {"5", 4}, {"7", 4}, {"9", 4}, {"-2", 0}, {"abc", 0},
    };
    for (const auto& [value, want] : edited) {
        cfg.set("options", "tyre_wear_x", value);
        CHECK(menu::flow::option_tyre_wear_x(&cfg) == want);
    }
}

TEST(tyre_wear_scope) {
    CHECK(game::career_wear_x(5, "go_race", "Gff_e_0001", 3) == 3); // a series race
    CHECK(game::career_wear_x(5, "go_race", "E000001", 3) == 0);    // endurance keeps its own
    CHECK(game::career_wear_x(0, "go_race", "Gff_e_0001", 3) == 0); // time-limited (laps <= 0)
    CHECK(game::career_wear_x(5, "theater_replay", "Gff_e_0001", 3) == 0);
    CHECK(game::career_wear_x(5, "theater_demo", "Gff_e_0001", 3) == 0);
    CHECK(game::career_wear_x(5, "logger", "Gff_e_0001", 3) == 0);
    CHECK(game::career_wear_x(3, "go_license", "L0A0001", 3) == 0);
    CHECK(game::career_wear_x(1, "go_machine_test", "M1000", 3) == 0);
    CHECK(game::career_wear_x(5, "go_race", "Gff_e_0001", 0) == 0); // By event passthrough
}

namespace {

// The battle curve the disc's own code writes (race_inputs.cpp:358), the block's cfg bytes 0x2C..0x34:
// max=0x15, max_loss=0x1E, worn=9, fresh=2, fresh_loss=6, knee1=4, loss1=0, knee2=0x0F, loss2=5.
sim::exact::RaceConfig wear_rules() {
    sim::exact::RaceConfig c{};
    c[0x2C] = 0x15, c[0x2D] = 0x1E, c[0x2E] = 9, c[0x2F] = 2, c[0x30] = 6;
    c[0x31] = 4, c[0x32] = 0, c[0x33] = 0x0F, c[0x34] = 5;
    return c;
}

// An event record as mod_events.cpp builds one, its wear bytes (record 0x1BD..0x1C3: max, max_loss, worn, fresh,
// fresh_loss, knee2, loss2) set to `wear`; race_config maps them to the cfg bytes (knee1 4, loss1 0 from max != 0).
// Call db.rebuild() after the last record so db.events() parses them.
void add_wear_event(data::CarDatabase& db, const char* label, const u8 (&wear)[7]) {
    Bytes b(0x1F8, 0);
    cardb::put64(b, 0, db::id_hash(label));
    for (size_t i = 0; i < 7; ++i) b[0x1BD + i] = wear[i];
    db.add_label(label);
    db.put_record(data::TableId::Event, std::move(b));
}

} // namespace

TEST(tyre_wear_compress_identity) {
    // wear_x == 1: the block is byte-identical afterwards.
    const sim::exact::RaceConfig before = wear_rules();
    sim::exact::RaceConfig rules = before;
    data::CarDatabase db;
    race::apply_wear_x(rules, 1, db);
    CHECK(rules == before);
}

TEST(tyre_wear_compress_x2_x3_x4_x8) {
    // thresholds (max, fresh, knee1, knee2) divide by x rounding up; losses/worn untouched:
    // x=2: knee1=2, knee2=8, max=11, fresh=1
    // x=3: knee1=2, knee2=5, max=7,  fresh=1
    // x=4: knee1=1, knee2=4, max=6,  fresh=1
    // x=8: knee1=1, knee2=2, max=3,  fresh=1
    data::CarDatabase db;
    struct Want {
        int x;
        u8 knee1, knee2, maxb, fresh;
    };
    const Want want[] = {{2, 2, 8, 11, 1}, {3, 2, 5, 7, 1}, {4, 1, 4, 6, 1}, {8, 1, 2, 3, 1}};
    for (const Want& w : want) {
        sim::exact::RaceConfig rules = wear_rules();
        race::apply_wear_x(rules, w.x, db);
        CHECK(rules[0x31] == w.knee1);
        CHECK(rules[0x33] == w.knee2);
        CHECK(rules[0x2C] == w.maxb);
        CHECK(rules[0x2F] == w.fresh);
        CHECK(rules[0x2D] == 0x1E && rules[0x2E] == 9 && rules[0x30] == 6 && rules[0x32] == 0 && rules[0x34] == 5);
    }
}

TEST(tyre_wear_keeps_minimal_curve_valid) {
    // minimal valid curve max=6, knee2=5, knee1=4, fresh=2 at x=8 -> knee1=1, knee2=2, max=3
    // (knee1 >= 1 and knee1 < knee2 < max still hold: wear stays on).
    sim::exact::RaceConfig rules{};
    rules[0x2C] = 6, rules[0x2D] = 0x1E, rules[0x2E] = 9, rules[0x2F] = 2, rules[0x30] = 6;
    rules[0x31] = 4, rules[0x32] = 0, rules[0x33] = 5, rules[0x34] = 5;
    data::CarDatabase db;
    race::apply_wear_x(rules, 8, db);
    CHECK(rules[0x31] == 1 && rules[0x33] == 2 && rules[0x2C] == 3);
    CHECK(rules[0x31] >= 1 && rules[0x31] < rules[0x33] && rules[0x33] < rules[0x2C]);
}

TEST(tyre_wear_injects_donor) {
    // rules with max=0; db with one 'E' event (wear bytes: the set-1 curve
    // max=0x2A, max_loss=0x1E, worn=9, fresh=2, fresh_loss=6, knee1=4, loss1=0, knee2=0x1E, loss2=5
    // = cfg bytes race_config maps from the record's 0x1BD..0x1C3);
    // at wear_x=4 the donor's curve arrives compressed: knee1=1, knee2=8, max=11, fresh=1,
    // and the loss/worn bytes equal the donor's.
    auto db = cardb::empty_database();
    CHECK(db);
    if (!db) return;
    add_wear_event(*db, "E000001", {0x2A, 0x1E, 9, 2, 6, 0x1E, 5});
    db->rebuild();
    sim::exact::RaceConfig rules{}; // max byte 0: this race has no wear of its own
    race::apply_wear_x(rules, 4, *db);
    CHECK(rules[0x31] == 1 && rules[0x33] == 8 && rules[0x2C] == 11 && rules[0x2F] == 1);
    CHECK(rules[0x2D] == 0x1E && rules[0x2E] == 9 && rules[0x30] == 6 && rules[0x32] == 0 && rules[0x34] == 5);
}

TEST(tyre_wear_donor_prefers_endurance) {
    // db with a 'G' wearing event (max=0x15) and an 'E' wearing event (max=0x2A): the 'E' one's bytes win.
    auto db = cardb::empty_database();
    CHECK(db);
    if (!db) return;
    add_wear_event(*db, "Gff_e_0001", {0x15, 0x1E, 9, 2, 6, 0x0F, 5});
    add_wear_event(*db, "E000001", {0x2A, 0x1E, 9, 2, 6, 0x1E, 5});
    db->rebuild();
    sim::exact::RaceConfig rules{};
    race::apply_wear_x(rules, 4, *db);
    CHECK(rules[0x2C] == 11); // the endurance event's curve (ceil(0x2A / 4)); the G one's would be ceil(0x15 / 4) == 6
}

TEST(tyre_wear_donor_any_label) {
    // Without an endurance event, the first wearing event of any label donates its curve.
    auto db = cardb::empty_database();
    CHECK(db);
    if (!db) return;
    add_wear_event(*db, "Gff_e_0001", {0x15, 0x1E, 9, 2, 6, 0x0F, 5});
    db->rebuild();
    sim::exact::RaceConfig rules{};
    race::apply_wear_x(rules, 4, *db);
    CHECK(rules[0x2C] == 6 && rules[0x33] == 4 && rules[0x31] == 1 && rules[0x2F] == 1);
}

TEST(tyre_wear_no_donor_unchanged) {
    // rules with max=0, empty db: block unchanged (wear stays off; By event behavior).
    auto db = cardb::empty_database();
    CHECK(db);
    if (!db) return;
    sim::exact::RaceConfig rules{};
    const sim::exact::RaceConfig before = rules;
    race::apply_wear_x(rules, 4, *db);
    CHECK(rules == before);
}

TEST(tyre_wear_with_rubber_band_clear) {
    // a block with rubber-band bytes set (0x24..0x2A): clear_rubber_band then apply_wear_x(..., 4, ...)
    // leaves the band bytes zeroed AND the wear curve compressed (both mutations coexist).
    sim::exact::RaceConfig rules = wear_rules();
    for (size_t i = 0x24; i <= 0x2A; ++i) rules[i] = 7;
    data::CarDatabase db;
    sim::exact::clear_rubber_band(rules);
    race::apply_wear_x(rules, 4, db);
    CHECK(rules[0x24] == 0 && rules[0x25] == 0 && rules[0x26] == 0);
    CHECK(rules[0x28] == 0 && rules[0x29] == 0 && rules[0x2A] == 0);
    CHECK(rules[0x31] == 1 && rules[0x33] == 4 && rules[0x2C] == 6 && rules[0x2F] == 1);
}
