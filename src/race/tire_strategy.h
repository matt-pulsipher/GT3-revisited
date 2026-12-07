#pragma once

// Ours (Quick race's custom race with tire wear): the tire sets a car can race on, how long each lasts and how fast it is under
// the race's wear rate (WearMode), and the plan (start set and stops) that should give the car the shortest race. GT3 has no
// such choice for its CPU cars (each races on its entry's tires); this plans for them the way a player would.
//
// The estimate (`plan_time_estimate`) is deliberately simple:
// - a set lasts a distance (`TireSet::life_m`: to the point where its wear grip falls below the 0.91 at which a CPU car pits,
//   physics §8.4, ai §13); in GT3 original mode inversely proportional to its compound's wear rate (kStintMetresAtRate1,
//   measured), in the others the mode's distance, which the set's tune (wear rate scale) gives the race;
// - past it the set's grip falls on GT3's wear curve to its floor (`wear_grip_at`);
// - a lap takes longer on less grip (lap time ~ mu^-kGripExponent);
// - each stop costs kPitLossSeconds; a set worn this close to the end (`stay_out_laps`) is kept to the finish instead.

#include "base/bytes.h"
#include "race/field.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::data {
class CarDatabase;
}

namespace gt3r::race {

// The race's tire wear rates (Quick race's Tires page).
enum class WearMode { Realistic = 0, Proportionate = 1, Original = 2 };
constexpr int kWearModes = 3;
// "Realistic", "Proportionate", "GT3 original".
const char* wear_mode_name(WearMode m);
// Proportionate is offered for races of at most this many laps.
constexpr int kProportionateMaxLaps = 30;

// The race a plan is for.
struct RaceSpec {
    WearMode mode = WearMode::Realistic;
    int laps = 1;
    float lap_m = 4000; // a lap's length (m)
};
// Whether a fresh set starts with GT3's scrub-in (race::FieldConfig::tire_scrub_in).
inline bool scrub_in(WearMode m) { return m == WearMode::Original; }

struct TireSet {
    int stage = 0;          // the tire type (game::tire_type_name; the tyre records' stage, race::arcade_car_on)
    float mu = 0;           // its grip as raced (the compound's, front and rear averaged, x the tune's)
    float wear_rate = 0;    // the compound's own wear rate (front and rear averaged; 0: it never wears)
    float life_m = 0;       // the distance it lasts (to "worn"; 0: forever)
    float floor = 0;        // its worn grip's floor (wear grip factor)
    float wear_start = 0;   // a fresh set's wear (GT3's curve units: its scrub-in, GT3 original only; else 0)
    float pace = 1;         // its lap time new x the softs' (measured; another set: from its grip)
    sim::exact::TireTune tune; // what the race does to the compound (wear rate, grip, floor)
};

constexpr float kStintMetresAtRate1 = 40.0f * 2.5f * 3940.0f; // GT3 original: a set's distance x its wear rate
constexpr float kPitLossSeconds = 20.0f; // (measured: a CPU car's stop on Trial Mountain, in-lap and out-lap)
// Lap time = lap / kSoftSpeed x the set's pace x (1 / wear grip)^kWearExponent (measured: an RX-7 on Trial Mountain, 101.0 s
// on the softs; worn softs at 0.735 and hards at 0.89, 5.7% and 2.3% slower); a set without a measured pace:
// (1.70 / mu)^kGripExponent.
constexpr float kSoftSpeed = 39.0f; // m/s
constexpr float kWearExponent = 0.19f;
constexpr float kGripExponent = 0.24f;

// Car `label` (a disc or mod car, or an arcade car) on tire type `stage` (0 .. 11, game::tire_type_name) as the race builds
// it, on `course` (the wet Route 5: the set's wet records, as the arcade's); nullopt when it has no such set.
std::optional<ExactCarSource> car_source_on_tires(const data::CarDatabase& db, const std::string& label, int stage,
                                                  const std::string& course);
// Car `label`'s set `stage` in race `race` (stage -1 when it has none).
TireSet tire_set(const data::CarDatabase& db, const std::string& label, int stage, const RaceSpec& race);
// The sets car `label` can race on with free tire choice (game::race_tire_types of kChoiceStages; an arcade car: its base
// car's), in stage order.
std::vector<TireSet> race_tire_sets(const data::CarDatabase& db, const std::string& label, const RaceSpec& race);
// The tire types Quick race's free choice offers (its SETTINGS): Stock, Sports, Racing Hard, Racing Medium, Racing Soft
// (GT3's own stock, sports, hard, medium and soft sets).
constexpr std::array<int, 5> kChoiceStages = {0, 1, 3, 5, 7};
// "Stock", "Sports", "Racing Hard", "Racing Medium", "Racing Soft" (another stage: game::tire_type_name's).
std::string tire_choice_name(int stage);
// The HUD's short name of car `label`'s set `stage`: S, SP, RH, RM, RS; AR / AC the arcade road / racing tire ("" unknown).
std::string tire_code(const data::CarDatabase& db, const std::string& label, int stage);

// A car's tire plan: the set it starts on and the set each of its first three stops fits (-1: fresh tires of the set it is
// on). A stop past the third also fits fresh tires of the set it is on.
struct TirePlan {
    int start = -1;
    std::array<int, 3> stops{-1, -1, -1};
};
// The set a car on `plan` is on after `stops` stops.
int plan_set_after(const TirePlan& plan, int stops);
// The wear grip factor of `set` after `metres` on it (GT3's shipped wear curve, physics §8.4, down to the set's floor).
float wear_grip_at(const TireSet& set, float metres);
// The most laps to go at which a car whose `set` has just worn keeps it to the finish rather than stopping for `next` (the
// set its stop would fit): staying out costs less than the stop.
int stay_out_laps(const TireSet& set, const TireSet& next, float lap_m);
// The estimated race time on `plan` (its sets from `sets`): a stop each time its set wears out, unless it stays out.
float plan_time_estimate(const std::vector<TireSet>& sets, const TirePlan& plan, int laps, float lap_m);
// The plan of `sets` with the shortest estimate (ties: the fewer changes of set): each stop it expects (of the first three)
// named with the set it fits, the others left open; start -1 when `sets` is empty. `two_compounds`: a plan that stops uses
// a second compound (F1's rule; Proportionate's plans, where every set wears out and two sets of softs would always win).
TirePlan best_tire_plan(const std::vector<TireSet>& sets, int laps, float lap_m, bool two_compounds = false);
// Every distinct plan of `sets` (as best_tire_plan names them), fastest first: its estimate and the stops it makes.
struct RankedPlan {
    TirePlan plan;
    float seconds = 0;
    int stops = 0;
    int worn_laps = 0; // the laps at the end it runs on a worn set rather than stop
    int laps = 0;      // the race's
};
std::vector<RankedPlan> ranked_tire_plans(const std::vector<TireSet>& sets, int laps, float lap_m, bool two_compounds = false);
// A CPU driver's strategy leaning: Neutral takes the best plan; the others the fastest close plan (within
// kCloseStrategyShare of the best's estimate) unlike the best: Aggressive one with more stops, else a softer start, else a
// softer last set; Conservative one with fewer stops, else a harder start (none such: the best). Neither takes a plan that
// runs more of the race on worn tires than the best or the last tenth (rounded up).
enum class StrategyLeaning { Neutral, Aggressive, Conservative };
constexpr float kCloseStrategyShare = 0.01f;
const char* strategy_leaning_name(StrategyLeaning l);
// The leaning of the CPU car in grid slot `slot` for a race (fixed by the race: a restart gives every car the same): of
// each four slots, two Neutral and one each the others.
StrategyLeaning strategy_leaning(int slot, const std::string& course, const RaceSpec& race);
// The plan a driver with leaning `l` takes from `ranked` (ranked_tire_plans; start -1 when empty).
TirePlan leaning_plan(const std::vector<RankedPlan>& ranked, StrategyLeaning l);
// Whether the plans of race `race` use two compounds when they stop (best_tire_plan).
inline bool two_compound_plans(const RaceSpec& race) { return race.mode == WearMode::Proportionate; }
// The front and rear tyre parts car `label`'s planned stops fit ({0, 0}: an open stop), for its race entry.
std::array<std::array<u64, 2>, 3> stop_tire_parts(const data::CarDatabase& db, const std::string& label, const TirePlan& plan);
// What a car on `plan` in race `race` takes to its race entry: its sets' tunes (start and each stop's; an open stop keeps
// the set it is on) and the lap from which it stays out on worn tyres (0: never).
struct PlanTuning {
    std::array<sim::exact::TireTune, 4> tune{};
    u16 stay_out_lap = 0;
};
PlanTuning plan_tuning(const data::CarDatabase& db, const std::string& label, const TirePlan& plan, const RaceSpec& race);

} // namespace gt3r::race
