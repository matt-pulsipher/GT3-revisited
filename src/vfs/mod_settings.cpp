#include "vfs/mod_settings.h"
#include "base/config.h"
#include "base/file.h"
#include "base/sha256.h"
#include "render/mod_shader_source.h"
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <random>
#include <set>

namespace gt3r {
bool ModSetting::at_default() const {
    // Compare at the precision used by the game. Stepping back to 1.0 may produce "1".
    if (value == default_value) return true;
    if (integer) return std::strtoll(value.c_str(), nullptr, 10) == std::strtoll(default_value.c_str(), nullptr, 10);
    return std::strtof(value.c_str(), nullptr) == std::strtof(default_value.c_str(), nullptr);
}

bool ModSetting::valid(std::string_view text) const {
    if (text.empty() || text.size() > 63 || text.find_first_not_of("0123456789+-.eE") != text.npos) return false;
    std::string token(text);
    char* end = nullptr;
    if (integer) {
        errno = 0;
        auto n = std::strtoll(token.c_str(), &end, 10);
        if (errno || n < INT_MIN || n > INT_MAX) return false;
    } else {
        if (!std::isfinite(std::strtof(token.c_str(), &end))) return false;
    }
    return end == token.data() + token.size();
}

namespace {
namespace fs = std::filesystem;
fs::path path(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}
std::string utf8(const fs::path& p) {
    auto name = p.generic_u8string();
    return {name.begin(), name.end()};
}
fs::path manifest_path(const std::string& mods, const std::string& folder) {
    auto root = path(mods);
    if (folder.empty() || folder == "." || folder == ".." || folder.find_first_of("/\\:") != folder.npos ||
        folder.find('\0') != folder.npos || !fs::is_directory(fs::symlink_status(root)) ||
        !fs::is_directory(fs::symlink_status(root / path(folder))))
        throw FormatError("Missing or linked mod folder.");
    return root / path(folder) / "mod.ini";
}
std::optional<std::string> source(const fs::path& file) {
    auto status = fs::symlink_status(file);
    if (!fs::exists(status)) return {};
    if (!fs::is_regular_file(status) || fs::file_size(file) > 128 * 1024) throw FormatError("Unsafe or oversized mod.ini.");
    auto data = read_host_file(utf8(file));
    if (!data) throw FormatError("Cannot read mod.ini.");
    return std::string(data->begin(), data->end());
}
// Track the spans of the numeric tokens so all other bytes survive a save.
struct Document {
    ModSettings settings;
    struct Span {
        size_t at, length;
    };
    std::vector<Span> spans;
    size_t priority_at = std::string::npos;

