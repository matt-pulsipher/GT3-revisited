// Package transfers between sessions (net/bulk.h) over a simulated network: links with a rate, a queue, a delay, loss,
// reordering and outages, all on a simulated clock (nothing sleeps, and the results do not depend on the machine).

#include "test_framework.h"

#include "base/sha256.h"
#include "net/bulk.h"
#include "net/relay_server.h"
#include "net/session.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <string>
#include <vector>

using namespace gt3r;

namespace {

std::atomic<double> g_ms{0};
double read_ms() { return g_ms.load(); }

struct Net {
    struct Machine {
        std::unique_ptr<net::Session> s = std::make_unique<net::Session>();
        double next = 0;    // its next poll
        double mbit = 50;   // its uplink
        double idle_at = 0; // when that has sent everything
        bool on = true;
    };
    struct Datagram {
        double at;
        u64 order;
        u16 from, to;
        Bytes data;
        bool operator<(const Datagram& o) const { return at != o.at ? at > o.at : order > o.order; }
    };
    static constexpr u16 kRelayPort = net::kDefaultRelayPort;

    double rtt = 50, loss = 0, queue_ms = 100, jitter = 0;
    double down_from = 0, down_until = 0;                          // the network drops everything
    double repeats = 0;                                            // share that arrives twice
    std::function<void(Bytes&)> rewrite;                           // each datagram on its way
    std::function<bool(const Bytes&)> lose;                        // these do not arrive
    std::function<void(const Machine& from, const Bytes&)> watch;  // each datagram sent
    std::vector<std::unique_ptr<Machine>> machines;
    std::unique_ptr<net::RelayServer> relay;
    std::priority_queue<Datagram> wire;
    u64 orders = 0;
    u32 rng = 0x9E3779B9;

