// How far ahead of the countdown the host gives the start signal (net/start_delay.h). No network.

#include "test_framework.h"

#include "net/start_delay.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <random>

using namespace gt3r;
using namespace gt3r::net;

namespace {

// The host's lobby as the rule sees it, on simulated links: a ping every 250 ms or so, its answer a round trip later unless
// it is lost, a fifth of it taken into the average (as Session does).
struct Lobby {
    struct Guest {
        double rtt = 0, spread = 0; // ms: the round trip, and how far answers wander off it
        double loss = 0;            // the share of pings without an answer
        bool direct = true;
        double average = 0, next = 0;
        std::deque<std::pair<double, double>> answers; // when, and their round trip
    };
    StartDelay delay;
    std::vector<Guest> guests;
    std::mt19937 random{1};
    double now = 1e6;

    double chance() { return std::uniform_real_distribution<>(0, 1)(random); }
    std::vector<StartDelay::Link> links() const {
        std::vector<StartDelay::Link> out;
        for (size_t i = 0; i < guests.size(); ++i) out.push_back({u8(i + 1), guests[i].direct, guests[i].average});
        return out;
    }
    void run(double ms, double frame = 1000.0 / 60) {
        for (const double end = now + ms; now < end;) {
            now += frame;
            for (Guest& g : guests) {
                for (; !g.answers.empty() && now >= g.answers.front().first; g.answers.pop_front()) {
                    const double sample = g.answers.front().second;
                    g.average = g.average <= 0 ? sample : g.average * 0.8 + sample * 0.2;
                }
                if (now < g.next) continue;
                g.next = now + 250;
                const double sample = g.rtt + chance() * std::max(g.spread, 0.05);
                if (chance() >= g.loss) g.answers.push_back({now + sample, sample});
            }
            delay.watch(now, links());
        }
    }
    u32 ms() const { return delay.ms(links()); }
};

u32 after(std::vector<Lobby::Guest> guests, double ms = 9000) {
    Lobby l;
    l.guests = std::move(guests);
    l.run(ms);
    return l.ms();
}

} // namespace

// What a steady link gets: after a stall of 300 ms the signal still goes out three times, and the last one arrives.
TEST(net_start_delay_rule) {
    CHECK(start_delay_ms(0) == 600);
    CHECK(start_delay_ms(100) == 750);
    CHECK(start_delay_ms(300) == 1450);
    CHECK(start_delay_ms(400) == kFullStartDelay && start_delay_ms(5000) == kFullStartDelay);
    CHECK(start_delay_ms(-1) == kFullStartDelay && start_delay_ms(std::nan("")) == kFullStartDelay);
    for (int rtt = 0; rtt < 1000; ++rtt) {
        const u32 d = start_delay_ms(rtt);
        const double again = std::clamp(rtt * 1.5, 100.0, 1000.0); // Session::flush's
        CHECK(d <= kFullStartDelay && (rtt == 0 || d >= start_delay_ms(rtt - 1)));
        CHECK(d == kFullStartDelay || d >= 300 + 2 * again + rtt / 2.0);
    }
}

// The delay is shortened only where the lobby showed every link to be steady.
TEST(net_start_delay_links) {
    CHECK(after({{0.1}}) == 600);
    CHECK(std::abs(int(after({{100}})) - 750) <= 2);
    CHECK(std::abs(int(after({{300}})) - 1450) <= 2);
    CHECK(after({{400}}) == kFullStartDelay);
    // One slow guest among fast ones: its delay.
    CHECK(std::abs(int(after({{20}, {20}, {100}, {20}, {20}})) - 750) <= 2);
    // Uneven, lossy, relayed, or not known for long: the full delay, for one such guest too.
    CHECK(after({{100, 200}}) == kFullStartDelay);
    CHECK(after({{100, 0, 0.3}}) == kFullStartDelay);
    CHECK(after({{20}, {20, 0, 0.3}, {20}}) == kFullStartDelay);
    CHECK(after({{20, 0, 0, false}}) == kFullStartDelay && after({{20}, {20, 0, 0, false}}) == kFullStartDelay);
    CHECK(after({{20}}, 4000) == kFullStartDelay);
    Lobby never;
    never.guests = {{20}};
    never.guests[0].average = 20;
    CHECK(never.ms() == kFullStartDelay);
}

// What takes a steady link's short delay away again, and what does not.
TEST(net_start_delay_changes) {
    Lobby l;
    l.guests = {{50}};
    l.run(9000);
    CHECK(l.ms() < kFullStartDelay);
    // A slow frame of the host's own (a page opened) says nothing about the link.
    l.now += 700;
    for (auto& g : l.guests) g.next = l.now, g.answers.clear();
    l.run(1000);
    CHECK(l.ms() < kFullStartDelay);
    // One lost ping does, for as long as it takes to count as steady.
    l.guests[0].loss = 1;
    l.run(300);
    l.guests[0].loss = 0;
    l.run(600);
    CHECK(l.ms() == kFullStartDelay);
    l.run(6000);
    CHECK(l.ms() < kFullStartDelay);
    // The round trip grew after the lobby was last watched (while the race loaded).
    l.guests[0].average = 120;
    CHECK(l.ms() == kFullStartDelay);
    l.guests[0].average = 50;
    CHECK(l.ms() < kFullStartDelay);
    // Another guest came in, or took a gone one's place.
    l.guests.push_back({50});
    l.run(1000);
    CHECK(l.ms() == kFullStartDelay);
    l.run(6000);
    CHECK(l.ms() < kFullStartDelay);
    l.guests[1] = {80};
    l.run(1000);
    CHECK(l.ms() == kFullStartDelay);
    // Back from a race: what was seen before it is forgotten.
    l.run(6000);
    CHECK(l.ms() < kFullStartDelay);
    l.now += 60000;
    l.run(1000);
    CHECK(l.ms() == kFullStartDelay);
}
