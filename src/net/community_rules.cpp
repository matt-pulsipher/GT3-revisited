#include "net/community_rules.h"

#include <cstdio>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace gt3r::net {

bool CommunityRules::load_claims(const std::filesystem::path& dir, std::string& error) {
    directory = dir;

    std::error_code ec;
    // Keep read-only native deployments working until the first link.
    if (!std::filesystem::exists(dir, ec) && !ec && invites.empty()) return true;
    if (!ec) std::filesystem::create_directories(dir, ec);
    if (ec) {
        error = "cannot create the membership directory";
        return false;
    }
    auto read = [](const auto& path, u64& id) {
        std::ifstream file(path, std::ios::binary);
        std::string record;
        return std::getline(file, record) && !file.eof() && file.peek() == EOF && number(record, id);
    };
    const auto links = dir / "devices";
    if (std::filesystem::exists(links, ec)) {
        for (std::filesystem::directory_iterator it(links, ec), end; !ec && it != end; it.increment(ec)) {
            u64 device = 0, member = 0;
            if (!number(it->path().filename().string(), device) || !read(it->path(), member) ||
                device == member || !devices.emplace(device, member).second || devices.size() > 32768) {
                error = "invalid device membership";
                return false;
            }
        }
    }
    if (ec) {
        error = "cannot read linked devices";
        return false;
    }
    for (const auto& [label, secret] : invites) {
        auto path = dir / label;
        if (!std::filesystem::exists(path, ec) && !ec) continue;
        u64 id = 0;
        if (ec || !read(path, id)) {
            error = "cannot read invitation claim " + label;
            return false;
        }
        claims.emplace(label, id);
        members.insert(id);
    }
    for (auto [device, member] : devices) {
        if (devices.count(member) || members.count(device)) {
            error = "linked key cannot also be a separate member";
            return false;
        }
    }
    return true;
}

// Never replace another device or invitation record. Grant access only
// after a successful write, including on a retry after a restart.
static bool record_member(const std::filesystem::path& path, u64 player) {
#ifdef _WIN32
    auto* file = _wfopen(path.c_str(), L"wbx");
#else
    auto* file = std::fopen(path.c_str(), "wbx");
#endif
    if (!file) return false;
    auto record = std::to_string(player) + "\n";
    bool ok = std::fwrite(record.data(), 1, record.size(), file) == record.size() && std::fflush(file) == 0;
#ifdef _WIN32
    ok = ok && _commit(_fileno(file)) == 0;
#else
    ok = ok && fsync(fileno(file)) == 0;
#endif
    if (std::fclose(file) || !ok) return false;
    return true;
}

bool CommunityRules::link(u64 device, u64 member) {
    if (directory.empty() || !device || !member || device == member || members.count(device) ||
        devices.count(member) || devices.count(device) || devices.size() >= 32768 ||
        revoked_keys.count(device) || !allows(member) || banned(device) || banned(member)) return false;
    int count = 0;
    for (const auto& entry : devices) {
        if (entry.second == device) return false; // do not merge two memberships
        if (entry.second == member && ++count >= 7) return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(directory / "devices", ec);
    if (ec || !record_member(directory / "devices" / std::to_string(device), member)) return false;
    devices.emplace(device, member);
    return true;
}

bool CommunityRules::redeem(const CommunityProof& proof) {
    auto it = invites.find(proof.ticket);
    if (directory.empty() || it == invites.end() || claims.count(proof.ticket) || !proof.matches(it->second) ||
        revoked_keys.count(proof.player) || devices.count(proof.player) || !record_member(directory / proof.ticket, proof.player)) return false;
    claims.emplace(proof.ticket, proof.player);
    members.insert(proof.player);
    return true;
}
} // namespace gt3r::net
