// The race cars' engine sound follows their fitted parts (issue 541): a bought muffler picks its stage's exhaust bank
// (sound/normal<stage>, sound/turbo<stage> with a turbo kit), as GT3's race entries do; the race field reports it in each
// car's facts (race::CarFacts::sound_*), for the player's garage car and for the opponents' event cars alike.

#include "test_framework.h"

#include "disc/core_image.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "game/gt_parts.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "sim/car_spec.h"
#include "sim/exact/race.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <memory>

using namespace gt3r;
namespace ex = gt3r::sim::exact;

namespace {

data::CarDatabase* database() {
    static data::CarDatabase db;
    static bool tried = false, ok = false;
    if (!tried) {
        tried = true;
        if (Disc* d = test::any_region_disc()) ok = db.load(d->volume());
    }
    return ok ? &db : nullptr;
}

std::shared_ptr<const ex::ProgramData> program() {
    static std::shared_ptr<const ex::ProgramData> d;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (Disc* disc = test::any_region_disc())
            if (std::optional<Bytes> core = disc->volume().read_program())
                d = std::make_shared<const ex::ProgramData>(ex::ProgramData::load(CoreImage::decode(*core)));
    }
    return d;
}

struct Field {
    std::unique_ptr<race::RaceTrack> track;
    std::unique_ptr<race::RaceField> field;
};

// Event `event`'s race on its course with `opponents` (its entries' labels) and the player in `player`.
Field make_field(const std::string& event, const std::vector<std::string>& opponents, const race::ExactCarSource& player) {
    Field out;
    data::CarDatabase& db = *database();
    const data::Event* ev = db.event(event);
    CHECK(ev != nullptr);
    if (!ev) return out;
    Disc* disc = test::any_region_disc();
    Vfs vfs(&disc->volume());
    const Volume::Entry* e = disc->volume().find(vfs.region().course_path(ev->course, vfs.language()));
    CHECK(e != nullptr);
    if (!e) return out;
    const Bytes file = disc->volume().read(*e);
    out.track = race::make_track(vfs, file, ev->course);
    race::FieldConfig cfg;
    cfg.event = event;
    cfg.opponents = opponents;
    cfg.max_opponents = int(opponents.size());
    race::ExactFieldOptions o;
    o.data = program();
    o.course_file = std::make_shared<const Bytes>(file);
    o.course = ev->course;
    o.laps = ev->laps;
    o.player.car = player;
    cfg.exact = o;
    std::string err;
    out.field = race::RaceField::create(*out.track, db, cfg, &err);
    if (!out.field) std::printf("  %s: %s\n", event.c_str(), err.c_str());
    CHECK(out.field != nullptr);
    return out;
}

} // namespace

// The player's Supra RZ: stock, then with each bought muffler (sports, semi-racing, racing): the race car's sound is the
// muffler's stage, + 4 for its factory turbo (sound/turbo<stage>), one bank per stage.
TEST(race_engine_sound_fitted_muffler) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    const data::CarDatabase& db = *database();
    const std::string car = "supra_rz_97";
    const data::Car* c = db.car(car);
    CHECK(c != nullptr);
    if (!c) return;
    const data::CarDatabase::EngineSound stock = db.engine_sound(*c);
    CHECK(stock.id != 0);
    const size_t mu = size_t(game::part_slot(int(data::TableId::Muffler)));
    std::vector<int> variants;
    for (int goods : {0, 37, 38, 39}) {
        std::array<u64, 27> parts = c->parts;
        if (goods) {
            const std::optional<game::PartOffer> m = game::find_part(db, car, goods);
            CHECK(m.has_value());
            if (!m) continue;
            parts[mu] = m->id;
        }
        Field f = make_field("Gsunday_e_0001", {}, race::ExactCarSource{car, parts, sim::stock_settings(db, car, parts)});
        if (!f.field) continue;
        const std::optional<race::CarFacts> facts = f.field->player().facts();
        CHECK(facts.has_value());
        if (!facts) continue;
        const data::CarDatabase::EngineSound want = db.engine_sound(parts[6], parts[mu], parts[12]);
        std::printf("  %s muffler goods %d: sound %05u variant %u\n", car.c_str(), goods, facts->sound_id, facts->sound_variant);
        CHECK(facts->sound_id == stock.id);
        CHECK(facts->sound_variant == want.variant);
        variants.push_back(facts->sound_variant);
    }
    CHECK(variants.size() == 4);
    if (variants.size() == 4) {
        CHECK(variants[0] == stock.variant);                     // stock: the car's own muffler
        CHECK(variants[3] != variants[0]);                       // the racing muffler sounds unlike the stock one
        CHECK(variants[1] < variants[2] && variants[2] < variants[3]); // a bank per stage
    }
}

// The opponents' event cars: each one's sound is its entry's fitted parts' (an event variant's own muffler and turbo kit), not
// its base car's stock parts. Raced: an entry whose fitted parts sound unlike its stock base car, in its event.
TEST(race_engine_sound_opponent_entries) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    const data::CarDatabase& db = *database();
    const size_t mu = size_t(game::part_slot(int(data::TableId::Muffler)));
    auto fitted = [&](const data::CarVariant& v) { return db.engine_sound(v.parts[6], v.parts[mu], v.parts[12]); };
    auto unlike_base = [&](const std::string& l) {
        const data::CarVariant* v = db.variant(l);
        const data::Car* base = v ? db.car(v->car) : nullptr;
        return base && db.engine_sound(*base).variant != fitted(*v).variant;
    };
    // (Few event cars are fitted so: 5 of the 2737 entries on the NTSC-J and PAL discs.) The entry with up to four of its
    // event's others.
    const data::Event* ev = nullptr;
    std::vector<std::string> opps;
    for (const data::Event& e : db.events()) {
        const auto it = std::find_if(e.entries.begin(), e.entries.end(), unlike_base);
        if (it == e.entries.end()) continue;
        ev = &e;
        opps.push_back(*it);
        for (const std::string& l : e.entries)
            if (l != *it && opps.size() < 5) opps.push_back(l);
        break;
    }
    CHECK(ev != nullptr);
    if (!ev) return;
    Field f = make_field(ev->label, opps, race::ExactCarSource{"r34_gtr_v_99"});
    if (!f.field) return;
    int differs = 0, checked = 0;
    for (int i = 0; i < f.field->opponents(); ++i) {
        const std::string& l = f.field->opponent_label(i);
        const data::CarVariant* v = db.variant(l);
        const std::optional<race::CarFacts> facts = f.field->opponent_facts(i);
        CHECK(v != nullptr && facts.has_value());
        if (!v || !facts) continue;
        const data::CarDatabase::EngineSound want = fitted(*v);
        CHECK(facts->sound_id == want.id && facts->sound_variant == want.variant);
        ++checked;
        if (unlike_base(l)) ++differs;
    }
    std::printf("  %s: %d opponents checked, %d sound unlike their stock base car\n", ev->label.c_str(), checked, differs);
    CHECK(checked == int(opps.size()));
    CHECK(differs > 0);
}
