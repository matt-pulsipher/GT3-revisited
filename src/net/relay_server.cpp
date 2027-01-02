#include "net/relay_server.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <queue>
#include <random>

namespace gt3r::net {

RelayServer::RelayServer() : ip_slots_(kIpSlots) {
    race_ms_ = limits_.race_estimate_ms;
    std::random_device rd;
    for (u8* key : {cookie_key_, slot_key_, rng_key_})
        for (int i = 0; i < 16; i += 4) {
            u32 v = rd();
            std::memcpy(key + i, &v, 4);
        }
    // Should random_device be deterministic somewhere, the start time still differs per run.
    u64 t = u64(now_ms() * 1000);
    for (int i = 0; i < 8; ++i) rng_key_[i] ^= u8(t >> (8 * i));
}

bool RelayServer::open(u16 port, std::string* error) { return sock_.open(port, error); }

RelayServer::Stats RelayServer::stats() const {
    Stats s = stats_;
    s.sessions = sessions_.size();
    s.channels = channels_.size();
    s.pending = nonces_.size();
    s.links_used = links_used_;
    s.links_capacity = limits_.relay_links;
    s.reservations = reservations_.size();
    s.queued = queue_.size();
    s.race_estimate_ms = race_ms_;
    for (const auto& [id, g] : versions_.games) s.games[id]; // (listed games appear with zeros)
    for (const auto& [code, session] : sessions_)
        if (!session.game.empty()) ++s.games[stats_key(session.game)].sessions;
    return s;
}

RelayServer::QueueInfo RelayServer::queue_info(const std::string& code, double now) const {
    QueueInfo q;
    std::vector<double> waits = queue_waits(now);
    for (size_t i = 0; i < queue_.size(); ++i)
        if (queue_[i].code == code) q.position = i + 1, q.wait_ms = waits[i];
    return q;
}

size_t RelayServer::links_of(const std::string& code) const {
    for (const auto& [serial, r] : reservations_)
        if (r.code == code) return r.links;
    return 0;
}

// --- helpers ---

bool RelayServer::Bucket::has(double rate, double burst, double now, double cost) {
    if (tokens < 0) tokens = burst, at = now;
    tokens = std::min(burst, tokens + std::max(0.0, now - at) / 1000.0 * rate);
    at = now;
    return tokens >= cost;
}

bool RelayServer::Bucket::take(double rate, double burst, double now, double cost) {
    if (!has(rate, burst, now, cost)) return false;
    tokens -= cost;
    return true;
}

u64 RelayServer::random() { // SipHash as a counter-mode PRF: codes and nonces cannot be predicted from earlier ones
    u8 c[8];
    for (int i = 0; i < 8; ++i) c[i] = u8(rng_counter_ >> (8 * i));
    ++rng_counter_;
    return siphash24(rng_key_, ByteSpan(c, 8));
}

u64 RelayServer::window(double now) const { return u64(std::max(0.0, std::floor(now / limits_.cookie_window_ms))); }

u64 RelayServer::cookie(const Address& a, u64 win) const {
    u8 m[26];
    a.ip16(m);
    u16 port = a.port();
    m[16] = u8(port), m[17] = u8(port >> 8);
    for (int i = 0; i < 8; ++i) m[18 + i] = u8(win >> (8 * i));
    return siphash24(cookie_key_, ByteSpan(m, sizeof m));
}

std::string RelayServer::ip_key(const Address& a) {
    u8 ip[16];
    a.ip16(ip);
    if (std::memcmp(ip, kV4Mapped, 12) != 0) std::memset(ip + 8, 0, 8); // IPv6: one /64 is one source
    return std::string(reinterpret_cast<const char*>(ip), 16);
}

bool RelayServer::trusted(const Address& a) const {
    if (!limits_.bench) return false;
    u8 ip[16];
    a.ip16(ip);
    static const u8 kV6Loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    return (std::memcmp(ip, kV4Mapped, 12) == 0 && ip[12] == 127) || std::memcmp(ip, kV6Loopback, 16) == 0;
}

// Unless --log-ips, the log never holds an IP: within a UTC day one source (IPv6: /64) always
// gets the same tag, so lobbies and joins can still be counted per player; a new day (or a
// restart) draws a new key, so tags cannot be matched across days or reversed by hashing every
// address.
std::string RelayServer::ip_tag(const Address& a) {
    long long day = (long long)(std::time(nullptr) / 86400);
    if (day != tag_day_) {
        for (int i = 0; i < 16; i += 8) {
            u64 v = random();
            std::memcpy(tag_key_ + i, &v, 8);
        }
        tag_day_ = day;
        log("ip tags: new key (tags do not match earlier ones)");
    }
    std::string k = ip_key(a);
    u64 h = siphash24(tag_key_, ByteSpan(reinterpret_cast<const u8*>(k.data()), k.size()));
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", unsigned(h >> 32));
    return buf;
}

namespace {
// An address a game reports as its own on its local network: numbers only, and private (or the one it sends from). Anything
// else would have the other player's game look up a name or send to a stranger.
bool local_endpoint(const std::string& text, const Address& from) {
    Address a;
    if (!parse_address(text, kDefaultPort, a) || a.port() == 0) return false;
    u8 ip[16], src[16];
    a.ip16(ip);
    from.ip16(src);
    if (std::memcmp(ip, src, 16) == 0) return true;
    if (std::memcmp(ip, kV4Mapped, 12) != 0) return (ip[0] & 0xFE) == 0xFC || (ip[0] == 0xFE && (ip[1] & 0xC0) == 0x80);
    const u8* v4 = ip + 12;
    return v4[0] == 10 || v4[0] == 127 || (v4[0] == 172 && (v4[1] & 0xF0) == 16) || (v4[0] == 192 && v4[1] == 168) ||
           (v4[0] == 169 && v4[1] == 254) || (v4[0] == 100 && (v4[1] & 0xC0) == 64);
}

std::vector<std::string> local_endpoints(std::vector<std::string> eps, const Address& from) {
    std::erase_if(eps, [&](const std::string& e) { return !local_endpoint(e, from); });
    return eps;
}
} // namespace

std::string RelayServer::ip_of(const Address& a) {
    std::string s = a.to_string();
    size_t c = s.rfind(':');
    return c == std::string::npos ? s : s.substr(0, c);
}

std::string RelayServer::who(const Address& a) {
    std::string s = log_ips_ ? ip_of(a) : ip_tag(a);
    if (country_) {
        std::string c = country_(a);
        s += " (" + (c.empty() ? std::string("??") : c) + ")";
    }
    return s;
}

RelayServer::IpSlot& RelayServer::slot(const Address& a) {
    std::string k = ip_key(a);
    u64 h = siphash24(slot_key_, ByteSpan(reinterpret_cast<const u8*>(k.data()), k.size()));
    return ip_slots_[h % kIpSlots];
}

// Error texts are fixed and short: with the header they stay under kMinRequest, so even an
// error is no larger than the (cookie-checked) request that caused it.
void RelayServer::error(const Address& to, RvError code, const char* text) {
    Writer w = rv_begin(Rv::Error);
    w.u8_(u8(code));
    w.str(text);
    send(to, w);
}

void RelayServer::refused(const Address& to, const char* text) {
    Writer w = rv_begin(Rv::Reservation);
    w.u8_(u8(RvSlot::Refused));
    w.u8_(0);
    w.u16_(0), w.u16_(0);
    w.str(text);
    send(to, w);
}

void RelayServer::version_error(const Address& to, u16 version, size_t request_size) {
    // In the requester's own header when it is older (the Error layout never changed), so an
    // old game shows the text. The longest text that keeps the reply within the request's size.
    static const char* const kOld[] = {"please update the game to play online", "update the game", "update"};
    static const char* const kNew[] = {"the relay server is older than the game", "old relay server", "old relay"};
    bool older = version < kRendezvousVersion;
    for (const char* text : older ? kOld : kNew) {
        Writer w = rv_begin(Rv::Error, older ? version : kRendezvousVersion);
        w.u8_(u8(RvError::Version));
        w.str(text);
        if (w.data.size() <= request_size) return send(to, w);
    }
}

void RelayServer::registered(const Address& to, const std::string& code) {
    Writer w = rv_begin(Rv::Registered);
    w.str(code);
    w.str(to.to_string());
    if (!community_.empty()) w.u8_(1 | flags()); // listing supported, even if registration beat the browser
    send(to, w);
}

void RelayServer::move_host(Session& s, const Address& to) {
    if (s.host == to) return;
    if (auto c = sessions_per_ip_.find(ip_key(s.host)); c != sessions_per_ip_.end() && --c->second == 0)
        sessions_per_ip_.erase(c);
    ++sessions_per_ip_[ip_key(to)];
    s.host = to;
}

bool RelayServer::is_host(Session& s, const Address& from, double now) {
    if (s.host == from) return true;
    // Guests learn the session token. Never let that stand in for the
    // moderator-verified host endpoint after a network change.
    if (s.room) return false;
    if (now - s.last_seen <= limits_.host_move_ms) return false;
    const std::string key = ip_key(from);
    if (key != ip_key(s.host) && !trusted(from))
        if (auto c = sessions_per_ip_.find(key); c != sessions_per_ip_.end() && c->second >= limits_.max_sessions_per_ip) return false;
    move_host(s, from); // its NAT mapping changed (the cookie proves the new address)
    return true;
}

void RelayServer::erase_session(std::map<std::string, Session>::iterator it, double now) {
    if (auto c = sessions_per_ip_.find(ip_key(it->second.host)); c != sessions_per_ip_.end() && --c->second == 0)
        sessions_per_ip_.erase(c);
    if (it->second.listing.id) listings_.erase(it->second.listing.id);
    by_token_.erase(it->second.token);
    u64 serial = it->second.serial;
    sessions_.erase(it); // its nonces expire on their own (forget_nonce checks the serial)
    // Its slots and its place in the queue go with it.
    std::erase_if(queue_, [&](const Queued& q) { return q.serial == serial; });
    if (reservations_.count(serial)) release(serial, now, "session closed");
}

// A session expired for want of keepalives, back with its code: its host's keepalive came within restore_ms, with the
// session's token (only its host and the players who were in it know it, as for a live session's keepalive). Its players
// find it again, and its open channels are still its own; its slots and queue place were not kept (asked anew).
bool RelayServer::restore(const Address& from, const std::string& code, u64 token, double now) {
    auto d = dropped_.find(code);
    if (d == dropped_.end() || d->second.token != token || now - d->second.at > limits_.restore_ms) return false;
    if (by_token_.count(token) || sessions_.size() >= limits_.max_sessions) return false;
    std::string key = ip_key(from);
    if (auto c = sessions_per_ip_.find(key);
        c != sessions_per_ip_.end() && c->second >= limits_.max_sessions_per_ip && !trusted(from))
        return false;
    Session s;
    s.code = code;
    s.host = from;
    s.token = token;
    s.serial = d->second.serial; // the channels still open are its own: its next race's slots go to them
    for (const auto& [key, n] : nonces_) s.pending += n.serial == s.serial;
    s.host_eps = d->second.host_eps;
    s.game = d->second.game;
    s.version = d->second.version;
    s.last_seen = now;
    const double away_s = (now - d->second.at + limits_.session_timeout_ms) / 1000;
    dropped_.erase(d);
    sessions_[code] = s;
    by_token_[token] = code;
    ++sessions_per_ip_[key];
    log("session " + code + " restored for " + who(from) + " (its host was silent " + std::to_string(int(away_s)) + " s)");
    return true;
}

void RelayServer::forget_nonce(const Nonce& n) {
    if (auto s = sessions_.find(n.code); s != sessions_.end() && s->second.serial == n.serial && s->second.pending)
        --s->second.pending;
}

// --- datagrams ---

void RelayServer::step(int wait_ms) {
    if (!sock_.is_open()) return;
    sock_.wait_readable(wait_ms);
    u8 buf[2048];
    Address from;
    for (int i = 0; i < 4096; ++i) {
        size_t n = sock_.recv_from(from, buf, sizeof buf);
        if (n == 0) break;
        handle(from, ByteSpan(buf, n), now_ms());
    }
    double now = now_ms();
    if (now - last_expire_ > 1000) {
        expire(now);
        last_expire_ = now;
    }
}

void RelayServer::handle(const Address& from, ByteSpan data, double now) {
    if (rules_ && !rules_->blocked_ips.empty() && rules_->blocked_ips.count(CommunityRules::ip(from))) return;
    if (data.size() >= kRelayHeader && std::memcmp(data.data(), kRelayMagic, 4) == 0) {
        relay(from, data, now);
        return;
    }
    u16 version = rv_version(data);
    if (version == 0) return; // anything else: silence (no reflection)
    IpSlot& ip = slot(from);
    // The cookie first: datagrams with forged sources have none, and only use up the budgets of those without.
    const u64 win = window(now);
    bool proven = false, aging = false;
    if (version == kRendezvousVersion && data.size() >= kMinRequest) {
        Reader head(data.subspan(kRvHeader));
        const u64 c = get_u64(head);
        aging = win > 0 && c == cookie(from, win - 1);
        proven = aging || c == cookie(from, win);
    }
    Bucket& mine = proven ? ip.msgs : ip.open;
    Bucket& all = proven ? all_msgs_ : all_open_;
    if (!trusted(from) && (!mine.take(limits_.ip_msgs_per_s, limits_.ip_msgs_burst, now) ||
                           !all.take(limits_.msgs_per_s, limits_.msgs_per_s, now))) {
        ++stats_.limited;
        return;
    }
    if (version != kRendezvousVersion) return version_error(from, version, data.size());
    Rv type;
    Reader r(data);
    if (data.size() < kMinRequest || !rv_parse(data, type, r)) return;
    // Creates nothing and answers with less than it was sent (no cookie needed).
    if (type == Rv::VersionQuery) return version_info(from, r, data.size());
    if (type != Rv::Register && type != Rv::Keepalive && type != Rv::Lookup && type != Rv::Bind &&
        type != Rv::Unregister && type != Rv::Reserve && type != Rv::Release && !(type == Rv::Link && rules_) &&
        (community_.empty() || (type != Rv::Browse && type != Rv::Publish && type != Rv::JoinPublic && type != Rv::Report)))
        return; // replies (or unknown types) sent to us: silence
    get_u64(r); // the cookie (checked above)
    GameVersion game = get_version(r);
    // A keepalive or a binding's refresh with the last window's cookie is served, and told the new one: a host or player
    // that keeps talking never runs out of a valid cookie, also while a flood forges its address.
    if (!proven || (aging && (type == Rv::Keepalive || type == Rv::Bind))) {
        Writer w = rv_begin(Rv::Challenge); // 16 bytes, the request was >= kMinRequest
        w.u8_(u8(type));
        put_u64(w, cookie(from, win));
        if (rules_) w.u8_(flags());
        ++stats_.challenges;
        send(from, w);
        if (!proven) return;
    }
    handle_control(from, type, r, game, now, ip, data);
}

RelayServer::GameVersions RelayServer::versions_for(const std::optional<GameTag>& tag) const {
    if (!tag) return versions_.main();
    auto it = versions_.games.find(tag->id);
    return it != versions_.games.end() ? it->second : GameVersions{};
}

void RelayServer::version_info(const Address& from, Reader& r, size_t request_size) {
    if (request_size < kVersionQuerySize) return; // unpadded: the reply could be larger
    get_u64(r);    // cookie (not checked)
    get_version(r); // the game's (not kept)
    u8 platform = r.u8_();
    if (!r.ok()) return;
    std::optional<GameTag> tag = get_game_tag(r);
    if (tag) ++game_stats(tag->id).version_queries;
    else {
        ++stats_.version_queries;
        ++stats_.queries_by_platform[platform < kPlatformCount ? platform : 0];
    }
    const GameVersions v = versions_for(tag);
    Writer w = rv_begin(Rv::VersionInfo);
    put_version(w, v.latest);
    put_version(w, v.min_online);
    w.str(v.release_url.size() <= kMaxReleaseUrl ? v.release_url : "");
    if (tag) w.str(tag->id); // whose versions these are (a relay without games answers with its own)
    if (w.data.size() <= request_size) send(from, w);
}

void RelayServer::update_required(const Address& to, const std::optional<GameTag>& tag) {
    if (tag) ++game_stats(tag->id).outdated;
    else ++stats_.outdated;
    const GameVersions v = versions_for(tag);
    Writer w = rv_begin(Rv::Error);
    w.u8_(u8(RvError::UpdateRequired));
    w.str("update required to play online");
    put_version(w, v.latest);
    w.str(v.release_url.size() <= kMaxReleaseUrl ? v.release_url : "");
    send(to, w);
}

void RelayServer::other_line(const Address& to, const GameVersion& ours, const GameVersion& host,
                             const std::optional<GameTag>& tag) {
    if (tag) ++game_stats(tag->id).other_line;
    else ++stats_.other_line;
    // Older than the host, which has the latest line: the update the player needs is the latest release.
    const GameVersions v = versions_for(tag);
    if (compare_core(ours, host) < 0 && v.latest.known() && same_online_line(host, v.latest)) return update_required(to, tag);
    const std::string versions = "the host has version " + host.number() + " (you have " + ours.number() + ")";
    if (compare_core(ours, host) < 0) return error(to, RvError::Denied, (versions + ": update to join").c_str());
    return error(to, RvError::Denied, (versions + ": the host needs to update").c_str());
}

bool RelayServer::supported(const Address& from, Reader tag) {
    if (!rules_ || rules_->games.empty()) return true;
    const auto id = tag.str();
    if (tag.ok() && (id.empty() || valid_game_id(id)) && rules_->supports(id)) return true;
    error(from, RvError::GameDisabled, "this community does not support this game");
    return false;
}

// The cookie in the signed packet binds this request to the source endpoint.
// Never trust an unsigned player number, even on an open managed server.
bool RelayServer::authenticate(const Address& from, Reader tail, ByteSpan packet, CommunityProof& proof, double now) {
    auto deny = [&](const char* why) {
        error(from, RvError::Denied, why);
        return false;
    };
    if (!signatures_.take(750, 200, now)) return deny("server busy, try again");
    if (!proof.verify(packet, tail)) return deny("this server requires a signed Community Servers profile");
    const auto win = window(now);
    while (!accepted_.empty() && accepted_.begin()->first + 1 < win) accepted_.erase(accepted_.begin());
    for (const auto& [w, seen] : accepted_)
        if (seen.count(proof.digest)) return false; // a duplicate UDP packet must not undo a successful admission
    auto& seen = accepted_[win];
    if (seen.size() >= 32768) return deny("server busy, try again");
    seen.insert(proof.digest);
    if (rules_->revoked_keys.count(proof.player)) return deny("key revoked, contact the server operator");
    if (rules_->banned(proof.player) || rules_->banned(rules_->owner(proof.player)))
        return deny("banned from this community");
    return true;
}

void RelayServer::link_device(const Address& from, Reader r, ByteSpan packet, const GameVersion& game, double now) {
    const u8 issue = r.u8_();
    CommunityIdentity::Public key;
    auto bytes = r.bytes(key.size());
    if (issue > 1 || !r.ok() || r.remaining() < 64 || rules_->directory.empty()) return;
    std::copy(bytes.begin(), bytes.end(), key.begin());
    Reader tail(r.bytes(r.remaining() - 64));
    if (!supported(from, tail)) return;
    const auto tag = get_game_tag(tail);
    if (outdated(game, tag)) return update_required(from, tag);
    CommunityProof proof;
    if (!authenticate(from, tail, packet.first(packet.size() - 64), proof, now)) return;
    if (!linking_.take(10, 20, now)) return error(from, RvError::Busy, "too many link requests, try later");
    if (!CommunityIdentity::check_link(key, packet)) return error(from, RvError::Denied, "invalid link proof");

    const u64 device = proof.player, owner = rules_->owner(device);
    std::erase_if(codes_, [now](const auto& pair) { return pair.second.expires <= now; });
    auto it = codes_.find(key);
    if (issue) {
        if (!rules_->allows(owner)) return error(from, RvError::Denied, "membership required to create a link code");
        if (it == codes_.end()) {
            // Only one outstanding offer per member. A retry never extends it.
            std::erase_if(codes_, [owner](const auto& p) { return p.second.owner == owner; });
            if (codes_.size() >= 1024) return error(from, RvError::Busy, "try again in five minutes");
            codes_.emplace(key, LinkCode{owner, 0, now + 300000});
        } else if (it->second.owner != owner || it->second.claimed) {
            return error(from, RvError::Denied, "create another link code");
        }
    } else {
        if (it == codes_.end() || (it->second.claimed && it->second.claimed != device))
            return error(from, RvError::Denied, "invalid, expired or used link code");
        auto& offer = it->second;
        if (!offer.claimed) {
            if (rules_->owner(offer.owner) != offer.owner || !rules_->allows(offer.owner) || rules_->banned(offer.owner))
                return error(from, RvError::Denied, "membership unavailable");
            if (owner == offer.owner || owner != device || rules_->members.count(device))
                return error(from, RvError::Denied, "this key already belongs to a membership");
            // Do not change the number associated with an active seat.
            for (const auto& [code, session] : sessions_)
                if (session.room)
                    for (const auto& [slot, seat] : session.room->members)
                        if (seat.id == device) return error(from, RvError::Busy, "leave the active room before linking");
            for (const auto& [nonce, join] : nonces_)
                if (join.member.id == device) return error(from, RvError::Busy, "wait for the previous join to expire");
            if (!rules_->link(device, offer.owner)) return error(from, RvError::Denied, "cannot save link, contact the operator");
            offer.claimed = device; // repeated delivery can acknowledge only this key
            log("community linked player=" + std::to_string(offer.owner) + " device=" + std::to_string(device));
        }
    }
    Writer reply = rv_begin(Rv::LinkResult);
    reply.u8_(issue);
    reply.bytes(key);
    send(from, reply);
}

bool RelayServer::admit(const Address& from, Reader tail, ByteSpan packet, Member& member, double now, u8* result) {
    if (!rules_) return true;
    CommunityProof proof;
    if (!authenticate(from, tail, packet, proof, now)) return false;
    member.address = from;
    member.credential = proof.player;
    const u64 id = member.id = rules_->owner(proof.player);
    auto deny = [&](const char* why) {
        error(from, RvError::Denied, why);
        return false;
    };
    if (!result && rules_->stock && proof.mods) return deny("stock server: disable all mods for this disc");
    if (result && proof.apply) *result |= kApplied;
    if (rules_->allows(id)) return true;
    if (proof.player != id) return deny("membership revoked, contact the operator");
    using Access = CommunityRules::Access;
    if (!result) return deny(rules_->access == Access::Approval ?
        "request membership in Online battle" : "enter an invitation in Online battle");
    if (proof.apply) {
        if (!applications_.take(5, 10, now)) return deny("too many membership requests, try later");
        if (rules_->access == Access::Invite) {
            if (!rules_->redeem(proof)) return deny("invitation invalid, already used or unavailable");
            log("community admitted player=" + std::to_string(id) + " invitation=" + proof.ticket);
            return true;
        }
        log("community application player=" + std::to_string(id) + " request=" + application_reference(id));
    }
    *result |= kLocked; // identify the club and its admission mode, withhold rooms
    return true;
}

// Only the registered host associates game slots with relay-issued join
// nonces. Never accept an identity, address or name supplied by the host.
void RelayServer::roster(Session& s, Reader r) {
    if (r.u8_() != kProfile) return;
    auto& room = *s.room;
    auto& members = room.members;
    std::map<u8, Member> next;
    members.at(0).address = s.host;
    next.emplace(0, members.at(0));
    while (u8 slot = r.u8_()) {
        const u64 nonce = get_u64(r);
        if (!r.ok() || slot >= kMaxPlayers || next.count(slot)) return;
        if (auto m = members.find(slot); m != members.end() && m->second.nonce == nonce) {
            if (m->second.removed) remove_member(s, m->second);
            next.emplace(slot, m->second);
        } else if (auto n = nonces_.find(nonce); n != nonces_.end() && n->second.serial == s.serial) {
            const Member& member = n->second.member;
            if (!rules_->allows(member.id) || rules_->banned(member.id) || rules_->blocked_ips.count(CommunityRules::ip(member.address))) {
                remove_member(s, member);
                continue;
            }
            next.emplace(slot, member);
            log("community room=" + std::to_string(room.id) + " slot=" + std::to_string(slot) +
                " player=" + std::to_string(member.id) + " device=" + std::to_string(member.credential) + " " + who(member.address));
        }
    }
    if (r.ok()) members.swap(next);
}

void RelayServer::report(const Address& from, Reader r, double now) {
    if (!rules_) return;
    const u64 token = get_u64(r);
    const u8 reporter = r.u8_(), target = r.u8_(), reason = r.u8_();
    auto it = by_token_.find(token);
    if (!r.ok() || it == by_token_.end() || reporter == target || !reason || reason > u8(ReportReason::Cheating)) return;
    auto& room = *sessions_.at(it->second).room;
    auto source = room.members.find(reporter), subject = room.members.find(target);
    if (source == room.members.end() || source->second.removed || source->second.address != from) return;
    Writer answer = rv_begin(Rv::ReportResult);
    put_u64(answer, token);
    if (subject == room.members.end() || subject->second.removed) answer.u8_(1);
    else if (now - source->second.last_report < 30000) answer.u8_(2);
    else {
        source->second.last_report = now;
        static const char* const categories[] = {"", "name", "livery", "conduct", "cheating"};
        log("community report room=" + std::to_string(room.id) + " reporter=" + std::to_string(source->second.id) +
            " player=" + std::to_string(subject->second.id) + " category=" + categories[reason]);
        answer.u8_(0);
    }
    send(from, answer);
}

void RelayServer::remove_member(Session& s, const Member& member) {
    Writer w = rv_begin(Rv::Remove);
    put_u64(w, s.token);
    put_u64(w, member.nonce);
    // Best effort over UDP. The host also receives another removal if its
    // next keepalive still lists the player.
    for (int copy = 0; copy < 3; ++copy) {
        send(s.host, w);
        if (member.nonce) send(member.address, w);
    }
    log("community removed room=" + std::to_string(s.room->id) + " player=" + std::to_string(member.id));
}

bool RelayServer::apply_rules(CommunityRules rules) {
    const bool changed = rules_ && rules_->stock != rules.stock;
    if (community_.empty() || (!rules_ && !sessions_.empty())) return false;
    rules_ = std::move(rules);
    codes_.clear(); // no outstanding offer survives a policy change
    auto remove = [&](const Member& m) {
        return rules_->revoked_keys.count(m.credential) || rules_->owner(m.credential) != m.id ||
               !rules_->allows(m.id) || rules_->banned(m.id) || rules_->kicks.count(m.id) ||
               rules_->blocked_ips.count(CommunityRules::ip(m.address));
    };
    auto closing = [&](const Session& s) {
        return changed || !rules_->supports(s.game) || rules_->closures.count(s.room->id) || remove(s.room->members.at(0));
    };
    // The host may accept a guest before its roster reaches us. Cancel
    // unreported joins at both ends before deleting rooms. A lookup alone
    // does not entitle a guest to the session secret in a Remove packet.
    for (auto n = nonces_.begin(); n != nonces_.end();) {
        const auto& join = n->second;
        auto it = sessions_.find(join.code);
        if (it == sessions_.end() || it->second.serial != join.serial || !it->second.room ||
            (!closing(it->second) && !remove(join.member))) {
            ++n;
            continue;
        }
        auto& s = it->second;
        const auto& seats = s.room->members;
        if (std::none_of(seats.begin(), seats.end(), [&](const auto& seat) { return seat.second.nonce == n->first; })) {
            Writer host = rv_begin(Rv::Remove), guest = rv_begin(Rv::CancelJoin);
            put_u64(host, s.token);
            put_u64(host, n->first);
            put_u64(guest, n->first);
            for (int copy = 0; copy < 3; ++copy) {
                send(s.host, host);
                send(join.member.address, guest);
            }
        }
        channels_.erase(n->first);
        forget_nonce(join);
        n = nonces_.erase(n);
    }
    // Re-admit everyone after a policy change. A lobby never changes its
    // content contract mid-race. Actions apply only at this reload.
    const double now = now_ms();
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        Session& s = it->second;
        if (!s.room) { ++it; continue; }
        Room& room = *s.room;
        if (closing(s)) {
            for (const auto& [slot, m] : room.members) remove_member(s, m);
            const auto serial = s.serial;
            erase_session(it++, now);
            std::erase_if(channels_, [&](const auto& item) { return item.second.serial == serial; });
            continue;
        }
        log("community active room=" + std::to_string(room.id) + " host=" + std::to_string(room.members.at(0).id) +
            " players=" + std::to_string(room.members.size()));
        for (auto& [slot, m] : room.members) {
            if (!slot || !remove(m)) continue;
            m.removed = true;
            remove_member(s, m);
            std::erase_if(channels_, [&](const auto& item) {
                const auto& c = item.second;
                return c.serial == s.serial && (c.end[0] == m.address || c.end[1] == m.address);
            });
        }
        ++it;
    }
    schedule(now);
    return true;
}

