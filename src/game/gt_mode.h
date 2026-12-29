#pragma once

// GT Mode rules: the career logic of GT3 (NTSC-U) reimplemented from
// its documented behaviour. Randomness follows the original: trophy and
// prize-car rolls use the GT-mode state GameState::rng, opponent draws the race
// module's state (race_info_random()).
//
//   GtData   - the disc data GT mode needs (paramdb, product.gcf, carcolor,
//              gt_mode.mbl catalog), loaded once.
//   GtMode   - a GameState plus the operations the menus perform (buy / sell
//              cars, tune shop, wheels, wash, oil, licenses, races,
//              championships, prizes) and the bridge to sim::CarSpec.
//
// The refusals are Checks, each naming the original's refusal popup (the
// comment on each value; check_name gives its name).

#include "base/game_random.h"
#include "game/data/car_database.h"
#include "game/gcf.h"
#include "game/gt_catalog.h"
#include "game/gt_parts.h"
#include "game/gt_state.h"
#include "game/net_car.h"
#include "race/paint.h"
#include "sim/car_spec.h"
#include "sim/sim_types.h"

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gt3r {
struct CoreImage;
}

namespace gt3r::game {

// A prize set of product.gcf section 15: one or more candidate cars.
struct PrizeCar {
    int id = 0;          // prize id (unique per entry)
    std::string car;     // car label (table 30)
    int color_id = -1;   // carcolor id, -1 (or an id not in the model's list) = a random paint
    int weight = 1;
    // Gran Turismo Concept's game configs name a prize by its place in an arcade class, "CLASS_S#008" (class, '#',
    // place from 0): `car` is then that entry's arcade car label (table 35), and these say where it was found.
    std::string arcade_class;
    int arcade_index = -1;
};
struct PrizeSet {
    std::string name;    // "Gsunday_e_0000", "Galtezza_n_0500", "Erome2h_n_0001", "L0B0000", ...
    std::vector<PrizeCar> cars;
};

class GtData {
public:
    using Reader = std::function<std::optional<Bytes>(const std::string&)>;
    // Loads the disc region's data set (disc/region.h: database/paramdb<suffix>.db + strings,
    // the game config), database/carcolor.db and menu/gt_mode.mbl. Returns false with error().
    bool load(const Reader& read);
    const std::string& error() const { return error_; }

    data::CarDatabase db;
    Gcf gcf;
    Catalog catalog;
    std::vector<PrizeSet> prizes;     // gcf section 15
    std::vector<std::string> race_codes; // gcf section 4: every GT-mode result slot (364), sorted
    std::map<std::string, int> unlock_level; // gcf section 4 value: 1 = needs the S license (F1)
    // Mod events' result codes (game/data/mod_events.h: their races and championships). They keep
    // results like the disc's slots but count for no league, ending or completion.
    std::set<std::string> mod_race_codes;
    // A code with a result: one of race_codes or mod_race_codes.
    bool result_code(const std::string& code) const;
    struct Demo {
        std::string event, course; // demo race (table 32 "demo_*") and its course
        std::string car;           // word +8: the demo's own car for slot 0 ("" on the disc: all slots drawn)
        int level = 0;             // 1 = shown only with the S license (the F1 demos)
    };
    std::vector<Demo> demos;          // gcf section 12, attract mode
    std::vector<std::string> race_songs; // bgm/ads.inf race_* files ("race_a01.ads"), index order
    int title_idle_seconds = 20;      // gcf section 0, first word: title idle time before attract mode
    int demo_time_limit_seconds = 0;  // gcf section 0, second word: an attract demo's time limit (0 = none)
    // Name entry page: item -> character, per language (menu/<lang>/name_entry1.pmb).
    std::map<std::string, std::map<std::string, std::string>> name_chars;
    // The characters of `lang`'s name entry page, else the region's own language's.
    const std::map<std::string, std::string>& name_entry_chars(const std::string& lang) const;
    // The game's language (disc/region.h) and what it decides: the menus' units (miles, HP
    // and ft.lb in US English; imperial(): units.mph or the player's speed_unit), money x100
    // in Japanese (money(): every price, prize and game-config sum GtData and GtMode hand out
    // is scaled, as the program's readers do when its language test 0x231680 finds 0), and
    // the arcade car filter's language index.
    Region region = Region::America; // the disc's release (its PS2 save names and versions)
    GameKind game = GameKind::Gt3;   // Gran Turismo 3 or Gran Turismo Concept (its own front end, concept_game.h)
    // A Concept disc's lists for its rules (concept_state.h): courses, license tests, prize keys. Empty on GT3.
    ConceptRules concept_lists;
    // The game config the disc's program loads ("gameconf/product.gcf", "gameconf/concept_eu.gcf"): it tells a game's
    // releases apart where their programs' own constants differ (a Concept release's memory-card names).
    std::string game_config;
    // Its program names a config per language (RegionData::gcf_per_language: Tokyo-Seoul v1.02, the 2001 program).
    bool game_config_per_language = false;
    // A Concept disc's game save title on the memory card, in the game's text encoding: the realtime text
    // MEMORYCARDTEXT_GTCGameData in the language, else the program's built-in default. Empty on GT3.
    std::string save_title;
    Language language = Language::US;
    Units units = language_units(Language::US);
    // Speeds in mph and distances in miles: the player's speed unit, else the language's.
    bool imperial() const { return speed_unit().value_or(units.mph); }
    int money_scale = 1;
    // A sum as the disc stores it (a car or part price, a prize in credits, a game-config
    // value) as the game shows and pays it: x money_scale (32-bit, as the program multiplies).
    u32 money(u32 stored) const { return stored * u32(money_scale); }
    // The program's built-in record names (time-trial seeds, three per challenge: 30), read
    // from the disc's CORE.GT3 at load (empty when the program or its table is not found).
    std::vector<std::string> builtin_names;
    // Arcade mode (gt_mode §16). gcf tag 8: course lists per game ("SINGLE_RACE",
    // "TIME_ATTACK" = free run, "TWO_PLAYER", "I_LINK"), each course with its
    // unlock level 0..5.
    struct ArcadeCourse {
        std::string course; // "super", "r_midfield", ...
        int level = 0;
        u32 length_m = 0;   // total length (metres)
    };
    std::map<std::string, std::vector<ArcadeCourse>> arcade_courses;
    // gcf tag 14: car lists per class ("CLASS_C", "CLASS_B", "CLASS_A", "CLASS_S",
    // "CLASS_DIRT", "CLASS_COMPULSORY", "CLASS_PREVIEW").
    struct ArcadeCar {
        std::string label;     // arcade car label (table 35), e.g. "nsx_s_zero_97_290", "arm_tt_00"
        std::string race_code; // CLASS_COMPULSORY: the time trial ("AT010001"); else ""
        int level = 0;         // unlock level 0..12 (0 = always)
        int variant = 0;       // added to the last character of the class race code
        bool enabled = true;
        std::string car;       // the base car's label, as GT3 names the car's picture ("" when no table has it)
        // The car's picture on the arcade car page ("nsx_s_zero_97", "tt_00"): the base car's label, else
        // what the entry's own label says. A modified game's classes may list cars by their plain labels.
        std::string image() const;
    };
    std::map<std::string, std::vector<ArcadeCar>> arcade_classes;

