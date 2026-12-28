// Joining a lobby by code when the network loses messages: sessions over loopback sockets, with a relay server whose
// datagrams (either way) the test can drop. All timers run on a simulated clock.

#include "test_framework.h"

#include "net/relay_server.h"
#include "net/session.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace gt3r;

namespace {

std::atomic<double> g_ms{0};
double read_ms() { return g_ms.load(); }

// What a datagram to or from the relay server is: a control message's type, or a relayed game datagram.
constexpr int kRelayed = 100;
int kind_of(ByteSpan d) {
    net::Rv type;
    net::Reader r(d);
    if (net::rv_parse(d, type, r)) return int(type);
    return d.size() >= 4 && std::memcmp(d.data(), net::kRelayMagic, 4) == 0 ? kRelayed : 0;
}

struct Lobby {
    struct Clock { // first: outlives the sessions' receive threads
        Clock() {
            g_ms = 1e6;
            net::set_clock(&read_ms);
            net::Session::set_advertise_lan(false);
        }
        ~Clock() { net::set_clock(nullptr); }
    } clock;
    net::RelayServer relay;
    net::UdpSocket sock; // the relay server's
    net::Session host, guest;
    std::string server;
    std::map<int, int> seen;                     // datagrams per kind since the join began, lost ones too
    std::function<bool(int kind, int nth)> lose; // drops the nth (from 1) datagram of a kind
    std::vector<net::Event> guest_events;
    int left = 0; // players the host saw leave

    bool passes(ByteSpan d) {
        const int kind = kind_of(d), nth = ++seen[kind];
        return !lose || !lose(kind, nth);
    }
    // Everyone's next step, `ms` later. (The real sleep lets the receive threads take in what was sent.)
    void step(double ms) {
        u8 buf[2048];
        net::Address from;
        while (size_t n = sock.recv_from(from, buf, sizeof buf))
            if (passes(ByteSpan(buf, n))) relay.receive(from, ByteSpan(buf, n), g_ms);
        relay.tick(g_ms);
        host.poll();
        guest.poll();
        while (auto e = host.next_event()) left += e->kind == net::Event::Kind::Retire;
        while (auto e = guest.next_event()) guest_events.push_back(*e);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        g_ms = g_ms + ms;
    }
    // `each`: the time between steps. 1 ms where an answer that comes late on a busy machine would change the result.
    bool run(double ms, const std::function<bool()>& done = {}, double each = 10) {
        for (const double end = g_ms + ms; g_ms < end; step(each))
            if (done && done()) return true;
        return !done;
    }
    bool open() {
        if (!sock.open(0)) return false;
        server = "127.0.0.1:" + std::to_string(sock.local_port());
        relay.set_send_hook([this](const net::Address& to, ByteSpan d) {
            if (passes(d)) sock.send_to(to, d);
        });
        return host.host_via(server, "Host", "a", 0) && run(5000, [&] { return !host.code().empty(); });
    }
    bool join(bool direct) {
        seen.clear();
        guest.set_block_direct(!direct);
        return guest.join_code(server, host.code(), "Guest", "b", 0);
    }
    bool joined() const { return guest.my_id() > 0 && guest.players().size() == 2 && host.players().size() == 2; }
    int count(net::Rv type) { return seen[int(type)]; }
};

} // namespace

TEST(net_join_survives_any_lost_message) {
    // Each kind of message between a joining player, the host and the relay server is lost once: the player gets in.
    for (const bool direct : {true, false})
        for (const int kind : {int(net::Rv::Lookup), int(net::Rv::Challenge), int(net::Rv::HostInfo), int(net::Rv::Incoming),
                               int(net::Rv::Bind), int(net::Rv::Bound), kRelayed}) {
            Lobby l;
            if (!l.open()) SKIP("no UDP sockets here");
            l.lose = [&](int k, int nth) { return k == kind && nth == 1; };
            CHECK(l.join(direct));
            const double from = g_ms;
            const bool in = l.run(8000, [&] { return l.joined(); });
            if (!in) std::printf("  message kind %d lost once (direct path: %d): not in\n", kind, direct);
            CHECK(in);
            if (kind == int(net::Rv::Incoming)) {
                std::printf("  the announcement lost, direct path %d: in after %.2f s\n", direct, (g_ms - from) / 1000);
                CHECK(l.guest.link(0).direct == direct);
                CHECK(l.count(net::Rv::Incoming) >= 2);
            }
        }
}

