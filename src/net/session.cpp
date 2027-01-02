#include "net/session.h"

#include "base/app_identity.h"
#include "base/log.h"
#include "base/sha256.h"
#include "gt3r_version.h"
#include "net/bulk.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace gt3r::net {

const GameVersion& this_game_version() {
    static const GameVersion v = [] {
        if (std::optional<GameVersion> p = parse_game_version(GT3R_VERSION)) return *p;
        GameVersion g;
        g.major = GT3R_VERSION_MAJOR, g.minor = GT3R_VERSION_MINOR, g.patch = GT3R_VERSION_PATCH;
        return g;
    }();
    return v;
}

RvPlatform this_platform() {
#if defined(__ANDROID__)
    return RvPlatform::Android;
#elif defined(_WIN32)
    return RvPlatform::Windows;
#elif defined(__APPLE__) && TARGET_OS_IPHONE
    return RvPlatform::Other; // iOS: no value of its own in the protocol, and no release package
#elif defined(__APPLE__)
    return RvPlatform::MacOS;
#elif defined(__linux__)
    return RvPlatform::Linux;
#else
    return RvPlatform::Other;
#endif
}

std::string version_mismatch(const GameVersion& ours, const GameVersion& host) {
    if (!host.known()) return "the host has an older version of the game: the host needs to update";
    if (compare_core(ours, host) < 0)
        return "update required: the host has version " + host.number() + " (you have " + ours.number() + ")";
    return "the host has an older version (" + host.number() + ", you have " + ours.number() +
           "): the host needs to update";
}

// A game that speaks another online protocol (theirs) than this host: who must update. The text travels in Reject; a game
// of protocol 3 or older shows it as it is ("The host refused: ...").
std::string protocol_mismatch(u16 theirs) {
    const std::string t = std::to_string(theirs), h = std::to_string(kProtocolVersion);
    if (theirs < kProtocolVersion)
        return "update required: the host has a newer version of the game (online protocol " + h + ", yours " + t +
               "). Please update " + app_identity().name + " to play online";
    return "the host has an older version of the game (online protocol " + h + ", yours " + t + "): the host needs to update";
}

std::string disc_mismatch(const OnlineDisc& host, const OnlineDisc& theirs) {
    const std::string what = host.name == theirs.name ? "another version of " + host.name : host.name + ", you " + theirs.name;
    return "the host plays " + what + "; discs must match";
}

namespace {

constexpr double kTimeoutMs = 8000;     // no datagram for this long: the peer is gone
constexpr double kKeepaliveMs = 250;    // an empty datagram (ack) at least this often
constexpr double kPingMs = 250;         // also the clock-sync sample rate
constexpr double kRosterRefreshMs = 2000;
constexpr double kGoEveryMs = 15;       // copies of an unanswered start signal
constexpr double kPunchEveryMs = 100;
constexpr double kPunchRetryMs = 30000; // a relayed pair tries again this much later
constexpr double kAskAgainMs = 1000;    // a joining player's open relay channel silent this long: the host may not know of us
constexpr size_t kWindow = 32;          // reliable messages in flight per datagram train
static_assert(kWindow < 256);           // (a datagram's reliable count is one byte)
constexpr u16 kMaxEarly = 512;          // out-of-order reliable messages kept
constexpr size_t kMaxUnacked = 2048;    // reliable messages kept for a peer that acknowledges none: then it is dropped
constexpr size_t kMaxFetches = 256;     // packages a host fetches for its guests at once
constexpr size_t kClockSamples = 16;
// The bulk channel (net/bulk.h; both unreliable): package data for a peer whose PkgRequest carried a request number.
// 40 is kMsgLink below; 41 is taken by a game's own race messages (TT Revisited's).
constexpr u8 kMsgBulk = 43;    // u32 piece, u32 mark, u32 request, u32 total, u32 offset, bytes
constexpr u8 kMsgBulkAck = 44; // u32 next piece expected, u32 newest mark, u16 held (0.1 ms), bitmap of the pieces after it

} // namespace

std::string relay_wait_text(const RelayWait& w) {
    if (!w.waiting) return "";
    if (w.position <= 0) return "Asking the relay server...";
    static const char* const kTh[] = {"th", "st", "nd", "rd"};
    int p = w.position, m = p % 100;
    std::string th = m >= 11 && m <= 13 ? "th" : p % 10 <= 3 ? kTh[p % 10] : "th";
    std::string t = "Relay busy: " + std::to_string(p) + th + " in line";
    if (w.wait_s >= 60) t += ", about " + std::to_string((w.wait_s + 30) / 60) + " min"; // else just the place
    return t;
}

namespace {

Event kind_event(Event::Kind k) {
    Event e;
    e.kind = k;
    return e;
}

bool seq_before(u16 a, u16 b) { return s16(u16(a - b)) < 0; }

const char kMagic[4] = {'G', 'T', '3', 'N'};
const char kPunchMagic[4] = {'G', 'T', '3', 'P'};

// Message types only used between sessions (not part of protocol.h's public list).
constexpr u8 kMsgLink = 40; // C->H u8 peer, u8 up: our direct link to that client

} // namespace

struct Session::Conn {
    Address addr;
    int player = -1;   // the player at the other end (client: 0 for the host)
    bool peer = false; // client <-> client (direct race link)
    std::vector<Address> aliases; // peer: other addresses its (token-checked) punches came from
    u64 relay_key = 0;  // through the relay server's channel (0: direct)
    struct Send {
        std::string hash;
        std::shared_ptr<const Bytes> blob;
        size_t offset = 0;
        u32 request = 0; // the peer's number for it: over the bulk channel (0, older games: the reliable one)
    };
    std::deque<Send> sends; // package transfers to this connection
    std::deque<Send> bulk_sends; // those whose last piece is out
    BulkSender bulk_out;
    bool no_bulk = false; // its pieces do not get through: the reliable channel only
    BulkReceiver bulk_in;
    double relay_bytes = 0, relay_at = 0; // what we may still send on the relay's lobby channel now
    u64 join_nonce = 0; // host: the server-announced join it came from
    // Reliable channel.
    struct Out {
        u16 seq = 0;
        Bytes msg;
        double sent = -1;
    };
    u16 send_seq = 0;
    std::deque<Out> out;
    u16 recv_next = 0;
    std::map<u16, Bytes> early;
    bool ack_owed = false;
    std::vector<Bytes> unreliable;
    double last_recv = 0, last_send = 0, last_ping = 0;
    bool heard = false;  // a datagram came from it
    double opened = 0;   // client, through the relay: when it began trying this channel
    double rtt = 0;      // smoothed, ms
    double close_at = 0; // > 0: drop after this time (rejected peers)
    // Clock sync: (round trip, their clock - ours) samples; the smallest round trip is the
    // most symmetric one, so its offset is the estimate.
    std::deque<std::pair<double, double>> clock;
    double offset() const {
        double best = 1e300, off = 0;
        for (const auto& [r, o] : clock)
            if (r < best) best = r, off = o;
        return off;
    }
};

Session::Session() = default;
Session::~Session() { close(); }

void Session::start_rx() {
    stop_rx();
    // Testing: GT3R_NET_FORCE_RELAY=1 never punches (as behind a symmetric NAT).
    if (const char* f = std::getenv("GT3R_NET_FORCE_RELAY"); f && *f && *f != '0') block_direct_ = true;
    rx_run_ = true;
    rx_ = std::thread([this] {
        u8 buf[2048];
        while (rx_run_) {
            if (!sock_.wait_readable(5)) continue;
            Address from;
            while (size_t n = sock_.recv_from(from, buf, sizeof buf)) {
                Datagram d{from, Bytes(buf, buf + n), now()};
                std::lock_guard<std::mutex> lock(rx_mu_);
                if (rx_q_.size() < 4096) rx_q_.push_back(std::move(d));
            }
        }
    });
}

void Session::stop_rx() {
    rx_run_ = false;
    if (rx_.joinable()) rx_.join();
    std::lock_guard<std::mutex> lock(rx_mu_);
    rx_q_.clear();
}

double Session::now() const { return now_ms() + skew_; }

bool Session::send_to(const Address& to, ByteSpan data) {
    if (!send_hook_) return sock_.send_to(to, data);
    send_hook_(to, data);
    return true;
}

void Session::receive(const Address& from, ByteSpan data) {
    std::lock_guard<std::mutex> lock(rx_mu_);
    rx_q_.push_back({from, Bytes(data.begin(), data.end()), now()});
}

bool Session::host(u16 port, const std::string& name, const std::string& car, u8 paint, std::string* error) {
    close();
    update_required_.reset();
    if (!sock_.open(port, error)) return false;
    start_host(name, car, paint);
    start_rx();
    LOG_INFO("Online: hosting on UDP port %u", unsigned(sock_.local_port()));
    return true;
}

void Session::start_host(const std::string& name, const std::string& car, u8 paint) {
    host_ = true;
    my_id_ = 0;
    std::random_device rd;
    token_ = (u64(rd()) << 32) ^ u64(rd()) ^ u64(now_ms());
    Player me;
    me.id = 0;
    me.name = name;
    me.car = car;
    me.paint = paint;
    me.caps = caps_;
    players_ = {me};
}

Writer Session::hello_msg(const std::string& name, const std::string& car, u8 paint) const {
    Writer w;
    w.u8_(u8(Msg::Hello));
    w.u16_(kProtocolVersion);
    w.str(name);
    w.str(car);
    w.u8_(paint);
    w.str(version_.to_string());
    put_endpoints(w, local_eps_, 4);
    w.u8_(caps_); // what this game supports (older hosts stop reading before it)
    w.str(disc_.id); // after it: hosts without the disc check stop reading before it
    w.str(disc_.name);
    return w;
}

bool Session::join(const std::string& address, const std::string& name, const std::string& car, u8 paint,
                   std::string* error, const Address& at) {
    close();
    update_required_.reset();
    Address a = at;
    if (!a.valid() && !resolve(address, kDefaultPort, a, error)) return false;
    if (!sock_.open_for(a, error)) return false;
    collect_local_endpoints();
    auto c = std::make_unique<Conn>();
    c->addr = a;
    c->player = 0;
    c->last_recv = now();
    send_reliable(*c, hello_msg(name, car, paint));
    conns_.push_back(std::move(c));
    start_rx();
    LOG_INFO("Online: joining %s", a.to_string().c_str());
    return true;
}

bool Session::host_via(const std::string& server, const std::string& name, const std::string& car, u8 paint,
                       std::string* error, const Address& at) {
    close();
    update_required_.reset();
    Address srv = at;
    if (!srv.valid() && !resolve(server, kDefaultRelayPort, srv, error)) return false;
    if (!sock_.open_for(srv, error)) return false;
    server_ = srv;
    server_text_ = server;
    start_host(name, car, paint);
    if (token_ == 0) token_ = 1;
    collect_local_endpoints();
    server_started_ = now();
    server_sent_ = 0;
    start_rx();
    LOG_INFO("Online: hosting through %s", srv.to_string().c_str());
    return true;
}

void Session::send_admission(Writer w) {
    if (!profile_requested_) return send_server(std::move(w));
    if (tag_) put_game_tag(w, *tag_);
    else w.str("");
    if (!profile_ || !profile_->sign(w, mods_active_))
        return server_failed("Cannot sign in. Check the community key in the game data folder.");
    send_to(server_, w.data);
}

void Session::report(u8 target, ReportReason reason) {
    if (!moderated() || !joined() || my_id_ == target || !player(target)) return;
    pending_report_ = std::pair{target, reason};
    report_sent_ = now();
    Writer w = rv_request(Rv::Report, cookie_, relay_version());
    put_u64(w, token_);
    w.u8_(u8(my_id_));
    w.u8_(target);
    w.u8_(u8(reason));
    send_server(std::move(w));
}

Writer Session::link_request(u64 cookie, bool issue, const CommunityIdentity& device, const CommunityIdentity& code) const {
    Writer w = rv_request(Rv::Link, cookie, relay_version());
    w.u8_(issue);
    w.bytes(code.public_key());
    if (tag_) put_game_tag(w, *tag_);
    else w.str("");
    if (!device.sign(w, false)) return {};
    code.countersign(w);
    return w;
}

Writer Session::browse_request(u64 cookie, u64 cursor, const CommunityIdentity* key,
                               bool apply, std::string_view invite) const {
    Writer w = rv_request(Rv::Browse, cookie, relay_version());
    w.u16_(kProtocolVersion);
    w.str(disc_.id);
    put_u64(w, cursor);
    if (tag_) put_game_tag(w, *tag_);
    else if (key) w.str("");
    if (key && !key->sign(w, false, apply, invite)) return {};
    rv_pad(w);
    return w;
}

void Session::list_publicly(bool show, int limit) {
    if (!can_list()) return;
    public_limit_ = show ? std::clamp(limit, 2, kMaxPlayers) : 0;
    if (!show && advertised_) publish(false, now());
}