    // The game config's sums (gcf tag 10), scaled (money()): a new game's credits ("initial")
    // and the wheel shop / car wash / oil change prices, read by name as the program does
    // (0x21DCE0). load() refuses a game config without one of them (the program has no
    // fallback: its lookup reads the missing entry's value through a null pointer).
    u32 starting_credits() const { return initial_credits_; }
    u32 car_wash_price() const { return car_wash_price_; }
    u32 oil_change_price() const { return oil_change_price_; }
    u32 wheel_price() const { return wheel_price_; }
    // The prize pages' word before "Cr." in what is left to count ("%s Cr. %s",
    // prize_remain_text), game text: the realtime text PRIZE_RT_MSG_BONUS_PREFIX of
    // text/realtime.dat in the language ("Prize", "Prix", "Preis", ...), else (an empty value,
    // or the NTSC-J disc's file, which has no such key) the program's built-in default, read
    // from CORE.GT3 (the kanji for prize money in every release).
    std::string prize_prefix;
    // The part names of the setting menu's part rows (gt_mode §14), game text by slot of the
    // realtime text group DATABASEPARTS ("PTEXT_MUFFLER_1" -> "Muffler/Sports"): the language's
    // text/realtime.dat value, else the program's built-in default (the NTSC-J disc's file
    // lacks 26 of the 80 slots).
    std::map<std::string, std::string> part_texts;
    // The settings menu's own words, by slot of the realtime text group SETTING ("TIRE_SOFT"), filled the same way.
    std::map<std::string, std::string> setting_texts;
    const PrizeSet* prize_set(const std::string& name) const;
    // A prize candidate as the car_get roll sees it in the game's language (docs/dev/GT_MODE.md "Language",
    // prize_car_label): a swapped label has no fixed colour.
    PrizeCar prize_candidate(const PrizeCar& pc) const;
    // carcolor.db (via race::CarColors): the paint list of a car's model.
    int color_count(const std::string& car) const;
    int color_index(const std::string& car, int color_id) const; // 0 when unknown
    u32 color_id(const std::string& car, int index) const;       // 0xFFFFFFFF when out of range
    u32 color_rgb(u32 id) const;                                // bytes R, G, B
    // carcolor.sdb, "" when unknown: the name the language shows (color_name_field; game
    // text), and the first name (Latin letters in every data set) for the app's own screens.
    std::string color_name(u32 id) const;
    std::string color_name_latin(u32 id) const;
    std::string model(const std::string& car) const;            // body model id ("ni0137")

private:
    u32 initial_credits_ = 0, car_wash_price_ = 0, oil_change_price_ = 0, wheel_price_ = 0;
    std::string name_language_ = "US";
    race::CarColors colors_;
    std::map<u32, std::pair<std::string, std::string>> color_names_; // id -> {the language's, the first}
    std::string error_;
};

// The settings a part of `table` owns, taken from `stock` (the settings the fitted parts start with): what fitting
// such a part re-initialises.
void refresh_settings(sim::CarSettings& s, const sim::CarSettings& stock, int table);

// Refusals (the page the original shows instead of continuing).
enum class Check {
    Ok,
    NotForBuy,         // 00cmn/not_for_buy
    NoMoney,           // 00cmn/no_money
    MaxCar,            // 00cmn/max_car
    NotForSell,        // 00cmn/not_for_sell
    NoRideCar,         // 00cmn/ride_car
    NotForChangeWheel, // 00cmn/not_for_change_wheel
    AlreadyHave,       // ts/already_you_have (part) or 00cmn/already_you_have (wheel)
    AlreadyHaveTires,  // ts/already_you_have_all_tires
    NotExist,          // ts/not_exist
    NeedDirtTire,      // hm/need_dirt_tire
    NoLicense,         // lc/no_license_<x>
    NoLastExam,        // lc/no_last_exam
    LicenseViolation,  // 00cmn/license_violation
    RegulationViolation, // 00cmn/regulation_violation
    Unknown,           // bad label / no data
};
const char* check_name(Check c);

// Entry rules of one event for one car (gt_mode §8).
struct EntryResult {
    bool dirt_tires = false;   // dirt tyres required and not owned
    bool license = false;      // required license not held
    bool drivetrain = false;
    bool regulation = false;   // car not in the regulation list
    bool aspiration = false;   // NA only / turbo only
    bool car_class = false;    // race car only / tuned only / stock production only
    bool ok() const { return !(dirt_tires || license || drivetrain || regulation || aspiration || car_class); }
};

// Event rule fields (table 32) used by GT mode.
struct EventRules {
    std::string code;
    std::string course;
    int required_license = 0;  // +0x19B: 0 none, 1 B .. 6 R
    int cars = 6;              // +0x1B5
    int laps = 0;              // +0x199
    std::array<u32, 6> prize{}; // +0x1D4: Cr per place 1..6
    u32 champ_bonus = 0;       // +0x1E2 x 100 Cr
    int league = 0;            // +0x1E5: 1 beginner, 2 amateur, 3 professional
    int car_class = 0;         // +0x1F4: 1 race/rally car, 2 tuned, 3 stock production
    int aspiration = 0;        // +0x1F5: 1 NA, 2 turbo
    int drivetrain = 0;        // +0x1F6: 1 FF, 2 FR, 3 4WD, 4 MR, 5 RR
    bool dirt_tires = false;   // +0x1D2 == 9
    int trophy_class = 0;      // +0x1D3: arcade 1..4, GT 5 beginner .. 8 (race/{a,g}_<easy|normal|hard|special>_*.prm)
    std::string regulation;    // table 33 label, "" = none
    std::array<u32, 3> license_ms{}; // gold / silver / bronze, ms (+0x1C4/+0x1C8/+0x1CC)
    int license_kind = 0;      // +0x19A: 1 stop, 2 section, 3 lap(s)
    std::vector<std::string> entries; // opponent pool (car variants)
};

// One prize car's car_get roll (gt_mode §10): its set, the set's candidates as the roll saw
// them (labels in the game's language), the paint each candidate got and the one picked (the
// car given). The car_get page's roulette shows these (car_get_roulette.h).
struct PrizeRoll {
    std::string set;
    std::vector<PrizeCar> candidates;
    std::vector<int> paints;
    int pick = 0;
};

// What a finished race / test produced.
struct Award {
    s64 money = 0;            // prize money (+ championship bonus)
    s64 bonus = 0;            // championship bonus part of `money`
    int place = -1;           // 0-based, -1 = not classified
    Medal medal = Medal::None; // license tests
    bool license_obtained = false;
    bool all_gold = false;
    bool champion = false;
    bool championship_over = false;
    int trophy = -1;           // championship won: the trophy picked (0..9, menu/champ_NN.prm)
    // The result opened the prize-car check (a race won, a championship won, a licence all gold;
    // gt_mode §23), which is also where the endings are checked (gt_mode §10).
    bool prize_check = false;
    std::vector<int> new_cars; // garage indices of prize cars received
    std::vector<std::string> messages;
};

// The ASM and TCS levels of a car joining the garage (Settings > General > New cars, [game] new_car_asm /
// new_car_tcs = stock | off): stock as the game delivers it (the default), or off: Level 0, the Setting page's
// lowest step (TCS Level 0 switches it off, ASM Level 0 zeroes channel A's gain). Bought and prize cars, the save
// editor's, and Gran Turismo Concept's garage cars when first made; a trade keeps the friend's settings. Not in the
// original. Settings never make a car tuned (GtMode::tuned reads parts only, gt_mode §8).
struct NewCarAids {
    bool asm_off = false, tcs_off = false;
};
void set_new_car_aids(NewCarAids a);
NewCarAids new_car_aids();
// Expert mode (ours: Settings > General > Expert mode, [game] expert_mode = on; default off): while on, GT Mode
// shows each game's Expert settings (GameState::expert) and its races run by them; off, every game plays as the
// original, its Expert settings kept in its save but not used. The game layer keeps the switch because it cannot
// read the config: app start and the settings page set it.
void set_expert_mode(bool on);
bool expert_mode();
// A [game] expert_mode value: "on" (any case, spaces around ignored) is on, anything else off.
bool parse_expert_mode(std::string_view value);
// A game's Expert settings as its races use them: GameState::expert while Expert mode is on, else the defaults.
ExpertRules active_expert_rules(const GameState& s);
// A [game] new_car_asm / new_car_tcs value: "off" (any case) is off, anything else stock.
bool parse_new_car_aid_off(std::string_view value);
// Expert mode's rules by race (ours: Settings > General > Expert mode). They rule GT Mode's career races ("go_race":
// series, championships, rally, endurance and mod events) and arcade Single Race ("single_race" on an arcade event,
// A????000?); licenses, machine tests, time trials and 2P battles run as "go_license"/"go_machine_test"/
// "time_trial"/"two_player_battle" and keep their event's rules. The request carries the rules only from GT Mode's and
// the arcade menu's races (GameRequest::expert_*), so Quick race's races keep theirs.
// The laps a race runs (Race length): the event's laps multiplied, never endurance's (GtMode::code_league "end").
int career_race_laps(int event_laps, const std::string& mode, const std::string& code, int laps_x);
// The tire wear multiplier the race runs with (Tire wear): wear_x on exactly the races career_race_laps multiplies,
// else 0 (the event's own).
int career_wear_x(int event_laps, const std::string& mode, const std::string& code, int wear_x);
// The opponents a race runs (Opponents): exactly `chosen`, and on GT Mode's Preview ("go_preview": the field the race
// will have); dirt races (GT Mode's rally, arcade dirt) keep their event field; else `event_opponents`. Counts are
// opponents: a 6-car event has 5.
int career_opponents(int event_opponents, const std::string& mode, const std::string& code, int chosen);
// Whether a race runs without its event's rubber band (Catch-up off).
bool career_no_rubber_band(const std::string& mode, bool catch_up);
// The grid a race starts on (Shuffle grid): `chosen` on for exactly the races career_no_rubber_band covers (GT Mode and
// arcade Single Race); every other mode keeps its own grid. A championship draws each round's grid.
bool career_shuffle_grid(const std::string& mode, bool chosen);

class GtMode {
public:
    explicit GtMode(std::shared_ptr<const GtData> data);

