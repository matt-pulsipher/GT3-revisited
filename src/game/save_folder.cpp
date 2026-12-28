#include "game/save_folder.h"

#include "base/file.h"
#include "base/host_copy.h"
#include "game/gt_save.h"
#include "platform/document_tree.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <mutex>
#include <vector>

namespace gt3r::game {

namespace {

std::mutex g_mutex;
std::string g_folder; // the chosen folder, with a trailing separator ("": none)

std::string with_sep(std::string d) {
    if (!d.empty() && d.back() != '/' && d.back() != '\\') d += '/';
    return d;
}

bool ends_with(const std::string& name, const char* ext) {
    std::string e = ext;
    if (name.size() < e.size()) return false;
    return std::equal(e.rbegin(), e.rend(), name.rbegin(),
                      [](char a, char b) { return std::tolower(u8(a)) == std::tolower(u8(b)); });
}

} // namespace

std::string save_folder() {
    {
        std::lock_guard lock(g_mutex);
        if (!g_folder.empty()) return g_folder;
    }
    return user_data_dir();
}

bool save_folder_chosen() {
    std::lock_guard lock(g_mutex);
    return !g_folder.empty();
}

void set_save_folder(std::string dir) {
    std::lock_guard lock(g_mutex);
    g_folder = with_sep(std::move(dir));
}

SaveFolderCopy copy_save_folder(const std::string& from, const std::string& to) {
    SaveFolderCopy c;
    const std::string src = with_sep(from), dst = with_sep(to);
    if (src.empty() || dst.empty()) return c;
    std::vector<HostCopy> copies;
    for (const char* folder : {"saves", "replays"})
        if (host_is_directory(src + folder) && !host_path_exists(dst + folder)) copies.push_back({src + folder, dst + folder});
    // Nothing to copy into saves/: made first, so that a folder the game cannot write fails here.
    const bool make = copies.empty() || copies.front().to != dst + "saves";
    const bool fresh = make && !host_path_exists(dst + "saves");
    c.ok = (!make || host_make_dir(dst + "saves/")) && host_copy_new(copies, 1); // (1: the region folders)
    if (!c.ok) {
        if (fresh) host_remove(dst + "saves");
        return c;
    }
    for (const HostCopy& k : copies)
        for (const std::string& f : k.files) {
            c.saves += k.to == dst + "saves" && ends_with(f, ".sav");
            c.replays += k.to == dst + "replays" && ends_with(f, ".gt3replay");
        }
    return c;
}

bool same_save_folder(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    if (platform::is_document_tree_path(a) || platform::is_document_tree_path(b)) return with_sep(a) == with_sep(b);
    namespace fs = std::filesystem;
    auto path = [](const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); };
    std::error_code ec;
    if (fs::equivalent(path(a), path(b), ec) && !ec) return true;
    std::string x = with_sep(a), y = with_sep(b);
    std::replace(x.begin(), x.end(), '\\', '/');
    std::replace(y.begin(), y.end(), '\\', '/');
    return x == y; // (neither there yet)
}

} // namespace gt3r::game