    Net() {
        g_ms = 1e6;
        net::set_clock(&read_ms);
        net::Session::set_advertise_lan(false);
    }
    ~Net() {
        watch = nullptr, rewrite = nullptr, lose = nullptr; // (what they refer to is gone)
        for (auto& m : machines) m->s->close();
        machines.clear();
        net::set_clock(nullptr);
    }
    double random() {
        rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
        return double(rng) / 4294967296.0;
    }
    static net::Address address(u16 port) {
        net::Address a;
        net::parse_address("127.0.0.1:" + std::to_string(port), 0, a);
        return a;
    }
    void carry(u16 from, u16 to, double at, ByteSpan data) {
        if (random() < loss || (lose && lose(Bytes(data.begin(), data.end())))) return;
        if (random() < repeats) carry(from, to, at + 1, data);
        const bool half = from == kRelayPort || to == kRelayPort; // (through the relay: the same round trip in all)
        Datagram d{at + rtt / (half ? 4 : 2) + jitter * random(), orders++, from, to, Bytes(data.begin(), data.end())};
        if (rewrite) rewrite(d.data);
        wire.push(std::move(d));
    }
    Machine& add(double mbit = 50) {
        machines.push_back(std::make_unique<Machine>());
        Machine& m = *machines.back();
        m.mbit = mbit;
        m.next = g_ms + double(machines.size()) * 3;
        m.s->set_send_hook([this, &m](const net::Address& to, ByteSpan data) {
            const double t = g_ms, start = std::max(t, m.idle_at);
            if (watch) watch(m, Bytes(data.begin(), data.end()));
            if ((t >= down_from && t < down_until) || start - t > queue_ms) return;
            m.idle_at = start + double(data.size() + 28) * 8 / (m.mbit * 1000);
            if (relay && to.port() != kRelayPort) return; // no direct path
            carry(m.s->port(), to.port(), m.idle_at, data);
        });
        return m;
    }
    void start_relay() {
        relay = std::make_unique<net::RelayServer>();
        relay->set_send_hook([this](const net::Address& to, ByteSpan data) { carry(kRelayPort, to.port(), g_ms, data); });
    }
    // Another upload on the host's line, as TCP does it: more and more on its way until the queue overflows.
    double other = 0, other_cut = 0;
    int other_out = 0;
    void other_send() {
        for (Machine& m = *machines[0]; other_out < int(other); ++other_out) {
            const double start = std::max(g_ms.load(), m.idle_at);
            const bool fits = start - g_ms <= queue_ms;
            if (fits) m.idle_at = start + 1460 * 8 / (m.mbit * 1000);
            wire.push({(fits ? m.idle_at : g_ms + queue_ms) + rtt, orders++, 0, u16(fits ? 1 : 2), {}});
        }
    }
    void other_answer(bool arrived) {
        --other_out;
        if (arrived) other += 1 / other;
        else if (g_ms > other_cut) other *= 0.7, other_cut = g_ms + rtt + queue_ms;
        other_send();
    }
    // Polls every machine 60 times a second until `done`, or for `ms`.
    bool run(double ms, const std::function<bool()>& done = {}) {
        for (const double end = g_ms + ms; g_ms < end;) {
            Machine* m = nullptr;
            for (auto& x : machines)
                if (x->on && (!m || x->next < m->next)) m = x.get();
            while (!wire.empty() && wire.top().at <= m->next) {
                const Datagram d = wire.top();
                wire.pop();
                g_ms = std::max(g_ms.load(), d.at);
                if (d.from == 0) other_answer(d.to == 1);
                if (relay && d.to == kRelayPort) relay->receive(address(d.from), d.data, g_ms);
                for (auto& x : machines)
                    if (x->on && x->s->port() == d.to) x->s->receive(address(d.from), d.data);
            }
            g_ms = std::max(g_ms.load(), m->next);
            m->next += 1000.0 / 60;
            if (relay) relay->tick(g_ms);
            m->s->poll();
            if (done && done()) return true;
        }
        return !done;
    }
    // A host and its guests, all joined.
    bool lobby(int guests, double host_mbit = 50) {
        const double was = loss;
        loss = 0;
        net::Session& h = *add(host_mbit).s;
        const std::string server = "127.0.0.1:" + std::to_string(kRelayPort);
        if (relay ? !h.host_via(server, "Host", "a", 0) : !h.host(0, "Host", "a", 0)) return false;
        if (relay && !run(5000, [&] { return !h.code().empty(); })) return false;
        for (int i = 1; i <= guests; ++i) {
            net::Session& g = *add().s;
            if (relay) g.set_block_direct(true);
            if (relay ? !g.join_code(server, h.code(), "Guest", "b", 0)
                      : !g.join("127.0.0.1:" + std::to_string(h.port()), "Guest", "b", 0))
                return false;
            if (!run(5000, [&] { return g.my_id() == i; })) return false;
        }
        run(1000);
        loss = was;
        return true;
    }
    net::Session& operator[](size_t i) { return *machines[i]->s; }
};

Bytes package(size_t size) {
    Bytes b(size);
    u32 r = 99;
    for (u8& x : b) r = r * 1664525u + 1013904223u, x = u8(r >> 24);
    return b;
}

bool have(Net& n, size_t who, const std::string& hash) {
    const auto* d = n[who].download(hash);
    return d && d->done;
}

// Is this datagram a piece of the bulk channel? (One unreliable message, no reliable ones.)
bool is_piece(const Bytes& d) {
    const size_t at = d.size() > net::kRelayHeader && std::memcmp(d.data(), net::kRelayMagic, 4) == 0 ? net::kRelayHeader : 0;
    return d.size() > at + 12 && d[at + 8] == 0 && d[at + 9] == 1 && d[at + 12] == 43;
}

// Does it hold an unreliable message of this type?
bool holds(const Bytes& d, u8 type) {
    const size_t at = d.size() > net::kRelayHeader && std::memcmp(d.data(), net::kRelayMagic, 4) == 0 ? net::kRelayHeader : 0;
    net::Reader r(ByteSpan(d).subspan(std::min(d.size(), at + 8)));
    for (int n = r.u8_(); n > 0 && r.ok(); --n) r.u16_(), r.bytes(r.u16_());
    for (int n = r.u8_(); n > 0 && r.ok(); --n)
        if (const ByteSpan m = r.bytes(r.u16_()); !m.empty() && m[0] == type) return true;
    return false;
}

// A game from before the bulk channel sends no number with its request, and does not read ours.
void as_older_games(Bytes& d) {
    net::Reader r(d);
    net::Writer w;
    w.bytes(r.bytes(8));
    const u8 count = r.u8_();
    w.u8_(count);
    for (int i = 0; i < count && r.ok(); ++i) {
        w.u16_(r.u16_());
        ByteSpan m = r.bytes(r.u16_());
        if (m.size() > 4 && m[0] == u8(net::Msg::PkgRequest)) m = m.first(m.size() - 4);
        w.u16_(u16(m.size()));
        w.bytes(m);
    }
    w.bytes(r.bytes(r.remaining()));
    if (r.ok()) d = w.data;
}

// How long a lobby message of the host needs to reach guest 1, one after the other.
struct Chat {
    Net& n;
    double sent = 0, next = 0, sum = 0;
    int count = 0;
    Bytes text{};
    void step() {
        if (sent == 0 && g_ms >= next) {
            text = Bytes{1, u8(count), u8(count >> 8)};
            n[0].set_car_info(text);
            sent = g_ms;
        }
        const Bytes* got = n[1].car_info(0);
        if (sent != 0 && got && *got == text) sum += g_ms - sent, ++count, sent = 0, next = g_ms + 100;
    }
    double average() const { return count ? sum / count : 1e9; }
};

struct Result {
    double seconds = 0, chat_ms = 0;
};
// The host's package to guest 1.
Result download(Net& n, size_t size, double limit_s) {
    const Bytes blob = package(size);
    const std::string hash = sha256_hex(blob);
    n[0].offer_package(hash, blob);
    const double start = g_ms;
    n[1].request_package(hash, 0, u32(size));
    Chat chat{n};
    const bool ok = n.run(limit_s * 1000, [&] {
        chat.step();
        return have(n, 1, hash);
    });
    const double seconds = (g_ms - start) / 1000;
    const auto got = n[1].take_package(hash);
    CHECK(ok && got && *got == blob);
    return {seconds, chat.average()};
}

} // namespace

