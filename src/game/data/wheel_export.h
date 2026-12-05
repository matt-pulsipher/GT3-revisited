#pragma once

// A car's stock wheels at the wheel shop (docs/MODDING.md "Selling a car's stock wheels"): the
// player puts the rim a disc car comes on into the wheel shop of the same disc, as a mod wheel
// (vfs/mod_wheels.h) whose rim is the disc's own ("disc:<rim>"), so nothing is copied off the disc.
//
// One mod per disc holds them all, mods/wheels_<suffix>/ (car_export.h export_suffix), on for that
// disc only (mod.ini discs = <disc key>), with a definition per rim:
//
//   wheels/<rim>_stock.ini   [wheel] label = <rim>_stock, brand = <the car's maker>,
//                            model = disc:<rim>, for_sale = yes
//
// The label is the rim's name with "_stock" added, not the rim's own: a mod wheel is served where
// the disc keeps its rims under its label (Vfs::WheelDirs), so it cannot take the name of the disc
// rim it is drawn from, and saves, replays and online races then tell a bought copy of the rim
// from a car on its stock wheels.
//
// A game names its cars' stock rims its own way (GT3: after the car's body model, wheel/<model>);
// the caller gives the rim. Shared by every game the engine runs: the disc's rim folders come from
// the Vfs (Vfs::wheel_dirs).

#include <string>
#include <string_view>

namespace gt3r {
class Vfs;
}

namespace gt3r::data {

// The mod folder name of a disc's stock wheels: "wheels_<suffix>" ("us" -> "wheels_us").
std::string stock_wheels_mod_id(std::string_view disc_key);
// The label a stock rim is sold under: "<rim>_stock".
std::string stock_wheel_label(std::string_view rim);

// Whether `rim` can be sold: a rim of the disc itself (in its races' rim folder, not a mod's)
// whose label is a valid mod wheel label and no wheel of the disc. *why says why not.
bool can_export_stock_wheel(const Vfs& vfs, const std::string& rim, std::string* why = nullptr);
// Whether the mod folder `mod_dir` sells `rim` (its definition is there).
bool stock_wheel_exported(const std::string& mod_dir, const std::string& rim);

// Writes the definition of `rim` into `mod_dir` (created, with its mod.ini when missing: `source`
// names the disc, `disc_key` is the disc it is for). `brand`: the wheel shop maker (the car's maker);
// `car`: the car's name, for a comment. false with *error when a file cannot be written.
bool export_stock_wheel(const std::string& mod_dir, std::string_view disc_key, const std::string& source,
                        const std::string& rim, const std::string& brand, const std::string& car,
                        std::string* error = nullptr);
// Removes the definition of `rim`; then the mod folder, when nothing but its mod.ini is left.
// false with *error when the definition is there and cannot be removed.
bool remove_stock_wheel(const std::string& mod_dir, const std::string& rim, std::string* error = nullptr);

} // namespace gt3r::data