    explicit Document(const fs::path& file) {
        settings.source = source(file);
        std::string_view text = settings.source ? std::string_view(*settings.source) : std::string_view{};
        settings.fields.push_back({"Priority", "0", {}, true});
        spans.push_back({text.npos, 0});
        std::string_view section;
        std::set<std::string_view> keys;
        for (auto raw : split(text, '\n')) {
            auto line = trim(raw);
            if (line.empty() || line.front() == '#' || line.front() == ';') continue;
            if (line.front() == '[') {
                auto close = line.find(']');
                if (close != line.npos) {
                    auto rest = trim(line.substr(close + 1));
                    if (rest.empty() || rest.front() == ';' || rest.front() == '#') {
                        section = trim(line.substr(1, close - 1));
                        if (section == "mod") priority_at = raw.data() - text.data() + raw.size();
                    }
                }
                continue;
            }
            auto eq = line.find('=');
            if (eq == line.npos) continue;
            auto key = trim(line.substr(0, eq));
            bool priority = section == "mod" && key == "priority";
            if (!priority && (section != "shader.parameters" || !render::mod_shader_param_name_ok(key))) continue;
            auto value = trim(line.substr(eq + 1));
            auto marker = value.find_first_of(";#");
            auto number = trim(value.substr(0, marker));
            ModSetting field{priority ? "Priority" : std::string(key), std::string(number),
                             marker == value.npos ? "" : std::string(trim(value.substr(marker + 1, 160))), priority};
            Span span{size_t(number.data() - text.data()), number.size()};
            if (priority) {
                if (spans[0].at != text.npos || !field.valid(number)) throw FormatError("Check the priority in mod.ini.");
                settings.fields[0] = field;
                spans[0] = span;
            } else if (field.valid(number) && settings.fields.size() <= render::kModShaderMaxParams) {
                if (!keys.insert(key).second) throw FormatError("Duplicate shader parameter in mod.ini.");
                settings.fields.push_back(field);
                spans.push_back(span);
            }
        }
        for (auto& field : settings.fields)
            field.default_value = field.value;
    }
};
std::string digest(std::string_view data) {
    return sha256_hex(ByteSpan(reinterpret_cast<const u8*>(data.data()), data.size()));
}
fs::path defaults_path(const std::string& mods, const std::string& folder, bool create) {
    auto root = path(mods);
    if (root.filename().empty()) root = root.parent_path();
    auto dir = root.parent_path() / "mod-defaults";
    if (create && !fs::exists(fs::symlink_status(dir))) fs::create_directory(dir);
    auto status = fs::symlink_status(dir);
    if (fs::exists(status) && !fs::is_directory(status)) throw FormatError("Unsafe mod defaults directory.");
    return dir / (digest(folder) + ".ini");
}
std::string key(const ModSetting& f) {
    return f.integer ? "priority" : "shader." + f.name;
}
void load_defaults(const std::string& mods, const std::string& folder, ModSettings& settings) {
    auto data = source(defaults_path(mods, folder, false));
    if (!data) return;
    auto record = IniDocument::parse(*data);
    // A different manifest in a reused folder is a new baseline.
    if (record.get("defaults", "manifest") != digest(settings.source.value_or(""))) return;
    for (auto& f : settings.fields) {
        auto value = record.get("defaults", key(f));
        if (value && f.valid(*value)) f.default_value = *value;
    }
}
} // namespace

ModDefaultsChange::ModDefaultsChange(const std::string& mods, const std::string& folder, const std::string& staging,
                                     const ModSettings& defaults, std::string_view installed) {
    auto target = defaults_path(mods, folder, true);
    auto temp = path(staging) / ("new-" + digest(folder) + ".ini");
    auto backup = path(staging) / ("old-" + digest(folder) + ".ini");
    if (fs::exists(fs::symlink_status(temp)) || fs::exists(fs::symlink_status(backup)))
        throw FormatError("Unexpected staged defaults.");
    IniDocument record;
    record.set("defaults", "manifest", digest(installed));
    for (const auto& f : defaults.fields)
        record.set("defaults", key(f), f.default_value);
    file_ = utf8(target);
    backup_ = utf8(backup);
    temp_ = utf8(temp);
    if (!record.save(temp_)) throw FormatError("Cannot stage mod defaults.");
}
void ModDefaultsChange::apply() {
    auto target = path(file_), backup = path(backup_);
    had_previous_ = fs::exists(fs::symlink_status(target));
    if (had_previous_ && !fs::is_regular_file(fs::symlink_status(target))) throw FormatError("Unsafe mod defaults file.");
    if (had_previous_) fs::rename(target, backup);
    if (!host_rename(temp_, file_)) {
        if (had_previous_) fs::rename(backup, target);
        throw FormatError("Cannot save mod defaults.");
    }
    applied_ = true;
}
ModDefaultsChange::~ModDefaultsChange() {
    if (!applied_) return;
    if (had_previous_)
        host_rename(backup_, file_);
    else {
        std::error_code ec;
        fs::remove(path(file_), ec);
    }
}
void ModDefaultsChange::commit() {
    applied_ = false;
}

ModSettings package_mod_settings(const std::string& mods, const std::string& folder) {
    return Document(manifest_path(mods, folder)).settings;
}
ModSettings read_mod_settings(const std::string& mods, const std::string& folder) {
    auto settings = package_mod_settings(mods, folder);
    load_defaults(mods, folder, settings);
    return settings;
}
void save_mod_settings(const std::string& mods, const std::string& folder, const ModSettings& edit,
                       const std::atomic<bool>& cancel) {
    if (cancel) throw FormatError("Cancelled.");
    auto file = manifest_path(mods, folder);
    Document doc(file);
    if (doc.settings.source != edit.source || doc.settings.fields.size() != edit.fields.size())
        throw FormatError("Settings changed on disk. Reopen Mod settings.");
    auto text = edit.source.value_or("");
    // Apply edits from the end so even a [mod] section after the shaders keeps its offsets.
    std::map<size_t, std::pair<size_t, std::string>, std::greater<>> changes;
    for (size_t i = 0; i < edit.fields.size(); ++i) {
        const auto& value = edit.fields[i].value;
        const auto& old = doc.settings.fields[i];
        if (value == old.value) continue;
        if (!old.valid(value)) throw FormatError("Invalid value for " + old.name);
        const auto span = doc.spans[i];
        if (span.at != text.npos)
            changes[span.at] = {span.length, value};
        else if (doc.priority_at != text.npos) {
            const bool crlf = doc.priority_at && text[doc.priority_at - 1] == '\r';
            changes[doc.priority_at] = {0, "\npriority = " + value + (crlf ? "\r" : "")};
        } else
            changes[0] = {0, "[mod]\npriority = " + value + "\n"};
    }
    if (changes.empty()) return;
    for (const auto& [at, change] : changes)
        text.replace(at, change.first, change.second);
    if (text.size() > 128 * 1024) throw FormatError("Settings are too large.");
    auto dir = file.parent_path() / ("settings-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(dir)) throw FormatError("Cannot stage settings.");
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{dir};
    auto temp = utf8(dir / "mod.ini");
    if (!write_host_file(temp, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size())))
        throw FormatError("Cannot write settings.");
    load_defaults(mods, folder, doc.settings);
    ModDefaultsChange defaults(mods, folder, utf8(dir), doc.settings, text);
    if (cancel) throw FormatError("Cancelled.");
    if (source(manifest_path(mods, folder)) != edit.source) throw FormatError("Settings changed on disk. Reopen Mod settings.");
    defaults.apply();
    if (!host_rename(temp, utf8(file))) throw FormatError("Cannot replace mod.ini.");
    defaults.commit();
}
} // namespace gt3r
