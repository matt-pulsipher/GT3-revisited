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
    bool at_default() const;
    bool integer = false;
    std::string default_value{};
};
struct ModSettings {
    std::optional<std::string> source;
    std::vector<ModSetting> fields;
    void reset() {
        for (auto& field : fields)
            field.value = field.default_value;
    }
};

// Stage profile metadata beside the caller's other temporary files. Keep the
// old record until the caller commits the manifest (or the full installation).
class ModDefaultsChange {
public:
    ModDefaultsChange(const std::string& mods, const std::string& folder, const std::string& staging, const ModSettings& defaults,
                      std::string_view installed);
    ModDefaultsChange(const ModDefaultsChange&) = delete;
    ~ModDefaultsChange();
    void apply();
    void commit();

private:
    std::string file_, backup_, temp_;
    bool applied_ = false, had_previous_ = false;
};
// Before merging the player's settings into an unpacked update.
ModSettings package_mod_settings(const std::string& mods, const std::string& folder);

// Work on the selected VFS folder, including local ZIPs and launcher folder names.
ModSettings read_mod_settings(const std::string& mods, const std::string& folder);
void save_mod_settings(const std::string& mods, const std::string& folder, const ModSettings&, const std::atomic<bool>& cancel);
} // namespace gt3r
