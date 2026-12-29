#pragma once

// Texture packs (docs/MODDING.md "Texture packs"): PNG pictures, any size, that replace the
// game's textures as the engine decodes them, from the enabled mods' textures/ folders; and the
// texture dump, which saves the game's textures under the names a pack uses.
//
// A texture is named by its key, made from its full decode: the whole TEX0 size, the CLUT
// offset (CSA) honoured, CLUT animations at their reset state and a car paint applied, which is
// what gtm1::decode_texture_set gives. Decoders that take a texture another way (Tex1::decode
// keeps the REGION_CLAMP rectangle only) look it up by the same key, so one picture replaces a
// texture wherever the game shows it, and the copies the engine derives from it (alpha-tested
// cut-outs, masks) are made from the picture. A replaced texture keeps its place and size on
// screen: only its pixels change.

#include "base/bytes.h"
#include "formats/tex1.h"
#include "scene/model.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gt3r::texture_pack {

// FNV-1a (64-bit) over 32-bit words, the width, the height, then the texels in rows (RGBA8,
// R in the low byte), finished with SplitMix64's mix.
u64 key_of(u32 width, u32 height, const u32* rgba);
// 16 lower-case hex digits.
std::string key_name(u64 key);
// The key a file name ends in: "<16 hex digits>.png", or any name ending in '-', '_', '.' or a
// space and the 16 digits ("tyre-0123456789abcdef.png"). Case is ignored.
std::optional<u64> key_in_file_name(std::string_view name);

struct Image {
    u32 width = 0, height = 0;
    std::vector<u32> rgba; // RGBA8, row-major
};

// Replacement pictures by key.
class Pack {
public:
    // UI scaling, liveries and imported models keep their square limit.
    static constexpr u32 kMaxSide = 4096;
    // Replacement pictures can be panoramic. The full texture, including any area
    // outside a PCSX2 region, still fits in 64 MiB of RGBA8.
    static constexpr u32 kMaxReplacementSide = 8192;
    static constexpr u64 kMaxReplacementPixels = 4096ull * 4096;
    static constexpr bool fits_replacement(u64 width, u64 height) {
        return width && height && width <= kMaxReplacementSide && height <= kMaxReplacementSide &&
               width * height <= kMaxReplacementPixels;
    }

    // `path` replaces `key` unless an earlier file already does; true when added. `source`
    // names where it came from (a mod's id).
    bool add_file(u64 key, std::string path, std::string source = {}, size_t priority = 0);
    // Every PNG under `dir` (up to 16 folders deep) named by a key; returns how many it added.
    size_t add_folder(const std::string& dir, const std::string& source = {});
    size_t size() const { return files_.size() + pcsx2_files_.size(); }
    bool has_pcsx2() const { return !pcsx2_files_.empty(); }
    bool has_native() const { return !files_.empty(); }
    bool add_pcsx2_file(std::string name, std::string path, std::string source, size_t priority = 0);
    std::shared_ptr<const Image> find_best(u64 native, const std::string& name, bool& pcsx2) const;
    std::shared_ptr<const Image> find_pcsx2(const std::string& name) const;
    bool contains(u64 key) const { return files_.count(key) != 0; }
    bool contains_pcsx2(const std::string& name) const { return pcsx2_files_.count(name) != 0; }
    // The `source` of the file replacing `key`; empty when none does.
    std::string source_of(u64 key) const;
    // The picture that replaces `key`, decoded on first use and kept while it is among the
    // recently used; null when there is none or its file does not load.
    std::shared_ptr<const Image> find(u64 key) const;
    // Lets go of the decoded pictures it keeps; find() decodes them again.
    void forget_pictures() const;

private:
    struct File {
        std::string path, source;
        size_t priority = 0;
    };
    std::unordered_map<u64, File> files_;
    std::unordered_map<std::string, File> pcsx2_files_;
    std::shared_ptr<const Image> load(const File& file) const;
    // Decoded pictures, most recently used first, up to kCacheBytes (one always stays).
    static constexpr u64 kCacheBytes = 128ull << 20;
    struct Cached {
        std::shared_ptr<const Image> image;
        std::list<const File*>::iterator use;
    };
    mutable std::mutex mutex_;
    mutable std::unordered_map<const File*, Cached> cache_;
    mutable std::list<const File*> uses_;
    mutable u64 cache_bytes_ = 0;
    mutable std::unordered_set<const File*> broken_; // files that did not load (warned once)
};

// The PNGs under `dir` (up to 16 folders deep) whose names end in a key, each folder in name order.
std::vector<std::pair<u64, std::string>> pictures_in(const std::string& dir);

// The pack the decoders replace textures from. None by default: tools and tests see the disc's
// own textures unless they set one. A pack that is replaced forgets its pictures: what was loaded
// under it may hold it for a long time (a menu's layouts).
void set_pack(std::shared_ptr<const Pack> pack);
std::shared_ptr<const Pack> current_pack();

// work(k) for every k < n, each putting one of the pack's pictures in place, on this thread and as many helpers as are
// free. Every caller shares them: three fewer than the device has processors and at most four, none with less than 5 GB of
// memory. A helper takes a picture only while all those in hand stay within a share of the device's memory. What fails
// beside helpers, or has no room, is done again by this thread alone, and only then does an error count: `work` must
// leave everything as it was when it throws.
void for_each_picture(size_t n, const std::function<void(size_t)>& work);
// The most for_each_picture had in hand at once since the last call, in bytes; the memory the pictures share; the
// helpers that are free.
struct PicturesInHand {
    u64 most = 0, limit = 0;
    unsigned helpers = 0;
};
PicturesInHand pictures_in_hand();