void Session::publish(bool visible, double t) {
    Writer w = rv_request(Rv::Publish, cookie_, relay_version());
    w.str(code_);
    put_u64(w, token_);
    w.u32_(++listing_revision_);
    w.u16_(kProtocolVersion);
    w.str(disc_.id);
    w.str(visible ? course() : "");
    w.u8_(u8(players_.size()));
    w.u8_(u8(public_limit_));
    send_server(w);
    advertised_ = visible;
    listing_sent_ = t;
}

bool Session::join_code(const std::string& server, const std::string& code, const std::string& name,
                        const std::string& car, u8 paint, std::string* error, const Address& at, u64 listing) {
    close();
    update_required_.reset();
    public_join_ = listing;
    std::string c = listing ? "" : normalize_code(code);
    if (!listing && !valid_code(c)) {
        if (error) *error = "a session code is 8 letters and digits";
        return false;
    }
    Address srv = at;
    if (!srv.valid() && !resolve(server, kDefaultRelayPort, srv, error)) return false;
    if (!sock_.open_for(srv, error)) return false;
    server_ = srv;
    server_text_ = server;
    lookup_code_ = c;
    ask_again_ = true;
    collect_local_endpoints();
    hello_ = hello_msg(name, car, paint).data;
    server_started_ = now();
    server_sent_ = 0;
    start_rx();
    LOG_INFO("Online: joining %s through %s", listing ? "a public race" : c.c_str(), srv.to_string().c_str());
    return true;
}

void Session::close() {
    if (sock_.is_open() && host_ && registered_) {
        Writer w = rv_request(Rv::Unregister, cookie_, relay_version());
        w.str(code_);
        put_u64(w, token_);
        send_server(w);
    }
    if (sock_.is_open()) {
        Writer bye;
        bye.u8_(u8(Msg::Bye));
        for (auto& c : conns_)
            for (int i = 0; i < 3; ++i) { // unreliable, so a few copies
                c->unreliable.push_back(bye.data);
                flush(*c, now());
            }
    }
    shut_down();
    remotes_.clear();
    punches_.clear();
    links_.clear();
    car_info_.clear();
    my_sources_.clear();
    package_sources_.clear();
    flag_log_.clear();
    offers_.clear();
    downloads_.clear();
    settings_ = {};
    race_hud_policy_ = HudPolicy::Off;
    course_confirmed_ = false;
    host_ = false;
    my_id_ = -1;
    start_host_ms_ = 0;
    phase_ = Phase::Lobby;
    server_ = Address{};
    server_text_.clear();
    code_.clear();
    lookup_code_.clear();
    public_join_ = listing_revision_ = 0;
    public_limit_ = 0;
    advertised_ = community_ = false;
    policy_ = 0;
    profile_.reset();
    mods_active_ = true;
    profile_requested_ = false;
    report_status_.clear();
    pending_report_.reset();
    listing_sent_ = -1e9;
    registered_ = false;
    cookie_ = 0;
    joins_.clear();
    join_nonce_ = 0;
    my_join_ = Join{};
    hello_.clear();
    binds_.clear();
    relayed_.clear();
    wait_ = RelayWait{};
    reserved_ = false;
    reserve_links_ = 0;
}

const Player* Session::player(u8 id) const {
    for (const Player& p : players_)
        if (p.id == id) return &p;
    return nullptr;
}

Player* Session::player_mut(u8 id) {
    for (Player& p : players_)
        if (p.id == id) return &p;
    return nullptr;
}

Session::Conn* Session::host_conn() const {
    if (host_) return nullptr;
    for (const auto& c : conns_)
        if (!c->peer) return c.get();
    return nullptr;
}

Session::Conn* Session::peer_conn(u8 id) const {
    for (const auto& c : conns_)
        if (c->peer && c->player == int(id)) return c.get();
    return nullptr;
}

double Session::rtt_ms() const {
    if (!host_) {
        const Conn* h = host_conn();
        return h ? h->rtt : 0;
    }
    double r = 0;
    for (const auto& c : conns_)
        if (c->player >= 0) r = std::max(r, c->rtt);
    return r;
}

Link Session::link(u8 id) const {
    Link l;
    if (is_cpu_id(id)) return host_ ? l : link(0); // a CPU car: the host's (it runs them)
    if (!player(id) || int(id) == my_id_) return l;
    auto own = [&](const Conn& c) {
        l.known = true;
        l.direct = c.relay_key == 0;
        l.relay = c.relay_key != 0;
        l.rtt_ms = c.rtt;
    };
    if (host_) {
        for (const auto& c : conns_)
            if (c->player == int(id)) own(*c);
        return l;
    }
    const Conn* h = host_conn();
    if (!h) return l;
    l.known = true;
    if (id == 0) {
        own(*h);
    } else if (const Conn* p = peer_conn(id)) {
        own(*p);
    } else { // through the host: our round trip to it plus its round trip to them
        l.rtt_ms = h->rtt + double(player(id)->ping_ms);
    }
    return l;
}

double Session::clock_offset_ms() const {
    const Conn* h = host_conn();
    return h ? h->offset() : 0;
}

double Session::race_start_ms() const {
    if (phase_ != Phase::Racing || start_host_ms_ <= 0) return 0;
    return start_host_ms_ - clock_offset_ms();
}

const Session::Remote* Session::remote(u8 id) const {
    auto it = remotes_.find(id);
    return it == remotes_.end() ? nullptr : &it->second;
}

Session::Conn* Session::conn_for(const Address& a) {
    for (auto& c : conns_) {
        if (c->addr == a) return c.get();
        for (const Address& x : c->aliases)
            if (x == a) return c.get();
    }
    return nullptr;
}

void Session::send_reliable(Conn& c, const Writer& w) {
    Conn::Out o;
    o.seq = c.send_seq++;
    o.msg = w.data;
    c.out.push_back(std::move(o));
}

void Session::send_unreliable(Conn& c, const Writer& w) { c.unreliable.push_back(w.data); }

void Session::broadcast_reliable(const Writer& w, const Conn* except) {
    // Lobby traffic goes host <-> clients only (never over the peer links).
    for (auto& c : conns_)
        if (c.get() != except && !c->peer && (c->player >= 0 || !host_) && c->close_at == 0) send_reliable(*c, w);
}

Writer Session::roster_msg() const {
    Writer w;
    w.u8_(u8(Msg::Roster));
    w.u8_(u8(players_.size()));
    for (const Player& p : players_) {
        w.u8_(p.id);
        w.str(p.name);
        w.str(p.car);
        w.u8_(p.paint);
        w.u8_(u8((p.ready ? 1 : 0) | (p.loaded ? 2 : 0) | (p.relayed ? 4 : 0)));
        w.u16_(p.ping_ms);
        put_endpoints(w, p.endpoints, 5);
    }
    // Waiting for the relay's link slots (older games ignore these trailing bytes).
    w.u8_(wait_.waiting ? 1 : 0);
    w.u16_(u16(std::clamp(wait_.position, 0, 0xFFFF)));
    w.u16_(wait_.wait_s < 0 ? kWaitUnknown : u16(std::min(wait_.wait_s, 65534)));
    return w;
}

Writer Session::settings_msg() const {
    Writer w;
    w.u8_(u8(Msg::Settings));
    w.str(settings_.course);
    w.u8_(u8(settings_.laps));
    // Protocol 8 readers use only bit zero for mod cars. Keep the packet
    // length and all following fields (including TT's trailer) unchanged.
    w.u8_(u8(settings_.allow_mods) | (u8(settings_.hud_overlays) << 1));
    w.u16_(settings_.ghost_ping_ms);
    w.u8_(settings_.stock_only ? 1 : 0);
    w.u16_(settings_.max_ps);
    w.u8_(settings_.car_class);
    w.u8_(settings_.category);
    w.u8_(settings_.drive);
    w.u8_(settings_.aspiration);
    w.u16_(settings_.tires);
    w.u8_(settings_.tire_wear ? 1 : 0);
    w.u8_(settings_.stock_settings ? 1 : 0);
    w.u8_(settings_.cpu_place);
    w.u8_(u8(settings_.cpu.size()));
    for (const Settings::CpuCar& c : settings_.cpu) {
        w.u8_(c.paint);
        w.u8_(c.skill);
        w.bytes(c.driver);
    }
    w.u8_(settings_.favorites_only ? 1 : 0);
    w.u8_(settings_.course_mod ? 1 : 0);
    if (const auto& mod = settings_.course_mod) {
        w.str(mod->hash);
        w.u32_(mod->size);
        w.str(mod->name);
    }
    return w;
}

// --- datagrams ---

void Session::flush(Conn& c, double now) {
    if (!sock_.is_open()) return;
    double resend = std::clamp(c.rtt * 1.5, 100.0, 1000.0);
    size_t ri = 0, ui = 0;
    size_t in_flight = std::min(c.out.size(), kWindow);
    bool sent_any = false;
    for (;;) {
        Writer w;
        w.bytes(ByteSpan(reinterpret_cast<const u8*>(kMagic), 4));
        w.u16_(kProtocolVersion);
        w.u16_(c.recv_next);
        size_t count_at = w.data.size();
        w.u8_(0);
        u8 rel = 0;
        for (; ri < in_flight; ++ri) {
            Conn::Out& o = c.out[ri];
            if (o.sent >= 0 && now - o.sent < resend) continue;
            if (w.data.size() + 4 + o.msg.size() > kMaxDatagram && rel > 0) break;
            w.u16_(o.seq);
            w.u16_(u16(o.msg.size()));
            w.bytes(o.msg);
            o.sent = now;
            ++rel;
        }
        w.data[count_at] = rel;
        count_at = w.data.size();
        w.u8_(0);
        u8 unrel = 0;
        for (; ui < c.unreliable.size(); ++ui) {
            const Bytes& m = c.unreliable[ui];
            if (w.data.size() + 2 + m.size() > kMaxDatagram && (rel > 0 || unrel > 0)) break;
            w.u16_(u16(m.size()));
            w.bytes(m);
            if (++unrel == 255) {
                ++ui;
                break;
            }
        }
        w.data[count_at] = unrel;
        bool more = ri < in_flight || ui < c.unreliable.size();
        if (rel == 0 && unrel == 0 && (sent_any || (!c.ack_owed && now - c.last_send < kKeepaliveMs))) break;
        send_datagram(c, w);
        sent_any = true;
        c.last_send = now;
        c.ack_owed = false;
        if (!more) break;
    }
    c.unreliable.clear();
}

bool Session::send_datagram(Conn& c, const Writer& w) {
    if (loss_ > 0) {
        rng_ = rng_ * 1664525u + 1013904223u;
        if (float(rng_ >> 8) / float(1 << 24) < loss_) return true;
    }
    if (!c.relay_key) return send_to(c.addr, w.data);
    Writer rw; // through the relay server's channel
    rw.bytes(ByteSpan(reinterpret_cast<const u8*>(kRelayMagic), 4));
    put_u64(rw, c.relay_key);
    rw.bytes(w.data);
    c.relay_bytes -= double(rw.data.size());
    return send_to(server_, rw.data);
}

void Session::send_punch(const Address& to, u8 target, bool heard) {
    if (block_direct_ || my_id_ < 0) return;
    send_punch_packet(to, token_, u8(my_id_), target, heard);
}

void Session::send_punch_packet(const Address& to, u64 key, u8 sender, u8 target, bool heard) {
    Writer w;
    w.bytes(ByteSpan(reinterpret_cast<const u8*>(kPunchMagic), 4));
    w.u16_(kProtocolVersion);
    put_u64(w, key);
    w.u8_(sender);
    w.u8_(target);
    w.u8_(heard ? 1 : 0);
    send_to(to, w.data);
}

