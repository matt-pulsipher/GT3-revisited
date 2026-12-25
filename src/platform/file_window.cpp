#include "platform/file_window.h"

#include "base/file.h"

#if defined(SDL_PLATFORM_ANDROID)
#include "base/log.h"
#include "platform/android_activity.h"

#include <optional>
#endif

#include <SDL3/SDL.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <algorithm>
#include <cstdio>

#include <atomic>
#include <cctype>
#include <memory>
#include <mutex>

namespace gt3r::platform {

#if defined(SDL_PLATFORM_ANDROID)
void AndroidDiscPicker::start(std::string& error) {
    if (pending_) return;
    LOG_INFO("Opening the Android disc picker");
    pending_ = with_activity_method("pickDisc", "()Z", [](JNIEnv* env, jobject act, jmethodID m) {
        return bool(env->CallBooleanMethod(act, m));
    });
    if (!pending_) {
        error = "Cannot open the Android file picker.";
        LOG_WARN("%s", error.c_str());
    }
}

void AndroidDiscPicker::take(std::string& path, std::string& error) {
    auto answer = with_activity_method("takeDiscPick", "()Ljava/lang/String;", [](JNIEnv* env, jobject act, jmethodID m) -> std::optional<std::string> {
        auto result = static_cast<jstring>(env->CallObjectMethod(act, m));
        if (!result) return std::nullopt;
        return take_java_string(env, result);
    });
    if (!answer) return;
    pending_ = false;
    if (answer->empty()) LOG_INFO("Disc picker canceled");
    else if (answer->starts_with("content://")) {
        LOG_INFO("Disc picker returned an image, opening it");
        path = std::move(*answer);
    } else {
        error = *answer == "unavailable" ? "Cannot open the Android file picker. Check that Files is enabled."
                                         : "The file picker did not return a file. Choose the image again in Files.";
        LOG_WARN("%s", error.c_str());
    }
}
#endif

namespace {

// The game's browser is a desktop's: Android (the Quest too) and iOS keep their own pickers, whose answers may be content
// URIs and bookmarked files the browser cannot list, and they answer every request.
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
constexpr bool kGameBrowser = false;
#else
constexpr bool kGameBrowser = true;
#endif

std::mutex g_mutex;
GameFileBrowser g_browser; // (main thread's)
std::atomic<bool> g_first{false};

// What one SDL window needs to fall back on the game's browser from SDL's thread.
struct Pending {
    FileWindowRequest request;
    FileWindowAnswer answer;
    std::string error;
};

void SDLCALL show_game_browser(void* user) { // (main thread)
    std::unique_ptr<Pending> p(static_cast<Pending*>(user));
    GameFileBrowser browser;
    {
        std::lock_guard lock(g_mutex);
        browser = g_browser;
    }
    if (browser) browser(std::move(p->request), std::move(p->answer));
    else p->answer("", p->error);
}

void SDLCALL on_answer(void* user, const char* const* files, int) {
    std::unique_ptr<Pending> p(static_cast<Pending*>(user));
    if (files) {
        p->answer(files[0] ? files[0] : "", "");
        return;
    }
    p->error = SDL_GetError();
    if (!kGameBrowser) { // (a phone's or the Quest's picker: its error, as before)
        p->answer("", p->error);
        return;
    }
    // The desktop's window could not open: the game's browser in its place, on the main thread.
    SDL_Log("The system's file window: %s; the game's browser instead", p->error.c_str());
    Pending* raw = p.release();
    if (!SDL_RunOnMainThread(show_game_browser, raw, false)) {
        std::unique_ptr<Pending> back(raw);
        back->answer("", back->error);
    }
}

} // namespace

void set_game_file_browser(GameFileBrowser browser) {
    std::lock_guard lock(g_mutex);
    g_browser = std::move(browser);
}

void set_game_file_browser_first(bool first) { g_first = first; }

bool game_file_browser_first() {
    if (!kGameBrowser) return false;
    if (g_first) return true;
    const char* d = SDL_getenv("GT3R_DIALOG");
    return d && SDL_strcmp(d, "browser") == 0;
}

std::vector<std::string> filter_extensions(const SDL_DialogFileFilter* filters, int count) {
    std::vector<std::string> out;
    for (int i = 0; filters && i < count; ++i) {
        const std::string pattern = filters[i].pattern ? filters[i].pattern : "";
        size_t at = 0;
        while (at <= pattern.size()) {
            size_t end = pattern.find(';', at);
            if (end == std::string::npos) end = pattern.size();
            std::string ext = pattern.substr(at, end - at);
            for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (!ext.empty() && ext != "*") out.push_back(std::move(ext)); // ("All files" beside them: the browser lists theirs)
            at = end + 1;
        }
    }
    return out;
}

void show_file_window(SDL_Window* window, const FileWindowRequest& request, const SDL_DialogFileFilter* filters, int count,
                      FileWindowAnswer answer) {
    if (game_file_browser_first()) {
        GameFileBrowser browser;
        {
            std::lock_guard lock(g_mutex);
            browser = g_browser;
        }
        if (browser) {
            browser(request, std::move(answer));
            return;
        }
    }
    auto* p = new Pending{request, std::move(answer), {}};
    const char* start = request.start.empty() ? nullptr : request.start.c_str();
    switch (request.kind) {
    case FileWindowRequest::Kind::OpenFile: SDL_ShowOpenFileDialog(on_answer, p, window, filters, count, start, false); break;
    case FileWindowRequest::Kind::OpenFolder: SDL_ShowOpenFolderDialog(on_answer, p, window, start, false); break;
    case FileWindowRequest::Kind::SaveFile: {
        const std::string where = request.start.empty() ? request.name
                                  : request.start.back() == '/' ? request.start + request.name
                                                                : request.start + "/" + request.name;
        SDL_ShowSaveFileDialog(on_answer, p, window, filters, count, where.empty() ? nullptr : where.c_str());
        break;
    }
    }
}

namespace {

#if defined(_WIN32)
constexpr char kSep = '\\';
#else
constexpr char kSep = '/';
#endif

bool is_sep(char c) { return c == '/' || c == '\\'; }

std::string with_sep(std::string dir) {
    if (dir.empty() || !is_sep(dir.back())) dir += kSep;
    return dir;
}

// SDL's user folder, else (a desktop without its folder settings, XDG's user-dirs) the home folder's of that name.
std::string user_folder(SDL_Folder folder) {
    if (const char* f = SDL_GetUserFolder(folder); f && *f && host_is_directory(f)) return with_sep(f);
    if (folder == SDL_FOLDER_HOME) return {};
    const std::string home = user_folder(SDL_FOLDER_HOME);
    const std::string dir = home.empty() ? std::string() : with_sep(home + (folder == SDL_FOLDER_DOWNLOADS ? "Downloads" : "Documents"));
    return folder != SDL_FOLDER_DOWNLOADS && folder != SDL_FOLDER_DOCUMENTS ? std::string() : host_is_directory(dir) ? dir : std::string();
}

} // namespace

std::vector<BrowsePlace> browse_places() {
    std::vector<BrowsePlace> out;
    auto add = [&out](std::string name, const std::string& dir) {
        if (dir.empty() || std::any_of(out.begin(), out.end(), [&dir](const BrowsePlace& p) { return p.dir == dir; })) return;
        out.push_back({std::move(name), dir});
    };
    add("Home", user_folder(SDL_FOLDER_HOME));
    add("Downloads", user_folder(SDL_FOLDER_DOWNLOADS));
    add("Documents", user_folder(SDL_FOLDER_DOCUMENTS));
#if defined(_WIN32)
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(drives & (DWORD(1) << i))) continue;
        const std::string root = std::string(1, char('A' + i)) + ":\\";
        const UINT type = GetDriveTypeA(root.c_str());
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;
        add(std::string("Drive ") + char('A' + i) + ":" + (type == DRIVE_REMOVABLE ? " (USB or card)" : type == DRIVE_CDROM ? " (disc drive)" : ""), root);
    }