// The replacement for a texture decoded in full (see above), or null.
std::shared_ptr<const Image> replacement(u32 width, u32 height, const u32* rgba);
// The replacement for texture `index` of Tex1 set `tex1` (data from its header on), cut to the
// part `region` of the texture that the caller decoded (in the texture's texels), or nullopt.
// While a pack is set this decodes the set in full once to find the keys.
std::optional<Image> replacement(ByteSpan tex1, size_t index, const Tex1::Region& region,
                                 std::shared_ptr<const Pack> pack = current_pack());
// The same, cut the way Tex1::decode cuts texture `index` (Tex1::region).
std::optional<Image> replacement(ByteSpan tex1, size_t index, std::shared_ptr<const Pack> pack = current_pack());
// Puts that picture in `img` (texture `index` of `tex1` from Tex1::decode); true when it did.
bool replace_decoded(ByteSpan tex1, size_t index, Tex1::Image& img, std::shared_ptr<const Pack> pack = current_pack());
std::optional<Image> crop_picture(const Image& picture, u32 full_width, u32 full_height, const Tex1::Region& region);

// The keys of a Tex1 set's textures (gtm1::decode_texture_set with `paint`).
std::vector<u64> keys_of_set(ByteSpan tex1, int paint = 0);

// A texture of a game file, as the dump and PCSX2 pack imports read them (for_each_texture).
struct FileTexture {
    std::string name; // "<set>-<texture>[-paint<n>]"; a menu page's pictures are sets "img<n>"
    ByteSpan set;     // its Tex1 set
    size_t index = 0; // in the set
    int paint = 0;
    const scene::Texture* texture = nullptr; // its full decode (the key's)
    u64 key = 0;
    // The set's CLUT animations recolour it (course lights, signs): a picture replacing it shows
    // as it is and no longer animates. Saved at the animations' reset state.
    bool animated = false;
};
// Calls `each` for every texture of game file `path` (contents `data`): a menu page's pictures
// (the first texture of each, which the page shows), or every embedded Tex1 set's textures (models,
// courses, fonts...) in every car paint, a paint only where it changes the texture.
void for_each_texture(const std::string& path, ByteSpan data, const std::function<void(const FileTexture&)>& each);

// Saves game files' textures as PNGs named by key, each key once: under the root, a folder per
// game file, "<set>-<texture>[-paint<n>][-anim]-<key>.png" ("-anim": FileTexture::animated in
// any of the key's uses). A menu page's pictures are its sets; in other files every embedded
// Tex1 set counts (models, courses, fonts...), with every car paint.
//
// Helper threads turn pixels into PNG files in memory and do nothing else. The calling thread decides the names and makes
// every folder, file and rename, in the order of the textures, so the result does not depend on the helpers.
class Dump {
public:
    // Helpers for this device: three fewer than it has processors and at most three, none with less than 5 GB of memory.
    // With none each picture is written before the next is read.
    static unsigned device_helpers();
    explicit Dump(std::string root, unsigned helpers = device_helpers()) : root_(std::move(root)), helpers_(helpers) {}
    // Writes the pictures still waiting.
    ~Dump();
    Dump(const Dump&) = delete;
    Dump& operator=(const Dump&) = delete;
    // The textures of game file `path` (contents `data`); returns how many it saved (keys new
    // to this dump). With helpers the last pictures wait in memory: they are written by later calls and finish(). False in
    // `*ok` when a picture, of this file or an earlier one, could not be written.
    size_t add_file(const std::string& path, ByteSpan data, bool* ok = nullptr);
    // Writes the pictures still waiting and <root>/textures.txt: per key, the files and textures that use it. False when
    // that or any picture could not be written.
    bool finish();
    // Pictures saved, those waiting included until one cannot be written.
    size_t saved() const { return saved_; }
    size_t textures() const { return uses_.size(); }

private:
    struct Picture {
        std::string dir, path;
        u64 key = 0;
        bool animated = false;
        u32 width = 0, height = 0;
        std::vector<u32> rgba;
        Bytes png{};
        bool done = false; // a helper is through with it; `png` stays empty when it failed
        u64 bytes() const { return 16 * u64(width) * height + (64 << 10); } // with what encoding it takes, at most
    };
    void add(Picture picture);
    void write_first();
    void write_all();
    void help();

    std::string root_;
    size_t saved_ = 0;
    bool failed_ = false;
    std::unordered_map<u64, std::vector<std::string>> uses_; // key -> "<file>\t<texture>"
    std::vector<u64> order_;                                 // keys in the order first seen
    std::unordered_map<u64, std::string> still_;             // saved without "-anim": its file
    std::string made_dir_;                                   // the last folder made

    unsigned helpers_;
    std::vector<std::thread> threads_;
    std::mutex mutex_; // held to change what follows, and by helpers to read it
    std::condition_variable work_, encoded_;
    std::deque<Picture> waiting_; // in the order they are written
    size_t taken_ = 0;            // of these, from the first: encoded or being encoded
    u64 bytes_ = 0;               // Picture::bytes of all
    bool stop_ = false;
};

// Whether the dump reads a game file: not movies, music or sound streams (no textures, large).
bool dump_reads(const std::string& path);

} // namespace gt3r::texture_pack