void RelayServer::handle_control(const Address& from, Rv type, Reader& r, const GameVersion& game, double now,
                                 IpSlot& ip, ByteSpan packet) {
    switch (type) {
    case Rv::Link: return link_device(from, r, packet, game, now);
    case Rv::Report: return report(from, r, now);
    case Rv::Publish: {
        auto it = sessions_.find(r.str());
        const u64 token = get_u64(r);
        const u32 revision = r.u32_();
        const u16 protocol = r.u16_();
        const std::string disc = r.str(), course = r.str();
        const u8 players = r.u8_(), limit = r.u8_();
        if (!r.ok() || it == sessions_.end() || it->second.token != token || !(from == it->second.host)) return;
        Listing& l = it->second.listing;
        if (revision <= l.revision) return; // delayed advertisement after a withdrawal
        l.revision = revision;
        if (course.empty() || course.size() > 64 || disc.size() > 64 || !players || players >= limit || limit > kMaxPlayers ||
            std::any_of(course.begin(), course.end(), [](unsigned char c) { return c < 32 || c > 126; })) {
            listings_.erase(l.id);
            l.id = 0;
            return;
        }
        if (!l.id || now - l.refreshed >= 15000) {
            listings_.erase(l.id);
            do l.id = random(); while (!l.id || listings_.count(l.id));
            listings_[l.id] = it->first;
        }
        l.protocol = protocol;
        l.disc = disc;
        l.course = course;
        l.players = players;
        l.limit = limit;
        l.refreshed = now;
        return;
    }
    case Rv::Browse: {
        const u16 protocol = r.u16_();
        const std::string disc = r.str();
        const u64 cursor = get_u64(r);
        if (!supported(from, r)) return;
        const auto tag = get_game_tag(r);
        if (!r.ok() || outdated(game, tag)) return;
        u8 result = 0;
        Member profile;
        if ((flags() & (kApproval | kInvite)) && !admit(from, r, packet, profile, now, &result)) return;
        Writer w = rv_begin(Rv::Directory);
        w.str(community_);
        put_u64(w, cursor);
        // Bound the work even if every room belongs to another game.
        auto it = (result & kLocked) ? listings_.end() : listings_.upper_bound(cursor);
        u64 last = cursor;
        for (int n = 0; n < 128 && it != listings_.end() && w.data.size() < 1050; ++n, ++it) {
            last = it->first;
            const auto& room = sessions_.at(it->second);
            const Listing& l = room.listing;
            if (now - l.refreshed >= 15000 || l.protocol != protocol || l.disc != disc || room.game != game_of(tag) ||
                !same_online_line(tag ? tag->version : game, room.version)) continue;
            put_u64(w, l.id);
            w.str(l.course);
            w.u8_(l.players);
            w.u8_(l.limit);
        }
        put_u64(w, 0);
        put_u64(w, it == listings_.end() ? 0 : last);
        if (rules_) w.u8_(flags() | result | (rules_->directory.empty() ? 0 : kLink));
        send(from, w);
        return;
    }
    case Rv::Register: {
        u64 token = get_u64(r);
        std::vector<std::string> eps = local_endpoints(get_endpoints(r, 4), from);
        if (!supported(from, r)) return;
        std::optional<GameTag> tag = get_game_tag(r);
        if (outdated(game, tag)) return update_required(from, tag);
        if (!r.ok() || token == 0) return error(from, RvError::BadRequest, "malformed register");
        Member profile;
        if (!admit(from, r, packet, profile, now)) return;
        // A resent request (only the host knows its token): the session keeps its code.
        if (auto t = by_token_.find(token); t != by_token_.end()) {
            Session& s = sessions_.at(t->second);
            if (s.room && (s.room->members.at(0).credential != profile.credential || s.host != from)) return;
            if (!is_host(s, from, now)) return; // (a player of the lobby: it knows the token too)
            s.last_seen = now;
            return registered(from, s.code);
        }
        if (sessions_.size() >= limits_.max_sessions) return error(from, RvError::Busy, "the relay is full");
        std::string key = ip_key(from);
        if (auto c = sessions_per_ip_.find(key);
            c != sessions_per_ip_.end() && c->second >= limits_.max_sessions_per_ip && !trusted(from))
            return error(from, RvError::Busy, "too many sessions from this address");
        std::string code;
        do code = make_code(random());
        while (sessions_.count(code) || dropped_.count(code)); // (an expired one may still come back)
        Session s;
        s.code = code;
        s.host = from;
        s.token = token;
        s.serial = ++serial_;
        if (rules_) {
            Room& room = s.room.emplace();
            do room.id = random(); while (!room.id);
            room.members[0] = profile;
            log("community opened room=" + std::to_string(room.id) + " host=" + std::to_string(profile.id) +
                " device=" + std::to_string(profile.credential) + " " + who(from));
        }
        s.host_eps = eps;
        s.game = game_of(tag);
        s.version = tag ? tag->version : game;
        s.last_seen = now;
        sessions_[code] = s;
        by_token_[token] = code;
        ++sessions_per_ip_[key];
        log("session " + code + " registered by " + who(from) + (tag ? " for " + tag->id : std::string()));
        return registered(from, code);
    }
    case Rv::Keepalive:
    case Rv::Unregister:
    case Rv::Release: {
        std::string code = r.str();
        u64 token = get_u64(r);
        auto it = sessions_.find(code);
        if (r.ok() && it == sessions_.end()) {
            if (type == Rv::Keepalive && !rules_) restore(from, code, token, now); // its host is back
            else if (type == Rv::Unregister)
                if (auto d = dropped_.find(code); d != dropped_.end() && d->second.token == token) dropped_.erase(d);
            return;
        }
        if (!r.ok() || it->second.token != token) return;
        Session& s = it->second;
        if (!is_host(s, from, now)) return;
        if (s.room && type == Rv::Keepalive) roster(s, r);
        if (type == Rv::Unregister) {
            log("session " + code + " closed");
            erase_session(it, now);
            schedule(now);
            return;
        }
        if (type == Rv::Release) { // the race is over, or the host stopped waiting
            if (std::erase_if(queue_, [&](const Queued& q) { return q.serial == s.serial; }))
                log("session " + code + " left the queue");
            if (reservations_.count(s.serial)) release(s.serial, now, "released");
            schedule(now);
            return;
        }
        s.last_seen = now;
        // A host holding or waiting for slots hears where it stands (a queued host keeps
        // its place with these keepalives).
        bool queued = false;
        for (const Queued& q : queue_) queued = queued || q.serial == s.serial;
        if (queued || reservations_.count(s.serial)) slot_status(from, s, now);
        return;
    }
    case Rv::Reserve: {
        std::string code = r.str();
        u64 token = get_u64(r);
        size_t links = r.u8_();
        std::optional<GameTag> tag = get_game_tag(r);
        if (outdated(game, tag)) return update_required(from, tag);
        if (!r.ok() || links == 0 || links > size_t(kMaxLinks)) return error(from, RvError::BadRequest, "malformed reserve");
        auto it = sessions_.find(code);
        if (it == sessions_.end() || it->second.token != token) return refused(from, "no such session");
        if (!is_host(it->second, from, now)) return;
        it->second.last_seen = now;
        return reserve(from, it->second, links, now);
    }
    case Rv::JoinPublic:
    case Rv::Lookup: {
        const bool listed = type == Rv::JoinPublic;
        const u64 id = listed ? get_u64(r) : 0;
        const std::string disc = listed ? r.str() : "";
        std::string code;
        if (listed) {
            if (auto room = listings_.find(id); room != listings_.end()) code = room->second;
        } else code = normalize_code(r.str());
        const u16 protocol = r.u16_(); // the game's protocol (the host checks it in Hello)
        std::vector<std::string> eps = local_endpoints(get_endpoints(r, 5), from);
        if (!supported(from, r)) return;
        std::optional<GameTag> tag = get_game_tag(r);
        Member profile;
        if (!admit(from, r, packet, profile, now)) return;
        if (outdated(game, tag)) return update_required(from, tag);
        if (!r.ok()) return error(from, RvError::BadRequest, "malformed lookup");
        // Guessing codes: refused before the lookup, so a refusal tells nothing about the code.
        if (!trusted(from) && (!ip.misses.has(limits_.ip_misses_per_s, limits_.ip_misses_burst, now) ||
                               !all_misses_.has(limits_.misses_per_s, limits_.misses_per_s, now))) {
            ++stats_.limited;
            return error(from, RvError::Busy, "too many lookups: try again in a minute");
        }
        auto it = sessions_.find(code);
        if (listed && it != sessions_.end()) {
            const Listing& l = it->second.listing;
            if (now - l.refreshed >= 15000 || l.disc != disc || l.protocol != protocol) it = sessions_.end();
        }
        if (it != sessions_.end() && it->second.game != game_of(tag)) it = sessions_.end(); // another game's: not there
        if (it == sessions_.end()) {
            ip.misses.take(limits_.ip_misses_per_s, limits_.ip_misses_burst, now);
            all_misses_.take(limits_.misses_per_s, limits_.misses_per_s, now);
            return error(from, RvError::NotFound, "no session with that code");
        }
        Session& s = it->second;
        if (const GameVersion& ours = tag ? tag->version : game; !same_online_line(ours, s.version))
            return other_line(from, ours, s.version, tag);
        const std::string key = ip_key(from);
        size_t mine = 0;
        auto oldest = nonces_.end(); // this address's earliest join of the session
        for (auto n = nonces_.begin(); n != nonces_.end(); ++n) {
            if (n->second.serial != s.serial || n->second.ip != key) continue;
            ++mine;
            if (oldest == nonces_.end() || n->second.created < oldest->second.created) oldest = n;
        }
        const bool replace = !trusted(from) && mine >= limits_.max_pending_per_ip;
        // An address with that many always leaves one of the session's joins to the others.
        const double spare = replace ? 2 : 1;
        if ((!replace && (nonces_.size() >= limits_.max_pending || s.pending >= limits_.max_pending_per_session)) ||
            (!trusted(from) && (!s.joins.has(limits_.joins_per_s, limits_.joins_burst, now, spare) ||
                                !s.joins.take(limits_.joins_per_s, limits_.joins_burst, now)))) {
            ++stats_.limited;
            return error(from, RvError::Busy, "the session is busy: try again shortly");
        }
        if (replace) { // (a channel it already bound lives on without it)
            forget_nonce(oldest->second);
            nonces_.erase(oldest);
        }
        u64 nonce = 0;
        while (nonce == 0 || nonces_.count(nonce) || channels_.count(nonce)) nonce = random();
        profile.nonce = nonce;
        nonces_[nonce] = {code, s.serial, now, key, listed, profile};
        ++s.pending;
        std::vector<std::string> host_eps{s.host.to_string()};
        for (const std::string& e : s.host_eps) host_eps.push_back(e);
        std::vector<std::string> client_eps{from.to_string()};
        for (const std::string& e : eps) client_eps.push_back(e);
        Writer w = rv_begin(Rv::HostInfo);
        put_u64(w, nonce);
        w.str(from.to_string());
        put_endpoints(w, host_eps);
        if (rules_) w.u8_(flags());
        send(from, w);
        Writer in = rv_begin(Rv::Incoming);
        put_u64(in, nonce);
        put_endpoints(in, client_eps);
        if (listed) in.u8_(1);
        send(s.host, in);
        log("join " + code + " from " + who(from));
        return;
    }
    case Rv::Bind: {
        u64 key = get_u64(r);
        std::string code = r.str();
        u64 token = get_u64(r);
        u8 a = r.u8_(), b = r.u8_();
        std::optional<GameTag> tag = get_game_tag(r);
        if (!r.ok() || key == 0) return error(from, RvError::BadRequest, "malformed bind");
        bool ok = false;
        u64 owner = 0; // the session a new channel belongs to (its link slots)
        // An end already bound may always refresh its binding (a join's nonce expires after a
        // couple of minutes, its channel lives on while used).
        if (auto ch = channels_.find(key); ch != channels_.end())
            for (const Address& e : ch->second.end) ok = ok || (e.valid() && e == from);
        if (!ok && outdated(game, tag)) return update_required(from, tag); // a new channel or end: creates state
        // Public guests never receive the private invite code. Resolve their
        // binding from the server-issued join nonce or established pair token.
        if (code.empty() && !community_.empty()) {
            if (auto n = nonces_.find(key); n != nonces_.end() && n->second.listed) code = n->second.code;
            else if (auto s = by_token_.find(token); s != by_token_.end()) code = s->second;
        }
        if (auto n = nonces_.find(key); n != nonces_.end() && n->second.code == code)
            ok = true, owner = n->second.serial; // a join pair
        if (auto s = sessions_.find(code); !ok && s != sessions_.end() && token == s->second.token && a != b &&
                                           a < kMaxPlayers && b < kMaxPlayers && key == pair_key(token, a, b))
        {
            ok = true;
            owner = s->second.serial;
            if (s->second.room) {
                const auto& members = s->second.room->members;
                auto first = members.find(a), second = members.find(b);
                ok = first != members.end() && second != members.end() && !first->second.removed && !second->second.removed &&
                     (first->second.address == from || second->second.address == from);
            }
        }
        if (!ok) return error(from, RvError::Denied, "not allowed to bind this channel");
        auto it = channels_.find(key);
        if (it == channels_.end()) {
            if (channels_.size() >= limits_.max_channels) return error(from, RvError::Busy, "the relay is full");
            Channel c;
            c.budget[0] = c.budget[1] = limits_.channel_bytes_per_s;
            c.refill_at = now;
            c.serial = owner;
            it = channels_.emplace(key, c).first;
        }
        Channel& c = it->second;
        int slot = -1;
        for (int i = 0; i < 2; ++i)
            if (c.end[i].valid() && c.end[i] == from) slot = i;
        for (int i = 0; i < 2 && slot < 0; ++i)
            if (!c.end[i].valid()) slot = i;
        for (int i = 0; i < 2 && slot < 0; ++i) // a stale end (its NAT mapping moved)
            if (now - c.seen[i] > limits_.rebind_after_ms) slot = i;
        if (slot < 0) return error(from, RvError::Denied, "channel in use");
        c.end[slot] = from;
        c.seen[slot] = now;
        c.last_used = now;
        Writer w = rv_begin(Rv::Bound);
        put_u64(w, key);
        return send(from, w);
    }
    default: return;
    }
}

