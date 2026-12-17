#include "render/block_cache.h"

#include "base/file.h"
#include "base/log.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace gt3r::render {

namespace {

std::mutex g_dir_mutex;
std::string g_dir; // (g_dir_mutex)
std::atomic<u32> g_tmp_serial{0};

constexpr char kMagic[8] = {'G', 'T', '3', 'R', 'B', 'L', 'K', '1'};
struct Header {
    char magic[8];
    u32 tag, format, width, height, levels;
};

std::string cache_dir() {
    const std::lock_guard lock(g_dir_mutex);
    return g_dir;
}

std::string file_name(BlockFormat format, u32 w, u32 h, const std::array<u64, 2>& hash) {
    char name[96];
    std::snprintf(name, sizeof name, "%016llx%016llx_%ux%u_%u.blk", static_cast<unsigned long long>(hash[0]),
                  static_cast<unsigned long long>(hash[1]), w, h, unsigned(format));
    return name;
}

// Each level's block bytes, level 0 first.
std::vector<size_t> level_sizes(BlockFormat format, u32 w, u32 h) {
    std::vector<size_t> sizes;
    for (;;) {
        sizes.push_back(block_compressed_size(format, w, h));
        if (w == 1 && h == 1) return sizes;
        w = std::max(1u, w / 2), h = std::max(1u, h / 2);
    }
}

} // namespace

void set_block_cache_dir(const std::string& dir) {
    if (!dir.empty()) host_make_dir(dir);
    const std::lock_guard lock(g_dir_mutex);
    g_dir = dir;
}

void trim_block_cache() {
    const std::string dir = cache_dir();
    if (dir.empty()) return;
    std::vector<HostDirEntry> files = host_dir_entries(dir);
    std::erase_if(files, [](const HostDirEntry& e) { return e.dir || !e.name.ends_with(".blk"); });
    u64 total = 0;
    for (const HostDirEntry& e : files) total += e.size;
    if (total <= kBlockCacheBytes) return;
    std::sort(files.begin(), files.end(), [](const HostDirEntry& a, const HostDirEntry& b) { return a.mtime < b.mtime; });
    size_t removed = 0;
    for (const HostDirEntry& e : files) {
        if (total <= kBlockCacheBytes / 4 * 3) break;
        if (host_remove(dir + e.name)) total -= e.size, ++removed;
    }
    LOG_INFO("Texture compression: %zu cached textures removed (the folder was over %llu MB)", removed,
             static_cast<unsigned long long>(kBlockCacheBytes >> 20));
}

bool load_cached_blocks(BlockFormat format, u32 w, u32 h, const std::array<u64, 2>& hash, std::vector<std::vector<u8>>& levels) {
    if (!is_astc(format) || !w || !h) return false;
    const std::string dir = cache_dir();
    if (dir.empty()) return false;
    const std::optional<Bytes> data = read_host_file(dir + file_name(format, w, h, hash));
    if (!data || data->size() < sizeof(Header)) return false;
    Header head;
    std::memcpy(&head, data->data(), sizeof head);
    const std::vector<size_t> sizes = level_sizes(format, w, h);
    if (std::memcmp(head.magic, kMagic, 8) != 0 || head.tag != astc_cache_tag() || head.format != u32(format) || head.width != w ||
        head.height != h || head.levels != sizes.size())
        return false;
    size_t at = sizeof head, total = at;
    for (size_t s : sizes) total += s;
    if (data->size() != total) return false;
    levels.resize(sizes.size());
    for (size_t i = 0; i < sizes.size(); ++i) {
        levels[i].assign(data->begin() + std::ptrdiff_t(at), data->begin() + std::ptrdiff_t(at + sizes[i]));
        at += sizes[i];
    }
    return true;
}

void store_cached_blocks(BlockFormat format, u32 w, u32 h, const std::array<u64, 2>& hash,
                         const std::vector<std::vector<u8>>& levels) {
    if (!is_astc(format) || !w || !h) return;
    const std::string dir = cache_dir();
    if (dir.empty()) return;
    const std::vector<size_t> sizes = level_sizes(format, w, h);
    if (levels.size() != sizes.size()) return;
    Header head;
    std::memcpy(head.magic, kMagic, 8);
    head.tag = astc_cache_tag(), head.format = u32(format), head.width = w, head.height = h, head.levels = u32(sizes.size());
    Bytes data(sizeof head);
    std::memcpy(data.data(), &head, sizeof head);
    for (size_t i = 0; i < levels.size(); ++i) {
        if (levels[i].size() != sizes[i]) return;
        data.insert(data.end(), levels[i].begin(), levels[i].end());
    }
    // Written beside it, then renamed over it: a reader on another thread or a run cut short never sees half a file.
    const std::string path = dir + file_name(format, w, h, hash);
    char tmp[32];
    std::snprintf(tmp, sizeof tmp, ".%u.tmp", g_tmp_serial.fetch_add(1));
    if (!write_host_file(path + tmp, data) || !host_rename(path + tmp, path)) host_remove(path + tmp);
}

} // namespace gt3r::render