void Session::handle_punch(const Address& from, ByteSpan data) {
    if (block_direct_) return;
    Reader r(data);
    r.bytes(4);
    u16 version = r.u16_();
    u64 token = get_u64(r);
    u8 sender = r.u8_(), target = r.u8_();
    bool heard = r.u8_() & 1;
    if (!r.ok() || version != kProtocolVersion) return;
    // Joins through the server: the client (0xFF) and the host (0) punch with the join's nonce.
    if (host_ && sender == 0xFF && target == 0) {
        auto it = joins_.find(token);
        if (it == joins_.end()) return;
        Join& j = it->second;
        // The two machines may see a different first path (LAN, v4, v6).
        // Accept Hello on any path that demonstrated the same admission.
        if (j.confirmed.size() < 8 && std::find(j.confirmed.begin(), j.confirmed.end(), from) == j.confirmed.end())
            j.confirmed.push_back(from);
        j.heard = true;
        if (now() - j.last_reply > 50) send_join_punch(from, token, true, true), j.last_reply = now();
        return; // its Hello follows on this path
    }
    if (!host_ && sender == 0 && target == 0xFF) {
        if (!join_nonce_ || token != join_nonce_) return;
        if (!my_join_.heard) my_join_.from = from;
        my_join_.heard = true;
        if (now() - my_join_.last_reply > 50) send_join_punch(from, token, false, true), my_join_.last_reply = now();
        if (heard) {
            if (moderated()) send_join_punch(my_join_.from, token, false, true);
            connect_host(my_join_.from, 0); // both directions work
        }
        return;
    }
    if (host_ || my_id_ < 0) return;
    if (!r.ok() || version != kProtocolVersion || token != token_ || int(target) != my_id_ || sender == 0 ||
        int(sender) == my_id_ || !player(sender))
        return;
    Punch& p = punches_[sender];
    if (!p.heard) p.from = from;
    if (Conn* pc = peer_conn(sender); pc && !(pc->addr == from) && // it reaches us on another path too
        std::find(pc->aliases.begin(), pc->aliases.end(), from) == pc->aliases.end() && pc->aliases.size() < 4)
        pc->aliases.push_back(from);
    p.heard = true;
    const double t = now();
    if (t - p.last_reply > 50) { // answer every punch (rate-limited): the other side may still need ours
        send_punch(from, sender, true);
        p.last_reply = t;
    }
    if (heard && !p.done) { // both directions work
        p.done = true;
        p.gave_up = false;
        p.confirmed_at = t;
        if (Conn* old = peer_conn(sender)) old->addr = p.from;
        else {
            auto c = std::make_unique<Conn>();
            c->addr = p.from;
            c->player = sender;
            c->peer = true;
            c->last_recv = t;
            conns_.push_back(std::move(c));
        }
        LOG_INFO("Online: direct link to player %u at %s", unsigned(sender), p.from.to_string().c_str());
        report_link(sender, true);
        Event e;
        e.kind = Event::Kind::Link;
        e.player = sender;
        push(std::move(e));
    }
}

void Session::report_link(u8 peer, bool up, bool relayed) {
    Conn* h = host_conn();
    if (!h) return;
    Writer w;
    w.u8_(kMsgLink);
    w.u8_(peer);
    w.u8_(up ? 1 : 0);
    w.u8_(relayed ? 1 : 0); // through the relay server: the host reserves a link slot for the pair
    send_reliable(*h, w);
}

bool Session::direct_pair(u8 a, u8 b) const { return links_.count({a, b}) && links_.count({b, a}); }

void Session::punch(double t) {
    if (host_ || my_id_ < 0) return;
    for (const Player& p : players_) {
        if (p.id == 0 || int(p.id) == my_id_ || p.endpoints.empty()) continue;
        Punch& s = punches_[p.id];
        // After the link is up, punch on for 2 s: every path the other side can use gets seen (aliases).
        if ((s.done && t - s.confirmed_at > 2000) || (!s.done && peer_conn(p.id))) continue;
        if (s.started == 0) s.started = t;
        if (s.gave_up) {
            if (t - s.started < kPunchRetryMs) continue;
            s = Punch{};
            s.started = t;
        }
        if (!s.done && t - s.started > punch_give_up_ms_) {
            s.gave_up = true;
            if (server_.valid() && !peer_conn(p.id)) { // through the relay server's channel for the pair
                u64 key = pair_key(token_, u8(my_id_), p.id);
                bind(key, token_, u8(my_id_), p.id);
                auto c = std::make_unique<Conn>();
                c->addr = server_;
                c->player = p.id;
                c->peer = true;
                c->relay_key = key;
                c->last_recv = t;
                conns_.push_back(std::move(c));
                s.done = true;
                s.confirmed_at = t - 10000; // no alias punching
                report_link(p.id, true, true);
                LOG_INFO("Online: no direct link to player %u; through the relay server", unsigned(p.id));
            } else {
                LOG_INFO("Online: no direct link to player %u; relayed through the host", unsigned(p.id));
            }
            Event e;
            e.kind = Event::Kind::Link;
            e.player = p.id;
            push(std::move(e));
            continue;
        }
        if (t - s.last_sent < kPunchEveryMs) continue;
        s.last_sent = t;
        for (const std::string& ep : p.endpoints) {
            Address a;
            if (parse_address(ep, kDefaultPort, a)) send_punch(a, p.id, s.heard);
        }
    }
}

Session::Conn* Session::conn_for_key(u64 key) const {
    for (const auto& c : conns_)
        if (c->relay_key == key) return c.get();
    return nullptr;
}

bool Session::alive(const Conn* c) const {
    if (!sock_.is_open()) return false;
    for (const auto& x : conns_)
        if (x.get() == c) return true;
    return false;
}

Session::Conn* Session::accept_client(const Address& addr, u64 relay_key, ByteSpan data) {
    Reader r(data);
    r.bytes(4);
    u16 version = r.u16_();
    r.u16_();
    if (!r.ok()) return nullptr;
    auto nc = std::make_unique<Conn>();
    nc->addr = addr;
    nc->relay_key = relay_key;
    nc->last_recv = now();
    if (version != kProtocolVersion) { // tell it why (it speaks another version)
        nc->close_at = now() + 3000;
        Writer w;
        w.u8_(u8(Msg::Reject));
        w.str(protocol_mismatch(version));
        send_reliable(*nc, w);
        conns_.push_back(std::move(nc));
        return nullptr;
    }
    // A new client: its first datagram carries Hello as reliable message 0.
    u8 n = r.u8_();
    u16 seq = r.u16_();
    r.u16_();
    u8 type = r.u8_();
    if (!r.ok() || n == 0 || seq != 0 || type != u8(Msg::Hello)) return nullptr;
    if (relay_key) nc->join_nonce = relay_key;
    else {
        double newest = -1;
        for (const auto& [nonce, j] : joins_) {
            if (j.started < newest || std::find(j.confirmed.begin(), j.confirmed.end(), addr) == j.confirmed.end()) continue;
            newest = j.started;
            nc->join_nonce = nonce;
        }
    }
    // A direct datagram must not bypass relay admission on a managed room.
    if (server_.valid() && (!registered_ || (moderated() && !nc->join_nonce))) return nullptr;
    conns_.push_back(std::move(nc));
    return conns_.back().get();
}

void Session::handle_datagram(const Address& from, ByteSpan data, double arrived) {
    if (data.size() >= 4 && std::memcmp(data.data(), kPunchMagic, 4) == 0) {
        handle_punch(from, data);
        return;
    }
    if (server_.valid() && from == server_) {
        if (data.size() >= kRelayHeader && std::memcmp(data.data(), kRelayMagic, 4) == 0) {
            Reader r(data);
            r.bytes(4);
            u64 key = get_u64(r);
            ByteSpan inner = data.subspan(kRelayHeader);
            Conn* c = conn_for_key(key);
            if (!c && host_ && joins_.count(key)) c = accept_client(server_, key, inner);
            if (c) process(*c, inner, arrived);
            return;
        }
        Rv type;
        Reader r(data);
        if (rv_parse(data, type, r)) handle_server(type, r);
        else if (u16 v = rv_version(data); v && ((host_ && !registered_) || (!host_ && !host_conn())))
            // Another protocol version (a server answers a request it cannot read with an Error in its own).
            server_failed(v > kRendezvousVersion ? "the relay server needs a newer version of the game: please update"
                                                 : "the relay server is out of date (it needs an update)");
        return;
    }
    if (data.size() < 4 || std::memcmp(data.data(), kMagic, 4) != 0) return;
    Conn* c = conn_for(from);
    if (!c) {
        if (!host_) return; // clients only talk to the host and to punched peers
        c = accept_client(from, 0, data);
        if (!c) return;
    }
    process(*c, data, arrived);
}

void Session::process(Conn& conn, ByteSpan data, double arrived) {
    Conn* c = &conn;
    Reader r(data);
    ByteSpan magic = r.bytes(4);
    if (!r.ok() || std::memcmp(magic.data(), kMagic, 4) != 0) return;
    r.u16_(); // version (checked when the connection was made)
    u16 ack = r.u16_();
    if (!r.ok()) return;
    c->last_recv = now();
    c->heard = true;
    while (!c->out.empty() && seq_before(c->out.front().seq, ack)) c->out.pop_front();
    u8 nrel = r.u8_();
    for (u8 i = 0; i < nrel && r.ok(); ++i) {
        u16 seq = r.u16_();
        u16 len = r.u16_();
        ByteSpan m = r.bytes(len);
        if (!r.ok()) return;
        c->ack_owed = true;
        if (seq == c->recv_next) {
            ++c->recv_next;
            handle(*c, m, arrived);
            if (!alive(c)) return; // closed / dropped while handling
            for (auto it = c->early.find(c->recv_next); it != c->early.end(); it = c->early.find(c->recv_next)) {
                Bytes b = std::move(it->second);
                c->early.erase(it);
                ++c->recv_next;
                handle(*c, b, arrived);
                if (!alive(c)) return;
            }
        } else if (seq_before(c->recv_next, seq) && u16(seq - c->recv_next) < kMaxEarly) {
            c->early.emplace(seq, Bytes(m.begin(), m.end()));
        } // else: a duplicate
    }
    u8 nun = r.u8_();
    for (u8 i = 0; i < nun && r.ok(); ++i) {
        u16 len = r.u16_();
        ByteSpan m = r.bytes(len);
        if (!r.ok()) return;
        handle(*c, m, arrived);
        if (!alive(c)) return;
    }
}

// --- rendezvous server ---

void Session::bind(u64 key, u64 token, u8 a, u8 b) {
    Bind& bd = binds_[key];
    bd.token = token, bd.a = a, bd.b = b;
    bd.last = 0; // send on the next tick
}

void Session::send_join_punch(const Address& to, u64 nonce, bool from_host, bool heard) {
    if (block_direct_) return;
    send_punch_packet(to, nonce, from_host ? 0 : 0xFF, from_host ? 0xFF : 0, heard);
}

// Client: is this our join through the relay, with no word from the host so far?
bool Session::unanswered(const Conn& c) const { return !host_ && !c.peer && c.relay_key && !c.heard; }

void Session::connect_host(const Address& addr, u64 relay_key) {
    if (hello_.empty()) return;
    if (Conn* c = host_conn()) {
        if (!unanswered(*c) || c->relay_key == join_nonce_) return;
        // A later join of ours takes over (same Hello, same time-out). Should the host know the silent one after all, it
        // is told to forget it: we would be in its lobby twice.
        for (int i = 0; i < 3; ++i) {
            c->unreliable.push_back({u8(Msg::Bye)});
            flush(*c, now());
        }
        c->addr = addr;
        c->relay_key = relay_key;
        c->out.front().sent = -1;
        c->opened = now();
        LOG_INFO("Online: trying the host again %s", relay_key ? "through the relay" : ("at " + addr.to_string()).c_str());
        return;
    }
    auto c = std::make_unique<Conn>();
    c->addr = addr;
    c->player = 0;
    c->relay_key = relay_key;
    c->last_recv = c->opened = now();
    Writer w;
    w.data = hello_;
    send_reliable(*c, w);
    conns_.push_back(std::move(c));
    LOG_INFO("Online: connecting to the host %s", relay_key ? "through the relay" : ("at " + addr.to_string()).c_str());
}

