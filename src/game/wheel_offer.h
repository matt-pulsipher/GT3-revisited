#pragma once

// Each car can offer two different mod rims, front first. Its equipment and
// definition still decide which axle wears each wheel.
#include "base/bytes.h"

#include <string>
#include <vector>

namespace gt3r::net {
class Reader;
class Writer;
}

namespace gt3r::game {

struct WheelOffer {
    std::string label, hash;
    u32 size = 0;
    bool operator==(const WheelOffer&) const = default;
};
using WheelOffers = std::vector<WheelOffer>;

bool write_wheel_offers(net::Writer& w, const WheelOffers& wheels);
bool read_wheel_offers(net::Reader& r, WheelOffers& wheels);

} // namespace gt3r::game