TEST(net_bulk_fills_the_link) {
    // On the reliable channel, 24 KB a round trip: 4 MB takes 12 s at 50 ms and 30 s at 150 ms.
    for (const auto& [rtt, limit] : {std::pair{0.0, 1.5}, {50.0, 3.0}, {150.0, 5.5}, {300.0, 9.0}}) {
        Net n;
        n.rtt = rtt;
        if (!n.lobby(1)) SKIP("no UDP sockets here");
        const Result r = download(n, 4 << 20, 60);
        std::printf("  %.0f ms round trip: 4 MB in %.2f s, a lobby message in %.0f ms\n", rtt, r.seconds, r.chat_ms);
        CHECK(r.seconds < limit);
        CHECK(r.chat_ms < rtt / 2 + 40);
    }
}

TEST(net_bulk_bad_links) {
    struct Link {
        double mbit, rtt, loss, jitter;
        size_t size;
        double limit;
    };
    for (const Link& l : {Link{50, 50, 0.10, 0, 2 << 20, 6}, Link{50, 300, 0.05, 0, 2 << 20, 15}, Link{50, 50, 0.02, 40, 2 << 20, 12},
                          Link{2, 40, 0, 0, 1 << 20, 6}, Link{2, 150, 0.05, 20, 1 << 20, 14}, Link{0.256, 40, 0, 0, 200000, 12},
                          Link{0.256, 300, 0.10, 0, 200000, 70}, Link{1000, 20, 0, 0, 8 << 20, 3}}) {
        Net n;
        n.rtt = l.rtt, n.loss = l.loss, n.jitter = l.jitter;
        if (!n.lobby(1, l.mbit)) SKIP("no UDP sockets here");
        const Result r = download(n, l.size, 300);
        std::printf("  %g Mbit/s, %.0f ms, %.0f%% lost, up to %.0f ms late: %.2f s, a lobby message in %.0f ms\n", l.mbit, l.rtt,
                    l.loss * 100, l.jitter, r.seconds, r.chat_ms);
        CHECK(r.seconds < l.limit);
    }
}

