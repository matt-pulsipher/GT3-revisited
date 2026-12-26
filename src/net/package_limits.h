#pragma once

#include "base/bytes.h"

namespace gt3r::net {

// Size of one complete serialized offer, including its headers. A lobby can have
// both kinds of link, so even a relayed guest must be able to read a larger offer.
constexpr u32 kMaxPackage = 128u << 20;
constexpr u32 kMaxRelayPackage = 32u << 20;
constexpr u32 package_limit_for_link(bool relayed) { return relayed ? kMaxRelayPackage : kMaxPackage; }

} // namespace gt3r::net
