#pragma once

// CarExtra is separate from the car record. A wheel is offered for download only.
// The car definition and fitted equipment still decide which axle wears it.
#include "base/bytes.h"

#include <optional>
#include <string>
#include <vector>

namespace gt3r::game {

struct WheelOffer {
    std::string label, hash;
    u32 size = 0;
    bool operator==(const WheelOffer&) const = default;
};

struct OnlineCarExtra {
    std::vector<WheelOffer> wheels; // up to two distinct packages, front first
    bool operator==(const OnlineCarExtra&) const = default;
};
Bytes encode_online_car_extra(const OnlineCarExtra& e);
std::optional<OnlineCarExtra> decode_online_car_extra(ByteSpan data);

} // namespace gt3r::game
