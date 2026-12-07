// Quick race's tire choice (race/tire_strategy.h, ours): the wear curve and the plans, and on a disc the sets each car is
// offered under each wear rate and the parts a set gives the race.

#include "test_framework.h"

#include "disc/disc.h"
#include "formats/db/gt_db.h"
#include "game/data/car_database.h"
#include "game/net_car.h"
#include "race/exact_setup.h"
#include "race/tire_strategy.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>

using namespace gt3r;
using gt3r::test::test_disc;

namespace {

// A set of grip `mu` lasting `life_m` metres (0: forever), its worn grip's floor `floor`, without scrub-in.
race::TireSet set(int stage, float mu, float life_m, float floor = 0.75f) {
    race::TireSet s;
    s.stage = stage, s.mu = mu, s.life_m = life_m, s.floor = floor, s.wear_rate = life_m > 0 ? 1.0f : 0.0f;
    s.pace = std::pow(1.70f / mu, race::kGripExponent);
    return s;
}

bool has(const std::vector<race::TireSet>& sets, int stage) {
    return std::any_of(sets.begin(), sets.end(), [&](const race::TireSet& s) { return s.stage == stage; });
}

const race::TireSet* find(const std::vector<race::TireSet>& sets, int stage) {
    for (const race::TireSet& s : sets)
        if (s.stage == stage) return &s;
    return nullptr;
}

} // namespace

TEST(tire_strategy_wear_curve) {
    const race::TireSet s = set(7, 1.7f, 20000, 0.735f);
    // Full grip new (no scrub-in), a little less before it wears, below the 0.91 "worn" grip past its life, then its floor.
    CHECK(race::wear_grip_at(s, 0) == 1.0f);
    CHECK(race::wear_grip_at(s, 19000) > 0.91f && race::wear_grip_at(s, 19000) < 1.0f);
    CHECK(race::wear_grip_at(s, 21000) < 0.91f);
    CHECK(race::wear_grip_at(s, 1e6f) == 0.735f);
    CHECK(race::wear_grip_at(set(3, 1.5f, 0), 1e6f) == 1.0f); // a set that never wears
    // With GT3's scrub-in a new set is 6% down.
    race::TireSet scrub = s;
    scrub.wear_start = -20000;
    CHECK(std::fabs(race::wear_grip_at(scrub, 0) - 0.94f) < 1e-4f);
}

TEST(tire_strategy_stay_out) {
    const float lap = 4000;
    // A worn set with a high floor (the hard's) is worth keeping for more laps to go than one that falls far (the soft's).
    const race::TireSet hard = set(3, 1.53f, 80000, 0.89f), soft = set(7, 1.7f, 20000, 0.735f);
    const int h = race::stay_out_laps(hard, hard, lap), s = race::stay_out_laps(soft, soft, lap);
    CHECK(h > s && s >= 1);
    CHECK(race::stay_out_laps(set(1, 1.5f, 0), hard, lap) > 1000); // never worn: never a stop
}

TEST(tire_strategy_plans) {
    const float lap = 4000;
    const std::vector<race::TireSet> sets = {set(3, 1.53f, 80000, 0.89f), set(5, 1.59f, 50000, 0.79f), set(7, 1.70f, 20000, 0.735f)};
    // The set after stops: an open stop keeps the set it is on, past the third too.
    race::TirePlan p;
    p.start = 7, p.stops = {3, -1, 7};
    CHECK(race::plan_set_after(p, 0) == 7 && race::plan_set_after(p, 1) == 3 && race::plan_set_after(p, 2) == 3);
    CHECK(race::plan_set_after(p, 3) == 7 && race::plan_set_after(p, 5) == 7);
    // A race the softs last: the softs, no stop. A long race: no worse than any single set, each stop it makes named.
    const race::TirePlan one = race::best_tire_plan(sets, 3, lap);
    CHECK(one.start == 7 && one.stops[0] == -1 && one.stops[1] == -1 && one.stops[2] == -1);
    const race::TirePlan best = race::best_tire_plan(sets, 30, lap);
    const float tb = race::plan_time_estimate(sets, best, 30, lap);
    for (int st : {3, 5, 7}) {
        race::TirePlan single;
        single.start = st;
        CHECK(tb <= race::plan_time_estimate(sets, single, 30, lap) + 1e-3f);
    }
    CHECK(best.stops[0] >= 0); // (120 km: every set has to stop)
    CHECK(race::best_tire_plan({}, 10, lap).start == -1);
    // Staying out: a set worn just before the end is kept (a stop would cost more), so no stop is counted.
    race::TirePlan hards;
    hards.start = 3;
    race::TirePlan two = hards;
    two.stops = {3, -1, -1};
    CHECK(race::plan_time_estimate(sets, hards, 21, lap) < race::plan_time_estimate(sets, hards, 20, lap) + 120); // (one more lap, no stop)
}