TEST(net_bulk_lobby_messages_go_first) {
    // On a link the transfer fills, a lobby message waits for a short queue, not for the package. With the package on
    // the reliable channel it needs 98 ms on average here.
    for (const double queue : {100.0, 1000.0}) {
        Net n;
        n.rtt = 40, n.queue_ms = queue;
        if (!n.lobby(1, 2)) SKIP("no UDP sockets here");
        const Result r = download(n, 2 << 20, 60);
        std::printf("  %.2f s, a lobby message in %.0f ms\n", r.seconds, r.chat_ms);
        CHECK(r.chat_ms < 80 && r.seconds < 11);
    }
}

TEST(net_bulk_guests_share_the_uplink) {
    Net n;
    if (!n.lobby(5, 10)) SKIP("no UDP sockets here");
    const Bytes blob = package(4 << 20);
    const std::string hash = sha256_hex(blob);
    n[0].offer_package(hash, blob);
    for (size_t i = 1; i <= 5; ++i) n[i].request_package(hash, 0, u32(blob.size()));
    const double start = g_ms;
    Chat chat{n};
    const auto finished = [&] {
        chat.step();
        int k = 0;
        for (size_t i = 1; i <= 5; ++i) k += have(n, i, hash);
        return k;
    };
    CHECK(n.run(60000, [&] { return finished() >= 1; }));
    double least = 1;
    for (size_t i = 1; i <= 5; ++i) least = std::min(least, double(n[i].download(hash)->received) / double(blob.size()));
    CHECK(n.run(60000, [&] { return finished() == 5; }));
    const double seconds = (g_ms - start) / 1000;
    std::printf("  all five in %.1f s (the bare packages: 16.8 s), the slowest had %.0f%% when the first was done, "
                "a lobby message in %.0f ms\n", seconds, least * 100, chat.average());
    CHECK(seconds < 19.5 && least > 0.5 && chat.average() < 80);
}

TEST(net_bulk_link_drops) {
    // No later than on the reliable channel, and no more sent into the dead link than there.
    for (const double length : {3000.0, 7000.0}) {
        double took[2] = {};
        int during[2] = {};
        for (const bool older : {true, false}) {
            Net n;
            if (older) n.rewrite = as_older_games;
            if (!n.lobby(1, 10)) SKIP("no UDP sockets here");
            n.down_from = g_ms + 800, n.down_until = n.down_from + length;
            n.watch = [&](const Net::Machine&, const Bytes& d) {
                during[older] += g_ms > n.down_from + 500 && g_ms < n.down_until && d.size() > 1000;
            };
            took[older] = download(n, 4 << 20, 60).seconds;
        }
        std::printf("  down for %.0f s: %.2f s, %d pieces sent into it; on the reliable channel %.2f s, %d\n", length / 1000, took[0],
                    during[0], took[1], during[1]);
        CHECK(took[0] < took[1] && during[0] <= during[1]);
    }
}

