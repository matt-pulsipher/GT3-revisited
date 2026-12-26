#pragma once

// Linux DRM fdinfo (Documentation/gpu/drm-usage-stats.rst). A duplicated descriptor reports the same client.
// Some drivers give both the old drm-memory-vram and its replacement, drm-resident-vram, in one file.
#include <charconv>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace gt3r::memory {

class DrmMemory {
public:
    void add(std::string_view info) {
        std::string_view device, client;
        std::optional<std::uint64_t> bytes;
        while (!info.empty()) {
            const auto end = info.find('\n');
            const auto line = info.substr(0, end);
            info.remove_prefix(end == info.npos ? info.size() : end + 1);
            const auto colon = line.find(':');
            if (colon == line.npos) continue;
            const auto key = line.substr(0, colon);
            const auto start = line.find_first_not_of(" \t", colon + 1);
            if (start == line.npos) continue;
            const auto value = line.substr(start);
            if (key == "drm-pdev") device = value;
            else if (key == "drm-client-id") client = value;
            else if (key == "drm-resident-vram" || (key == "drm-memory-vram" && !bytes)) {
                std::uint64_t n;
                const auto [p, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
                if (ec != std::errc{}) continue;
                const auto unit = value.substr(p - value.data());
                if (unit == " KiB") bytes = n << 10;
                else if (unit == " MiB") bytes = n << 20;
                else if (unit.empty()) bytes = n;
            }
        }
        if (bytes && !client.empty() && clients_.emplace(device, client).second) resident = resident.value_or(0) + *bytes;
    }

    std::optional<std::uint64_t> resident;

private:
    std::set<std::pair<std::string, std::string>> clients_;
};

} // namespace gt3r::memory