void Session::handle_server(Rv type, Reader& r) {
    const double t = now();
    switch (type) {
    case Rv::Registered: {
        std::string code = r.str();
        std::string pub = r.str();
        if (!r.ok() || !host_) return;
        if (!registered_) LOG_INFO("Online: session code %s (public address %s)", code.c_str(), pub.c_str());
        const u8 flags = r.remaining() ? r.u8_() : 0;
        community_ = flags & 1;
        policy_ = flags & (kModerated | kNoMods);
        if (no_mods()) {
            if (mods_active_ || settings_.course_mod) return server_failed("Stock server: disable all mods for this disc");
            offers_.clear();
            set_settings(settings_);
        }
        code_ = code;
        registered_ = true;
        push(kind_event(Event::Kind::Roster)); // the lobby shows the code
        return;
    }
    case Rv::HostInfo: {
        u64 nonce = get_u64(r);
        r.str(); // our public address
        std::vector<std::string> eps = get_endpoints(r);
        if (!r.ok() || host_ || join_nonce_) return;
        policy_ = r.remaining() ? r.u8_() & (kModerated | kNoMods) : 0;
        if (no_mods()) {
            if (mods_active_) return server_failed("Stock server: disable all mods for this disc");
            offers_.clear();
        }
        join_nonce_ = nonce;
        my_join_ = Join{};
        my_join_.eps = eps;
        my_join_.started = t;
        return;
    }
    case Rv::Incoming: {
        u64 nonce = get_u64(r);
        std::vector<std::string> eps = get_endpoints(r);
        if (r.remaining() && r.u8_() && (!public_limit_ || !advertised_ || !in_lobby() || wait_.waiting ||
            int(players_.size()) >= public_limit_)) return;
        if (!r.ok() || !host_ || joins_.count(nonce)) return;
        Join j;
        j.eps = eps;
        j.started = t;
        joins_[nonce] = j;
        bind(nonce, 0, 0, 0); // the relay channel is ready if punching fails
        return;
    }
    case Rv::Reservation: { // our race's link slots: granted, or our place in the queue
        RvSlot state = RvSlot(r.u8_());
        r.u8_(); // links
        u16 position = r.u16_(), wait = r.u16_();
        if (!r.ok() || !host_) return;
        reserve_heard_ = t;
        if (state == RvSlot::Granted) {
            if (wait_.waiting) {
                LOG_INFO("Online: the relay server granted the race's link slots");
                wait_ = RelayWait{};
                reserved_ = true;
                roster_dirty_ = true;
                start_load();
            } else if (!reserved_) {
                release_slots(); // a grant we no longer want (we cancelled, and that Release was lost)
            }
        } else if (state == RvSlot::Queued && wait_.waiting) {
            int ws = wait == kWaitUnknown ? -1 : int(wait);
            if (wait_.position != position || wait_.wait_s != ws) roster_dirty_ = true; // the players see it too
            wait_.position = position;
            wait_.wait_s = ws;
        } else if (state == RvSlot::Released && wait_.waiting) {
            reserve_sent_ = 0; // the server forgot our place (it expired): ask again
        } else if (state == RvSlot::Refused && wait_.waiting) {
            std::string why = r.str();
            LOG_WARN("Online: relay server: %s", why.c_str());
            wait_ = RelayWait{};
            roster_dirty_ = true;
            Event e;
            e.kind = Event::Kind::Queue;
            e.text = why.empty() ? "the relay server refused the race" : why;
            push(std::move(e));
        }
        return;
    }
    case Rv::Bound: {
        u64 key = get_u64(r);
        if (auto it = binds_.find(key); r.ok() && it != binds_.end()) it->second.bound = true;
        return;
    }
    case Rv::CancelJoin: {
        // From the configured relay. A direct connection may already have
        // finished while the host's next roster is still in flight.
        const auto nonce = get_u64(r);
        if (r.ok() && !host_ && moderated() && nonce && nonce == join_nonce_)
            server_failed("Removed by server operator");
        return;
    }
    case Rv::Remove: {
        if (!moderated() || get_u64(r) != token_) return;
        const u64 nonce = get_u64(r);
        if (!r.ok()) return;
        if (host_ && nonce) {
            joins_.erase(nonce);
            for (const auto& c : conns_)
                if (!c->peer && c->join_nonce == nonce && c->player > 0 && !c->close_at)
                    return kick(u8(c->player), "Removed by server operator");
        } else if (host_ || nonce == join_nonce_) server_failed("Removed by server operator");
        return;
    }
    case Rv::ReportResult: {
        if (!pending_report_ || get_u64(r) != token_) return;
        const u8 result = r.u8_();
        if (!r.ok()) return;
        pending_report_.reset();
        report_status_ = !result ? "Report received by the server" : result == 2 ?
                         "Wait 30 seconds between reports" : "Player unavailable. Try again shortly.";
        return;
    }
    case Rv::Challenge: { // our cookie was missing or stale: resend that request with the new one
        Rv what = Rv(r.u8_());
        u64 cookie = get_u64(r);
        if (!r.ok()) return;
        cookie_ = cookie;
        if ((what == Rv::Register && !registered_) || ((what == Rv::Lookup || what == Rv::JoinPublic) && !join_nonce_))
            profile_requested_ = r.remaining() && (r.u8_() & kModerated);
        if (what == Rv::Report && pending_report_) report(pending_report_->first, pending_report_->second);
        if (what == Rv::Register || what == Rv::Keepalive || what == Rv::Lookup || what == Rv::JoinPublic) server_sent_ = 0;
        if (what == Rv::Reserve) reserve_sent_ = 0;
        if (what == Rv::Bind)
            for (auto& [key, bd] : binds_)
                if (t - bd.last < 3000) bd.bound = false, bd.last = t - 1e6; // the ones just sent (re-bind on the next tick)
        return;
    }
    case Rv::Error: {
        u8 code = r.u8_();
        std::string text = r.str();
        if (!r.ok()) return;
        LOG_WARN("Online: relay server: %s", text.c_str());
        if (code == u8(RvError::UpdateRequired)) { // this game is below the server's min_online
            UpdateRequired u;
            u.latest = get_version(r);
            u.url = r.str();
            if (!r.ok()) u = UpdateRequired{};
            if (u.url.size() > kMaxReleaseUrl) u.url.clear();
            update_required_ = u;
            text = "update required to play online" + (u.latest.known() ? ": version " + u.latest.number() : std::string());
            if (wait_.waiting) { // a race start: stays in the lobby
                wait_ = RelayWait{};
                roster_dirty_ = true;
                Event e;
                e.kind = Event::Kind::Queue;
                e.text = text;
                push(std::move(e));
                return;
            }
        }
        if (Conn* c = host_conn(); c && unanswered(*c)) { // the silent join goes on alone
            ask_again_ = false;
            if (!join_nonce_) join_nonce_ = c->relay_key;
        }
        bool fatal = (host_ && !registered_) || (!host_ && !host_conn());
        if (!fatal) return;
        Event e;
        e.kind = !host_ && code == u8(RvError::NotFound) ? Event::Kind::Rejected : Event::Kind::Disconnected;
        e.text = text;
        shut_down();
        push(std::move(e));
        return;
    }
    default: return;
    }
}

void Session::server_failed(const std::string& why) {
    LOG_WARN("Online: relay server: %s", why.c_str());
    Event e;
    e.kind = Event::Kind::Disconnected;
    e.text = why;
    shut_down();
    push(std::move(e));
}

void Session::shut_down() {
    stop_rx();
    sock_.close();
    conns_.clear();
    players_.clear();
}

void Session::server_tick(double t) {
    if (pending_report_ && t - report_sent_ > 5000) {
        report_status_ = "Report not confirmed. Try again.";
        pending_report_.reset();
    }
    if (!server_.valid() || !sock_.is_open()) return;
    if (host_) {
        if (!registered_) {
            if (t - server_started_ > 10000) return server_failed("the relay server does not answer");
            if (t - server_sent_ > 500) {
                Writer w = rv_request(Rv::Register, cookie_, relay_version());
                put_u64(w, token_);
                put_endpoints(w, local_eps_, 4);
                send_admission(std::move(w));
                server_sent_ = t;
            }
        } else if (t - server_sent_ > (wait_.waiting ? 2000 : 5000)) {
            // Keeps the session and our NAT mapping alive (and a queued race its place: the
            // server answers with where it stands).
            Writer w = rv_request(Rv::Keepalive, cookie_, relay_version());
            w.str(code_);
            put_u64(w, token_);
            if (moderated()) {
                w.u8_(kProfile);
                for (const auto& c : conns_) {
                    if (c->peer || c->close_at || c->player < 1) continue;
                    w.u8_(u8(c->player));
                    put_u64(w, c->join_nonce);
                }
                w.u8_(0);
            }
            send_server(w);
            server_sent_ = t;
        }
        if (registered_ && public_limit_) {
            const bool visible = in_lobby() && !wait_.waiting && !course().empty() && int(players_.size()) < public_limit_;
            if (visible != advertised_ || (visible && t - listing_sent_ >= 4000)) publish(visible, t);
        }
        if (registered_ && wait_.waiting) { // the race waits for its link slots
            int need = relay_links_needed();
            if (need == 0) { // the relayed players left: nothing to wait for
                wait_ = RelayWait{};
                roster_dirty_ = true;
                release_slots();
                start_load();
            } else if (reserve_heard_ == 0 && t - reserve_started_ > 10000) {
                LOG_WARN("Online: the relay server does not answer the reservation; starting anyway");
                wait_ = RelayWait{};
                roster_dirty_ = true;
                start_load();
            } else if (need != reserve_links_ || (t - reserve_sent_ > 1000 && t - reserve_heard_ > 3000)) {
                Writer w = rv_request(Rv::Reserve, cookie_, relay_version());
                w.str(code_);
                put_u64(w, token_);
                w.u8_(u8(need));
                send_server(w);
                reserve_links_ = need;
                reserve_sent_ = t;
            }
        }
        // Punch towards joining clients (they punch towards us at the same time).
        for (auto it = joins_.begin(); it != joins_.end();) {
            Join& j = it->second;
            if (t - j.started > 120000) { // (its channel goes in the sweep below unless a link uses it)
                it = joins_.erase(it);
                continue;
            }
            if (t - j.started < 8000 && t - j.last_sent > kPunchEveryMs) {
                j.last_sent = t;
                for (const std::string& ep : j.eps) {
                    Address a;
                    if (parse_address(ep, kDefaultPort, a)) send_join_punch(a, it->first, true, j.heard);
                }
            }
            ++it;
        }
    } else if (Conn* c = host_conn(); !c || unanswered(*c)) {
        // The relay tells the host of a join once, and that datagram may be lost: when our channel is open and the host
        // stays silent, we look the code up again (a new join) while the silent one goes on until the new one can take over.
        if (c && c->relay_key == join_nonce_) {
            if (ask_again_ && t - c->opened > kAskAgainMs) join_nonce_ = 0, server_sent_ = 0;
        } else if (!join_nonce_) {
            if (!c && t - server_started_ > 10000) return server_failed("the relay server does not answer");
            if (t - server_sent_ > 500) {
                Writer w = rv_request(public_join_ ? Rv::JoinPublic : Rv::Lookup, cookie_, relay_version());
                if (public_join_) {
                    put_u64(w, public_join_);
                    w.str(disc_.id);
                } else w.str(lookup_code_);
                w.u16_(kProtocolVersion);
                put_endpoints(w, local_eps_, 4);
                send_admission(std::move(w));
                server_sent_ = t;
            }
        } else if (t - my_join_.started > 2500 || block_direct_) {
            // No direct path to the host: through the relay.
            bind(join_nonce_, 0, 0, 0);
            connect_host(server_, join_nonce_);
        } else if (t - my_join_.last_sent > kPunchEveryMs) {
            my_join_.last_sent = t;
            for (const std::string& ep : my_join_.eps) {
                Address a;
                if (parse_address(ep, kDefaultPort, a)) send_join_punch(a, join_nonce_, false, my_join_.heard);
            }
        }
    }
    // A relay channel is kept while a link uses it or a join may still come through it. A player who came in through the
    // relay and left took its link with them: its channel is let go (the relay forgets it once unused; re-binding it
    // once a second was refused each time, one more for every player who left, until the host hit the relay's rate limit).
    std::erase_if(binds_, [&](const auto& kv) {
        if (joins_.count(kv.first)) return false;
        for (const auto& c : conns_)
            if (c->relay_key == kv.first) return false;
        return true;
    });
    for (auto& [key, bd] : binds_) {
        if (bd.bound && t - bd.last < 20000) continue; // re-bind now and then (keeps the channel)
        if (!bd.bound && t - bd.last < 1000) continue;
        Writer w = rv_request(Rv::Bind, cookie_, relay_version());
        put_u64(w, key);
        w.str(host_ ? code_ : lookup_code_);
        put_u64(w, bd.token);
        w.u8_(bd.a);
        w.u8_(bd.b);
        send_server(w);
        bd.last = t;
        bd.bound = false;
    }
}

void Session::drop(Conn& c, const std::string& reason) {
    int pid = c.player;
    bool peer = c.peer;
    std::string who = c.addr.to_string();
    for (auto it = conns_.begin(); it != conns_.end(); ++it)
        if (it->get() == &c) {
            conns_.erase(it);
            break;
        }
    if (!host_ && peer) { // a direct link went quiet: back to relaying (and punch again later)
        LOG_INFO("Online: direct link to player %d lost (%s)", pid, reason.c_str());
        Punch& p = punches_[u8(pid)];
        p = Punch{};
        p.gave_up = true;
        p.started = now() - kPunchRetryMs + 2000; // retry in 2 s
        report_link(u8(pid), false);
        Event e;
        e.kind = Event::Kind::Link;
        e.player = u8(pid);
        push(std::move(e));
        return;
    }
    if (!host_) {
        LOG_INFO("Online: disconnected (%s)", reason.c_str());
        Event e;
        e.kind = Event::Kind::Disconnected;
        e.text = reason;
        shut_down();
        remotes_.clear();
        punches_.clear();
        my_id_ = -1;
        push(std::move(e));
        return;
    }
    if (pid < 0) return;
    LOG_INFO("Online: player %d (%s) left: %s", pid, who.c_str(), reason.c_str());
    players_.erase(std::remove_if(players_.begin(), players_.end(), [&](const Player& p) { return p.id == pid; }),
                   players_.end());
    remotes_.erase(u8(pid));
    car_info_.erase(u8(pid));
    package_sources_.erase(u8(pid));
    for (auto it = links_.begin(); it != links_.end();)
        it = it->first == pid || it->second == pid ? links_.erase(it) : std::next(it);
    for (auto it = relayed_.begin(); it != relayed_.end();)
        it = it->first == pid || it->second == pid ? relayed_.erase(it) : std::next(it);
    roster_dirty_ = true;
    Writer w;
    w.u8_(u8(Msg::Retire));
    w.u8_(u8(pid));
    broadcast_reliable(w);
    Event e;
    e.kind = Event::Kind::Retire;
    e.player = u8(pid);
    push(std::move(e));
    // Their half-sent packages will not finish, and what they asked for has nowhere to go.
    std::vector<std::string> gone;
    for (auto& [hash, in] : downloads_) {
        in.waiting.erase(pid);
        if (in.asked && in.owner == pid && !in.d.done && !in.d.failed) gone.push_back(hash);
    }
    for (const std::string& hash : gone) package_finished(hash, false, "that player is gone");
}

