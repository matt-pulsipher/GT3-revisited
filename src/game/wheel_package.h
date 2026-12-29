#pragma once

// Mod wheel packages: what an online player sends when another player lacks the mod wheel on
// their car (docs/dev/ONLINE.md "Mod wheels"), as a mod car travels (game/mod_package.h).
//
// A package is the wheel's definition (wheels/<label>.ini, written afresh: its label, brand,
// rims, tile, sale, maker's logo, shape and turning rim) and the files it references (its glTF rims, at most
// two, its turning rim, and its pictures, at most two), as one blob whose SHA-256 is its identity. A rim that is
// the disc's own ("disc:<wheel>") travels as that name only: the receiver's disc must have it.
//
// Packages come from other players, so everything is checked before it is written or loaded
// (parse_wheel_package the structure, then validate_wheel_package the rest):
// - structure: magic, at most 6 files, kMaxPackageBytes in all, per-type caps, plain relative paths
//   (safe_package_path); only wheels/<label>.ini (exactly one), .glb and .png;
// - the definition parses (its shape within range), names the advertised label, a label that is
//   no wheel of this disc, its disc rims are on this disc, and the files it references are exactly
//   the package's other files;
// - pictures: PNG, at most 2048 x 2048; rims: GLBs that load with textures of at most
//   2048 x 2048 and at most 500,000 vertices.
// It installs as a mod car's package does (install_mod_package: mods/dl-<hash>/, priority -100,
// every picture and rim our own encoding).

#include "base/bytes.h"
#include "game/wheel_offer.h"
#include "game/mod_package.h"

#include <map>
#include <optional>
#include <string>

namespace gt3r {
class Vfs;
namespace net { class Session; }
}

namespace gt3r::game {

constexpr size_t kMaxWheelPackageFiles = 6;

// A fitted wheel overrides both axles. Offer each distinct mod rim once, in axle order.
std::vector<std::string> wheels_to_share(const Vfs& vfs, const std::string& fitted, const std::string& front, const std::string& rear);

// Cache successful offers and failed builds for this session and mod scan.
using WheelCache = std::map<std::string, WheelOffer>;
WheelOffers offer_wheels(net::Session& session, WheelCache& cache, const Vfs& vfs, const std::vector<std::string>& labels,
                            std::string* error = nullptr);

// The session already checked the hash. Check the offer and contents before installing.
std::optional<std::string> install_wheel_package(const WheelOffer& offer, ByteSpan blob, const Vfs& vfs,
                                                const std::string& mods_dir, const std::string& from, std::string* error);

// The package of the enabled mod wheel `label` (nullopt with *error when there is none, or a file is missing).
std::optional<Bytes> build_wheel_package(const Vfs& vfs, const std::string& label, std::string* error = nullptr);
Bytes serialize_wheel_package(ModPackage p);
// Structure only (magic, counts, sizes, paths, file types). ModPackage::label is the wheel's.
std::optional<ModPackage> parse_wheel_package(ByteSpan blob, std::string* error = nullptr);
// The checks after the structure (see above) on a parsed package, against this machine's disc (`vfs`).
bool validate_wheel_package(const ModPackage& p, const Vfs& vfs, const std::string& expected_label,
                            std::string* error = nullptr);

} // namespace gt3r::game
