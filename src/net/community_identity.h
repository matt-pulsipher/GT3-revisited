#pragma once

#include "net/rendezvous.h"

#include <array>
#include <memory>

namespace gt3r::net {

// A key is private to one game's data directory and one normalized relay address.
class CommunityIdentity {
public:
    using Ptr = std::shared_ptr<CommunityIdentity>;
    static Ptr load(const std::string& directory, const std::string& server);
    static Ptr generate();
    // An ephemeral second signature proves possession of a one-use code.
    // Neither participant sends the code itself or its installation's secret.
    using Public = std::array<u8, 32>;
    static std::string link_code();
    static Ptr link_key(std::string_view code);
    const Public& public_key() const { return public_; }
    void countersign(Writer& packet) const;
    static bool check_link(const Public& key, ByteSpan packet);
    ~CommunityIdentity();
    CommunityIdentity(const CommunityIdentity&) = delete;
    CommunityIdentity& operator=(const CommunityIdentity&) = delete;
    u64 player() const;
    // Append proof to an unpadded request, after its game tag. An empty
    // invitation means a normal visit (or an explicit approval request).
    bool sign(Writer& request, bool mods, bool apply = false, std::string_view invite = {}) const;

private:
    CommunityIdentity() = default;
    std::array<u8, 64> secret_{};
    std::array<u8, 32> public_{};
};

struct CommunityProof {
    u64 player = 0;
    bool mods = false, apply = false;
    std::string ticket;
    ByteSpan message, mac;
    std::array<u8, 16> digest{};
    bool verify(ByteSpan packet, Reader tail);
    bool matches(std::string_view invite) const;
};

// A short reference for matching approval requests. Never used to authorize access.
std::string application_reference(u64 player);

// Invitations use ten random base32 characters. Only the label and a proof bound
// to the applicant travel on the wire. The label also names the claim file.
std::string invite_label(std::string_view invite);
} // namespace gt3r::net
