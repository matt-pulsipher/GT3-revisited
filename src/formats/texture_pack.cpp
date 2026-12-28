#include "formats/texture_pack.h"
#include "formats/pcsx2_textures.h"
#include "formats/gs_memory.h"

#include "base/file.h"
#include "base/log.h"
#include "base/parallel_for.h"
#include "formats/clut_animation.h"
#include "formats/menu/pmb.h"
#include "formats/model/gtm1.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <thread>
#include <utility>

namespace gt3r::texture_pack {

u64 key_of(u32 width, u32 height, const u32* rgba) {
    u64 h = 14695981039346656037ull;
    auto add = [&h](u32 w) { h = (h ^ w) * 1099511628211ull; };
    add(width);
    add(height);
    for (size_t i = 0, n = size_t(width) * height; i < n; ++i) add(rgba[i]);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}

std::string key_name(u64 key) {
    char s[17];
    std::snprintf(s, sizeof s, "%016llx", static_cast<unsigned long long>(key));
    return s;
}

std::optional<u64> key_in_file_name(std::string_view name) {
    if (name.size() < 4 + 16) return std::nullopt;
    std::string_view ext = name.substr(name.size() - 4);
    if (!(ext[0] == '.' && (ext[1] | 0x20) == 'p' && (ext[2] | 0x20) == 'n' && (ext[3] | 0x20) == 'g')) return std::nullopt;
    std::string_view stem = name.substr(0, name.size() - 4);
    std::string_view hex = stem.substr(stem.size() - 16);
    if (stem.size() > 16) {
        const char sep = stem[stem.size() - 17];
        if (sep != '-' && sep != '_' && sep != '.' && sep != ' ') return std::nullopt;
    }
    u64 key = 0;
    for (char c : hex) {
        int d = c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1;
        if (d < 0) return std::nullopt;
        key = key << 4 | u64(d);
    }
    return key;
}

// --- pictures on several threads -------------------------------------------------

namespace {

// What every for_each_picture shares.
struct Hands {
    std::mutex mutex;
    const int memory = SDL_GetSystemRAM(); // MB; 0 when not known
    // Threads not lent yet: none on a device sold with 4 GB or less, where a race load leaves no memory to spare. At most
    // four, as they run beside the menus' drawing at the same priority.
    unsigned helpers = memory < 5 * 1024 ? 0 : std::clamp(std::thread::hardware_concurrency(), 3u, 7u) - 3;
    const u64 limit = u64(std::clamp(memory / 64, 0, 128)) << 20;
    u64 bytes = 0, most = 0; // in hand
};

Hands& hands() {
    static Hands& h = *new Hands; // (kept to the end: a course may still be building as the program exits)
    return h;
}

// Thrown on a helper whose picture has no room.
struct NoRoom {};

// The memory the picture this thread is putting in place takes, from reading its file until its texels are the
// texture's. A calling thread goes ahead whatever is in hand, as it does without helpers; nothing waits.
struct InHand {
    explicit InHand(bool on_helper) : helper(on_helper) { current = this; }
    ~InHand() {
        current = nullptr;
        Hands& h = hands();
        std::lock_guard lock(h.mutex);
        h.bytes -= bytes;
    }
    void take(u64 more) {
        Hands& h = hands();
        std::lock_guard lock(h.mutex);
        if (helper && h.bytes + more > h.limit) throw NoRoom{};
        bytes += more, h.bytes += more, h.most = std::max(h.most, h.bytes);
    }
    const bool helper;
    u64 bytes = 0;
    static thread_local InHand* current; // (none where one thread does all)
};
thread_local InHand* InHand::current = nullptr;

// A picture's file; beside helpers once there is room for it: the file, with its image data and the rows that inflates
// to, then with the rows and the texels.
Bytes read_picture(const std::string& path) {
    const std::unique_ptr<File> file = File::open(path);
    if (!file) { // (a file of unknown size, as some Android folders give, is read to its end)
        if (std::optional<Bytes> data = read_host_file(path)) return std::move(*data);
        throw FormatError("cannot read the file");
    }
    if (InHand::current) {
        u8 head[24];
        const size_t n = size_t(std::min<u64>(file->size(), sizeof head));
        file->read_at(0, head, n);
        u64 texels = 0;
        if (const auto size = png_size({head, n}); size && Pack::fits_replacement(size->first, size->second))
            texels = u64(size->first) * size->second;
        InHand::current->take(file->size() + std::max(file->size() + 4 * texels, 8 * texels));
    }
    Bytes data(size_t(file->size()));
    file->read_at(0, data.data(), data.size());
    return data;
}

} // namespace

void for_each_picture(size_t n, const std::function<void(size_t)>& work) {
    std::vector<size_t> again; // done by this thread alone in the end
    again.reserve(n);
    Hands& h = hands();
    unsigned lent;
    {
        std::lock_guard lock(h.mutex);
        lent = unsigned(std::min<size_t>(h.helpers, n ? n - 1 : 0));
        h.helpers -= lent;
    }
    if (!lent) {
        for (size_t k = 0; k < n; ++k) work(k);
        return;
    }
    std::mutex mutex;
    std::atomic<size_t> next{0};
    const std::thread::id caller = std::this_thread::get_id();
    parallel_for(lent + 1, lent + 1, [&](size_t) { // (its work must not throw)
        // Helpers keep the caller's priority: it waits for the pictures they are on, and a busy system may hold a
        // low-priority thread back for seconds.
        const bool helper = std::this_thread::get_id() != caller;
        for (size_t k; (k = next++) < n;) {
            bool room = true;
            try {
                InHand in_hand(helper);
                work(k);
                continue;
            } catch (const NoRoom&) {
                room = false;
            } catch (...) { // (memory or open files may have run short because of the others)
            }
            std::lock_guard lock(mutex);
            again.push_back(k);
            if (!room) return;
        }
    });
    {
        std::lock_guard lock(h.mutex);
        h.helpers += lent;
    }
    while (next < n) again.push_back(next++); // (every helper had given up before this thread had a turn)
    std::sort(again.begin(), again.end());
    for (size_t k : again) work(k);
}

PicturesInHand pictures_in_hand() {
    Hands& h = hands();
    std::lock_guard lock(h.mutex);
    return {std::exchange(h.most, h.bytes), h.limit, h.helpers};
}

// --- Pack ----------------------------------------------------------------------

bool Pack::add_file(u64 key, std::string path, std::string source, size_t priority) {
    return files_.emplace(key, File{std::move(path), std::move(source), priority}).second;
}

std::string Pack::source_of(u64 key) const {
    auto it = files_.find(key);
    return it == files_.end() ? std::string() : it->second.source;
}

namespace {

void collect_pngs(const std::string& dir, int depth, std::vector<std::pair<u64, std::string>>& out) {
    if (depth > 16) return;
    for (const HostName& e : host_dir_names(dir)) {
        if (e.dir) collect_pngs(dir + "/" + e.name, depth + 1, out);
        else if (std::optional<u64> key = key_in_file_name(e.name)) out.emplace_back(*key, dir + "/" + e.name);
    }
}

} // namespace

std::vector<std::pair<u64, std::string>> pictures_in(const std::string& dir) {
    std::vector<std::pair<u64, std::string>> found;
    collect_pngs(dir, 0, found);
    return found;
}

size_t Pack::add_folder(const std::string& dir, const std::string& source) {
    size_t added = 0;
    for (auto& [key, path] : pictures_in(dir)) added += add_file(key, std::move(path), source) ? 1 : 0;
    return added;
}

std::shared_ptr<const Image> Pack::find(u64 key) const {
    const auto file = files_.find(key);
    return file == files_.end() ? nullptr : load(file->second);
}

void Pack::forget_pictures() const {
    std::lock_guard lock(mutex_);
    cache_.clear();
    uses_.clear();
    cache_bytes_ = 0;
}

bool Pack::add_pcsx2_file(std::string name, std::string path, std::string source, size_t priority) {
    return pcsx2_files_.emplace(std::move(name), File{std::move(path), std::move(source), priority}).second;
}

std::shared_ptr<const Image> Pack::find_pcsx2(const std::string& name) const {
    const auto file = pcsx2_files_.find(name);
    return file == pcsx2_files_.end() ? nullptr : load(file->second);
}

std::shared_ptr<const Image> Pack::find_best(u64 native, const std::string& name, bool& pcsx2) const {
    const auto a = files_.find(native);
    const auto b = pcsx2_files_.find(name);
    const bool has_native = a != files_.end();
    if (b != pcsx2_files_.end() && (!has_native || b->second.priority > a->second.priority)) {
        if (auto image = load(b->second)) {
            pcsx2 = true;
            return image;
        }
        return has_native ? load(a->second) : nullptr;
    }
    if (has_native)
        if (auto image = load(a->second)) return image;
    if (b == pcsx2_files_.end()) return nullptr;
    pcsx2 = true;
    return load(b->second);
}

std::shared_ptr<const Image> Pack::load(const File& file) const {
    const File* key = &file;
    {
        std::lock_guard lock(mutex_);
        if (auto it = cache_.find(key); it != cache_.end()) {
            uses_.splice(uses_.begin(), uses_, it->second.use);
            return it->second.image;
        }
        if (broken_.count(key)) return nullptr;
    }
    std::shared_ptr<Image> img;
    std::string error;
    const std::string& path = file.path;
    try {
        PngImage png = decode_png(read_picture(path), kMaxReplacementSide, kMaxReplacementPixels);
        img = std::make_shared<Image>();
        img->width = png.width, img->height = png.height, img->rgba = std::move(png.rgba);
    } catch (const std::exception& e) {
        if (InHand::current) throw; // (for_each_picture tries it again without helpers)
        error = e.what();
    }
    std::lock_guard lock(mutex_);
    if (!img) {
        if (broken_.insert(key).second) LOG_WARN("Texture pack: %s: %s", path.c_str(), error.c_str());
        return nullptr;
    }
    if (auto it = cache_.find(key); it != cache_.end()) return it->second.image; // another thread was first
    uses_.push_front(key);
    cache_[key] = {img, uses_.begin()};
    cache_bytes_ += img->rgba.size() * 4;
    while (cache_bytes_ > kCacheBytes && uses_.size() > 1) {
        auto old = cache_.find(uses_.back());
        cache_bytes_ -= old->second.image->rgba.size() * 4;
        cache_.erase(old);
        uses_.pop_back();
    }
    return img;
}

// --- the current pack ------------------------------------------------------------

namespace {

std::mutex g_pack_mutex;
std::shared_ptr<const Pack> g_pack;

} // namespace

void set_pack(std::shared_ptr<const Pack> pack) {
    if (pack && pack->size() == 0) pack.reset();
    {
        std::lock_guard lock(g_pack_mutex);
        g_pack.swap(pack);
        if (g_pack == pack) return;
    }
    if (pack) pack->forget_pictures();
}

std::shared_ptr<const Pack> current_pack() {
    std::lock_guard lock(g_pack_mutex);
    return g_pack;
}

std::shared_ptr<const Image> replacement(u32 width, u32 height, const u32* rgba) {
    std::shared_ptr<const Pack> pack = current_pack();
    if (!pack || width == 0 || height == 0) return nullptr;
    return pack->find(key_of(width, height, rgba));
}

std::vector<u64> keys_of_set(ByteSpan tex1, int paint) {
    std::vector<scene::Texture> full;
    gtm1::decode_texture_set(tex1, full, "", paint, nullptr, false);
    std::vector<u64> keys;
    keys.reserve(full.size());
    for (const scene::Texture& t : full) keys.push_back(key_of(t.width, t.height, t.rgba.data()));
    return keys;
}

namespace {

// The last set looked up on this thread, as the lookups need it: callers ask for each texture of
// a set in turn. Its keys and GS memory are made on first use.
struct LastSet {
    size_t size = 0;
    u64 digest = 0;
    Tex1 set;
    bool keyed = false;
    std::vector<u64> keys;
    std::unique_ptr<GsMemory> gs;
};

u64 digest_of(ByteSpan b) {
    u64 h = 14695981039346656037ull;
    for (u8 c : b) h = (h ^ c) * 1099511628211ull;
    return h;
}

} // namespace

std::optional<Image> replacement(ByteSpan tex1, size_t index, const Tex1::Region& region,
                                 std::shared_ptr<const Pack> pack) {
    if (!pack) return std::nullopt;
    if (!Tex1::is_tex1(tex1)) return std::nullopt;
    tex1 = tex1.subspan(0, std::min<size_t>(tex1.size(), rd32(tex1, 0x0C)));
    thread_local LastSet last;
    const u64 digest = digest_of(tex1);
    if (last.size != tex1.size() || last.digest != digest) {
        last.size = 0;
        last.set = Tex1::parse(tex1);
        last.keyed = false, last.keys.clear(), last.gs.reset();
        last.size = tex1.size(), last.digest = digest;
    }
    const Tex1& set = last.set;
    if (index >= set.textures.size()) return std::nullopt;
    u64 native_key = 0;
    if (pack->has_native()) {
        if (!last.keyed) {
            try {
                last.keys = keys_of_set(tex1);
            } catch (const std::exception&) {
                last.keys.clear();
            }
            last.keyed = true;
        }
        if (index >= last.keys.size()) return std::nullopt;
        native_key = last.keys[index];
    }
    const auto& t = set.textures[index].tex0;
    if (!pack->has_pcsx2()) {
        const auto r = pack->find(native_key);
        return r ? crop_picture(*r, t.width(), t.height(), region) : std::nullopt;
    }
    if (!last.gs) {
        last.gs = std::make_unique<GsMemory>();
        set.upload(tex1, *last.gs);
    }
    const auto base = last.gs->decode_rgba(t, t.width(), t.height());
    const auto r = replacement_for_set(*pack, set, index, last.gs.get(), base.data(), native_key);
    return r ? crop_picture(*r, t.width(), t.height(), region) : std::nullopt;
}

std::optional<Image> crop_picture(const Image& picture, u32 fw, u32 fh, const Tex1::Region& region) {
    if (region.x == 0 && region.y == 0 && region.width == fw && region.height == fh) return picture;
    const double sx = double(picture.width) / fw, sy = double(picture.height) / fh;
    auto edge = [](double v, u32 limit) { return u32(std::clamp<long long>(std::llround(v), 0, limit)); };
    const u32 x0 = edge(region.x * sx, picture.width), x1 = edge((region.x + region.width) * sx, picture.width);
    const u32 y0 = edge(region.y * sy, picture.height), y1 = edge((region.y + region.height) * sy, picture.height);
    if (x1 <= x0 || y1 <= y0) return std::nullopt;
    Image out;
    out.width = x1 - x0, out.height = y1 - y0;
    out.rgba.resize(size_t(out.width) * out.height);
    for (u32 y = 0; y < out.height; ++y)
        std::memcpy(&out.rgba[size_t(y) * out.width], &picture.rgba[size_t(y0 + y) * picture.width + x0], size_t(out.width) * 4);
    return out;
}

std::optional<Image> replacement(ByteSpan tex1, size_t index, std::shared_ptr<const Pack> pack) {
    if (!pack) return std::nullopt;
    const Tex1 set = Tex1::parse(tex1);
    if (index >= set.textures.size()) return std::nullopt;
    return replacement(tex1, index, set.region(index), std::move(pack));
}

bool replace_decoded(ByteSpan tex1, size_t index, Tex1::Image& img, std::shared_ptr<const Pack> pack) {
    std::optional<Image> r = replacement(tex1, index, std::move(pack));
    if (!r) return false;
    img.width = r->width, img.height = r->height, img.rgba = std::move(r->rgba);
    return true;
}

// --- Dump ------------------------------------------------------------------------

bool dump_reads(const std::string& path) {
    for (const char* dir : {"bgm/", "music/", "sound/", "stream/"})
        if (path.rfind(dir, 0) == 0) return false;
    for (const char* ext : {".pss", ".ads", ".ins", ".seq", ".vag"})
        if (path.size() > std::strlen(ext) && path.compare(path.size() - std::strlen(ext), std::string::npos, ext) == 0)
            return false;
    return true;
}

void for_each_texture(const std::string& path, ByteSpan data, const std::function<void(const FileTexture&)>& each) {
    // The file's Tex1 sets, each with a name: a menu page's pictures, or the sets in the file.
    std::vector<std::pair<std::string, ByteSpan>> sets;
    std::vector<Bytes> pictures; // a page's pictures, unpacked
    bool page = false;
    if (menu::PmbFile::is_pmb(data)) {
        try {
            menu::PmbFile pmb = menu::PmbFile::parse(data);
            pictures.reserve(pmb.images.size());
            for (size_t i = 0; i < pmb.images.size(); ++i) {
                try {
                    pictures.push_back(pmb.image_data(data, i));
                    sets.emplace_back("img" + std::to_string(i), pictures.back());
                } catch (const std::exception&) {
                }
            }
            page = true;
        } catch (const std::exception&) {
        }
    }
    if (!page) {
        size_t n = 0;
        for (size_t off : find_tex1_sets(data)) sets.emplace_back("set" + std::to_string(n++), data.subspan(off));
    }
    for (const auto& [label, bytes] : sets) {
        if (!Tex1::is_tex1(bytes)) continue;
        int paints = 1;
        try {
            paints = std::max<int>(1, int(gtm1::paint_variants(bytes).size()));
        } catch (const std::exception&) {
        }
        std::vector<u64> plain; // the paint 0 keys
        for (int p = 0; p < paints; ++p) {
            std::vector<scene::Texture> full;
            ClutTextures clut; // the textures its CLUT animations recolour (none with a paint)
            try {
                gtm1::decode_texture_set(bytes, full, "", p, &clut, false);
            } catch (const std::exception& e) {
                LOG_WARN("Textures: %s %s: %s", path.c_str(), label.c_str(), e.what());
                break;
            }
            if (page && full.size() > 1) full.resize(1);
            const std::vector<u32> animated = clut.records(); // record order: sorted
            for (size_t i = 0; i < full.size(); ++i) {
                const scene::Texture& t = full[i];
                if (t.width == 0 || t.height == 0) continue;
                FileTexture ft;
                ft.key = key_of(t.width, t.height, t.rgba.data());
                if (p == 0) plain.resize(std::max(plain.size(), i + 1)), plain[i] = ft.key;
                else if (i < plain.size() && plain[i] == ft.key) continue; // the paint leaves it as it is
                ft.name = label + "-" + std::to_string(i) + (p ? "-paint" + std::to_string(p) : "");
                ft.set = bytes, ft.index = i, ft.paint = p, ft.texture = &t;
                ft.animated = std::binary_search(animated.begin(), animated.end(), u32(i));
                each(ft);
            }
        }
    }
}

unsigned Dump::device_helpers() {
    if (SDL_GetSystemRAM() < 5 * 1024) return 0; // (MB)
    return std::clamp(std::thread::hardware_concurrency(), 3u, 6u) - 3;
}

Dump::~Dump() {
    write_all();
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    work_.notify_all();
    for (std::thread& t : threads_) t.join();
}

// A helper thread: encodes the pictures in turn. One it fails at is left to write_first. It has the calling thread's
// priority, not a lower one: that thread waits for it, and a busy machine may hold a low-priority thread back for minutes.
void Dump::help() {
    std::unique_lock lock(mutex_);
    for (;;) {
        work_.wait(lock, [this] { return stop_ || taken_ < waiting_.size(); });
        if (stop_) return;
        Picture& p = waiting_[taken_++]; // (stays in place: only the ends of the queue change)
        lock.unlock();
        try {
            p.png = encode_png(p.width, p.height, p.rgba);
            std::vector<u32>().swap(p.rgba);
        } catch (const std::exception&) {
        }
        lock.lock();
        p.done = true;
        encoded_.notify_one();
    }
}

void Dump::add(Picture picture) {
    constexpr u64 kMostBytes = 32ull << 20;
    const u64 bytes = picture.bytes();
    while (!waiting_.empty() && bytes_ + bytes > kMostBytes) write_first();
    {
        std::lock_guard lock(mutex_);
        waiting_.push_back(std::move(picture));
        bytes_ += bytes;
    }
    ++saved_;
    try {
        while (threads_.size() < helpers_) threads_.emplace_back([this] { help(); });
    } catch (const std::exception&) {
        helpers_ = unsigned(threads_.size());
    }
    if (threads_.empty()) write_first();
    else work_.notify_one();
}

// Writes the first picture waiting, encoded here when no helper has begun it or its helper failed.
void Dump::write_first() {
    Picture& p = waiting_.front();
    {
        std::unique_lock lock(mutex_);
        if (taken_ == 0) taken_ = 1;
        else encoded_.wait(lock, [&p] { return p.done; });
    }
    bool written = false;
    try {
        if (p.png.empty()) p.png = encode_png(p.width, p.height, p.rgba);
        if (made_dir_ != p.dir && host_make_dir(p.dir)) made_dir_ = p.dir;
        written = write_host_file(p.path, p.png);
        if (written && !p.animated) still_.emplace(p.key, p.path);
    } catch (const std::exception& e) {
        LOG_WARN("Textures: %s: %s", p.path.c_str(), e.what());
    }
    if (!written) failed_ = true, --saved_;
    std::lock_guard lock(mutex_);
    bytes_ -= p.bytes();
    waiting_.pop_front();
    --taken_;
}

void Dump::write_all() {
    while (!waiting_.empty()) write_first();
}

size_t Dump::add_file(const std::string& path, ByteSpan data, bool* ok) {
    const size_t before = saved_;
    const std::string dir = root_ + "/" + path;
    for_each_texture(path, data, [&](const FileTexture& ft) {
        const std::string name = ft.name + (ft.animated ? "-anim" : "");
        auto [it, fresh] = uses_.try_emplace(ft.key);
        it->second.push_back(path + "\t" + name);
        if (!fresh) {
            if (!ft.animated) return;
            // Saved still, animated here (the same pixels at the animation's reset): a replacement
            // would stop this animation, so the file is marked too, once it is written.
            while (std::any_of(waiting_.begin(), waiting_.end(), [&](const Picture& p) { return p.key == ft.key; })) write_first();
            auto still = still_.find(ft.key);
            if (still != still_.end()) {
                const std::string& from = still->second;
                const std::string to = from.substr(0, from.size() - 21) + "-anim" + from.substr(from.size() - 21);
                if (!host_rename(from, to)) failed_ = true;
                still_.erase(still);
            }
            return;
        }
        order_.push_back(ft.key);
        const scene::Texture& t = *ft.texture;
        add({dir, dir + "/" + name + "-" + key_name(ft.key) + ".png", ft.key, ft.animated, t.width, t.height, t.rgba});
    });
    if (failed_ && ok) *ok = false;
    return saved_ > before ? saved_ - before : 0;
}

bool Dump::finish() {
    write_all();
    std::string text = "# Texture keys and where the game uses them (docs/MODDING.md \"Texture packs\").\n"
                       "# key\tgame file\ttexture (picture or set - texture [- paint] [- anim: its colours animate,\n"
                       "# and a replacement shows as it is])\n";
    for (u64 key : order_)
        for (const std::string& use : uses_.at(key)) text += key_name(key) + "\t" + use + "\n";
    if (!host_make_dir(root_)) return false;
    return write_host_file(root_ + "/textures.txt", ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size())) && !failed_;
}

} // namespace gt3r::texture_pack
