#include "net/start_delay.h"

#include "net/session.h"

#include <algorithm>
#include <cmath>

namespace gt3r::net {

namespace {

constexpr double kSteadyMs = 5000;  // a link counts as steady after this long: some 19 pings, all answered
constexpr double kSilentMs = 400;   // the pings go out every 250 ms: one was lost, or the link stalled
constexpr double kOwnStallMs = 100; // a frame of ours this long says nothing about the links
constexpr double kForgetMs = 5000;  // not watched for this long (a race): start over
constexpr double kStallMs = 300;    // a stall at the signal that still lets it arrive in time
constexpr double kFramesMs = 100;   // the two machines' own frames, and an uneven link

// How far a round trip may lie from the link's average.
double tolerance(double rtt) { return std::max(20.0, rtt * 0.25); }

std::vector<StartDelay::Link> links_of(const Session& s) {
    std::vector<StartDelay::Link> out;
    for (const Player& p : s.players())
        if (int(p.id) != s.my_id()) {
            const Link l = s.link(p.id);
            out.push_back({p.id, l.known && l.direct, l.rtt_ms});
        }
    return out;
}

} // namespace

u32 start_delay_ms(double rtt_ms) {
    if (!(rtt_ms >= 0)) return kFullStartDelay;
    // The session sends the signal again until it is answered, every one and a half round trips (Session::flush).
    // After a stall there is still time for two more copies and the way there.
    const double again = std::clamp(rtt_ms * 1.5, 100.0, 1000.0);
    return u32(std::min(kStallMs + 2 * again + rtt_ms * 0.5 + kFramesMs, double(kFullStartDelay)));
}

void StartDelay::watch(double now, std::span<const Link> guests) {
    const double dt = now - last_;
    last_ = now;
    if (dt < 0 || dt > kForgetMs) guests_.clear();
    std::erase_if(guests_, [&](const auto& g) {
        return std::none_of(guests.begin(), guests.end(), [&](const Link& l) { return l.id == g.first; });
    });
    for (const Link& l : guests) {
        Guest& g = guests_[l.id];
        if (!l.direct) {
            g = {};
            continue;
        }
        if (dt <= kOwnStallMs) g.silent += dt, g.steady += dt;
        if (g.silent > kSilentMs) g.steady = 0;
        if (l.rtt_ms != g.rtt) {
            // The session averages a fifth of each answer in: the answer itself lay five times as far off.
            if (g.rtt <= 0 || std::fabs(l.rtt_ms - g.rtt) * 5 > tolerance(g.rtt)) g.steady = 0;
            g.rtt = l.rtt_ms, g.silent = 0;
        }
    }
}

u32 StartDelay::ms(std::span<const Link> guests) const {
    double slowest = 0;
    for (const Link& l : guests) {
        const auto it = guests_.find(l.id);
        if (!l.direct || it == guests_.end() || it->second.steady < kSteadyMs) return kFullStartDelay;
        if (std::fabs(l.rtt_ms - it->second.rtt) > tolerance(it->second.rtt)) return kFullStartDelay; // changed since
        slowest = std::max({slowest, l.rtt_ms, it->second.rtt});
    }
    return start_delay_ms(slowest);
}

void StartDelay::watch(const Session& s) {
    if (s.is_host() && s.in_lobby()) watch(s.now(), links_of(s));
}

u32 StartDelay::ms(const Session& s) const { return ms(links_of(s)); }

StartDelay& start_delay() {
    static StartDelay d;
    return d;
}

} // namespace gt3r::net