TEST(net_bulk_older_games) {
    Net n;
    int pieces = 0;
    n.rewrite = [&](Bytes& d) {
        pieces += is_piece(d);
        as_older_games(d);
    };
    if (!n.lobby(2)) SKIP("no UDP sockets here");
    const Result r = download(n, 1 << 20, 60);
    std::printf("  1 MB in %.2f s\n", r.seconds);
    CHECK(r.seconds < 3.5 && pieces == 0); // (24 KB a round trip, on the reliable channel)
    const Bytes blob = package(300000);
    const std::string hash = sha256_hex(blob);
    n[2].offer_package(hash, blob); // guest to host to guest
    n[1].request_package(hash, 2, u32(blob.size()));
    CHECK(n.run(20000, [&] { return have(n, 1, hash); }));
    CHECK(pieces == 0);
}

TEST(net_bulk_gives_way_to_the_reliable_channel) {
    // Something on the way drops the pieces, or the acknowledgments, from the start or midway: the package still arrives.
    for (const u8 type : {u8(43), u8(44)})
        for (const double after : {0.0, 900.0}) {
            Net n;
            if (!n.lobby(2, 10)) SKIP("no UDP sockets here");
            const double from = g_ms + after;
            int late = 0;
            n.lose = [&](const Bytes& d) { return g_ms >= from && holds(d, type); };
            n.watch = [&](const Net::Machine&, const Bytes& d) { late += g_ms > from + 7000 && is_piece(d); };
            const Bytes ours = package(300000), more = package(70001);
            const std::string a = sha256_hex(ours), b = sha256_hex(more);
            n[0].offer_package(a, ours);
            n[0].offer_package(b, more);
            n[1].request_package(a, 0, u32(ours.size())); // (two small ones first: all pieces of theirs may be out)
            n[1].request_package(b, 0, u32(more.size()));
            const Result r = download(n, 2 << 20, 60);
            std::printf("  message %d lost from %.1f s on: %.2f s, a lobby message in %.0f ms\n", type, after / 1000, r.seconds, r.chat_ms);
            const auto x = n[1].take_package(a), y = n[1].take_package(b);
            CHECK(x && *x == ours && y && *y == more);
            CHECK(r.seconds < 14 && r.chat_ms < 65 && late == 0);
        }
}

TEST(net_bulk_beside_another_upload) {
    // An upload that keeps the host's line full: no slower than on the reliable channel, which takes no notice of it.
    double took[2] = {};
    for (const bool older : {true, false}) {
        Net n;
        if (older) n.rewrite = as_older_games;
        if (!n.lobby(1, 10)) SKIP("no UDP sockets here");
        n.other = 10;
        n.other_send();
        took[older] = download(n, 3 << 20, 120).seconds;
    }
    std::printf("  3 MB in %.1f s, on the reliable channel %.1f s\n", took[0], took[1]);
    CHECK(took[0] < took[1] * 1.1);
}

