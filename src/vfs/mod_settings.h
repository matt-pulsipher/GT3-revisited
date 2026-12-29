#pragma once
#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {
// First field is priority. Remaining fields are declared shader parameters.
// Retain the source for an exact comparison when saving, including comments.
struct ModSetting {
    std::string name, value, note;
    bool valid(std::string_view text) const;
    bool integer = false;
};
struct ModSettings {
    std::optional<std::string> source;
    std::vector<ModSetting> fields;
};

// Work on the selected VFS folder, including local ZIPs and launcher folder names.
ModSettings read_mod_settings(const std::string& mods, const std::string& folder);
void save_mod_settings(const std::string& mods, const std::string& folder, const ModSettings&, const std::atomic<bool>& cancel);
} // namespace gt3r
