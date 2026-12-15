#pragma once

// Where a mod car is sold and which maker and brand it gets, for any game: each game supplies its
// own data (its cars' maker and brand numbers, the dealers its menus have) and applies the result
// to its own records and pages.
//
// A car record carries two numbers: its maker (the dealer map's) and its brand (the name the
// menus show for it: a tuner's cars, NISMO's or Spoon's, have their own brand and their maker's
// number). A car file's `[car] maker` names a maker or a brand; the car gets the numbers most of
// the disc's own cars of that name have. A name the game does not know (a typo) and no mod's
// makers/*.ini defines leaves the car its donor's maker, with a warning (not_a_maker_warning). A dealer sells the cars of its brand; a brand no dealer
// sells has its cars sold at its maker's dealer, with a warning on the Mods page.

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r::data {

// A name as `[car] maker` and the game's makers and brands are compared: lower case, without
// spaces, dashes, dots, underscores and apostrophes ("Tommy kaira" = "TommyKaira", "Mine's" = "mines": a game
// whose key for a name is written without its apostrophe still matches).
std::string maker_match_key(std::string_view name);

// A car's maker, brand and country numbers (-1: the game has no such number).
struct MakerIds {
    int maker = -1, brand = -1, country = -1;
    bool operator==(const MakerIds&) const = default;
};

// The numbers most of `cars` have (the first of the most common, in the order given); none for an
// empty list. `cars` are the disc's own cars of one name or brand.
std::optional<MakerIds> usual_ids(const std::vector<MakerIds>& cars);

// A dealer's shelf: the brand's own cars (a disc dealer of that brand), another list of the
// brand's (a game's tuners' complete cars), or its maker's dealer.
enum class DealerShelf { Brand, BrandOther, Maker, None };

struct DealerName {
    std::string key;  // what the game's lists or pages are found by
    std::string name; // what the warning shows
};

struct DealerChoice {
    DealerShelf shelf = DealerShelf::None;
    std::string key;     // the brand's or maker's key the car goes under (empty for None)
    std::string warning; // for the Mods page; empty when the brand's own dealer sells it
};

// Where a car of `brand` and `maker` is sold: its brand's dealer when `sells(Brand, brand key)`,
// else `sells(BrandOther, brand key)`, else its maker's when `sells(Maker, maker key)` (a warning
// that no dealer sells the brand's cars, unless the two have one name), else nowhere (a warning
// that no dealer sells them). An empty brand key goes straight to the maker's dealer.
DealerChoice choose_dealer(const DealerName& brand, const DealerName& maker,
                           const std::function<bool(DealerShelf, const std::string&)>& sells);

// The Mods page's warnings.
// A `[car] maker` that names no maker or brand of the game and no mod's maker: the car keeps its
// donor's maker and brand, and is sold where the donor's cars are.
std::string not_a_maker_warning(const std::string& name);
std::string sold_at_maker_warning(const std::string& brand, const std::string& maker);
std::string no_dealer_warning(const std::string& brand);

} // namespace gt3r::data
