#pragma once

#include <string>

namespace gt3r::ra {

// Separate from settings, saves, crash reports and any disc-specific data.
struct Account {
    std::string username, token;
    static std::string path_for(const std::string& directory);
    static Account read(const std::string& path);
    bool save(const std::string& path) const;
    static bool forget(const std::string& path);
};

} // namespace gt3r::ra
