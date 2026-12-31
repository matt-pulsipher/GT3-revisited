#pragma once
#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {
class IniDocument;
// Priority, legacy shader parameters, then typed author declarations.
// Retain the source for an exact comparison when saving, including comments.
struct ModSetting {
    std::string name, value, note;
    bool operator==(const ModSetting&) const = default;
    bool valid(std::string_view text) const;
    bool at_default() const;
    bool integer = false;
    std::string default_value{};
    enum class Kind { Number, Toggle, Slider, Choice };
    Kind kind = Kind::Number;
    std::string label{}, shader{}, sound{};
    std::vector<std::string> options{};
    double minimum = 0, maximum = 1, step = 1;
    bool custom() const { return kind != Kind::Number; }
    std::string display(std::string_view text) const;
    float uniform() const;
    void slide(double fraction);
};
// The earlier browser spelling remains readable. The rules section is never an option.
inline std::optional<std::string_view> option_id(std::string_view section) {
    if (section.starts_with("settings.") && section != "settings.requires") return section.substr(9);
    if (section.starts_with("setting.")) return section.substr(8);
    return {};
}
// The editor, runtime and updater share the same schema and validation.
std::vector<ModSetting> mod_options(const IniDocument& ini);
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