    const GtData& data() const { return *data_; }
    const data::CarDatabase& db() const { return data_->db; }
    const std::shared_ptr<const GtData>& data_ptr() const { return data_; }
    GameState& state() { return state_; }
    const GameState& state() const { return state_; }

    // New game: the game config's starting credits (GtData::starting_credits), day 1, empty
    // garage.
    void new_game();

    // --- Cars ----------------------------------------------------------
    s64 car_price(const std::string& car) const; // catalogue price (car +0xEC, scaled: GtData::money)
    u8 car_flags(const std::string& car) const;  // car +0xF0: 1 not for buy, 2 not for sell, 4 no wheel change
    u8 car_category(const std::string& car) const; // car +0xF1: 0 production, 1 race, 2 rally
    s64 sell_price(const GarageCar& c) const;    // car_price / 4
    // A part's price as the tune shop charges it (the part record's price, scaled: 0x237C80);
    // part_offer() applies it.
    u32 part_price(u32 stored) const { return data_->money(stored); }
    Check can_buy_car(const std::string& car) const;
    // Adds the car (newest first) and pays; returns its garage index or -1.
    // The first car becomes the ride car.
    int buy_car(const std::string& car, int color = 0);
    // Trade (gt_mode §19): buying a friend's car from a guest garage. The model's flag bit 1
    // refuses it (NotForBuy, e.g. the S2000 variants, Stratos, 996 GT3), then money
    // (catalogue price), then a full garage.
    Check can_buy_guest_car(const GarageCar& c) const;
    // Copies the car (parts, settings, owned parts, condition) with a stock wheel and a new
    // serial; pays the model's catalogue price. Returns the garage index or -1.
    int buy_guest_car(const GarageCar& c);
    // Free car (prize); colour id from the prize table (-1 = first colour). -1 if the garage is full.
    int add_prize_car(const std::string& car, int color_id, const std::string& origin);
    Check can_sell(int index) const;
    s64 sell_car(int index);
    void ride(int index);
    // The save editor's garage (game/save_edit.h), outside the game's rules: a stock car as a
    // dealer sells it (paint index clamped to the model's list), not paid for and not counted
    // as a prize; the first car becomes the ride car. -1 when the garage is full or the car
    // unknown. remove_car takes a car out without selling it (the ride car leaves none).
    int add_car(const std::string& car, int paint);
    void remove_car(int index);
    // A fresh garage car with stock parts and settings (not added).
    std::optional<GarageCar> make_car(const std::string& car) const;
    // Puts the new-car aids (NewCarAids) on a car joining the garage: Level 0 on the ASM / TCS sliders its parts open.
    void apply_new_car_aids(GarageCar& c) const;
    // The goods of the parts a car wears (`car.parts`: its own, or another set on a copy of its record), as a new
    // garage car owns them (0x236A68 in GT3; Concept's 0x239620).
    std::bitset<88> fitted_ownership(const data::Car& car) const;
    // Gives every car of a loaded save the goods it comes with: a save from an older version
    // lacks those of its empty stock slots, so the car could not go back to stock.
    void own_stock_goods(GameState& s) const;