void RelayServer::relay(const Address& from, ByteSpan data, double now) {
    Reader r(data);
    r.bytes(4);
    u64 key = get_u64(r);
    auto it = channels_.find(key);
    // Only game datagrams, only between the two bound ends (both proved their address with a cookie).
    bool game = data.size() >= kRelayHeader + 4 && std::memcmp(data.data() + kRelayHeader, "GT3N", 4) == 0;
    if (it == channels_.end() || !game || data.size() > kMaxDatagram + kRelayHeader + 64) {
        ++stats_.dropped;
        return;
    }
    Channel& c = it->second;
    int me = c.end[0].valid() && c.end[0] == from ? 0 : c.end[1].valid() && c.end[1] == from ? 1 : -1;
    if (me < 0 || !c.end[1 - me].valid()) {
        ++stats_.dropped;
        return;
    }
    // A channel of a racing lobby takes one of its reservation's slots with its first datagram.
    if (!c.active && c.serial)
        if (auto rv = reservations_.find(c.serial); rv != reservations_.end()) {
            Reservation& r2 = rv->second;
            if (r2.channels.size() >= r2.links && r2.links < r2.asked && free_links() > 0) ++r2.links, ++links_used_; // trimmed before
            if (r2.channels.size() < r2.links) {
                c.active = true;
                r2.channels.push_back(key);
            }
        }
    // Flood guards: a racing channel's per direction; a lobby (idle) channel's, and all lobby
    // channels' together. Admission is the slots, not these.
    double rate = c.active ? limits_.channel_bytes_per_s : limits_.idle_channel_bytes_per_s;
    double dt = std::max(0.0, now - c.refill_at) / 1000.0;
    c.refill_at = now;
    for (double& b : c.budget) b = std::min(rate, b + dt * rate);
    double size = double(data.size());
    if (c.budget[me] < size || (!c.active && !all_idle_.take(limits_.idle_bytes_per_s, limits_.idle_bytes_per_s, now, size))) {
        ++stats_.dropped;
        return;
    }
    c.budget[me] -= size;
    c.seen[me] = now;
    c.last_used = c.last_data = now;
    if (now - c.win_at >= 1000) { // the peak per-channel rate (stats)
        if (c.win_at > 0)
            for (double b : c.win_bytes)
                stats_.peak_channel_bytes_per_s = std::max(stats_.peak_channel_bytes_per_s, b * 1000 / (now - c.win_at));
        c.win_at = now;
        c.win_bytes[0] = c.win_bytes[1] = 0;
    }
    c.win_bytes[me] += size;
    send_to(c.end[1 - me], data);
    ++stats_.relayed_datagrams;
    stats_.relayed_bytes += data.size();
}

