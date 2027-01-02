// Online play: wire format, the session's reliable channel and lobby/race flow over
// loopback UDP (host + clients in one process), remote car prediction.

#include "test_framework.h"

#include "net/community_browser.h"
#include "net/discovery.h"
#include "net/saved_servers.h"
#include "net/protocol.h"
#include "base/file.h"
#include "base/sha256.h"
#include "disc/disc.h"
#include "disc/volume.h"
#include "formats/model/gltf.h"
#include "formats/png_writer.h"
#include "game/course_package.h"
#include "game/data/car_database.h"
#include "game/livery_package.h"
#include "game/mod_package.h"
#include "game/wheel_package.h"
#include "game/gt_mode.h"
#include "game/gt_state.h"
#include "game/gt_parts.h"
#include "game/net_car.h"
#include "net/geoip.h"
#include "net/relay_server.h"
#include "vfs/vfs.h"
#include "net/session.h"
#include "net/update_check.h"
#include "race/exact_setup.h"
#include "race/net_race.h"
#include "race/interp.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <netinet/in.h>
#include <sys/resource.h>
#include <sys/socket.h>
#endif

using namespace gt3r;

namespace {

// A simulated clock behind net::now_ms() (sessions, their receive threads and the relay server
// all read it): time moves only when the test advances it, so a machine too loaded to run the
// test at full speed does not make timers fire early (resends, punch give-up, the fall back to
// the relay, time-outs, rate limits, cookie windows). Every test that runs sessions or a relay
// server's step() declares one first (destroyed last, after the sessions' receive threads).
struct FakeClock {
    static inline std::atomic<double> ms{0};
    static inline bool on = false;
    static double read() { return ms.load(); }
    explicit FakeClock(double start = 1e6) { // not 0: some timers treat 0 as "never"
        ms = start;
        on = true;
        net::set_clock(&read);
    }
    ~FakeClock() {
        net::set_clock(nullptr);
        on = false;
    }
    FakeClock(const FakeClock&) = delete;
    FakeClock& operator=(const FakeClock&) = delete;
    static void advance(double d) { ms.store(ms.load() + d); } // the test thread is the only writer
};

// Waits in real time (bounded, generous) for what another thread or the kernel delivers
// (loopback datagrams arrive asynchronously on some systems, macOS among them).
bool settle(const std::function<bool()>& done, int wall_ms = 10000) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(wall_ms);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// One step of simulated time for the pumps: the real sleep lets the receive threads take in
// what was sent, so simulated time never runs ahead of real time.
void step_clock(double ms) {
    if (!FakeClock::on) {
        std::printf("  FAIL: pumping without a FakeClock\n");
        ++test::failures();
    }
    std::this_thread::sleep_for(std::chrono::microseconds(int(ms * 1000)));
    FakeClock::advance(ms);
}

// Pumps every session until `done` or 3 s of simulated time pass.
// Loopback only: no LAN endpoints in any session of these tests (see Session::set_advertise_lan).
const bool kNoLanEndpoints = (net::Session::set_advertise_lan(false), true);

bool pump(std::vector<net::Session*> s, const std::function<bool()>& done) {
    for (int i = 0; i < 600; ++i) {
        for (net::Session* x : s) x->poll();
        if (done()) return true;
        step_clock(5);
    }
    return false;
}

std::vector<net::Event> drain(net::Session& s) {
    std::vector<net::Event> out;
    while (auto e = s.next_event()) out.push_back(*e);
    return out;
}

bool has(const std::vector<net::Event>& ev, net::Event::Kind k) {
    for (const net::Event& e : ev)
        if (e.kind == k) return true;
    return false;
}

} // namespace

namespace {
u32 fbits(float v) {
    u32 b;
    std::memcpy(&b, &v, 4);
    return b;
}
} // namespace

// The microsecond count has passed 2^32. The low bits still distinguish successive lobby searches.
TEST(net_discovery_long_uptime) {
    FakeClock time(4294967.5);
    net::UdpSocket receiver;
    if (!receiver.open_local(0)) SKIP("no loopback UDP socket");
    net::DiscoveryWire wire;
    wire.port = receiver.local_port();
    for (u32 expected : {205u, 1205u}) {
        net::Discovery search(wire);
        CHECK(search.search(true));
        search.poll();
        net::Address from;
        u8 data[64];
        const size_t n = receiver.wait_readable(1000) ? receiver.recv_from(from, data, sizeof data) : 0;
        CHECK(n == 10);
        if (n != 10) return;
        net::Reader r(ByteSpan(data + 6, 4)); // magic, version and query type precede the search number
        CHECK(r.u32_() == expected);
        FakeClock::advance(1.0);
    }
}

TEST(net_wire_roundtrip) {
    // An exact car state: the record's floats bit for bit, the entry and the pad frames.
    net::CarSnapshot s;
    s.player = 3;
    s.tick = 12345;
    s.clock = -2950; // in the countdown
    net::CarMotion& m = s.motion;
    m.pos = {fbits(-812.3456f), fbits(640.0019f), fbits(21.25f)};
    m.vel = {fbits(55.55f), fbits(-20.04f), fbits(-1.2f)};
    m.heading = fbits(-1.25f), m.pitch = fbits(0.01f), m.roll = 0x80000000u, m.yaw_rate = fbits(-0.5f);
    m.omega = fbits(745.6f), m.steer_cmd = fbits(0.11f), m.axle_speed = {fbits(180.3f), fbits(181.0f)};
    m.pitch_rate = fbits(-0.3135f), m.roll_rate = fbits(0.0752f);
    m.rim_speed = {fbits(54.69f), fbits(54.7f), fbits(-0.094f), fbits(255.99f)};
    m.susp = {fbits(-0.0916f), fbits(-0.0931f), fbits(0.00305f), fbits(-0.5f)};
    m.gear = 3, m.clutch = 2;
    s.entry = {1, 1, false, true, 1, 1};
    s.laps = 2;
    s.rev_limiter = true;
    s.pit_surface = true, s.pit_hold = 30;
    s.inputs[0] = {0x1F, 2, 1, -4096, 4096, 120, 0, 0};
    s.inputs[1] = s.inputs[0];                          // repeated: one byte
    s.inputs[2] = {0x1B, 4, -1, 2048, 0, 4096, 4096, 4096}; // the back and third axes too
    s.input_count = 3;
    net::Writer w;
    net::write_snapshot(w, s);
    std::printf("  state: %zu bytes with %d frames of history (one repeated)\n", w.data.size(), net::kInputHistory);
    CHECK(w.data.size() <= 145);
    net::Reader r(w.data);
    net::CarSnapshot t;
    CHECK(net::read_snapshot(r, t));
    CHECK(r.at_end());
    CHECK(t.player == 3 && t.tick == 12345 && t.clock == -2950);
    CHECK(t.motion == s.motion && t.entry == s.entry);
    CHECK(t.pit_surface && t.pit_hold == 30);
    CHECK(t.laps == 2 && t.rev_limiter && !t.respawned);
    CHECK(t.input_count == 3 && t.inputs[0] == s.inputs[0] && t.inputs[1] == s.inputs[1] && t.inputs[2] == s.inputs[2]);
    // Read back and written again (the host relays states this way): the same bytes.
    net::Writer w2;
    net::write_snapshot(w2, t);
    CHECK(w2.data == w.data);
    // Typical analog driving: three different frames without the back or third axis.
    net::CarSnapshot d = s;
    d.inputs[1].steer = -4000, d.inputs[2] = d.inputs[0], d.inputs[2].steer = -3900;
    net::Writer wd;
    net::write_snapshot(wd, d);
    std::printf("  state while steering: %zu bytes\n", wd.data.size());
    CHECK(wd.data.size() <= 138);
    // Truncated input fails cleanly.
    net::Reader cut(ByteSpan(w.data.data(), w.data.size() - 3));
    CHECK(!net::read_snapshot(cut, t));
    // A car takes another machine's rates, rim speeds and suspension within their limits; those within them as sent.
    net::CarMotion wild = s.motion;
    wild.pitch_rate = fbits(-1e30f), wild.rim_speed[2] = fbits(3e9f), wild.susp[1] = fbits(1e20f), wild.susp[3] = fbits(-7.0f);
    const net::CarMotion held = net::bounded(wild);
    CHECK(held.pitch_rate == fbits(-32.0f) && held.rim_speed[2] == fbits(256.0f) && held.susp[1] == fbits(0.5f) && held.susp[3] == fbits(-0.5f));
    CHECK(net::bounded(s.motion) == s.motion);
    // A float a peer sends as infinity or NaN is refused (the exact core would carry it; the host's floats would not).
    net::CarSnapshot bad = s;
    bad.motion.vel[1] = 0x7FC00000u;
    net::Writer wb;
    net::write_snapshot(wb, bad);
    net::Reader rb(wb.data);
    CHECK(!net::read_snapshot(rb, t));
    // A repeat marker without a frame before it is malformed.
    net::CarSnapshot one = s;
    one.input_count = 1;
    net::Writer w1;
    net::write_snapshot(w1, one);
    w1.data[w1.data.size() - 8] = 0xFF; // the first frame's flags byte
    net::Reader r1(ByteSpan(w1.data.data(), w1.data.size() - 7));
    CHECK(!net::read_snapshot(r1, t));
    // A NaN from a peer never reaches us.
    net::Writer n;
    n.f32_(std::nanf(""));
    net::Reader nr(n.data);
    CHECK(nr.f32_() == 0.0f);
}

TEST(net_snapshot_completion) {
    // What the wire leaves out: the race time from the clock, the physics frame (Z up) in the course frame, the lamps.
    net::CarSnapshot s;
    s.clock = 4500;
    s.motion.pos = {fbits(10), fbits(20), fbits(1.5f)};
    s.motion.vel = {fbits(3), fbits(-4), fbits(0.5f)};
    s.motion.heading = fbits(0.5f), s.motion.yaw_rate = fbits(0.25f);
    s.motion.gear = 0;
    s.inputs[0].brake = 2048;
    s.input_count = 1;
    race::complete_snapshot(s);
    CHECK(std::fabs(s.race_time - 1.5f) < 1e-6f);
    CHECK(s.state.position.x == 10 && s.state.position.y == 1.5f && s.state.position.z == -20);
    CHECK(s.state.velocity.x == 3 && s.state.velocity.y == 0.5f && s.state.velocity.z == 4);
    CHECK(std::fabs(s.state.speed_kmh - std::sqrt(25.25f) * 3.6f) < 1e-3f);
    CHECK(s.body_x == 10 && s.body_z == -20 && s.heading == 0.5f && s.yaw_rate == 0.25f);
    CHECK(s.state.gear == -1 && std::fabs(s.brake - 0.5f) < 1e-6f);
    // The heading's rotation turns the car's nose (-Z) to the physics frame's forward axis (cos h, sin h) in the course
    // frame (x, -y).
    sim::Vec3 nose = race::rotate(s.state.orientation, {0, 0, -1});
    CHECK(std::fabs(nose.x - std::cos(0.5f)) < 1e-5f && std::fabs(nose.z + std::sin(0.5f)) < 1e-5f);
}

TEST(net_resolve) {
    net::Address a;
    CHECK(net::resolve("127.0.0.1", 1234, a));
    CHECK(a.port() == 1234 && a.to_string() == "127.0.0.1:1234");
    CHECK(net::resolve("127.0.0.1:99", 1234, a));
    CHECK(a.port() == 99);
    CHECK(net::resolve("[::1]:7", 1234, a));
    CHECK(a.port() == 7 && a.to_string() == "[::1]:7");
}

#if defined(__APPLE__)
namespace {
// A plain IPv4 socket on `port` (0 = any) on every interface, as another program might hold one: its fd, or -1.
int hold_ipv4(u16 port, u16* got = nullptr) {
    int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    sockaddr_in s{};
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = htonl(INADDR_ANY);
    s.sin_port = htons(port);
    socklen_t len = sizeof s;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&s), len) != 0 || getsockname(fd, reinterpret_cast<sockaddr*>(&s), &len) != 0) {
        ::close(fd);
        return -1;
    }
    if (got) *got = ntohs(s.sin_port);
    return fd;
}
} // namespace
#endif

TEST(net_host_port_held_for_ipv4) {
#if !defined(__APPLE__)
    SKIP("macOS only");
#else
    // macOS does not check a dual-stack bind against IPv4 sockets: a host on a port another program holds for IPv4
    // would never hear its IPv4 guests. Many held ports make a collision likely when it can happen.
    rlimit lim{};
    getrlimit(RLIMIT_NOFILE, &lim);
    const rlim_t want = std::min<rlim_t>(lim.rlim_max, 4096);
    if (lim.rlim_cur < want) {
        lim.rlim_cur = want;
        setrlimit(RLIMIT_NOFILE, &lim);
        getrlimit(RLIMIT_NOFILE, &lim);
    }
    const int kHeld = std::min(1500, int(lim.rlim_cur) / 2 - 100), kHosts = std::min(400, kHeld / 3);
    if (kHosts < 20) SKIP("too few file descriptors");
    std::vector<int> fds;
    std::set<u16> held;
    for (int i = 0; i < kHeld; ++i) {
        u16 p = 0;
        int fd = hold_ipv4(0, &p);
        if (fd < 0) break;
        fds.push_back(fd);
        held.insert(p);
    }
    if (held.empty()) SKIP("no UDP sockets here");
    {
        // A named port held for IPv4 is refused, like any port in use.
        net::UdpSocket named;
        std::string err;
        CHECK(!named.open(*held.begin(), &err));
        CHECK(!named.is_open() && !err.empty());
        // Any free port never is one of them.
        std::vector<std::unique_ptr<net::UdpSocket>> hosts;
        int on_held = 0;
        for (int i = 0; i < kHosts; ++i) {
            auto h = std::make_unique<net::UdpSocket>();
            if (!h->open(0)) break;
            on_held += int(held.count(h->local_port()));
            hosts.push_back(std::move(h));
        }
        CHECK(int(hosts.size()) == kHosts);
        CHECK(on_held == 0);
        // The host keeps its port for IPv4 too, and hears an IPv4 guest on 127.0.0.1.
        net::UdpSocket& host = *hosts.front();
        const u16 port = host.local_port();
        CHECK(hold_ipv4(port) < 0);
        net::Address to;
        CHECK(net::resolve("127.0.0.1", port, to));
        net::UdpSocket guest;
        CHECK(guest.open_for(to));
        const u8 hello[3] = {1, 2, 3};
        CHECK(guest.send_to(to, ByteSpan(hello, sizeof hello)));
        net::Address from;
        u8 buf[16];
        size_t n = 0;
        settle([&] { return (n = host.recv_from(from, buf, sizeof buf)) != 0; });
        CHECK(n == 3 && from.port() == guest.local_port());
        // A named free port works (the one a fresh IPv4 socket got, now let go).
        u16 free_port = 0;
        int probe = hold_ipv4(0, &free_port);
        CHECK(probe >= 0);
        if (probe >= 0) ::close(probe);
        net::UdpSocket free_host;
        CHECK(free_host.open(free_port) && free_host.local_port() == free_port);
    }
    for (int fd : fds) ::close(fd);
#endif
}

static void session_flow(float loss) {
    FakeClock clock;
    net::Session host, c1, c2;
    std::string err;
    if (!host.host(0, "Host", "r34_gtr_v_99", 1, &err)) SKIP("no UDP sockets here");
    std::string addr = "127.0.0.1:" + std::to_string(host.port());
    host.set_loss(loss);
    // One joins first (and so is player 1) before Two: the tests below rely on the ids.
    c1.set_loss(loss);
    CHECK(c1.join(addr, "One", "nsx_type_r_02", 2, &err));
    CHECK(pump({&host, &c1}, [&] { return c1.my_id() == 1; }));
    CHECK(c2.join(addr, "Two", "supra_rz_97", 3, &err));
    c2.set_loss(loss);
    std::vector<net::Session*> all{&host, &c1, &c2};
    net::Settings st;
    st.course = "trialmt";
    st.laps = 3;
    st.ghost_ping_ms = 120;
    host.set_settings(st);
    CHECK(pump(all, [&] { return host.players().size() == 3 && c1.players().size() == 3 && c2.players().size() == 3; }));
    CHECK(c1.my_id() == 1 && c2.my_id() == 2);
    CHECK(c2.course() == "trialmt" && c2.laps() == 3);
    const net::Player* p2 = c1.player(2);
    CHECK(p2 && p2->name == "Two" && p2->car == "supra_rz_97" && p2->paint == 3);
    CHECK(has(drain(c1), net::Event::Kind::Joined));

    // Ready -> load -> loaded -> go.
    CHECK(!host.all_ready());
    c1.set_ready(true);
    c2.set_car("impreza_wrc_01", 0);
    c2.set_ready(true);
    CHECK(pump(all, [&] { return host.all_ready(); }));
    CHECK(host.player(2) && host.player(2)->car == "impreza_wrc_01");
    host.load();
    std::vector<net::Event> e1;
    CHECK(pump(all, [&] {
        for (auto& e : drain(c1)) e1.push_back(e);
        return has(e1, net::Event::Kind::Load);
    }));
    for (const net::Event& e : e1)
        if (e.kind == net::Event::Kind::Load) CHECK(e.course == "trialmt" && e.laps == 3 && e.grid.size() == 3);
    host.loaded(), c1.loaded(), c2.loaded();
    CHECK(pump(all, [&] { return host.all_loaded(); }));
    drain(host), drain(c2);
    host.go(1000);
    double go_at = 0;
    CHECK(pump(all, [&] {
        for (auto& e : drain(c2))
            if (e.kind == net::Event::Kind::Go) go_at = e.start_at_ms;
        return go_at > 0;
    }));
    double host_at = 0;
    for (auto& e : drain(host))
        if (e.kind == net::Event::Kind::Go) host_at = e.start_at_ms;
    // Loopback with resends: the start times agree to well under a frame or two without loss.
    if (loss == 0) CHECK(std::fabs(go_at - host_at) < 30);

    // States: a client's car reaches the other client through the host.
    for (u32 t = 1; t <= 20; ++t) {
        net::CarSnapshot s;
        s.tick = t;
        s.motion.pos = {fbits(float(t)), 0, 0};
        c1.send_state(s);
        s.motion.pos = {0, 0, fbits(float(t))};
        host.send_state(s);
        for (net::Session* x : all) x->poll();
    }
    CHECK(pump(all, [&] {
        const net::Session::Remote* a = c2.remote(1);
        const net::Session::Remote* b = c2.remote(0);
        return a && b && a->snap.tick >= 15 && b->snap.tick >= 15;
    }));
    // Each car's own state, bit for bit (with loss the newest state to arrive may be any tick from 15 on).
    CHECK(c2.remote(1) && c2.remote(1)->snap.player == 1 &&
          c2.remote(1)->snap.motion.pos[0] == fbits(float(c2.remote(1)->snap.tick)));
    CHECK(c2.remote(0) && c2.remote(0)->snap.motion.pos[2] == fbits(float(c2.remote(0)->snap.tick)));
    CHECK(!c2.remote(2)); // never our own car

    // A finish is relayed to everyone.
    c2.send_finish(95.5, 30.25);
    std::vector<net::Event> f1, fh;
    CHECK(pump(all, [&] {
        for (auto& e : drain(c1)) f1.push_back(e);
        for (auto& e : drain(host)) fh.push_back(e);
        return has(f1, net::Event::Kind::Finish) && has(fh, net::Event::Kind::Finish);
    }));
    for (const net::Event& e : f1)
        if (e.kind == net::Event::Kind::Finish) CHECK(e.player == 2 && e.time == 95.5 && e.best == 30.25);

    // Leaving: the host and the other client hear about it.
    c1.close();
    std::vector<net::Event> r2;
    CHECK(pump({&host, &c2}, [&] {
        for (auto& e : drain(c2)) r2.push_back(e);
        return host.players().size() == 2 && has(r2, net::Event::Kind::Retire);
    }));
    host.close();
    std::vector<net::Event> d2;
    CHECK(pump({&c2}, [&] {
        for (auto& e : drain(c2)) d2.push_back(e);
        return has(d2, net::Event::Kind::Disconnected);
    }));
    CHECK(!c2.active());
}

TEST(net_session_flow) { session_flow(0); }
TEST(net_session_flow_lossy) { session_flow(0.3f); } // 30 % of datagrams dropped each way

// Host + two clients; returns once both clients are in the roster.
static bool three(net::Session& host, net::Session& c1, net::Session& c2) {
    if (!host.host(0, "Host", "a", 0)) return false;
    std::string addr = "127.0.0.1:" + std::to_string(host.port());
    // One first, so it is player 1 and Two player 2 (a relayed join can be slower than a direct one).
    c1.join(addr, "One", "b", 0);
    if (!pump({&host, &c1}, [&] { return c1.my_id() == 1; })) return false;
    c2.join(addr, "Two", "c", 0);
    return pump({&host, &c1, &c2}, [&] { return c1.players().size() == 3 && c2.players().size() == 3; });
}

// Ten states from c1 (ticks `first` on), the three sessions polled after each: whether c2 then gets the last of them.
static bool states_reach_c2(net::Session& host, net::Session& c1, net::Session& c2, u32 first) {
    for (u32 t = first; t < first + 10; ++t) {
        net::CarSnapshot s;
        s.tick = t;
        c1.send_state(s);
        for (net::Session* x : {&host, &c1, &c2}) x->poll();
    }
    return pump({&host, &c1, &c2}, [&] { return c2.remote(1) && c2.remote(1)->snap.tick == first + 9; });
}

TEST(net_mesh_direct_links) {
    // The clients punch through to each other (loopback: no NAT, but the same handshake) and
    // then exchange states directly; the host stops relaying for that pair.
    FakeClock clock;
    net::Session host, c1, c2;
    if (!three(host, c1, c2)) SKIP("no UDP sockets here");
    CHECK(pump({&host, &c1, &c2}, [&] { return c1.link(2).direct && c2.link(1).direct; }));
    CHECK(c1.link(0).direct && c1.link(2).known);
    std::printf("  direct link c1<->c2: %.1f ms round trip\n", c1.link(2).rtt_ms);
    // States between the clients now arrive over the direct link.
    CHECK(states_reach_c2(host, c1, c2, 1));
    // The host relays nothing more for the pair: closing the host's relay path (block the host's
    // sends) still delivers c1's states to c2.
    host.set_loss(1.0f);
    CHECK(states_reach_c2(host, c1, c2, 11));
}

// The host's CPU cars (docs/dev/ONLINE.md "CPU cars"): the lineup and descriptors reach everyone, the grid holds their ids
// around the players, their states, finishes and contacts travel from and to the host, and no client can speak for one.
TEST(net_cpu_cars_session) {
    FakeClock clock;
    net::Session host, c1, c2;
    if (!three(host, c1, c2)) SKIP("no UDP sockets here");
    std::vector<net::Session*> all{&host, &c1, &c2};
    CHECK(pump(all, [&] { return c1.link(2).direct && c2.link(1).direct; }));
    net::Settings st;
    st.course = "trialmt";
    net::Settings::CpuCar a, b;
    a.paint = 3, a.skill = 2;
    for (size_t k = 0; k < a.driver.size(); ++k) a.driver[k] = u8(10 + k);
    b.paint = 1, b.skill = 0;
    b.driver[0] = 70;
    st.cpu = {a, b};
    st.cpu_place = 1;
    host.set_settings(st);
    const Bytes info_a{1, 2, 3}, info_b{4, 5};
    host.set_cpu_car_info(0, info_a);
    host.set_cpu_car_info(1, info_b);
    CHECK(pump(all, [&] {
        return c1.settings().cpu.size() == 2 && c2.car_info(net::kCpuId + 1) && c1.car_info(net::kCpuId);
    }));
    CHECK(c1.settings().cpu == st.cpu && c1.settings().cpu_place == 1);
    CHECK(*c1.car_info(net::kCpuId) == info_a && *c2.car_info(net::kCpuId + 1) == info_b);
    // A roster change keeps them (the roster drops the descriptors of players who left).
    c1.set_ready(true), c2.set_ready(true);
    CHECK(pump(all, [&] { return host.all_ready(); }));
    CHECK(pump(all, [&] { return c2.player(1) && c2.player(1)->ready; }));
    CHECK(c2.car_info(net::kCpuId) && *c2.car_info(net::kCpuId) == info_a);
    // The grid: one CPU car ahead of the players, the other behind them.
    host.load();
    CHECK(pump(all, [&] { return c1.grid().size() == 5 && c2.grid().size() == 5; }));
    const std::vector<u8> grid{u8(net::kCpuId), 0, 1, 2, u8(net::kCpuId + 1)};
    CHECK(host.grid() == grid && c1.grid() == grid && c2.grid() == grid);
    CHECK(c1.link(net::kCpuId).known && c1.link(net::kCpuId).rtt_ms == c1.link(0).rtt_ms);
    // States: the host's CPU cars reach every client; a client's state never passes for a CPU car's.
    for (u32 t = 1; t <= 10; ++t) {
        net::CarSnapshot s;
        s.player = net::kCpuId;
        s.tick = t;
        s.motion.pos = {fbits(float(t)), 0, 0};
        host.send_cpu_state(s);
        s.player = net::kCpuId + 1;
        c1.send_state(s); // (a client cannot)
        for (net::Session* x : all) x->poll();
    }
    CHECK(pump(all, [&] {
        return c1.remote(net::kCpuId) && c2.remote(net::kCpuId) && c2.remote(net::kCpuId)->snap.tick == 10 && c2.remote(1) &&
               c2.remote(1)->snap.tick == 10;
    }));
    CHECK(c2.remote(net::kCpuId)->snap.motion.pos[0] == fbits(10.0f));
    CHECK(!c2.remote(net::kCpuId + 1) && !host.remote(net::kCpuId + 1));
    drain(host), drain(c1), drain(c2);
    // A CPU car's finish, from the host.
    host.send_cpu_finish(net::kCpuId + 1, 100.5, 33.25);
    std::vector<net::Event> f2;
    CHECK(pump(all, [&] {
        for (auto& e : drain(c2)) f2.push_back(e);
        return has(f2, net::Event::Kind::Finish);
    }));
    for (const net::Event& e : f2)
        if (e.kind == net::Event::Kind::Finish) CHECK(e.player == net::kCpuId + 1 && e.time == 100.5 && e.best == 33.25);
    // Contacts: a client's hit on a CPU car goes to the host; a CPU car's hit on a player comes from the host as that car's;
    // a client cannot send one as a CPU car.
    net::Event::Hit hit{7, 1.0f, 2.0f, 300.0f, -400.0f};
    c2.send_contact(net::kCpuId, hit);
    host.send_contact(1, hit, net::kCpuId + 1);
    c1.send_contact(2, hit, net::kCpuId);
    std::vector<net::Event> eh, e1, e2;
    CHECK(pump(all, [&] {
        for (auto& e : drain(host)) eh.push_back(e);
        for (auto& e : drain(c1)) e1.push_back(e);
        for (auto& e : drain(c2)) e2.push_back(e);
        return has(eh, net::Event::Kind::Contact) && has(e1, net::Event::Kind::Contact) && has(e2, net::Event::Kind::Contact);
    }));
    for (const net::Event& e : eh)
        if (e.kind == net::Event::Kind::Contact) CHECK(e.target == net::kCpuId && e.player == 2 && e.contact.jx == 300.0f);
    for (const net::Event& e : e1)
        if (e.kind == net::Event::Kind::Contact) CHECK(e.target == 1 && e.player == net::kCpuId + 1 && e.contact.jz == -400.0f);
    for (const net::Event& e : e2)
        if (e.kind == net::Event::Kind::Contact) CHECK(e.target == 2 && e.player == 1);
}

static constexpr double kBlockedPunchMs = 300;

static void block_peer_link(net::Session& c1, net::Session& c2) {
    c1.set_block_direct(true);
    c1.set_punch_give_up_ms(kBlockedPunchMs);
    c2.set_punch_give_up_ms(kBlockedPunchMs);
}

// three() has delivered the roster to both clients and started their direct-link attempts.
// Cross the configured deadline, then wait for each client to report its actual fallback.
static void check_host_fallback(net::Session& host, net::Session& c1, net::Session& c2) {
    FakeClock::advance(kBlockedPunchMs + 1);
    bool one = false, two = false;
    CHECK(pump({&host, &c1, &c2}, [&] {
        for (const auto& e : drain(c1))
            if (e.kind == net::Event::Kind::Link && e.player == 2) one = true;
        for (const auto& e : drain(c2))
            if (e.kind == net::Event::Kind::Link && e.player == 1) two = true;
        return one && two;
    }));
    CHECK(c1.link(2).known && !c1.link(2).direct);
    CHECK(c2.link(1).known && !c2.link(1).direct);
}

TEST(net_mesh_relay_fallback) {
    // Punching blocked (symmetric NAT): the pair gives up and the host relays their states.
    FakeClock clock;
    net::Session host, c1, c2;
    block_peer_link(c1, c2);
    if (!three(host, c1, c2)) SKIP("no UDP sockets here");
    check_host_fallback(host, c1, c2);
    CHECK(states_reach_c2(host, c1, c2, 1));
}

// Load and Go can beat the first successful ping, especially over the relay. Before the
// first clock sample a raw host timestamp is meaningless on a client with a different clock.
TEST(net_clock_sync_before_first_pong) {
    FakeClock clock(50); // both clocks below the first 250 ms ping
    net::Session host, client;
    client.set_clock_skew(150);
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    client.join("127.0.0.1:" + std::to_string(host.port()), "One", "b", 0);
    auto poll = [&] { host.poll(), client.poll(); };
    CHECK(settle([&] { poll(); return client.my_id() == 1; }));
    host.load();
    CHECK(settle([&] { poll(); return !client.in_lobby(); }));
    host.loaded(), client.loaded();
    CHECK(settle([&] { poll(); return host.all_loaded(); }));
    drain(client);
    host.go(1500);
    host.set_car_info({42}); // a reliable message after Go, proving that Go arrived
    CHECK(settle([&] { poll(); return client.car_info(0) && *client.car_info(0) == Bytes{42}; }));
    CHECK(!has(drain(client), net::Event::Kind::Go));
    CHECK(client.race_start_ms() == 0);
    clock.advance(300);
    CHECK(settle([&] { poll(); return client.clock_offset_ms() == -150; }));
    CHECK(client.race_start_ms() == host.race_start_ms() + 150);
    int starts = 0;
    for (auto& e : drain(client))
        if (e.kind == net::Event::Kind::Go) {
            ++starts;
            CHECK(e.start_at_ms == host.race_start_ms() + 150);
        }
    CHECK(starts == 1);
    clock.advance(300);
    CHECK(pump({&host, &client}, [&] { return FakeClock::read() >= 1000; }));
    CHECK(!has(drain(client), net::Event::Kind::Go));
}

// The start signal goes to a guest again with every frame until it answers: a lost one is made up for within a frame, and
// the guest starts once.
TEST(net_start_signal_copies) {
    FakeClock clock;
    net::Session host, client;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    client.join("127.0.0.1:" + std::to_string(host.port()), "One", "b", 0);
    CHECK(pump({&host, &client}, [&] { return client.my_id() == 1; }));
    pump({&host, &client}, [&] { return client.link(0).known && FakeClock::read() > 1e6 + 1000; });
    host.load();
    CHECK(pump({&host, &client}, [&] { return !client.in_lobby(); }));
    host.loaded(), client.loaded();
    CHECK(pump({&host, &client}, [&] { return host.all_loaded(); }));
    drain(client);
    host.go(600);
    host.set_loss(1); // the signal itself is lost
    host.poll();
    host.set_loss(0);
    clock.advance(20); // (the next resend of the reliable channel is 100 ms away)
    host.poll();
    CHECK(settle([&] { client.poll(); return client.race_start_ms() > 0; }));
    CHECK(client.race_start_ms() == host.race_start_ms());
    int starts = 0;
    CHECK(pump({&host, &client}, [&] {
        for (auto& e : drain(client)) starts += e.kind == net::Event::Kind::Go;
        return FakeClock::read() > host.race_start_ms() + 500;
    }));
    CHECK(starts == 1);
}