TEST(net_bulk_random_networks) {
    // Whatever the network does, everyone gets the package whole, and no later than on the reliable channel.
    double sum[2] = {};
    for (u32 seed = 1; seed <= 16; ++seed) {
        double took[2] = {};
        for (const bool older : {true, false}) {
            Net n;
            n.rng = seed * 7919;
            const auto pick = [&](double from, double to) { return from + (to - from) * n.random(); };
            const int guests = 1 + int(pick(0, 5));
            const double mbit = pick(2, 30);
            if (older) n.rewrite = as_older_games;
            if (!n.lobby(guests, mbit)) SKIP("no UDP sockets here");
            n.rng = seed * 104729;
            n.rtt = pick(5, 200), n.queue_ms = pick(20, 300);
            const double loss = pick(-0.05, 0.08), jitter = pick(-20, 25), change = pick(0, 4), at = g_ms + pick(300, 2500);
            n.loss = std::max(0.0, loss), n.jitter = std::max(0.0, jitter), n.repeats = pick(0, 0.03);
            const Bytes blob = package(size_t(pick(200000, 1500000)));
            const std::string hash = sha256_hex(blob);
            n[0].offer_package(hash, blob);
            for (int i = 1; i <= guests; ++i) n[size_t(i)].request_package(hash, 0, u32(blob.size()));
            const double start = g_ms;
            bool changed = false;
            CHECK(n.run(400000, [&] {
                if (!changed && g_ms >= at) {
                    changed = true;
                    if (change < 1) n.down_from = g_ms, n.down_until = g_ms + 6000;
                    else if (change < 2) n.machines[0]->mbit = mbit / 3;
                    else if (change < 3) n.rtt *= 2;
                    else if (guests > 1) n[size_t(guests)].close(), n.machines[size_t(guests)]->on = false;
                }
                for (int i = 1; i <= guests; ++i)
                    if (n.machines[size_t(i)]->on && !have(n, size_t(i), hash)) return false;
                return true;
            }));
            took[older] = (g_ms - start) / 1000, sum[older] += took[older];
            for (int i = 1; i <= guests; ++i)
                if (n.machines[size_t(i)]->on) {
                    const auto got = n[size_t(i)].take_package(hash);
                    CHECK(got && *got == blob);
                }
        }
        if (took[0] > took[1] * 1.15 + 0.3) std::printf("  seed %u: %.1f s, on the reliable channel %.1f s\n", seed, took[0], took[1]);
        CHECK(took[0] <= took[1] * 1.15 + 0.3);
    }
    std::printf("  16 networks: %.0f s, on the reliable channel %.0f s\n", sum[0], sum[1]);
}

TEST(net_bulk_within_the_relay_limits) {
    Net n;
    n.start_relay();
    if (!n.lobby(2)) SKIP("no UDP sockets here");
    CHECK(n[1].link(0).relay && n[2].link(0).relay);
    n.run(8000); // (the guests give up on a channel of their own: a ping or two is dropped)
    const u64 dropped = n.relay->stats().dropped;
    n.relay->reset_peak();
    const Bytes blob = package(400000);
    const std::string hash = sha256_hex(blob);
    n[2].offer_package(hash, blob); // up through the relay, then down through it
    n[1].request_package(hash, 2, u32(blob.size()));
    const double start = g_ms;
    Chat chat{n};
    CHECK(n.run(60000, [&] {
        chat.step();
        return have(n, 1, hash);
    }));
    const auto stats = n.relay->stats();
    std::printf("  400 KB up and down in %.1f s, at most %.0f bytes/s on a channel, %llu dropped, a lobby message in %.0f ms\n",
                (g_ms - start) / 1000, stats.peak_channel_bytes_per_s, (unsigned long long)(stats.dropped - dropped), chat.average());
    CHECK(stats.dropped == dropped);
    CHECK(stats.peak_channel_bytes_per_s <= n.relay->limits().idle_channel_bytes_per_s);
    CHECK(g_ms - start < 34000 && chat.average() < 80);
}

TEST(net_bulk_never_during_a_race) {
    Net n;
    if (!n.lobby(1, 10)) SKIP("no UDP sockets here");
    const Bytes blob = package(4 << 20);
    const std::string hash = sha256_hex(blob);
    n[0].offer_package(hash, blob);
    n[1].request_package(hash, 0, u32(blob.size()));
    int pieces = 0;
    n.watch = [&](const Net::Machine&, const Bytes& d) { pieces += is_piece(d); };
    n.run(1500);
    CHECK(pieces > 100 && !have(n, 1, hash));
    n[0].load();
    pieces = 0;
    n.run(3000);
    n[0].go(1500);
    n.run(20000);
    CHECK(pieces == 0 && !have(n, 1, hash));
    n[0].lobby(); // the rest follows
    CHECK(n.run(10000, [&] { return have(n, 1, hash); }));
    const auto got = n[1].take_package(hash);
    CHECK(got && *got == blob);
}