    // --- Tune shop (always the ride car) ---------------------------------
    std::optional<PartOffer> part_offer(int goods) const;
    bool owns(int goods) const;
    Check can_buy_part(int goods) const;
    bool buy_part(int goods);
    bool fit_part(int goods);         // the shop's fit: must be owned (stage-0 goods = back to stock); a front tire fits its rear too
    // Fits one goods on any car (Change Parts' rule: one slot, so a front tire leaves the rear alone; ownership not checked).
    bool fit_goods(GarageCar& c, int goods) const { return fit(c, goods); }
    // A car built elsewhere into the garage, at its head (Gran Turismo Concept's garage cars); -1 when it is full.
    int add_garage_car(GarageCar c) { return place_in_garage(std::move(c)); }
    Check can_buy_all_tires() const;
    s64 all_tires_price() const;
    bool buy_all_tires();
    // Power (PS) of the ride car now and with a goods fitted (the shop's before/after).
    float ride_power_ps() const;
    float power_ps(const GarageCar& c) const; // display power (PS) with parts and condition
    float power_with(int goods) const;
    // The original's computed max power of a garage car (parts and engine condition) and its
    // rpm.
    PowerPeak power_peak(const GarageCar& c) const;
    // A power as the menus print it: the truncated figure in the data set's unit, then `sep`
    // and "HP" (NTSC-U) or "PS": "325HP", "325 HP".
    std::string power_text(float ps, const char* sep = "") const;
    // A catalogue power (car database, PS) in the data set's unit, truncated.
    int catalogue_power(float ps) const { return display_power(ps, data_->units); }

