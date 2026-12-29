#pragma once
#include "net/gamebanana.h"
#include <map>
#include <optional>

namespace gt3r::gb {
struct Installed {
    int file = 0, added = 0;
    std::string version;
    std::map<std::string, std::string> paths; // folder -> content fingerprint
    std::string conflict;
};
using Inventory = std::map<int, Installed>;

// All disk and archive work, including disposal of an abandoned preview, belongs on a worker.
Inventory inventory(Job&, const std::string& data, int game, const std::vector<Mod>& catalog);
// First field is priority. Remaining fields are declared shader parameters.
// Retain the source for an exact comparison when saving, including comments.
struct Setting {
    std::string name, value, note;
    bool valid(std::string_view text) const;
    bool integer = false;
};
struct Settings {
    std::optional<std::string> source;
    std::vector<Setting> fields;
};
Settings read_settings(Job&, const std::string& data, int game, const Mod&, const Installed&, const std::string& folder);
void save_settings(Job&, const std::string& data, int game, const Mod&, const Installed&, const std::string& folder,
                   const Settings&);

struct Preview {
    std::vector<std::string> destinations;
    std::string conflict, staging;
    std::map<std::string, std::string> staged_hashes;
    Mod mod;
    FileInfo file;
    Installed before;
    ~Preview();
};
std::shared_ptr<Preview> prepare(Job&, Client&, const std::string& data, const Mod&, const FileInfo&);
Installed commit(Job&, const std::string& data, Preview&);
} // namespace gt3r::gb
