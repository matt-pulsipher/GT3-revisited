#pragma once

#include "base/config.h"
#include "net/rendezvous.h"

#include <algorithm>

namespace gt3r::net {

// This address is also the only application update source. A relay selected for
// multiplayer, including one from an invitation, never changes that choice.
inline constexpr char kOfficialServer[] = "gt3r.gameversions.com";

inline std::string server_key(std::string_view address) {
    std::string key = to_lower(trim(address));
    const std::string suffix = ":" + std::to_string(kDefaultRelayPort);
    if (key.ends_with(suffix) && key.find(':') == key.size() - suffix.size()) key.resize(key.size() - suffix.size());
    return key;
}

inline bool official_server(std::string_view address) { return server_key(address) == kOfficialServer; }

// Keep [online] server as the active choice for older clients. Read a pre-existing
// custom relay on first use, including before switching back to the official one.
struct SavedServers {
    std::vector<std::string> addresses{kOfficialServer, ""};

    static bool valid(std::string_view address) {
        const std::string key = server_key(address);
        return !key.empty() && address.size() <= 255 && key.find_first_of(" \t\r\n/#;") == std::string::npos;
    }

    void add(std::string_view address) {
        if (!valid(address)) return;
        const std::string key = server_key(address);
        if (std::none_of(addresses.begin(), addresses.end(), [&](auto& s) { return server_key(s) == key; }))
            addresses.emplace_back(trim(address));
    }

    explicit SavedServers(const IniDocument& cfg) {
        if (const auto* section = cfg.find("community_servers"))
            for (const auto& [name, address] : section->entries)
                if (name == "server") add(address);
        add(cfg.get("online", "server").value_or(""));
    }

    void select(IniDocument& cfg, const std::string& address) {
        add(address);
        cfg.set("online", "server", address);
        cfg.remove("community_servers", "server");
        for (size_t i = 2; i < addresses.size(); ++i)
            cfg.get_or_add("community_servers").entries.emplace_back("server", addresses[i]);
    }
};
} // namespace gt3r::net