namespace {
// A car, a livery, two wheels and the host's course. Old games ignore the
// separate message and keep using the ordinary player transfer.
constexpr size_t kMaxSources = 5;
Writer source_message(u8 id, const gb::Sources& sources) {
    Writer w;
    w.u8_(u8(Msg::PackageSources));
    w.u8_(id);
    for (const auto& [hash, source] : sources) {
        w.str(hash);
        w.u32_(source.submission);
        w.u32_(source.file);
    }
    return w;
}

std::optional<gb::Sources> read_sources(Reader& r) {
    gb::Sources sources;
    while (r.remaining()) {
        auto hash = r.str();
        gb::Source source{int(r.u32_()), int(r.u32_())};
        if (!r.ok() || !source || hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != hash.npos ||
            sources.size() >= kMaxSources || !sources.emplace(hash, source).second) return {};
    }
    return sources;
}
} // namespace

void Session::set_package_sources(gb::Sources sources) {
    if (no_mods()) return;
    if (sources.size() > kMaxSources || sources == my_sources_) return;
    my_sources_ = std::move(sources);
    if (host_) {
        package_sources_[0] = my_sources_;
        broadcast_reliable(source_message(0, my_sources_));
    } else if (my_id_ >= 0) {
        if (auto* h = host_conn()) send_reliable(*h, source_message(u8(my_id_), my_sources_));
    }
}

gb::Source Session::package_source(u8 owner, const std::string& hash) const {
    const auto it = package_sources_.find(owner);
    if (it == package_sources_.end()) return {};
    const auto file = it->second.find(hash);
    return file == it->second.end() ? gb::Source{} : file->second;
}

void Session::handle(Conn& c, ByteSpan msg, double arrived) {
    Reader r(msg);
    u8 raw = r.u8_();
    Msg type = Msg(raw);
    if (!r.ok()) return;
    const double t_now = now();
    switch (type) {
    case Msg::Ping: { // NTP-style: echo its send time, with when it arrived and when we answer
        double t0 = r.f64_();
        Writer w;
        w.u8_(u8(Msg::Pong));
        w.f64_(t0);
        w.f64_(arrived);
        w.f64_(t_now);
        send_unreliable(c, w);
        return;
    }
    case Msg::Pong: {
        double t0 = r.f64_(), t1 = r.f64_(), t1s = r.f64_(), t2 = arrived;
        double sample = (t2 - t0) - (t1s - t1); // time on the wire (the other side's hold removed)
        if (!r.ok() || !std::isfinite(sample) || sample < 0 || sample > 10000 || t1s < t1) return;
        c.rtt = c.rtt <= 0 ? sample : c.rtt * 0.8 + sample * 0.2;
        c.bulk_out.round_trip(sample);
        c.clock.emplace_back(sample, ((t1 - t0) + (t1s - t2)) * 0.5);
        if (c.clock.size() > kClockSamples) c.clock.pop_front();
        if (!host_ && !c.peer && c.clock.size() == 1) client_countdown(c);
        if (host_ && c.player >= 0)
            if (Player* p = player_mut(u8(c.player))) p->ping_ms = u16(std::min(c.rtt, 65535.0));
        return;
    }
    case Msg::Bye: drop(c, host_ || c.peer ? "left" : "the host closed the session"); return;
    case Msg::State: {
        CarSnapshot s;
        if (!read_snapshot(r, s)) return;
        if (host_) {
            if (c.player < 0) return;
            s.player = u8(c.player); // a client speaks only for its own car
            Writer w;
            w.u8_(u8(Msg::State));
            write_snapshot(w, s);
            for (auto& o : conns_) // relay to the clients without a direct link to it
                if (o.get() != &c && o->player >= 0 && !direct_pair(u8(c.player), u8(o->player))) send_unreliable(*o, w);
        } else if (c.peer) {
            s.player = u8(c.player);
        } else if (int(s.player) == my_id_) {
            return;
        }
        Remote& rm = remotes_[s.player];
        if (rm.count == 0 || s.tick > rm.snap.tick) { // newest only (ticks restart with each Load)
            rm.snap = s;
            rm.recv_ms = arrived;
            ++rm.count;
        }
        return;
    }
    case Msg::Contact: {
        u8 target = r.u8_(), from = r.u8_();
        Event e;
        e.kind = Event::Kind::Contact;
        e.contact.tick = r.u32_();
        e.contact.point_x = r.f32_(), e.contact.point_z = r.f32_();
        e.contact.jx = r.f32_(), e.contact.jz = r.f32_();
        if (!r.ok()) return;
        // A peer or a client speaks only for itself.
        if (c.peer || host_) from = u8(c.player);
        if (c.player < 0 && host_) return;
        if (int(target) == my_id_ || (host_ && is_cpu_id(target))) { // (the host answers for its CPU cars)
            e.player = from;
            e.target = target;
            // Bound what another machine can do to our car (a hostile one could send anything).
            float j = std::hypot(e.contact.jx, e.contact.jz);
            const float kMaxImpulse = 60000; // N*s: ~a 2 t car changing speed by 30 m/s
            if (j > kMaxImpulse) e.contact.jx *= kMaxImpulse / j, e.contact.jz *= kMaxImpulse / j;
            push(std::move(e));
        } else if (host_) { // relay to its target
            Writer w;
            w.u8_(u8(Msg::Contact));
            w.u8_(target);
            w.u8_(from);
            w.u32_(e.contact.tick);
            w.f32_(e.contact.point_x), w.f32_(e.contact.point_z), w.f32_(e.contact.jx), w.f32_(e.contact.jz);
            for (auto& o : conns_)
                if (o->player == int(target) && !o->peer) send_reliable(*o, w);
        }
        return;
    }
    default: break;
    }
    if (c.peer) return; // peer links carry only race traffic
    if (no_mods() && (raw == kMsgBulk || raw == kMsgBulkAck || type == Msg::PkgRequest ||
                      type == Msg::PkgChunk || type == Msg::PackageSources)) return;
    if (raw == kMsgBulkAck) return c.bulk_out.acknowledge(r, arrived, t_now);
    if (raw == kMsgBulk) {
        if (c.player < 0) return; // not let in yet
        c.bulk_in.receive(r, arrived);
        while (std::optional<BulkPiece> p = c.bulk_in.next())
            for (const auto& [hash, in] : downloads_)
                if (in.request == p->request) { // (none: a download given up)
                    package_data(c, std::string(hash), p->total, p->offset, p->data);
                    break;
                }
        return;
    }

    if (host_) {
        if (type == Msg::Hello) {
            if (c.player >= 0) return;
            u16 version = r.u16_();
            std::string name = r.str(), car = r.str();
            u8 paint = r.u8_();
            std::string build = r.str();
            std::vector<std::string> eps{c.addr.to_string()};
            if (auto j = joins_.find(c.join_nonce); j != joins_.end() && !j->second.eps.empty())
                eps = j->second.eps; // as the relay server saw it (public first) and its LAN addresses
            if (c.join_nonce && !c.relay_key) binds_.erase(c.join_nonce); // came in directly: no relay needed
            u8 neps = r.u8_();
            for (u8 i = 0; i < neps && i < 4 && r.ok(); ++i) {
                std::string ep = r.str();
                if (std::find(eps.begin(), eps.end(), ep) == eps.end()) eps.push_back(ep);
            }
            const u8 caps = r.remaining() ? r.u8_() : u8(0); // (older games send none)
            // Direct-IP sessions (no relay server checks versions): the same release only. Through
            // a relay server, its min_online decides (docs/dev/ONLINE.md "Versions and updates").
            GameVersion theirs = parse_game_version(build).value_or(GameVersion{});
            // The joining player's disc, after the capabilities (older games send none: a Gran Turismo 3 release, the only
            // discs they raced).
            OnlineDisc disc;
            if (r.ok() && r.remaining() > 0) disc.id = r.str(), disc.name = r.str();
            std::string reject;
            if (!r.ok()) reject = "malformed hello";
            else if (version != kProtocolVersion) reject = protocol_mismatch(version);
            else if (!server_.valid() && compare_core(theirs, version_) != 0) reject = version_mismatch(theirs, version_);
            else if (disc.id != disc_.id) reject = disc_mismatch(disc_, disc);
            else if (phase_ != Phase::Lobby) reject = "a race is running";
            else if (int(players_.size()) >= kMaxPlayers) reject = "the session is full";
            if (!reject.empty()) {
                Writer w;
                w.u8_(u8(Msg::Reject));
                w.str(reject);
                send_reliable(c, w);
                c.close_at = t_now + 3000;
                return;
            }
            if (build != version_.to_string())
                LOG_WARN("Online: %s runs version %s (host %s)", name.c_str(), build.c_str(), version_.to_string().c_str());
            u8 id = 1;
            while (player(id)) ++id;
            c.player = id;
            if (moderated()) server_sent_ = -1e9; // refresh the operator roster
            Player p;
            p.id = id;
            p.name = name.empty() ? "Player " + std::to_string(id + 1) : name;
            p.car = car;
            p.paint = paint;
            p.endpoints = eps;
            p.caps = caps;
            p.relayed = c.relay_key != 0;
            players_.push_back(p);
            if (settings_.course_mod) cancel_start(); // a new guest needs the course too
            Writer w;
            w.u8_(u8(Msg::Welcome));
            w.u8_(id);
            put_u64(w, token_);
            w.str(version_.to_string()); // older games ignore it
            send_reliable(c, w);
            for (const auto& [pid, sources] : package_sources_)
                if (!sources.empty()) send_reliable(c, source_message(pid, sources));
            send_reliable(c, settings_msg());
            for (const auto& [pid, info] : car_info_) send_car_info(&c, pid, info);
            roster_dirty_ = true;
            LOG_INFO("Online: %s joined from %s as player %u", p.name.c_str(), c.addr.to_string().c_str(), unsigned(id));
            return;
        }
        if (c.player < 0) return;
        Player* p = player_mut(u8(c.player));
        if (!p) return;
        if (type == Msg::Flag) {
            u8 suspect = r.u8_(), kind = r.u8_();
            float value = r.f32_();
            if (!r.ok() || kind < 1 || kind > 5 || int(suspect) == c.player) return;
            Event e;
            e.kind = Event::Kind::Flag;
            e.player = suspect;
            e.flag = {FlagKind(kind), value, u8(c.player)};
            log_flag(e);
            push(std::move(e));
            return;
        }
        if (type == Msg::PkgRequest) {
            std::string hash = r.str();
            u8 owner = r.u8_();
            const u32 request = r.remaining() ? r.u32_() : 0; // (older games send none)
            if (!r.ok()) return;
            if (offers_.count(hash)) return serve_package(c, hash, request);
            if (downloads_.size() >= kMaxFetches && !downloads_.count(hash)) return package_error(c, hash, "not available");
            Incoming& in = downloads_[hash];
            in.waiting[c.player] = request;
            if (in.asked && !in.d.failed) return; // already fetching it from the owner
            Conn* oc = nullptr;
            for (auto& x : conns_)
                if (x->player == int(owner) && !x->peer && owner != 0) oc = x.get();
            if (!oc) {
                in.asked = true;
                return package_finished(hash, false, "not available");
            }
            in.asked = true;
            in.owner = owner;
            in.d = Download{};
            in.data.clear();
            send_reliable(*oc, package_request(hash, in));
            return;
        }
        if (type == Msg::PkgChunk) return package_chunk(c, r);
        if (type == Msg::PkgError) {
            std::string hash = r.str(), why = r.str();
            const auto it = downloads_.find(hash);
            if (r.ok() && it != downloads_.end() && it->second.owner == c.player) package_finished(hash, false, why);
            return;
        }
        if (raw == kMsgLink) {
            u8 peer = r.u8_();
            bool up = r.u8_() & 1;
            bool relayed = r.remaining() && (r.u8_() & 1);
            if (!r.ok()) return;
            std::pair<u8, u8> key{u8(c.player), peer};
            if (up) links_.insert(key);
            else links_.erase(key);
            if (up && relayed) relayed_.insert(key);
            else relayed_.erase(key);
            return;
        }
        switch (type) {
        case Msg::PackageSources: {
            if (r.u8_() != p->id || !r.ok()) break;
            auto sources = read_sources(r);
            if (!sources || *sources == package_sources_[p->id]) break;
            package_sources_[p->id] = std::move(*sources);
            broadcast_reliable(source_message(p->id, package_sources_[p->id]), &c);
            break;
        }
        case Msg::CourseReady: {
            const std::string hash = r.str();
            if (r.ok() && r.at_end() && settings_.course_mod && settings_.course_mod->hash == hash)
                p->course_ready = true;
            break;
        }
        case Msg::CarInfo: {
            ByteSpan info = r.bytes(r.remaining());
            if (info.size() > 1024) break;
            Bytes b(info.begin(), info.end());
            car_info_[u8(c.player)] = b;
            send_car_info(nullptr, u8(c.player), b);
            Event e;
            e.kind = Event::Kind::CarInfo;
            e.player = u8(c.player);
            push(std::move(e));
            break;
        }
        case Msg::Car:
            p->car = r.str();
            p->paint = r.u8_();
            p->ready = r.u8_() != 0;
            if (settings_.course_mod && !p->course_ready) p->ready = false;
            roster_dirty_ = true;
            break;
        case Msg::Loaded:
            p->loaded = true;
            roster_dirty_ = true;
            break;
        case Msg::Finish:
        case Msg::Retire: {
            Event e;
            e.kind = type == Msg::Finish ? Event::Kind::Finish : Event::Kind::Retire;
            r.u8_();
            e.player = u8(c.player);
            if (type == Msg::Finish) e.time = r.f64_(), e.best = r.f64_();
            Writer w;
            w.u8_(u8(type));
            w.u8_(e.player);
            if (type == Msg::Finish) w.f64_(e.time), w.f64_(e.best);
            broadcast_reliable(w, &c);
            push(std::move(e));
            break;
        }
        default: break;
        }
        return;
    }

    // Client, from the host.
    switch (type) {
    case Msg::PkgRequest: { // the host fetches our package for another player
        std::string hash = r.str();
        r.u8_(); // the owner: us
        const u32 request = r.remaining() ? r.u32_() : 0;
        if (r.ok()) serve_package(c, hash, request);
        break;
    }
    case Msg::PkgChunk: package_chunk(c, r); break;
    case Msg::Kick: {
        std::string why = r.str();
        Event e;
        e.kind = Event::Kind::Rejected;
        e.text = why.empty() ? "removed by the host" : why;
        shut_down();
        push(std::move(e));
        break;
    }
    case Msg::PkgError: {
        std::string hash = r.str(), why = r.str();
        if (r.ok()) package_finished(hash, false, why);
        break;
    }
    case Msg::Welcome: {
        my_id_ = r.u8_();
        token_ = get_u64(r);
        // Direct-IP: the same release only (a host too old to check sends no version).
        GameVersion host_version = r.remaining() ? parse_game_version(r.str()).value_or(GameVersion{}) : GameVersion{};
        if (!server_.valid() && compare_core(host_version, version_) != 0) {
            std::string why = version_mismatch(version_, host_version);
            LOG_WARN("Online: %s", why.c_str());
            close(); // tells the host we left
            Event e;
            e.kind = Event::Kind::Rejected;
            e.text = why;
            push(std::move(e));
            return;
        }
        if (!my_sources_.empty()) send_reliable(c, source_message(u8(my_id_), my_sources_));
        if (!my_car_info_.empty()) set_car_info(my_car_info_);
        push(kind_event(Event::Kind::Joined));
        LOG_INFO("Online: joined as player %d", my_id_);
        break;
    }
    case Msg::Reject: {
        std::string why = r.str();
        // An older host (protocol 3 and before) says only "different game version (protocol <ours>, host <its>)".
        if (unsigned theirs = 0, host = 0; std::sscanf(why.c_str(), "different game version (protocol %u, host %u)", &theirs, &host) == 2 &&
                                          host < kProtocolVersion)
            why = "the host has an older version of the game (online protocol " + std::to_string(host) + ", yours " +
                  std::to_string(kProtocolVersion) + "): the host needs to update";
        LOG_WARN("Online: the host refused: %s", why.c_str());
        Event e;
        e.kind = Event::Kind::Rejected;
        e.text = why;
        shut_down();
        push(std::move(e));
        break;
    }
    case Msg::Roster: {
        std::vector<Player> list;
        u8 n = r.u8_();
        for (u8 i = 0; i < n && r.ok(); ++i) {
            Player p;
            p.id = r.u8_();
            p.name = r.str();
            p.car = r.str();
            p.paint = r.u8_();
            u8 f = r.u8_();
            p.ready = f & 1;
            p.loaded = f & 2;
            p.relayed = f & 4;
            p.ping_ms = r.u16_();
            u8 ne = r.u8_();
            for (u8 k = 0; k < ne && r.ok(); ++k) p.endpoints.push_back(r.str());
            list.push_back(p);
        }
        if (!r.ok()) break;
        RelayWait wait;
        if (r.remaining() >= 5) { // the host waits for the relay's link slots
            wait.waiting = r.u8_() & 1;
            wait.position = r.u16_();
            u16 ws = r.u16_();
            wait.wait_s = ws == kWaitUnknown ? -1 : int(ws);
        }
        wait_ = wait;
        players_ = std::move(list);
        // Peers no longer in the session: drop their links.
        for (size_t i = 0; i < conns_.size();) {
            if (conns_[i]->peer && !player(u8(conns_[i]->player))) conns_.erase(conns_.begin() + ptrdiff_t(i));
            else ++i;
        }
        for (auto it = punches_.begin(); it != punches_.end();) it = player(it->first) ? std::next(it) : punches_.erase(it);
        std::erase_if(package_sources_, [&](const auto& entry) { return !player(entry.first); });
        for (auto it = car_info_.begin(); it != car_info_.end();)
            it = player(it->first) || is_cpu_id(it->first) ? std::next(it) : car_info_.erase(it); // (CPU cars stay)
        push(kind_event(Event::Kind::Roster));
        break;
    }
    case Msg::PackageSources: {
        const u8 id = r.u8_();
        if (r.ok() && id < kMaxPlayers)
            if (auto sources = read_sources(r)) package_sources_[id] = std::move(*sources);
        break;
    }
    case Msg::CarInfo: {
        u8 id = r.u8_();
        ByteSpan info = r.bytes(r.remaining());
        if (!r.ok() || info.size() > 1024) break;
        car_info_[id] = Bytes(info.begin(), info.end());
        Event e;
        e.kind = Event::Kind::CarInfo;
        e.player = id;
        push(std::move(e));
        break;
    }
    case Msg::Settings: {
        Settings s;
        s.course = r.str();
        s.laps = r.u8_();
        const u8 mods = r.u8_();
        s.allow_mods = mods & 1;
        const u8 policy = (mods >> 1) & 3;
        if (policy <= u8(HudPolicy::Full)) s.hud_overlays = HudPolicy(policy);
        s.ghost_ping_ms = r.u16_();
        s.stock_only = r.u8_() & 1;
        s.max_ps = r.u16_();
        s.car_class = r.u8_();
        s.category = r.u8_();
        s.drive = r.u8_();
        s.aspiration = r.u8_();
        s.tires = r.u16_();
        s.tire_wear = r.u8_() & 1;
        s.stock_settings = r.u8_() & 1;
        s.cpu_place = r.u8_();
        const int n = r.u8_();
        if (n > kMaxCpuCars) return drop(c, "invalid CPU car count");
        for (int k = 0; k < n && r.ok(); ++k) {
            Settings::CpuCar car;
            car.paint = r.u8_();
            car.skill = r.u8_();
            ByteSpan d = r.bytes(car.driver.size());
            if (r.ok()) std::copy(d.begin(), d.end(), car.driver.begin());
            s.cpu.push_back(car);
        }
        s.cpu_place = u8(std::min<size_t>(s.cpu_place, s.cpu.size()));
        s.favorites_only = r.u8_() & 1;
        // Protocol 8 always says whether the course needs a package, even for a disc course.
        const u8 mod_course = r.u8_();
        if (!r.ok() || mod_course > 1) return drop(c, "invalid lobby settings");
        if (no_mods() && (mod_course || s.allow_mods || s.hud_overlays != HudPolicy::Off))
            return drop(c, "Host settings violate the server's stock rules");
        if (mod_course) {
            CourseMod mod{r.str(), r.u32_(), r.str()};
            if (!r.ok() || s.course.empty() || mod.hash.size() != 64 ||
                mod.hash.find_first_not_of("0123456789abcdef") != std::string::npos || !mod.size || mod.size > kMaxPackage ||
                mod.name.empty() || std::any_of(mod.name.begin(), mod.name.end(), [](unsigned char ch) { return ch < 32; }))
                return drop(c, "invalid course download");
            s.course_mod = std::move(mod);
        }
        if (!r.at_end()) return drop(c, "invalid lobby settings");
        if (s.course_mod != settings_.course_mod || s.course != settings_.course) {
            if (settings_.course_mod) downloads_.erase(settings_.course_mod->hash);
            course_confirmed_ = false;
        }
        settings_ = s;
        Event e;
        e.kind = Event::Kind::Settings;
        e.course = s.course;
        e.laps = s.laps;
        push(std::move(e));
        break;
    }
    case Msg::Load: {
        Event e;
        e.kind = Event::Kind::Load;
        e.course = r.str();
        if (settings_.course_mod && (!course_confirmed_ || settings_.course != e.course))
            return drop(c, "the required course is not installed");
        settings_.course = e.course;
        e.laps = settings_.laps = r.u8_();
        u8 n = r.u8_();
        for (u8 i = 0; i < n && r.ok(); ++i) e.grid.push_back(r.u8_());
        if (!r.ok()) break;
        grid_ = e.grid;
        remotes_.clear();
        start_host_ms_ = 0;
        race_hud_policy_ = settings_.hud_overlays;
        phase_ = Phase::Loading;
        push(std::move(e));
        break;
    }
    case Msg::Go: {
        const double start = r.f64_(); // host clock
        if (!r.ok() || !std::isfinite(start) || start <= 0 || phase_ != Phase::Loading) break;
        start_host_ms_ = start;
        client_countdown(c);
        break;
    }
    case Msg::Finish:
    case Msg::Retire: {
        Event e;
        e.kind = type == Msg::Finish ? Event::Kind::Finish : Event::Kind::Retire;
        e.player = r.u8_();
        if (type == Msg::Finish) e.time = r.f64_(), e.best = r.f64_();
        if (r.ok()) push(std::move(e));
        break;
    }
    case Msg::Lobby:
        race_hud_policy_ = HudPolicy::Off;
        phase_ = Phase::Lobby;
        remotes_.clear();
        start_host_ms_ = 0;
        for (Player& p : players_) p.loaded = false;
        push(kind_event(Event::Kind::Lobby));
        break;
    default: break;
    }
}

