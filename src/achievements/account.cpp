#include "achievements/account.h"

#include "base/file.h"

#include <SDL3/SDL_platform.h>
#if defined(SDL_PLATFORM_ANDROID)
#include "platform/android_activity.h"
#elif defined(SDL_PLATFORM_IOS)
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>
#endif

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace gt3r::ra {

namespace {

bool valid(std::string_view value) {
    return !value.empty() && value.size() <= 512 && value.find_first_of("\n\r\0", 0, 3) == std::string_view::npos;
}

} // namespace

std::string Account::path_for(const std::string& directory) {
    if (directory.empty()) return {};
    // iOS Documents and Android files are exported by the apps for saves,
    // mods and screenshots. Keep the login outside both trees.
#if defined(SDL_PLATFORM_ANDROID)
    std::string dir = platform::with_activity_method("achievementDirectory", "()Ljava/lang/String;",
        [](JNIEnv* env, jobject activity, jmethodID method) {
            return platform::take_java_string(env, static_cast<jstring>(env->CallObjectMethod(activity, method)));
        });
    if (dir.empty()) return {};
    dir += '/';
#elif defined(SDL_PLATFORM_IOS)
    char* pref = SDL_GetPrefPath("", "RetroAchievements");
    if (!pref) return {};
    std::string dir(pref);
    SDL_free(pref);
#else
    const std::string& dir = directory;
#endif
    return dir + "retroachievements.login";
}

Account Account::read(const std::string& path) {
    if (path.empty()) return {};
    auto file = File::open(path);
    if (!file || !file->size() || file->size() > 1025) return {};
    try {
        const Bytes bytes = file->read_at(0, size_t(file->size()));
        const std::string data(bytes.begin(), bytes.end());
        const auto line = data.find('\n');
        if (line != std::string::npos) {
            Account account{data.substr(0, line), data.substr(line + 1)};
            if (valid(account.username) && valid(account.token)) return account;
        }
    } catch (const FormatError&) {}
    return {};
}

bool Account::save(const std::string& path) const {
    if (path.empty() || !valid(username) || !valid(token)) return false;
    const std::string data = username + '\n' + token;
    const std::string temp = path + ".tmp";
    host_remove(temp);
#if defined(_WIN32)
    const bool ok = write_host_file(temp, {reinterpret_cast<const u8*>(data.data()), data.size()});
#else
    const int fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd == -1) return false;
    const bool wrote = write(fd, data.data(), data.size()) == ssize_t(data.size());
    const bool ok = close(fd) == 0 && wrote;
#endif
    if (ok && host_rename(temp, path)) return true;
    host_remove(temp);
    return false;
}

bool Account::forget(const std::string& path) {
    return path.empty() || !host_path_exists(path) || host_remove(path);
}

} // namespace gt3r::ra
