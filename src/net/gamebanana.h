#pragma once

#include "base/bytes.h"
#include "net/gamebanana_source.h"
#include "vfs/mod_archive.h"
#include <chrono>
#include <functional>

namespace gt3r::gb {

struct FileInfo {
    int id = 0, size = 0, added = 0;
    std::string name, version, description, blocked;
};
struct Category {
    int id, parent, depth;
    std::string name;
    int count = 0;
};
struct Mod {
    int game = 0, id = 0, added = 0, modified = 0, downloads = -1;
    std::string name, author, version, category, text, credits, notes;
    int root = 0, leaf = 0;
    std::vector<int> categories;
    std::vector<std::string> images;
    std::vector<FileInfo> files;
    bool updates = false;
    std::string page() const { return "https://gamebanana.com/mods/" + std::to_string(id); }
};
struct Page {
    std::vector<Mod> mods;
    bool more = false;
};
enum class Sort { Popular, New, Updated };
Page parse_page(int game, int page, std::string_view json);
Mod parse_detail(int game, int id, std::string_view json);
std::vector<Category> parse_categories(int game, std::string_view json);
// Join the title's tree with its visible index. The first row is always All mods.
std::vector<Category> organize_categories(std::vector<Mod>& mods, std::vector<Category> tree);
std::vector<Mod> filter(const std::vector<Mod>& mods, Sort sort, std::string_view search, int category);
bool newer(const Mod& mod, int installed_file, int added);

struct Job {
    std::atomic<bool> cancel{false};
    ModInstallProgress progress;
    void check() const;
};
using Sink = std::function<bool(ByteSpan)>;
struct Response {
    int status = 0;
    std::string location;
};
// Exactly one GET. Redirects are checked in Client before another request.
using Transport = std::function<Response(const std::string&, const Job&, const Sink&)>;
Response get(const std::string& url, const Job& job, const Sink& sink);
struct Picture {
    int w, h;
    Bytes rgba;
};
std::shared_ptr<Picture> decode(ByteSpan data);

// One browser, one game. Accessed by one worker at a time.
class Client {
public:
    explicit Client(int game, Transport fetch = get) : game_(game), fetch_(std::move(fetch)) {}
    std::vector<Mod> catalog(Job& job, bool refresh = false);
    std::vector<Category> categories(Job& job, bool refresh = false);
    Mod detail(Job& job, int id, bool refresh = false);
    std::shared_ptr<Picture> picture(Job& job, const std::string& url);
    // Always resolve and check the file on a fresh profile. For a browser selection,
    // also verify that its metadata still matches what was shown to the player.
    Mod download(Job& job, int game, Source source, const FileInfo* selection, const Sink& sink);

private:
    void request(Job&, const std::string&, size_t limit, bool archive, const Sink&);
    std::string read(Job&, const std::string&, bool refresh);
    struct Cached {
        std::string url, body;
        std::chrono::steady_clock::time_point until;
    };
    int game_;
    Transport fetch_;
    std::vector<Cached> cache_;
    std::chrono::steady_clock::time_point retry_{};
};
} // namespace gt3r::gb