TEST(net_clock_sync) {
    // A client whose clock is 5 s ahead: the offset is measured, and the countdown starts at the
    // same real instant on both (within a few ms over loopback).
    FakeClock clock;
    net::Session host, c1;
    c1.set_clock_skew(5000);
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    c1.join("127.0.0.1:" + std::to_string(host.port()), "One", "b", 0);
    CHECK(pump({&host, &c1}, [&] { return c1.my_id() == 1; }));
    // Wait for an accurate clock sample before comparing the two start times.
    CHECK(pump({&host, &c1}, [&] { return std::fabs(c1.clock_offset_ms() + 5000) < 5; }));
    std::printf("  clock offset %.2f ms (true -5000)\n", c1.clock_offset_ms());
    host.load();
    pump({&host, &c1}, [&] { return !c1.in_lobby(); });
    host.go(500);
    CHECK(pump({&host, &c1}, [&] { return c1.race_start_ms() > 0; }));
    double real_host = host.race_start_ms(), real_client = c1.race_start_ms() - 5000;
    std::printf("  start instants differ by %.2f ms\n", real_client - real_host);
    CHECK(std::fabs(real_client - real_host) < 5);
}

// The old peer must see the reason for the refusal in a format it can read.
static void check_old_protocol(u16 version, const char* build) {
    FakeClock clock;
    net::Session host;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    net::Address ha;
    CHECK(net::resolve("127.0.0.1:" + std::to_string(host.port()), 0, ha));
    net::UdpSocket old;
    CHECK(old.open_for(ha));
    // One reliable Hello on the old protocol, sequence and acknowledgement both zero.
    net::Writer hello;
    hello.u8_(u8(net::Msg::Hello));
    hello.u16_(version);
    hello.str("Old"), hello.str("r34_gtr_v_99"), hello.u8_(0), hello.str(build), hello.u8_(0);
    net::Writer w;
    w.bytes(ByteSpan(reinterpret_cast<const u8*>("GT3N"), 4));
    w.u16_(version), w.u16_(0), w.u8_(1), w.u16_(0), w.u16_(u16(hello.data.size()));
    w.bytes(hello.data);
    w.u8_(0);
    CHECK(old.send_to(ha, w.data));
    std::string reply;
    CHECK(pump({&host}, [&] {
        u8 buf[2048];
        net::Address from;
        while (size_t n = old.recv_from(from, buf, sizeof buf)) reply.append(reinterpret_cast<const char*>(buf), n);
        return reply.find("update") != std::string::npos;
    }));
    CHECK(reply.find("update required: the host has a newer version of the game (online protocol " +
                     std::to_string(net::kProtocolVersion) + ", yours " + std::to_string(version) + ")") != std::string::npos);
    CHECK(host.players().size() == 1); // not let in
}

TEST(net_old_protocol_told_to_update) {
    check_old_protocol(3, "0.3.0");
    check_old_protocol(6, "0.9.7"); // the last protocol with rounded car states
    check_old_protocol(7, "0.10.0"); // no required courses and separate wheel offers
    // The other way round: a newer game is told the host must update.
    CHECK(net::protocol_mismatch(net::kProtocolVersion + 1).find("the host needs to update") != std::string::npos);
}

TEST(net_session_rejects_when_racing) {
    FakeClock clock;
    net::Session host, c1, late;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    std::string addr = "127.0.0.1:" + std::to_string(host.port());
    c1.join(addr, "One", "b", 0);
    CHECK(pump({&host, &c1}, [&] { return c1.my_id() == 1; }));
    host.load();
    late.join(addr, "Late", "c", 0);
    std::vector<net::Event> ev;
    CHECK(pump({&host, &c1, &late}, [&] {
        for (auto& e : drain(late)) ev.push_back(e);
        return has(ev, net::Event::Kind::Rejected);
    }));
    CHECK(!late.active());
    CHECK(host.players().size() == 2);
}

TEST(net_session_disc_must_match) {
    // The host lets in only players whose disc matches its own: a Gran Turismo 3 release joins a Gran Turismo 3 host
    // whatever its region, another disc is turned away with both discs named, and a host on that disc lets it in.
    FakeClock clock;
    const net::OnlineDisc gtc{"files:8d5d67d9bdd40790", "Gran Turismo Concept (SCES-50858)"};
    net::Session host, gt3, other;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    const std::string addr = "127.0.0.1:" + std::to_string(host.port());
    gt3.join(addr, "One", "b", 0);
    CHECK(pump({&host, &gt3}, [&] { return gt3.my_id() == 1; }));
    other.set_disc(gtc);
    other.join(addr, "Two", "c", 0);
    std::vector<net::Event> ev;
    CHECK(pump({&host, &gt3, &other}, [&] {
        for (auto& e : drain(other)) ev.push_back(e);
        return has(ev, net::Event::Kind::Rejected);
    }));
    std::string why;
    for (const net::Event& e : ev)
        if (e.kind == net::Event::Kind::Rejected) why = e.text;
    CHECK(why == "the host plays a Gran Turismo 3 release, you Gran Turismo Concept (SCES-50858); discs must match");
    CHECK(!other.active() && host.players().size() == 2);
    // A host on that disc: the same disc joins, a Gran Turismo 3 release does not.
    net::Session chost, same, plain;
    chost.set_disc(gtc), same.set_disc(gtc);
    CHECK(chost.host(0, "Host", "a", 0));
    const std::string caddr = "127.0.0.1:" + std::to_string(chost.port());
    same.join(caddr, "Same", "b", 0);
    CHECK(pump({&chost, &same}, [&] { return same.my_id() == 1; }));
    plain.join(caddr, "Plain", "c", 0);
    ev.clear();
    CHECK(pump({&chost, &same, &plain}, [&] {
        for (auto& e : drain(plain)) ev.push_back(e);
        return has(ev, net::Event::Kind::Rejected);
    }));
    CHECK(chost.players().size() == 2);
}

TEST(net_online_disc_identity) {
    // Which discs race together (docs/dev/ONLINE.md "Discs").
    DiscInfo us, pal, mod, gtc, patched;
    us.serial = "PBPX_955.03", us.verified = true, us.digest = "164c486ca0a61886";
    pal.serial = "SCES_502.94", pal.verified = true, pal.region = Region::Europe, pal.digest = "075246ad42a4b418";
    CHECK(game::online_disc(&us, GameKind::Gt3).id == "gt3" && game::online_disc(&pal, GameKind::Gt3).id == "gt3");
    // A disc the game does not know (a mod under its own serial): its files.
    mod.serial = "SCEF_502.94", mod.region = Region::Europe, mod.digest = "0123456789abcdef";
    CHECK(game::online_disc(&mod, GameKind::Gt3).id == "files:0123456789abcdef");
    CHECK(game::online_disc(&mod, GameKind::Gt3).name == "an unrecognized disc (SCEF-50294)");
    // Two versions of it: both named the same, told apart.
    CHECK(net::disc_mismatch({"files:1", "an unrecognized disc (SCEF-50294)"}, {"files:2", "an unrecognized disc (SCEF-50294)"}) ==
          "the host plays another version of an unrecognized disc (SCEF-50294); discs must match");
    // A known release whose files were changed.
    patched = pal, patched.modified = true, patched.digest = "fedcba9876543210";
    patched.description = "Gran Turismo 3 A-Spec (PAL)";
    CHECK(game::online_disc(&patched, GameKind::Gt3).id == "files:fedcba9876543210");
    CHECK(game::online_disc(&patched, GameKind::Gt3).name == "a modified copy of Gran Turismo 3 A-Spec (PAL) (SCES-50294)");
    // A Gran Turismo Concept release.
    gtc.serial = "SCES_508.58", gtc.digest = "8d5d67d9bdd40790", gtc.data.game = GameKind::Concept;
    CHECK(game::online_disc(&gtc, GameKind::Concept).id == "files:8d5d67d9bdd40790");
    CHECK(game::online_disc(&gtc, GameKind::Concept).name == "Gran Turismo Concept (SCES-50858)");
    // No disc image (the files alone).
    CHECK(game::online_disc(nullptr, GameKind::Gt3).id == "gt3");
    CHECK(game::online_disc(nullptr, GameKind::Concept).id != "gt3");
}

TEST(net_remote_car_prediction) {
    race::RemoteCar rc;
    net::CarSnapshot s;
    s.tick = 60;
    s.race_time = 1.0f;
    s.state.position = {0, 0, 0};
    s.state.velocity = {20, 0, 0};
    s.body_x = 0, s.body_z = 0, s.heading = 0, s.yaw_rate = 0;
    rc.receive(s);
    // 0.1 s later: 2 m along its velocity.
    race::RemoteCar::Pose p = rc.predict(1.1);
    CHECK(std::fabs(p.state.position.x - 2.0f) < 1e-4f && std::fabs(p.body_x - 2.0f) < 1e-4f);
    // Never extrapolated beyond the cap.
    p = rc.predict(5.0);
    CHECK(std::fabs(p.state.position.x - 20.0f * float(race::RemoteCar::kMaxExtrapolation)) < 1e-3f);
    // A correction is blended in, not snapped: the shown car starts at the old prediction.
    net::CarSnapshot s2 = s;
    s2.tick = 66;
    s2.race_time = 1.1f;
    s2.state.position = {3, 0, 0}; // 1 m further than predicted
    s2.body_x = 3;
    rc.receive(s2, 1.1);
    p = rc.predict(1.1);
    CHECK(std::fabs(p.body_x - 3.0f) < 1e-4f);              // collisions use the newest truth
    CHECK(std::fabs(p.state.position.x - 2.0f) < 1e-3f);    // the shown car has not jumped
    p = rc.predict(1.6);
    CHECK(std::fabs(p.state.position.x - (3.0f + 20.0f * float(race::RemoteCar::kMaxExtrapolation))) < 0.05f); // converged
    // Older snapshots are ignored.
    net::CarSnapshot old = s;
    old.tick = 10;
    old.state.position = {-100, 0, 0};
    rc.receive(old, 1.6);
    CHECK(rc.latest().tick == 66);
}

// --- rendezvous / relay server ----------------------------------------------------

namespace {

// Pumps the sessions and the in-process relay server until `done` or 4 s of simulated time pass.
bool pump_rv(net::RelayServer& srv, std::vector<net::Session*> s, const std::function<bool()>& done) {
    for (int i = 0; i < 800; ++i) {
        srv.step(0);
        for (net::Session* x : s) x->poll();
        if (done()) return true;
        step_clock(5);
    }
    return false;
}

struct RvParty {
    FakeClock clock; // first: outlives the sessions
    net::RelayServer srv;
    net::Session host, c1, c2;
    std::string server;
    bool start(bool block_c1 = false) {
        if (!srv.open(0)) return false;
        server = "127.0.0.1:" + std::to_string(srv.port());
        c1.set_block_direct(block_c1);
        c1.set_punch_give_up_ms(800), c2.set_punch_give_up_ms(800);
        if (!host.host_via(server, "Host", "a", 0)) return false;
        if (!pump_rv(srv, {&host}, [&] { return !host.code().empty(); })) return false;
        // One first, so it is player 1 and Two player 2 (CI saw a relayed One join after Two).
        c1.join_code(server, host.code(), "One", "b", 0);
        if (!pump_rv(srv, {&host, &c1}, [&] { return c1.my_id() == 1; })) return false;
        c2.join_code(server, host.code(), "Two", "c", 0);
        return pump_rv(srv, {&host, &c1, &c2}, [&] { return c1.players().size() == 3 && c2.players().size() == 3; });
    }
    std::vector<net::Session*> all() { return {&host, &c1, &c2}; }
};

// A raw rendezvous client poking the server directly: one socket, its cookie, the last reply.
struct RvProbe {
    net::RelayServer& srv;
    net::Address sa;
    net::UdpSocket sock;
    u64 cookie = 0;
    net::GameVersion version; // sent in every request (0.0.0 unless a test sets one)
    Bytes keep;
    size_t sent = 0; // size of the last request
    net::Rv type{};
    net::Reader body{ByteSpan{}};
    explicit RvProbe(net::RelayServer& s) : srv(s) {
        net::resolve("127.0.0.1:" + std::to_string(srv.port()), 0, sa);
        sock.open_for(sa);
    }
    net::Address addr() const {
        net::Address a;
        net::resolve("127.0.0.1:" + std::to_string(sock.local_port()), 0, a);
        return a;
    }
    // The next control datagram for us (false: none within wall_ms of real time). The server
    // runs meanwhile; its clock (FakeClock) stands still.
    bool recv(int wall_ms = 10000) {
        return settle([&] {
            srv.step(1);
            u8 buf[2048];
            net::Address from;
            while (size_t n = sock.recv_from(from, buf, sizeof buf)) {
                if (from != sa) continue; // late mail for an earlier test's socket on this port
                keep.assign(buf, buf + n);
                body = net::Reader(keep);
                if (net::rv_parse(keep, type, body)) return true;
            }
            return false;
        }, wall_ms);
    }
    void send(net::Rv req, const std::function<void(net::Writer&)>& fill) {
        net::Writer w = net::rv_request(req, cookie, version);
        fill(w);
        net::rv_pad(w);
        sent = w.data.size();
        sock.send_to(sa, w.data);
    }
    // A request with the cookie handshake: the first reply that is not a Challenge.
    bool ask(net::Rv req, const std::function<void(net::Writer&)>& fill) {
        for (int round = 0; round < 2; ++round) {
            send(req, fill);
            if (!recv()) return false;
            if (type != net::Rv::Challenge) return true;
            body.u8_();
            cookie = net::get_u64(body);
        }
        return false;
    }
    bool ask_for(net::Rv req, net::Rv want, const std::function<void(net::Writer&)>& fill) {
        return ask(req, fill) && type == want;
    }
    u8 error_code() { return type == net::Rv::Error ? body.u8_() : 0; }
    // Registers a session with `token`: its code ("" on failure).
    std::string reg(u64 token) {
        if (!ask_for(net::Rv::Register, net::Rv::Registered, [&](net::Writer& w) {
                net::put_u64(w, token);
                net::put_endpoints(w, {});
            }))
            return "";
        return body.str();
    }
    bool lookup(const std::string& code) {
        return ask(net::Rv::Lookup, [&](net::Writer& w) {
            w.str(code);
            w.u16_(net::kProtocolVersion);
            net::put_endpoints(w, {});
        });
    }
};

void fill_bind(net::Writer& w, u64 key, const std::string& code, u64 token, u8 a, u8 b) {
    net::put_u64(w, key);
    w.str(code);
    net::put_u64(w, token);
    w.u8_(a), w.u8_(b);
}

} // namespace

TEST(net_code_helpers) {
    std::string c = net::make_code(0x123456789ABCDEFull);
    CHECK(net::valid_code(c) && c.size() == 8);
    CHECK(net::normalize_code("ab-c 2de") == "ABC2DE");
    CHECK(net::normalize_code("abcd-2345") == "ABCD2345" && net::valid_code("ABCD2345"));
    CHECK(net::format_code("ABCD2345") == "ABCD-2345" && net::format_code("abc") == "abc");
    CHECK(!net::valid_code("ABCD0EFG") && !net::valid_code("ABCDEFG") && !net::valid_code("ABCIDEFG") &&
          !net::valid_code("ABC234")); // the old 6-character codes were too easy to guess
    // SipHash-2-4 reference vectors (key 00..0f; message 00..0e, and empty).
    u8 key[16], msg[15];
    for (int i = 0; i < 16; ++i) key[i] = u8(i);
    for (int i = 0; i < 15; ++i) msg[i] = u8(i);
    CHECK(net::siphash24(key, ByteSpan(msg, 15)) == 0xa129ca6149be45e5ull);
    CHECK(net::siphash24(key, ByteSpan{}) == 0x726fdb47dd0e0e31ull);
    CHECK(net::pair_key(42, 1, 2) == net::pair_key(42, 2, 1) && net::pair_key(42, 1, 2) != net::pair_key(43, 1, 2));
}

TEST(net_relay_code_join_direct) {
    // Host and players behind no NAT (loopback): joined by code, every pair punches through.
    RvParty p;
    if (!p.start()) SKIP("no UDP sockets here");
    std::printf("  session code %s\n", p.host.code().c_str());
    // Everyone in the session knows its code (the Discord status can show it).
    CHECK(p.host.session_code() == p.host.code() && p.c1.session_code() == p.host.code() &&
          p.c2.session_code() == p.host.code());
    CHECK(p.c1.link(0).direct && p.c2.link(0).direct);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.c1.link(2).direct && p.c2.link(1).direct; }));
    CHECK(p.srv.stats().relayed_datagrams == 0);
}

TEST(net_relay_fallback_through_server) {
    // One player cannot punch at all (symmetric NAT): its link to the host and to the other
    // player go through the relay server; states still flow both ways.
    RvParty p;
    if (!p.start(true)) SKIP("no UDP sockets here");
    CHECK(p.c1.link(0).relay && !p.c1.link(0).direct);
    CHECK(p.c2.link(0).direct);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.c1.link(2).relay && p.c2.link(1).relay; }));
    for (u32 t = 1; t <= 10; ++t) {
        net::CarSnapshot s;
        s.tick = t;
        p.c1.send_state(s);
        s.tick = t + 100;
        p.c2.send_state(s);
        p.srv.step(0);
        for (net::Session* x : p.all()) x->poll();
    }
    CHECK(pump_rv(p.srv, p.all(), [&] {
        return p.c2.remote(1) && p.c2.remote(1)->snap.tick == 10 && p.c1.remote(2) && p.c1.remote(2)->snap.tick == 110 &&
               p.host.remote(1) && p.host.remote(1)->snap.tick == 10;
    }));
    net::RelayServer::Stats st = p.srv.stats();
    std::printf("  relay: %llu datagrams, %llu bytes, %zu channels\n", (unsigned long long)st.relayed_datagrams,
                (unsigned long long)st.relayed_bytes, st.channels);
    CHECK(st.relayed_datagrams > 0 && st.channels >= 2); // c1-host, c1-c2 (+ c2's unused join channel until it expires)
    // The lobby still works over the relay.
    p.c1.set_ready(true);
    p.c2.set_ready(true);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.all_ready(); }));
}

TEST(net_relay_channel_let_go_when_player_leaves) {
    // A player who came in through the relay and stayed past the host's two-minute hold on its join, then left: the host
    // and the other player let go of its relay channels. (The host kept re-binding a departed player's channel once a
    // second, refused each time, one more for every player who left, until its keepalives met the relay's rate limit.)
    RvParty p;
    if (!p.start(true)) SKIP("no UDP sockets here");
    CHECK(p.c1.link(0).relay);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.c1.link(2).relay && p.c2.link(1).relay; }));
    CHECK(p.host.relay_channels() >= 1 && p.c2.relay_channels() >= 1);
    // Stay below the 8 s peer timeout. Hold the clock still at each step until every player
    // has heard from both others, even if a receive thread is slow or a bind is still in flight.
    const auto all = p.all();
    for (u32 tick = 1; tick <= 26; ++tick) {
        FakeClock::advance(5000); // 130 s in all, past the join hold
        net::CarSnapshot s;
        s.tick = tick;
        bool delivered = settle([&] {
            p.srv.step(0);
            for (net::Session* x : all) {
                x->send_state(s);
                x->poll();
            }
            for (net::Session* x : all)
                for (u8 id = 0; id < 3; ++id)
                    if (id != x->my_id() && (!x->remote(id) || x->remote(id)->snap.tick != tick)) return false;
            return true;
        });
        CHECK(delivered);
        if (!delivered) return;
    }
    CHECK(p.host.players().size() == 3);
    CHECK(p.host.relay_channels() >= 1 && p.c2.relay_channels() >= 1);
    p.c1.close();
    CHECK(pump_rv(p.srv, {&p.host, &p.c2}, [&] { return p.host.players().size() == 2 && p.c2.players().size() == 2; }));
    CHECK(pump_rv(p.srv, {&p.host, &p.c2}, [&] { return p.host.relay_channels() == 0 && p.c2.relay_channels() == 0; }));
}

TEST(net_relay_unknown_code) {
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    net::Session c;
    std::string err;
    CHECK(!c.join_code("127.0.0.1:" + std::to_string(srv.port()), "abc", "x", "y", 0, &err)); // malformed
    CHECK(c.join_code("127.0.0.1:" + std::to_string(srv.port()), "ABCD-2345", "x", "y", 0, &err));
    std::vector<net::Event> ev;
    CHECK(pump_rv(srv, {&c}, [&] {
        for (auto& e : drain(c)) ev.push_back(e);
        return has(ev, net::Event::Kind::Rejected);
    }));
    CHECK(!c.active());
}

TEST(net_relay_server_rejects_abuse) {
    FakeClock clock;
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.max_sessions_per_ip = 2;
    srv.set_limits(lim);
    if (!srv.open(0)) SKIP("no UDP sockets here");
    // Two sessions from one address are fine, the third is refused (a different source port
    // each: the per-address limit counts the IP).
    std::string code;
    for (u64 tok = 1; tok <= 3; ++tok) {
        RvProbe p(srv);
        std::string c = p.reg(tok * 1000);
        if (tok < 3) {
            CHECK(net::valid_code(c));
            if (tok == 1) code = c;
        } else {
            CHECK(c.empty() && p.error_code() == u8(net::RvError::Busy));
        }
    }
    CHECK(srv.stats().sessions == 2);
    RvProbe p(srv);
    // Binding a player pair with the wrong session token is denied.
    CHECK(p.ask(net::Rv::Bind, [&](net::Writer& w) { fill_bind(w, net::pair_key(999, 1, 2), code, 999, 1, 2); }));
    CHECK(p.error_code() == u8(net::RvError::Denied));
    // So are player ids beyond a race's, even with the token (a session cannot fill the channel table).
    CHECK(p.ask(net::Rv::Bind, [&](net::Writer& w) { fill_bind(w, net::pair_key(1000, 1, 200), code, 1000, 1, 200); }));
    CHECK(p.error_code() == u8(net::RvError::Denied));
    // Errors never echo what the request said.
    CHECK(p.lookup("ZZZZ-ZZZZ") && p.error_code() == u8(net::RvError::NotFound));
    CHECK(p.body.str().find("ZZZZ") == std::string::npos);
    // Relay datagrams for unknown channels, or that are not game traffic, are dropped silently.
    net::Writer junk;
    junk.bytes(ByteSpan(reinterpret_cast<const u8*>(net::kRelayMagic), 4));
    net::put_u64(junk, 12345);
    junk.bytes(ByteSpan(reinterpret_cast<const u8*>("HTTP/1.1 200"), 12));
    u64 dropped = srv.stats().dropped;
    p.sock.send_to(p.sa, junk.data);
    CHECK(settle([&] {
        srv.step(1);
        return srv.stats().dropped != dropped;
    }));
    CHECK(srv.stats().dropped == dropped + 1);
    // Unknown datagrams get no answer at all (no reflection / amplification).
    p.sock.send_to(p.sa, ByteSpan(reinterpret_cast<const u8*>("hello"), 5));
    CHECK(!p.recv(50));
}

TEST(net_relay_cookie_challenge) {
    // Without a valid cookie a request only gets a Challenge, never larger than the request.
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    RvProbe p(srv);
    auto reg = [](net::Writer& w) {
        net::put_u64(w, 5);
        net::put_endpoints(w, {});
    };
    p.send(net::Rv::Register, reg);
    CHECK(p.recv() && p.type == net::Rv::Challenge);
    CHECK(p.keep.size() <= p.sent && p.sent == net::kMinRequest);
    CHECK(p.body.u8_() == u8(net::Rv::Register));
    u64 cookie = net::get_u64(p.body);
    CHECK(cookie == srv.cookie_for(p.addr(), net::now_ms()));
    CHECK(srv.stats().sessions == 0 && srv.stats().challenges == 1);
    // A request shorter than kMinRequest (unpadded) gets nothing at all.
    net::Writer w = net::rv_request(net::Rv::Register, cookie);
    reg(w);
    p.sock.send_to(p.sa, w.data);
    CHECK(!p.recv(50));
    // The cookie of another address does not work from here.
    RvProbe other(srv);
    p.cookie = srv.cookie_for(other.addr(), net::now_ms());
    p.send(net::Rv::Register, reg);
    CHECK(p.recv() && p.type == net::Rv::Challenge && srv.stats().sessions == 0);
    // With the right one it registers.
    CHECK(net::valid_code(p.reg(5)) && srv.stats().sessions == 1);
}

TEST(net_relay_spoofed_bind_ignored) {
    // An attacker who learnt a join nonce binds one end of its relay channel from a spoofed
    // victim address, the other end itself, and pushes traffic: the victim must get nothing
    // but a Challenge per spoofed request (no larger than it).
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    RvProbe host(srv), attacker(srv), victim(srv);
    std::string code = host.reg(77);
    CHECK(attacker.lookup(code) && attacker.type == net::Rv::HostInfo);
    u64 nonce = net::get_u64(attacker.body);
    CHECK(host.recv() && host.type == net::Rv::Incoming);
    // The spoofed bind, from the victim's address without the victim's cookie (the attacker
    // never sees it): with the attacker's own cookie, then with none.
    for (u64 c : {attacker.cookie, u64(0)}) {
        net::Writer w = net::rv_request(net::Rv::Bind, c);
        fill_bind(w, nonce, code, 0, 0, 0);
        net::rv_pad(w);
        srv.receive(victim.addr(), w.data, net::now_ms());
        CHECK(victim.recv() && victim.type == net::Rv::Challenge && victim.keep.size() <= w.data.size());
    }
    CHECK(srv.stats().channels == 0);
    // The attacker binds its own end (that works: it knows the nonce) and pushes data.
    CHECK(attacker.ask_for(net::Rv::Bind, net::Rv::Bound, [&](net::Writer& w) { fill_bind(w, nonce, code, 0, 0, 0); }));
    net::Writer d;
    d.bytes(ByteSpan(reinterpret_cast<const u8*>(net::kRelayMagic), 4));
    net::put_u64(d, nonce);
    d.bytes(ByteSpan(reinterpret_cast<const u8*>("GT3N"), 4));
    d.data.resize(400, 0);
    u64 dropped = srv.stats().dropped;
    for (int i = 0; i < 20; ++i) attacker.sock.send_to(attacker.sa, d.data);
    CHECK(settle([&] { // the server has seen every one (and dropped it: the victim's end is not bound)
        srv.step(1);
        return srv.stats().dropped >= dropped + 20;
    }));
    u8 buf[2048];
    net::Address from;
    bool forwarded = false;
    while (victim.sock.recv_from(from, buf, sizeof buf)) forwarded = forwarded || from == victim.sa;
    CHECK(!forwarded);
    CHECK(srv.stats().relayed_datagrams == 0);
}

TEST(net_relay_rate_limits) {
    FakeClock clock;
    net::RelayServer::Limits lim;
    lim.ip_msgs_per_s = 1, lim.ip_msgs_burst = 6;
    lim.ip_misses_burst = 3;
    {
        // Control datagrams per source IP: a burst, then about one a second.
        net::RelayServer srv;
        srv.set_limits(lim);
        if (!srv.open(0)) SKIP("no UDP sockets here");
        RvProbe p(srv);
        for (int i = 0; i < 20; ++i)
            p.send(net::Rv::Register, [](net::Writer& w) {
                net::put_u64(w, 9);
                net::put_endpoints(w, {});
            });
        // The server's clock stands still: exactly the burst is answered, the rest refused.
        int replies = 0;
        while (replies < 6 && p.recv()) ++replies;
        CHECK(settle([&] {
            srv.step(1);
            return srv.stats().challenges + srv.stats().limited >= 20;
        }));
        while (p.recv(50)) ++replies;
        CHECK(replies == 6);
        CHECK(srv.stats().limited == 14);
    }
    // Guessing codes: a few misses per IP, then every lookup is refused for a while (before
    // the lookup, so a refusal does not tell whether a code exists).
    lim.ip_msgs_per_s = 100, lim.ip_msgs_burst = 100;
    net::RelayServer srv;
    srv.set_limits(lim);
    CHECK(srv.open(0));
    RvProbe host(srv), guesser(srv);
    std::string code = host.reg(31);
    std::vector<u8> errors;
    for (int i = 0; i < 4; ++i) {
        CHECK(guesser.lookup(net::make_code(u64(i) * 7919)));
        errors.push_back(guesser.error_code());
    }
    CHECK(errors[0] == u8(net::RvError::NotFound) && errors[2] == u8(net::RvError::NotFound));
    CHECK(errors[3] == u8(net::RvError::Busy));
    CHECK(guesser.lookup(code) && guesser.error_code() == u8(net::RvError::Busy)); // even the right one
    RvProbe other(srv); // the same IP (loopback): the budget is the address's, not the socket's
    CHECK(other.lookup(code) && other.error_code() == u8(net::RvError::Busy));
}

TEST(net_relay_pending_join_caps) {
    FakeClock clock;
    // Joins waiting to bind are capped per session and in total; a session's Incoming
    // notifications are rate limited (a known code cannot be used to flood its host).
    net::RelayServer::Limits lim;
    lim.max_pending = 4, lim.max_pending_per_session = 3;
    {
        net::RelayServer srv;
        srv.set_limits(lim);
        if (!srv.open(0)) SKIP("no UDP sockets here");
        RvProbe ha(srv), hb(srv), c(srv);
        std::string a = ha.reg(1), b = hb.reg(2);
        CHECK(!a.empty() && !b.empty());
        for (int i = 0; i < 3; ++i) CHECK(c.lookup(a) && c.type == net::Rv::HostInfo);
        CHECK(c.lookup(a) && c.error_code() == u8(net::RvError::Busy)); // the session's cap
        CHECK(c.lookup(b) && c.type == net::Rv::HostInfo);
        CHECK(c.lookup(b) && c.error_code() == u8(net::RvError::Busy)); // the global cap
        CHECK(srv.stats().pending == 4);
        int incoming = 0;
        while (incoming < 3 && ha.recv()) incoming += ha.type == net::Rv::Incoming;
        while (ha.recv(50)) incoming += ha.type == net::Rv::Incoming; // and no more
        CHECK(incoming == 3);
    }
    lim = {};
    lim.joins_burst = 2, lim.joins_per_s = 0.01;
    net::RelayServer srv;
    srv.set_limits(lim);
    CHECK(srv.open(0));
    RvProbe h(srv), j(srv);
    std::string code = h.reg(3);
    for (int i = 0; i < 2; ++i) CHECK(j.lookup(code) && j.type == net::Rv::HostInfo);
    CHECK(j.lookup(code) && j.error_code() == u8(net::RvError::Busy));
}

TEST(net_relay_old_protocol_rejected) {
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    RvProbe p(srv);
    // A version 1 game's Register (no cookie, no padding): an Error in version 1's header,
    // which that game shows, no larger than the request.
    net::Writer old = net::rv_begin(net::Rv::Register, 1);
    net::put_u64(old, 1234);
    net::put_endpoints(old, {"10.0.0.20:47630"});
    p.sock.send_to(p.sa, old.data);
    bool got = settle([&] {
        srv.step(1);
        u8 buf[256];
        net::Address from;
        size_t n = p.sock.recv_from(from, buf, sizeof buf);
        if (n && from != p.sa) return false; // late mail for an earlier test's socket on this port
        if (n) {
            CHECK(n <= old.data.size() && net::rv_version(ByteSpan(buf, n)) == 1);
            net::Reader r(ByteSpan(buf, n));
            r.bytes(6);
            CHECK(r.u8_() == u8(net::Rv::Error) && r.u8_() == u8(net::RvError::Version));
            CHECK(r.str().find("update") != std::string::npos);
        }
        return n != 0;
    });
    CHECK(got && srv.stats().sessions == 0);

    // The game against an older server: a clear error instead of silence.
    net::UdpSocket fake;
    if (!fake.open(0)) SKIP("no UDP sockets here");
    std::string server = "127.0.0.1:" + std::to_string(fake.local_port());
    for (bool hosting : {true, false}) {
        net::Session s;
        CHECK(hosting ? s.host_via(server, "H", "a", 0) : s.join_code(server, "ABCD2345", "J", "b", 0));
        std::vector<net::Event> ev;
        CHECK(pump({&s}, [&] {
            u8 buf[256];
            net::Address from;
            if (fake.recv_from(from, buf, sizeof buf)) { // answers as a version 1 server does
                net::Writer e = net::rv_begin(net::Rv::Error, 1);
                e.u8_(u8(net::RvError::Version));
                e.str("this relay speaks protocol 1");
                fake.send_to(from, e.data);
            }
            for (auto& e : drain(s)) ev.push_back(e);
            return has(ev, net::Event::Kind::Disconnected);
        }));
        for (const net::Event& e : ev)
            if (e.kind == net::Event::Kind::Disconnected) CHECK(e.text.find("relay server is out of date") != std::string::npos);
        CHECK(!s.active());
    }
}

// --- cars ----------------------------------------------------------------------------

