#pragma once

// Player-made GT Mode events: mods/<id>/events/<name>.ini (format: docs/MODDING.md "Adding
// events"), written by hand or by the Event creator.
//
// An event is one or more races, each on a course of the disc with its laps and opponents, run as
// single races or as a championship, with entry rules, prize money and an optional prize car. Each
// race becomes a record of the ordinary event table, cloned from a disc event (the file's `base`,
// else a GT Mode race of the disc) with the file's values written over it, so GT Mode's entry
// checks, race information, prize pages and results work on it as on the disc's own. The race codes
// start with data::kModEventPrefix. The menus list the event on a league page of the disc
// (game/gt_mode_mods.cpp).

#include "base/config.h"
#include "game/data/car_database.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r::data {

// Parses a definition (`id`: the file's name without .ini). nullopt with *error on a hard error;
// unknown keywords, out-of-range numbers and dropped values go to *warnings (unknown keys are ignored).
// GT4 campaigns have longer championships.
std::optional<ModEventDef> parse_mod_event(std::string_view text, const std::string& id, std::string* error,
                                           std::vector<std::string>* warnings = nullptr, int round_limit = ModEventDef::kMaxRaces);
// All three titles keep the player's entry at index 0. File places are one-based
// (0 means last), simulation slots are zero-based. The remaining entries keep
// their relative order, including repeated models with different drivers.
int mod_event_player_slot(size_t opponents, int place);
std::vector<int> mod_event_places(size_t opponents, int place);
// Recognize a race's optional sections before validating their round, keys and values.
bool mod_event_rule_section(std::string_view section);
// A race's tire wear or fuel usage scale (ModEventRace::tire_wear_scale): "default" 0, "1x" 1, "2x" 2, "4x" 4 (any case);
// none for anything else. mod_event_scale_key writes one back ("default" for 0).
std::optional<int> mod_event_scale(std::string_view text);
const char* mod_event_scale_key(int scale);
// The definition as a file parse_mod_event reads back. `picture` and `icon` are written as given
// (the creator passes them relative to the mod folder).
std::string format_mod_event(const ModEventDef& def);

// The language of a file's title.<code> or description.<code> key, as either game's menus name it (any case): "JP",
// "US", "GB" (GT3's "BR"), "FR", "DE" ("GR"), "IT", "ES" ("SP"), "PT", "KR", "CN" or "TW". "" for any other code.
std::string mod_event_language(std::string_view code);
// The text for the menus of `language` (either game's code): its own of `localized`, else the other English's (US for GB,
// GB for US), else `fallback`.
const std::string& mod_event_text(const std::map<std::string, std::string>& localized, const std::string& fallback,
                                  std::string_view language);
inline const std::string& mod_event_title(const ModEventDef& d, std::string_view language) {
    return mod_event_text(d.titles, d.title, language);
}
inline const std::string& mod_event_description(const ModEventDef& d, std::string_view language) {
    return mod_event_text(d.descriptions, d.description, language);
}

// The race codes' stem for an event of a mod ("X" + the mod and file names).
std::string mod_event_series(const std::string& mod, const std::string& id);

// Adds the event's race records (and its regulation, when it names its cars) to the database.
// Call db.rebuild() afterwards; load_mod_event_files does. False with *error when the event cannot
// run on this disc (a course or every opponent missing). What it leaves out or changes goes to *warnings.
bool add_mod_event(CarDatabase& db, const ModEventDef& def, std::string* error, std::vector<std::string>* warnings = nullptr);

// Loads definition files, in order (a file loaded again replaces its event; another file whose codes are an event's
// already is refused, the first keeping them).
// CarDatabase::load does this for every enabled mod after the mod cars, from the VFS's mod list
// (Vfs::kModCarsList). Errors are logged and kept in db.mod_car_errors(), warnings in db.mod_car_warnings(), each
// "<file>: <text>".
void load_mod_event_files(CarDatabase& db, const std::vector<std::string>& files, const std::string& mod = {});

// The arcade race whose driving a race's skill (0 Easy .. 3 Professional) takes, as Quick race's
// skills do: A{E,N,H,P}ST0001, on dirt A?AD0001; "" when the disc lacks it.
std::string mod_event_skill_event(const CarDatabase& db, int skill, bool dirt);

// A tune's parts: its car's own with each tune-shop item it names fitted (tyres as a pair); items the car has no
// part for go to *left_out. nullopt without the car.
std::optional<std::array<u64, 27>> mod_event_tune_parts(const CarDatabase& db, const ModEventTune& t,
                                                        std::vector<std::string>* left_out = nullptr);

// What a game's race records hold of ModEventLimits: the tire rules (bit 1 << ModEventLimits::tires), the other entry
// limits, and the longest time limit (minutes).
struct ModEventLimitsHeld {
    unsigned tires = 0;
    bool years = false, power = false, weight = false, length = false, country = false;
    int max_time_limit = 0;
};
// GT3's: the dirt-tire rule (event +0x1D2 = 9) and a time limit in a byte (+0x1E4, minutes); its entry check has no
// other limit (gt_mode §8.3).
constexpr ModEventLimitsHeld kGt3LimitsHeld{1u << kModEventTireDirt, false, false, false, false, false, 255};
// The limits a game holds: the rest left out, and a time limit past the game's longest cut to it, each with a warning
// ("[entry] min_power: this game has no power limit").
ModEventLimits mod_event_limits_held(const ModEventLimits& l, const ModEventLimitsHeld& held, std::vector<std::string>* warnings);

// The Event creator's words for the limits: the summary of the car rules ("dirt tires", "500 PS or more", "1970-1979"),
// the time limits it offers up to `most` minutes (0 first: none, the race runs laps; `now` added in its place when it is
// not one of them) and a time limit's name ("None (laps)", "45 minutes", "2 hours").
std::vector<std::string> mod_event_limits_summary(const ModEventLimits& l);
std::vector<int> mod_event_time_limit_choices(int most, int now = 0);
std::string mod_event_time_limit_name(int minutes);

// Names in the files and in the creator.
const char* license_key(int license);       // "none", "b", "a", "ib", "ia", "s", "r"
const char* drivetrain_key(int drivetrain); // "any", "ff", "fr", "4wd", "mr", "rr"
const char* aspiration_key(int aspiration); // "any", "na", "turbo"
const char* car_class_key(int car_class);   // "any", "race", "tuned", "stock"

} // namespace gt3r::data