TEST(net_bulk_player_leaves) {
    Net n;
    if (!n.lobby(3, 10)) SKIP("no UDP sockets here");
    const Bytes ours = package(2 << 20), theirs = package((8 << 20) + 5);
    const std::string a = sha256_hex(ours), b = sha256_hex(theirs);
    n[0].offer_package(a, ours);
    n[3].offer_package(b, theirs);
    n[1].request_package(a, 0, u32(ours.size()));
    n[2].request_package(a, 0, u32(ours.size()));
    n[1].request_package(b, 3, u32(theirs.size()));
    n.run(1000);
    CHECK(n[0].download(b) && n[0].download(b)->received && !n[0].download(b)->done);
    n[2].close();
    n[3].close(); // the owner, half-way through
    n.machines[2]->on = n.machines[3]->on = false;
    CHECK(n.run(20000, [&] { return have(n, 1, a) && n[1].download(b)->failed; }));
    CHECK(!n[0].download(b) && n[0].players().size() == 2);
    // The next guest takes a free place, and gets only what it asks for.
    net::Session& g = *n.add().s;
    CHECK(g.join("127.0.0.1:" + std::to_string(n[0].port()), "Guest", "b", 0));
    CHECK(n.run(5000, [&] { return g.my_id() == 2; }));
    g.request_package(a, 0, u32(ours.size()));
    CHECK(n.run(20000, [&] { return have(n, 4, a); }));
}

namespace {

// A sender alone, polled 60 times a second.
struct Sender {
    net::BulkSender out{};
    std::shared_ptr<const Bytes> blob = std::make_shared<const Bytes>(package(1 << 20));
    double t = 1000;
    std::vector<Bytes> sent{};
    size_t poll() {
        t += 1000.0 / 60;
        out.tick(t, 1, out.pace(), false);
        size_t n = 0;
        for (; out.may_send() && (out.repeats() || !out.full()); ++n) {
            if (!out.repeats()) out.add(1, blob, 0, net::kBulkPiece);
            net::Writer w;
            out.write(w);
            out.sent(t);
            sent.push_back(w.data);
        }
        return n;
    }
    void ack(u32 next, u32 mark, u16 hold, const Bytes& bits) {
        net::Writer w;
        w.u32_(next), w.u32_(mark), w.u16_(hold), w.bytes(bits);
        net::Reader r(w.data);
        out.acknowledge(r, t, t);
    }
};
u32 number(const Bytes& piece) { return net::Reader(piece).u32_(); }
u32 mark(const Bytes& piece) {
    net::Reader r(piece);
    r.u32_();
    return r.u32_();
}

} // namespace

TEST(net_bulk_hostile_acknowledgments) {
    // Someone who receives nothing (at a forged address) and guesses: the smallest window once a second, as with no answer at all.
    for (const bool guess : {false, true}) {
        Sender s;
        size_t n = 0;
        for (int i = 0; i < 600; ++i) {
            n += s.poll();
            for (u32 k = 0; guess && k < 20; ++k) s.ack(k * 7, 0x1234567u * k + u32(i), u16(k), Bytes(64, 0xFF));
        }
        std::printf("  10 s %s: %zu datagrams\n", guess ? "with guessed marks" : "without an answer", n);
        CHECK(n < 300);
    }
    // Someone who says at once that everything arrived, and hides the queue: never more than a window at a time.
    Sender liar;
    size_t most = 0, flying = 0;
    for (int i = 0; i < 600; ++i) {
        most = std::max(most, liar.poll());
        flying = std::max(flying, liar.out.flying());
        if (!liar.sent.empty()) liar.ack(number(liar.sent.back()) + 1, mark(liar.sent.back()), 0xFFFF, {});
    }
    CHECK(most <= net::kBulkWindow && flying <= net::kBulkWindow && liar.out.window() <= double(net::kBulkWindow));
    // More than was sent, a map that is too long, no mark, a cut-off message, an old acknowledgment: nothing moves.
    Sender s;
    while (s.sent.size() < 3) s.poll();
    const Bytes last = s.sent.back();
    const size_t before = s.out.flying();
    s.ack(number(last) + 2, mark(last), 0, {});
    s.ack(0, mark(last), 0, Bytes(net::kBulkWindow / 8 + 1, 0xFF));
    s.ack(0, 0, 0, Bytes(net::kBulkWindow / 8, 0xFF));
    net::Reader cut(ByteSpan(last.data(), 7));
    s.out.acknowledge(cut, s.t, s.t);
    CHECK(before >= 3 && s.out.flying() == before);
    s.ack(number(last) + 1, mark(last), 0, {});
    CHECK(s.out.flying() == 0 && s.out.idle());
    s.ack(0, mark(last), 0, {});
    CHECK(s.out.idle());
}

