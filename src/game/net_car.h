#pragma once

// The car a player races online, as the lobby sends it (docs/dev/ONLINE.md "Cars").
//
// - Disc car: its database label.
// - Garage car (GT Mode): the base car, its 27 fitted part ids, the user settings, the
//   engine condition and wheel - about 450 bytes. Every machine rebuilds the exact spec
//   from its own disc (sim::build_car_spec), so nothing but these choices travels and
//   every player can check the car.
// - Mod car: its label plus the SHA-256 of its package (game/mod_package.h) and its donor
//   car; a player who lacks the car, and has its donor, is offered the package from its
//   owner. A mod car bought in GT Mode travels as a garage car that carries its package and
//   donor too (online_car_is_mod).
// - Arcade car: a car of the arcade's class lists (database table 35): its label. It races
//   as the arcade does: the base car with the variant's parts and arcade tyres.
//
// Every descriptor also carries the digest of the car's parameter block as its owner's machine
// builds it (online_car_digest), so a machine whose disc builds that car differently (another
// region's data) can tell.

#include "base/bytes.h"
#include "disc/region.h"
#include "net/protocol.h"
#include "sim/car_spec.h"
#include "sim/exact/params_build.h"

#include <array>
#include <functional>
#include <vector>
#include <optional>
#include <string>

namespace gt3r {
struct DiscInfo;
}

namespace gt3r::data {
class CarDatabase;
}

