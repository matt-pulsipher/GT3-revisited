#include "platform/launcher.h"

#include <SDL3/SDL_stdinc.h>

#include <string_view>

namespace gt3r::platform {

bool launcher_installed(const char* recomplauncher) {
    return recomplauncher && std::string_view(recomplauncher) == "1";
}

bool launcher_installed() { return launcher_installed(SDL_getenv("RECOMPLAUNCHER")); }

std::string launcher_data_dir(const char* recomplauncher_data) {
    if (!recomplauncher_data || !*recomplauncher_data) return {};
    std::string dir = recomplauncher_data;
    if (dir.back() != '/' && dir.back() != '\\') dir += '/';
    return dir;
}

std::string launcher_data_dir() { return launcher_data_dir(SDL_getenv("RECOMPLAUNCHER_DATA")); }

std::string cache_dir(const std::string& data_dir, const char* recomplauncher_data) {
    return launcher_data_dir(recomplauncher_data).empty() ? data_dir : data_dir + "cache/";
}

std::string cache_dir(const std::string& data_dir) {
    return cache_dir(data_dir, SDL_getenv("RECOMPLAUNCHER_DATA"));
}

} // namespace gt3r::platform