TEST(net_join_asks_once_when_nothing_is_lost) {
    for (const bool direct : {true, false}) {
        Lobby l;
        if (!l.open()) SKIP("no UDP sockets here");
        CHECK(l.join(direct));
        CHECK(l.run(1000, [&] { return l.joined(); }, 1));
        l.run(4000);
        CHECK(l.joined() && l.count(net::Rv::Incoming) == 1);
        CHECK(l.count(net::Rv::Lookup) == 2 && l.count(net::Rv::Challenge) >= 1); // the first one only brought the cookie
    }
}

TEST(net_join_again_leaves_one_player) {
    // The host heard the first join, but none of its answers arrived: the second join must not leave a second player.
    Lobby l;
    if (!l.open()) SKIP("no UDP sockets here");
    int answers = 0;
    Bytes first; // the first join's relay channel (its key)
    l.relay.set_send_hook([&](const net::Address& to, ByteSpan d) {
        if (l.passes(d) && kind_of(d) == kRelayed) {
            const Bytes key(d.begin() + 4, d.begin() + net::kRelayHeader);
            if (first.empty()) first = key;
            if (key == first && to.port() != l.host.port()) { // to the guest
                ++answers;
                return;
            }
        }
        l.sock.send_to(to, d);
    });
    CHECK(l.join(false));
    CHECK(l.run(8000, [&] { return l.joined(); }));
    CHECK(answers > 0 && l.count(net::Rv::Incoming) >= 2);
    l.run(1000);
    CHECK(l.joined() && l.left >= 1);
}

TEST(net_join_unanswered_ends_as_before) {
    // A host that is never told: the join ends 8 s after it first tried the host.
    Lobby l;
    if (!l.open()) SKIP("no UDP sockets here");
    l.lose = [](int kind, int) { return kind == int(net::Rv::Incoming); };
    CHECK(l.join(false));
    const double from = g_ms;
    CHECK(l.run(20000, [&] { return !l.guest.active(); }));
    std::printf("  gave up after %.2f s, looked up %d times\n", (g_ms - from) / 1000, l.count(net::Rv::Lookup));
    CHECK(g_ms - from > 7900 && g_ms - from < 9000);
    CHECK(l.count(net::Rv::Incoming) >= 3);
}

TEST(net_join_not_asked_again_after_refusal_or_cancel) {
    using Kind = net::Event::Kind;
    const auto got = [](const Lobby& l, Kind k) {
        for (const net::Event& e : l.guest_events)
            if (e.kind == k) return true;
        return false;
    };
    { // the relay server refuses the second lookup (the host closed its lobby meanwhile): no third one
        Lobby l;
        if (!l.open()) SKIP("no UDP sockets here");
        l.lose = [](int kind, int) { return kind == int(net::Rv::Incoming); };
        CHECK(l.join(false));
        CHECK(l.run(1000, [&] { return l.count(net::Rv::Bound) >= 1; }, 1));
        l.host.close();
        CHECK(l.run(3000, [&] { return l.count(net::Rv::Error) >= 1; }));
        l.run(500); // (a lookup already on its way)
        const int asked = l.count(net::Rv::Lookup);
        CHECK(l.run(12000, [&] { return !l.guest.active(); }));
        CHECK(got(l, Kind::Disconnected) && l.count(net::Rv::Lookup) == asked);
    }
    { // the host refuses the player (another disc)
        Lobby l;
        if (!l.open()) SKIP("no UDP sockets here");
        l.guest.set_disc({"files:8d5d67d9bdd40790", "Gran Turismo Concept (SCES-50858)"});
        CHECK(l.join(false));
        CHECK(l.run(1000, [&] { return got(l, Kind::Rejected); }, 1));
        l.run(3000);
        CHECK(l.count(net::Rv::Incoming) == 1);
    }
    { // the player cancels
        Lobby l;
        if (!l.open()) SKIP("no UDP sockets here");
        l.lose = [](int kind, int) { return kind == int(net::Rv::Incoming); };
        CHECK(l.join(false));
        CHECK(l.run(1000, [&] { return l.count(net::Rv::Bound) >= 1; }, 1));
        l.guest.close();
        l.run(3000);
        CHECK(l.count(net::Rv::Incoming) == 1);
    }
    { // a code nobody has
        Lobby l;
        if (!l.open()) SKIP("no UDP sockets here");
        CHECK(l.guest.join_code(l.server, l.host.code() == "ABCD2345" ? "ABCD2346" : "ABCD2345", "Guest", "b", 0));
        CHECK(l.run(1000, [&] { return got(l, Kind::Rejected); }, 1));
        l.run(3000);
        CHECK(l.count(net::Rv::Error) == 1);
    }
}