void Session::poll() {
    if (!sock_.is_open()) return;
    const double t = now();
    std::deque<Datagram> in;
    {
        std::lock_guard<std::mutex> lock(rx_mu_);
        in.swap(rx_q_);
    }
    for (const Datagram& d : in) {
        if (!sock_.is_open()) break;
        handle_datagram(d.from, d.data, d.arrived);
    }
    if (!sock_.is_open()) return;
    // Time-outs and rejected peers.
    for (size_t i = 0; i < conns_.size();) {
        Conn& c = *conns_[i];
        if ((c.close_at > 0 && t > c.close_at) || t - c.last_recv > kTimeoutMs) {
            drop(c, c.close_at > 0 ? "rejected" : "connection timed out");
            if (!sock_.is_open()) return;
            continue;
        }
        if (c.out.size() > kMaxUnacked) {
            drop(c, "does not acknowledge messages");
            if (!sock_.is_open()) return;
            continue;
        }
        ++i;
    }
    if (host_ && (roster_dirty_ || (players_.size() > 1 && t - last_roster_ > kRosterRefreshMs))) {
        broadcast_reliable(roster_msg());
        if (roster_dirty_) push(kind_event(Event::Kind::Roster));
        roster_dirty_ = false;
        last_roster_ = t;
    }
    server_tick(t);
    if (!sock_.is_open()) return;
    punch(t);
    // Host: until the countdown starts, a guest that has not answered the start signal gets another copy of it as often as
    // a state in the race. (Out of order as well: a copy is taken as the signal itself, and what follows it is ignored.)
    const bool again = host_ && phase_ == Phase::Racing && t < start_host_ms_ && t - go_sent_ >= kGoEveryMs;
    if (again) go_sent_ = t;
    for (auto& c : conns_) {
        if (t - c->last_ping > kPingMs) {
            Writer w;
            w.u8_(u8(Msg::Ping));
            w.f64_(t);
            send_unreliable(*c, w);
            c->last_ping = t;
        }
        if (c->bulk_in.ack_owed()) {
            Writer w;
            w.u8_(kMsgBulkAck);
            c->bulk_in.write_ack(w, t);
            send_unreliable(*c, w);
        }
        pump_transfers(*c);
        if (again)
            for (const Conn::Out& o : c->out)
                if (o.sent >= 0 && o.msg[0] == u8(Msg::Go)) c->unreliable.push_back(o.msg);
        flush(*c, t);
    }
    if (phase_ != Phase::Lobby) return; // package data never flows during a race
    // After everyone's own messages. The first in line changes: the later ones wait behind it in our uplink.
    int sharing = 0;
    double pace = 0;
    for (const auto& c : conns_)
        if (!c->bulk_out.idle() || (!c->sends.empty() && c->sends.front().request)) ++sharing, pace += c->bulk_out.pace();
    if (!sharing) return;
    ++bulk_turn_;
    for (size_t i = 0; i < conns_.size(); ++i) pump_bulk(*conns_[(i + bulk_turn_) % conns_.size()], t, sharing, pace / sharing);
}

