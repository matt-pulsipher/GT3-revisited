#pragma once

// How far ahead of the countdown the host gives the start signal (docs/dev/ONLINE.md "The start signal").
//
// Every machine must hear the signal before the countdown begins. The full delay leaves time for that on any
// connection. Where the lobby showed every guest's link to be steady, the delay is what the slowest of them needs,
// with room for a stall and for copies of the signal that get lost.
//
//   host, every frame in the lobby, after Session::poll():  delay.watch(session);
//   host, once every machine has loaded:                    session.go(delay.ms(session));

#include "base/bytes.h"

#include <map>
#include <span>
#include <vector>

namespace gt3r::net {

class Session;

constexpr u32 kFullStartDelay = 1500; // ms

// The delay for steady links whose slowest round trip is `rtt_ms`.
u32 start_delay_ms(double rtt_ms);

class StartDelay {
public:
    struct Link {
        u8 id = 0;
        bool direct = false; // a path straight to that guest (a relayed one is never taken as steady)
        double rtt_ms = 0;   // net::Link's: every answered ping moves it
    };
    void watch(const Session& s);
    u32 ms(const Session& s) const;
    // The same on plain numbers: the host's clock (ms) and its links to the guests.
    void watch(double now, std::span<const Link> guests);
    u32 ms(std::span<const Link> guests) const;

private:
    struct Guest {
        double rtt = 0;
        double silent = 0; // ms since a ping was answered
        double steady = 0; // ms for which every ping was answered, and evenly
    };
    std::map<u8, Guest> guests_;
    double last_ = 0;
};

// The online lobby's, for the race it starts (beside net::online()).
StartDelay& start_delay();

} // namespace gt3r::net