void RelayServer::expire(double now) {
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (now - it->second.last_seen > limits_.session_timeout_ms) {
            log("session " + it->first + " expired");
            const Session& s = it->second;
            if (limits_.restore_ms > 0 && dropped_.size() < limits_.max_sessions)
                dropped_[s.code] = Dropped{s.token, s.serial, s.host_eps, s.game, s.version, now};
            auto next = std::next(it);
            erase_session(it, now);
            it = next;
        } else {
            ++it;
        }
    }
    for (auto it = dropped_.begin(); it != dropped_.end();)
        it = now - it->second.at > limits_.restore_ms ? dropped_.erase(it) : std::next(it);
    for (auto it = nonces_.begin(); it != nonces_.end();) {
        if (now - it->second.created > limits_.nonce_timeout_ms) {
            forget_nonce(it->second);
            it = nonces_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = channels_.begin(); it != channels_.end();)
        it = now - it->second.last_used > limits_.channel_timeout_ms ? channels_.erase(it) : std::next(it);
    // Slots whose session is gone or whose channels went quiet (the race ended without a
    // Release, or everyone left).
    std::vector<u64> idle;
    for (const auto& [serial, r] : reservations_) {
        auto s = sessions_.find(r.code);
        if (s == sessions_.end() || s->second.serial != serial || now - last_traffic(r) > limits_.reservation_idle_ms)
            idle.push_back(serial);
    }
    for (u64 serial : idle) release(serial, now, "idle");
    trim(now);
    // Queued lobbies: their session must be alive and its host still keeping it (keepalives).
    for (auto it = queue_.begin(); it != queue_.end();) {
        auto s = sessions_.find(it->code);
        bool alive = s != sessions_.end() && s->second.serial == it->serial;
        if (alive && now - it->requested <= limits_.queue_timeout_ms &&
            now - s->second.last_seen <= limits_.queue_ping_timeout_ms) {
            ++it;
            continue;
        }
        ++stats_.queue_expired;
        log("session " + it->code + " dropped from the queue");
        it = queue_.erase(it);
    }
    schedule(now);
}