    // --- Wheels, wash, oil -----------------------------------------------
    Check can_buy_wheel(const std::string& wheel) const;
    bool buy_wheel(const std::string& wheel);
    bool fit_wheel(int car_index, const std::string& wheel); // "" = stock
    // The wheel shop's "fit it?" after the purchase question (action fit_wheel): the ride car
    // takes the focused wheel by name whether or not the inventory holds it, and nothing is
    // charged. Only a purchase refused for want of a free slot leaves it out of the inventory.
    bool fit_shop_wheel(const std::string& wheel);
    Check can_wash() const;
    bool wash();
    Check can_change_oil() const;
    bool change_oil();
    // Engine output factor from the car's condition (break-in, wear, oil; physics §10.3).
    static float engine_factor(const CarCondition& c);
    // How used the oil is, 0 (fresh) .. 1 (used), as the oil change page shows it: after an oil
    // change (O < 0) the share of its 300 km driven, (O + 300,000) / 300,000; from O = 0 (a new
    // car's oil, or 300 km after a change, when O jumps to 300,000) O / 300,000, at most 1
    // (gt_mode §13).
    static float oil_age(float oil_m);

    // --- Engine condition through a run (gt_mode §13.1, physics §10.3) ----------
    // The runs that carry the car's engine condition and hand it back: GT races and
    // championships, machine tests, free runs, arcade races. Licence tests, time trials and
    // 2 Player Battle run with a fresh engine and hand nothing back.
    static bool carries_engine_condition(const std::string& mode);
    // The condition words a run of a garage car starts with (odometer in 2 m units).
    static sim::EngineCondition run_condition(const CarCondition& c);
    // The same words after `metres` driven forward in one piece (the race's counters
    // advance this way tick by tick); for tests and the development fake race.
    static sim::EngineCondition driven(sim::EngineCondition c, float metres);
    // After such a run: the garage car (index into the garage; -1 = not a garage car)
    // takes the words back, and the total distance grows by the odometer units the run
    // added (2 m each).
    void end_run(int car_index, const sim::EngineCondition& end, u32 odometer_added);
    // Index of a car of this garage, -1 for any other car (a guest garage's, a copy).
    int garage_index(const GarageCar& c) const;

    // --- Licenses ---------------------------------------------------------
    static int license_index_of(const std::string& code); // 0..5 for L0B/L0A/LIB/LIA/L0S/L0R, else -1
    static int license_test_slot(const std::string& code); // index in GameState::license_tests, -1 if unknown
    bool license_held(int lic) const;      // all 8 tests have a medal
    bool license_all_gold(int lic) const;
    int highest_license() const;           // -1 none, 0 B .. 4 S (rally not counted)
    Check can_open_license_page(int lic) const; // earlier licenses (B, A, IB, IA, S) needed
    Check can_take_test(const std::string& code) const; // 8th test needs tests 1-7
    Medal judge(const std::string& code, bool finished, double seconds) const;
    Award record_license(const std::string& code, bool finished, double seconds);
    // Same with a medal judged elsewhere (the race's license result screen).
    Award record_license_medal(const std::string& code, Medal medal, double seconds);