TEST(net_online_car_roundtrip) {
    game::OnlineCar g;
    g.kind = game::OnlineCar::Kind::Garage;
    g.car = "r34_gtr_v_99";
    g.name = "SKYLINE GT-R V-spec";
    g.paint = 3;
    for (size_t i = 0; i < g.parts.size(); ++i) g.parts[i] = 0x1234567800000000ull + i;
    g.settings.gears = {-3000, 3500, 2200, 1500, 1100, 900, -999, -999};
    g.settings.final_drive = 3900;
    g.settings.spring = {85, 72};
    g.settings.lsd = {10, 12, 20, 25, 5, 8};
    g.settings.tcs = 4;
    g.engine_wear_m = 12000.5f;
    g.oil_m = -250000;
    g.wheel = "wheel_rays_ce28";
    Bytes b = game::encode_online_car(g);
    std::printf("  garage car descriptor: %zu bytes\n", b.size());
    CHECK(b.size() < game::kMaxOnlineCarBytes);
    std::optional<game::OnlineCar> d = game::decode_online_car(b);
    CHECK(d && game::encode_online_car(*d) == b);
    CHECK(d && d->kind == game::OnlineCar::Kind::Garage && d->parts[26] == g.parts[26] && d->settings.gears[6] == -999 &&
          d->settings.lsd[3] == 25 && d->engine_wear_m == 12000.5f && d->wheel == g.wheel && d->paint == 3);

    game::OnlineCar m;
    m.kind = game::OnlineCar::Kind::Mod;
    m.car = "tesla_model_y_perf_26";
    m.package = std::string(64, 'a');
    m.package_size = 1234567;
    std::optional<game::OnlineCar> md = game::decode_online_car(game::encode_online_car(m));
    CHECK(md && md->package == m.package && md->package_size == 1234567);
    game::OnlineCar a;
    a.kind = game::OnlineCar::Kind::Arcade;
    a.car = "nsx_s_zero_97";
    a.arcade = "nsx_s_zero_97_290";
    std::optional<game::OnlineCar> ad = game::decode_online_car(game::encode_online_car(a));
    CHECK(ad && ad->kind == game::OnlineCar::Kind::Arcade && ad->car == a.car && ad->arcade == a.arcade);
    a.arcade.clear(); // an arcade car without its label
    CHECK(!game::decode_online_car(game::encode_online_car(a)));
    // Malformed: truncated, bad hash, unknown kind, empty label.
    CHECK(!game::decode_online_car(ByteSpan(b.data(), b.size() - 5)));
    m.package = "zz";
    CHECK(!game::decode_online_car(game::encode_online_car(m)));
    Bytes k = game::encode_online_car(g);
    k[1] = 9;
    CHECK(!game::decode_online_car(k));
    game::OnlineCar e;
    CHECK(!game::decode_online_car(game::encode_online_car(e)));
}

TEST(net_car_info_reaches_everyone) {
    FakeClock clock;
    net::Session host, c1, c2;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    std::string addr = "127.0.0.1:" + std::to_string(host.port());
    const std::string course(64, 'a'), wheel(64, 'b');
    const gb::Source one{12, 34}, two{56, 78};
    host.set_package_sources({{course, one}});
    host.set_car_info(Bytes{1, 2, 3});
    c1.join(addr, "One", "b", 0);
    c1.set_package_sources({{wheel, two}});
    c1.set_car_info(Bytes{4, 5}); // before the Welcome: sent once joined
    bool swapped = pump({&host, &c1}, [&] { return host.car_info(1) && c1.car_info(0); });
    CHECK(swapped);
    if (!swapped) return;
    CHECK(*host.car_info(1) == (Bytes{4, 5}) && *c1.car_info(0) == (Bytes{1, 2, 3}));
    CHECK(host.package_source(1, wheel) == two && c1.package_source(0, course) == one);
    // A later player gets everyone's.
    c2.join(addr, "Two", "c", 0);
    CHECK(pump({&host, &c1, &c2}, [&] { return c2.car_info(0) && c2.car_info(1) && c1.car_info(2) == nullptr; }));
    CHECK(c2.package_source(0, course) == one && c2.package_source(1, wheel) == two);
    c2.set_car_info(Bytes{9});
    CHECK(pump({&host, &c1, &c2}, [&] { return c1.car_info(2) && *c1.car_info(2) == Bytes{9}; }));
    // Changes replace the old one.
    c1.set_package_sources({{course, two}});
    c1.set_car_info(Bytes{7, 7});
    CHECK(pump({&host, &c1, &c2}, [&] { return c2.car_info(1) && *c2.car_info(1) == (Bytes{7, 7}); }));
    CHECK(!c2.package_source(1, wheel) && c2.package_source(1, course) == two && c2.package_source(0, course) == one);
    host.set_package_sources({});
    CHECK(pump({&host, &c1, &c2}, [&] { return !c2.package_source(0, course) && !c1.package_source(0, course); }));
}

TEST(net_car_info_carries_wheels) {
    FakeClock clock;
    net::Session host, owner, late;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    const std::string addr = "127.0.0.1:" + std::to_string(host.port());
    game::OnlineCar car;
    car.kind = game::OnlineCar::Kind::Garage;
    car.car = "r34_gtr_v_99";
    car.digest.emplace();
    car.wheel = "mesh_racer";
    car.wheels = {{car.wheel, std::string(64, 'a'), 123456}};
    CHECK(owner.join(addr, "One", car.car, 0));
    const Bytes fitted = game::encode_online_car(car);
    owner.set_car_info(fitted); // before Welcome
    CHECK(pump({&host, &owner}, [&] { return host.car_info(1) && *host.car_info(1) == fitted; }));
    CHECK(late.join(addr, "Two", "c", 0));
    CHECK(pump({&host, &owner, &late}, [&] { return late.car_info(1) && *late.car_info(1) == fitted; }));
    // A single replacement removes the old wheel offer, for both the host and the other guest.
    car.wheel = "wheel_rays_ce28";
    car.wheels.clear();
    const Bytes disc = game::encode_online_car(car);
    owner.set_car_info(disc);
    CHECK(pump({&host, &owner, &late}, [&] {
        return host.car_info(1) && late.car_info(1) && *host.car_info(1) == disc && *late.car_info(1) == disc;
    }));
    const auto d = game::decode_online_car(disc);
    CHECK(d && d->wheel == car.wheel && d->wheels.empty());
}

TEST(net_online_car_wheel_wire) {
    game::OnlineCar car;
    car.kind = game::OnlineCar::Kind::Garage;
    car.car = "r34_gtr_v_99";
    car.wheel = "mesh_racer";
    car.wheels = {{car.wheel, std::string(64, 'b'), 123456}};
    Bytes b = game::encode_online_car(car);
    CHECK(!game::decode_online_car(ByteSpan(b.data(), b.size() - 2)));
    b[0] = 1; // protocol 7's car descriptor
    CHECK(!game::decode_online_car(b));
    for (auto bad : {+[](game::OnlineCar& x) { x.wheel = "../x"; }, +[](game::OnlineCar& x) { x.wheels[0].hash = "zz"; },
                     +[](game::OnlineCar& x) { x.wheels[0].label = "../rim"; }, +[](game::OnlineCar& x) { x.wheels[0].size = 0; },
                     +[](game::OnlineCar& x) { x.wheels[0].size = net::kMaxPackage + 1; }}) {
        game::OnlineCar x = car;
        bad(x);
        CHECK(!game::decode_online_car(game::encode_online_car(x)));
    }
    car.digest.emplace();
    car.digest->fill(0x33);
    auto roundtrip = [](const game::OnlineCar& c) {
        const Bytes wire = game::encode_online_car(c);
        CHECK(wire.size() <= game::kMaxOnlineCarBytes);
        auto d = game::decode_online_car(wire);
        CHECK(d && d->wheel == c.wheel && d->wheels == c.wheels);
        CHECK(d && d->digest == c.digest && d->donor == c.donor && d->package == c.package && d->livery == c.livery);
        CHECK(d && game::encode_online_car(*d) == wire);
    };
    roundtrip(car); // garage car on a mod wheel
    car.car = "my_skyline";
    car.package = std::string(64, 'c');
    car.package_size = 87654;
    car.donor = "r34_gtr_v_99";
    roundtrip(car); // garage mod car, independent car and wheel packages
    car.wheel.clear(); // distinct rims in the car definition
    car.wheels.push_back({"rear", std::string(64, 'e'), 321});
    roundtrip(car);
    for (auto bad : {+[](game::OnlineCar& x) { x.wheels[1].label = x.wheels[0].label; },
                     +[](game::OnlineCar& x) { x.wheels[1].hash = x.wheels[0].hash; },
                     +[](game::OnlineCar& x) { x.wheels[1].size = 0; },
                     +[](game::OnlineCar& x) { x.wheels.push_back({"third", std::string(64, 'f'), 42}); }}) {
        auto x = car;
        bad(x);
        CHECK(!game::decode_online_car(game::encode_online_car(x)));
    }
    car.kind = game::OnlineCar::Kind::Mod;
    car.livery = std::string(64, 'd');
    car.livery_size = 93000;
    car.tune.emplace();
    roundtrip(car); // a mod car's own wheel with lobby tuning and a livery
    car.package_size = car.wheels[0].size = car.livery_size = net::kMaxPackage;
    roundtrip(car);
    for (auto size : {&game::OnlineCar::package_size, &game::OnlineCar::livery_size}) {
        game::OnlineCar x = car;
        ++(x.*size);
        CHECK(!game::decode_online_car(game::encode_online_car(x)));
    }
    game::OnlineCar local = car;
    local.package.clear(), local.package_size = 0;
    roundtrip(local); // a stand-in car can still advertise the wheel independently
    local.wheels[1].label = "../rim";
    CHECK(!game::decode_online_car(game::encode_online_car(local)));
    car.kind = game::OnlineCar::Kind::Arcade;
    car.arcade = car.car;
    car.tune.reset();
    car.tires = 11;
    roundtrip(car); // same mod car selected from an arcade class
}

TEST(net_car_info_both_rims) {
    FakeClock clock;
    net::Session host, owner, guest;
    if (!three(host, owner, guest)) SKIP("no UDP sockets here");
    const Bytes front(1024, 7), rear(2048, 9);
    const auto a = sha256_hex(front), b = sha256_hex(rear);
    owner.offer_package(a, front);
    owner.offer_package(b, rear);
    game::OnlineCar car;
    car.car = "coupe";
    car.wheels = {{"front", a, u32(front.size())}, {"rear", b, u32(rear.size())}};
    owner.set_car_info(game::encode_online_car(car));
    CHECK(pump({&host, &owner, &guest}, [&] { return guest.car_info(1) != nullptr; }));
    if (!guest.car_info(1)) return;
    const auto received = game::decode_online_car(*guest.car_info(1));
    CHECK(received && received->wheels == car.wheels);
    if (!received) return;
    for (const auto& wheel : received->wheels) guest.request_package(wheel.hash, 1, wheel.size);
    host.request_package(a, 1, u32(front.size()));
    CHECK(pump({&host, &owner, &guest}, [&] {
        return guest.download(a) && guest.download(a)->done && guest.download(b) && guest.download(b)->done;
    }));
    host.request_package(b, 1, u32(rear.size()));
    for (auto* s : {&guest, &host}) {
        const auto f = s->take_package(a), r = s->take_package(b);
        CHECK(f && r && *f == front && *r == rear);
    }
}

TEST(net_garage_car_spec_disc) {
    // A garage car rebuilt from its descriptor on "another machine" is GT Mode's own spec.
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    const data::Car* car = db.car("r34_gtr_v_99");
    if (!car) SKIP("no R34 on this disc");
    game::GarageCar g;
    g.car = car->label;
    g.parts = car->parts;
    g.settings = sim::stock_settings(db, g.car, g.parts);
    g.settings.spring = {g.settings.spring[0] + 10, g.settings.spring[1] + 5};
    g.settings.ride_height = {g.settings.ride_height[0] - 5, g.settings.ride_height[1] - 5};
    g.cond.engine_wear_m = -250000; // still running in: below full power
    std::optional<sim::CarSpec> direct = sim::build_car_spec(db, g.car, g.parts, g.settings);
    CHECK(direct.has_value());
    float f = game::GtMode::engine_factor(g.cond);
    CHECK(f < 1.0f);
    for (float& t : direct->engine.curve_torque) t *= f;
    std::optional<game::OnlineCar> sent = game::decode_online_car(game::encode_online_car(game::online_car_from_garage(db, g)));
    CHECK(sent.has_value());
    // Disc rims travel as labels alone. All must still fit the inline wheel field.
    for (const std::string& rim : disc->volume().list_dir("wheel/")) {
        auto fitted = *sent;
        fitted.wheel = rim;
        const auto back = game::decode_online_car(game::encode_online_car(fitted));
        CHECK(back && back->wheel == rim && back->wheels.empty());
    }
    std::optional<sim::CarSpec> rebuilt = game::online_car_spec(db, *sent);
    CHECK(rebuilt.has_value());
    CHECK(rebuilt->mass == direct->mass && rebuilt->engine.curve_torque == direct->engine.curve_torque);
    CHECK(rebuilt->axle[0].ride_height == direct->axle[0].ride_height && rebuilt->axle[0].ride_height > 0);
    std::printf("  garage R34: %.0f kg, peak torque x%.3f (engine condition)\n", rebuilt->mass, f);
}

// --- mod car packages ------------------------------------------------------------------

TEST(net_sha256_vectors) {
    auto hex = [](const std::string& s) { return sha256_hex(ByteSpan(reinterpret_cast<const u8*>(s.data()), s.size())); };
    CHECK(hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    Bytes million(1000000, u8('a'));
    CHECK(sha256_hex(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    // Streaming in odd pieces gives the same digest.
    Sha256 st;
    for (size_t i = 0; i < million.size(); i += 777) st.update(ByteSpan(million.data() + i, std::min<size_t>(777, million.size() - i)));
    std::array<u8, 32> a = st.finish(), b = sha256(million);
    CHECK(a == b);
}

namespace {

game::ModPackage sample_package() {
    game::ModPackage p;
    p.label = "test_ev_26";
    std::string ini = "[car]\nlabel = test_ev_26\n";
    p.files.push_back({"cars/test_ev_26.ini", Bytes(ini.begin(), ini.end())});
    p.files.push_back({"images/thumb.png", Bytes(100, 7)});
    return p;
}

} // namespace

TEST(net_mod_package_structure) {
    CHECK(game::safe_package_path("cars/my_car.ini") && game::safe_package_path("models/body-2.glb"));
    for (const char* bad : {"", "/etc/passwd", "../x.png", "a/../b.png", "a//b.png", ".hidden.png", "a/.b/c.png",
                            "C:\\x.png", "a\\b.png", "a/b/c/d.png", "sp ace.png", "x\n.png"})
        CHECK(!game::safe_package_path(bad));
    game::ModPackage p = sample_package();
    Bytes blob = game::serialize_mod_package(p);
    std::string err;
    std::optional<game::ModPackage> q = game::parse_mod_package(blob, &err);
    CHECK(q && q->label == p.label && q->files.size() == 2 && q->files[0].path == "cars/test_ev_26.ini");
    // The same car in any file order hashes the same.
    game::ModPackage r = p;
    std::swap(r.files[0], r.files[1]);
    CHECK(sha256_hex(game::serialize_mod_package(r)) == sha256_hex(blob));
    auto rejects = [&](game::ModPackage m, const char* why) {
        std::string e;
        bool ok = game::parse_mod_package(game::serialize_mod_package(m), &e).has_value();
        if (ok) std::printf("  accepted but should not: %s\n", why);
        CHECK(!ok);
    };
    { game::ModPackage m = p; m.files[1].path = "../evil.png"; rejects(m, "path escape"); }
    { game::ModPackage m = p; m.files[1].path = "files/menu/title.img"; rejects(m, "game file override"); }
    { game::ModPackage m = p; m.files[1].path = "run.sh"; rejects(m, "other file type"); }
    { game::ModPackage m = p; m.files.push_back(m.files[1]); rejects(m, "duplicate"); }
    { game::ModPackage m = p; m.files[1].path = "IMAGES/THUMB.PNG"; m.files.push_back(p.files[1]); rejects(m, "duplicate by case"); }
    { game::ModPackage m = p; m.files[0].path = "cars/other_car.ini"; rejects(m, "definition for another label"); }
    { game::ModPackage m = p; m.files.erase(m.files.begin()); rejects(m, "no definition"); }
    { game::ModPackage m = p; m.files[1].data.assign((4u << 20) + 1, 0); rejects(m, "oversized png"); }
    { game::ModPackage m = p; for (size_t i = 0; i < game::kMaxPackageFiles; ++i) m.files.push_back({"images/x" + std::to_string(i) + ".png", Bytes(4, 0)}); rejects(m, "too many files"); }
    Bytes trailing = blob;
    trailing.push_back(0);
    CHECK(!game::parse_mod_package(trailing));
    CHECK(!game::parse_mod_package(ByteSpan(blob.data(), blob.size() - 10)));
    Bytes notpkg = blob;
    notpkg[0] = 'X';
    CHECK(!game::parse_mod_package(notpkg));
}

TEST(net_package_large_models_and_liveries) {
    // Structure only. Large bodies and rims are still subject to the model
    // and texture checks, and a livery still has to decode as pictures.
    constexpr u32 size = net::kMaxRelayPackage + 1;
    for (bool wheel : {false, true}) {
        game::ModPackage p;
        p.label = "large";
        p.files.push_back({wheel ? "wheels/large.ini" : "cars/large.ini", Bytes{1}});
        p.files.push_back({"model.glb", Bytes(size, 2)});
        const auto n = p.serialized_size();
        const Bytes blob = wheel ? game::serialize_wheel_package(std::move(p)) : game::serialize_mod_package(std::move(p));
        CHECK(blob.size() == n);
        const auto parsed = wheel ? game::parse_wheel_package(blob) : game::parse_mod_package(blob);
        CHECK(parsed && parsed->files.size() == 2 && parsed->files[1].data.size() == size);
    }
    game::LiveryPackage livery;
    livery.files.push_back({"livery.ini", Bytes{1}});
    livery.files.push_back({"p-0123456789abcdef.png", Bytes(size, 3)});
    const Bytes blob = game::serialize_livery_package(livery);
    livery.files.clear();
    const auto parsed = game::parse_livery_package(blob);
    CHECK(parsed && parsed->files.size() == 2 && parsed->files[1].data.size() == size);
}

TEST(net_required_course) {
    FakeClock clock;
    net::Session host, a, b;
    if (!three(host, a, b)) SKIP("no UDP sockets here");
    const std::vector<net::Session*> all{&host, &a, &b};
    a.set_ready(true), b.set_ready(true);
    CHECK(pump(all, [&] { return host.all_ready(); }));
    net::Settings st;
    st.course = "wet_ring";
    st.allow_mods = false; // the car rule is independent
    const Bytes blob(40000, 7);
    const std::string hash = sha256_hex(blob);
    st.course_mod = net::CourseMod{hash, u32(blob.size()), "Wet Ring"};
    host.offer_package(hash, blob);
    host.set_settings(st);
    host.load(); // a previously ready player cannot start on the old course
    CHECK(!host.all_ready() && !host.course_ready() && host.in_lobby());
    CHECK(pump(all, [&] { return a.settings().course_mod == st.course_mod && b.settings().course_mod == st.course_mod; }));
    CHECK(!a.course_ready() && !b.course_ready() && !a.settings().allow_mods);
    a.confirm_course(hash); // already installed
    a.set_ready(true);
    b.set_ready(true);
    b.request_package(hash, 0);
    CHECK(pump(all, [&] { return b.download(hash) && b.download(hash)->done && host.player(1)->ready; }));
    const auto got = b.take_package(hash);
    CHECK(got && *got == blob);
    CHECK(!host.player(2)->ready && !host.course_ready()); // arrival alone does not mean installed
    b.confirm_course(std::string(64, 'b'));
    CHECK(!b.course_ready());
    b.confirm_course(hash);
    b.set_ready(true);
    CHECK(pump(all, [&] { return host.all_ready(); }));
    st.laps = 5;
    host.set_settings(st);
    CHECK(pump(all, [&] { return b.settings().laps == 5; }));
    CHECK(host.all_ready() && a.course_ready() && b.course_ready());
    // The same label with another package needs fresh confirmations. Stale replies do not count.
    st.course_mod->hash = std::string(64, 'a');
    host.set_settings(st);
    CHECK(pump(all, [&] { return a.settings().course_mod == st.course_mod && b.settings().course_mod == st.course_mod; }));
    a.confirm_course(hash);
    CHECK(!a.course_ready() && !host.course_ready());
    a.confirm_course(st.course_mod->hash), b.confirm_course(st.course_mod->hash);
    a.set_ready(true), b.set_ready(true);
    CHECK(pump(all, [&] { return host.all_ready(); }));
    host.load();
    CHECK(pump(all, [&] { return !a.in_lobby() && !b.in_lobby(); }));
    CHECK(a.course() == st.course && b.course() == st.course);
}

TEST(net_required_course_change_during_download) {
    FakeClock clock;
    net::Session host, guest;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    const Bytes blob(180000, 13);
    const auto hash = sha256_hex(blob);
    net::Settings mod;
    mod.course = "wet_ring";
    mod.course_mod = net::CourseMod{hash, u32(blob.size()), "Wet Ring"};
    host.offer_package(hash, blob);
    host.set_settings(mod);
    CHECK(guest.join("127.0.0.1:" + std::to_string(host.port()), "Guest", "b", 0));
    const auto selected = [&] { return guest.joined() && guest.settings().course_mod == mod.course_mod; };
    CHECK(pump({&host, &guest}, selected));
    guest.request_package(hash, 0);
    CHECK(pump({&host, &guest}, [&] {
        auto* d = guest.download(hash);
        return d && d->received && !d->done;
    }));
    net::Settings disc;
    disc.course = "trialmt";
    host.set_settings(disc);
    CHECK(pump({&host, &guest}, [&] { return guest.course() == disc.course; }));
    CHECK(!guest.download(hash) && guest.course_ready() && host.course_ready());

    // Selecting the same mod again starts at zero and requires fresh consent and confirmation.
    host.offer_package(hash, blob);
    host.set_settings(mod);
    CHECK(pump({&host, &guest}, selected));
    CHECK(!guest.download(hash) && !guest.course_ready() && !host.course_ready());
    guest.request_package(hash, 0);
    CHECK(pump({&host, &guest}, [&] { return guest.download(hash) && guest.download(hash)->done; }));
    const auto got = guest.take_package(hash);
    CHECK(got && *got == blob && !host.course_ready());
}

TEST(net_required_course_install) {
    auto* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    FakeClock clock;
    net::Session host, guest;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    const auto root = test::temp_dir("net_course"), mod = root / "host/mine", mods = root / "guest";
    std::filesystem::create_directories(mod / "courses");
    const std::string ini = "[course]\nname = Rain Cup\nbase = trialmt\npicture = art.png\n[conditions]\nroad = wet\n";
    CHECK(write_host_file((mod / "courses/rain_cup.ini").generic_string(), Bytes(ini.begin(), ini.end())));
    std::vector<u32> rgba(160 * 120);
    for (size_t i = 0; i < rgba.size(); ++i) rgba[i] = 0xFF000000u | (u32(i) * 99431u);
    CHECK(write_host_file((mod / "art.png").generic_string(), encode_png(160, 120, rgba)));
    Vfs src(&disc->volume()), dst(&disc->volume());
    src.scan_mods((root / "host").generic_string(), nullptr);
    using Kind = game::CourseLibrary::Kind;
    const auto& format = game::gt3_course_format();
    const game::CourseLibrary host_lib{src, format, {}, [](const std::string&) { return Kind::Mod; }, {}};
    int rescans = 0, installs = 0;
    game::CourseLibrary guest_lib{dst, format, mods.generic_string(), [&](const std::string& label) {
        return course_file_path(dst, label).empty() ? Kind::Missing : Kind::Mod;
    }, [&] { ++rescans; dst.scan_mods(mods.generic_string(), nullptr); }};
    net::Settings st;
    st.course = "rain_cup";
    CHECK(game::offer_course(host, st, host_lib).empty());
    CHECK(st.course_mod && st.course_mod->size > 16384);
    if (!st.course_mod) return;
    host.set_settings(st);
    const auto& hash = st.course_mod->hash;
    guest_lib.installed = [&](const std::string& id) {
        CHECK(id == hash && rescans == 1);
        ++installs;
    };
    const auto join = [&] {
        CHECK(guest.join("127.0.0.1:" + std::to_string(host.port()), "Guest", "b", 0));
        CHECK(pump({&host, &guest}, [&] { return guest.joined() && guest.settings().course_mod == st.course_mod; }));
    };
    join();
    game::CourseDownload download;
    CHECK(download.update(guest, guest_lib).empty() && download.prompting() && !guest.download(hash));
    download.accept(guest);
    CHECK(pump({&host, &guest}, [&] { return guest.download(hash) && guest.download(hash)->done; }));
    CHECK(!host.course_ready() && !std::filesystem::exists(mods));
    CHECK(download.update(guest, guest_lib).empty() && !download.prompting() && guest.course_ready());
    CHECK(pump({&host, &guest}, [&] { return host.course_ready(); }));
    CHECK(installs == 1 && rescans == 1 && dst.read("courses/US/rain_cup") == src.read("courses/US/rain_cup"));
    guest.close();
    CHECK(pump({&host}, [&] { return host.players().size() == 1; }));
    join();
    CHECK(download.update(guest, guest_lib).empty() && !download.prompting() && guest.course_ready());
    CHECK(rescans == 1 && !guest.download(hash));
    CHECK(pump({&host, &guest}, [&] { return host.course_ready(); }));

    // An existing but disabled download is still the player's folder. Leave it intact.
    guest.close();
    CHECK(pump({&host}, [&] { return host.players().size() == 1; }));
    const auto folder = mods / ("dl-" + hash.substr(0, 12));
    const auto marker = (folder / "keep.txt").generic_string();
    CHECK(write_host_file(marker, Bytes{1, 2, 3}));
    guest_lib.kind = [](const std::string&) { return Kind::Missing; };
    join();
    CHECK(download.update(guest, guest_lib).empty() && download.prompting());
    download.accept(guest);
    CHECK(pump({&host, &guest}, [&] { return guest.download(hash) && guest.download(hash)->done; }));
    CHECK(!download.update(guest, guest_lib).empty());
    CHECK(!guest.course_ready() && !host.course_ready() && rescans == 1 && installs == 1);
    CHECK(read_host_file(marker) == (Bytes{1, 2, 3}));
}

TEST(net_required_course_late_guest) {
    FakeClock clock;
    net::Session host, guest;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    const std::string addr = "127.0.0.1:" + std::to_string(host.port());
    net::Settings st;
    st.course = "wet_ring";
    st.course_mod = net::CourseMod{std::string(64, 'c'), 500, "Wet Ring"};
    st.cpu.resize(net::kMaxCpuCars);
    st.favorites_only = true;
    host.set_settings(st);
    guest.set_caps(0); // protocol 8 requires courses independently of optional rules
    CHECK(guest.join(addr, "Guest", "b", 0));
    CHECK(pump({&host, &guest}, [&] { return guest.joined() && guest.settings().course_mod == st.course_mod; }));
    CHECK(guest.settings().cpu.size() == st.cpu.size() && guest.settings().favorites_only);
    CHECK(!guest.course_ready() && !host.course_ready());
    host.load();
    CHECK(host.in_lobby());
    guest.confirm_course(st.course_mod->hash);
    CHECK(pump({&host, &guest}, [&] { return host.course_ready(); }));
    guest.close();
    CHECK(pump({&host}, [&] { return host.players().size() == 1; }));
    CHECK(guest.join(addr, "Guest", "b", 0));
    CHECK(pump({&host, &guest}, [&] { return guest.joined() && guest.settings().course_mod == st.course_mod; }));
    CHECK(!guest.course_ready() && !host.course_ready());
    st.course = "trialmt";
    st.course_mod.reset();
    host.set_settings(st);
    CHECK(pump({&host, &guest}, [&] { return guest.course() == "trialmt"; }));
    CHECK(guest.course_ready() && !guest.settings().course_mod && host.course_ready());
}

TEST(net_package_mixed_links) {
    // Both guests use the same code. One needs the relay and one reaches the host directly.
    RvParty p;
    if (!p.start(true)) SKIP("no UDP sockets here");
    CHECK(p.host.package_limit(1) == 32u << 20 && p.host.package_limit(2) == 128u << 20);
    CHECK(p.c1.package_limit(0) == net::kMaxRelayPackage && p.c2.package_limit(0) == net::kMaxPackage);
    CHECK(p.c1.package_limit(2) == net::kMaxRelayPackage && p.c2.package_limit(1) == net::kMaxRelayPackage);
    const u32 size = net::kMaxRelayPackage + 1;
    Bytes blob(size, 77);
    const std::string hash = sha256_hex(blob);
    p.host.offer_package(hash, std::move(blob));
    net::Settings settings;
    settings.course = "big_track";
    settings.course_mod = net::CourseMod{hash, size, "Big Track"};
    p.host.set_settings(settings);
    CHECK(pump_rv(p.srv, p.all(), [&] {
        return p.c1.settings().course_mod == settings.course_mod && p.c2.settings().course_mod == settings.course_mod;
    }));
    Vfs empty(nullptr);
    game::CourseLibrary missing{empty, game::gt3_course_format(), {}, [](const std::string&) {
        return game::CourseLibrary::Kind::Missing;
    }, {}};
    game::CourseDownload relayed, direct;
    CHECK(relayed.update(p.c1, missing).find("32 MiB") != std::string::npos);
    CHECK(!relayed.prompting() && !p.c1.download(hash));
    CHECK(direct.update(p.c2, missing).empty() && direct.prompting());
    // Even a request without a declared size cannot start an oversized relay transfer.
    p.c1.request_package(hash, 0);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.c1.download(hash)->failed; }));
    CHECK(!p.c1.download(hash)->received);
    // Nor can a direct guest fetch a large file through a relayed owner's upload.
    const std::string other(64, 'b');
    p.c1.offer_package(other, Bytes(size, 5));
    p.c2.request_package(other, 1);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.c2.download(other)->failed; }));
    CHECK(!p.c2.download(other)->received && !p.host.download(other));

    // The direct guest can receive the same course in full in this lobby.
    direct.accept(p.c2);
    CHECK(settle([&] {
        p.srv.step(0);
        for (auto* s : p.all()) s->poll();
        FakeClock::advance(1);
        const auto* d = p.c2.download(hash);
        return d && (d->done || d->failed);
    }, 30000));
    auto got = p.c2.take_package(hash);
    CHECK(got && got->size() == size && got->front() == 77 && got->back() == 77);
    CHECK(!p.host.course_ready());
}

TEST(net_package_host_accepts_during_forwarding) {
    FakeClock clock;
    net::Session host, owner, guest;
    if (!three(host, owner, guest)) SKIP("no UDP sockets here");
    const Bytes blob(150000, 42);
    const auto hash = sha256_hex(blob);
    owner.offer_package(hash, blob);
    guest.request_package(hash, 1, u32(blob.size()));
    CHECK(pump({&host, &owner, &guest}, [&] {
        const auto* d = host.download(hash);
        return d && d->received && !d->done;
    }));
    host.request_package(hash, 1, u32(blob.size()));
    CHECK(pump({&host, &owner, &guest}, [&] { return guest.download(hash)->done; }));
    const auto local = host.take_package(hash), remote = guest.take_package(hash);
    CHECK(local && remote && *local == blob && *remote == blob);
    // Reusing the cache needs neither a transfer nor another copy of the bytes.
    host.request_package(hash, 1, u32(blob.size()));
    CHECK(local && host.take_package(hash) == local);
}