std::optional<Event> Session::next_event() {
    if (events_.empty()) return std::nullopt;
    Event e = std::move(events_.front());
    events_.pop_front();
    return e;
}

// --- lobby ---

void Session::send_car_info(Conn* to, u8 id, const Bytes& info) {
    Writer w;
    w.u8_(u8(Msg::CarInfo));
    w.u8_(id);
    w.bytes(info);
    if (to) send_reliable(*to, w);
    else broadcast_reliable(w);
}

void Session::set_car_info(const Bytes& info) {
    if (info.size() > 1024) return;
    my_car_info_ = info;
    if (my_id_ >= 0) car_info_[u8(my_id_)] = info;
    if (host_) {
        send_car_info(nullptr, 0, info);
        push([] { Event e; e.kind = Event::Kind::CarInfo; e.player = 0; return e; }());
        return;
    }
    if (Conn* h = host_conn(); h && my_id_ >= 0) {
        Writer w;
        w.u8_(u8(Msg::CarInfo));
        w.bytes(info);
        send_reliable(*h, w);
    }
}

const Bytes* Session::car_info(u8 id) const {
    auto it = car_info_.find(id);
    return it == car_info_.end() ? nullptr : &it->second;
}

void Session::set_car(const std::string& car, u8 paint) {
    if (host_) {
        if (Player* p = player_mut(0)) p->car = car, p->paint = paint, roster_dirty_ = true;
        return;
    }
    Player* me = my_id_ >= 0 ? player_mut(u8(my_id_)) : nullptr;
    bool ready = me && me->ready;
    if (me) me->car = car, me->paint = paint;
    if (Conn* h = host_conn()) send_car(*h, car, paint, ready);
}

void Session::send_car(Conn& host, const std::string& car, u8 paint, bool ready) {
    Writer w;
    w.u8_(u8(Msg::Car));
    w.str(car);
    w.u8_(paint);
    w.u8_(ready ? 1 : 0);
    send_reliable(host, w);
}

void Session::set_ready(bool ready) {
    if (host_) {
        if (Player* p = player_mut(0)) p->ready = ready, roster_dirty_ = true;
        return;
    }
    Player* me = my_id_ >= 0 ? player_mut(u8(my_id_)) : nullptr;
    Conn* h = host_conn();
    if (!me || !h) return;
    if (ready && !course_ready()) return;
    me->ready = ready;
    send_car(*h, me->car, me->paint, ready);
}

void Session::set_settings(const Settings& requested) {
    if (!host_) return;
    Settings s = requested;
    if (no_mods()) {
        s.allow_mods = false;
        s.hud_overlays = HudPolicy::Off;
        if (s.course_mod) return;
    }
    if (settings_.course_mod != s.course_mod || (s.course_mod && settings_.course != s.course)) {
        cancel_start();
        for (Player& p : players_) p.course_ready = p.ready = false;
        roster_dirty_ = true;
        // An abandoned course can be much larger than the next one. Stop sending it. What is already on its
        // way names the old request (to older games it precedes the new Settings), so a later selection starts cleanly
        // at offset zero.
        if (settings_.course_mod && (!s.course_mod || settings_.course_mod->hash != s.course_mod->hash)) {
            const std::string& old = settings_.course_mod->hash;
            for (auto& c : conns_)
                for (auto* sends : {&c->sends, &c->bulk_sends})
                    std::erase_if(*sends, [&](const Conn::Send& send) { return send.hash == old; });
            offers_.erase(old);
        }
    }
    settings_ = s;
    if (settings_.hud_overlays > HudPolicy::Full) settings_.hud_overlays = HudPolicy::Off;
    settings_.laps = std::clamp(s.laps, 1, 99);
    broadcast_reliable(settings_msg());
}

void Session::confirm_course(const std::string& hash) {
    if (host_ || !joined() || !in_lobby() || course_confirmed_ || !settings_.course_mod || settings_.course_mod->hash != hash) return;
    if (Conn* h = host_conn()) {
        Writer w;
        w.u8_(u8(Msg::CourseReady));
        w.str(hash);
        send_reliable(*h, w);
        course_confirmed_ = true;
    }
}

bool Session::course_ready() const {
    if (!settings_.course_mod) return true;
    if (!host_) return course_confirmed_;
    for (const Player& p : players_)
        if (p.id && !p.course_ready) return false;
    return true;
}

std::string Session::course_problem() const {
    if (course_ready()) return {};
    if (!host_) return "You need the host's course to race";
    for (const Player& p : players_)
        if (p.id && !p.course_ready) return "Waiting for " + p.name + " to install the course";
    return {};
}

bool Session::all_ready() const {
    if (!host_ || players_.size() < 2 || !course_ready()) return false;
    for (const Player& p : players_)
        if (!p.ready && p.id != 0) return false;
    return true;
}

void Session::load() {
    if (!host_ || !course_ready()) return;
    if (server_.valid() && registered_ && relay_links_needed() > 0) {
        if (wait_.waiting) return;
        // Link slots first: server_tick asks, the Load goes out once they are granted.
        wait_ = RelayWait{};
        wait_.waiting = true;
        reserve_started_ = now();
        reserve_sent_ = reserve_heard_ = 0;
        reserve_links_ = 0;
        roster_dirty_ = true;
        LOG_INFO("Online: asking the relay server for %d link slots", relay_links_needed());
        return;
    }
    start_load();
}

void Session::cancel_start() {
    if (!host_ || !wait_.waiting) return;
    wait_ = RelayWait{};
    roster_dirty_ = true;
    release_slots();
}

void Session::release_slots() {
    if (!server_.valid() || !registered_) return;
    Writer w = rv_request(Rv::Release, cookie_, relay_version());
    w.str(code_);
    put_u64(w, token_);
    send_server(w);
}

int Session::relay_links_needed() const {
    if (!host_ || !server_.valid()) return 0;
    int n = 0;
    for (const auto& c : conns_) // players connected to us through the relay
        if (!c->peer && c->player >= 0 && c->relay_key && c->close_at == 0) ++n;
    // Pairs of players: only those both report as direct need no slot (one still punching counts).
    for (const Player& a : players_)
        for (const Player& b : players_)
            if (a.id && b.id && a.id < b.id &&
                (!direct_pair(a.id, b.id) || relayed_.count({a.id, b.id}) || relayed_.count({b.id, a.id})))
                ++n;
    return std::min(n, kMaxLinks);
}

void Session::start_load() {
    race_hud_policy_ = settings_.hud_overlays;
    phase_ = Phase::Loading;
    remotes_.clear();
    start_host_ms_ = 0;
    for (Player& p : players_) p.loaded = false;
    Event e;
    e.kind = Event::Kind::Load;
    e.course = settings_.course;
    e.laps = settings_.laps;
    // The players, with the CPU cars around them: cpu_place of them ahead (docs/dev/ONLINE.md "CPU cars").
    const size_t place = std::min<size_t>(settings_.cpu_place, settings_.cpu.size());
    for (size_t k = 0; k < place; ++k) e.grid.push_back(u8(kCpuId + k));
    for (const Player& p : players_) e.grid.push_back(p.id);
    for (size_t k = place; k < settings_.cpu.size(); ++k) e.grid.push_back(u8(kCpuId + k));
    grid_ = e.grid;
    Writer w;
    w.u8_(u8(Msg::Load));
    w.str(settings_.course);
    w.u8_(u8(settings_.laps));
    w.u8_(u8(e.grid.size()));
    for (u8 id : e.grid) w.u8_(id);
    broadcast_reliable(w);
    roster_dirty_ = true;
    push(std::move(e));
}

void Session::loaded() {
    if (host_) {
        if (Player* p = player_mut(0)) p->loaded = true, roster_dirty_ = true;
        return;
    }
    Conn* h = host_conn();
    if (!h) return;
    Writer w;
    w.u8_(u8(Msg::Loaded));
    send_reliable(*h, w);
}

bool Session::all_loaded() const {
    if (!host_) return false;
    for (const Player& p : players_)
        if (!p.loaded) return false;
    return !players_.empty();
}

// Go can arrive before the first Pong. A zero offset is a valid measurement, but
// assuming it without a sample can start a client a whole countdown early. Keep the
// host's target so the first sample translates the original instant, even over a relay.
void Session::client_countdown(const Conn& host) {
    if (phase_ != Phase::Loading || start_host_ms_ <= 0 || host.clock.empty()) return;
    phase_ = Phase::Racing;
    Event e;
    e.kind = Event::Kind::Go;
    e.start_at_ms = race_start_ms();
    push(std::move(e));
}

void Session::go(u32 delay_ms) {
    if (!host_) return;
    phase_ = Phase::Racing;
    start_host_ms_ = now() + double(delay_ms);
    go_sent_ = 0;
    Writer w;
    w.u8_(u8(Msg::Go));
    w.f64_(start_host_ms_);
    broadcast_reliable(w);
    Event e;
    e.kind = Event::Kind::Go;
    e.start_at_ms = start_host_ms_;
    push(std::move(e));
}

void Session::lobby() {
    if (!host_) return;
    if (reserved_) release_slots(); // the race's link slots are free for the next lobby
    reserved_ = false;
    race_hud_policy_ = HudPolicy::Off;
    phase_ = Phase::Lobby;
    remotes_.clear();
    start_host_ms_ = 0;
    for (Player& p : players_) p.loaded = false, p.ready = false;
    Writer w;
    w.u8_(u8(Msg::Lobby));
    broadcast_reliable(w);
    roster_dirty_ = true;
    push(kind_event(Event::Kind::Lobby));
}

// --- race ---

void Session::send_state(const CarSnapshot& s) {
    if (!joined()) return;
    CarSnapshot me = s;
    me.player = u8(my_id_);
    Writer w;
    w.u8_(u8(Msg::State));
    write_snapshot(w, me);
    // Host: to every client. Client: to the host (it plays too, and relays for pairs
    // without a direct link) and to every directly linked peer.
    for (auto& c : conns_)
        if (c->close_at == 0 && (c->player >= 0 || !host_)) send_unreliable(*c, w);
}

void Session::send_cpu_state(const CarSnapshot& s) {
    if (!host_ || !is_cpu_id(s.player)) return;
    Writer w;
    w.u8_(u8(Msg::State));
    write_snapshot(w, s);
    for (auto& c : conns_)
        if (c->close_at == 0 && c->player >= 0 && !c->peer) send_unreliable(*c, w);
}

void Session::send_cpu_finish(u8 id, double race_time, double best_lap) {
    if (!host_ || !is_cpu_id(id)) return;
    broadcast_finish(id, race_time, best_lap);
}

void Session::set_cpu_car_info(int k, const Bytes& info) {
    if (!host_ || k < 0 || k >= kMaxCpuCars || info.size() > 1024) return;
    const u8 id = u8(kCpuId + k);
    if (auto it = car_info_.find(id); it != car_info_.end() && it->second == info) return;
    car_info_[id] = info;
    send_car_info(nullptr, id, info);
}

void Session::send_finish(double race_time, double best_lap) {
    if (!joined()) return;
    broadcast_finish(u8(my_id_), race_time, best_lap);
}

void Session::broadcast_finish(u8 id, double race_time, double best_lap) {
    Writer w;
    w.u8_(u8(Msg::Finish));
    w.u8_(id);
    w.f64_(race_time);
    w.f64_(best_lap);
    broadcast_reliable(w);
}

void Session::send_contact(u8 target, const Event::Hit& h, int from) {
    if (!joined() || int(target) == my_id_) return;
    if (from < 0 || !host_ || !is_cpu_id(u8(from))) from = my_id_; // (only the host speaks for a CPU car)
    Writer w;
    w.u8_(u8(Msg::Contact));
    w.u8_(target);
    w.u8_(u8(from));
    w.u32_(h.tick);
    w.f32_(h.point_x), w.f32_(h.point_z), w.f32_(h.jx), w.f32_(h.jz);
    // Straight to them when we have a link (host: every client), else through the host.
    if (Conn* p = host_ ? nullptr : peer_conn(target)) return send_reliable(*p, w);
    if (host_) {
        for (auto& c : conns_)
            if (c->player == int(target) && !c->peer) return send_reliable(*c, w);
        return;
    }
    if (Conn* hc = host_conn()) send_reliable(*hc, w);
}