    // --- Races ------------------------------------------------------------
    std::optional<EventRules> rules(const std::string& code) const;
    EntryResult check_entry(const std::string& code, const GarageCar& car) const;
    Check can_enter(const std::string& code) const; // ride car + entry rules
    bool series_unlocked(const std::string& code) const; // F1 needs the S license
    bool tuned(const GarageCar& c) const;
    // The same test for any car's parts, GT3's own: a part other than the stock car's (the last
    // slot not counted), or a part above its kind's first stage. Settings do not count.
    static bool tuned(const data::CarDatabase& db, const std::string& car, const std::array<u64, 27>& parts);
    // Entering a race / test / machine test / free run costs one day.
    void enter() { ++state_.day; }
    // Single race result: place 0-based (-1 = retired). Pays the place prize,
    // records the best place, counts races / wins, awards prize cars.
    Award record_race(const std::string& code, int place);
    // A GT-mode race prize page's trophy count and award bit (cup or consolation prize).
    void note_race_prize(const EventRules& r, int place, s64 money);
    // Championship: start with the round-1 code (the menu's champ item + 1).
    bool start_championship(const std::string& first_round);
    // Records a round: `order` = finishing order as entrant indices (0 =
    // the player); empty = only the player's place is known (others keep
    // their grid order). Returns the award; championship_over when done.
    Award record_round(int place, const std::vector<int>& order = {});
    // The points a championship's rounds score by place: a mod event's own (data::ModEventDef::points), else empty
    // (GT3's table, race::championship_points).
    std::vector<int> points_table(const std::string& code) const;
    // Opponents of the current championship (car variant labels).
    const std::vector<std::string>& championship_field() const { return state_.championship.entrants; }
    // Random opponents for a race (the original's pool draw, gt_mode §20.4): the event's cars - 1, or
    // exactly the game's Expert mode Opponents where career_opponents rules (ours: active_expert_rules). `paints` (optional) gets each one's paint as its pool entry gives it (+0x110:
    // the car build gives the car drawn from an entry that entry's colour), an index into the car's
    // colours, -1 = drawn at the race start; left empty when no entry gives one of its car's colours.
    std::vector<std::string> pick_opponents(const std::string& code, const std::string& mode,
                                            GameRandom& rng = race_info_random(), std::vector<int>* paints = nullptr);
    // The pool paints of opponents drawn earlier (a championship's field in its first round): each
    // label's first entry not yet matched (a repeat of a car: its first entry's). Empty when no entry
    // gives a paint.
    std::vector<int> pool_paints(const std::string& code, const std::vector<std::string>& labels) const;
    int pool_paint(const std::string& label, u32 color_id) const;

    // Records (the records menu): best results per key, best first (gt_mode §17). The new
    // entry goes to the first place that is empty or whose value is not better, so it ranks
    // ahead of an equal one; it gets the last name entered, the day and the clock's stamp.
    // Returns the rank the new entry got (0 = best), -1 when it did not make the list.
    int add_record(const std::string& key, double value, const std::string& car, bool ascending, size_t max);
    // A finished machine-test run (`code` M400 / M1000: its time in seconds; MMAX: its top
    // speed in km/h) with the ride car `car`: its ranking ("mt:<code>", 12 places) and the
    // best of the test (GameState::machine). Returns the rank (-1 = not ranked).
    int record_machine_test(const std::string& code, double value, const std::string& car);
    // Course time trials (gt_mode §17): the free runs' rankings, one per course of the arcade
    // TIME_ATTACK course list (its index = the save's slot, -1 = no ranking for the course).
    int course_time_trial_index(const std::string& course) const;
    // A free run (the arcade time attack or GT Mode's free run) that ended with a best lap
    // (seconds) driven in `car`: its course's ranking ("ct:<course>", 12 places). Returns the
    // rank (-1 = not ranked, no such course, or no lap).
    int record_course_time_trial(const std::string& course, double best_lap, const std::string& car);

    // Championship trophy for the trophy_get presentation (menu/champ_NN.prm):
    // weighted random over the ten trophies, each weight + 165.333 x completion^3;
    // sets the trophy's flag. Returns 0..9. (record_round calls it for a title.)
    int pick_trophy();
    // The GT-mode generator (gt_mode §20.2): the menus step it once per frame; the
    // trophy and prize-car presentations open with a stir of 1..12 steps.
    void tick_random() { GameRandom::next(state_.rng); }
    void stir_random();

    // Prize cars a result unlocks (scans every prize set).
    std::vector<int> award_prizes(const std::string& code);
    // The prize sets the results earn whatever result is checked, never given (prize flags): a
    // series all won, a championship or endurance race won, a licence all gold, a league, the
    // whole game, a completion threshold, every time trial cleared. Results set by hand (the save
    // editor) are never checked: these are the prize cars they have earned.
    std::vector<const PrizeSet*> earned_prizes() const;
    // Gives every earned_prizes set as one prize-car check gives its sets (a stir, then each
    // set's roll in the gcf's order; a full garage takes none: take_prizes_refused).
    std::vector<int> award_earned_prizes();
    // Off: results record everything but the prize cars (no roll, no car; the saves written
    // from a copy of the game before the menus record the result, whose car_get rolls the car).
    void set_prize_cars(bool on) { prize_cars_ = on; }
    // The rolls of the last award_prizes call, one per car given, in its order (the indices
    // it returned).
    const std::vector<PrizeRoll>& last_prize_rolls() const { return prize_rolls_; }
    // A GT-mode code (gt_mode §23): GT races and championships (G...), endurance (E...),
    // rally (D...), licences (L.B, L.A, L.S, L.R: tests and licence sets), machine tests
    // (M4.., M1.., MM..); not arcade (A...) or anything else. Only a check with such a
    // code can award the whole-game prize set (gtmode_complete).
    static bool gt_mode_code(const std::string& code);
    // The league a checked code belongs to for the league prize keys (0x214048, 0x214868): a G
    // code by "_e_" / "_n_" / "_h_" ("beginner", "amateur", "pro"), E "end", D "dirt", else "".
    static std::string code_league(const std::string& code);
    // Every GT-mode result slot (gcf section 4: 364 on this disc) won.
    bool all_races_won() const;
    // Prize cars refused since the last call because the garage was full (the
    // original's "Garage is full" page, gt_mode §18b).
    int take_prizes_refused() { return std::exchange(prizes_refused_, 0); }
    bool league_complete(const std::string& tier) const;
    float completion() const; // GT races + arcade clears + time trials + license tests, over their totals
    // The original's completion texts: the status page truncates
    // the ratio to per mille, "2.0 %" ("100.0 %" only when complete); the save thumbnail holds
    // the per cent (ratio x 100, PS2 float multiply) and the file lists truncate it to one
    // decimal, "2.0%". Nothing is rounded.
    std::string completion_text() const;
    float completion_percent() const;
    static std::string completion_file_text(float percent);