TEST(net_package_transfer) {
    // A client's package reaches another client through the host (which keeps a copy), and a
    // package that does not match its advertised hash is refused.
    FakeClock clock;
    net::Session host, c1, c2;
    if (!three(host, c1, c2)) SKIP("no UDP sockets here");
    Bytes blob(150000);
    for (size_t i = 0; i < blob.size(); ++i) blob[i] = u8(i * 31 + (i >> 7));
    std::string hash = sha256_hex(blob);
    c1.offer_package(hash, blob);
    c2.request_package(hash, 1);
    std::vector<net::Event> ev;
    CHECK(pump({&host, &c1, &c2}, [&] {
        for (auto& e : drain(c2)) ev.push_back(e);
        return has(ev, net::Event::Kind::PackageDone) || has(ev, net::Event::Kind::PackageFailed);
    }));
    CHECK(has(ev, net::Event::Kind::PackageDone));
    const auto got = c2.take_package(hash);
    CHECK(got && *got == blob);
    // The host accepts after forwarding. The cached bytes reach its installer
    // even if the original owner has left.
    CHECK(!host.download(hash));
    c1.close();
    drain(host);
    host.request_package(hash, 1, u32(blob.size()));
    CHECK(has(drain(host), net::Event::Kind::PackageDone));
    const auto cached = host.take_package(hash);
    CHECK(cached && *cached == blob && !host.download(hash));
    // A forged package (the bytes do not hash to the advertised value).
    net::Session h2, a, b;
    if (!three(h2, a, b)) SKIP("no UDP sockets here");
    std::string fake = std::string(64, 'a');
    a.offer_package(fake, Bytes(5000, 1));
    b.request_package(fake, 1);
    std::vector<net::Event> ev2;
    CHECK(pump({&h2, &a, &b}, [&] {
        for (auto& e : drain(b)) ev2.push_back(e);
        return has(ev2, net::Event::Kind::PackageDone) || has(ev2, net::Event::Kind::PackageFailed);
    }));
    CHECK(has(ev2, net::Event::Kind::PackageFailed) && !has(ev2, net::Event::Kind::PackageDone));
    CHECK(!b.take_package(fake));
}

namespace {

// A one-triangle binary glTF with a "paint" material.
Bytes tiny_glb(u32 texture_dim = 0) {
    std::vector<float> pos = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    std::vector<u16> idx = {0, 1, 2, 0};
    Bytes bin(pos.size() * 4 + idx.size() * 2);
    std::memcpy(bin.data(), pos.data(), pos.size() * 4);
    std::memcpy(bin.data() + pos.size() * 4, idx.data(), idx.size() * 2);
    std::string img;
    Bytes png;
    if (texture_dim) {
        png = encode_png(texture_dim, texture_dim, std::vector<u32>(size_t(texture_dim) * texture_dim, 0xFF0000FFu));
        bin.insert(bin.end(), png.begin(), png.end());
        while (bin.size() % 4) bin.push_back(0);
        img = R"(,"images":[{"bufferView":2,"mimeType":"image/png"}],"textures":[{"source":0}])";
    }
    std::string views = R"([{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6})";
    if (texture_dim) views += R"(,{"buffer":0,"byteOffset":44,"byteLength":)" + std::to_string(png.size()) + "}";
    views += "]";
    std::string mat = texture_dim ? R"({"name":"paint","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})" : R"({"name":"paint"})";
    std::string json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":)" + std::to_string(bin.size()) +
                       R"(}],"bufferViews":)" + views +
                       R"(,"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
                       R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],)"
                       R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
                       R"("materials":[)" + mat + "]" + img + R"(,"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
    while (json.size() % 4) json += ' ';
    Bytes glb;
    auto u32le = [&](u32 v) { for (int i = 0; i < 4; ++i) glb.push_back(u8(v >> (8 * i))); };
    glb.insert(glb.end(), {'g', 'l', 'T', 'F'});
    u32le(2);
    u32le(u32(12 + 8 + json.size() + 8 + bin.size()));
    u32le(u32(json.size()));
    u32le(0x4E4F534A);
    glb.insert(glb.end(), json.begin(), json.end());
    u32le(u32(bin.size()));
    u32le(0x004E4942);
    glb.insert(glb.end(), bin.begin(), bin.end());
    return glb;
}

game::ModPackage ev_package(const std::string& extra = "") {
    game::ModPackage p;
    p.label = "online_test_ev";
    std::string ini = "[car]\nlabel = online_test_ev\nname = Online Test EV\nmaker = Testco\ndonor = r34_gtr_v_99\n"
                      "[body]\nweight_kg = 1900\n[powertrain]\ntype = electric\npower_kw = 300\ntorque_nm = 500\nmax_rpm = 16000\n"
                      "[model]\nfile = models/body.glb\n[dealer]\nthumb = images/thumb.png\n" + extra;
    p.files.push_back({"cars/online_test_ev.ini", Bytes(ini.begin(), ini.end())});
    p.files.push_back({"models/body.glb", tiny_glb()});
    p.files.push_back({"images/thumb.png", encode_png(51, 27, std::vector<u32>(51 * 27, 0xFF00FF00u))});
    return p;
}

} // namespace

TEST(net_mod_package_validation_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    std::string err;
    game::ModPackage good = ev_package();
    bool ok = game::validate_mod_package(good, db, "online_test_ev", &err);
    if (!ok) std::printf("  good package refused: %s\n", err.c_str());
    CHECK(ok);
    auto refuses = [&](const game::ModPackage& p, const char* label, const char* why) {
        std::string e;
        bool v = game::validate_mod_package(p, db, label, &e);
        std::printf("  %-28s -> %s\n", why, v ? "ACCEPTED" : e.c_str());
        CHECK(!v);
    };
    refuses(good, "other_label", "advertised as another car");
    refuses(ev_package("[body]\nweight_kg = 50\n"), "online_test_ev", "implausible weight");
    refuses(ev_package("[powertrain]\npower_kw = 90000\n"), "online_test_ev", "implausible power");
    { game::ModPackage p = good; p.files.pop_back(); refuses(p, "online_test_ev", "referenced file missing"); }
    { game::ModPackage p = good; p.files.push_back({"images/extra.png", p.files[2].data}); refuses(p, "online_test_ev", "unreferenced extra file"); }
    { game::ModPackage p = good; p.files[2].data = encode_png(4096, 8, std::vector<u32>(4096 * 8, 0)); refuses(p, "online_test_ev", "oversized picture"); }
    { game::ModPackage p = good; p.files[1].data = Bytes(64, 0x41); refuses(p, "online_test_ev", "corrupt body"); }
    { game::ModPackage p = good; p.files[1].data = tiny_glb(4096); refuses(p, "online_test_ev", "oversized body texture"); }
    {
        game::ModPackage p = good;
        std::string ini(p.files[0].data.begin(), p.files[0].data.end());
        ini.replace(ini.find("r34_gtr_v_99"), 12, "no_such_car_");
        p.files[0].data.assign(ini.begin(), ini.end());
        refuses(p, "online_test_ev", "donor not on this disc");
    }
    // A menu model and a race model (issue 412): both bodies go, and a key that no scene draws
    // (`file`, overridden by both) names no file.
    {
        game::ModPackage p = ev_package("[model]\nrace = models/race.glb\n");
        p.files.push_back({"models/race.glb", tiny_glb()});
        ok = game::validate_mod_package(p, db, "online_test_ev", &err);
        if (!ok) std::printf("  file + race package refused: %s\n", err.c_str());
        CHECK(ok);
        p.files.pop_back();
        refuses(p, "online_test_ev", "race body missing");
        p = ev_package("[model]\nmenu = models/menu.glb\nrace = models/race.glb\n");
        p.files[1].path = "models/menu.glb";
        p.files.push_back({"models/race.glb", tiny_glb()});
        ok = game::validate_mod_package(p, db, "online_test_ev", &err);
        if (!ok) std::printf("  menu + race package refused: %s\n", err.c_str());
        CHECK(ok);
        p.files.push_back({"models/body.glb", tiny_glb()});
        refuses(p, "online_test_ev", "body no scene draws");
    }
    // A tire picture ([model] tire) goes with the car, as a PNG like the dealer's pictures.
    {
        game::ModPackage p = ev_package("[model]\ntire = models/tire.png\n");
        p.files.push_back({"models/tire.png", encode_png(64, 32, std::vector<u32>(64 * 32, 0xFF00FFFFu))});
        ok = game::validate_mod_package(p, db, "online_test_ev", &err);
        if (!ok) std::printf("  tire package refused: %s\n", err.c_str());
        CHECK(ok);
        p.files.pop_back();
        refuses(p, "online_test_ev", "tire picture missing");
        p = ev_package("[model]\ntire = models/tire.glb\n");
        p.files.push_back({"models/tire.glb", tiny_glb()});
        refuses(p, "online_test_ev", "tire picture not a PNG");
    }
    // Install: the files land in mods/dl-<hash>/ and nowhere else.
    std::string dir = test::temp_path("mods").string();
    std::string hash = sha256_hex(game::serialize_mod_package(good));
    std::optional<std::string> where = game::install_mod_package(good, hash, dir, "Online Test EV", "Matt", &err);
    CHECK(where.has_value());
    if (where) {
        CHECK(read_host_file(*where + "/cars/online_test_ev.ini").has_value());
        CHECK(read_host_file(*where + "/models/body.glb").has_value());
        // The body as our own encoding: it loads the same.
        if (std::optional<Bytes> body = read_host_file(*where + "/models/body.glb")) {
            CHECK(good.files[1].path == "models/body.glb");
            const scene::Model sent = load_glb(good.files[1].data), kept = load_glb(*body);
            CHECK(sent.meshes.size() == kept.meshes.size() && sent.textures.size() == kept.textures.size());
            for (size_t i = 0; i < sent.textures.size() && i < kept.textures.size(); ++i) CHECK(sent.textures[i].rgba == kept.textures[i].rgba);
        }
        std::optional<Bytes> mi = read_host_file(*where + "/mod.ini");
        CHECK(mi && std::string(mi->begin(), mi->end()).find("priority = -100") != std::string::npos);
    }
    std::filesystem::remove_all(dir);
}

TEST(net_mod_packages_of_installed_mods) {
    // Every mod car in GT3R_MODS_DIR (e.g. the user's mods folder) must build into a package
    // that validation accepts: validation exists to stop hostile files, never real cars.
    Disc* disc = test::test_disc();
    const char* mods = std::getenv("GT3R_MODS_DIR");
    if (!disc || !mods) SKIP("needs GT3R_DISC and GT3R_MODS_DIR");
    Vfs vfs(&disc->volume());
    vfs.scan_mods(mods, nullptr);
    data::CarDatabase db;
    CHECK(db.load(vfs));
    int n = 0;
    for (const data::ModCar& m : db.mod_cars()) {
        std::string err;
        std::optional<Bytes> blob = game::build_mod_package(db, vfs, m.label, &err);
        std::optional<game::ModPackage> p = blob ? game::parse_mod_package(*blob, &err) : std::nullopt;
        bool ok = p && game::validate_mod_package(*p, db, m.label, &err);
        std::printf("  %-32s %8zu bytes  %s\n", m.label.c_str(), blob ? blob->size() : 0, ok ? "ok" : err.c_str());
        CHECK(ok);
        ++n;
    }
    CHECK(n > 0);
}

// --- contact messages ------------------------------------------------------------------

TEST(net_contact_routing) {
    // c1 hit c2 (direct link), c1 hit the host, and with the direct link blocked c2's message
    // reaches c1 through the host. A client cannot pretend to be someone else.
    for (bool blocked : {false, true}) {
        FakeClock clock;
        net::Session host, c1, c2;
        if (blocked) block_peer_link(c1, c2);
        if (!three(host, c1, c2)) SKIP("no UDP sockets here");
        if (!blocked) CHECK(pump({&host, &c1, &c2}, [&] { return c1.link(2).direct && c2.link(1).direct; }));
        else check_host_fallback(host, c1, c2);
        net::Event::Hit h{120, 10, -5, 2500, -800};
        c1.send_contact(2, h);
        c1.send_contact(0, h);
        net::Event::Hit h2{130, 1, 2, -100, 50};
        c2.send_contact(1, h2);
        std::vector<net::Event> e2, eh, e1;
        CHECK(pump({&host, &c1, &c2}, [&] {
            for (auto& e : drain(c2)) e2.push_back(e);
            for (auto& e : drain(host)) eh.push_back(e);
            for (auto& e : drain(c1)) e1.push_back(e);
            return has(e2, net::Event::Kind::Contact) && has(eh, net::Event::Kind::Contact) && has(e1, net::Event::Kind::Contact);
        }));
        for (const net::Event& e : e2)
            if (e.kind == net::Event::Kind::Contact)
                CHECK(e.player == 1 && e.contact.tick == 120 && e.contact.jx == 2500 && e.contact.jz == -800 && e.contact.point_z == -5);
        for (const net::Event& e : eh)
            if (e.kind == net::Event::Kind::Contact) CHECK(e.player == 1);
        for (const net::Event& e : e1)
            if (e.kind == net::Event::Kind::Contact) CHECK(e.player == 2 && e.contact.jx == -100);
    }
}

// --- lobby car rules -------------------------------------------------------------------

TEST(net_car_rules_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    game::OnlineCar r34 = game::online_car_from_db(db, "r34_gtr_v_99", 0);
    std::optional<sim::CarSpec> spec = game::online_car_spec(db, r34);
    CHECK(spec.has_value());
    float ps = game::spec_power_ps(*spec);
    std::printf("  R34 V-spec: %.0f PS\n", ps);
    CHECK(ps > 250 && ps < 400);
    std::string why;
    game::CarFacts f = game::online_car_facts(db, nullptr, r34);
    CHECK(f.known && f.built && std::fabs(f.power_ps - ps) < 0.01f);
    CHECK(f.drive == 3 && f.turbo && f.category == 0); // 4WD, turbo, a production car
    game::CarRules r;
    CHECK(game::car_meets_rules(r34, f, r, &why));
    r.stock_only = true, r.max_ps = 500;
    CHECK(game::car_meets_rules(r34, f, r, &why)); // a disc car is stock
    r = {};
    r.max_ps = 200;
    CHECK(!game::car_meets_rules(r34, f, r, &why));
    std::printf("  200 PS limit: %s\n", why.c_str());
    r = {};
    r.drive = 2; // FR only
    CHECK(!game::car_meets_rules(r34, f, r, &why));
    std::printf("  FR only: %s\n", why.c_str());
    r.drive = 3; // 4WD
    CHECK(game::car_meets_rules(r34, f, r, &why));
    r = {};
    r.aspiration = 1; // NA only
    CHECK(!game::car_meets_rules(r34, f, r, &why));
    r.aspiration = 2;
    CHECK(game::car_meets_rules(r34, f, r, &why));
    r = {};
    r.category = 2; // race and rally cars only
    CHECK(!game::car_meets_rules(r34, f, r, &why));
    r.category = 1;
    CHECK(game::car_meets_rules(r34, f, r, &why));
    // A disc car is in no class list: classed as GT3 classes a garage car, by kg / PS on a
    // road course (the R34 V-spec: 1560 kg / 336 PS = 4.6, Class A), a rally car on dirt.
    std::printf("  R34 V-spec: %.2f kg/PS, %s\n", double(f.kg_per_ps), game::car_class_text(f, false).c_str());
    CHECK(f.arcade_class == 0 && f.weight_class == 3 && game::car_class(f, false) == 3 && game::car_class(f, true) == 5);
    r = {};
    r.car_class = 3;
    CHECK(game::car_meets_rules(r34, f, r, &why));
    r.car_class = 4;
    CHECK(!game::car_meets_rules(r34, f, r, &why));
    std::printf("  Class S only: %s\n", why.c_str());
    r.dirt_course = true; // on dirt: a rally car, and not refused there
    CHECK(!game::car_meets_rules(r34, f, r, &why));
    r.car_class = 5;
    CHECK(game::car_meets_rules(r34, f, r, &why));
    r.car_class = 0;
    CHECK(game::car_meets_rules(r34, f, r, &why));
    // A garage car counts as tuned by GT3's own test (GtMode::tuned): its parts, not its settings.
    game::OnlineCar garage = r34;
    garage.kind = game::OnlineCar::Kind::Garage;
    garage.parts = db.car("r34_gtr_v_99")->parts;
    garage.settings = sim::stock_settings(db, "r34_gtr_v_99", garage.parts);
    r = {};
    r.stock_only = true;
    CHECK(game::car_meets_rules(garage, game::online_car_facts(db, nullptr, garage), r, &why));
    // Settings off the stock ones: still a stock car (the setup check judges their range on its own).
    garage.settings.tcs = 0, garage.settings.downforce_front += 5;
    CHECK(!game::online_car_facts(db, nullptr, garage).tuned);
    garage.settings = sim::stock_settings(db, "r34_gtr_v_99", garage.parts);
    auto muffler = game::find_part(db, "r34_gtr_v_99", 37); // sports muffler
    CHECK(muffler.has_value());
    if (muffler) garage.parts[size_t(game::part_slot(int(data::TableId::Muffler)))] = muffler->id;
    CHECK(!game::car_meets_rules(garage, game::online_car_facts(db, nullptr, garage), r, &why));
    // A factory tuner car as it comes is tuned too.
    if (const data::Car* spoon = db.car("spoon_s2000_00")) {
        game::OnlineCar tuner = garage;
        tuner.car = spoon->label, tuner.parts = spoon->parts;
        tuner.settings = sim::stock_settings(db, spoon->label, spoon->parts);
        CHECK(!game::car_meets_rules(tuner, game::online_car_facts(db, nullptr, tuner), r, &why));
    }
    // A mod car this machine lacks passes what needs the car; mods off refuses it.
    game::OnlineCar mod;
    mod.kind = game::OnlineCar::Kind::Mod;
    mod.car = "not_on_this_disc";
    r = {};
    r.max_ps = 200, r.drive = 2, r.car_class = 1;
    CHECK(game::car_meets_rules(mod, game::online_car_facts(db, nullptr, mod), r, &why));
    r.allow_mods = false;
    CHECK(!game::car_meets_rules(mod, game::online_car_facts(db, nullptr, mod), r, &why));
}

TEST(net_car_rules_arcade_classes) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    game::GtData gd;
    const Volume& vol = disc->volume();
    CHECK(gd.load([&](const std::string& p) -> std::optional<Bytes> {
        if (p == Vfs::kProgramFile) return vol.read_program();
        const Volume::Entry* e = vol.find(p);
        if (!e) return std::nullopt;
        return vol.read(*e);
    }));
    // Every car of the road and rally class lists is an arcade car on its base car. (`same` of `listed`: the road classes'
    // cars in the class their weight gives, checked below.)
    int total = 0, same = 0, listed = 0;
    for (int cls = 1; cls <= game::kArcadeClasses; ++cls) {
        auto it = gd.arcade_classes.find(game::arcade_class_tag(cls));
        CHECK(it != gd.arcade_classes.end());
        if (it == gd.arcade_classes.end()) continue;
        for (const game::GtData::ArcadeCar& a : it->second) {
            game::OnlineCar oc = game::online_car_from_arcade(db, a.label, 0);
            if (oc.car.empty()) continue; // region-hidden labels (the Vauxhalls on NTSC-U)
            ++total;
            CHECK(oc.kind == game::OnlineCar::Kind::Arcade && db.car(oc.car));
            CHECK(game::arcade_class_of(gd, oc.arcade) == cls);
            game::CarFacts f = game::online_car_facts(db, &gd, oc);
            CHECK(f.built && f.arcade_class == cls);
            if (cls < game::kArcadeClasses) ++listed, same += f.weight_class == cls;
        }
    }
    std::printf("  %d arcade class cars\n", total);
    CHECK(total >= 60);
    // The GT-One of Class S: its arcade racing tyres ("_k", arc_racing) grip more than its stock ones.
    game::OnlineCar gt1 = game::online_car_from_arcade(db, "arm_gt_one_race_99", 0);
    CHECK(gt1.kind == game::OnlineCar::Kind::Arcade && gt1.car == "gt_one_race_99");
    std::optional<sim::CarSpec> arc = game::online_car_spec(db, gt1, nullptr, "trialmt");
    CHECK(arc.has_value());
    const race::ExactCarSource src = race::exact_online_source(db, gt1, "trialmt");
    CHECK(src.tire_stage == 10); // (its stage-10 tyres, "_k": arc_racing)
    std::printf("  GT-One: %s, tyre stage %d\n", src.label.c_str(), src.tire_stage);
    game::CarFacts f = game::online_car_facts(db, &gd, gt1);
    CHECK(f.arcade_class == 4 && f.category != 0);
    std::string why;
    game::CarRules r;
    r.car_class = 4;
    CHECK(game::car_meets_rules(gt1, f, r, &why));
    r.car_class = 2;
    CHECK(!game::car_meets_rules(gt1, f, r, &why));
    std::printf("  Class B only: %s\n", why.c_str());
    // The class page's surface rule: road classes not on dirt, the rally class not on roads.
    r = {};
    r.dirt_course = true;
    CHECK(!game::car_meets_rules(gt1, f, r, &why));
    std::printf("  on dirt: %s\n", why.c_str());
    game::OnlineCar wrc = game::online_car_from_arcade(db, "impreza_wrc_99_304", 0);
    game::CarFacts fw = game::online_car_facts(db, &gd, wrc);
    CHECK(fw.arcade_class == 5);
    CHECK(game::car_meets_rules(wrc, fw, r, &why));
    r.dirt_course = false;
    CHECK(!game::car_meets_rules(wrc, fw, r, &why));
    // The stock car of an arcade car is in no list: it has its weight's class.
    game::OnlineCar stock_gt1 = game::online_car_from_db(db, "gt_one_race_99", 0);
    game::CarFacts fs = game::online_car_facts(db, &gd, stock_gt1);
    CHECK(fs.arcade_class == 0 && fs.weight_class == 4 && game::car_class(fs, false) == 4);
    // The weight rule against the road class lists: nearly every listed car is in the class
    // its weight per power gives (the misses sit near a boundary).
    std::printf("  road class cars in their weight's class: %d of %d\n", same, listed);
    CHECK(listed >= 50 && same >= listed - 6);
    // Every car of the disc but at most two has a class.
    int classed = 0;
    for (const data::Car& c : db.cars())
        classed += game::car_class(game::online_car_facts(db, &gd, game::online_car_from_db(db, c.label, 0)), false) > 0;
    std::printf("  cars with a class: %d of %zu\n", classed, db.cars().size());
    CHECK(classed + 2 >= int(db.cars().size()));
}

TEST(net_settings_carry_rules) {
    FakeClock clock;
    net::Session host, c1;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    c1.join("127.0.0.1:" + std::to_string(host.port()), "One", "b", 0);
    CHECK(pump({&host, &c1}, [&] { return c1.my_id() == 1; }));
    net::Settings st;
    st.course = "trialmt";
    st.stock_only = true;
    st.max_ps = 350;
    st.allow_mods = false;
    st.car_class = 2, st.category = 1, st.drive = 4, st.aspiration = 2;
    st.ghost_ping_ms = 0;
    st.tires = 0x0083;
    st.tire_wear = true;
    st.stock_settings = true;
    st.favorites_only = true;
    host.set_settings(st);
    CHECK(pump({&host, &c1}, [&] { return c1.settings().max_ps == 350; }));
    CHECK(c1.settings().tires == 0x0083 && c1.settings().tire_wear && c1.settings().stock_settings && c1.settings().favorites_only);
    CHECK(c1.settings().stock_only && !c1.settings().allow_mods && c1.settings().ghost_ping_ms == 0);
    CHECK(c1.settings().car_class == 2 && c1.settings().category == 1 && c1.settings().drive == 4 &&
          c1.settings().aspiration == 2);
}

TEST(net_hud_overlays_follow_the_host_for_one_round) {
    using net::HudPolicy;
    FakeClock clock;
    net::Session host, guest;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    net::Settings st;
    CHECK(st.hud_overlays == HudPolicy::Off);
    st.course = "trialmt";
    st.allow_mods = false;
    st.hud_overlays = HudPolicy::Player;
    host.set_settings(st);
    CHECK(guest.join("127.0.0.1:" + std::to_string(host.port()), "Guest", "b", 0));
    const std::vector<net::Session*> both{&host, &guest};
    CHECK(pump(both, [&] { return guest.joined() && guest.settings().hud_overlays == HudPolicy::Player; }));
    CHECK(!guest.settings().allow_mods);
    st.hud_overlays = HudPolicy::Full;
    guest.set_settings(st);
    CHECK(guest.settings().hud_overlays == HudPolicy::Player);
    for (auto policy : {HudPolicy::Player, HudPolicy::Full, HudPolicy::Off}) {
        st.allow_mods = policy != HudPolicy::Full;
        st.hud_overlays = policy;
        host.set_settings(st);
        CHECK(pump(both, [&] {
            return guest.settings().hud_overlays == policy && guest.settings().allow_mods == st.allow_mods;
        }));
        CHECK(guest.race_hud_policy() == HudPolicy::Off);
        host.load();
        CHECK(pump(both, [&] { return !guest.in_lobby(); }));
        CHECK(guest.race_hud_policy() == HudPolicy::Off);
        host.loaded();
        guest.loaded();
        CHECK(pump(both, [&] { return host.all_loaded(); }));
        host.go(1000);
        CHECK(pump(both, [&] { return has(drain(guest), net::Event::Kind::Go); }));
        CHECK(host.race_hud_policy() == policy && guest.race_hud_policy() == policy);
        // Late settings must not change the policy both peers loaded.
        st.hud_overlays = policy == HudPolicy::Full ? HudPolicy::Off : HudPolicy::Full;
        host.set_settings(st);
        CHECK(pump(both, [&] { return guest.settings().hud_overlays == st.hud_overlays; }));
        CHECK(host.race_hud_policy() == policy && guest.race_hud_policy() == policy);
        host.lobby();
        CHECK(pump(both, [&] { return guest.in_lobby(); }));
        CHECK(host.race_hud_policy() == HudPolicy::Off && guest.race_hud_policy() == HudPolicy::Off);
    }
    st.hud_overlays = HudPolicy(3);
    host.set_settings(st);
    CHECK(pump(both, [&] { return guest.settings().hud_overlays == HudPolicy::Off; }));
}

TEST(net_hello_caps) {
    // The host knows what each player's game supports (tire wear): a game from before it sends nothing.
    FakeClock clock;
    net::Session host, c1, c2;
    if (!host.host(0, "Host", "a", 0)) SKIP("no UDP sockets here");
    const std::string addr = "127.0.0.1:" + std::to_string(host.port());
    c1.join(addr, "One", "b", 0);
    c2.set_caps(0);
    c2.join(addr, "Two", "c", 0);
    CHECK(pump({&host, &c1, &c2}, [&] { return host.player(1) && host.player(2); }));
    CHECK(host.player(0) && (host.player(0)->caps & net::kCapTireWear));
    CHECK(host.player(1) && host.player(1)->caps == net::kCaps && (net::kCaps & net::kCapFavorites));
    CHECK(host.player(2) && host.player(2)->caps == 0);
}

// --- cheat warnings --------------------------------------------------------------------

namespace {
net::CarSnapshot snap_at(u32 tick, sim::Vec3 pos, sim::Vec3 vel, bool respawned = false) {
    net::CarSnapshot s;
    s.tick = tick;
    s.race_time = float(tick / 60.0);
    s.state.position = pos;
    s.state.velocity = vel;
    s.respawned = respawned;
    return s;
}
} // namespace

TEST(net_plausibility_flags) {
    const float top = 70; // m/s (252 km/h)
    // An honest straight at top speed: nothing.
    {
        race::Plausibility p;
        p.set_car(top);
        float x = 0;
        for (u32 t = 1; t < 600; ++t) {
            x += top / 60;
            CHECK(!p.on_state(snap_at(t, {x, 0, 0}, {top, 0, 0}), false));
        }
    }
    // 30 % over its top speed for a second: Speed, once.
    {
        race::Plausibility p;
        p.set_car(top);
        float x = 0;
        int flags = 0;
        for (u32 t = 1; t < 240; ++t) {
            float v = t > 60 ? top * 1.3f + 5 : top;
            x += v / 60;
            if (auto f = p.on_state(snap_at(t, {x, 0, 0}, {v, 0, 0}), false)) {
                CHECK(f->kind == net::FlagKind::Speed);
                ++flags;
            }
        }
        CHECK(flags == 1);
    }
    // A brief spike (a shove) does not count.
    {
        race::Plausibility p;
        p.set_car(top);
        float x = 0;
        for (u32 t = 1; t < 240; ++t) {
            float v = t > 60 && t < 75 ? top * 1.5f : top * 0.9f;
            x += v / 60;
            CHECK(!p.on_state(snap_at(t, {x, 0, 0}, {v, 0, 0}), false));
        }
    }
    // A 20 m jump: Teleport; the same jump announced as a respawn: nothing.
    for (bool resp : {false, true}) {
        race::Plausibility p;
        p.set_car(top);
        CHECK(!p.on_state(snap_at(10, {0, 0, 0}, {20, 0, 0}), false));
        auto f = p.on_state(snap_at(11, {20.33f + 20, 0, 0}, {20, 0, 0}, resp), false);
        if (resp) CHECK(!f);
        else CHECK(f && f->kind == net::FlagKind::Teleport && f->value > 15);
    }
    // Gaining 20 m/s in half a second (4 g): Accel; braking that hard: nothing.
    for (bool gain : {true, false}) {
        race::Plausibility p;
        p.set_car(top);
        float v = gain ? 10.0f : 50.0f, x = 0;
        bool flagged = false;
        for (u32 t = 1; t < 120; ++t) {
            if (t > 30 && t <= 60) v += (gain ? 40.0f : -40.0f) / 60;
            x += v / 60;
            if (auto f = p.on_state(snap_at(t, {x, 0, 0}, {v, 0, 0}), false)) flagged = flagged || f->kind == net::FlagKind::Accel;
        }
        CHECK(flagged == gain);
    }
    // Physics disagreeing by 8 m for 3 s: Motion; for half a second (a pile-up): nothing.
    {
        race::Plausibility p;
        int motion = 0;
        for (int i = 0; i < 30; ++i)
            if (p.on_prediction_error(i < 30 ? 8.0f : 0.0f, 1.0 / 60, false)) ++motion;
        CHECK(motion == 0);
        for (int i = 0; i < 200; ++i)
            if (auto f = p.on_prediction_error(8.0f, 1.0 / 60, false)) motion += f->kind == net::FlagKind::Motion;
        CHECK(motion == 1);
    }
    // Finish claimed 5 s before we saw it: FinishTime; 0.3 s (latency): nothing.
    {
        race::Plausibility p;
        CHECK(!p.on_finish(100.0, 100.3));
        race::Plausibility q;
        auto f = q.on_finish(95.0, 100.0);
        CHECK(f && f->kind == net::FlagKind::FinishTime);
    }
}

TEST(net_flags_and_kick) {
    FakeClock clock;
    net::Session host, c1, c2;
    if (!three(host, c1, c2)) SKIP("no UDP sockets here");
    c1.report_flag(2, net::FlagKind::Speed, 412);
    host.report_flag(2, net::FlagKind::Teleport, 30);
    CHECK(pump({&host, &c1, &c2}, [&] { return host.flags().size() == 2; }));
    if (host.flags().size() != 2) return;
    CHECK(host.flags()[0].suspect == 2 || host.flags()[1].suspect == 2);
    bool by_c1 = false;
    for (const auto& f : host.flags()) by_c1 = by_c1 || (f.reporter == 1 && f.kind == net::FlagKind::Speed && f.reporter_name == "One" && f.suspect_name == "Two");
    CHECK(by_c1);
    // The host still receives the duplicate, but adds no second line to its log.
    c1.report_flag(2, net::FlagKind::Speed, 415);
    CHECK(pump({&host, &c1, &c2}, [&] {
        for (const auto& e : drain(host))
            if (e.kind == net::Event::Kind::Flag && e.player == 2 && e.flag.reporter == 1 &&
                e.flag.kind == net::FlagKind::Speed && e.flag.value == 415) return true;
        return false;
    }));
    CHECK(host.flags().size() == 2);
    // The host removes Two: Two is told, everyone's roster drops it.
    host.kick(2);
    std::vector<net::Event> e2;
    CHECK(pump({&host, &c1, &c2}, [&] {
        for (auto& e : drain(c2)) e2.push_back(e);
        return has(e2, net::Event::Kind::Rejected) && c1.players().size() == 2;
    }));
    for (const net::Event& e : e2)
        if (e.kind == net::Event::Kind::Rejected) CHECK(e.text == "removed by the host");
    CHECK(!c2.active() && host.players().size() == 2);
}

TEST(net_relay_rebind_after_nonce_expiry) {
    // A join's relay channel outlives the join's nonce: its bound ends may refresh the binding
    // (the periodic re-bind used to be refused once the server forgot the nonce).
    FakeClock clock;
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.nonce_timeout_ms = 200;
    srv.set_limits(lim);
    if (!srv.open(0)) SKIP("no UDP sockets here");
    RvProbe hs(srv), cs(srv), other(srv);
    std::string code = hs.reg(777);
    CHECK(!code.empty());
    CHECK(cs.lookup(code) && cs.type == net::Rv::HostInfo);
    u64 nonce = net::get_u64(cs.body);
    CHECK(hs.recv() && hs.type == net::Rv::Incoming);
    auto bind = [&](RvProbe& p) {
        return p.ask_for(net::Rv::Bind, net::Rv::Bound, [&](net::Writer& w) { fill_bind(w, nonce, code, 0, 0, 0); });
    };
    CHECK(bind(hs) && bind(cs));
    FakeClock::advance(1500); // > 1 s: the nonce is expired
    srv.step(0);
    CHECK(srv.stats().pending == 0);
    CHECK(bind(hs)); // still allowed: it is one of the channel's ends
    CHECK(!bind(other)); // a stranger with the (now stale) nonce is not
}

