#include "net/community_rules.h"

#include <cstdio>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace gt3r::net {

bool CommunityRules::load_claims(const std::filesystem::path& dir, std::string& error) {
    if (invites.empty()) return true;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        error = "cannot create the membership directory";
        return false;
    }
    directory = dir;
    for (const auto& [label, secret] : invites) {
        auto path = dir / label;
        if (!std::filesystem::exists(path, ec) && !ec) continue;
        std::ifstream file(path, std::ios::binary);
        std::string record;
        u64 id = 0;
        if (ec || !std::getline(file, record) || file.eof() || file.peek() != EOF || !number(record, id)) {
            error = "cannot read invitation claim " + label;
            return false;
        }
        claims.emplace(label, id);
        members.insert(id);
    }
    return true;
}

// One file per issued invitation. Exclusive creation also protects against
// retries after a restart. Do not admit anyone until the claim is durable.
bool CommunityRules::redeem(const CommunityProof& proof) {
    auto it = invites.find(proof.ticket);
    if (directory.empty() || it == invites.end() || claims.count(proof.ticket) || !proof.matches(it->second)) return false;
    auto path = directory / proof.ticket;
#ifdef _WIN32
    auto* file = _wfopen(path.c_str(), L"wbx");
#else
    auto* file = std::fopen(path.c_str(), "wbx");
#endif
    if (!file) return false;
    auto record = std::to_string(proof.player) + "\n";
    bool ok = std::fwrite(record.data(), 1, record.size(), file) == record.size() && std::fflush(file) == 0;
#ifdef _WIN32
    ok = ok && _commit(_fileno(file)) == 0;
#else
    ok = ok && fsync(fileno(file)) == 0;
#endif
    if (std::fclose(file) || !ok) return false;
    claims.emplace(proof.ticket, proof.player);
    members.insert(proof.player);
    return true;
}
} // namespace gt3r::net