    // --- Arcade progression (gt_mode §16) ---------------------------------------
    // Difficulty of an arcade race code (2nd character E/N/H/P -> 0..3), -1 otherwise.
    static int arcade_difficulty(const std::string& race_code);
    // The courses of the SINGLE_RACE list that have results (all of them: 34 on every disc;
    // at most the save's kArcadeResultSlots / 4).
    int arcade_course_count() const;
    // Index of a course in the SINGLE_RACE list (= result slot), -1 if absent.
    int arcade_course_index(const std::string& course) const;
    // The best Single Race place of course `course` at difficulty `d` (0..3), as the original
    // keeps them: ArcadeProgress::best[d x arcade_course_count() + course]; kArcadeNoPosition
    // out of range.
    int arcade_best(int d, int course) const;
    // gcf unlock level of a course (-1 = not an arcade course).
    int arcade_course_level(const std::string& course) const;
    bool arcade_course_open(const std::string& course) const;
    bool arcade_course_dirt(const std::string& course) const; // database course surface 2
    bool arcade_car_level_open(int level) const;
    // Cars of an arcade class the player can pick ("class_c"... or "CLASS_C"...;
    // locked and region-hidden cars removed), in list order. Empty for the garage classes.
    std::vector<const GtData::ArcadeCar*> arcade_cars(const std::string& car_class) const;
    // Courses of an arcade game list ("SINGLE_RACE", ...) that are open, in list order.
    std::vector<std::string> arcade_courses(const std::string& list) const;
    // Single Race result (place 0-based, the only arcade mode that records one).
    // Keeps the best place per (difficulty, course); a win adds a trophy and the
    // difficulty's award bit; an improved record reruns the unlock pass.
    struct ArcadeOutcome {
        bool recorded = false, improved = false;
        int courses_opened = 0;     // course groups opened by this result
        std::vector<int> car_levels; // car unlock levels newly opened
    };
    ArcadeOutcome arcade_single_race(const std::string& race_code, const std::string& course, int place);
    // Has course `i` (SINGLE_RACE index) been won at difficulty `d` or a harder
    // one (Easy..Hard only, as the Clear Status page counts)?
    bool arcade_won_at_least(int course, int d) const;
    // Every course of group `g` (the courses of level g) won at `d` or harder.
    bool arcade_group_won(int g, int d) const;
    // Every course won at exactly difficulty `d`.
    bool arcade_all_won_at(int d) const;
    int arcade_completion() const; // Clear Status count: 3 per course of the SINGLE_RACE list
    // Endings (ar/goodies "Goal"): any ending / the long one available.
    bool arcade_ending_open() const;
    bool arcade_long_ending_open() const;
    // Time Trial: index 0..9 of an "AT010001"-style code (or a "tt01" course id), -1 otherwise.
    static int time_trial_index(const std::string& code_or_course);
    // The challenge's three default records (seconds, best first) from its race
    // record (table 32 +0x1C4/+0x1C8/+0x1CC).
    std::vector<double> time_trial_defaults(const std::string& code) const;
    // A time trial time: enters it in the "at:<code>" ranking (seeded with the
    // defaults) and keeps the best rank; all ten at rank 0 award the
    // arcade_compulsory_complete prize car. Returns the rank (-1 = not ranked).
    int arcade_time_trial(const std::string& code, double seconds, const std::string& car);
    // The arcade car filter's region test (gt_mode §16): true = not offered in this region.
    bool arcade_car_region_hidden(const std::string& label) const;
    // A record name as shown: a name stored as one byte >= 0x80 (a seeded record's mark)
    // is entry ~byte of the program's built-in name table (gt_mode §16), "-" when the table
    // has no such entry; any other name as it is.
    std::string record_name(const std::string& stored) const;
    // The mark the original stores as the name of the k-th (0..2) seeded record of time
    // trial `challenge` (0..9): the byte 0xFF - 3 challenge - k, i.e. built-in name
    // 3 challenge + k.
    static std::string time_trial_seed_name(int challenge, int k) {
        return std::string(1, char(0xFF - 3 * challenge - k));
    }
    // True for a stored name that is such a mark (one byte >= 0x80).
    static bool is_record_mark(const std::string& name) { return name.size() == 1 && u8(name[0]) >= 0x80; }
    // A new game's ranking of a time trial (gt_mode §16): the race record's three default
    // times (+0x1C4/+0x1C8/+0x1CC), each inserted before the first equal or slower time,
    // named with its mark (time_trial_seed_name(challenge, k)), no car, day 0. Empty for
    // an unknown code.
    static std::vector<RankEntry> time_trial_seed_ranking(const data::CarDatabase& db, const std::string& code);
    // The first n entries of a ranking ("at:", "mt:", "lic:" keys), as the race quick menus'
    // "Top 3" show them before and after each run (the original's time-trial and machine-test
    // drivers read entries 0..2 of the record: time and name): an arcade time trial with no
    // ranking yet shows its seeded entries. ranking_name() is an entry's name as shown (an
    // entry stored without a name shows none).
    std::vector<RankEntry> ranking_top(const std::string& key, size_t n) const;
    std::string ranking_name(const RankEntry& e) const { return record_name(e.name); }