TEST(net_relay_expired_session_restored) {
    // A host whose keepalives stopped for over a minute (its network dropped them) lost its session: players were told
    // "no session with that code" until the host made a new lobby. Its next keepalive brings the session back, same code.
    FakeClock clock;
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.session_timeout_ms = 1000;
    lim.restore_ms = 5000;
    srv.set_limits(lim);
    if (!srv.open(0)) SKIP("no UDP sockets here");
    RvProbe hs(srv), cs(srv), other(srv);
    std::string code = hs.reg(777), code2 = other.reg(888);
    CHECK(!code.empty() && !code2.empty());
    auto keepalive = [&](RvProbe& p, const std::string& c, u64 token) {
        p.send(net::Rv::Keepalive, [&](net::Writer& w) { w.str(c), net::put_u64(w, token); });
        p.recv(200); // (the server reads it; a keepalive has no answer)
    };
    FakeClock::advance(1500); // silent hosts: both expire
    srv.step(0);
    CHECK(srv.stats().sessions == 0);
    CHECK(cs.lookup(code) && cs.type == net::Rv::Error && cs.error_code() == u8(net::RvError::NotFound));
    keepalive(other, code, 888); // not its token: nothing
    CHECK(srv.stats().sessions == 0);
    keepalive(hs, code, 777); // the host is back
    CHECK(srv.stats().sessions == 1);
    CHECK(cs.lookup(code) && cs.type == net::Rv::HostInfo);
    CHECK(hs.recv() && hs.type == net::Rv::Incoming); // the host hears the join as before
    keepalive(hs, code, 777); // an ordinary keepalive again
    CHECK(srv.stats().sessions == 1);
    FakeClock::advance(6000); // past restore_ms: the other's is gone for good
    srv.step(0);
    keepalive(other, code2, 888);
    CHECK(srv.stats().sessions == 0);
}

TEST(net_relay_cookie_rollover) {
    // Cookies go stale every window: the game answers each Challenge and resends (register,
    // lookup, binds, keepalives) without the player noticing.
    RvParty p;
    net::RelayServer::Limits lim;
    lim.cookie_window_ms = 150;
    lim.session_timeout_ms = 6000;
    p.srv.set_limits(lim);
    if (!p.start(true)) SKIP("no UDP sockets here");
    CHECK(p.c1.link(0).relay);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.c1.link(2).relay && p.c2.link(1).relay; }));
    // The host's keepalive (every 5 s) is challenged too, and still keeps the session.
    double until = net::now_ms() + 7000;
    while (net::now_ms() < until) pump_rv(p.srv, p.all(), [&] { return net::now_ms() >= until; });
    CHECK(p.srv.stats().sessions == 1);
    std::printf("  %llu challenges\n", (unsigned long long)p.srv.stats().challenges);
    CHECK(p.srv.stats().challenges >= 5);
    CHECK(p.host.players().size() == 3 && p.c1.active() && p.c2.active());
}

// --- relay link slots and the queue -------------------------------------------------

namespace {

// Six players through a relay server, every pair relayed (all behind symmetric NATs): 15 links.
struct RvSix {
    FakeClock clock; // first: outlives the sessions
    net::RelayServer srv;
    net::Session s[6];
    std::string server;
    std::vector<net::Session*> all() { return {&s[0], &s[1], &s[2], &s[3], &s[4], &s[5]}; }
    // pair_channels false: the players' pairs never get their own channel (still punching), so
    // the host forwards every state: its channels carry five streams.
    bool start(const net::RelayServer::Limits& lim, bool pair_channels = true) {
        srv.set_limits(lim);
        if (!srv.open(0)) return false;
        server = "127.0.0.1:" + std::to_string(srv.port());
        if (!s[0].host_via(server, "Host", "a", 0)) return false;
        if (!pump_rv(srv, {&s[0]}, [&] { return !s[0].code().empty(); })) return false;
        for (int i = 1; i < 6; ++i) {
            s[i].set_block_direct(true);
            s[i].set_punch_give_up_ms(pair_channels ? 300 : 1e9);
            s[i].join_code(server, s[0].code(), "P" + std::to_string(i), "b", 0);
            std::vector<net::Session*> some = all();
            some.resize(size_t(i) + 1);
            if (!pump_rv(srv, some, [&] { return s[i].my_id() == i; })) return false;
        }
        return pump_rv(srv, all(), [&] {
            for (int i = 1; i < 6; ++i)
                for (int j = 1; j < 6; ++j)
                    if (i != j && (pair_channels ? !s[i].link(u8(j)).relay : !s[i].link(u8(j)).known)) return false;
            return s[0].relay_links_needed() == 15;
        });
    }
    // Everyone ready, the host starts: true once every client got the Load.
    bool load() {
        for (int i = 1; i < 6; ++i) s[i].set_ready(true);
        if (!pump_rv(srv, all(), [&] { return s[0].all_ready(); })) return false;
        for (net::Session* x : all()) drain(*x);
        s[0].load();
        bool loaded[6] = {};
        return pump_rv(srv, all(), [&] {
            bool every = true;
            for (int i = 0; i < 6; ++i) {
                loaded[i] = loaded[i] || has(drain(s[i]), net::Event::Kind::Load);
                every = every && loaded[i];
            }
            return every;
        });
    }
};

// A car state as a race sends it: every field moving, three different frames of history (analog steering).
net::CarSnapshot race_state(u32 tick, int player) {
    net::CarSnapshot s;
    s.tick = tick;
    s.clock = s32(tick * 50);
    float t = float(tick) / 60.0f + float(player);
    net::CarMotion& m = s.motion;
    m.pos = {fbits(100 * std::sin(t * 0.1f)), fbits(-100 * std::cos(t * 0.1f)), fbits(2 + 0.1f * std::sin(t))};
    m.vel = {fbits(30 * std::cos(t * 0.1f)), fbits(30 * std::sin(t * 0.1f)), fbits(0.2f)};
    m.heading = fbits(t * 0.1f), m.pitch = fbits(0.01f * std::sin(t)), m.roll = fbits(0.02f * std::cos(t));
    m.yaw_rate = fbits(0.1f), m.omega = fbits(600 + 50 * std::sin(t)), m.steer_cmd = fbits(0.1f * std::sin(t));
    m.axle_speed = {fbits(90), fbits(91)};
    m.pitch_rate = fbits(float(0.1 * std::sin(t))), m.roll_rate = fbits(float(0.05 * std::cos(t)));
    for (size_t w = 0; w < 4; ++w) m.rim_speed[w] = fbits(30.0f + float(w) / 128), m.susp[w] = fbits(float(-0.0916 + 0.0015 * std::sin(t)));
    m.gear = 4, m.clutch = 1;
    s.laps = 1;
    s.input_count = net::kInputHistory;
    for (int i = 0; i < net::kInputHistory; ++i)
        s.inputs[i] = {0x1F, 2, 0, s16(2000 * std::sin(t - 0.02f * float(i))), 3800, 0, 0, 0};
    return s;
}

} // namespace

// A fully relayed six-player race at 60 Hz (states, pings, a contact now and then): what one
// relay link carries. Returns the busiest channel direction (bytes/s, 1 s windows).
static double relayed_race(bool pair_channels) {
    RvSix p;
    net::RelayServer::Limits lim;
    if (!p.start(lim, pair_channels)) SKIP("no UDP sockets here");
    CHECK(p.load());
    CHECK(p.srv.stats().links_used == 15 && p.srv.stats().reservations == 1);
    for (net::Session* x : p.all()) x->loaded();
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.s[0].all_loaded(); }));
    p.s[0].go(100);
    // 60 ticks per simulated second, each also given a tick of real time (never caught up in
    // bursts: a slow machine stretches the race instead of crowding the relay's windows).
    auto race = [&](int ticks, u32& tick) {
        for (int n = 0; n < ticks; ++n) {
            ++tick;
            for (int i = 0; i < 6; ++i) {
                p.s[i].send_state(race_state(tick, i));
                if (tick % 30 == u32(i) * 5) // a contact every half second from each player
                    p.s[i].send_contact(u8((i + 1) % 6), {tick, 1, 2, 300, -40});
                p.s[i].poll();
            }
            p.srv.step(0);
            step_clock(1000.0 / 60);
        }
    };
    u32 tick = 0;
    race(60, tick); // warm up
    net::RelayServer::Stats a = p.srv.stats();
    p.srv.reset_peak();
    double t0 = net::now_ms();
    race(180, tick);
    p.srv.step(0);
    double secs = (net::now_ms() - t0) / 1000;
    net::RelayServer::Stats b = p.srv.stats();
    double datagrams = double(b.relayed_datagrams - a.relayed_datagrams);
    double bytes = double(b.relayed_bytes - a.relayed_bytes);
    int channels = pair_channels ? 15 : 5;
    double per_dir = bytes / (channels * 2 * secs); // bytes/s per channel and direction
    std::printf("  %s: %.0f datagrams/s relayed (%.1f per channel and direction), %.0f bytes each (relay header "
                "included)\n",
                pair_channels ? "15 channels" : "5 host channels, the host forwarding", datagrams / secs,
                datagrams / (channels * 2 * secs), bytes / datagrams);
    std::printf("  per channel and direction: %.1f kbit/s average, %.1f kbit/s peak (1 s windows); "
                "both directions + IP/UDP headers: %.0f kbit/s\n",
                per_dir * 8 / 1e3, b.peak_channel_bytes_per_s * 8 / 1e3,
                2 * (bytes + 28 * datagrams) / (channels * 2 * secs) * 8 / 1e3);
    CHECK(b.dropped == a.dropped);
    if (pair_channels) CHECK(datagrams / (30 * secs) > 55 && datagrams / (30 * secs) < 75); // one per tick and direction
    // Back in the lobby the slots are free.
    p.s[0].lobby();
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.srv.stats().links_used == 0; }));
    return b.peak_channel_bytes_per_s;
}

TEST(net_relay_traffic_per_link) {
    // Every pair on its own channel (a race once punching settled): one stream each way.
    double link = relayed_race(true);
    // The busiest legitimate channel here: the host still forwarding four other players' states to a
    // player (their pair channels not up yet), five cars' in all. The racing guard holds a full field's
    // (net::kMaxRaceCars: every other car's states on one channel) with room, under twice that.
    double busiest = relayed_race(false);
    double guard = net::RelayServer::Limits{}.channel_bytes_per_s;
    CHECK(busiest > link * 3);
    const double full_field = busiest / 5 * (net::kMaxRaceCars - 1);
    CHECK(full_field * 1.1 < guard && full_field * 2 > guard);
}

namespace {

// What a relay server driven by RelayServer::receive / tick sends, per destination, in order
// (RelayServer::set_send_hook): no sockets, so nothing arrives late or out of turn.
std::map<std::string, std::deque<Bytes>> g_mail;

void use_mailboxes(net::RelayServer& srv) {
    g_mail.clear();
    srv.set_send_hook([](const net::Address& to, ByteSpan d) { g_mail[to.to_string()].emplace_back(d.begin(), d.end()); });
}

// A host (or player) talking to a relay server on a test clock: requests go in through
// RelayServer::receive with `now`, replies land in its mailbox (use_mailboxes) synchronously.
struct SlotHost {
    net::RelayServer& srv;
    net::Address addr;
    std::string code;
    u64 token = 0;
    net::GameVersion version; // sent in every request
    std::optional<net::GameTag> tag; // added to every request when set
    net::RvSlot state{};
    int links = 0, position = 0, wait_s = -1;
    std::string text;
    explicit SlotHost(net::RelayServer& s) : srv(s) {
        static int port = 40000;
        net::resolve("127.0.0.1:" + std::to_string(port++), 0, addr);
    }
    void send(net::Rv type, double now, const std::function<void(net::Writer&)>& fill) {
        net::Writer w = net::rv_request(type, srv.cookie_for(addr, now), version);
        fill(w);
        if (tag) net::put_game_tag(w, *tag);
        net::rv_pad(w);
        srv.receive(addr, w.data, now);
    }
    // The newest reply of this type since the last call (every other datagram is dropped).
    bool reply(net::Rv want, Bytes* out = nullptr) {
        bool got = false;
        std::deque<Bytes>& box = g_mail[addr.to_string()];
        for (; !box.empty(); box.pop_front()) {
            const Bytes& b = box.front();
            net::Rv type;
            net::Reader r(b);
            if (!net::rv_parse(b, type, r) || type != want) continue;
            got = true;
            if (out) *out = b;
            if (type == net::Rv::Reservation) {
                state = net::RvSlot(r.u8_());
                links = r.u8_(), position = r.u16_();
                u16 w = r.u16_();
                wait_s = w == net::kWaitUnknown ? -1 : w;
                text = state == net::RvSlot::Refused ? r.str() : "";
            }
        }
        return got;
    }
    bool reg(u64 tok, double now) {
        token = tok;
        send(net::Rv::Register, now, [&](net::Writer& w) {
            net::put_u64(w, tok);
            net::put_endpoints(w, {});
        });
        Bytes b;
        if (!reply(net::Rv::Registered, &b)) return false;
        net::Rv type;
        net::Reader r(b);
        net::rv_parse(b, type, r);
        code = r.str();
        return !code.empty();
    }
    bool reserve(int n, double now) {
        send(net::Rv::Reserve, now, [&](net::Writer& w) {
            w.str(code);
            net::put_u64(w, token);
            w.u8_(u8(n));
        });
        return reply(net::Rv::Reservation);
    }
    void keepalive(double now) {
        send(net::Rv::Keepalive, now, [&](net::Writer& w) {
            w.str(code);
            net::put_u64(w, token);
        });
    }
    void release(double now) {
        send(net::Rv::Release, now, [&](net::Writer& w) {
            w.str(code);
            net::put_u64(w, token);
        });
    }
};

// `player` looks up `c`'s session and both ends bind its relay channel: a 120-byte race datagram over that channel.
Bytes relayed_datagram(SlotHost& c, SlotHost& player, double t) {
    player.send(net::Rv::Lookup, t, [&](net::Writer& w) {
        w.str(c.code);
        w.u16_(net::kProtocolVersion);
        net::put_endpoints(w, {});
    });
    Bytes hi;
    CHECK(player.reply(net::Rv::HostInfo, &hi));
    net::Rv type;
    net::Reader r(hi);
    net::rv_parse(hi, type, r);
    u64 nonce = net::get_u64(r);
    for (SlotHost* end : {&c, &player})
        end->send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, nonce, c.code, 0, 0, 0); });
    net::Writer d;
    d.bytes(ByteSpan(reinterpret_cast<const u8*>(net::kRelayMagic), 4));
    net::put_u64(d, nonce);
    d.bytes(ByteSpan(reinterpret_cast<const u8*>("GT3N"), 4));
    d.data.resize(120, 0);
    return d.data;
}

} // namespace

TEST(net_relay_slots_grant_release) {
    // Slots are granted when they fit and freed by Release, by the session closing, and when the
    // reservation's channels carry nothing for reservation_idle_ms. Traffic keeps them.
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.relay_links = 4;
    lim.reservation_idle_ms = 10000;
    srv.set_limits(lim);
    use_mailboxes(srv); // never opened: driven by receive / tick with the test clock `t`
    double t = 1e6;
    SlotHost a(srv), b(srv), c(srv), player(srv);
    CHECK(a.reg(11, t) && b.reg(12, t) && c.reg(13, t));
    CHECK(a.reserve(3, t) && a.state == net::RvSlot::Granted && a.links == 3);
    CHECK(srv.stats().links_used == 3 && srv.links_of(a.code) == 3);
    // Asking again (a resend) changes nothing; the keepalive reply says granted too.
    CHECK(a.reserve(3, t) && a.state == net::RvSlot::Granted && srv.stats().links_used == 3);
    a.keepalive(t);
    CHECK(a.reply(net::Rv::Reservation) && a.state == net::RvSlot::Granted);
    // Malformed and foreign requests: refused without touching the slots.
    CHECK(!b.reserve(0, t) && srv.stats().links_used == 3);  // 0 links: BadRequest (an Error)
    b.token = 999;
    CHECK(b.reserve(1, t) && b.state == net::RvSlot::Refused && b.text == "no such session");
    b.token = 12;
    // Release frees them; Release needs the token (another session's is ignored).
    b.send(net::Rv::Release, t, [&](net::Writer& w) {
        w.str(a.code);
        net::put_u64(w, 12);
    });
    CHECK(srv.stats().links_used == 3);
    a.release(t);
    CHECK(srv.stats().links_used == 0 && srv.stats().reservations == 0);
    // Unregister frees them.
    CHECK(b.reserve(2, t) && b.state == net::RvSlot::Granted);
    b.send(net::Rv::Unregister, t, [&](net::Writer& w) {
        w.str(b.code);
        net::put_u64(w, b.token);
    });
    CHECK(srv.stats().links_used == 0 && srv.stats().sessions == 2);
    // Idle: a granted reservation whose channel carries traffic stays; silent, it goes.
    CHECK(c.reserve(1, t) && c.state == net::RvSlot::Granted);
    const Bytes d = relayed_datagram(c, player, t);
    CHECK(srv.stats().channels == 1);
    for (int s = 1; s <= 30; ++s) { // 30 s of a race: one datagram a second is enough to hold
        t += 1000;
        srv.receive(player.addr, d, t);
        c.keepalive(t);
        srv.tick(t);
    }
    CHECK(srv.links_of(c.code) == 1 && srv.stats().relayed_datagrams == 30);
    t += 11000; // the race is over and nobody said so
    c.keepalive(t);
    srv.tick(t);
    CHECK(srv.stats().links_used == 0 && srv.stats().reservations == 0);
    // The race measured itself: the typical hold time moved from 4 min towards 30 s.
    CHECK(srv.stats().race_estimate_ms < lim.race_estimate_ms);
    // Lobby traffic after that still flows (the channel is idle, not closed).
    srv.receive(player.addr, d, t + 1);
    CHECK(srv.stats().relayed_datagrams == 31);
}

TEST(net_relay_restored_session_races) {
    // The host's keepalives are lost while its relayed player's traffic goes on: the session expires and comes back.
    // Its next race takes slots for the channel that stayed open, and the race's traffic holds them.
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    srv.set_limits(lim);
    use_mailboxes(srv);
    double t = 1e6;
    SlotHost c(srv), player(srv);
    CHECK(c.reg(21, t));
    const Bytes d = relayed_datagram(c, player, t);
    for (int s = 0; s < 70; ++s) {
        t += 1000;
        srv.receive(player.addr, d, t);
        srv.tick(t);
    }
    CHECK(srv.stats().sessions == 0 && srv.stats().channels == 1);
    c.keepalive(t);
    CHECK(srv.stats().sessions == 1);
    CHECK(c.reserve(1, t) && c.state == net::RvSlot::Granted);
    for (int s = 0; s < 30; ++s) {
        t += 1000;
        srv.receive(player.addr, d, t);
        c.keepalive(t);
        srv.tick(t);
    }
    CHECK(srv.links_of(c.code) == 1);
}

// --- players and strangers who would take over, block or use up what is not theirs ---

namespace {
SlotHost slot_host_at(net::RelayServer& srv, const std::string& address) {
    SlotHost h(srv);
    net::resolve(address, 0, h.addr);
    return h;
}
bool slot_join(SlotHost& p, const std::string& code, double now, const std::vector<std::string>& eps = {}) {
    p.send(net::Rv::Lookup, now, [&](net::Writer& w) {
        w.str(code);
        w.u16_(net::kProtocolVersion);
        net::put_endpoints(w, eps);
    });
    return p.reply(net::Rv::HostInfo);
}
} // namespace

TEST(net_relay_only_the_host_speaks_for_a_session) {
    // Every player in a lobby knows its token (their relay channels are made with it): from another address it neither
    // takes the host's place nor closes the lobby, nor takes or frees its slots.
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    SlotHost host = slot_host_at(srv, "10.1.0.1:5"), guest = slot_host_at(srv, "10.2.0.1:5"), joiner = slot_host_at(srv, "10.3.0.1:5");
    CHECK(host.reg(77, t));
    guest.code = host.code, guest.token = host.token;
    guest.keepalive(t);
    CHECK(!guest.reg(77, t) || guest.code.empty()); // Register with the token: no answer
    guest.code = host.code;
    CHECK(slot_join(joiner, host.code, t) && host.reply(net::Rv::Incoming) && !guest.reply(net::Rv::Incoming));
    CHECK(host.reserve(2, t) && host.state == net::RvSlot::Granted);
    guest.release(t);
    CHECK(!guest.reserve(1, t) && srv.links_of(host.code) == 2);
    guest.send(net::Rv::Unregister, t, [&](net::Writer& w) { w.str(guest.code), net::put_u64(w, guest.token); });
    CHECK(srv.stats().sessions == 1);
    // Unregister and Release need the cookie too: the host's address alone can be forged.
    net::Writer forged = net::rv_request(net::Rv::Unregister, 0);
    forged.str(host.code), net::put_u64(forged, host.token), net::rv_pad(forged);
    srv.receive(host.addr, forged.data, t);
    CHECK(srv.stats().sessions == 1);
    // The host's own address changed (its NAT mapping moved): heard again once the old one has been silent.
    SlotHost moved = slot_host_at(srv, "10.1.0.9:6");
    moved.code = host.code, moved.token = host.token;
    for (int i = 0; i < 4; ++i) moved.keepalive(t += 5000);
    SlotHost late = slot_host_at(srv, "10.4.0.1:5");
    CHECK(slot_join(late, host.code, t) && moved.reply(net::Rv::Incoming));
}

TEST(net_relay_session_cap_follows_moves) {
    // Moving sessions to another address does not get it past its own cap.
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    u64 token = 1;
    std::vector<SlotHost> made;
    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 8; ++i) {
            SlotHost h = slot_host_at(srv, "10.1.0.1:" + std::to_string(100 + i));
            if (h.reg(token++, t += 500)) made.push_back(h);
        }
        t += 20000;
        for (SlotHost& h : made) {
            net::resolve("10.2.0.1:7", 0, h.addr);
            h.keepalive(t += 200);
        }
    }
    CHECK(srv.stats().sessions <= 16);
}

TEST(net_relay_slots_not_hoarded) {
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    // One address's lobbies hold a full lobby's slots at most, together.
    SlotHost a = slot_host_at(srv, "10.1.0.1:1"), b = slot_host_at(srv, "10.1.0.1:2"), real = slot_host_at(srv, "10.2.0.1:1");
    CHECK(a.reg(1, t) && b.reg(2, t) && real.reg(3, t));
    CHECK(a.reserve(net::kMaxLinks, t) && a.state == net::RvSlot::Granted);
    CHECK(b.reserve(1, t) && b.state == net::RvSlot::Refused);
    CHECK(real.reserve(1, t) && real.state == net::RvSlot::Granted);
    // A race keeps the slots its channels use. The others go back after a minute, and return when they carry traffic.
    SlotHost peer = slot_host_at(srv, "10.1.0.1:3");
    auto channel = [&](u8 x, u8 y) {
        const u64 key = net::pair_key(a.token, x, y);
        for (SlotHost* end : {&a, &peer})
            end->send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, key, a.code, a.token, x, y); });
        net::Writer d;
        d.bytes(ByteSpan(reinterpret_cast<const u8*>(net::kRelayMagic), 4));
        net::put_u64(d, key);
        d.bytes(ByteSpan(reinterpret_cast<const u8*>("GT3N"), 4));
        return d.data;
    };
    const Bytes first = channel(0, 1);
    for (int s = 0; s < 70; ++s) {
        t += 1000;
        srv.receive(peer.addr, first, t);
        if (s % 5 == 0) a.keepalive(t);
        srv.tick(t);
    }
    CHECK(srv.links_of(a.code) == 1);
    const Bytes second = channel(0, 2);
    srv.receive(peer.addr, second, t);
    CHECK(srv.links_of(a.code) == 2 && srv.stats().links_used == 2); // (the real lobby's went idle)
    a.release(t);
    CHECK(srv.stats().links_used == 0);
}

TEST(net_relay_forged_floods_spare_real_hosts) {
    // Datagrams with forged sources have no valid cookie: neither many sources nor the host's own address, forged, use up
    // what real hosts' requests need.
    for (bool own_address : {false, true}) {
        net::RelayServer srv;
        use_mailboxes(srv);
        double t = 1e6;
        SlotHost host = slot_host_at(srv, "10.1.0.1:5");
        CHECK(host.reg(5, t));
        u64 cookie = srv.cookie_for(host.addr, t); // the real one's: only what the server sends it
        const Bytes junk{'G', 'T', '3', 'S', 3, 0, 3};
        net::Address forged;
        net::resolve("10.1.0.1:999", 0, forged);
        for (int ms = 1; ms <= 120000; ++ms) {
            const double now = t + ms;
            for (int i = 0; i < (own_address ? (ms % 10 == 0) : 25); ++i) {
                if (!own_address) {
                    const u32 ip = u32(ms * 25 + i) * 2654435761u;
                    std::memcpy(forged.storage + 4, &ip, 4);
                }
                srv.receive(forged, junk, now);
            }
            if (ms % 5000 == 0) { // a keepalive as the game sends it
                net::Writer w = net::rv_request(net::Rv::Keepalive, cookie);
                w.str(host.code), net::put_u64(w, host.token), net::rv_pad(w);
                g_mail.clear();
                srv.receive(host.addr, w.data, now);
                if (Bytes c; host.reply(net::Rv::Challenge, &c)) {
                    net::Reader r(c);
                    r.bytes(net::kRvHeader + 1);
                    cookie = net::get_u64(r);
                }
            }
            if (ms % 1000 == 0) srv.tick(now);
        }
        CHECK(srv.stats().sessions == 1 && srv.stats().limited > 1000);
    }
}

TEST(net_relay_one_address_cannot_block_joins) {
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    SlotHost host = slot_host_at(srv, "10.1.0.1:5"), p = slot_host_at(srv, "10.2.0.1:5"), q = slot_host_at(srv, "10.3.0.1:5");
    CHECK(host.reg(5, t));
    // A player who keeps trying is let in each time; only its own oldest tries go.
    for (int i = 0; i < 40; ++i) CHECK(slot_join(p, host.code, t += 5000));
    CHECK(srv.stats().pending == 8);
    // Trying as fast as it can, it still leaves joins for the others.
    for (int i = 0; i < 600; ++i) slot_join(p, host.code, t += 100);
    CHECK(srv.stats().pending == 8);
    for (int round = 0; round < 4; ++round) {
        CHECK(slot_join(q, host.code, t));
        for (int i = 0; i < 25; ++i) slot_join(p, host.code, t += 100);
    }
}

TEST(net_relay_passes_on_local_addresses_only) {
    // What a joining player's game reports as its own addresses reaches the host's game: numbers on a local network only.
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    SlotHost host = slot_host_at(srv, "10.1.0.1:5"), p = slot_host_at(srv, "8.8.4.4:5");
    CHECK(host.reg(5, t));
    CHECK(slot_join(p, host.code, t, {"192.168.1.4:47630", "example.org:80", "9.9.9.9:53", "8.8.4.4:47630"}));
    Bytes b;
    CHECK(host.reply(net::Rv::Incoming, &b));
    net::Rv type;
    net::Reader r(b);
    CHECK(net::rv_parse(b, type, r));
    net::get_u64(r);
    const std::vector<std::string> want{"8.8.4.4:5", "192.168.1.4:47630", "8.8.4.4:47630"};
    CHECK(net::get_endpoints(r) == want);
    net::Address a;
    CHECK(!net::parse_address("localhost:5", 1, a) && !net::parse_address("example.org", 1, a));
    CHECK(net::parse_address("1.2.3.4", 7, a) && a.to_string() == "1.2.3.4:7" && net::parse_address("[::1]:5", 1, a));
}

TEST(net_relay_queue_order_and_skip) {
    // FIFO, but a smaller lobby may start ahead of the head when the head still starts within
    // a minute (estimated from the running races' expected ends).
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.relay_links = 10;
    lim.race_estimate_ms = 240000;
    lim.reservation_idle_ms = lim.slot_trim_ms = 1e9; // no channels in this test
    srv.set_limits(lim);
    use_mailboxes(srv); // never opened: driven by receive / tick with the test clock `t`
    double t0 = 1e6, t = t0;
    SlotHost a(srv), b(srv), c(srv), d(srv);
    CHECK(a.reg(1, t) && b.reg(2, t) && c.reg(3, t) && d.reg(4, t));
    CHECK(a.reserve(8, t) && a.state == net::RvSlot::Granted);
    CHECK(b.reserve(6, t) && b.state == net::RvSlot::Queued && b.position == 1);
    // B starts when A ends: about 4 min.
    CHECK(b.wait_s >= 235 && b.wait_s <= 241);
    CHECK(net::relay_wait_text({true, b.position, b.wait_s}) == "Relay busy: 1st in line, about 4 min");
    // C needs 2 and 2 are free, but B would then still wait 4 min: C queues behind B.
    CHECK(c.reserve(2, t) && c.state == net::RvSlot::Queued && c.position == 2);
    CHECK(srv.queue_info(c.code, t).position == 2 && srv.queue_info(c.code, t).wait_ms > 200000);
    // 3 min 10 s later B is due within a minute: C may go first now.
    auto keep = [&](double until) { // the queued hosts keep their places with keepalives
        while (t < until) {
            t = std::min(until, t + 10000);
            for (SlotHost* h : {&a, &b, &c, &d}) h->keepalive(t);
            srv.tick(t);
        }
    };
    keep(t0 + 190000);
    CHECK(srv.links_of(c.code) == 2 && srv.queue_info(c.code, t).position == 0);
    CHECK(c.reply(net::Rv::Reservation) && c.state == net::RvSlot::Granted); // told unasked
    CHECK(srv.queue_info(b.code, t).position == 1);
    // A's race ends: B gets its 6 (8 free, C holds 2).
    a.release(t);
    CHECK(srv.links_of(b.code) == 6 && srv.stats().queued == 0 && srv.stats().links_used == 8);
    CHECK(b.reply(net::Rv::Reservation) && b.state == net::RvSlot::Granted);
    b.release(t), c.release(t);
    CHECK(srv.stats().links_used == 0);

    // Unknown estimates (every running race overdue): smaller lobbies may go first only while the
    // head has waited less than a minute.
    CHECK(a.reserve(8, t) && a.state == net::RvSlot::Granted);
    t += 241000; // A is now longer than a typical race: its end is unknown
    CHECK(b.reserve(6, t) && b.state == net::RvSlot::Queued && b.wait_s == -1);
    CHECK(net::relay_wait_text({true, b.position, b.wait_s}) == "Relay busy: 1st in line");
    CHECK(c.reserve(1, t) && c.state == net::RvSlot::Granted); // B has waited 0 s
    keep(t + 61000);
    CHECK(d.reserve(1, t) && d.state == net::RvSlot::Queued && d.position == 2); // B has waited 61 s
    CHECK(srv.queue_info(b.code, t).position == 1);
}

