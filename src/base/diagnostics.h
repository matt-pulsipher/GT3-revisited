#pragma once

#include "base/bytes.h"

namespace gt3r {
class IniDocument;
class Vfs;

// Snapshot the report and file choices on explicit request, never in a frame
// loop. The selected save/replay is read only when the player confirms.
class Diagnostics {
public:
    Diagnostics(std::string data, const IniDocument& config, const Vfs* vfs,
                const std::string& serial, const std::string& version, const std::string& app_revision = {});
    enum class Kind { GT3Save, GT3Replay, GT4Replay, Rider, Ride };
    void scan(std::string folder, Kind kind);
    void add_card(const std::string& game_file, const std::string& label);
    std::vector<std::string> choices{"None"};
    size_t selected = 0;
    std::string contents() const;
    // Returns the new archive's path, or empty on failure. No partial export
    // when a selected attachment has disappeared or is no longer readable.
    std::string write() const;

private:
    struct Part {
        std::string path, name, magic;
    };
    std::string data_;
    std::vector<std::pair<std::string, Bytes>> reports_;
    std::vector<std::vector<Part>> attachments_{{}};
};
} // namespace gt3r