    // --- Car spec bridge ------------------------------------------------------
    // The physics spec of a garage car with its fitted parts and settings. The engine
    // condition is not in it: a run carries the car's condition words (run_condition) and
    // the menus' power figures apply the factor (power_peak).
    std::optional<sim::CarSpec> car_spec(const GarageCar& c, std::string* error = nullptr) const;

    // Garage display order (indices into state().garage) for a sort key:
    // 0 date (newest first), 1 name, 2 maker, 3 colour, 4 price, 5 distance,
    // 6 power, 7 drive, 8 aspiration (the garage panel's keys, gt_mode §5).
    std::vector<int> garage_order(int key) const;
    // The sort column text of a car for a key ("" for date / name).
    std::string sort_value(const GarageCar& c, int key) const;

    // Model id of a garage car (cars/<time>/<model>).
    std::string model_of(const GarageCar& c) const;

private:
    int prize_paint(const PrizeCar& pc);   // paint index of a prize candidate (random when unset)
    int pick_prize(const PrizeSet& set);   // weighted candidate pick
    int add_prize_car_paint(const std::string& car, int paint, const std::string& origin);
    // One prize-car check: the sets `due` picks, in the gcf's order (award_prizes).
    std::vector<int> give_prizes(const std::function<bool(const PrizeSet&)>& due);
    bool prize_earned(const PrizeSet& set) const;
    // The result slots of a series prize set ("X_0000": the slots X_00NN), and how many are won.
    std::pair<int, int> series_results(const std::string& set) const;
    bool time_trials_cleared() const; // every time trial's record beaten (arcade_compulsory_complete)
    std::bitset<88> stock_ownership(const std::string& car) const; // the goods a car comes with
    void arcade_unlock_pass(ArcadeOutcome& out);
    bool fit(GarageCar& c, int goods) const;
    int place_in_garage(GarageCar c);

    std::shared_ptr<const GtData> data_;
    GameState state_;
    int prizes_refused_ = 0;
    bool prize_cars_ = true;
    std::vector<PrizeRoll> prize_rolls_;
};

// The original's draws on the GT-mode generator state (gt_mode §20.3), one step each.
// Paint of a prize candidate without a fixed colour: int(count x unit + 0.5), count -> 0.
int prize_paint_index(int count, u32& rng);
// Prize-car pick: weights (at least 1) summed as PS2 floats; the first whose running
// sum reaches unit x total (none: 0).
int pick_weighted(const std::vector<int>& weights, u32& rng);
// Championship trophy 0..9 for a completion ratio (no stir).
int pick_trophy_index(float completion, u32& rng);

// Formatting helpers for the menus.
std::string format_credits(s64 v);      // "18,000": digits grouped by ',' in every language
// The game's money texts (its own format strings, the same in every language and release):
// "Cr. %s" ("Cr. 18,000": the dealer's car price 0x11D2F8 with the string at 0x351178, the
// prize pages' balance 0x129F50 / 0x12A140 with 0x3512E8) and the prize pages' amount left to
// count, "%s Cr. %s" (0x129D68, 0x313A20) with the language's prefix (GtData::prize_prefix):
// "Prize Cr. 991".
std::string credits_text(s64 v);
std::string prize_remain_text(std::string_view prefix, s64 v);
// The slots of the program's realtime text group `group` (text/realtime.dat keys "<group>_<name>") with their built-in
// default texts (game text), in the program's order: what the game shows for a slot whose value the language's file
// leaves empty or lacks. Empty when the program has no such group.
std::vector<std::pair<std::string, std::string>> find_realtime_group(const CoreImage& img, std::string_view group);
// The program's table of built-in record names (GtData::builtin_names). Empty when the program has none.
std::vector<std::string> find_builtin_names(const CoreImage& img);
// A time in the menus' format (race::menu_time_text): "1'02.400", "1:02'03.400" from an hour on,
// the font's dashes for the "no time" value 359,999,999 ms.
std::string format_time_ms(u32 ms);

// Record stamps (RankEntry::stamp): the clock now, in seconds since 2000-01-01 00:00 local
// time (at least 1, so it never reads as "none").
u32 record_stamp_now();
// A record's date on the records page (gt_mode §17.2): the stamp's calendar date as
// "DD/MM/YY" ("YY/MM/DD" in Japanese), race::kNoDateText (the font's dashes, "--/--/--") for
// no stamp. As the original converts it, only the year 2000 gets February 29 (later leap years
// run on from February 28).
std::string record_date_text(u32 stamp, Language lang = Language::US);

} // namespace gt3r::game