// --- link slots and the queue ---

double RelayServer::last_traffic(const Reservation& r) const {
    double t = r.granted;
    for (u64 key : r.channels)
        if (auto c = channels_.find(key); c != channels_.end()) t = std::max(t, c->second.last_data);
    return t;
}

// Slots a race does not use go back: those of channels that never came or went quiet (a race asked for more than it
// needed, or players left). relay() gives them back, as asked for, when their traffic comes.
void RelayServer::trim(double now) {
    for (auto& [serial, r] : reservations_) {
        if (now - r.granted < limits_.slot_trim_ms) continue;
        std::erase_if(r.channels, [&](u64 key) {
            auto c = channels_.find(key);
            if (c != channels_.end() && now - c->second.last_data <= limits_.reservation_idle_ms) return false;
            if (c != channels_.end()) c->second.active = false;
            return true;
        });
        const size_t keep = std::max<size_t>(1, r.channels.size());
        if (keep >= r.links) continue;
        links_used_ -= r.links - keep;
        r.links = keep;
    }
}

size_t RelayServer::links_of_ip(const std::string& ip, u64 except) const {
    size_t n = 0;
    auto theirs = [&](const std::string& code, u64 serial) {
        auto s = sessions_.find(code);
        return serial != except && s != sessions_.end() && s->second.serial == serial && ip_key(s->second.host) == ip;
    };
    for (const auto& [serial, r] : reservations_)
        if (theirs(r.code, serial)) n += r.asked;
    for (const Queued& q : queue_)
        if (theirs(q.code, q.serial)) n += q.links;
    return n;
}

