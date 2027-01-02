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

std::string application_reference(u64 player) {
    const auto ref = label("application/" + std::to_string(player));
    return ref.substr(0, 4) + "-" + ref.substr(4, 4);
}

static constexpr std::string_view alphabet = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";

std::string invite_label(std::string_view invite) {
    if (invite.size() != 10 || invite.find_first_not_of(alphabet) != invite.npos) return {};
    return label(invite);
}

std::string CommunityIdentity::link_code() {
    std::array<u8, 20> bytes;
    if (!entropy(bytes)) return {};
    std::string code;
    static_assert(alphabet.size() == 32);
    for (auto b : bytes) code += alphabet[b & 31];
    return code;
}

CommunityIdentity::Ptr CommunityIdentity::link_key(std::string_view code) {
    if (code.size() != 20 || code.find_first_not_of(alphabet) != code.npos) return {};
    Seed seed;
    crypto_blake2b(seed.data(), seed.size(), reinterpret_cast<const u8*>(code.data()), code.size());
    Ptr key(new CommunityIdentity);
    crypto_eddsa_key_pair(key->secret_.data(), key->public_.data(), seed.data());
    return key;
}

bool CommunityIdentity::check_link(const Public& key, ByteSpan packet) {
    return packet.size() >= 64 && !crypto_eddsa_check(packet.last(64).data(), key.data(), packet.data(), packet.size() - 64);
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
    namespace fs = std::filesystem;
    const fs::path root(std::u8string(directory.begin(), directory.end()));
    const auto folder = root / "community"; // separate Recomp Launcher save entry
    const auto legacy = root / ("community-" + label(server) + ".key");
    const auto path = folder / legacy.filename();
    std::error_code ec;
    if (fs::create_directory(folder, ec)) {
#ifndef _WIN32
        fs::permissions(folder, fs::perms::owner_all, ec);
#endif
    }
    if (ec) return {};
    // A restored key wins. Import a valid legacy key with the same exclusive
    // create as a new key, and only retire the old copy after a successful save.
    const bool restored = fs::exists(path, ec);
    if (ec) return {};
    const bool migrate = !restored && fs::exists(legacy, ec);
    if (ec) return {};
    Ptr key;
    if (restored || migrate) {
        std::ifstream input(restored ? path : legacy, std::ios::binary);
        Seed seed{};
        input.read(reinterpret_cast<char*>(seed.data()), seed.size());
        if (!input || input.peek() != EOF) {
            crypto_wipe(seed.data(), seed.size());
            return {};
        }
        key.reset(new CommunityIdentity);
        crypto_eddsa_key_pair(key->secret_.data(), key->public_.data(), seed.data());
        if (restored) return key;
    } else key = generate();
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
    if (std::fclose(out) || !written) {
        fs::remove(path, ec);
        return {};
    }
    if (migrate) fs::remove(legacy, ec);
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
    countersign(w);
    return true;
}

void CommunityIdentity::countersign(Writer& w) const {
    std::array<u8, 64> signature;
    crypto_eddsa_sign(signature.data(), secret_.data(), w.data.data(), w.data.size());
    w.bytes(signature);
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