namespace gt3r::game {

struct GarageCar;
class GtData;

struct OnlineCar {
    enum class Kind : u8 { Disc = 0, Garage = 1, Mod = 2, Arcade = 3 };
    Kind kind = Kind::Disc;
    std::string car;  // database car label (garage, arcade: the base car)
    std::string name; // display name as the owner's game shows it
    u8 paint = 0;
    // Garage car.
    std::array<u64, 27> parts{};
    sim::CarSettings settings;
    float engine_wear_m = 0, oil_m = 0; // CarCondition (engine output factor)
    std::string wheel;                  // fitted wheel (wheel/<label>), "" = stock
    // Mod car (a garage mod car too). A garage car's package and every donor travel after the digest, only with it; older
    // games' descriptors have none.
    std::string package; // lower-case hex SHA-256 of the car's package
    u32 package_size = 0;
    std::string donor;   // the disc car under it (data::ModCar::donor); "" = not known
    // Arcade car.
    std::string arcade; // arcade car label (table 35), e.g. "nsx_s_zero_97_290"
    // Chosen in the lobby (docs/dev/ONLINE.md "Tires and settings"): a disc, mod or arcade car's tires (a tire type,
    // kTireTypes; -1: the car's own) and a disc or mod car's settings (none: its parts' stock settings). A garage car
    // carries both in its parts and settings. They travel after the digest (older games ignore them, and build another
    // digest).
    int tires = -1;
    std::optional<sim::CarSettings> tune;
    // A custom colour (race/custom_paints.h; docs/dev/ONLINE.md "Custom colours"), bytes R, G, B: `paint` is then its finish
    // (the paint a game without it shows). Travels with the lobby tires (a disc, mod or arcade car's; no physics, so not in
    // the digest).
    std::optional<u32> color;
    // A livery's package (game/livery_package.h): lower-case hex SHA-256 and size, after the colour (lobby flag 4; a mod
    // car's colour and livery are flags 8 and 16). Others
    // without it see `paint` (and the colour).
    std::string livery;
    u32 livery_size = 0;
    // The owner's online_car_digest (absent from older games' descriptors; a protocol-3 game's held another digest, but
    // those games cannot join a protocol-4 lobby).
    std::optional<std::array<u8, 32>> digest;
};

constexpr size_t kMaxOnlineCarBytes = 1024;

// What travels beside a car's descriptor in its own message (net::Msg::CarExtra; docs/dev/ONLINE.md "Mod wheels"),
// which older games ignore: the car's mod wheel and its package (game/wheel_package.h), so a player who lacks the wheel
// can download it. The wheel is the one the car wears (a garage car's fitted wheel, a mod car's own); none: no mod
// wheel.
struct OnlineCarExtra {
    std::string wheel;         // the mod wheel's label (vfs/mod_wheels.h)
    std::string wheel_package; // lower-case hex SHA-256 of its package
    u32 wheel_package_size = 0;
    bool operator==(const OnlineCarExtra&) const = default;
};
Bytes encode_online_car_extra(const OnlineCarExtra& e);
std::optional<OnlineCarExtra> decode_online_car_extra(ByteSpan data); // nullopt on malformed input

// A mod car another player can download: one from the lobby's car list, or a garage mod car with its package.
inline bool online_car_is_mod(const OnlineCar& c) {
    return c.kind == OnlineCar::Kind::Mod || (c.kind == OnlineCar::Kind::Garage && !c.package.empty());
}
// Whether this machine offers another player's mod car for download: a mod car with its package that is not installed
// here, whose donor is a disc car of this database. One whose donor is not known (an older game's descriptor) is not
// offered.
bool mod_download_offered(const data::CarDatabase& db, const OnlineCar& c);

Bytes encode_online_car(const OnlineCar& c);
std::optional<OnlineCar> decode_online_car(ByteSpan data); // nullopt on malformed input

// A disc or mod car from the database (kind Disc or Mod, a mod car with its donor; its package fields are
// filled by the caller from game/mod_package.h).
OnlineCar online_car_from_db(const data::CarDatabase& db, const std::string& label, u8 paint);
// A GT Mode garage car (a mod car's donor too; its package fields are filled by the caller, as for a mod car from the
// database).
OnlineCar online_car_from_garage(const data::CarDatabase& db, const GarageCar& g);
// An arcade class car (table 35 label); kind Disc with an empty car when the label is unknown.
OnlineCar online_car_from_arcade(const data::CarDatabase& db, const std::string& arcade, u8 paint);

// The car's spec on this machine: the disc car, the garage car rebuilt from its parts and
// settings (with its engine condition), the installed mod car, or the arcade car with its
// arcade tyres for `course` (dirt courses: the dirt tyres, race::arcade_car). nullopt with
// *error when the car (or a part) is not in this database. An arcade car is found by its
// arcade label; its base car may have another label here when this machine builds the same
// spec (the descriptor's digest), as the regional twins of a car do.
std::optional<sim::CarSpec> online_car_spec(const data::CarDatabase& db, const OnlineCar& c, std::string* error = nullptr,
                                            const std::string& course = {});

// Our car in paint index `paint` of its model's list here: a custom colour goes as its colour and finish (garage
// cars wear their own paints).
void set_online_car_paint(const data::CarDatabase& db, OnlineCar& c, int paint);
// The name its custom colours and liveries are kept under here (race::paint_key); "" when the car is not here.
std::string online_paint_key(const data::CarDatabase& db, const OnlineCar& c);
// The paint index this machine draws `c` in: its custom colour's (added for the session when not installed here, as
// `owner`'s), else its paint.
int online_car_local_paint(const data::CarDatabase& db, const OnlineCar& c, const std::string& owner = {});

// The database car this machine draws `c` as: an arcade car's base car on this disc (a regional
// twin may carry another label than the owner's), else its own label; "" when it is not here.
std::string online_car_base(const data::CarDatabase& db, const OnlineCar& c);

// --- The same car on every machine (docs/dev/ONLINE.md "Cars") ---

// The car's parameter block P (car + 0x10, sim::exact::race_params) as an online race builds it on this machine from this
// database: the descriptor's equipment (a garage car's parts and settings, an arcade car's parts with its road tyres, a disc
// or mod car's own parts), NTSC-U's rules at 60 steps a second (every online race's), a road course, a player's entry with
// ASM and TCS on, the descriptor's engine condition. nullopt when the car cannot be built here.
std::optional<sim::exact::ParamImage> online_car_params(const data::CarDatabase& db, const sim::exact::ProgramData& d,
                                                        const OnlineCar& c);
// SHA-256 of online_car_params. The exact core builds P bit for bit alike on every platform (its platform hashes), so
// machines compare the bytes exactly: a different digest means this disc's data for the car differs where it reaches P.
std::optional<std::array<u8, 32>> online_car_digest(const data::CarDatabase& db, const sim::exact::ProgramData& d,
                                                    const OnlineCar& c);

// Another player's car on this machine.
enum class CarHere : u8 {
    Ok,
    ModMissing, // a mod car not installed here (online_car_is_mod): offered for download (mod_download_offered), else a
                // stand-in
    Unknown,    // the car, a part of it, its arcade car or a mod car's donor is not in this database
    Differs,    // this machine builds another spec (the descriptor's digest)
    NoModel,    // this disc has no body model for it
    Illegal,    // a garage car GT Mode cannot build: a part or a setting no tune shop or Settings page gives it
};
// `has_model(model)`: this disc has cars/day/<model>. `d`: this machine's program tables (null: no exact core here, the
// digest is not compared; such a machine cannot race online anyway). A descriptor without a digest is not compared. A
// garage car's parts and settings must be ones GT Mode gives it (garage_setup_problem, in this database); `why` gets
// the reason ("front spring rate out of range").
CarHere online_car_here(const data::CarDatabase& db, const sim::exact::ProgramData* d, const OnlineCar& c,
                        const std::function<bool(const std::string& model)>& has_model, std::string* why = nullptr);
// The car cannot race here (the lobby refuses Ready and the start).
inline bool car_here_blocks(CarHere h) {
    return h == CarHere::Unknown || h == CarHere::Differs || h == CarHere::NoModel || h == CarHere::Illegal;
}
// "is not on this disc", "is different on this disc", "has no model on this disc", "is not a legal setup" ("" otherwise).
const char* car_here_text(CarHere h);

// The disc this machine races online (net::OnlineDisc; docs/dev/ONLINE.md "Discs"): a Gran Turismo 3 release in the
// known list with its own files is "gt3", whatever its region; any other disc is its files' fingerprint. `info` null (no
// disc image): the game the files are.
net::OnlineDisc online_disc(const DiscInfo* info, GameKind game);

// --- Arcade classes ---
// The arcade's road and rally classes (gcf tag 14) in its class page's order: 1 "CLASS_C",
// 2 "CLASS_B", 3 "CLASS_A", 4 "CLASS_S", 5 "CLASS_DIRT" (rally cars); 0 = none.
constexpr int kArcadeClasses = 5;
const char* arcade_class_tag(int cls);  // "CLASS_C" ... ("" for none)
const char* arcade_class_name(int cls); // "Class C" ... "Rally cars"
int arcade_class_index(const std::string& tag);
// The class whose list holds `label` (an arcade car, or a mod car with an [arcade] class).
int arcade_class_of(const GtData& gd, const std::string& label);

// Max power (PS) and its rpm the way the original computes the figure its menus show for a
// built car: the full-throttle torque curve times the engine condition factor `condition`
// (physics §10.3; 1 = a fresh engine) sampled every 100 rpm from the first curve point
// (rounded to 100 rpm) up to the rev limit; power = (N*m / 9.8) * rpm / 716.2. The peak
// torque (kgf.m) and its rpm come from the same samples, the first strictly greater one.
struct PowerPeak {
    float ps = 0;
    int rpm = 0;
    float kgfm = 0;
    int torque_rpm = 0;
};
PowerPeak spec_power_peak(const sim::CarSpec& spec, float condition = 1);
// Peak power at the crank (PS) of a spec (spec_power_peak().ps).
float spec_power_ps(const sim::CarSpec& spec, float condition = 1);
// The integer a menu shows for a power in PS in the language's units: HP, BHP and CV are
// PS x 0.98619, and the value is truncated, not rounded. power_unit() is the label printed
// after it ("PS", "HP", "BHP", "CV").
int display_power(float ps, const Units& units);
const char* power_unit(const Units& units);
// The integer a menu shows for a catalog torque (the engine record's kgf.m x 100) in the
// language's unit, truncated: ft.lb is kgf.m x 7.2329. torque_unit() is its label ("kgf.m",
// "ft.lb").
int display_torque(int kgfm_x100, const Units& units);
const char* torque_unit(const Units& units);
// An engine's catalog torque as the car pages print it: display_torque() with two decimals, the
// unit and the record's rpm text ("489.66ft.lb/3700rpm"); empty when the engine is missing or
// its torque shows as 0.
std::string catalog_torque_text(const data::CarDatabase& db, u64 engine_id, const Units& units);

// Highest speed the car's gearing allows at its rev limit (m/s): no driven car goes faster on
// the flat (plausibility checks).
float geared_top_speed(const sim::CarSpec& spec);

// --- Tires and settings (docs/dev/ONLINE.md "Tires and settings") ---

// A tire type is a tyre stage (the tyre records' +0x10): 0 the car's own (its stock set), 1 sports, 2 .. 8 the racing
// compounds from super-slick to super-soft, 9 simulation, 10 and 11 the arcade's racing and drift tires (arcade cars).
constexpr int kTireTypes = 12;
constexpr u16 kAllTires = (1u << kTireTypes) - 1;
// "Stock tires", "Sports tires", "Racing Super-slick tires", ... (the names GT3's parts pages give them).
const char* tire_type_name(int type);
// The tire types `c` can race on: a disc, mod or garage car's sets GT Mode fits on it (fittable_parts), an arcade car's sets
// the database has for its base car (its own two and the tune shop's).
std::vector<int> online_tire_choices(const data::CarDatabase& db, const OnlineCar& c);
// Whether GT Mode fits tire type `type` (0 .. 9) on disc or mod car `label` (its own set, or the tune shop's that fit it).
bool gt_mode_fits_tires(const data::CarDatabase& db, const std::string& label, int type);
// Ours (Quick race's tire choice): disc or mod car `label`'s parts on tire type `type` (0 .. 11): 0 its own, else the set of
// that stage (the tyre records' +0x10) of its own tyres' family (their +0x08). nullopt when the family has none.
std::optional<std::array<u64, 27>> car_parts_on_tires(const data::CarDatabase& db, const std::string& label, int type);
// The tire types (0 .. 9) Quick race's free tire choice offers disc or mod car `label`: those GT Mode fits on it, else (a car
// GT Mode's shop has no tires for) every one its tyres' family has.
std::vector<int> race_tire_types(const data::CarDatabase& db, const std::string& label);
// The tire type `c` races on (on a road course): its chosen one, else a garage car's fitted set, a disc or mod car's own (0),
// an arcade car's racing set (10). -1 when not known here.
int online_car_tires(const data::CarDatabase& db, const OnlineCar& c);
// Puts `c` on tire type `type`, one of online_tire_choices: a garage car's tire parts, else OnlineCar::tires (0: the car's
// own, which a disc or mod car sends as -1). False when the car has no such set.
bool set_online_car_tires(const data::CarDatabase& db, OnlineCar& c, int type);
// A disc, mod or garage car's parts as it races: a garage car's, a disc or mod car's own with its chosen tires. nullopt for an
// arcade car (its variant's parts) or a car not in this database.
std::optional<std::array<u64, 27>> online_car_parts(const data::CarDatabase& db, const OnlineCar& c);
// Its settings with those parts: a garage car's, a disc or mod car's tune, else the parts' stock settings.
std::optional<sim::CarSettings> online_car_settings(const data::CarDatabase& db, const OnlineCar& c);
// Whether its settings can be changed in the lobby: a disc, mod or garage car of this database (not an arcade car).
bool online_car_tunable(const data::CarDatabase& db, const OnlineCar& c);
// Gives `c` settings `s` (a garage car's, else OnlineCar::tune; none when they are the parts' stock settings).
void set_online_car_settings(const data::CarDatabase& db, OnlineCar& c, const sim::CarSettings& s);
// Settings as text ("-3000,3500,...": every word, in the descriptor's order) and back (nullopt when malformed): a car's lobby
// settings kept in the config.
std::string settings_text(const sim::CarSettings& s);
std::optional<sim::CarSettings> settings_from_text(const std::string& text);

// --- Lobby car rules (docs/dev/ONLINE.md "Lobby car rules") ---

// A lobby's rules. Each choice is 0 for "any car".
struct CarRules {
    bool allow_mods = true;  // mod cars may race
    bool stock_only = false; // no tuned garage cars (GtMode::tuned: GT3's own test, parts only)
    int max_ps = 0;          // power limit at the crank (PS, the car's own spec)
    int car_class = 0;       // 1..5: only that class's cars (car_class(); arcade_class_tag)
    int category = 0;        // 1 production cars, 2 race and rally cars (car +0xF1)
    int drive = 0;           // as GT3's events count it: 1 FF, 2 FR, 3 4WD, 4 MR, 5 RR
    int aspiration = 0;      // 1 NA, 2 turbo
    bool stock_settings = false; // every car on the stock settings its parts give (no settings changed)
    u16 tires = kAllTires;   // the tire types allowed (bit n: type n, kTireTypes)
    bool dirt_course = false; // the course is dirt: the arcade's class page refuses the road
                              // classes there, and the rally class on road courses (and every car
                              // races on dirt tires there: the tire rule does not apply)
    bool any() const {
        return allow_mods && !stock_only && !stock_settings && !max_ps && !car_class && !category && !drive && !aspiration &&
               (tires & kAllTires) == kAllTires;
    }
};
constexpr int kDriveRules = 5, kCategoryRules = 2, kAspirationRules = 2;
const char* drive_rule_name(int drive);        // "FF" ... ("any" for 0)
const char* category_rule_name(int category);  // "production cars", "race and rally cars"
const char* aspiration_rule_name(int aspiration); // "NA", "turbo"
// "Class B, FR, NA, at most 300 PS" ("any car" when there is no rule).
std::string car_rules_summary(const CarRules& r);

// What the rules look at, from the car as this machine builds it.
struct CarFacts {
    bool known = false;   // the car is in this machine's database
    bool built = false;   // its spec could be built here (power known)
    float power_ps = 0;   // peak at the crank (a garage car with its engine condition)
    int drive = 0;        // 1 FF, 2 FR, 3 4WD, 4 MR, 5 RR (CarRules::drive); 0 = unknown
    bool turbo = false;   // turbo kit fitted (as GT3's events read it: turbo kit record +0x11)
    int category = 0;     // car +0xF1: 0 production, 1 race, 2 rally
    bool tuned = false;   // a garage car GT3 counts as tuned (GtMode::tuned), its tires not counted (the tire rule's)
    bool settings_changed = false; // settings off the stock ones its parts give (a garage car's, lobby settings)
    int tires = -1;       // the tire type it races on (online_car_tires)
    int tires_rear = -1;  // a garage car's rear set's (GT Mode can fit the rear set apart); -1 for the others
    int arcade_class = 0; // the class list it is in (arcade cars, mod cars with one); 0 = none
    float kg_per_ps = 0;  // weight per power: the spec's mass less 120 kg over its power (built)
    int weight_class = 0; // the class of that weight per power (data::class_by_weight), 1..4
    std::string setup;    // a garage car (or a disc or mod car with lobby tires or settings) GT Mode cannot build: why
                          // (garage_setup_problem); "" otherwise
    bool mod = false;     // a mod car: the descriptor names one (online_car_is_mod), or it is one in this database
};
// `gd` (may be null) gives the arcade class lists.
CarFacts online_car_facts(const data::CarDatabase& db, const GtData* gd, const OnlineCar& c);

// A car's class online: the class list it is in, else as GT3 classes a garage car in Single
// Race: on a dirt course a rally car, on a road course by its weight per power. 0 = unknown.
int car_class(const CarFacts& f, bool dirt_course);
// "Class A, 4.2 kg/PS", "Class S, arcade car", "Rally cars, dirt course".
std::string car_class_text(const CarFacts& f, bool dirt_course);

// Whether a car may race under a lobby's rules; `why` says what breaks them. A car that is not
// on this machine (a mod car it lacks) passes the checks that need it. A garage car GT Mode cannot
// build (CarFacts::setup) races under no rules.
bool car_meets_rules(const OnlineCar& c, const CarFacts& f, const CarRules& r, std::string* why = nullptr);

// The garage car's gearbox is a racing one (gear part +0x10 != 0): the transmission whine.
bool online_car_racing_gearbox(const data::CarDatabase& db, const OnlineCar& c);

} // namespace gt3r::game