void RelayServer::reserve(const Address& from, Session& s, size_t links, double now) {
    if (!trusted(from) && links + links_of_ip(ip_key(from), s.serial) > limits_.links_per_ip) {
        ++stats_.limited;
        return refused(from, "too many races from this address");
    }
    if (auto rv = reservations_.find(s.serial); rv != reservations_.end()) {
        // Already racing: fewer links are given back; more are added only if they fit now
        // (never ahead of a queue). The reply says what it holds.
        Reservation& r = rv->second;
        r.asked = links;
        if (links < r.links) {
            links_used_ -= r.links - links;
            r.links = links;
            while (r.channels.size() > links) {
                if (auto c = channels_.find(r.channels.back()); c != channels_.end()) c->second.active = false;
                r.channels.pop_back();
            }
            schedule(now);
        } else if (links > r.links && queue_.empty() && free_links() >= links - r.links) {
            links_used_ += links - r.links;
            r.links = links;
        }
        return slot_status(from, s, now);
    }
    if (links > limits_.relay_links) return refused(from, "the relay is too small for this race");
    bool joined = false; // the queue, now
    auto q = std::find_if(queue_.begin(), queue_.end(), [&](const Queued& e) { return e.serial == s.serial; });
    if (q != queue_.end()) {
        q->links = links; // a player joined or left while waiting: keeps its place
    } else {
        if (queue_.size() >= limits_.max_queue) {
            ++stats_.limited;
            return refused(from, "the relay is busy: try again in a few minutes");
        }
        queue_.push_back({s.code, s.serial, links, now}); // (q is not valid any more)
        joined = true;
    }
    schedule(now); // a grant tells the host itself
    if (!reservations_.count(s.serial)) {
        if (joined) log("session " + s.code + " queued for " + std::to_string(links) + " links");
        slot_status(from, s, now);
    }
}