void Session::log_flag(const Event& e) {
    FlagRecord r;
    r.suspect = e.player, r.reporter = e.flag.reporter, r.kind = e.flag.kind, r.value = e.flag.value;
    if (const Player* p = player(r.suspect)) r.suspect_name = p->name;
    if (const Player* p = player(r.reporter)) r.reporter_name = p->name;
    for (const FlagRecord& f : flag_log_) // one line per suspect, kind and reporter
        if (f.suspect == r.suspect && f.kind == r.kind && f.reporter == r.reporter) return;
    LOG_WARN("Online: %s flagged by %s: %s (%.1f)", r.suspect_name.c_str(), r.reporter_name.c_str(), flag_text(r.kind), r.value);
    flag_log_.push_back(r);
    if (flag_log_.size() > 50) flag_log_.erase(flag_log_.begin());
}

void Session::report_flag(u8 suspect, FlagKind kind, float value) {
    if (!joined() || int(suspect) == my_id_) return;
    if (host_) {
        Event e;
        e.kind = Event::Kind::Flag;
        e.player = suspect;
        e.flag = {kind, value, 0};
        log_flag(e);
        push(std::move(e));
        return;
    }
    Conn* h = host_conn();
    if (!h) return;
    Writer w;
    w.u8_(u8(Msg::Flag));
    w.u8_(suspect);
    w.u8_(u8(kind));
    w.f32_(value);
    send_reliable(*h, w);
}

void Session::kick(u8 id, const std::string& reason) {
    if (!host_ || id == 0) return;
    for (auto& c : conns_)
        if (c->player == int(id) && !c->peer) {
            Writer w;
            w.u8_(u8(Msg::Kick));
            w.str(reason);
            send_reliable(*c, w);
            c->close_at = now() + 1500; // dropped once it heard (or after 1.5 s)
            LOG_INFO("Online: removed player %u (%s)", unsigned(id), reason.c_str());
        }
    // Gone from the roster at once (no more races with them).
    players_.erase(std::remove_if(players_.begin(), players_.end(), [&](const Player& p) { return p.id == id; }), players_.end());
    roster_dirty_ = true;
}

void Session::retire() {
    if (!joined()) return;
    Writer w;
    w.u8_(u8(Msg::Retire));
    w.u8_(u8(my_id_));
    broadcast_reliable(w);
}

// --- mod packages ---

namespace {
constexpr size_t kChunk = 1000;
constexpr size_t kChunksInFlight = 24;
constexpr int kBulkPerPoll = 256;             // datagrams, all transfers together: a fast LAN must not hold up a frame
constexpr double kRelayLobbyRate = 30e3 / 1000; // bytes per ms: under the relay's lobby channel limit (32e3 a second)
} // namespace

u32 Session::package_limit(u8 owner) const {
    // A join code can yield a direct connection. Only lobby traffic through
    // the relay is capped, including the owner's upload to the host.
    const Conn* h = host_conn();
    const Player* p = player(owner);
    return package_limit_for_link((h && h->relay_key) || (p && p->relayed));
}

void Session::offer_package(const std::string& hash, Bytes blob) {
    offer_package(hash, std::make_shared<const Bytes>(std::move(blob)));
}

void Session::offer_package(const std::string& hash, std::shared_ptr<const Bytes> blob) {
    if (no_mods()) return;
    if (blob && !blob->empty() && blob->size() <= kMaxPackage) offers_[hash] = std::move(blob);
}

const Session::Download* Session::download(const std::string& hash) const {
    auto it = downloads_.find(hash);
    return it == downloads_.end() ? nullptr : &it->second.d;
}

std::shared_ptr<const Bytes> Session::take_package(const std::string& hash) {
    auto it = downloads_.find(hash);
    if (it == downloads_.end() || !it->second.d.done) return {};
    auto b = std::move(it->second.complete);
    downloads_.erase(it);
    return b;
}

void Session::serve_package(Conn& to, const std::string& hash, u32 request) {
    auto it = offers_.find(hash);
    if (it == offers_.end()) return package_error(to, hash, "not available");
    if (it->second->size() > package_limit_for_link(to.relay_key != 0))
        return package_error(to, hash, "exceeds the 32 MiB relay limit");
    if (to.no_bulk) request = 0;
    for (Conn::Send& s : to.sends)
        if (s.hash == hash) { // already on its way
            if (s.request != request) s.request = request, s.offset = 0; // asked again, from the start
            return;
        }
    to.sends.push_back({hash, it->second, 0, request});
}

void Session::package_error(Conn& to, const std::string& hash, const std::string& why) {
    Writer w;
    w.u8_(u8(Msg::PkgError));
    w.str(hash);
    w.str(why);
    send_reliable(to, w);
}

void Session::pump_transfers(Conn& c) {
    if (phase_ != Phase::Lobby) return; // never during a race
    while (!c.sends.empty() && !c.sends.front().request && c.out.size() < kChunksInFlight) {
        Conn::Send& s = c.sends.front();
        size_t n = std::min(kChunk, s.blob->size() - s.offset);
        Writer w;
        w.u8_(u8(Msg::PkgChunk));
        w.str(s.hash);
        w.u32_(u32(s.blob->size()));
        w.u32_(u32(s.offset));
        w.bytes(ByteSpan(s.blob->data() + s.offset, n));
        send_reliable(c, w);
        s.offset += n;
        if (s.offset >= s.blob->size()) c.sends.pop_front();
    }
}

void Session::pump_bulk(Conn& c, double t, int sharing, double fair_pace) {
    BulkSender& b = c.bulk_out;
    b.tick(t, sharing, fair_pace, t - c.last_recv < 1000);
    if (b.stuck()) return leave_bulk(c);
    if (c.relay_key) {
        c.relay_bytes = std::clamp(c.relay_bytes, -32e3, 0.0) + std::min(t - c.relay_at, 100.0) * kRelayLobbyRate;
        c.relay_at = t;
    }
    for (int n = std::max(1, kBulkPerPoll / sharing); n > 0 && b.may_send() && (!c.relay_key || c.relay_bytes > 0); --n) {
        if (!b.repeats()) {
            if (b.full() || c.sends.empty() || !c.sends.front().request) return;
            Conn::Send& s = c.sends.front();
            const size_t size = std::min(kBulkPiece, s.blob->size() - s.offset);
            b.add(s.request, s.blob, s.offset, size);
            s.offset += size;
            if (s.offset >= s.blob->size()) {
                std::erase_if(c.bulk_sends, [&](const Conn::Send& x) { return !b.missing(x.request); });
                c.bulk_sends.push_back(std::move(s));
                c.sends.pop_front();
            }
        }
        Writer m, w;
        m.u8_(kMsgBulk);
        b.write(m);
        w.bytes(ByteSpan(reinterpret_cast<const u8*>(kMagic), 4));
        w.u16_(kProtocolVersion);
        w.u16_(c.recv_next);
        w.u8_(0);
        w.u8_(1);
        w.u16_(u16(m.data.size()));
        w.bytes(m.data);
        if (!send_datagram(c, w)) return; // the socket is full: at the next poll
        b.sent(t);
    }
}

void Session::leave_bulk(Conn& c) {
    LOG_INFO("Online: package data does not get through to %s: over the reliable channel instead", c.addr.to_string().c_str());
    c.sends.insert(c.sends.begin(), c.bulk_sends.begin(), c.bulk_sends.end());
    std::erase_if(c.sends, [&](Conn::Send& s) {
        const std::optional<size_t> from = s.request ? c.bulk_out.missing(s.request) : std::nullopt;
        if (from) s.offset = *from;
        s.request = 0;
        return s.offset >= s.blob->size(); // (it got there)
    });
    c.bulk_sends.clear();
    c.bulk_out = BulkSender();
    c.no_bulk = true;
}

Writer Session::package_request(const std::string& hash, Incoming& in) {
    in.request = ++requests_;
    Writer w;
    w.u8_(u8(Msg::PkgRequest));
    w.str(hash);
    w.u8_(in.owner);
    w.u32_(in.request); // we take it over the bulk channel (older games ignore this and use the reliable one)
    return w;
}

void Session::request_package(const std::string& hash, u8 owner, u32 size) {
    if (no_mods()) return;
    Incoming& in = downloads_[hash];
    if (in.d.done) return;
    if (in.asked && !in.d.failed) {
        // A guest may already be fetching this through us when we accept.
        if (host_ && in.waiting.emplace(0, 0).second) {
            if (size && in.d.total && size != in.d.total) return package_finished(hash, false, "bad transfer");
            if (size) in.d.total = size;
        }
        return;
    }
    in = Incoming{};
    in.asked = true;
    in.owner = owner;
    in.d.total = size;
    if (host_) in.waiting[0] = 0;
    // The host may also accept after forwarding is complete. A verified
    // package in the session cache still needs to reach the installer.
    if (auto it = offers_.find(hash); it != offers_.end()) {
        if (size && it->second->size() != size) return package_finished(hash, false, "bad transfer");
        in.complete = it->second;
        in.d.total = in.d.received = u32(in.complete->size());
        return package_finished(hash, true, "");
    }
    if (size > package_limit(owner)) return package_finished(hash, false, "package too large for this connection");
    if (host_) {
        for (auto& c : conns_)
            if (c->player == int(owner) && !c->peer) {
                send_reliable(*c, package_request(hash, in));
                return;
            }
        package_finished(hash, false, "that player is gone");
    } else if (Conn* h = host_conn()) {
        send_reliable(*h, package_request(hash, in));
    }
}

void Session::package_finished(const std::string& hash, bool ok, const std::string& why) {
    auto it = downloads_.find(hash);
    if (it == downloads_.end() || it->second.d.done) return;
    Incoming& in = it->second;
    in.d.done = ok;
    in.d.failed = !ok;
    if (ok && !in.complete) in.complete = std::make_shared<const Bytes>(std::move(in.data));
    const bool self = !host_ || in.waiting.count(0);
    if (host_) {
        if (ok) offers_[hash] = in.complete;
        for (const auto& [pid, request] : in.waiting) {
            if (pid == 0) continue;
            for (auto& c : conns_)
                if (c->player == pid && !c->peer) {
                    if (ok) serve_package(*c, hash, request);
                    else package_error(*c, hash, why);
                }
        }
        in.waiting.clear();
    }
    if (self) {
        Event e;
        e.kind = ok ? Event::Kind::PackageDone : Event::Kind::PackageFailed;
        e.text = hash;
        e.course = why;
        push(std::move(e));
        if (!ok) in.data = Bytes{};
    } else if (host_) {
        downloads_.erase(it); // only relayed for others: the copy is in offers_
    }
}

void Session::package_chunk(Conn& from, Reader& r) {
    std::string hash = r.str();
    u32 total = r.u32_(), offset = r.u32_();
    ByteSpan data = r.bytes(r.remaining());
    if (!r.ok()) return;
    // The sender may turn to this channel midway. It goes on from the last piece it knows we have, or before.
    if (auto it = downloads_.find(hash); it != downloads_.end() && (!host_ || from.player == it->second.owner)) {
        Incoming& in = it->second;
        if (in.request && offset < in.data.size()) in.data.resize(offset);
        in.request = 0; // (pieces still on their way are late)
    }
    package_data(from, hash, total, offset, data);
}

void Session::package_data(Conn& from, const std::string& hash, u32 total, u32 offset, ByteSpan data) {
    auto it = downloads_.find(hash);
    if (it == downloads_.end() || it->second.d.done || it->second.d.failed) return; // not asked for
    Incoming& in = it->second;
    if (host_ && from.player != in.owner) return;
    if (total == 0 || total > package_limit_for_link(from.relay_key != 0) ||
        (in.d.total && total != in.d.total) || offset != in.data.size() ||
        (!host_ && settings_.course_mod && hash == settings_.course_mod->hash && total != settings_.course_mod->size) ||
        data.empty() || data.size() > total - offset)
        return package_finished(hash, false, "bad transfer");
    // Reserve the advertised size for a download we accepted. When forwarding
    // an unknown offer, grow with the bytes received, never past the total.
    if ((!offset && in.d.total) ||
        (offset + data.size() > in.data.capacity() && in.data.capacity() > total / 2))
        in.data.reserve(total);
    in.d.total = total;
    in.data.insert(in.data.end(), data.begin(), data.end());
    in.d.received = u32(in.data.size());
    if (in.data.size() < total) return;
    if (sha256_hex(in.data) != hash) return package_finished(hash, false, "the package does not match its hash");
    package_finished(hash, true, "");
}

Session& online() {
    static Session s;
    return s;
}

namespace {
bool g_advertise_lan = true;
} // namespace

void Session::set_advertise_lan(bool on) { g_advertise_lan = on; }

void Session::collect_local_endpoints() {
    local_eps_.clear();
    if (!g_advertise_lan) return;
    for (const std::string& ip : local_addresses()) local_eps_.push_back(ip + ":" + std::to_string(sock_.local_port()));
}

} // namespace gt3r::net
