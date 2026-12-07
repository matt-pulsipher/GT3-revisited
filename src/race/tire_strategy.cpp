#include "race/tire_strategy.h"

#include "base/bytes.h"
#include "formats/db/gt_db.h"
#include "game/data/car_database.h"
#include "game/net_car.h"
#include "race/arcade_car.h"

#include <algorithm>
#include <cmath>

namespace gt3r::race {

namespace {

// The compound (table 27) of a tyre part: +0x08 grip x 100, +0x52 wear rate x 100 (physics §6.4, §8.2).
bool compound_of(const data::CarDatabase& db, data::TableId t, u64 part, float& mu, float& wear) {
    const ByteSpan* r = db.record(t, part);
    if (!r || r->size() < 0x28) return false;
    const ByteSpan* c = db.record(data::TableId::TireCompound, rd64(*r, 0x20));
    if (!c || c->size() < 0x53) return false;
    mu = float((*c)[0x08]) / 100.0f;
    wear = float((*c)[0x52]);
    return true;
}

const data::CarVariant* arcade_of(const data::CarDatabase& db, const std::string& label) {
    for (const data::CarVariant& v : db.arcade_cars())
        if (v.label == label || v.label == "_" + label) return &v;
    return nullptr;
}

size_t part_index(data::TableId t) {
    for (size_t i = 0; i < data::kCarPartTables.size(); ++i)
        if (data::kCarPartTables[i] == int(t)) return i;
    return 0;
}

} // namespace

std::optional<ExactCarSource> car_source_on_tires(const data::CarDatabase& db, const std::string& label, int stage,
                                                  const std::string& course) {
    if (!db.car(label) && arcade_of(db, label)) {
        if (std::optional<ArcadeCar> ac = arcade_car_on(db, label, stage, course))
            return ExactCarSource{ac->label, std::nullopt, std::nullopt, ac->stage};
        return std::nullopt;
    }
    bool wet = false;
    for (const data::Course& c : db.courses())
        if (c.label == course) wet = c.surface == 1;
    std::optional<std::array<u64, 27>> parts = wet ? game::car_parts_on_tires(db, label, stage + 13) : std::nullopt;
    if (!parts) parts = game::car_parts_on_tires(db, label, stage);
    if (!parts) return std::nullopt;
    return ExactCarSource{label, parts};
}

namespace {

// The modes' tuning (measured: Quick race's lap and wear runs). Per tire type: the distance a set lasts in Realistic mode (m),
// its share of the race in Proportionate mode, its grip as raced (x the compound's), its worn grip's floor outside GT3
// original (0: the compound's) and its lap time on that grip, new, x the softs' (measured: an RX-7 on Trial Mountain, 101.0 s
// on the softs; Seattle alike).
struct StageTuning {
    int stage;
    float realistic_m, proportionate, grip, floor, pace;
};
constexpr StageTuning kStageTuning[] = {
    {0, 120000, 1.5f, 0.936f, 0, 1.069f},    // Stock: about 4 s a lap behind the hards (108.0 s)
    {1, 120000, 1.5f, 0.959f, 0, 1.0495f},   // Sports: about 2 s behind (106.0 s)
    {3, 80000, 0.9f, 1.022f, 0.89f, 1.0218f}, // Racing Hard: 0.7 s a lap behind the mediums (103.2 s; 1.5 s left them no
                                              // race to win); worn, nearly as good as new (staying out pays)
    {5, 50000, 0.7f, 1.004f, 0, 1.0149f},    // Racing Medium: 1.5 s behind the softs (102.5 s)
    {7, 20000, 0.5f, 1.0f, 0, 1.0f},         // Racing Soft (101.0 s)
    {10, 65000, 0.8f, 0, 0.84f, 1.0183f},   // the arcade set (Controlled tires): between the medium and the hard in life,
                                             // pace and worn grip (grip 0: controlled_mu, whatever its compound's)
};
// A set's life x its wear rate at a Professional CPU car's pace, per tire type, in kStintMetresAtRate1 (measured: a field of
// twelve mixed cars on Trial Mountain; slower drivers slide less and make a set last longer: Easy about 1.6 times).
float life_calibration(int stage) { return stage == 7 ? 1.37f : 1.32f; }
// The measuring car's wear load term (sim::exact::tire_load_term: the RX-7 Type RZ): the modes scale each car's wear by it over
// its own (TireTune::load_ref), so every car's sets last about the mode's distance (measured on Trial Mountain and Grand
// Valley, ten race cars and six road cars on their arcade sets: as 1 / the load term within about 17 %; by the weight alone,
// without downforce, race cars wore out in half the distance).
constexpr float kLoadTermRef = 9244.0f;

// The arcade sets' grip with Controlled tires, for a lap time between the car's medium's and hard's (measured on Trial
// Mountain: the road set, arc_normal, at 1.35 an RX-7 103.0 s (medium 102.5, hard 103.2), an NSX 103.1 (103.2, 103.7): its
// curves give more for their grip than the racing sets'; the racing set, arc_racing, at 1.58 a Calsonic GT-R between its
// medium's 85.1 to 85.75 s and hard's 85.7 to 86.1).
constexpr float kControlledRoadMu = 1.35f, kControlledRacingMu = 1.58f;

const StageTuning* stage_tuning(int stage) {
    for (const StageTuning& t : kStageTuning)
        if (t.stage == stage) return &t;
    return nullptr;
}

// GT3's shipped wear curve (every event with wear has the same bytes, physics §8.1) in wear units: a fresh set's, its knees,
// its maximum and the wear at which the grip factor falls below the 0.91 "worn" threshold.
constexpr float kWearFresh = -20000, kWearKnee1 = 40000, kWearKnee2 = 150000, kWearMax = 210000;
constexpr float kLossFresh = 0.06f, kLossKnee2 = 0.05f, kLossMax = 0.30f;
constexpr float kWearWorn = kWearKnee2 + (kWearMax - kWearKnee2) * (0.09f - kLossKnee2) / (kLossMax - kLossKnee2);

float wear_curve(float u) {
    if (u >= kWearMax) return 1 - kLossMax;
    if (u >= kWearKnee2) return 1 - kLossKnee2 - (u - kWearKnee2) / (kWearMax - kWearKnee2) * (kLossMax - kLossKnee2);
    if (u >= kWearKnee1) return 1 - (u - kWearKnee1) / (kWearKnee2 - kWearKnee1) * kLossKnee2;
    if (u >= 0) return 1;
    if (u >= kWearFresh) return 1 - kLossFresh * u / kWearFresh;
    return 1;
}

// A lap on `s` at wear grip `grip_factor`: its pace new, slower on worn tyres.
float lap_seconds(const TireSet& s, float grip_factor, float lap_m) {
    return lap_m / kSoftSpeed * s.pace * std::pow(1.0f / std::max(grip_factor, 0.1f), kWearExponent);
}

bool arcade_racing_set(const data::CarDatabase& db, const std::string& label) {
    const data::CarVariant* a = db.car(label) ? nullptr : arcade_of(db, label);
    const std::optional<std::array<u64, 27>> parts = game::car_parts_on_tires(db, a ? a->car : label, 10);
    const ByteSpan* r = parts ? db.record(data::TableId::FrontTire, (*parts)[part_index(data::TableId::FrontTire)]) : nullptr;
    return r && r->size() >= 0x28 && rd64(*r, 0x20) == db::id_hash("arc_racing");
}

float controlled_mu(const data::CarDatabase& db, const std::string& label) {
    return arcade_racing_set(db, label) ? kControlledRacingMu : kControlledRoadMu;
}

} // namespace

const char* wear_mode_name(WearMode m) {
    switch (m) {
    case WearMode::Realistic: return "Realistic";
    case WearMode::Proportionate: return "Proportionate";
    case WearMode::Original: return "GT3 original";
    }
    return "?";
}

TireSet tire_set(const data::CarDatabase& db, const std::string& label, int stage, const RaceSpec& race) {
    TireSet s;
    s.stage = -1;
    const data::CarVariant* a = db.car(label) ? nullptr : arcade_of(db, label);
    std::optional<std::array<u64, 27>> parts = game::car_parts_on_tires(db, a ? a->car : label, stage);
    float fm = 0, fw = 0, rm = 0, rw = 0;
    if (!parts || !compound_of(db, data::TableId::FrontTire, (*parts)[part_index(data::TableId::FrontTire)], fm, fw) ||
        !compound_of(db, data::TableId::RearTire, (*parts)[part_index(data::TableId::RearTire)], rm, rw))
        return s;
    s.stage = stage, s.mu = (fm + rm) / 2, s.wear_rate = (fw + rw) / 2;
    const float compound_floor = std::min(1.0f, 1.25f / std::max(s.mu, 0.1f)); // (tyre record mu[11], physics §6.5)
    const StageTuning* t = stage_tuning(stage);
    if (t) s.tune.grip = t->grip > 0 ? t->grip : controlled_mu(db, label) / std::max(s.mu, 0.1f);
    if (s.wear_rate > 0) {
        if (race.mode == WearMode::Original || !t) {
            s.life_m = kStintMetresAtRate1 / s.wear_rate * life_calibration(stage);
        } else {
            const int laps = race.mode == WearMode::Proportionate ? std::min(race.laps, kProportionateMaxLaps) : race.laps;
            s.life_m = race.mode == WearMode::Realistic ? t->realistic_m : t->proportionate * float(laps) * race.lap_m;
            // The rate that wears the set out over that distance (from a fresh set's wear: without scrub-in, 0).
            s.tune.wear = kStintMetresAtRate1 * life_calibration(stage) / s.wear_rate / std::max(s.life_m, 1.0f) *
                          (kWearWorn - (scrub_in(race.mode) ? kWearFresh : 0.0f)) / (kWearWorn - kWearFresh);
            s.tune.floor = t->floor;
            s.tune.load_ref = kLoadTermRef;
        }
    }
    s.mu *= s.tune.grip;
    s.pace = t && t->pace > 0 ? t->pace : std::pow(1.70f / std::max(s.mu, 0.1f), kGripExponent);
    s.wear_start = scrub_in(race.mode) ? kWearFresh : 0.0f;
    s.floor = s.tune.floor > 0 ? s.tune.floor : std::min(1.0f, compound_floor / s.tune.grip);
    return s;
}

std::vector<TireSet> race_tire_sets(const data::CarDatabase& db, const std::string& label, const RaceSpec& race) {
    std::vector<TireSet> out;
    const data::CarVariant* a = db.car(label) ? nullptr : arcade_of(db, label);
    for (int t : game::race_tire_types(db, a ? a->car : label))
        if (std::find(kChoiceStages.begin(), kChoiceStages.end(), t) != kChoiceStages.end())
            if (TireSet s = tire_set(db, label, t, race); s.stage >= 0) out.push_back(s);
    return out;
}

float wear_grip_at(const TireSet& set, float metres) {
    if (set.life_m <= 0) return 1;
    const float u = set.wear_start + (kWearWorn - set.wear_start) * metres / set.life_m;
    return std::max(wear_curve(u), set.floor);
}

int stay_out_laps(const TireSet& set, const TireSet& next, float lap_m) {
    if (set.life_m <= 0) return 1 << 20; // (it never wears)
    float stay = 0, stop = kPitLossSeconds;
    int r = 0;
    for (; r < 1000; ++r) {
        const float mid = (float(r) + 0.5f) * lap_m;
        stay += lap_seconds(set, wear_grip_at(set, set.life_m + mid), lap_m);
        stop += lap_seconds(next, wear_grip_at(next, mid), lap_m);
        if (stay > stop) break;
    }
    return r;
}

std::string tire_choice_name(int stage) {
    switch (stage) {
    case 0: return "Stock";
    case 1: return "Sports";
    case 3: return "Racing Hard";
    case 5: return "Racing Medium";
    case 7: return "Racing Soft";
    default: return game::tire_type_name(stage);
    }
}


std::string tire_code(const data::CarDatabase& db, const std::string& label, int stage) {
    switch (stage) {
    case 0: return "S";
    case 1: return "SP";
    case 3: return "RH";
    case 5: return "RM";
    case 7: return "RS";
    case 10: {
        return arcade_racing_set(db, label) ? "AC" : "AR"; // (the arcade's racing set, else its road set)
    }
    default: return "";
    }
}

int plan_set_after(const TirePlan& plan, int stops) {
    int on = plan.start;
    for (int k = 0; k < stops && k < 3; ++k)
        if (plan.stops[size_t(k)] >= 0) on = plan.stops[size_t(k)];
    return on;
}

namespace {

const TireSet* find_set(const std::vector<TireSet>& sets, int stage) {
    for (const TireSet& s : sets)
        if (s.stage == stage) return &s;
    return nullptr;
}

// The plan's laps: each on its set's grip at its wear; when the set wears out before the last lap, a stop (the plan's next
// set, else fresh tires of the same), or the set kept to the end when that costs less (stay_out_laps). `used`: the stops it
// made; `last`: the set it finishes on; `next_out`: the set its next stop would fit; `worn`: the laps it runs on a worn set.
float simulate_plan(const std::vector<TireSet>& sets, const TirePlan& plan, int laps, float lap_m, int& used,
                    const TireSet** last = nullptr, const TireSet** next_out = nullptr, int* worn = nullptr) {
    used = 0;
    if (worn) *worn = 0;
    const TireSet* on = find_set(sets, plan.start);
    if (!on || lap_m <= 0) return 1e30f;
    auto next_of = [&]() {
        const int st = used < 3 ? plan.stops[size_t(used)] : -1;
        const TireSet* n = st >= 0 ? find_set(sets, st) : nullptr;
        return n ? n : on;
    };
    float d = 0, t = 0;
    bool staying = false;
    for (int lap = 1; lap <= laps; ++lap) {
        t += lap_seconds(*on, wear_grip_at(*on, d + lap_m / 2), lap_m);
        d += lap_m;
        if (staying || on->life_m <= 0 || d < on->life_m - 1.0f || lap >= laps) continue;
        const TireSet* n = next_of();
        if (laps - lap <= stay_out_laps(*on, *n, lap_m)) {
            staying = true;
            if (worn) *worn = laps - lap;
            continue;
        }
        t += kPitLossSeconds;
        ++used, on = n, d = 0;
    }
    if (last) *last = on;
    if (next_out) *next_out = next_of();
    return t;
}

} // namespace

float plan_time_estimate(const std::vector<TireSet>& sets, const TirePlan& plan, int laps, float lap_m) {
    int used = 0;
    return simulate_plan(sets, plan, laps, lap_m, used);
}

TirePlan best_tire_plan(const std::vector<TireSet>& sets, int laps, float lap_m, bool two_compounds) {
    const std::vector<RankedPlan> r = ranked_tire_plans(sets, laps, lap_m, two_compounds);
    return r.empty() ? TirePlan{} : r.front().plan;
}

std::vector<RankedPlan> ranked_tire_plans(const std::vector<TireSet>& sets, int laps, float lap_m, bool two_compounds) {
    struct Cand {
        RankedPlan r;
        int specified;
    };
    std::vector<Cand> out;
    std::vector<int> stop_choices = {-1};
    for (const TireSet& s : sets) stop_choices.push_back(s.stage);
    for (const TireSet& s0 : sets)
        for (int a : stop_choices)
            for (int b : stop_choices)
                for (int c : stop_choices) {
                    TirePlan p;
                    p.start = s0.stage, p.stops = {a, b, c};
                    int used = 0, worn = 0;
                    const float t = simulate_plan(sets, p, laps, lap_m, used, nullptr, nullptr, &worn);
                    // The stops it does not make, or that fit the set it is on, left open.
                    int on = p.start, specified = 0;
                    for (int k = 0; k < 3; ++k) {
                        int& st = p.stops[size_t(k)];
                        if (k >= used || st == on) st = -1;
                        if (st >= 0) on = st, ++specified;
                    }
                    if (two_compounds && used > 0) { // (a plan that stops fits a second compound)
                        bool other = false;
                        for (int k = 0, now = p.start; k < used && k < 3; ++k) {
                            if (p.stops[size_t(k)] >= 0) now = p.stops[size_t(k)];
                            other = other || now != p.start;
                        }
                        if (!other) continue;
                    }
                    if (t >= 1e29f) continue;
                    // The stops it expects named with the set each fits (fresh tires of the same set too).
                    for (int k = 0, now = p.start; k < used && k < 3; ++k) {
                        int& st = p.stops[size_t(k)];
                        if (st < 0) st = now;
                        now = st;
                    }
                    auto same = [&](const Cand& c) { return c.r.plan.start == p.start && c.r.plan.stops == p.stops; };
                    if (auto it = std::find_if(out.begin(), out.end(), same); it != out.end())
                        it->specified = std::min(it->specified, specified);
                    else
                        out.push_back({{p, t, used, worn, laps}, specified});
                }
    // Fastest first (ties: the fewer changes of set).
    std::stable_sort(out.begin(), out.end(), [](const Cand& a, const Cand& b) {
        if (std::fabs(a.r.seconds - b.r.seconds) > 1e-3f) return a.r.seconds < b.r.seconds;
        return a.specified < b.specified;
    });
    std::vector<RankedPlan> r;
    for (const Cand& c : out) r.push_back(c.r);
    return r;
}

const char* strategy_leaning_name(StrategyLeaning l) {
    switch (l) {
    case StrategyLeaning::Neutral: return "neutral";
    case StrategyLeaning::Aggressive: return "aggressive";
    case StrategyLeaning::Conservative: return "conservative";
    }
    return "?";
}

StrategyLeaning strategy_leaning(int slot, const std::string& course, const RaceSpec& race) {
    u32 h = 2166136261u; // (FNV-1a of the race and the slot)
    auto mix = [&](u32 v) {
        for (int k = 0; k < 4; ++k) h = (h ^ ((v >> (8 * k)) & 0xFF)) * 16777619u;
    };
    for (char c : course) mix(u32(u8(c)));
    mix(u32(race.laps)), mix(u32(race.mode)), mix(u32(slot / 4));
    h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12;
    // Each four slots: two Neutral, one each other, in an order of the race's (the 12 orders of N N A C).
    static constexpr StrategyLeaning N = StrategyLeaning::Neutral, A = StrategyLeaning::Aggressive,
                                     C = StrategyLeaning::Conservative;
    static constexpr StrategyLeaning kOrders[12][4] = {{N, N, A, C}, {N, N, C, A}, {N, A, N, C}, {N, C, N, A},
                                                       {N, A, C, N}, {N, C, A, N}, {A, N, N, C}, {C, N, N, A},
                                                       {A, N, C, N}, {C, N, A, N}, {A, C, N, N}, {C, A, N, N}};
    return kOrders[h % 12][slot % 4];
}

TirePlan leaning_plan(const std::vector<RankedPlan>& ranked, StrategyLeaning l) {
    if (ranked.empty()) return {};
    const RankedPlan* pick = &ranked.front();
    if (l == StrategyLeaning::Neutral) return pick->plan;
    const RankedPlan& best = ranked.front();
    const float limit = best.seconds * (1 + kCloseStrategyShare);
    // (at most the last tenth of the race on worn tires, or the best's: half a race on worn softs is no strategy)
    const int worn_limit = std::max(best.worn_laps, (best.laps + 9) / 10);
    auto final_set = [](const RankedPlan& r) { return plan_set_after(r.plan, r.stops); };
    // Each test in turn, the fastest close plan that passes it (stages: 7 soft .. 0 stock, the higher the softer).
    using Test = bool (*)(const RankedPlan&, const RankedPlan&, int, int);
    const Test aggressive[] = {
        [](const RankedPlan& r, const RankedPlan& b, int, int) { return r.stops > b.stops; },
        [](const RankedPlan& r, const RankedPlan& b, int, int) { return r.plan.start > b.plan.start; },
        [](const RankedPlan&, const RankedPlan&, int fr, int fb) { return fr > fb; },
    };
    const Test conservative[] = {
        [](const RankedPlan& r, const RankedPlan& b, int, int) { return r.stops < b.stops; },
        [](const RankedPlan& r, const RankedPlan& b, int, int) { return r.plan.start < b.plan.start; },
    };
    const Test* tests = l == StrategyLeaning::Aggressive ? aggressive : conservative;
    const size_t n = l == StrategyLeaning::Aggressive ? std::size(aggressive) : std::size(conservative);
    for (size_t k = 0; k < n; ++k)
        for (const RankedPlan& r : ranked) {
            if (r.seconds > limit) break;
            if (r.worn_laps <= worn_limit && tests[k](r, best, final_set(r), final_set(best))) return r.plan;
        }
    return pick->plan;
}

PlanTuning plan_tuning(const data::CarDatabase& db, const std::string& label, const TirePlan& plan, const RaceSpec& race) {
    PlanTuning out;
    if (plan.start < 0) return out;
    std::vector<TireSet> sets;
    auto add = [&](int stage) {
        if (stage < 0 || find_set(sets, stage)) return;
        if (TireSet s = tire_set(db, label, stage, race); s.stage >= 0) sets.push_back(s);
    };
    add(plan.start);
    for (int st : plan.stops) add(st);
    if (const TireSet* s = find_set(sets, plan.start)) out.tune[0] = s->tune;
    for (size_t k = 0; k < 3; ++k)
        if (const TireSet* s = find_set(sets, plan.stops[k])) out.tune[k + 1] = s->tune;
    // The laps at the end on which it keeps the set it finishes on, worn, rather than stop.
    int used = 0;
    const TireSet *last = nullptr, *next = nullptr;
    if (simulate_plan(sets, plan, race.laps, race.lap_m, used, &last, &next) < 1e29f && last && next) {
        const int r = std::min(stay_out_laps(*last, *next, race.lap_m), race.laps);
        if (r > 0) out.stay_out_lap = u16(std::max(1, race.laps - r + 1));
    }
    return out;
}

std::array<std::array<u64, 2>, 3> stop_tire_parts(const data::CarDatabase& db, const std::string& label, const TirePlan& plan) {
    std::array<std::array<u64, 2>, 3> out{};
    const data::CarVariant* a = db.car(label) ? nullptr : arcade_of(db, label);
    for (size_t k = 0; k < 3; ++k) {
        if (plan.stops[k] < 0) continue;
        if (const std::optional<std::array<u64, 27>> parts = game::car_parts_on_tires(db, a ? a->car : label, plan.stops[k]))
            out[k] = {(*parts)[part_index(data::TableId::FrontTire)], (*parts)[part_index(data::TableId::RearTire)]};
    }
    return out;
}

} // namespace gt3r::race