void RelayServer::release(u64 serial, double now, const char* why) {
    auto it = reservations_.find(serial);
    if (it == reservations_.end()) return;
    Reservation& r = it->second;
    for (u64 key : r.channels)
        if (auto c = channels_.find(key); c != channels_.end()) c->second.active = false;
    links_used_ -= std::min(links_used_, r.links);
    // The typical hold time (queue estimates) follows the races that ran.
    double held = std::min(now, last_traffic(r)) - r.granted;
    if (held > 20000) race_ms_ = std::clamp(race_ms_ * 0.7 + held * 0.3, 60000.0, 1800000.0);
    log("session " + r.code + ": " + std::to_string(r.links) + " links freed (" + why + ", held " +
        std::to_string(int(held / 1000)) + " s)");
    reservations_.erase(it);
}

void RelayServer::grant(const Queued& q, double now) {
    Reservation r;
    r.code = q.code;
    r.links = r.asked = q.links;
    r.granted = now;
    reservations_[q.serial] = r;
    links_used_ += q.links;
    ++stats_.granted;
    log("session " + q.code + ": " + std::to_string(q.links) + " links granted" +
        (now - q.requested > 1000 ? " after " + std::to_string(int((now - q.requested) / 1000)) + " s in the queue" : "") +
        " (" + std::to_string(links_used_) + "/" + std::to_string(limits_.relay_links) + " in use)");
    if (auto s = sessions_.find(q.code); s != sessions_.end() && s->second.serial == q.serial)
        slot_status(s->second.host, s->second, now);
}

