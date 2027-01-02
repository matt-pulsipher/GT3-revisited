#pragma once

#include "net/socket.h"
#include "net/community_identity.h"

#include <filesystem>
#include <fstream>

#include <charconv>
#include <ctime>
#include <map>
#include <set>

namespace gt3r::net {

// Local operator file. Parse into a fresh object, then replace the live rules
// atomically. Player numbers are derived from verified public keys.
struct CommunityRules {
    enum class Access { Open, Approval, Invite };
    Access access = Access::Open;
    bool stock = false;
    // GT3 has no wire tag. An omitted list retains the legacy relay's support
    // for every game, including third-party games on this engine.
    std::set<std::string> games;
    bool supports(const std::string& tag) const { return games.empty() || games.count(tag); }
    std::map<u64, u64> devices; // credential -> original member, never another alias
    u64 owner(u64 device) const {
        auto it = devices.find(device);
        return it == devices.end() ? device : it->second;
    }
    bool link(u64 device, u64 member);

    // Check the signing key before resolving membership. Even the original
    // key can be disabled without revoking the other devices it owns.
    std::set<u64> revoked_keys;
    std::set<u64> members;
    std::map<std::string, std::string> invites; // label -> secret, held only by the operator and recipient
    std::map<std::string, u64> claims;
    std::filesystem::path directory;

    bool allows(u64 id) const { return access == Access::Open || members.count(id); }
    bool load_claims(const std::filesystem::path& dir, std::string& error);
    bool redeem(const CommunityProof& proof);

    std::map<u64, u64> bans; // player number -> UTC expiry, zero for permanent
    std::set<std::string> blocked_ips;
    std::set<u64> kicks, closures; // one-shot actions on reload

    static std::string ip(const Address& address) {
        u8 bytes[16];
        address.ip16(bytes);
        return std::string(reinterpret_cast<const char*>(bytes), sizeof bytes);
    }

    bool banned(u64 player) const {
        auto it = bans.find(player);
        return it != bans.end() && (!it->second || it->second > u64(std::time(nullptr)));
    }

    static bool number(std::string_view s, u64& value) {
        if (s.empty()) return false;
        auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
        return ec == std::errc{} && end == s.data() + s.size() && value;
    }

    static bool parse(std::string_view text, CommunityRules& result, std::string& error) {
        CommunityRules next;
        bool policy = false, membership = false;
        auto trim = [](std::string_view s) {
            const auto start = s.find_first_not_of(" \t\r");
            return start == s.npos ? std::string_view{} : s.substr(start, s.find_last_not_of(" \t\r") - start + 1);
        };
        for (unsigned line = 1; !text.empty(); ++line) {
            auto end = text.find('\n');
            auto row = text.substr(0, end);
            text.remove_prefix(end == text.npos ? text.size() : end + 1);
            row = trim(row.substr(0, row.find('#')));
            if (row.empty()) continue;
            auto pos = row.find('=');
            auto key = trim(row.substr(0, pos));
            auto value = pos == row.npos ? std::string_view{} : trim(row.substr(pos + 1));
            if (key == "mods" && !policy && (value == "on" || value == "off")) {
                policy = true;
                next.stock = value == "off";
                continue;
            }
            if (key == "games" && next.games.empty()) {
                for (;;) {
                    auto comma = value.find(',');
                    auto game = trim(value.substr(0, comma));
                    if (game != "gt3" && game != "gt4" && game != "tt") {
                        error = "games must list gt3, gt4 or tt";
                        return false;
                    }
                    if (!next.games.insert(game == "gt3" ? "" : game == "gt4" ? "gt4r" : "ttr").second) {
                        error = "duplicate game";
                        return false;
                    }
                    if (comma == value.npos) break;
                    value.remove_prefix(comma + 1);
                }
                continue;
            }
            if (key == "membership" && !membership) {
                membership = true;
                if (value == "open") continue;
                if (value == "approval") { next.access = Access::Approval; continue; }
                if (value == "invite") { next.access = Access::Invite; continue; }
            }
            if (key == "invite") {
                auto label = invite_label(value);
                if (!label.empty() && next.invites.emplace(label, value).second) continue;
            }
            u64 id = 0, until = 0;
            if (key == "block_ip") {
                Address address;
                if (parse_address(std::string(value), 1, address) && address.port() == 1) {
                    next.blocked_ips.insert(ip(address));
                    continue;
                }
            } else if (key == "suspend") {
                auto space = value.find(' ');
                if (space != value.npos && number(value.substr(0, space), id) &&
                    number(trim(value.substr(space)), until) && next.bans.emplace(id, until).second) continue;
            } else if (number(value, id)) {
                if (key == "revoke_key" && next.revoked_keys.insert(id).second) continue;
                if (key == "member" && next.members.insert(id).second) continue;
                if (key == "ban" && next.bans.emplace(id, 0).second) continue;
                if (key == "kick") { next.kicks.insert(id); continue; }
                if (key == "close") { next.closures.insert(id); continue; }
            }
            error = "invalid or duplicate rule on line " + std::to_string(line);
            return false;
        }
        if (!policy) {
            error = "specify mods = on or mods = off";
            return false;
        }
        result = std::move(next);
        return true;
    }
};
} // namespace gt3r::net