TEST(net_relay_queue_cap_and_expiry) {
    // The queue holds max_queue lobbies; a queued host must keep sending keepalives, and nobody
    // waits longer than queue_timeout_ms.
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.relay_links = 1;
    lim.max_queue = 2;
    lim.reservation_idle_ms = 1e9;
    srv.set_limits(lim);
    use_mailboxes(srv); // never opened: driven by receive / tick with the test clock `t`
    double t = 1e6;
    SlotHost a(srv), b(srv), c(srv), d(srv);
    CHECK(a.reg(1, t) && b.reg(2, t) && c.reg(3, t) && d.reg(4, t));
    CHECK(a.reserve(1, t) && a.state == net::RvSlot::Granted);
    CHECK(b.reserve(1, t) && b.state == net::RvSlot::Queued && b.position == 1);
    CHECK(c.reserve(1, t) && c.state == net::RvSlot::Queued && c.position == 2);
    CHECK(d.reserve(1, t) && d.state == net::RvSlot::Refused && d.text.find("busy") != std::string::npos);
    CHECK(srv.stats().queued == 2);
    // Too large for the whole relay: refused outright, not queued.
    CHECK(d.reserve(2, t) && d.state == net::RvSlot::Refused && srv.stats().queued == 2);
    // B keeps pinging, C stops: after the ping timeout C has lost its place, B is still first.
    for (int i = 0; i < 3; ++i) {
        t += 6000;
        a.keepalive(t), b.keepalive(t), d.keepalive(t);
        srv.tick(t);
    }
    CHECK(srv.stats().queued == 1 && srv.queue_info(c.code, t).position == 0);
    CHECK(srv.queue_info(b.code, t).position == 1 && srv.stats().queue_expired == 1);
    CHECK(b.reply(net::Rv::Reservation) && b.state == net::RvSlot::Queued); // the keepalive's answer
    // C's session itself has not expired (60 s): asking again puts it at the back.
    CHECK(c.reserve(1, t) && c.state == net::RvSlot::Queued && c.position == 2);
    // Ten minutes in the queue at most, even while pinging.
    for (double end = t + 600000; t < end;) {
        t += 10000;
        for (SlotHost* h : {&a, &b, &c, &d}) h->keepalive(t);
        srv.tick(t);
    }
    CHECK(srv.queue_info(b.code, t).position == 0 && srv.stats().queue_expired >= 2);
    // A Release takes a lobby out of the queue at once.
    CHECK(d.reserve(1, t) && d.state == net::RvSlot::Queued);
    d.release(t);
    CHECK(srv.queue_info(d.code, t).position == 0);
    // A session that ends while queued leaves the queue too.
    CHECK(d.reserve(1, t) && d.state == net::RvSlot::Queued);
    d.send(net::Rv::Unregister, t, [&](net::Writer& w) {
        w.str(d.code);
        net::put_u64(w, d.token);
    });
    CHECK(srv.queue_info(d.code, t).position == 0);
}

TEST(net_relay_bench_flag_loopback_only) {
    // --bench lets loopback sources past the per-IP limits (a local load test), nobody else.
    for (bool bench : {false, true}) {
        net::RelayServer srv; // never opened: replies go nowhere
        net::RelayServer::Limits lim;
        lim.max_sessions_per_ip = 1;
        lim.ip_msgs_burst = 4;
        lim.bench = bench;
        srv.set_limits(lim);
        double t = 1e6;
        for (const char* ip : {"127.0.0.1", "10.1.2.3"})
            for (int i = 0; i < 6; ++i) {
                net::Address from;
                net::resolve(std::string(ip) + ":" + std::to_string(3000 + i), 0, from);
                net::Writer w = net::rv_request(net::Rv::Register, srv.cookie_for(from, t));
                net::put_u64(w, u64(100 + i + (ip[0] == '1' && ip[1] == '0' ? 50 : 0)));
                net::put_endpoints(w, {});
                net::rv_pad(w);
                srv.receive(from, w.data, t);
            }
        CHECK(srv.stats().sessions == (bench ? 7u : 2u)); // 10.1.2.3: one, as always
    }
}

TEST(net_relay_direct_lobby_never_queues) {
    // Every pair connects directly: the race needs no slots and starts even with the relay full.
    RvParty p;
    net::RelayServer::Limits lim;
    lim.relay_links = 1;
    p.srv.set_limits(lim);
    if (!p.start()) SKIP("no UDP sockets here");
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.relay_links_needed() == 0; })); // both reported direct
    RvProbe other(p.srv); // another lobby holds the only slot
    std::string code = other.reg(4242);
    CHECK(other.ask(net::Rv::Reserve, [&](net::Writer& w) {
        w.str(code);
        net::put_u64(w, 4242);
        w.u8_(1);
    }));
    CHECK(p.srv.stats().links_used == 1);
    p.c1.set_ready(true), p.c2.set_ready(true);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.all_ready(); }));
    drain(p.host);
    p.host.load();
    CHECK(!p.host.relay_wait().waiting && has(drain(p.host), net::Event::Kind::Load));
    CHECK(p.srv.stats().queued == 0 && p.srv.stats().granted == 1);
}

TEST(net_relay_lobby_waits_for_full_relay) {
    // One player behind a symmetric NAT: its link to the host and to the other player go through
    // the relay (2 links). The relay is full: the race waits in line, everyone sees it, and it
    // starts by itself when another lobby's race ends. The host can also give up waiting.
    RvParty p;
    net::RelayServer::Limits lim;
    lim.relay_links = 3;
    lim.reservation_idle_ms = 60000; // the other lobby's reservation has no channels
    p.srv.set_limits(lim);
    if (!p.start(true)) SKIP("no UDP sockets here");
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.relay_links_needed() == 2; }));
    RvProbe other(p.srv);
    std::string code = other.reg(4343);
    auto other_reserve = [&](int n) {
        return other.ask(net::Rv::Reserve, [&](net::Writer& w) {
            w.str(code);
            net::put_u64(w, 4343);
            w.u8_(u8(n));
        });
    };
    CHECK(other_reserve(2) && p.srv.stats().links_used == 2);
    p.c1.set_ready(true), p.c2.set_ready(true);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.all_ready(); }));
    for (net::Session* x : p.all()) drain(*x);
    p.host.load();
    CHECK(p.host.relay_wait().waiting);
    // In line: the host hears its place; the players see the host waiting (roster).
    CHECK(pump_rv(p.srv, p.all(), [&] {
        return p.host.relay_wait().position == 1 && p.c1.relay_wait().position == 1 && p.c2.relay_wait().position == 1;
    }));
    std::printf("  host: \"%s\"\n", net::relay_wait_text(p.host.relay_wait()).c_str());
    CHECK(net::relay_wait_text(p.c1.relay_wait()).rfind("Relay busy: 1st in line", 0) == 0);
    CHECK(p.srv.stats().queued == 1);
    for (net::Session* x : p.all()) CHECK(!has(drain(*x), net::Event::Kind::Load));
    // The other race ends: the slots are granted and the race loads everywhere.
    other.send(net::Rv::Release, [&](net::Writer& w) {
        w.str(code);
        net::put_u64(w, 4343);
    });
    std::vector<net::Event> eh, e1, e2;
    CHECK(pump_rv(p.srv, p.all(), [&] {
        for (auto& e : drain(p.host)) eh.push_back(e);
        for (auto& e : drain(p.c1)) e1.push_back(e);
        for (auto& e : drain(p.c2)) e2.push_back(e);
        return has(eh, net::Event::Kind::Load) && has(e1, net::Event::Kind::Load) && has(e2, net::Event::Kind::Load);
    }));
    CHECK(!p.host.relay_wait().waiting && p.srv.links_of(p.host.code()) == 2);
    CHECK(pump_rv(p.srv, p.all(), [&] { return !p.c2.relay_wait().waiting; }));
    // Back in the lobby: released.
    p.host.lobby();
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.srv.stats().links_used == 0; }));
    // Full again; this time the host gives up waiting: it leaves the queue.
    CHECK(other_reserve(2) && p.srv.stats().links_used == 2);
    p.c1.set_ready(true), p.c2.set_ready(true);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.all_ready(); }));
    p.host.load();
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.srv.stats().queued == 1 && p.c1.relay_wait().waiting; }));
    p.host.cancel_start();
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.srv.stats().queued == 0 && !p.c1.relay_wait().waiting; }));
    CHECK(!p.host.relay_wait().waiting && p.host.in_lobby());
    // A host switching to a mod course also leaves the queue. A grant for the
    // previous course cannot start a race before the guests have the new one.
    p.host.load();
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.srv.stats().queued == 1 && p.c1.relay_wait().waiting; }));
    const auto disc = p.host.settings();
    auto mod = disc;
    mod.course = "wet_ring";
    mod.course_mod = net::CourseMod{std::string(64, 'd'), 200, "Wet Ring"};
    p.host.set_settings(mod);
    CHECK(pump_rv(p.srv, p.all(), [&] {
        return p.srv.stats().queued == 0 && !p.c1.relay_wait().waiting && p.c2.settings().course_mod == mod.course_mod;
    }));
    CHECK(!p.host.course_ready() && p.host.in_lobby() && p.c1.in_lobby() && p.c2.in_lobby());
    p.host.set_settings(disc);
    // A relay that cannot fit the race at all: the host is told, the lobby stays.
    lim.relay_links = 1;
    p.srv.set_limits(lim);
    drain(p.host);
    p.host.load();
    std::vector<net::Event> eq;
    CHECK(pump_rv(p.srv, p.all(), [&] {
        for (auto& e : drain(p.host)) eq.push_back(e);
        return has(eq, net::Event::Kind::Queue);
    }));
    CHECK(!p.host.relay_wait().waiting && p.host.active() && !has(eq, net::Event::Kind::Load));
}

// --- game versions and updates (docs/dev/ONLINE.md "Versions and updates") -------------

namespace {

net::GameVersion ver(const char* text) { return net::parse_game_version(text).value(); }

// A VersionQuery as the game sends it (padded to kVersionQuerySize unless `pad` says otherwise).
Bytes version_query(const net::GameVersion& v, net::RvPlatform platform, size_t pad = net::kVersionQuerySize) {
    net::Writer w = net::rv_request(net::Rv::VersionQuery, 0, v);
    w.u8_(u8(platform));
    net::rv_pad(w, pad);
    return w.data;
}

net::RelayServer::Versions versions(const char* latest, const char* min_online, const char* url) {
    net::RelayServer::Versions v;
    v.latest = ver(latest);
    v.min_online = ver(min_online);
    v.release_url = url;
    return v;
}

const char* const kUrl = "https://example.org/gt3r/releases/latest";

} // namespace

TEST(net_version_compare) {
    net::GameVersion v = ver("0.2.0-dev");
    CHECK(v.major == 0 && v.minor == 2 && v.patch == 0 && v.suffix == "-dev");
    CHECK(v.number() == "0.2.0" && v.to_string() == "0.2.0-dev");
    CHECK(ver("10.20.30").to_string() == "10.20.30" && ver("1.2.3-rc.1").suffix == "-rc.1");
    for (const char* bad : {"", "1", "1.2", "1.2.", "1..3", "a.b.c", "1.2.3-", "1.2.3 ", "1.2.3x", "65536.0.0", "1.2.3-a b",
                            "-1.2.3", "1.2.3.4"})
        CHECK(!net::parse_game_version(bad));
    CHECK(net::compare_core(ver("0.10.0"), ver("0.9.9")) > 0); // numeric, not text
    CHECK(net::compare_core(ver("1.0.0"), ver("0.99.99")) > 0);
    CHECK(net::compare_core(ver("0.2.0-dev"), ver("0.2.0")) == 0);
    // min_online: x.y.z counts; a suffix does not; 0.0.0 allows everything.
    CHECK(net::meets_minimum(ver("0.2.0"), ver("0.2.0")) && net::meets_minimum(ver("0.3.0"), ver("0.2.0")));
    CHECK(!net::meets_minimum(ver("0.1.9"), ver("0.2.0")));
    CHECK(net::meets_minimum(ver("0.2.0-dev"), ver("0.2.0")) && !net::meets_minimum(ver("0.1.0-dev"), ver("0.2.0")));
    CHECK(net::meets_minimum(ver("0.0.1"), net::GameVersion{}) && net::meets_minimum(net::GameVersion{}, net::GameVersion{}));
    // The notice: a newer release; for a suffixed build, also the release of its own number.
    CHECK(net::update_available(ver("0.1.0"), ver("0.2.0")) && !net::update_available(ver("0.2.0"), ver("0.2.0")));
    CHECK(!net::update_available(ver("0.3.0"), ver("0.2.0")));
    CHECK(net::update_available(ver("0.2.0-dev"), ver("0.2.0")) && !net::update_available(ver("0.3.0-dev"), ver("0.2.0")));
    CHECK(!net::update_available(ver("0.1.0"), net::GameVersion{})); // no release announced
    // Who races whom through a relay: the same x.y.
    CHECK(net::same_online_line(ver("0.9.0"), ver("0.9.3")) && net::same_online_line(ver("0.9.3-dev"), ver("0.9.0")));
    CHECK(!net::same_online_line(ver("0.8.2"), ver("0.9.0")) && !net::same_online_line(ver("1.9.0"), ver("0.9.0")));
    CHECK(net::same_online_line(net::GameVersion{}, ver("0.9.0")) && net::same_online_line(ver("0.9.0"), net::GameVersion{}));
    // Wire: 6 bytes, the suffix stays home.
    net::Writer w;
    net::put_version(w, ver("1.2.3-dev"));
    CHECK(w.data.size() == 6);
    net::Reader r(w.data);
    net::GameVersion back = net::get_version(r);
    CHECK(back.number() == "1.2.3" && back.suffix.empty());
    // This build's version is valid and is what CMake says.
    CHECK(net::this_game_version().known());
}

TEST(net_relay_version_query) {
    net::RelayServer srv;
    use_mailboxes(srv);
    std::vector<std::string> logged;
    srv.set_log([&](const std::string& s) { logged.push_back(s); });
    double t = 1e6;
    SlotHost game(srv);
    auto ask = [&](const Bytes& q, Bytes* reply) {
        g_mail[game.addr.to_string()].clear();
        srv.receive(game.addr, q, t);
        return game.reply(net::Rv::VersionInfo, reply);
    };
    // Unconfigured: 0.0.0 / 0.0.0 / no page (every version may play). No cookie needed.
    Bytes q = version_query(ver("0.1.0"), net::RvPlatform::MacOS), a;
    CHECK(q.size() == net::kVersionQuerySize);
    CHECK(ask(q, &a) && a.size() <= q.size());
    {
        net::Rv type;
        net::Reader r(a);
        CHECK(net::rv_parse(a, type, r) && type == net::Rv::VersionInfo);
        CHECK(!net::get_version(r).known() && !net::get_version(r).known() && r.str().empty() && r.ok());
    }
    // Configured: the latest, min_online and the page; the reply is never larger than the query,
    // even with the longest URL a server accepts.
    srv.set_versions(versions("0.2.0", "0.2.0", kUrl));
    CHECK(ask(q, &a) && a.size() <= q.size());
    {
        net::Rv type;
        net::Reader r(a);
        net::rv_parse(a, type, r);
        net::GameVersion latest = net::get_version(r), min_online = net::get_version(r);
        CHECK(latest.number() == "0.2.0" && min_online.number() == "0.2.0" && r.str() == kUrl && r.ok());
    }
    net::RelayServer::Versions longest = versions("0.2.0", "0.1.0", "");
    longest.release_url = "https://" + std::string(net::kMaxReleaseUrl - 8, 'a');
    CHECK(net::check_relay_versions(longest));
    srv.set_versions(longest);
    CHECK(ask(q, &a) && a.size() <= q.size());
    std::printf("  query %zu bytes, longest reply %zu bytes\n", q.size(), a.size());
    longest.release_url += "a";
    CHECK(!net::check_relay_versions(longest));
    // A short (unpadded) query, or one as long as other requests, gets nothing: the reply could be larger.
    CHECK(!ask(version_query(ver("0.1.0"), net::RvPlatform::MacOS, net::kMinRequest), nullptr));
    Bytes cut = q;
    cut.resize(net::kVersionQuerySize - 1);
    CHECK(!ask(cut, nullptr));
    // Counted per platform; never logged; and nothing is created.
    srv.receive(game.addr, version_query(ver("0.1.0"), net::RvPlatform::Android), t);
    srv.receive(game.addr, version_query(ver("0.1.0"), net::RvPlatform(77)), t); // unknown: counted as such
    net::RelayServer::Stats st = srv.stats();
    CHECK(st.version_queries == 5 && st.queries_by_platform[int(net::RvPlatform::MacOS)] == 3 &&
          st.queries_by_platform[int(net::RvPlatform::Android)] == 1 && st.queries_by_platform[0] == 1);
    CHECK(logged.empty() && st.sessions == 0 && st.challenges == 0);
    // Rate limited like every control datagram (per source IP).
    net::RelayServer::Limits lim;
    lim.ip_msgs_per_s = 1, lim.ip_msgs_burst = 3;
    srv.set_limits(lim);
    int answered = 0;
    for (int i = 0; i < 10; ++i) answered += ask(q, nullptr);
    CHECK(answered == 3 && srv.stats().limited == 7);
}

TEST(net_relay_logs_ip_tags) {
    // The log names a source by a keyed hash of its IP, never the IP: one source keeps its tag
    // (players can still be counted), another gets another, and another relay (a restart or a
    // new UTC day) draws another key.
    std::vector<std::string> logged;
    auto run = [&](net::RelayServer& srv, SlotHost& a, SlotHost& b, SlotHost& c) {
        use_mailboxes(srv);
        srv.set_log([&](const std::string& s) { logged.push_back(s); });
        net::resolve("203.0.113.7:5000", 0, c.addr);
        double t = 1e6;
        CHECK(a.reg(1, t) && b.reg(2, t) && c.reg(3, t)); // a, b: 127.0.0.1 from two ports
        c.send(net::Rv::Lookup, t, [&](net::Writer& w) {
            w.str(a.code);
            w.u16_(net::kProtocolVersion);
            net::put_endpoints(w, {});
        });
    };
    auto tag = [&](const std::string& prefix) {
        for (const std::string& l : logged)
            if (l.rfind(prefix, 0) == 0) return l.substr(prefix.size());
        return std::string("?");
    };
    net::RelayServer srv;
    SlotHost a(srv), b(srv), c(srv);
    run(srv, a, b, c);
    CHECK(!logged.empty() && logged[0].rfind("ip tags: new key", 0) == 0);
    std::string ta = tag("session " + a.code + " registered by "), tc = tag("session " + c.code + " registered by ");
    CHECK(ta.size() == 8 && tc.size() == 8 && ta != tc);
    CHECK(tag("session " + b.code + " registered by ") == ta);
    CHECK(tag("join " + a.code + " from ") == tc);
    for (const std::string& l : logged) CHECK(l.find("127.0.0.1") == std::string::npos && l.find("203.0.113") == std::string::npos);
    logged.clear();
    net::RelayServer srv2;
    SlotHost a2(srv2), b2(srv2), c2(srv2);
    run(srv2, a2, b2, c2);
    CHECK(tag("session " + c2.code + " registered by ") != tc);
    // A server run with --log-ips logs the IPs instead (no port).
    logged.clear();
    net::RelayServer srv3;
    srv3.set_log_ips(true);
    SlotHost a3(srv3), b3(srv3), c3(srv3);
    run(srv3, a3, b3, c3);
    CHECK(tag("session " + a3.code + " registered by ") == "127.0.0.1");
    CHECK(tag("join " + a3.code + " from ") == "203.0.113.7");
    CHECK(tag("ip tags:") == "?");
    // With --geoip each player's country follows ("??" when the list has no range for it).
    logged.clear();
    net::RelayServer srv4;
    srv4.set_log_country([](const net::Address& a) { return a.to_string().rfind("203.", 0) == 0 ? "NZ" : ""; });
    SlotHost a4(srv4), b4(srv4), c4(srv4);
    run(srv4, a4, b4, c4);
    std::string ta4 = tag("session " + a4.code + " registered by ");
    CHECK(ta4.size() == 13 && ta4.substr(8) == " (\?\?)");
    CHECK(tag("join " + a4.code + " from ").substr(8) == " (NZ)");
}

TEST(net_geoip_ranges) {
    net::GeoIp geo;
    auto at = [&](const char* ip) {
        net::Address a;
        CHECK(net::resolve(ip, 1, a));
        return geo.country(a);
    };
    CHECK(!geo.parse("garbage\n1.2.3.4,BR\n"));
    CHECK(geo.ranges() == 0 && at("1.2.3.4").empty());
    CHECK(geo.parse("0.0.0.0,0.255.255.255,ZZ\r\n"
                    "\"1.0.0.0\",\"1.0.0.255\",\"AU\"\r\n"
                    "1.0.1.0,1.0.3.255,CN\n"
                    "1.0.4.0,1.0.7.255,CN\n" // joins the one before
                    "2.0.0.0,1.0.0.0,US\n"   // backwards: skipped
                    "5.0.0.0,5.0.0.255,us\n" // not a country code: skipped
                    "8.8.8.0,8.8.8.255,US,extra\n"
                    "2001:db8::,2001:db8:0:ffff:ffff:ffff:ffff:ffff,DE\n"
                    "2001:db8:1::,2001:db8:1:ffff:ffff:ffff:ffff:ffff,FR\n"
                    "::ffff:9.9.9.0,::ffff:9.9.9.255,CH\n"
                    "255.255.255.0,255.255.255.255,ZZ")); // no newline at the end
    CHECK(geo.ranges() == 8);
    CHECK(at("1.0.0.7") == "AU" && at("1.0.2.1") == "CN" && at("1.0.7.255") == "CN" && at("1.0.8.0").empty());
    CHECK(at("8.8.8.8") == "US" && at("9.9.9.9") == "CH" && at("0.1.2.3") == "ZZ" && at("255.255.255.255") == "ZZ");
    CHECK(at("5.0.0.1").empty() && at("1.5.0.0").empty());
    CHECK(at("[2001:db8::1]:5") == "DE" && at("[2001:db8:0:5::9]:5") == "DE" && at("[2001:db8:1:2::]:5") == "FR");
    CHECK(at("[2001:db8:2::1]:5").empty());
    // Ranges smaller than a /64 (the lookup's unit): a split /64 goes to one country, the same
    // whatever order the list (or the sort) has them in; an overlap keeps what lies past the
    // range before.
    for (const char* csv : {"2001:db8:5::100,2001:db8:5:0:ffff:ffff:ffff:ffff,CA\n"
                            "2001:db8:5::,2001:db8:5::ff,US\n"
                            "2001:db8:6::,2001:db8:6:0:ffff:ffff:ffff:ffff,US\n"
                            "10.0.0.0,10.0.0.255,AA\n10.0.0.128,10.0.1.255,BB\n",
                            "10.0.0.128,10.0.1.255,BB\n10.0.0.0,10.0.0.255,AA\n"
                            "2001:db8:6::,2001:db8:6:0:ffff:ffff:ffff:ffff,US\n"
                            "2001:db8:5::,2001:db8:5::ff,US\n"
                            "2001:db8:5::100,2001:db8:5:0:ffff:ffff:ffff:ffff,CA\n"}) {
        CHECK(geo.parse(csv) && geo.ranges() == 4);
        CHECK(at("[2001:db8:5::1]:5") == "CA" && at("[2001:db8:5::200]:5") == "CA" && at("[2001:db8:6::1]:5") == "US");
        CHECK(at("10.0.0.200") == "AA" && at("10.0.1.0") == "BB");
    }
    // A failed load keeps the list it had.
    CHECK(!geo.load("/nonexistent/gt3r-geoip.csv") && geo.ranges() == 4);
}

#ifndef _WIN32
// The relay's country list on a reload: read off the calling thread, only when the file is another
// one, and again when a reload comes during a read. A pipe in the file's place holds a read open.
TEST(net_geoip_file_reload) {
    namespace fs = std::filesystem;
    const fs::path dir = test::temp_dir("geoip-reload"), file = dir / "country.csv", next = dir / "next.csv";
    const std::string path = file.string();
    auto write = [](const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; };
    std::vector<std::string> log;
    net::GeoIpFile geo(path, [&](const std::string& s) { log.push_back(s); });
    net::Address ip;
    CHECK(net::resolve("1.0.0.7", 1, ip));
    auto at = [&] { return geo.list().country(ip); };
    auto settle = [&] { // every read done and taken
        for (int i = 0; geo.loading() && i < 10000; ++i) {
            geo.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!geo.loading());
    };
    // A read of the pipe, held open: the descriptor that ends it once written to and closed.
    auto hold = [&](net::GeoIpFile& geo) {
        CHECK(::mkfifo(next.c_str(), 0600) == 0);
        fs::rename(next, file);
        geo.reload();
        int fd = -1;
        for (int i = 0; fd < 0 && i < 10000; ++i) { // opens once the reader has it open
            fd = ::open(path.c_str(), O_WRONLY | O_NONBLOCK);
            if (fd < 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(fd >= 0 && geo.loading());
        return fd;
    };
    auto finish = [](int fd, const std::string& text) {
        CHECK(::write(fd, text.data(), text.size()) == ssize_t(text.size()));
        ::close(fd);
    };
    const std::string from = " ranges from " + path;

    geo.load(); // no file yet
    CHECK(at().empty() && log.back() == "geoip: " + path + " not found (countries show as \"\?\?\")");
    write(file, "1.0.0.0,1.0.0.255,AU\n");
    geo.reload();
    settle();
    CHECK(at() == "AU" && log.size() == 2 && log.back() == "geoip: 1" + from);

    // The same file: nothing to read.
    geo.reload();
    CHECK(!geo.loading() && log.size() == 3 && log.back() == "geoip: 1" + from + " (unchanged)");
    // Another file of the same size and date, moved into place, and one written over in place.
    const auto date = fs::last_write_time(file);
    write(next, "1.0.0.0,1.0.0.255,BR\n");
    fs::last_write_time(next, date);
    fs::rename(next, file);
    geo.reload();
    settle();
    CHECK(at() == "BR" && fs::last_write_time(file) == date);
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // past the file system's clock step
    write(file, "1.0.0.0,1.0.0.255,CN\n");
    fs::last_write_time(file, date);
    geo.reload();
    settle();
    CHECK(at() == "CN");

    // Missing and broken lists keep the one there is, and are tried again at the next reload.
    fs::remove(file);
    geo.reload();
    settle();
    CHECK(at() == "CN" && log.back() == "geoip: " + path + " not found (kept the previous list)");
    write(file, "garbage\n");
    for (int i = 0; i < 2; ++i) {
        log.clear();
        geo.reload();
        settle();
        CHECK(at() == "CN" && log.size() == 1);
        CHECK(log.back() == "geoip: " + path + ": no IP ranges (1 lines unreadable) (kept the previous list)");
    }

    // The old list answers during a read; reloads meanwhile add up to one more look at the file.
    int fd = hold(geo);
    geo.poll();
    CHECK(at() == "CN" && geo.loading());
    write(next, "1.0.0.0,1.0.0.255,FR\n");
    fs::rename(next, file);
    log.clear();
    for (int i = 0; i < 5; ++i) geo.reload();
    CHECK(at() == "CN" && log.empty());
    finish(fd, "1.0.0.0,1.0.0.255,DE\n1.0.1.0,1.0.1.255,DK\n");
    settle();
    CHECK(at() == "FR" && log == (std::vector<std::string>{"geoip: 2" + from, "geoip: 1" + from}));

    // Ending during a read waits for that read.
    std::atomic<bool> ended{false}, ended_early{false};
    std::thread writer;
    {
        net::GeoIpFile other(path, [](const std::string&) {});
        fd = hold(other);
        writer = std::thread([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ended_early = ended.load();
            finish(fd, "1.0.0.0,1.0.0.255,JP\n");
        });
    }
    ended = true;
    writer.join();
    CHECK(!ended_early);
}
#endif

TEST(net_relay_min_online_enforced) {
    // Every request that creates state carries the game's version; below min_online it gets
    // Error(UpdateRequired) with the latest version and the page (after the cookie check).
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.ip_msgs_burst = 1000; // every test host is 127.0.0.1, at one instant
    srv.set_limits(lim);
    use_mailboxes(srv);
    srv.set_versions(versions("0.3.0", "0.2.0", kUrl));
    double t = 1e6;
    auto update_required = [&](SlotHost& h) {
        Bytes b;
        if (!h.reply(net::Rv::Error, &b)) return false;
        net::Rv type;
        net::Reader r(b);
        net::rv_parse(b, type, r);
        if (r.u8_() != u8(net::RvError::UpdateRequired)) return false;
        std::string text = r.str();
        net::GameVersion latest = net::get_version(r);
        std::string url = r.str();
        return r.ok() && text == "update required to play online" && latest.number() == "0.3.0" && url == kUrl;
    };
    u64 token = 100;
    for (const char* v : {"0.1.9", "0.2.0", "0.2.0-dev", "0.2.1", "1.0.0"}) {
        const bool below = !net::meets_minimum(ver(v), ver("0.2.0"));
        SlotHost h(srv), j(srv);
        h.version = j.version = ver(v);
        // Register.
        ++token;
        if (below) {
            h.send(net::Rv::Register, t, [&](net::Writer& w) { net::put_u64(w, token), net::put_endpoints(w, {}); });
            CHECK(update_required(h) && srv.stats().sessions == 0);
            // Without a valid cookie: only a Challenge (the version is checked after it).
            net::Writer w = net::rv_request(net::Rv::Register, 1, h.version);
            net::put_u64(w, token), net::put_endpoints(w, {});
            net::rv_pad(w);
            srv.receive(h.addr, w.data, t);
            CHECK(h.reply(net::Rv::Challenge) && srv.stats().sessions == 0);
            continue;
        }
        CHECK(h.reg(token, t));
        // Lookup and Bind from an outdated player into this session: refused.
        SlotHost old(srv);
        old.version = ver("0.1.0");
        old.send(net::Rv::Lookup, t, [&](net::Writer& w) {
            w.str(h.code), w.u16_(net::kProtocolVersion), net::put_endpoints(w, {});
        });
        CHECK(update_required(old));
        size_t channels = srv.stats().channels;
        old.send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, net::pair_key(token, 1, 2), h.code, token, 1, 2); });
        CHECK(update_required(old) && srv.stats().channels == channels);
        // A current player: Lookup, Bind; the host Reserves.
        CHECK(slot_join(j, h.code, t));
        j.send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, net::pair_key(token, 1, 2), h.code, token, 1, 2); });
        CHECK(j.reply(net::Rv::Bound));
        CHECK(h.reserve(1, t) && h.state == net::RvSlot::Granted);
        h.release(t);
        // An outdated host's Reserve on this session: refused (no slots).
        h.version = ver("0.1.0");
        h.send(net::Rv::Reserve, t, [&](net::Writer& w) { w.str(h.code), net::put_u64(w, h.token), w.u8_(1); });
        CHECK(update_required(h) && srv.stats().links_used == 0);
        // Its keepalive (no new state) still works, and so does refreshing a channel end it holds.
        h.keepalive(t);
        j.version = ver("0.1.0");
        j.send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, net::pair_key(token, 1, 2), h.code, token, 1, 2); });
        CHECK(j.reply(net::Rv::Bound));
    }
    CHECK(srv.stats().outdated == 1 /* register */ + 4 * 3 /* lookup, bind, reserve per session */);
}

TEST(net_relay_versions_reload) {
    // The versions file: parsing and checks.
    net::RelayServer::Versions v = versions("0.1.0", "0.0.0", "");
    CHECK(net::parse_relay_versions("# set-versions.sh\nlatest = 0.3.0\n  min_online=0.2.0  \r\nrelease_url = " +
                                        std::string(kUrl) + "\n\n",
                                    v));
    CHECK(v.latest.number() == "0.3.0" && v.min_online.number() == "0.2.0" && v.release_url == kUrl);
    net::RelayServer::Versions base = versions("0.4.0", "0.4.0", kUrl), w = base;
    CHECK(net::parse_relay_versions("latest = 0.5.0\n", w)); // a key left out keeps its value (the flags)
    CHECK(w.latest.number() == "0.5.0" && w.min_online.number() == "0.4.0" && w.release_url == kUrl);
    for (const char* bad : {"latest = 0.3\n", "lates = 0.3.0\n", "latest 0.3.0\n", "latest = 0.2.0\nmin_online = 0.3.0\n",
                            "release_url = ftp://x\n", "release_url = https://a b\n", "latest = 0.3.0-dev\n"}) {
        std::string err;
        w = base;
        CHECK(!net::parse_relay_versions(bad, w, &err) && !err.empty());
        CHECK(w.latest.number() == "0.4.0"); // unchanged
    }
    CHECK(net::parse_relay_versions("", w)); // empty: the flags (or defaults) stand

    // A reload (set_versions; gt3r-relay does it on SIGHUP) keeps sessions and channels; only new
    // state is gated by the new min_online.
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    SlotHost h(srv), j(srv);
    h.version = j.version = ver("0.1.0");
    CHECK(h.reg(7, t));
    j.send(net::Rv::Bind, t, [&](net::Writer& w2) { fill_bind(w2, net::pair_key(7, 1, 2), h.code, 7, 1, 2); });
    CHECK(j.reply(net::Rv::Bound));
    srv.set_versions(versions("0.2.0", "0.2.0", kUrl));
    CHECK(srv.stats().sessions == 1 && srv.stats().channels == 1);
    h.keepalive(t + 30000);
    srv.tick(t + 59000);
    CHECK(srv.stats().sessions == 1); // kept alive
    SlotHost late(srv);
    late.version = ver("0.1.0");
    CHECK(!late.reg(8, t) && srv.stats().sessions == 1);
    late.version = ver("0.2.0");
    CHECK(late.reg(8, t) && srv.stats().sessions == 2);
    // Back to unconfigured: everything is allowed again.
    srv.set_versions({});
    late.version = ver("0.0.1");
    CHECK(late.reg(9, t) && srv.stats().sessions == 3);
}