TEST(net_bulk_random_acknowledgments) {
    // Random and damaged acknowledgments between honest ones: never more out than a window, never a crash. What such an
    // acknowledgment does not claim to have arrived still does.
    u32 rng = 77;
    const auto random = [&](u32 below) { return (rng = rng * 1664525u + 1013904223u, (rng >> 8) % below); };
    for (int round = 0; round < 60; ++round) {
        Sender s;
        net::BulkReceiver in;
        size_t seen = 0, handed = 0, most = 0;
        for (int i = 0; i < 400; ++i) {
            s.poll();
            most = std::max(most, s.out.flying());
            for (; seen < s.sent.size(); ++seen)
                if (random(10)) {
                    net::Reader r(s.sent[seen]);
                    in.receive(r, s.t);
                }
            while (in.next()) ++handed;
            net::Writer w;
            in.write_ack(w, s.t);
            if (i >= 200) { // (honest again)
                net::Reader r(w.data);
                s.out.acknowledge(r, s.t, s.t);
                continue;
            }
            for (int k = 0; k < 4; ++k) {
                Bytes b = w.data;
                const u32 kind = random(4);
                if (kind == 0) b.resize(random(u32(b.size()) + 1));
                if (kind == 1) for (int j = 0; j < 3; ++j) b[4 + random(u32(b.size()) - 4)] = u8(random(256)); // (its mark or hold or map)
                if (kind == 2) for (int j = 0; j < 4; ++j) b[size_t(j)] = u8(random(256));                     // (next: anything)
                if (kind == 3) b.resize(b.size() + random(80), u8(random(256)));
                // Where the mark is right the map counts: leave only claims that are true.
                if (b.size() >= 10 && kind != 0) b.resize(10);
                if (kind == 2 && net::Reader(b).u32_() > net::Reader(w.data).u32_()) std::copy_n(w.data.begin(), 4, b.begin());
                net::Reader r(b);
                s.out.acknowledge(r, s.t, s.t + random(3));
            }
        }
        CHECK(most <= net::kBulkWindow && in.kept() < net::kBulkWindow);
        CHECK(handed > 400);
    }
}

TEST(net_bulk_hostile_pieces) {
    net::BulkReceiver in;
    const auto piece = [&](u32 number, size_t size) {
        net::Writer w;
        w.u32_(number), w.u32_(5), w.u32_(1), w.u32_(1 << 20), w.u32_(0), w.bytes(Bytes(size, 1));
        net::Reader r(w.data);
        in.receive(r, 1000);
    };
    for (u32 k = 1; k < 5000; ++k) piece(k, net::kBulkPiece + 1), piece(k, 100), piece(k * 0x10001u, 100);
    CHECK(in.kept() == net::kBulkWindow - 1 && !in.next());
    net::Writer ack;
    in.write_ack(ack, 1000);
    CHECK(ack.data.size() == 10 + net::kBulkWindow / 8);
    piece(0, 100);
    size_t n = 0;
    while (in.next()) ++n;
    CHECK(n == net::kBulkWindow && in.kept() == 0);
}