// FIFO, except that a smaller request may start ahead of the head when the head would still
// start within skip_horizon_ms (from the running reservations' expected ends); when that is
// unknown, only while the head has waited less than skip_horizon_ms.
void RelayServer::schedule(double now) {
    while (!queue_.empty()) {
        if (queue_.front().links <= free_links()) {
            Queued q = queue_.front();
            queue_.pop_front();
            grant(q, now);
            continue;
        }
        bool started = false;
        for (size_t i = 1; i < queue_.size() && !started; ++i) {
            if (queue_[i].links > free_links()) continue;
            double est = start_estimate(queue_.front().links, queue_[i].links, now);
            bool ok = est >= 0 ? est <= limits_.skip_horizon_ms : now - queue_.front().requested < limits_.skip_horizon_ms;
            if (!ok) continue;
            Queued q = queue_[i];
            queue_.erase(queue_.begin() + ptrdiff_t(i));
            grant(q, now);
            started = true;
        }
        if (!started) return;
    }
}

double RelayServer::start_estimate(size_t need, size_t extra, double now) const {
    double free = double(free_links()) - double(extra);
    std::vector<std::pair<double, size_t>> ends; // expected end, links
    for (const auto& [serial, r] : reservations_)
        if (r.granted + race_ms_ > now) ends.push_back({r.granted + race_ms_, r.links}); // overdue ones: unknown
    ends.push_back({now + race_ms_, extra});
    std::sort(ends.begin(), ends.end());
    for (const auto& [end, links] : ends) {
        free += double(links);
        if (free >= double(need)) return end - now;
    }
    return -1;
}

std::vector<double> RelayServer::queue_waits(double now) const {
    using End = std::pair<double, size_t>;
    std::priority_queue<End, std::vector<End>, std::greater<End>> ends;
    for (const auto& [serial, r] : reservations_)
        if (r.granted + race_ms_ > now) ends.push({r.granted + race_ms_, r.links});
    size_t free = free_links();
    bool unknown = false;
    std::vector<double> out;
    double t = now; // in order: nobody starts before the one ahead of it
    for (const Queued& q : queue_) {
        while (!unknown && free < q.links) {
            if (ends.empty()) unknown = true;
            else {
                t = std::max(t, ends.top().first);
                free += ends.top().second;
                ends.pop();
            }
        }
        if (unknown) {
            out.push_back(-1);
            continue;
        }
        out.push_back(t - now);
        free -= q.links;
        ends.push({t + race_ms_, q.links});
    }
    return out;
}

void RelayServer::slot_status(const Address& to, const Session& s, double now) {
    Writer w = rv_begin(Rv::Reservation);
    if (auto rv = reservations_.find(s.serial); rv != reservations_.end()) {
        w.u8_(u8(RvSlot::Granted));
        w.u8_(u8(rv->second.links));
        w.u16_(0), w.u16_(0);
        return send(to, w);
    }
    for (size_t i = 0; i < queue_.size(); ++i)
        if (queue_[i].serial == s.serial) {
            double wait = queue_waits(now)[i];
            w.u8_(u8(RvSlot::Queued));
            w.u8_(u8(queue_[i].links));
            w.u16_(u16(std::min<size_t>(i + 1, 0xFFFF)));
            w.u16_(wait < 0 ? kWaitUnknown : u16(std::min(65534.0, std::ceil(wait / 1000))));
            return send(to, w);
        }
}

// --- versions file ---

namespace {

bool check_game_versions(const RelayServer::GameVersions& v, const std::string& game, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = game.empty() ? why : "[" + game + "] " + why;
        return false;
    };
    if (!v.latest.suffix.empty() || !v.min_online.suffix.empty()) return fail("versions are x.y.z (no suffix)");
    if (v.latest.known() && v.min_online.known() && compare_core(v.min_online, v.latest) > 0)
        return fail("min_online " + v.min_online.number() + " is above latest " + v.latest.number());
    const std::string& u = v.release_url;
    if (u.size() > kMaxReleaseUrl) return fail("release_url is longer than " + std::to_string(kMaxReleaseUrl) + " characters");
    if (!u.empty() && u.rfind("https://", 0) != 0 && u.rfind("http://", 0) != 0)
        return fail("release_url must start with https:// or http://");
    for (char ch : u)
        if (u8(ch) <= 32 || u8(ch) >= 127) return fail("release_url has a space or a non-ASCII character");
    return true;
}

} // namespace

bool check_relay_versions(const RelayServer::Versions& v, std::string* error) {
    if (!check_game_versions(v.main(), "", error)) return false;
    for (const auto& [id, g] : v.games) {
        if (!valid_game_id(id)) {
            if (error) *error = "not a game id: " + id.substr(0, 40);
            return false;
        }
        if (!check_game_versions(g, id, error)) return false;
    }
    return true;
}

bool parse_relay_versions(std::string_view text, RelayServer::Versions& out, std::string* error) {
    RelayServer::Versions v = out;
    v.games.clear(); // the file's alone
    RelayServer::GameVersions main = v.main();
    RelayServer::GameVersions* cur = &main; // the main game's keys until a [game] line
    auto trim = [](std::string_view t) {
        while (!t.empty() && (t.front() == ' ' || t.front() == '\t' || t.front() == '\r')) t.remove_prefix(1);
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\r')) t.remove_suffix(1);
        return t;
    };
    int line_no = 0;
    while (!text.empty()) {
        size_t nl = text.find('\n');
        std::string_view line = trim(text.substr(0, nl));
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        ++line_no;
        if (line.empty() || line[0] == '#') continue;
        std::string where = "line " + std::to_string(line_no) + ": ";
        if (line.front() == '[') {
            std::string_view id = line.back() == ']' ? trim(line.substr(1, line.size() - 2)) : std::string_view{};
            if (!valid_game_id(id)) {
                if (error) *error = where + "not a game id (a-z 0-9 . _ -, at most " + std::to_string(kMaxGameId) + "): " + std::string(line.substr(0, 40));
                return false;
            }
            if (v.games.count(std::string(id))) {
                if (error) *error = where + "game " + std::string(id) + " is listed twice";
                return false;
            }
            cur = &v.games[std::string(id)];
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            if (error) *error = where + "expected key = value";
            return false;
        }
        std::string_view key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        if (key == "latest" || key == "min_online") {
            std::optional<GameVersion> g = parse_game_version(value);
            if (!g) {
                if (error) *error = where + "not a version (x.y.z): " + std::string(value.substr(0, 40));
                return false;
            }
            (key == "latest" ? cur->latest : cur->min_online) = *g;
        } else if (key == "release_url") {
            cur->release_url = std::string(value);
        } else {
            if (error) *error = where + "unknown key " + std::string(key.substr(0, 40));
            return false;
        }
    }
    v.latest = main.latest, v.min_online = main.min_online, v.release_url = main.release_url;
    if (!check_relay_versions(v, error)) return false;
    out = v;
    return true;
}

} // namespace gt3r::net