TEST(net_relay_unconfigured_allows_all) {
    net::RelayServer srv;
    use_mailboxes(srv);
    double t = 1e6;
    u64 token = 500;
    for (const char* v : {"0.0.0", "0.0.1", "0.1.0", "9.9.9"}) {
        SlotHost h(srv), j(srv);
        h.version = j.version = net::parse_game_version(v).value_or(net::GameVersion{});
        CHECK(h.reg(++token, t));
        CHECK(slot_join(j, h.code, t));
        CHECK(h.reserve(1, t) && h.state == net::RvSlot::Granted);
        h.release(t);
    }
    CHECK(srv.stats().outdated == 0);
}

TEST(net_relay_same_line_join) {
    // A player joins only a host of the same x.y. Older: told to update (UpdateRequired when the
    // host has the latest line, else Denied with both versions); newer: Denied, the host must update.
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.ip_msgs_burst = 1000; // every test host is 127.0.0.1, at one instant
    srv.set_limits(lim);
    use_mailboxes(srv);
    srv.set_versions(versions("0.9.2", "0.8.0", kUrl));
    double t = 1e6;
    auto error = [&](SlotHost& p, u8* code, std::string* text) {
        Bytes b;
        if (!p.reply(net::Rv::Error, &b)) return false;
        net::Rv type;
        net::Reader r(b);
        net::rv_parse(b, type, r);
        *code = r.u8_();
        *text = r.str();
        return r.ok();
    };
    auto lookup = [&](SlotHost& p, const std::string& code) {
        p.send(net::Rv::Lookup, t, [&](net::Writer& w) { w.str(code), w.u16_(net::kProtocolVersion), net::put_endpoints(w, {}); });
    };
    SlotHost h(srv), old_host(srv);
    h.version = ver("0.9.1");
    CHECK(h.reg(200, t));
    old_host.version = ver("0.8.3"); // an older line still hosts: min_online is 0.8.0
    CHECK(old_host.reg(201, t));
    // The same line, any patch: joins.
    for (const char* v : {"0.9.0", "0.9.1", "0.9.2", "0.9.7"}) {
        SlotHost j(srv);
        j.version = ver(v);
        lookup(j, h.code);
        CHECK(j.reply(net::Rv::HostInfo));
    }
    SlotHost j8(srv);
    j8.version = ver("0.8.0");
    lookup(j8, old_host.code);
    CHECK(j8.reply(net::Rv::HostInfo));
    CHECK(srv.stats().other_line == 0);
    u8 code = 0;
    std::string text;
    // Older than a host on the latest line: the update dialog (the latest release).
    lookup(j8, h.code);
    CHECK(error(j8, &code, &text) && code == u8(net::RvError::UpdateRequired) && text == "update required to play online");
    // Older than a host that is not on the latest line: both versions (updating to the latest would not match it).
    srv.set_versions(versions("0.10.0", "0.8.0", kUrl));
    lookup(j8, h.code);
    CHECK(error(j8, &code, &text) && code == u8(net::RvError::Denied) &&
          text == "the host has version 0.9.1 (you have 0.8.0): update to join");
    // Newer than the host: the host must update.
    SlotHost j10(srv);
    j10.version = ver("0.10.0");
    lookup(j10, h.code);
    CHECK(error(j10, &code, &text) && code == u8(net::RvError::Denied) &&
          text == "the host has version 0.9.1 (you have 0.10.0): the host needs to update");
    lookup(j10, old_host.code);
    CHECK(error(j10, &code, &text) && code == u8(net::RvError::Denied));
    CHECK(srv.stats().other_line == 4 && srv.stats().outdated == 1 && srv.stats().pending == 5);
    // Another game: its tag's versions decide, the same way.
    SlotHost gh(srv), gj(srv);
    gh.version = gj.version = ver("0.9.1"); // the engine's (the header): not what counts
    gh.tag = net::GameTag{"example", ver("0.1.0")};
    CHECK(gh.reg(202, t));
    gj.tag = net::GameTag{"example", ver("0.2.0")};
    lookup(gj, gh.code);
    CHECK(error(gj, &code, &text) && code == u8(net::RvError::Denied) &&
          text == "the host has version 0.1.0 (you have 0.2.0): the host needs to update");
    gj.tag = net::GameTag{"example", ver("0.1.4")};
    lookup(gj, gh.code);
    CHECK(gj.reply(net::Rv::HostInfo));
    CHECK(srv.stats().other_line == 4 && srv.stats().games[net::RelayServer::kUnlisted].other_line == 1);
}

TEST(net_relay_same_line_client) {
    // The game's side: an older line's player gets the update dialog; a newer one gets the reason.
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    srv.set_versions(versions("0.9.0", "0.8.0", kUrl));
    std::string server = "127.0.0.1:" + std::to_string(srv.port());
    net::Session h;
    h.set_game_version(ver("0.9.0"));
    CHECK(h.host_via(server, "H", "a", 0));
    CHECK(pump_rv(srv, {&h}, [&] { return !h.code().empty(); }));
    for (const char* v : {"0.8.4", "0.10.0", "0.9.3"}) {
        net::Session j;
        j.set_game_version(ver(v));
        CHECK(j.join_code(server, h.code(), "J", "b", 0));
        std::vector<net::Event> ev;
        CHECK(pump_rv(srv, {&h, &j}, [&] {
            for (auto& e : drain(j)) ev.push_back(e);
            return has(ev, net::Event::Kind::Disconnected) || has(ev, net::Event::Kind::Joined);
        }));
        std::string text;
        for (const net::Event& e : ev)
            if (e.kind == net::Event::Kind::Disconnected) text = e.text;
        if (std::string(v) == "0.8.4") {
            CHECK(j.update_required() && text == "update required to play online: version 0.9.0");
        } else if (std::string(v) == "0.10.0") {
            CHECK(!j.update_required() && text == "the host has version 0.9.0 (you have 0.10.0): the host needs to update");
        } else {
            CHECK(has(ev, net::Event::Kind::Joined) && !j.update_required());
        }
        j.close();
        pump_rv(srv, {&h}, [&] { return h.players().size() == 1; });
    }
}

TEST(net_relay_update_required_client) {
    // The game below the relay's min_online: hosting and joining end at once with the reason,
    // and the session remembers the latest version and the page for the lobby.
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    srv.set_versions(versions("0.3.0", "0.3.0", kUrl));
    std::string server = "127.0.0.1:" + std::to_string(srv.port());
    for (bool hosting : {true, false}) {
        net::Session s;
        s.set_game_version(ver("0.2.0"));
        CHECK(hosting ? s.host_via(server, "H", "a", 0) : s.join_code(server, "ABCD2345", "J", "b", 0));
        std::vector<net::Event> ev;
        CHECK(pump_rv(srv, {&s}, [&] {
            for (auto& e : drain(s)) ev.push_back(e);
            return has(ev, net::Event::Kind::Disconnected) || has(ev, net::Event::Kind::Rejected);
        }));
        CHECK(!s.active() && s.update_required());
        if (s.update_required()) CHECK(s.update_required()->latest.number() == "0.3.0" && s.update_required()->url == kUrl);
        for (const net::Event& e : ev)
            if (e.kind == net::Event::Kind::Disconnected || e.kind == net::Event::Kind::Rejected)
                CHECK(e.text == "update required to play online: version 0.3.0");
    }
    // Up to date: hosting works (and a new start forgets the old refusal).
    net::Session h;
    h.set_game_version(ver("0.3.0-dev"));
    CHECK(h.host_via(server, "H", "a", 0));
    CHECK(pump_rv(srv, {&h}, [&] { return !h.code().empty(); }) && !h.update_required());
    // An outdated player cannot join it.
    net::Session j;
    j.set_game_version(ver("0.2.9"));
    CHECK(j.join_code(server, h.code(), "J", "b", 0));
    std::vector<net::Event> ev;
    CHECK(pump_rv(srv, {&h, &j}, [&] {
        for (auto& e : drain(j)) ev.push_back(e);
        return has(ev, net::Event::Kind::Disconnected);
    }));
    CHECK(j.update_required() && h.players().size() == 1);
}

TEST(net_relay_update_required_at_race_start) {
    // A lobby made before the relay raised min_online: it keeps running, but its race cannot
    // reserve link slots: the host hears why (a Queue event) and stays in the lobby.
    RvParty p;
    if (!p.start(true)) SKIP("no UDP sockets here"); // c1 through the relay: the race needs slots
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.relay_links_needed() > 0; }));
    net::GameVersion next = net::this_game_version();
    next.suffix.clear();
    ++next.minor;
    net::RelayServer::Versions v;
    v.latest = v.min_online = next;
    v.release_url = kUrl;
    p.srv.set_versions(v); // as a SIGHUP reload would
    p.c1.set_ready(true), p.c2.set_ready(true);
    CHECK(pump_rv(p.srv, p.all(), [&] { return p.host.all_ready(); }));
    drain(p.host);
    p.host.load();
    std::vector<net::Event> eh;
    CHECK(pump_rv(p.srv, p.all(), [&] {
        for (auto& e : drain(p.host)) eh.push_back(e);
        return has(eh, net::Event::Kind::Queue);
    }));
    CHECK(!has(eh, net::Event::Kind::Load) && p.host.active() && p.host.in_lobby() && !p.host.relay_wait().waiting);
    CHECK(p.host.update_required() && p.host.update_required()->latest.number() == next.number());
    CHECK(p.srv.stats().links_used == 0 && p.srv.stats().sessions == 1);
}

TEST(net_version_check_roundtrip) {
    // The game's background check against a relay on loopback (real time: the check never waits
    // on the test clock).
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    srv.set_versions(versions("0.3.0", "0.2.0", kUrl));
    net::VersionCheck check;
    CHECK(!check.running() && !check.take());
    check.start("127.0.0.1:" + std::to_string(srv.port()), ver("0.2.0"), net::RvPlatform::Linux);
    std::optional<net::VersionCheck::Result> r;
    CHECK(settle([&] {
        srv.step(1);
        r = check.take();
        return r.has_value();
    }));
    CHECK(r && r->answered && r->latest.number() == "0.3.0" && r->min_online.number() == "0.2.0" && r->url == kUrl);
    CHECK(!check.take()); // once
    CHECK(srv.stats().version_queries >= 1 && srv.stats().queries_by_platform[int(net::RvPlatform::Linux)] >= 1);
    // Nobody answers: it gives up after its time-out with a reason.
    net::UdpSocket silent;
    CHECK(silent.open(0));
    check.start("127.0.0.1:" + std::to_string(silent.local_port()), ver("0.2.0"), net::RvPlatform::Linux, 300);
    CHECK(settle([&] { return (r = check.take()).has_value(); }, 5000));
    CHECK(r && !r->answered && r->error.find("no answer") != std::string::npos);
    u8 buf[512];
    net::Address from;
    size_t n = 0, got = 0;
    while ((n = silent.recv_from(from, buf, sizeof buf))) { // padded queries
        ++got;
        CHECK(n == net::kVersionQuerySize);
    }
    CHECK(got >= 1 && got <= 3);
}

// --- other games on one relay (docs/dev/ONLINE.md "Other games on one relay") ----------

namespace {

net::GameTag game_tag(const char* id, const char* version) { return {id, ver(version)}; }

Bytes tagged_query(const net::GameTag& tag, size_t pad = net::kTaggedVersionQuerySize) {
    net::Writer w = net::rv_request(net::Rv::VersionQuery, 0, ver("0.1.0"));
    w.u8_(u8(net::RvPlatform::Linux));
    net::put_game_tag(w, tag);
    net::rv_pad(w, pad);
    return w.data;
}

} // namespace

TEST(net_game_tag_wire) {
    CHECK(net::valid_game_id("other") && net::valid_game_id("a.b_c-9") && net::valid_game_id(std::string(net::kMaxGameId, 'x')));
    for (const char* bad : {"", "Other", "o ther", "o/t", "\xc3\xa9"}) CHECK(!net::valid_game_id(bad));
    CHECK(!net::valid_game_id(std::string(net::kMaxGameId + 1, 'x')));
    net::Writer w;
    net::put_game_tag(w, game_tag("other", "1.2.3"));
    net::Reader r(w.data);
    std::optional<net::GameTag> t = net::get_game_tag(r);
    CHECK(t && t->id == "other" && t->version.number() == "1.2.3");
    CHECK(r.remaining() == w.data.size()); // the reader passed in does not move
    // The padding (an empty id), the end of the datagram, a cut or invalid tag: none.
    Bytes zeros(16, 0);
    CHECK(!net::get_game_tag(net::Reader(zeros)) && !net::get_game_tag(net::Reader(ByteSpan{})));
    Bytes cut(w.data.begin(), w.data.end() - 1);
    CHECK(!net::get_game_tag(net::Reader(cut)));
    net::Writer bad;
    net::put_game_tag(bad, game_tag("Other", "1.0.0"));
    CHECK(!net::get_game_tag(net::Reader(bad.data)));
    // The tagged query's padding leaves room for the longest answer with the id.
    CHECK(net::kRvHeader + 12 + 1 + net::kMaxReleaseUrl + 1 + net::kMaxGameId <= net::kTaggedVersionQuerySize);
}

TEST(net_relay_versions_per_game) {
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.ip_msgs_burst = 1000; // every test host is 127.0.0.1, at one instant
    srv.set_limits(lim);
    use_mailboxes(srv);
    net::RelayServer::Versions v = versions("0.9.0", "0.9.0", kUrl);
    v.games["other"] = versions("0.2.0", "0.1.0", "https://example.org/other/releases/latest").main();
    CHECK(net::check_relay_versions(v));
    srv.set_versions(v);
    double t = 1e6;
    SlotHost q(srv);
    auto info = [&](const Bytes& query, net::GameVersion* latest, net::GameVersion* min_online, std::string* url,
                    std::string* echo) {
        g_mail[q.addr.to_string()].clear();
        srv.receive(q.addr, query, t);
        Bytes a;
        if (!q.reply(net::Rv::VersionInfo, &a) || a.size() > query.size()) return false;
        net::Rv type;
        net::Reader r(a);
        net::rv_parse(a, type, r);
        *latest = net::get_version(r), *min_online = net::get_version(r), *url = r.str();
        *echo = r.remaining() ? r.str() : "";
        return r.ok();
    };
    net::GameVersion latest, min_online;
    std::string url, echo;
    // Untagged: the main game's, as before (no id after the page).
    CHECK(info(version_query(ver("0.1.0"), net::RvPlatform::Linux), &latest, &min_online, &url, &echo));
    CHECK(latest.number() == "0.9.0" && min_online.number() == "0.9.0" && url == kUrl && echo.empty());
    // Tagged: that game's, with its id.
    CHECK(info(tagged_query(game_tag("other", "0.1.0")), &latest, &min_online, &url, &echo));
    CHECK(latest.number() == "0.2.0" && min_online.number() == "0.1.0" && url == "https://example.org/other/releases/latest" &&
          echo == "other");
    // A game the relay does not list: none (0.0.0 / 0.0.0 / no page), with its id.
    CHECK(info(tagged_query(game_tag("unknown", "0.1.0")), &latest, &min_online, &url, &echo));
    CHECK(!latest.known() && !min_online.known() && url.empty() && echo == "unknown");
    // The longest page and id: a query padded only to the untagged size gets nothing (the reply would be larger), one padded
    // to the tagged size its answer.
    const std::string longest_id(net::kMaxGameId, 'x');
    net::RelayServer::Versions longest = v;
    longest.games[longest_id] = versions("0.2.0", "0.1.0", "").main();
    longest.games[longest_id].release_url = "https://" + std::string(net::kMaxReleaseUrl - 8, 'a');
    CHECK(net::check_relay_versions(longest));
    srv.set_versions(longest);
    g_mail[q.addr.to_string()].clear();
    srv.receive(q.addr, tagged_query({longest_id, ver("0.1.0")}, net::kVersionQuerySize), t);
    CHECK(!q.reply(net::Rv::VersionInfo));
    CHECK(info(tagged_query({longest_id, ver("0.1.0")}), &latest, &min_online, &url, &echo) && echo == longest_id);
    srv.set_versions(v);

    // Enforcement: a tagged request is held to its game's min_online by the tag's version; the header's does not count.
    auto refused_with = [&](SlotHost& h, const char* want_latest) {
        Bytes b;
        if (!h.reply(net::Rv::Error, &b)) return false;
        net::Rv type;
        net::Reader r(b);
        net::rv_parse(b, type, r);
        if (r.u8_() != u8(net::RvError::UpdateRequired)) return false;
        r.str();
        return net::get_version(r).number() == want_latest && r.ok();
    };
    u64 token = 500;
    {
        SlotHost h(srv); // the main game's version in the header, its own game's below that game's minimum
        h.version = ver("0.9.0"), h.tag = game_tag("other", "0.0.9");
        h.send(net::Rv::Register, t, [&](net::Writer& w) { net::put_u64(w, ++token), net::put_endpoints(w, {}); });
        CHECK(refused_with(h, "0.2.0") && srv.stats().sessions == 0);
    }
    SlotHost h(srv), j(srv), old(srv), main_old(srv), stranger(srv);
    h.version = j.version = old.version = ver("0.1.0"); // below the main game's 0.9.0
    h.tag = j.tag = game_tag("other", "0.1.0");
    CHECK(h.reg(++token, t)); // its own game's minimum met
    CHECK(srv.stats().sessions == 1);
    CHECK(slot_join(j, h.code, t));
    j.send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, net::pair_key(h.token, 1, 2), h.code, h.token, 1, 2); });
    CHECK(j.reply(net::Rv::Bound));
    CHECK(h.reserve(1, t) && h.state == net::RvSlot::Granted);
    h.release(t);
    old.tag = game_tag("other", "0.0.1");
    old.send(net::Rv::Lookup, t, [&](net::Writer& w) { w.str(h.code), w.u16_(net::kProtocolVersion), net::put_endpoints(w, {}); });
    CHECK(refused_with(old, "0.2.0"));
    old.send(net::Rv::Bind, t, [&](net::Writer& w) { fill_bind(w, net::pair_key(h.token, 1, 3), h.code, h.token, 1, 3); });
    CHECK(refused_with(old, "0.2.0"));
    // Untagged, the same header version is the main game's and below its minimum.
    main_old.version = ver("0.1.0");
    main_old.send(net::Rv::Lookup, t, [&](net::Writer& w) { w.str(h.code), w.u16_(net::kProtocolVersion), net::put_endpoints(w, {}); });
    CHECK(refused_with(main_old, "0.9.0"));
    // A game the relay does not list: every version may play.
    stranger.version = ver("0.0.1"), stranger.tag = game_tag("unknown", "0.0.1");
    CHECK(stranger.reg(++token, t));
    // A reload that drops the game: its requests have no minimum, the main game's stays.
    srv.set_versions(versions("0.9.0", "0.9.0", kUrl));
    SlotHost old_host(srv);
    old_host.version = ver("0.1.0"), old_host.tag = game_tag("other", "0.0.1");
    CHECK(old_host.reg(++token, t));
    CHECK(slot_join(old, old_host.code, t));
    // (still only into a host of its own x.y: net_relay_same_line_join)
    old.send(net::Rv::Lookup, t, [&](net::Writer& w) { w.str(h.code), w.u16_(net::kProtocolVersion), net::put_endpoints(w, {}); });
    CHECK(old.reply(net::Rv::Error) && srv.stats().games[net::RelayServer::kUnlisted].other_line == 1);
}

TEST(net_relay_sessions_per_game) {
    // A code is found only by players of the game that registered it (like an unknown code for the others: a refusal
    // tells nothing); counts are kept per game, the main game's as before.
    net::RelayServer srv;
    net::RelayServer::Limits lim;
    lim.ip_msgs_burst = 1000;
    srv.set_limits(lim);
    use_mailboxes(srv);
    net::RelayServer::Versions v = versions("0.9.0", "0.0.0", kUrl);
    v.games["other"] = versions("0.1.0", "0.0.0", "").main();
    srv.set_versions(v);
    double t = 1e6;
    u64 token = 900;
    auto lookup = [&](SlotHost& who, const std::string& code) { return slot_join(who, code, t); };
    SlotHost main_host(srv), other_host(srv), main_player(srv), other_player(srv), third_player(srv), stranger_host(srv);
    for (SlotHost* h : {&main_host, &other_host, &main_player, &other_player, &third_player, &stranger_host}) h->version = ver("0.9.0");
    other_host.tag = other_player.tag = game_tag("other", "0.1.0");
    third_player.tag = game_tag("third", "1.0.0");
    stranger_host.tag = game_tag("third", "1.0.0");
    CHECK(main_host.reg(++token, t) && other_host.reg(++token, t) && stranger_host.reg(++token, t));
    // The main game's code: its own players only (a client from before game tags is the main game's).
    CHECK(lookup(main_player, main_host.code));
    CHECK(!lookup(other_player, main_host.code) && !lookup(third_player, main_host.code));
    // Another game's code: that game's players only.
    CHECK(lookup(other_player, other_host.code));
    CHECK(!lookup(main_player, other_host.code) && !lookup(third_player, other_host.code));
    CHECK(lookup(third_player, stranger_host.code));
    // The refusal is the unknown code's.
    {
        Bytes b;
        main_player.send(net::Rv::Lookup, t, [&](net::Writer& w) { w.str(other_host.code), w.u16_(net::kProtocolVersion), net::put_endpoints(w, {}); });
        CHECK(main_player.reply(net::Rv::Error, &b));
        net::Rv type;
        net::Reader r(b);
        net::rv_parse(b, type, r);
        CHECK(r.u8_() == u8(net::RvError::NotFound) && r.str() == "no session with that code");
    }
    // Counts: sessions of every game first, then each listed game's own and the unlisted ones together.
    srv.receive(main_player.addr, version_query(ver("0.9.0"), net::RvPlatform::MacOS), t);
    srv.receive(other_player.addr, tagged_query(game_tag("other", "0.1.0")), t);
    srv.receive(other_player.addr, tagged_query(game_tag("other", "0.1.0")), t);
    srv.receive(third_player.addr, tagged_query(game_tag("made.up", "0.1.0")), t);
    net::RelayServer::Stats st = srv.stats();
    CHECK(st.sessions == 3 && st.version_queries == 1 && st.queries_by_platform[int(net::RvPlatform::MacOS)] == 1);
    CHECK(st.games.size() == 2 && st.games["other"].sessions == 1 && st.games["other"].version_queries == 2);
    CHECK(st.games[net::RelayServer::kUnlisted].sessions == 1 && st.games[net::RelayServer::kUnlisted].version_queries == 1);
}

TEST(net_relay_versions_file_games) {
    net::RelayServer::Versions v = versions("0.1.0", "0.0.0", ""); // the flags
    v.games["stale"] = versions("9.0.0", "9.0.0", "").main();
    CHECK(net::parse_relay_versions("latest = 0.9.0\nmin_online = 0.9.0\nrelease_url = https://e.org/a\n"
                                    "\n[other]\nlatest = 0.2.0\n min_online = 0.1.0 \nrelease_url = https://e.org/b/{asset}\n"
                                    "[third.game]\nlatest = 1.0.0\n",
                                    v));
    CHECK(v.latest.number() == "0.9.0" && v.min_online.number() == "0.9.0" && v.release_url == "https://e.org/a");
    CHECK(v.games.size() == 2 && !v.games.count("stale")); // the file's alone
    CHECK(v.games["other"].latest.number() == "0.2.0" && v.games["other"].min_online.number() == "0.1.0" &&
          v.games["other"].release_url == "https://e.org/b/{asset}");
    CHECK(v.games["third.game"].latest.number() == "1.0.0" && !v.games["third.game"].min_online.known() &&
          v.games["third.game"].release_url.empty()); // a game's keys left out: none (not the main game's)
    // A file without games leaves none; keys before the first [id] are the main game's.
    CHECK(net::parse_relay_versions("latest = 0.9.1\n", v) && v.games.empty() && v.latest.number() == "0.9.1");
    net::RelayServer::Versions w = v;
    std::string err;
    for (const char* bad : {"[Other]\n", "[o ther]\n", "[]\n", "[other\n", "[other]\n[other]\n",
                            "[other]\nlatest = 0.1.0\nmin_online = 0.2.0\n", "[other]\nrelease_url = ftp://x\n",
                            "[other]\ncolor = red\n"}) {
        err.clear();
        CHECK(!net::parse_relay_versions(bad, w, &err) && !err.empty());
        CHECK(w.latest.number() == v.latest.number() && w.games.empty()); // unchanged
    }
    CHECK(net::parse_relay_versions("[other]\nlatest = 0.1.0\nmin_online = 0.2.0\n", w, &err) == false &&
          err.find("[other]") != std::string::npos);
}

TEST(net_version_check_game_tag) {
    // A check with a game tag: that game's versions; a relay that answers without the id (one
    // without games: tested by answering untagged here) counts as no answer.
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    net::RelayServer::Versions v = versions("0.9.0", "0.9.0", kUrl);
    v.games["other"] = versions("0.2.0", "0.1.0", "https://example.org/other").main();
    srv.set_versions(v);
    const std::string server = "127.0.0.1:" + std::to_string(srv.port());
    auto run = [&](std::optional<net::GameTag> tag) {
        net::VersionCheck check;
        check.start(server, ver("0.1.0"), net::RvPlatform::MacOS, 3000, tag);
        std::optional<net::VersionCheck::Result> r;
        CHECK(settle([&] {
            srv.step(1);
            return (r = check.take()).has_value();
        }));
        return r.value_or(net::VersionCheck::Result{});
    };
    net::VersionCheck::Result r = run(game_tag("other", "0.1.0"));
    CHECK(r.answered && r.latest.number() == "0.2.0" && r.min_online.number() == "0.1.0" && r.url == "https://example.org/other");
    r = run(game_tag("unknown", "0.1.0"));
    CHECK(r.answered && !r.latest.known() && !r.min_online.known() && r.url.empty());
    r = run(std::nullopt);
    CHECK(r.answered && r.latest.number() == "0.9.0");
    // A relay without games (an answer with no id): no answer for the tagged game.
    net::UdpSocket fake;
    CHECK(fake.open(0));
    net::VersionCheck check;
    check.start("127.0.0.1:" + std::to_string(fake.local_port()), ver("0.1.0"), net::RvPlatform::MacOS, 3000, game_tag("other", "0.1.0"));
    std::optional<net::VersionCheck::Result> res;
    CHECK(settle([&] {
        u8 buf[512];
        net::Address from;
        while (size_t n = fake.recv_from(from, buf, sizeof buf)) {
            CHECK(n == net::kTaggedVersionQuerySize);
            net::Writer a = net::rv_begin(net::Rv::VersionInfo);
            net::put_version(a, ver("0.9.0")), net::put_version(a, ver("0.9.0")), a.str(kUrl);
            fake.send_to(from, a.data);
        }
        return (res = check.take()).has_value();
    }));
    CHECK(res && !res->answered && !res->latest.known() && res->error.find("no versions for this game") != std::string::npos);
}

TEST(net_session_game_tag) {
    // A session with a game tag: the relay holds it to its game's versions, its header carries the
    // engine's version (what a relay without games checks).
    FakeClock clock;
    net::RelayServer srv;
    if (!srv.open(0)) SKIP("no UDP sockets here");
    net::GameVersion above = net::this_game_version();
    above.suffix.clear();
    ++above.major;
    net::RelayServer::Versions v;
    v.latest = v.min_online = above; // the main game: this build is too old
    v.release_url = kUrl;
    v.games["other"] = versions("0.2.0", "0.2.0", "https://example.org/other").main();
    srv.set_versions(v);
    std::string server = "127.0.0.1:" + std::to_string(srv.port());
    {
        net::Session s; // untagged: refused
        CHECK(s.host_via(server, "H", "a", 0));
        CHECK(pump_rv(srv, {&s}, [&] { return s.update_required().has_value(); }));
    }
    {
        net::Session s; // tagged, below its game's minimum: refused with that game's release
        s.set_game_tag(game_tag("other", "0.1.0"));
        CHECK(s.host_via(server, "H", "a", 0));
        CHECK(pump_rv(srv, {&s}, [&] { return s.update_required().has_value(); }));
        CHECK(s.update_required()->latest.number() == "0.2.0" && s.update_required()->url == "https://example.org/other");
    }
    net::Session h, j; // tagged and current: host and join
    h.set_game_version(ver("0.2.0")), j.set_game_version(ver("0.2.0"));
    h.set_game_tag(game_tag("other", "0.2.0")), j.set_game_tag(game_tag("other", "0.2.0"));
    CHECK(h.host_via(server, "H", "a", 0));
    CHECK(pump_rv(srv, {&h}, [&] { return !h.code().empty(); }) && !h.update_required());
    CHECK(j.join_code(server, h.code(), "J", "b", 0));
    CHECK(pump_rv(srv, {&h, &j}, [&] { return h.players().size() == 2; }) && !j.update_required());
    // A relay that does not read the tag (here: one it cannot read) judges the header: the engine's version, not the game's.
    srv.set_versions(versions(net::this_game_version().number().c_str(), net::this_game_version().number().c_str(), kUrl));
    net::Session k;
    k.set_game_version(ver("0.0.1"));
    k.set_game_tag(game_tag("Not Read", "0.0.1"));
    CHECK(k.host_via(server, "K", "a", 0));
    CHECK(pump_rv(srv, {&k}, [&] { return !k.code().empty(); }) && !k.update_required());
}

TEST(net_direct_ip_needs_same_version) {
    // Host / Join by address (no relay to check versions): the same release only, with a message
    // that says who must update. A suffix does not matter.
    FakeClock clock;
    struct Case {
        const char *host, *joiner;
        bool joins;
        const char* says;
    };
    for (const Case& c : {Case{"0.2.0", "0.1.0", false, "update required: the host has version 0.2.0 (you have 0.1.0)"},
                          Case{"0.2.0", "0.3.0", false, "the host has an older version (0.2.0, you have 0.3.0): the host needs to update"},
                          Case{"0.2.0", "0.2.0-dev", true, ""}}) {
        net::Session h, j;
        h.set_game_version(ver(c.host));
        j.set_game_version(ver(c.joiner));
        if (!h.host(0, "H", "a", 0)) SKIP("no UDP sockets here");
        CHECK(j.join("127.0.0.1:" + std::to_string(h.port()), "J", "b", 0));
        std::vector<net::Event> ev;
        CHECK(pump({&h, &j}, [&] {
            for (auto& e : drain(j)) ev.push_back(e);
            return has(ev, net::Event::Kind::Joined) || has(ev, net::Event::Kind::Rejected);
        }));
        CHECK(has(ev, net::Event::Kind::Joined) == c.joins);
        for (const net::Event& e : ev)
            if (e.kind == net::Event::Kind::Rejected) CHECK(e.text == c.says);
    }
    // The joiner checks too: a host that does not send its version (older games) is refused.
    CHECK(net::version_mismatch(ver("0.2.0"), net::GameVersion{}).find("host needs to update") != std::string::npos);
}

