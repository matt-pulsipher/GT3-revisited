#ifdef _WIN32
#define _CRT_RAND_S
#include <stdlib.h>
#endif

#include "net/community_identity.h"
#include "../../third_party/monocypher/monocypher.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace gt3r::net {
namespace {
using Seed = std::array<u8, 32>;
constexpr u8 signed_profile = 0xc2;

bool entropy(std::span<u8> out) {
#ifdef _WIN32
    for (auto& byte : out) {
        unsigned int n = 0;
        if (rand_s(&n)) return false;
        byte = u8(n);
    }
    return true;
#else
    std::ifstream in("/dev/urandom", std::ios::binary);
    return bool(in.read(reinterpret_cast<char*>(out.data()), out.size()));
#endif
}

std::string label(std::string_view value) {
    u8 bytes[16];
    crypto_blake2b(bytes, sizeof bytes, reinterpret_cast<const u8*>(value.data()), value.size());
    std::string result;
    constexpr char digits[] = "0123456789abcdef";
    for (u8 b : bytes) {
        result += digits[b >> 4];
        result += digits[b & 15];
    }
    return result;
}

u64 number(ByteSpan key) {
    u8 hash[8];
    crypto_blake2b(hash, sizeof hash, key.data(), key.size());
    Reader r(hash);
    return get_u64(r);
}

std::array<u8, 32> invitation_mac(std::string_view code, ByteSpan message) {
    std::array<u8, 32> mac;
    crypto_blake2b_keyed(mac.data(), mac.size(), reinterpret_cast<const u8*>(code.data()), code.size(),
                         message.data(), message.size());
    return mac;
}
} // namespace

std::string invite_label(std::string_view invite) {
    if (invite.size() != 32 || invite.find_first_not_of("0123456789abcdef") != invite.npos) return {};
    return label(invite);
}

CommunityIdentity::~CommunityIdentity() { crypto_wipe(secret_.data(), secret_.size()); }

CommunityIdentity::Ptr CommunityIdentity::generate() {
    Seed seed{};
    if (!entropy(seed)) return {};
    Ptr key(new CommunityIdentity);
    crypto_eddsa_key_pair(key->secret_.data(), key->public_.data(), seed.data());
    return key;
}

CommunityIdentity::Ptr CommunityIdentity::load(const std::string& directory, const std::string& server) {
    if (directory.empty() || server.empty()) return {};
    auto path = std::filesystem::path(std::u8string(directory.begin(), directory.end())) / ("community-" + label(server) + ".key");
    std::ifstream input(path, std::ios::binary);
    if (input) {
        Seed seed{};
        input.read(reinterpret_cast<char*>(seed.data()), seed.size());
        if (!input || input.peek() != EOF) {
            crypto_wipe(seed.data(), seed.size());
            return {};
        }
        Ptr key(new CommunityIdentity);
        crypto_eddsa_key_pair(key->secret_.data(), key->public_.data(), seed.data());
        return key;
    }
    // Never truncate an existing key, including one another running game just created.
    auto key = generate();
    if (!key) return {};
#ifdef _WIN32
    auto* out = _wfopen(path.c_str(), L"wbx");
#else
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return {};
    auto* out = fdopen(fd, "wb");
    if (!out) ::close(fd);
#endif
    if (!out) return {};
    bool written = std::fwrite(key->secret_.data(), 1, 32, out) == 32;
    if (std::fclose(out) || !written) return {};
    return key;
}

u64 CommunityIdentity::player() const { return number(public_); }

bool CommunityIdentity::sign(Writer& w, bool mods, bool apply, std::string_view invite) const {
    std::array<u8, 16> salt;
    if (!entropy(salt)) return false;
    w.u8_(signed_profile);
    w.u8_(mods);
    w.u8_(apply);
    w.bytes(public_);
    w.bytes(salt);
    auto ticket = invite_label(invite);
    if (!invite.empty() && ticket.empty()) return false;
    w.str(ticket);
    if (!ticket.empty()) w.bytes(invitation_mac(invite, w.data));
    std::array<u8, 64> signature;
    crypto_eddsa_sign(signature.data(), secret_.data(), w.data.data(), w.data.size());
    w.bytes(signature);
    return true;
}

bool CommunityProof::verify(ByteSpan packet, Reader r) {
    if (!r.str().empty()) get_version(r);
    if (r.u8_() != signed_profile) return false;
    mods = r.u8_() != 0;
    apply = r.u8_() != 0;
    auto key = r.bytes(32);
    r.bytes(16);
    ticket = r.str();
    if (!ticket.empty() && (ticket.size() != 32 || !apply)) return false;
    if (!r.ok() || packet.size() < r.remaining()) return false;
    message = packet.first(packet.size() - r.remaining());
    mac = r.bytes(ticket.empty() ? 0 : 32);
    auto sig = r.bytes(64);
    if (!r.ok() || r.remaining() || packet.size() < 64) return false;
    auto signed_data = packet.first(packet.size() - 64);
    if (crypto_eddsa_check(sig.data(), key.data(), signed_data.data(), signed_data.size())) return false;
    crypto_blake2b(digest.data(), digest.size(), signed_data.data(), signed_data.size());
    player = number(key);
    return player != 0;
}

bool CommunityProof::matches(std::string_view invite) const {
    return mac.size() == 32 && invite_label(invite) == ticket &&
           crypto_verify32(mac.data(), invitation_mac(invite, message).data()) == 0;
}
} // namespace gt3r::net