#elif defined(SDL_PLATFORM_MACOS)
    for (const HostDirEntry& e : host_dir_entries("/Volumes/"))
        if (e.dir && !e.name.empty() && e.name[0] != '.') add("Drive: " + e.name, "/Volumes/" + e.name + "/");
#else
    const char* user = SDL_getenv("USER");
    std::vector<std::string> roots{"/run/media/", "/media/"};
    if (user && *user) roots.insert(roots.begin(), {std::string("/run/media/") + user + "/", std::string("/media/") + user + "/"});
    for (const std::string& root : roots)
        for (const HostDirEntry& e : host_dir_entries(root))
            if (e.dir && !(user && e.name == user)) add("Drive: " + e.name, root + e.name + "/"); // (a user's folder: its drives)
    add("Computer", "/");
#endif
    return out;
}

std::string browse_start_folder(const std::string& start) {
    if (!start.empty() && start.find("://") == std::string::npos) {
        if (host_is_directory(start)) return with_sep(start);
        const size_t cut = start.find_last_of("/\\");
        if (cut != std::string::npos && host_is_directory(start.substr(0, cut + 1))) return start.substr(0, cut + 1);
    }
    if (std::string d = user_folder(SDL_FOLDER_DOWNLOADS); !d.empty()) return d;
    if (std::string h = user_folder(SDL_FOLDER_HOME); !h.empty()) return h;
#if defined(_WIN32)
    return "C:\\";
#else
    return "/";
#endif
}

std::string browse_parent(const std::string& dir) {
    std::string d = dir;
    while (d.size() > 1 && is_sep(d.back())) d.pop_back();
    if (d.empty() || (d.size() == 1 && is_sep(d[0]))) return {};        // "/"
    if (d.size() == 2 && d[1] == ':') return {};                         // "C:\\"
    const size_t cut = d.find_last_of("/\\");
    return cut == std::string::npos ? std::string() : d.substr(0, cut + 1);
}

std::string browse_child(const std::string& dir, const std::string& name, bool folder) {
    std::string p = with_sep(dir) + name;
    return folder ? with_sep(std::move(p)) : p;
}

bool browse_matches(const std::string& name, const std::vector<std::string>& extensions) {
    if (extensions.empty()) return true;
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot + 1);
    for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    return std::find(extensions.begin(), extensions.end(), ext) != extensions.end();
}

std::string browse_size_text(unsigned long long bytes) {
    char buf[32];
    if (bytes >= (1ull << 30)) std::snprintf(buf, sizeof buf, "%.1f GB", double(bytes) / double(1ull << 30));
    else if (bytes >= (1ull << 20)) std::snprintf(buf, sizeof buf, "%.0f MB", double(bytes) / double(1ull << 20));
    else std::snprintf(buf, sizeof buf, "%.0f KB", double(bytes) / 1024.0);
    return buf;
}

} // namespace gt3r::platform