TEST(net_update_prompt_rules) {
    using P = net::UpdatePrompt;
    const net::GameVersion none{};
    // Which dialog: Required below min_online, else Available when a newer release exists.
    CHECK(net::update_prompt(ver("0.1.0"), ver("0.2.0"), ver("0.2.0")) == P::Required);
    CHECK(net::update_prompt(ver("0.1.0"), ver("0.2.0"), none) == P::Available);
    CHECK(net::update_prompt(ver("0.2.0"), ver("0.2.0"), ver("0.2.0")) == P::None);
    CHECK(net::update_prompt(ver("0.2.0-dev"), ver("0.2.0"), ver("0.2.0")) == P::Available); // plays, but older
    CHECK(net::update_prompt(ver("0.1.0"), none, none) == P::None);                         // nothing known
    CHECK(net::prompt_version(ver("0.3.0"), ver("0.2.0")).number() == "0.3.0");
    CHECK(net::prompt_version(none, ver("0.2.0")).number() == "0.2.0");
    // At startup: once per release. Later on 0.2.0 hides 0.2.0, not 0.2.1; nothing to show, nothing shown.
    CHECK(net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), none, none));
    CHECK(!net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), none, ver("0.2.0")));
    CHECK(net::show_startup_prompt(ver("0.1.0"), ver("0.2.1"), none, ver("0.2.0")));
    CHECK(!net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), ver("0.2.0"), ver("0.3.0"))); // dismissed a newer one
    CHECK(net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), ver("0.2.0"), ver("0.1.5")));   // required, not dismissed
    CHECK(!net::show_startup_prompt(ver("0.2.0"), ver("0.2.0"), none, none));                  // up to date
    CHECK(!net::show_startup_prompt(ver("0.1.0"), none, none, none));
    // Under a launcher that installs updates (RECOMPLAUNCHER=1): only Required, at startup too.
    CHECK(net::update_prompt(ver("0.1.0"), ver("0.2.0"), ver("0.2.0"), true) == P::Required);
    CHECK(net::update_prompt(ver("0.1.0"), ver("0.2.0"), none, true) == P::None);
    CHECK(net::update_prompt(ver("0.1.0"), ver("0.3.0"), ver("0.1.0"), true) == P::None); // newer, not required
    CHECK(net::update_prompt(ver("0.2.0-dev"), ver("0.2.0"), ver("0.2.0"), true) == P::None);
    CHECK(!net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), none, none, true));
    CHECK(net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), ver("0.2.0"), none, true));
    CHECK(!net::show_startup_prompt(ver("0.1.0"), ver("0.2.0"), ver("0.2.0"), ver("0.2.0"), true)); // OK: once
    CHECK(net::show_startup_prompt(ver("0.1.0"), ver("0.2.1"), ver("0.2.1"), ver("0.2.0"), true));
}

TEST(net_release_asset_per_platform) {
    using A = net::CpuArch;
    using P = net::RvPlatform;
    CHECK(net::release_asset(P::Windows, A::X64) == "gt3r-windows-x64.zip");
    CHECK(net::release_asset(P::Windows, A::X64, true) == "gt3r-windows-x64-vr.zip"); // the VR build
    CHECK(net::release_asset(P::Windows, A::Arm64, true).empty());
    CHECK(net::release_asset(P::Windows, A::Arm64).empty()); // no Windows arm64 package
    CHECK(net::release_asset(P::Windows, A::Other).empty());
    CHECK(net::release_asset(P::MacOS, A::Arm64) == "gt3r-macos-arm64.zip");
    CHECK(net::release_asset(P::MacOS, A::X64).empty()); // no Intel package
    CHECK(net::release_asset(P::MacOS, A::Other).empty());
    CHECK(net::release_asset(P::Linux, A::X64) == "gt3r-linux-x86_64.tar.gz");
    CHECK(net::release_asset(P::Linux, A::Arm64).empty()); // no flat arm64 package
    CHECK(net::release_asset(P::Linux, A::Arm64, true) == "gt3r-linux-arm64-vr.AppImage"); // the VR build (flat too)
    CHECK(net::release_asset(P::Linux, A::Other).empty());
    CHECK(net::release_asset(P::Android, A::Arm64) == "gt3r-android.apk");
    CHECK(net::release_asset(P::Android, A::X64) == "gt3r-android.apk"); // one APK for both ABIs
    CHECK(net::release_asset(P::Android, A::Other).empty());
    CHECK(net::release_asset(P::Android, A::Arm64, true) == "gt3r-quest.apk"); // the VR build
    CHECK(net::release_asset(P::Android, A::X64, true).empty());
    CHECK(net::release_asset(P::Other, A::Arm64).empty()); // iOS and anything else
    CHECK(net::release_asset(P::Unknown, A::X64).empty());
#if defined(__APPLE__) && defined(__aarch64__)
    CHECK(net::this_release_asset() == "gt3r-macos-arm64.zip");
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#if GT3R_XR
    CHECK(net::this_release_asset() == "gt3r-windows-x64-vr.zip");
#else
    CHECK(net::this_release_asset() == "gt3r-windows-x64.zip");
#endif
#elif defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)
    CHECK(net::this_release_asset() == "gt3r-linux-x86_64.tar.gz");
#elif defined(__linux__) && !defined(__ANDROID__) && defined(__aarch64__) && GT3R_XR
    CHECK(net::this_release_asset() == "gt3r-linux-arm64-vr.AppImage");
#endif
}

TEST(net_update_links) {
    const std::string gh = "https://github.com/o/r/releases/latest/download/{asset}";
    net::UpdateLinks l = net::update_links(gh, "gt3r-windows-x64.zip");
    CHECK(l.download == "https://github.com/o/r/releases/latest/download/gt3r-windows-x64.zip");
    CHECK(l.notes == "https://github.com/o/r/releases/latest");
    l = net::update_links(gh, ""); // no package for this platform: the release page
    CHECK(l.download == "https://github.com/o/r/releases/latest" && l.notes == l.download);
    l = net::update_links("https://example.org/gt3r/releases", "gt3r-android.apk"); // no placeholder: the page
    CHECK(l.download == "https://example.org/gt3r/releases" && l.notes == l.download);
    l = net::update_links("https://example.org/files/{asset}", "gt3r-android.apk"); // not GitHub's layout
    CHECK(l.download == "https://example.org/files/gt3r-android.apk" && l.notes == "https://example.org/files");
    l = net::update_links("", "gt3r-android.apk");
    CHECK(l.download.empty() && l.notes.empty());
    // A typical GitHub release URL (a long owner and repository name) fits the server's limit.
    net::RelayServer::Versions v;
    v.release_url = "https://github.com/an-owner-name-of-length/GT3-revisited/releases/latest/download/{asset}";
    CHECK(net::check_relay_versions(v));
}

// A downloaded body's images as our own encoding (formats/model/gltf.h reencode_glb_images): the same pictures and
// geometry, the sender's image bytes gone; a JPEG or an image beside the file a 1x1 white PNG, as the loader draws it.
TEST(net_glb_images_reencoded) {
    const Bytes glb = tiny_glb(4);
    const Bytes ours = reencode_glb_images(glb, 2048);
    const scene::Model a = load_glb(glb), b = load_glb(ours);
    CHECK(a.textures.size() == 2 && b.textures.size() == 2);
    if (a.textures.size() == 2 && b.textures.size() == 2) CHECK(a.textures[1].rgba == b.textures[1].rgba);
    CHECK(a.meshes.size() == b.meshes.size() && a.meshes[0].vertices.size() == b.meshes[0].vertices.size());
    // The sender's image bytes (its view: from offset 44 of the binary buffer) are zeros now; ours follow at the end.
    auto bin_of = [](const Bytes& g) {
        const u32 json_len = u32(g[12]) | u32(g[13]) << 8 | u32(g[14]) << 16 | u32(g[15]) << 24;
        return Bytes(g.begin() + 12 + 8 + json_len + 8, g.end());
    };
    const Bytes sent_bin = bin_of(glb), our_bin = bin_of(ours);
    CHECK(our_bin.size() > sent_bin.size());
    bool zeroed = our_bin.size() >= sent_bin.size();
    for (size_t i = 44; zeroed && i < sent_bin.size(); ++i) zeroed = our_bin[i] == 0;
    CHECK(zeroed);
    CHECK(std::equal(sent_bin.begin(), sent_bin.begin() + 44, our_bin.begin())); // (the geometry as it was)
    // A JPEG: white, as load_glb draws it.
    std::string text(glb.begin(), glb.end());
    const size_t m = text.find("image/png");
    CHECK(m != std::string::npos);
    if (m == std::string::npos) return;
    Bytes jpeg = glb;
    std::memcpy(jpeg.data() + m, "image/jpg", 9);
    const scene::Model j = load_glb(reencode_glb_images(jpeg, 2048));
    CHECK(j.textures.size() == 2 && j.textures[1].width == 1 && j.textures[1].rgba == std::vector<u32>{0xFFFFFFFFu});
    bool threw = false;
    try {
        reencode_glb_images(Bytes{'n', 'o', 'p', 'e'}, 2048);
    } catch (const FormatError&) {
        threw = true;
    }
    CHECK(threw);
}

TEST(community_saved_servers) {
    IniDocument cfg = IniDocument::parse("[online]\nserver = first.example\n");
    net::SavedServers(cfg).select(cfg, "second.example:47631");
    net::SavedServers(cfg).select(cfg, "FIRST.example:47631");
    net::SavedServers(cfg).select(cfg, "");
    auto saved = net::SavedServers(IniDocument::parse(cfg.serialize()));
    CHECK(saved.addresses.size() == 4);
    CHECK(saved.addresses.back() == "second.example:47631");
    CHECK(net::official_server("GT3R.gameversions.com:47631"));
    CHECK(!net::official_server("gt3r.gameversions.com:47632"));
    CHECK(!net::official_server("gt3r.gameversions.com.example"));
}

TEST(community_public_join_and_withdrawal) {
    FakeClock clock;
    net::RelayServer relay;
    relay.set_community("Weekend Club");
    if (!relay.open(0)) SKIP("no UDP sockets here");
    const std::string server = "127.0.0.1:" + std::to_string(relay.port());
    net::Session host, guest, other;
    CHECK(host.host_via(server, "Host", "a", 0));
    net::Settings settings;
    settings.course = "midfield";
    host.set_settings(settings);
    net::CommunityBrowser browser(server);
    auto browse = [&](auto ready) {
        browser.page(0);
        return pump_rv(relay, {&host, &guest}, [&] {
            browser.poll(guest);
            return ready();
        });
    };
    CHECK(browse([&] { return browser.name == "Weekend Club" && !host.code().empty(); }));
    CHECK(browser.rooms.empty());
    host.list_publicly(true, 6);
    host.poll();
    relay.step(0);
    guest.set_disc({"other", "Another disc"});
    CHECK(browse([&] { return !browser.refreshing; }));
    CHECK(browser.rooms.empty());
    guest.set_disc({});
    guest.set_game_tag(net::GameTag{"ttr", {1, 0, 0, ""}});
    CHECK(browse([&] { return !browser.refreshing; }));
    CHECK(browser.rooms.empty());
    guest.set_game_tag(std::nullopt);
    CHECK(browse([&] { return !browser.rooms.empty(); }));
    if (browser.rooms.empty()) return;
    const auto first = browser.rooms.front();
    CHECK(first.course == "midfield" && first.players == 1 && first.limit == 6);
    guest.set_block_direct(true);
    CHECK(guest.join_code(server, "", "Guest", "b", 0, nullptr, {}, first.id));
    CHECK(pump_rv(relay, {&host, &guest}, [&] { return guest.my_id() == 1; }));
    CHECK(guest.session_code().empty());
    host.list_publicly(false);
    CHECK(other.join_code(server, "", "Late", "c", 0, nullptr, {}, first.id));
    CHECK(pump_rv(relay, {&host, &guest, &other}, [&] { return !other.active(); }));
    CHECK(other.my_id() < 0 && guest.joined());
    CHECK(other.join_code(server, host.code(), "Friend", "c", 0));
    CHECK(pump_rv(relay, {&host, &guest, &other}, [&] { return other.my_id() == 2; }));
    CHECK(guest.joined() && host.players().size() == 3);
}

TEST(community_ordinary_relay_ignores_browse) {
    FakeClock clock;
    net::RelayServer relay;
    if (!relay.open(0)) SKIP("no UDP sockets here");
    RvProbe probe(relay);
    probe.send(net::Rv::Browse, [](auto&) {});
    CHECK(!probe.recv(50));
}

TEST(community_operator_rules) {
    net::CommunityRules rules;
    std::string error;
    CHECK(net::CommunityRules::parse("# operator\nmods = off\r\nban=123\nsuspend=456 10\nblock_ip=192.0.2.3\n", rules, error));
    CHECK(rules.stock && rules.banned(123) && !rules.banned(456));
    net::Address a;
    CHECK(net::parse_address("192.0.2.3", 1234, a) && rules.blocked_ips.count(net::CommunityRules::ip(a)));
    for (const char* wrong : {"", "ban = 123", "mods=maybe", "mods=on\nmods=off", "mods=on\nban=1junk",
                              "mods=on\nsuspend=123", "mods=on\nblock_ip=example.org", "mods=off\nunknown=1"}) {
        CHECK(!net::CommunityRules::parse(wrong, rules, error));
        CHECK(rules.stock && rules.banned(123));
    }
}

TEST(community_moderation_and_stock_admission) {
    FakeClock clock;
    net::RelayServer relay;
    net::CommunityRules rules;
    rules.stock = true;
    relay.set_community("Stock Club");
    relay.apply_rules(rules);
    if (!relay.open(0)) SKIP("no UDP sockets here");
    std::string logs;
    relay.set_log([&](const std::string& s) { logs += s + "\n"; });
    const std::string server = "127.0.0.1:" + std::to_string(relay.port());
    net::Session host, guest;
    auto wait = [&](auto done) { return pump_rv(relay, {&host, &guest}, done); };
    CHECK(host.host_via(server, "Host", "a", 0));
    auto one = net::CommunityIdentity::generate(), two = net::CommunityIdentity::generate();
    host.set_profile(one, true);
    CHECK(wait([&] { return !host.active(); }));
    CHECK(relay.any_code().empty());
    CHECK(host.host_via(server, "Host", "a", 0));
    host.set_profile(one, false);
    net::Settings settings;
    settings.course = "midfield";
    settings.hud_overlays = net::HudPolicy::Full;
    host.set_settings(settings);
    CHECK(wait([&] { return !host.code().empty(); }));
    CHECK(host.no_mods() && !host.settings().allow_mods && host.settings().hud_overlays == net::HudPolicy::Off);
    settings.course_mod = net::CourseMod{std::string(64, 'f'), 4000, "custom"};
    host.set_settings(settings);
    CHECK(!host.settings().course_mod);
    CHECK(guest.join_code(server, host.code(), "Old", "b", 0));
    CHECK(wait([&] { return !guest.active(); }));
    CHECK(guest.join_code(server, host.code(), "Modded", "b", 0));
    guest.set_profile(two, true);
    CHECK(wait([&] { return !guest.active(); }));
    host.list_publicly(true, 6);
    net::CommunityBrowser browser(server);
    CHECK(wait([&] { browser.poll(guest); return !browser.rooms.empty(); }));
    CHECK(browser.stock);
    if (browser.rooms.empty()) return;
    const u64 listing = browser.rooms.front().id;
    CHECK(guest.join_code(server, "", "Modded", "b", 0, nullptr, {}, listing));
    guest.set_profile(two, true);
    CHECK(wait([&] { return !guest.active(); }));
    CHECK(guest.join_code(server, "", "Guest", "b", 0, nullptr, {}, listing));
    guest.set_profile(two, false);
    CHECK(wait([&] { return guest.my_id() == 1 && logs.find("slot=1 player=" + std::to_string(two->player())) != std::string::npos; }));
    CHECK(guest.no_mods() && !guest.settings().allow_mods);
    guest.report(0, net::ReportReason::Conduct);
    CHECK(wait([&] { return logs.find("reporter=" + std::to_string(two->player()) + " player=" + std::to_string(one->player()) + " category=conduct") != std::string::npos; }));
    CHECK(wait([&] { return guest.take_report_status() == "Report received by the server"; }));
    guest.report(0, net::ReportReason::Name);
    CHECK(wait([&] { return guest.take_report_status().starts_with("Wait"); }));
    rules.bans[two->player()] = 0;
    relay.apply_rules(rules);
    CHECK(wait([&] { return !guest.active() && host.players().size() == 1; }));
    CHECK(guest.join_code(server, host.code(), "Renamed", "b", 0));
    guest.set_profile(two, false);
    CHECK(wait([&] { return !guest.active(); }));
    rules.bans.clear();
    relay.apply_rules(rules);
    logs.clear();
    CHECK(guest.join_code(server, host.code(), "Guest", "b", 0));
    guest.set_profile(two, false);
    // Let the direct connection finish before the relay processes the
    // next host roster. A policy change still has to reach both endpoints.
    CHECK(wait([&] { return logs.find("join " + host.code()) != std::string::npos; }));
    CHECK(pump({&host, &guest}, [&] { return guest.my_id() == 1; }));
    CHECK(logs.find("slot=1") == std::string::npos);
    rules.stock = false;
    relay.apply_rules(rules);
    CHECK(wait([&] { return !guest.active() && !host.active(); }));
    CHECK(relay.any_code().empty());
}

TEST(community_identity_storage_and_signed_admission) {
    auto dir = test::temp_dir("community-keys");
    std::filesystem::create_directories(dir);
    auto key = net::CommunityIdentity::load(dir.string(), "club.test");
    auto again = net::CommunityIdentity::load(dir.string(), "club.test");
    auto other = net::CommunityIdentity::load(dir.string(), "other.test");
    CHECK(key && again && other);
    if (!key || !again || !other) return;
    CHECK(key->player() == again->player() && key->player() != other->player());
    net::RelayServer relay;
    relay.set_community("League");
    net::CommunityRules rules;
    rules.access = net::CommunityRules::Access::Approval;
    rules.members.insert(key->player());
    CHECK(relay.apply_rules(rules));
    if (!relay.open(0)) SKIP("no UDP sockets here");
    RvProbe client(relay);
    client.send(net::Rv::Register, [](auto&) {});
    CHECK(client.recv() && client.type == net::Rv::Challenge);
    client.body.u8_();
    auto w = net::rv_request(net::Rv::Register, net::get_u64(client.body));
    net::put_u64(w, 123);
    net::put_endpoints(w, {});
    w.str("");
    CHECK(again->sign(w, false));
    auto send = [&](net::Rv expected) {
        client.sock.send_to(client.sa, w.data);
        CHECK(client.recv() && client.type == expected);
    };
    w.data.back() ^= 1;
    send(net::Rv::Error);
    CHECK(relay.any_code().empty());
    w.data.back() ^= 1;
    send(net::Rv::Registered);
    client.sock.send_to(client.sa, w.data);
    CHECK(!client.recv(50)); // a duplicate during the same cookie window is ignored
    std::filesystem::remove_all(dir);
}

TEST(community_approval_and_revocation) {
    FakeClock clock;
    net::RelayServer relay;
    relay.set_community("League");
    net::CommunityRules rules;
    auto one = net::CommunityIdentity::generate(), two = net::CommunityIdentity::generate();
    std::string error, logs;
    CHECK(net::CommunityRules::parse("mods=on\nmembership=approval\nmember=" + std::to_string(one->player()), rules, error));
    CHECK(!net::CommunityRules::parse("mods=on\nmembership=invite\nmembership=open", rules, error));
    CHECK(!net::CommunityRules::parse("mods=on\nmembership=unknown", rules, error));
    CHECK(relay.apply_rules(rules));
    if (!relay.open(0)) SKIP("no UDP sockets here");
    relay.set_log([&](const std::string& s) { logs += s + "\n"; });
    const std::string server = "127.0.0.1:" + std::to_string(relay.port());
    net::Session host, guest;
    auto wait = [&](auto done) { return pump_rv(relay, {&host, &guest}, done); };
    CHECK(guest.host_via(server, "Two", "b", 0));
    guest.set_profile(two, false);
    CHECK(wait([&] { return !guest.active(); }));
    CHECK(host.host_via(server, "One", "a", 0));
    host.set_profile(one, false);
    CHECK(wait([&] { return host.can_list(); }));
    net::Settings settings;
    settings.course = "midfield";
    host.set_settings(settings);
    host.list_publicly(true, 6);
    net::CommunityBrowser browser(server);
    browser.identity = two;
    auto refresh = [&] {
        CHECK(wait([&] { browser.poll(guest); return !browser.refreshing; }));
    };
    browser.page(0);
    refresh();
    CHECK(browser.locked && !browser.invite_only && browser.rooms.empty());
    CHECK(logs.find("application") == std::string::npos);
    CHECK(guest.join_code(server, host.code(), "Two", "b", 0));
    guest.set_profile(two, false);
    CHECK(wait([&] { return !guest.active(); }));
    browser.apply();
    refresh();
    CHECK(browser.locked && logs.find("application player=" + std::to_string(two->player())) != std::string::npos);
    CHECK(logs.find("request=" + net::application_reference(two->player())) != std::string::npos);
    rules.members.insert(two->player());
    CHECK(relay.apply_rules(rules));
    browser.page(0);
    refresh();
    CHECK(!browser.locked && browser.rooms.size() == 1);
    if (browser.rooms.empty()) return;
    auto listing = browser.rooms.front().id;
    CHECK(guest.join_code(server, "", "Two", "b", 0, nullptr, {}, listing));
    guest.set_profile(two, false);
    CHECK(wait([&] { return guest.my_id() == 1 && logs.find("slot=1") != std::string::npos; }));
    rules.revoked_keys.insert(two->player());
    CHECK(relay.apply_rules(rules));
    CHECK(wait([&] { return !guest.active() && host.players().size() == 1; }));
    CHECK(host.active() && rules.allows(two->player()));
    rules.revoked_keys.clear();
    CHECK(relay.apply_rules(rules));
    logs.clear();
    CHECK(guest.join_code(server, host.code(), "Two", "b", 0));
    guest.set_profile(two, false);
    CHECK(wait([&] { return guest.my_id() == 1 && logs.find("slot=1") != std::string::npos; }));
    rules.members.erase(two->player());
    CHECK(relay.apply_rules(rules));
    CHECK(wait([&] { return !guest.active() && host.players().size() == 1; }));
    CHECK(guest.join_code(server, "", "Two", "b", 0, nullptr, {}, listing));
    guest.set_profile(two, false);
    CHECK(wait([&] { return !guest.active(); }));
}

TEST(community_invitation_survives_restart) {
    FakeClock clock;
    auto dir = test::temp_dir("community-members");
    std::filesystem::remove_all(dir);
    auto one = net::CommunityIdentity::generate(), two = net::CommunityIdentity::generate();
    const std::string code = "A8CMZP3NQ6";
    for (bool restart : {false, true}) {
        net::RelayServer relay;
        relay.set_community("League");
        std::string error;
        net::CommunityRules rules;
        for (const auto* invalid : {"hello", "ABCDEF23", "ABCDEF2340", "abcdef0123456789abcdef0123456789"})
            CHECK(!net::CommunityRules::parse(std::string("mods=on\ninvite=") + invalid, rules, error));
        CHECK(net::CommunityRules::parse("mods=on\nmembership=invite\ninvite=" + code, rules, error));
        CHECK(rules.load_claims(dir, error));
        CHECK(rules.allows(one->player()) == restart && !rules.allows(two->player()));
        CHECK(relay.apply_rules(rules));
        if (!relay.open(0)) SKIP("no UDP sockets here");
        net::Session client;
        net::CommunityBrowser browser("127.0.0.1:" + std::to_string(relay.port()));
        auto refresh = [&] {
            CHECK(pump_rv(relay, {&client}, [&] { browser.poll(client); return !browser.refreshing; }));
        };
        browser.identity = one;
        browser.page(0);
        refresh();
        CHECK(browser.invite_only && browser.locked != restart);
        if (!restart) {
            browser.apply(std::string(10, '2'));
            refresh();
            CHECK(!browser.error.empty() && browser.locked);
            browser.apply(code);
            refresh();
            CHECK(browser.error.empty() && !browser.locked);
        }
        browser.identity = two;
        browser.page(0);
        refresh();
        CHECK(browser.locked);
        browser.apply(code);
        refresh();
        CHECK(!browser.error.empty() && browser.locked);
    }
    std::filesystem::remove_all(dir);
}

TEST(community_cloud_restore_and_migration) {
    namespace fs = std::filesystem;
    const auto dir = test::temp_dir("community-sync");
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto key = net::CommunityIdentity::load(dir.string(), "club.test");
    CHECK(key);
    if (!key) return;
    const auto path = fs::directory_iterator(dir / "community")->path();
    const auto old = dir / path.filename();
    fs::rename(path, old);
    auto migrated = net::CommunityIdentity::load(dir.string(), "club.test");
    CHECK(migrated && migrated->player() == key->player());
    CHECK(fs::exists(path) && !fs::exists(old));
    // A restored credential takes precedence over an unrelated pre-upgrade copy.
    std::ofstream(old, std::ios::binary) << std::string(32, 'x');
    auto restored = net::CommunityIdentity::load(dir.string(), "club.test");
    CHECK(restored && restored->player() == key->player());
    std::ofstream(path, std::ios::binary) << "partial";
    CHECK(!net::CommunityIdentity::load(dir.string(), "club.test"));
    CHECK(fs::file_size(path) == 7);
    fs::remove_all(dir);
}

TEST(community_game_selection) {
    FakeClock clock;
    net::RelayServer relay;
    relay.set_community("Cars");
    if (!relay.open(0)) SKIP("no UDP sockets here");
    std::string error;
    net::CommunityRules rules;
    CHECK(net::CommunityRules::parse("mods=on\ngames = gt3, gt4", rules, error));
    CHECK(rules.supports("") && rules.supports("gt4r") && !rules.supports("ttr") && !rules.supports("other"));
    for (auto bad : {"", "GT", "gt4,", "tt,tt", "gt4\ngames=tt", "gt3,unknown"})
        CHECK(!net::CommunityRules::parse(std::string("mods=on\ngames=") + bad, rules, error));
    CHECK(relay.apply_rules(rules));
    const std::string server = "127.0.0.1:" + std::to_string(relay.port());
    net::Session host, rider;
    auto wait = [&](auto done) { return pump_rv(relay, {&host, &rider}, done); };
    auto one = net::CommunityIdentity::generate(), two = net::CommunityIdentity::generate();
    rider.set_game_tag(net::GameTag{"ttr", {1, 0, 0, ""}});
    net::CommunityBrowser browser(server);
    browser.page(0);
    CHECK(wait([&] { browser.poll(rider); return browser.disabled; }));
    CHECK(browser.rooms.empty() && browser.name.empty());
    CHECK(rider.host_via(server, "Rider", "a", 0));
    rider.set_profile(two, false);
    CHECK(wait([&] { return !rider.active(); }));
    CHECK(host.host_via(server, "Driver", "a", 0));
    host.set_profile(one, false);
    CHECK(wait([&] { return host.can_list(); }));
    CHECK(net::CommunityRules::parse("mods=on\ngames=gt3, tt", rules, error));
    CHECK(relay.apply_rules(rules));
    browser.page(0);
    CHECK(wait([&] { browser.poll(rider); return !browser.refreshing; }));
    CHECK(!browser.disabled && browser.name == "Cars");
    CHECK(rider.host_via(server, "Rider", "b", 0));
    rider.set_profile(two, false);
    CHECK(wait([&] { return rider.can_list(); }));
    CHECK(net::CommunityRules::parse("mods=on\ngames=gt3", rules, error));
    CHECK(relay.apply_rules(rules));
    CHECK(wait([&] { return !rider.active(); }));
    CHECK(host.active() && relay.stats().sessions == 1);
    for (u64 listing : {0, 123}) {
        CHECK(rider.join_code(server, listing ? "" : host.code(), "Rider", "b", 0, nullptr, {}, listing));
        rider.set_profile(two, false);
        CHECK(wait([&] { return !rider.active(); }));
    }
}

TEST(community_link_across_games) {
    FakeClock clock;
    const auto dir = test::temp_dir("community-link");
    std::filesystem::remove_all(dir);
    auto one = net::CommunityIdentity::generate(), two = net::CommunityIdentity::generate(), three = net::CommunityIdentity::generate();
    std::string rules_text = "mods=on\ngames=gt3,gt4,tt\nmembership=approval\nmember=" + std::to_string(one->player());
    std::string error, logs;
    auto load = [&](net::RelayServer& relay, const std::string& text) {
        net::CommunityRules rules;
        CHECK(net::CommunityRules::parse(text, rules, error));
        CHECK(rules.load_claims(dir, error));
        CHECK(relay.apply_rules(std::move(rules)));
    };
    {
        net::RelayServer relay;
        relay.set_community("League");
        relay.set_log([&](const std::string& s) { logs += s + "\n"; });
        load(relay, rules_text);
        if (!relay.open(0)) SKIP("no UDP sockets here");
        const std::string address = "127.0.0.1:" + std::to_string(relay.port());
        net::Session gt3, gt4, tt;
        gt4.set_game_tag(net::GameTag{"gt4r", {1, 0, 0, ""}});
        tt.set_game_tag(net::GameTag{"ttr", {1, 0, 0, ""}});
        net::CommunityBrowser a(address), b(address), c(address);
        a.identity = one;
        b.identity = two;
        c.identity = three;
        auto poll = [&](auto& browser, auto& session) {
            CHECK(pump_rv(relay, {&session}, [&] { browser.poll(session); return !browser.refreshing; }));
        };
        a.page(0); b.page(0); c.page(0);
        poll(a, gt3); poll(b, gt4); poll(c, tt);
        CHECK(a.can_link && !a.locked && b.locked && c.locked);
        CHECK(!b.link(true));
        CHECK(a.link(true)); poll(a, gt3);
        auto expired = a.displayed_code;
        CHECK(expired.size() == 20);
        FakeClock::advance(300001);
        CHECK(b.link(false, expired)); poll(b, gt4);
        CHECK(!b.error.empty() && b.locked);
        CHECK(a.link(true)); poll(a, gt3);
        const auto code = a.displayed_code;
        CHECK(code.size() == 20 && code != expired);
        CHECK(b.link(false, code)); poll(b, gt4);
        CHECK(b.error.empty() && !b.locked);
        CHECK(c.link(false, code)); poll(c, tt);
        CHECK(!c.error.empty() && c.locked);
        CHECK(!code.empty() && logs.find(code) == std::string::npos);
        CHECK(b.link(true)); poll(b, gt4);
        CHECK(c.link(false, b.displayed_code)); poll(c, tt);
        CHECK(c.error.empty() && !c.locked);

        // Disable the signing key of the original member, not its aliases.
        CHECK(a.link(true)); poll(a, gt3);
        load(relay, rules_text + "\nrevoke_key=" + std::to_string(one->player()));
        CHECK(a.link(true)); poll(a, gt3);
        CHECK(a.error.find("revoked") != std::string::npos);
        b.page(0); poll(b, gt4);
        CHECK(b.error.empty() && !b.locked);
        CHECK(b.link(true)); poll(b, gt4);
        CHECK(b.error.empty());
    }
    net::RelayServer restarted;
    restarted.set_community("League");
    load(restarted, rules_text);
    if (!restarted.open(0)) SKIP("no UDP sockets here");
    const std::string address = "127.0.0.1:" + std::to_string(restarted.port());
    net::Session gt4, tt;
    gt4.set_game_tag(net::GameTag{"gt4r", {1, 0, 0, ""}});
    tt.set_game_tag(net::GameTag{"ttr", {1, 0, 0, ""}});
    auto wait = [&](auto done) { return pump_rv(restarted, {&gt4, &tt}, done); };
    CHECK(gt4.host_via(address, "One", "a", 0));
    gt4.set_profile(two, false);
    CHECK(tt.host_via(address, "Two", "b", 0));
    tt.set_profile(three, false);
    CHECK(wait([&] { return gt4.can_list() && tt.can_list(); }));
    load(restarted, rules_text + "\nrevoke_key=" + std::to_string(two->player()));
    CHECK(wait([&] { return !gt4.active(); }));
    CHECK(tt.active());
    CHECK(gt4.host_via(address, "One", "a", 0));
    gt4.set_profile(two, false);
    CHECK(wait([&] { return !gt4.active(); }));
    load(restarted, rules_text);
    CHECK(gt4.host_via(address, "One", "a", 0));
    gt4.set_profile(two, false);
    CHECK(wait([&] { return gt4.can_list(); }));
    load(restarted, rules_text + "\nban=" + std::to_string(one->player()));
    CHECK(wait([&] { return !gt4.active() && !tt.active(); }));
    load(restarted, "mods=on\nmembership=approval");
    CHECK(tt.host_via(address, "Two", "b", 0));
    tt.set_profile(three, false);
    CHECK(wait([&] { return !tt.active(); }));
    std::filesystem::remove_all(dir);
}

TEST(community_link_limit_and_independent_members) {
    auto dir = test::temp_dir("community-link-count");
    std::filesystem::remove_all(dir);
    std::string error;
    net::CommunityRules rules;
    CHECK(net::CommunityRules::parse("mods=on\nmembership=approval\nmember=1\nmember=2", rules, error));
    CHECK(rules.load_claims(dir, error));
    CHECK(!rules.link(2, 1));
    for (u64 id = 3; id <= 9; ++id) CHECK(rules.link(id, 1));
    CHECK(!rules.link(10, 1));
    CHECK(!rules.link(4, 2));
    CHECK(!rules.link(10, 4));
    CHECK(rules.owner(4) == 1 && rules.owner(10) == 10);
    std::filesystem::remove_all(dir);
}
