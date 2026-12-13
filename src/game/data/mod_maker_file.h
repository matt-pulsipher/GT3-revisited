#pragma once

// A mod's maker file, mods/<id>/makers/<key>.ini, for any game: the [maker] section's values as
// written, the file's name as the maker's key, and warnings for what the file holds that no game
// reads. Each game checks the values against its own pages and places the maker (GT3 Revisited:
// load_mod_maker_file in game/data/mod_cars.h).
//
//   [maker]
//   name = Tesla           ; what the pages show; the cars' [car] maker names it
//   country = US           ; a country code: JP US GB DE FR IT AU KR BE NL SE ES
//   region = us            ; a region of GT3's dealer map: jp us gr fr it uk bel aus (country wins)
//   description = ...      ; the region or country page's line about it
//   icon = images/x.png    ; the files of the mod, from its folder
//   logo = images/y.png
//   background = images/z.png
//   kind = tuner           ; maker (the default) or tuner
//   shop = ...             ; passed on as written
//
// Every key is read once: a key given again in the file is warned about and its first value kept.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r::data {

struct ModMakerFile {
    std::string key;     // the file's name, lower case
    std::string name;    // as written
    std::string country; // upper case; empty when the file gives none
    std::string region;  // lower case; empty when the file gives none
    std::string description, icon, logo, background; // as written (paths relative to the mod)
    std::string kind;    // lower case; empty when the file gives none
    std::string shop;    // as written
};

// The maker file `text`, whose file name (without .ini) is `key`; none, with `error` set, when the
// key is not 1-40 characters of a-z, 0-9 and _ (after lower-casing) or the file gives no name.
// `warnings` gets a line for each key or section a maker file does not have, each key given twice,
// and a region and country that name different places. The country and region are not checked
// against a game's list: each game does that (country_of_gt3_region helps).
std::optional<ModMakerFile> parse_mod_maker_file(std::string_view text, const std::string& key, std::string* error,
                                                 std::vector<std::string>* warnings = nullptr);

// The country codes a maker file may give (GT4's countries), in the order the docs list them.
const std::vector<std::string>& mod_maker_countries();
bool is_mod_maker_country(std::string_view code);

// GT3's dealer map regions and the country each one is: jp JP, us US, gr DE, fr FR, it IT, uk GB,
// bel BE, aus AU. Empty for a name that is no region, or a country with no region.
std::string country_of_gt3_region(std::string_view region);
std::string gt3_region_of_country(std::string_view country);

} // namespace gt3r::data
