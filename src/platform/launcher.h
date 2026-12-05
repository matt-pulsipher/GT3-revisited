#pragma once

// A game launcher that installs and updates the game from its GitHub releases (RecompLauncher;
// recomplauncher.json at the top of each desktop package says how to start it). Its rules: it sets
// RECOMPLAUNCHER=1 for every game it starts and installs every release itself, so the game checks
// for no updates and offers none to download; and it passes RECOMPLAUNCHER_DATA, the one folder
// the game writes in (config, saves, replays, screenshots, logs, mods, caches), which it moves,
// backs up and keeps through updates. Caches go in its "cache" folder, which its save copies skip.

#include <string>

namespace gt3r::platform {

// RECOMPLAUNCHER=1: started by the launcher, which installs the updates.
bool launcher_installed();
bool launcher_installed(const char* recomplauncher); // the variable's value (nullptr: not set)

// RECOMPLAUNCHER_DATA with a trailing separator ("": not set or empty).
std::string launcher_data_dir();
std::string launcher_data_dir(const char* recomplauncher_data);

// The folder for caches (the Vulkan pipeline cache) inside the user data folder `data_dir`
// (trailing separator): "<data>/cache/" under the launcher, `data_dir` itself otherwise (where
// they always were).
std::string cache_dir(const std::string& data_dir);
std::string cache_dir(const std::string& data_dir, const char* recomplauncher_data);

} // namespace gt3r::platform
