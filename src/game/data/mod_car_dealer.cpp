#include "game/data/mod_car_dealer.h"

#include "base/config.h"

namespace gt3r::data {

std::string maker_match_key(std::string_view name) {
    std::string s = to_lower(trim(name));
    std::erase_if(s, [](char c) { return c == ' ' || c == '-' || c == '_' || c == '.' || c == '\''; });
    return s;
}

std::optional<MakerIds> usual_ids(const std::vector<MakerIds>& cars) {
    std::vector<std::pair<MakerIds, int>> counts; // (in the order first seen)
    for (const MakerIds& c : cars) {
        bool found = false;
        for (auto& [ids, n] : counts)
            if (ids == c) ++n, found = true;
        if (!found) counts.push_back({c, 1});
    }
    std::optional<MakerIds> best;
    int most = 0;
    for (const auto& [ids, n] : counts)
        if (n > most) best = ids, most = n;
    return best;
}

DealerChoice choose_dealer(const DealerName& brand, const DealerName& maker,
                           const std::function<bool(DealerShelf, const std::string&)>& sells) {
    if (!brand.key.empty() && sells(DealerShelf::Brand, brand.key)) return {DealerShelf::Brand, brand.key, {}};
    if (!brand.key.empty() && sells(DealerShelf::BrandOther, brand.key)) return {DealerShelf::BrandOther, brand.key, {}};
    const std::string& who = brand.name.empty() ? maker.name : brand.name;
    if (!maker.key.empty() && sells(DealerShelf::Maker, maker.key))
        return {DealerShelf::Maker, maker.key,
                brand.key.empty() || maker_match_key(who) == maker_match_key(maker.name) ? std::string()
                                                                                         : sold_at_maker_warning(who, maker.name)};
    return {DealerShelf::None, {}, no_dealer_warning(who)};
}

std::string not_a_maker_warning(const std::string& name) {
    return "[car] maker '" + name + "' is not a maker of this game: the donor's is kept";
}

std::string sold_at_maker_warning(const std::string& brand, const std::string& maker) {
    return "no dealer sells " + brand + "'s cars: sold at " + maker + "'s";
}

std::string no_dealer_warning(const std::string& brand) {
    return "no dealer sells " + brand + "'s cars: a makers/*.ini in the mod can add one";
}

} // namespace gt3r::data