TEST(tire_strategy_leanings) {
    const float lap = 4000;
    const std::vector<race::TireSet> sets = {set(3, 1.53f, 80000, 0.89f), set(5, 1.59f, 50000, 0.79f), set(7, 1.70f, 20000, 0.735f)};
    // Ranked: fastest first, each plan once, the first the best plan.
    const std::vector<race::RankedPlan> r = race::ranked_tire_plans(sets, 15, lap, true);
    CHECK(r.size() > 3);
    const race::TirePlan best = race::best_tire_plan(sets, 15, lap, true);
    CHECK(r.front().plan.start == best.start && r.front().plan.stops == best.stops);
    for (size_t k = 1; k < r.size(); ++k) {
        CHECK(r[k].seconds >= r[k - 1].seconds - 1e-3f);
        for (size_t j = 0; j < k; ++j) CHECK(!(r[k].plan.start == r[j].plan.start && r[k].plan.stops == r[j].plan.stops));
    }
    // Leanings: Neutral the best; the others a close plan, Aggressive no harder a start, Conservative no more stops.
    auto rank_of = [&](const race::TirePlan& p) {
        for (const race::RankedPlan& x : r)
            if (x.plan.start == p.start && x.plan.stops == p.stops) return &x;
        return static_cast<const race::RankedPlan*>(nullptr);
    };
    const race::TirePlan n = race::leaning_plan(r, race::StrategyLeaning::Neutral);
    CHECK(n.start == best.start && n.stops == best.stops);
    const race::RankedPlan* a = rank_of(race::leaning_plan(r, race::StrategyLeaning::Aggressive));
    const race::RankedPlan* c = rank_of(race::leaning_plan(r, race::StrategyLeaning::Conservative));
    CHECK(a && c);
    const float limit = r.front().seconds * (1 + race::kCloseStrategyShare);
    CHECK(a->seconds <= limit && c->seconds <= limit);
    auto last = [](const race::RankedPlan& x) { return race::plan_set_after(x.plan, x.stops); };
    CHECK(a->stops > r.front().stops || a->plan.start > best.start || last(*a) > last(r.front()) || a == &r.front());
    CHECK(c->stops < r.front().stops || c->plan.start < best.start || c == &r.front());
    CHECK(race::leaning_plan({}, race::StrategyLeaning::Aggressive).start == -1);
    // No leaning runs half the race on worn tires: at most the best's worn laps or the last tenth.
    for (int laps : {6, 8, 12, 20}) {
        const std::vector<race::RankedPlan> rl = race::ranked_tire_plans(sets, laps, lap, true);
        for (race::StrategyLeaning l : {race::StrategyLeaning::Aggressive, race::StrategyLeaning::Conservative}) {
            const race::TirePlan lp = race::leaning_plan(rl, l);
            for (const race::RankedPlan& x : rl)
                if (x.plan.start == lp.start && x.plan.stops == lp.stops)
                    CHECK(x.worn_laps <= std::max(rl.front().worn_laps, (laps + 9) / 10));
        }
    }
    // A field: fixed by the race, about half Neutral and some of each other leaning.
    const race::RaceSpec spec{race::WearMode::Proportionate, 15, lap};
    int count[3] = {};
    for (int slot = 0; slot < 32; ++slot) {
        const race::StrategyLeaning l = race::strategy_leaning(slot, "trialmt", spec);
        CHECK(l == race::strategy_leaning(slot, "trialmt", spec));
        ++count[int(l)];
    }
    CHECK(count[0] == 16 && count[1] == 8 && count[2] == 8);
}

