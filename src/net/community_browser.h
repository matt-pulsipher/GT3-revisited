#pragma once

#include "net/lookup.h"
#include "net/session.h"

#include <algorithm>

namespace gt3r::net {

// A separate socket keeps browsing independent of the current race and never
// starts a join. Only one page is live. Each one fits a single datagram.
class CommunityBrowser {
public:
    struct Room {
        u64 id;
        std::string course;
        u8 players, limit;
    };
    std::string name;
    std::vector<Room> rooms;
    u64 next = 0;
    bool refreshing = false;
    bool stock = false, locked = false, invite_only = false;
    bool requested = false;
    CommunityIdentity::Ptr identity;
    std::string error;

    void apply(std::string code = {}) {
        applying_ = true;
        invite_ = std::move(code);
        page(0);
    }

    explicit CommunityBrowser(const std::string& server) : lookup_(server, kDefaultRelayPort) {}

    void page(u64 cursor) {
        error.clear();
        refreshing = true;
        started_ = now_ms();
        cursor_ = cursor;
        rooms.clear();
        next = 0;
        sent_ = -1e9;
    }

    void poll(const Session& session) {
        if (!socket_.is_open()) {
            auto r = lookup_.take();
            if (!r || !r->address.valid() || !socket_.open_for(r->address)) return;
            address_ = r->address;
        }
        const double t = now_ms();
        if (!refreshing && t - heard_ > 15000) {
            refreshing = false;
            rooms.clear();
            name.clear();
            next = 0;
        }
        if (refreshing && t - started_ > 10000) return fail("The server did not answer.");
        for (int n = 0; n < 8; ++n) {
            Address from;
            u8 buf[1500];
            const size_t size = socket_.recv_from(from, buf, sizeof buf);
            if (!size) break;
            if (!(from == address_)) continue;
            Reader r({});
            Rv type;
            if (!rv_parse(ByteSpan(buf, size), type, r)) continue;
            if (type == Rv::Challenge && r.u8_() == u8(Rv::Browse)) {
                const u64 cookie = get_u64(r);
                const u8 flags = r.remaining() ? r.u8_() : 0;
                if (r.ok() && cookie != cookie_) {
                    restricted_ = flags & (kApproval | kInvite);
                    cookie_ = cookie;
                    sent_ = -1e9;
                }
            } else if (type == Rv::Error) {
                r.u8_();
                auto text = r.str();
                cookie_ = 0;
                if (r.ok() && label(text, 160)) return fail(text);
            } else if (type == Rv::Directory) {
                std::string title = r.str();
                if (get_u64(r) != cursor_ || !label(title, 48)) continue;
                std::vector<Room> found;
                while (const u64 id = get_u64(r)) {
                    Room room{id, r.str(), r.u8_(), r.u8_()};
                    if (!label(room.course, 64) || !room.players ||
                        room.players >= room.limit || room.limit > kMaxPlayers) return;
                    found.push_back(std::move(room));
                }
                const u64 more = get_u64(r);
                const u8 flags = r.remaining() ? r.u8_() : 0;
                if (!r.ok() || r.remaining() || (more && more <= cursor_)) continue;
                if (applying_ && !(flags & kApplied)) continue;
                locked = flags & kLocked;
                invite_only = flags & kInvite;
                requested = locked && !invite_only && (applying_ || requested);
                applying_ = false;
                invite_.clear();
                restricted_ = flags & (kApproval | kInvite);
                refreshing = false;
                rooms = std::move(found);
                next = more;
                name = std::move(title);
                stock = flags & kNoMods;
                heard_ = t;
            }
        }
        if (t - sent_ >= 4000) {
            sent_ = t;
            if (restricted_ && !identity) return fail("Cannot load the community key. Check the game data folder.");
            auto w = session.browse_request(cookie_, cursor_, restricted_ ? identity.get() : nullptr,
                                            applying_, invite_);
            if (w.data.empty()) return fail("Cannot sign this membership request.");
            socket_.send_to(address_, w.data);
        }
    }

private:
    static bool label(const std::string& text, size_t limit) {
        return !text.empty() && text.size() <= limit &&
               std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; });
    }

    void fail(std::string why) {
        refreshing = applying_ = false;
        invite_.clear();
        rooms.clear();
        error = std::move(why);
    }

    bool restricted_ = false, applying_ = false;
    std::string invite_;
    double started_ = 0;
    Lookup lookup_;
    Address address_;
    UdpSocket socket_;
    double sent_ = -1e9, heard_ = -1e9;
    u64 cookie_ = 0, cursor_ = 0;
};
} // namespace gt3r::net