TEST(tire_strategy_sets_disc) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase db;
    CHECK(db.load(vfs));
    race::RaceSpec realistic;
    realistic.mode = race::WearMode::Realistic, realistic.laps = 10, realistic.lap_m = 4000;
    // A road car: free choice's five (Stock, Sports, Racing Hard, Medium, Soft); not the others nor the arcade's.
    const std::vector<race::TireSet> road = race::race_tire_sets(db, "rx7_rz_00", realistic);
    CHECK(has(road, 0) && has(road, 1) && has(road, 3) && has(road, 5) && has(road, 7));
    CHECK(!has(road, 2) && !has(road, 8) && !has(road, 9) && !has(road, 10) && !has(road, 11));
    for (const race::TireSet& s : road) CHECK(s.mu > 1.0f && s.mu < 2.2f);
    // Realistic: the softs last 20 km, the mediums 50, the hards 80 (their wear rates scaled to it); the hards' worn grip
    // nearly as good as new; the softer the set, the more grip.
    const race::TireSet *rs = find(road, 7), *rm = find(road, 5), *rh = find(road, 3), *sp = find(road, 1), *st = find(road, 0);
    CHECK(rs && rm && rh && sp && st);
    if (rs && rm && rh && sp && st) {
        CHECK(rs->life_m == 20000 && rm->life_m == 50000 && rh->life_m == 80000 && sp->life_m == 120000);
        CHECK(rh->floor == 0.89f && rh->tune.floor == 0.89f && rs->tune.floor == 0);
        CHECK(rs->mu > rm->mu && rm->mu > rh->mu && rh->mu > sp->mu && sp->mu > st->mu);
        CHECK(rs->wear_start == 0); // (no scrub-in)
    }
    // Proportionate: shares of the race (at most 30 laps of it); GT3 original: the compounds' own rates, scrub-in kept.
    race::RaceSpec prop = realistic;
    prop.mode = race::WearMode::Proportionate, prop.laps = 40;
    const race::TireSet ps = race::tire_set(db, "rx7_rz_00", 7, prop), ph = race::tire_set(db, "rx7_rz_00", 3, prop);
    CHECK(std::fabs(ps.life_m - 0.5f * 30 * 4000) < 1 && std::fabs(ph.life_m - 0.9f * 30 * 4000) < 1);
    race::RaceSpec orig = realistic;
    orig.mode = race::WearMode::Original;
    const race::TireSet os = race::tire_set(db, "rx7_rz_00", 7, orig);
    CHECK(os.tune.wear == 1 && os.tune.floor == 0 && os.wear_start < 0 && os.life_m > 0);
    // Controlled tires: the arcade set between a medium and a hard, the road set's grip and the racing set's each their own.
    const race::TireSet a10 = race::tire_set(db, "rx7_rz_00", 10, realistic);
    CHECK(a10.stage == 10 && a10.life_m == 65000 && std::fabs(a10.mu - 1.35f) < 1e-3f);
    const race::TireSet c10 = race::tire_set(db, "calsonic_gtr_00", 10, realistic);
    CHECK(c10.stage == 10 && c10.life_m == 65000 && std::fabs(c10.mu - 1.58f) < 1e-3f);
    CHECK(race::tire_code(db, "rx7_rz_00", 7) == "RS" && race::tire_code(db, "rx7_rz_00", 0) == "S");
    CHECK(race::tire_code(db, "rx7_rz_00", 10) == "AR" && race::tire_code(db, "calsonic_gtr_00", 10) == "AC");
    // A plan's race entry: its stops' parts (an open one none), each set's tune, the lap it stays out from.
    race::TirePlan plan;
    plan.start = 7, plan.stops = {3, -1, -1};
    const auto parts = race::stop_tire_parts(db, "rx7_rz_00", plan);
    CHECK(parts[0][0] == db::id_hash("ft_rx7_rz_00_d") && parts[0][1] == db::id_hash("rt_rx7_rz_00_d"));
    CHECK(parts[1][0] == 0 && parts[2][0] == 0);
    race::RaceSpec r20 = realistic;
    r20.laps = 20;
    const race::PlanTuning t = race::plan_tuning(db, "rx7_rz_00", plan, r20);
    CHECK(t.tune[0] == (rs ? rs->tune : sim::exact::TireTune{}) && t.tune[1] == (rh ? rh->tune : sim::exact::TireTune{}));
    CHECK(t.tune[2].identity() && t.stay_out_lap > 1 && t.stay_out_lap <= 20);
    // A set reaches the race's equipment as the car's tyre parts.
    const std::optional<race::ExactCarSource> soft = race::car_source_on_tires(db, "rx7_rz_00", 7, "trialmt"),
                                              hard = race::car_source_on_tires(db, "rx7_rz_00", 3, "trialmt");
    CHECK(soft && hard && soft->parts && hard->parts);
    if (!soft || !hard) return;
    const std::optional<sim::exact::Equipment> es = race::exact_equipment(db, *soft), eh = race::exact_equipment(db, *hard);
    CHECK(es && eh);
    if (es && eh) {
        CHECK(es->part[size_t(data::TableId::FrontTire)] == db::id_hash("ft_rx7_rz_00_h"));
        CHECK(eh->part[size_t(data::TableId::RearTire)] == db::id_hash("rt_rx7_rz_00_d"));
    }
    CHECK(!race::car_source_on_tires(db, "no_such_car", 3, "trialmt"));
}
