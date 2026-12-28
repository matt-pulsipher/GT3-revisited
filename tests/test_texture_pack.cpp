// Texture packs (formats/texture_pack.h) and binary glTF export (formats/model/gltf_export.h):
// keys and file names, pack folders and mod priority, replacements in full and cut, the dump,
// PCSX2's texture names and pack imports, and export round trips through load_glb. Synthetic data, plus NTSC-U disc checks.

#include "test_framework.h"

#include "base/config.h"
#include "base/file.h"
#include "base/parallel_for.h"
#include "formats/clut_animation.h"
#include "formats/model/car_model.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "formats/model/gtm1.h"
#include "formats/pcsx2_textures.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "formats/tex1_writer.h"
#include "formats/texture_pack.h"
#include "vfs/pcsx2_relister.h"
#include "vfs/vfs.h"

#define XXH_INLINE_ALL
#include "../third_party/xxhash/xxhash.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>
#include <system_error>
#include <thread>

using namespace gt3r;

namespace {

void put32(Bytes& d, size_t o, u32 v) { std::memcpy(&d[o], &v, 4); }
void put16(Bytes& d, size_t o, u16 v) { std::memcpy(&d[o], &v, 2); }
void put64(Bytes& d, size_t o, u64 v) { std::memcpy(&d[o], &v, 8); }

// A Tex1 set: one 4x4 T4 texture (texel index (x + y) & 3), its 16-colour CT32 CLUT and, with
// `animated`, one CLUT animation of entries 1 and 2 (as test_clut_animation.cpp's). `clamp`: the
// texture's CLAMP register.
Bytes synthetic_set(bool animated, u64 clamp = 0) {
    Bytes d(0x200, 0);
    std::memcpy(&d[0], "Tex1", 4);
    put32(d, 0x0C, u32(d.size()));
    put16(d, 0x14, 1), put16(d, 0x16, 2);
    put32(d, 0x18, 0x30), put32(d, 0x1C, 0x60), put32(d, 0x24, animated ? 0x80 : 0);
    const u64 tex0 = 0 | (1ull << 14) | (0x14ull << 20) | (2ull << 26) | (2ull << 30) | (1ull << 34) | (1ull << 37) |
                     (1ull << 61);
    put64(d, 0x30, tex0);
    put64(d, 0x50, clamp);
    put32(d, 0x60, 0xC0), put16(d, 0x64, 0), d[0x66] = 1, d[0x67] = 0x14, put16(d, 0x68, 4), put16(d, 0x6A, 4);
    put32(d, 0x6C, 0x100), put16(d, 0x70, 1), d[0x72] = 1, d[0x73] = 0, put16(d, 0x74, 8), put16(d, 0x76, 2);
    for (u32 y = 0; y < 4; ++y)
        for (u32 x = 0; x < 4; x += 2) d[0xC0 + y * 2 + x / 2] = u8(((x + y) & 3) | (((x + 1 + y) & 3) << 4));
    for (u32 e = 0; e < 16; ++e) put32(d, 0x100 + 4 * e, 0x80000000u | (e * 0x10101u));
    if (animated) {
        put32(d, 0x80, 1), put32(d, 0x84, 0xA0);
        put16(d, 0xA0, 0), put16(d, 0xA2, 0), put16(d, 0xA4, 2), put16(d, 0xA6, 2);
        put32(d, 0xA8, 0x104), put32(d, 0xAC, 0x140);
        const float secs[2] = {0.5f, 1.0f};
        for (u32 f = 0; f < 2; ++f) {
            u32 bits;
            std::memcpy(&bits, &secs[f], 4);
            put32(d, 0x140 + 8 * f, bits), put32(d, 0x144 + 8 * f, 0x160 + 8 * f);
            put32(d, 0x160 + 8 * f, 0x80102030u + f), put32(d, 0x164 + 8 * f, 0x80405060u + f);
        }
    }
    return d;
}

// A picture with one colour per texel: texel (x, y) = x | y << 8 | 0xFF000000.
std::vector<u32> ramp(u32 w, u32 h) {
    std::vector<u32> px(size_t(w) * h);
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) px[size_t(y) * w + x] = x | y << 8 | 0xFF000000u;
    return px;
}

// A Tex1 set of one T4 texture, 2^`log2` texels square, with texels and colours made from `seed`.
Bytes square_set(u32 log2, u32 seed) {
    const u32 side = 1u << log2, clut = 0xC0 + side * side / 2, width = std::max(1u, side / 64);
    Bytes d(clut + 0x40, 0);
    std::memcpy(&d[0], "Tex1", 4);
    put32(d, 0x0C, u32(d.size()));
    put16(d, 0x14, 1), put16(d, 0x16, 2);
    put32(d, 0x18, 0x30), put32(d, 0x1C, 0x60);
    put64(d, 0x30, u64(width) << 14 | 0x14ull << 20 | u64(log2) << 26 | u64(log2) << 30 | 1ull << 34 | 0x1000ull << 37 | 1ull << 61);
    put32(d, 0x60, 0xC0), put16(d, 0x64, 0), d[0x66] = u8(width), d[0x67] = 0x14, put16(d, 0x68, u16(side)), put16(d, 0x6A, u16(side));
    put32(d, 0x6C, clut), put16(d, 0x70, 0x1000), d[0x72] = 1, d[0x73] = 0, put16(d, 0x74, 8), put16(d, 0x76, 2);
    u32 state = seed * 2654435761u + 1;
    for (u32 i = 0xC0; i < d.size(); ++i) state = state * 1664525u + 1013904223u, d[i] = u8(state >> 24);
    return d;
}

// Every file under `root` with its contents.
std::unordered_map<std::string, Bytes> tree(const std::filesystem::path& root) {
    std::unordered_map<std::string, Bytes> out;
    for (const auto& e : std::filesystem::recursive_directory_iterator(root))
        if (e.is_regular_file()) out[e.path().lexically_relative(root).generic_string()] = read_host_file(e.path().string()).value_or(Bytes());
    return out;
}

// Game files whose pictures take very different times to encode, more of them than a dump keeps in memory, with textures that
// come again, and one saved still and then animated while it may still be waiting.
std::vector<std::pair<std::string, Bytes>> dump_files() {
    Bytes still = synthetic_set(false);
    put32(still, 0x104, 0x80102030u), put32(still, 0x108, 0x80405060u); // the animation's colours at its reset
    std::vector<std::pair<std::string, Bytes>> files;
    for (u32 f = 0; f < 12; ++f) {
        Bytes file(16, 0);
        auto add = [&file](const Bytes& set) { file.insert(file.end(), set.begin(), set.end()); };
        for (u32 k = 0; k < 5; ++k) add(square_set(8, f * 16 + k)), add(square_set(3, f * 16 + k));
        if (f) add(square_set(8, f * 16 - 16));
        if (f == 3) add(still);
        if (f == 3 || f == 7) add(synthetic_set(true));
        files.emplace_back("cars/" + std::to_string(f % 11), std::move(file)); // (the last goes into the first one's folder)
    }
    return files;
}

std::string write_png(const std::filesystem::path& path, u32 w, u32 h, const std::vector<u32>& px) {
    std::filesystem::create_directories(path.parent_path());
    CHECK(write_host_file(path.string(), encode_png(w, h, px)));
    return path.string();
}

// Sets a pack for the test's duration.
struct PackScope {
    explicit PackScope(std::shared_ptr<const texture_pack::Pack> p) { texture_pack::set_pack(std::move(p)); }
    ~PackScope() { texture_pack::set_pack(nullptr); }
};

} // namespace

TEST(texture_pack_key_names) {
    using texture_pack::key_in_file_name;
    CHECK(key_in_file_name("0123456789abcdef.png") == 0x0123456789ABCDEFull);
    CHECK(key_in_file_name("tyre-0123456789ABCDEF.PNG") == 0x0123456789ABCDEFull);
    CHECK(key_in_file_name("set0-3-paint2-0123456789abcdef.png") == 0x0123456789ABCDEFull);
    CHECK(key_in_file_name("my tyre_0123456789abcdef.png") == 0x0123456789ABCDEFull);
    CHECK(!key_in_file_name("x0123456789abcdef.png"));    // no separator before the key
    CHECK(!key_in_file_name("0123456789abcdeg.png"));     // not hex
    CHECK(!key_in_file_name("0123456789abcdef.jpg"));
    CHECK(!key_in_file_name("123456789abcdef.png"));      // 15 digits
    CHECK(texture_pack::key_name(0x0123456789ABCDEFull) == "0123456789abcdef");
}

TEST(texture_pack_key_is_stable) {
    // Packs are named by these keys: the hash must never change.
    const std::vector<u32> px = ramp(2, 2);
    CHECK(texture_pack::key_name(texture_pack::key_of(2, 2, px.data())) == "eb379571a0ceb08e");
    CHECK(texture_pack::key_of(2, 2, px.data()) != texture_pack::key_of(1, 4, px.data()));
}

TEST(texture_pack_folders_and_mod_priority) {
    const auto mods = test::temp_dir("tp-mods");
    const std::vector<u32> px = ramp(2, 2);
    const std::string low = write_png(mods / "low" / "textures" / "a" / "x-00000000000000aa.png", 2, 2, px);
    const std::string high = write_png(mods / "high" / "textures" / "00000000000000aa.png", 2, 2, px);
    write_png(mods / "high" / "textures" / "00000000000000bb.png", 2, 2, px);
    write_png(mods / "high" / "textures" / "notes.png", 2, 2, px); // no key: not a replacement
    CHECK(write_host_file((mods / "high" / "mod.ini").string(), ByteSpan(reinterpret_cast<const u8*>("[mod]\npriority = 5\n"), 19)));
    Vfs vfs(nullptr);
    vfs.scan_mods(mods.string(), nullptr);
    std::shared_ptr<const texture_pack::Pack> pack = vfs.textures();
    CHECK(pack && pack->size() == 2);
    CHECK(pack && pack->source_of(0xAA) == "high");
    vfs.set_mod_enabled("high", false);
    pack = vfs.textures();
    CHECK(pack && pack->size() == 1 && pack->source_of(0xAA) == "low");
    vfs.set_mod_enabled("low", false);
    CHECK(!vfs.textures());
    texture_pack::Pack folder;
    CHECK(folder.add_folder((mods / "high" / "textures").string(), "f") == 2);
    std::shared_ptr<const texture_pack::Image> img = folder.find(0xBB);
    CHECK(img && img->width == 2 && img->rgba == px);
    CHECK(!folder.find(0xCC));
}

// What a mod scan lists: files at any depth, through links to folders, a folder named like a picture still a folder.
TEST(texture_pack_folder_listing) {
    namespace fs = std::filesystem;
    const auto root = test::temp_dir("tp-listing");
    const Bytes any(3, 1);
    const auto put = [&](const fs::path& p) {
        fs::create_directories(p.parent_path());
        CHECK(write_host_file(p.string(), any));
    };
    const auto textures = root / "mods" / "m" / "textures", files = root / "mods" / "m" / "files";
    put(textures / "b" / "c" / "x-0000000000000001.png");
    put(textures / "a-0000000000000002.png");
    put(textures / "d-0000000000000003.png" / "e-0000000000000004.png");
    put(textures / "notes.txt");
    put(files / "crs" / "one.bin");
    put(files / "two.bin");
    put(root / "elsewhere" / "f-0000000000000005.png");
    std::vector<std::pair<u64, std::string>> want = {{2, "a-0000000000000002.png"},
                                                     {1, "b/c/x-0000000000000001.png"},
                                                     {4, "d-0000000000000003.png/e-0000000000000004.png"}};
    std::error_code ec; // (Windows makes links only for those allowed to)
    fs::create_directory_symlink(root / "elsewhere", textures / "linked", ec);
    if (!ec) {
        fs::create_symlink(root / "elsewhere" / "f-0000000000000005.png", textures / "link-0000000000000006.png");
        fs::create_directory_symlink(root / "elsewhere", files / "linked");
        fs::create_symlink(root / "nowhere", textures / "gone-0000000000000007.png");
        want.insert(want.end(), {{7, "gone-0000000000000007.png"},
                                 {6, "link-0000000000000006.png"},
                                 {5, "linked/f-0000000000000005.png"}});
    }
    for (auto& [key, path] : want) path = textures.string() + "/" + path;
    CHECK(texture_pack::pictures_in(textures.string()) == want);
    CHECK(texture_pack::pictures_in((root / "nowhere").string()).empty());
    Vfs vfs(nullptr);
    vfs.scan_mods((root / "mods").string(), nullptr);
    std::vector<std::string> listed = {"crs/one.bin", "two.bin"};
    if (!ec) listed.insert(listed.begin() + 1, "linked/f-0000000000000005.png");
    CHECK(vfs.mods().size() == 1 && vfs.mods()[0].files == listed);
    // Each entry as the system describes it when asked.
    for (const auto& dir : {textures, files, root})
        for (const HostName& e : host_dir_names(dir.string())) CHECK(e.dir == host_is_directory((dir / e.name).string()));
}

TEST(texture_pack_replaces_decoded_sets) {
    const Bytes set = synthetic_set(true);
    const std::vector<u64> keys = texture_pack::keys_of_set(set);
    CHECK(keys.size() == 1);
    std::vector<scene::Texture> disc;
    ClutTextures disc_clut;
    gtm1::decode_texture_set(set, disc, "t", 0, &disc_clut);
    CHECK(disc.size() == 1 && disc[0].width == 4 && !disc_clut.empty());
    CHECK(keys[0] == texture_pack::key_of(4, 4, disc[0].rgba.data())); // keys come from what is shown

    const auto dir = test::temp_dir("tp-replace");
    const std::vector<u32> px = ramp(8, 8);
    auto pack = std::make_shared<texture_pack::Pack>();
    pack->add_file(keys[0], write_png(dir / (texture_pack::key_name(keys[0]) + ".png"), 8, 8, px));
    PackScope scope(pack);
    std::vector<scene::Texture> out;
    ClutTextures clut;
    gtm1::decode_texture_set(set, out, "t", 0, &clut);
    CHECK(out.size() == 1 && out[0].width == 8 && out[0].height == 8 && out[0].rgba == px);
    CHECK(clut.empty()); // a replaced texture is not animated
    std::vector<scene::Texture> raw;
    gtm1::decode_texture_set(set, raw, "t", 0, nullptr, false);
    CHECK(raw.size() == 1 && raw[0].width == 4); // the disc's, for keys
}

// Cars (Options::gs_mip_levels): a texture whose TEX1 has MXL 0 is sampled from its full-size image
// only, as the GS samples it; MXL > 0 keeps its mips, and so does a texture pack's picture.
// A set of 8x8 textures, each of a colour of its own, and a pack of pictures for them: found through for_each_picture.
TEST(texture_pack_replaces_a_large_set) {
    tex1::Source source;
    for (u32 i = 0; i < 40; ++i) {
        tex1::Texture t;
        t.psm = u32(Psm::CT32), t.width = 8, t.height = 8, t.tex0 = 1ull << 34;
        t.texels.assign(64, 0x80000000u | (i + 1) * 0x010203u);
        source.textures.push_back(std::move(t));
    }
    const Bytes set = tex1::write_tex1(source);
    const std::vector<u64> keys = texture_pack::keys_of_set(set);
    CHECK(keys.size() == 40);
    std::vector<scene::Texture> plain, packed;
    gtm1::decode_texture_set(set, plain, "t", 0, nullptr, false);

    const auto dir = test::temp_dir("tp-large-set");
    auto pack = std::make_shared<texture_pack::Pack>();
    for (u32 i = 0; i < 40; ++i) {
        const std::string path = (dir / (texture_pack::key_name(keys[i]) + ".png")).string();
        if (i % 5 == 1) continue; // no picture
        if (i % 5 == 2) CHECK(write_host_file(path, Bytes(100, u8(i)))); // not a PNG
        else if (i % 5 != 3) write_png(path, 16 + i, 24, std::vector<u32>((16 + i) * 24, 0xFF000000u | i));
        CHECK(pack->add_file(keys[i], path)); // (i % 5 == 3: its file is missing)
    }
    PackScope scope(pack);
    for (int again = 0; again < 2; ++again) {
        packed.clear();
        gtm1::decode_texture_set(set, packed, "t");
        CHECK(packed.size() == 40);
        for (u32 i = 0; i < packed.size(); ++i) {
            const bool replaced = i % 5 == 0 || i % 5 == 4;
            CHECK(packed[i].name == plain[i].name);
            CHECK(packed[i].width == (replaced ? 16 + i : 8) && packed[i].height == (replaced ? 24u : 8u));
            CHECK(packed[i].rgba == (replaced ? scene::Texels((16 + i) * 24, 0xFF000000u | i) : plain[i].rgba));
            CHECK(packed[i].nearest == (!replaced && plain[i].nearest));
        }
    }
}

// Helpers take a large picture only while there is room for it; the callers go ahead on their own, as without helpers.
TEST(texture_pack_pictures_in_hand_are_bounded) {
    const auto dir = test::temp_dir("tp-in-hand");
    for (const u32 height : {2048u, 4096u}) { // (a helper has room for the first, if any)
        const std::string path = write_png(dir / "large.png", 4096, height, std::vector<u32>(4096 * height, 0xFF102030u));
        texture_pack::Pack pack; // (one file under many keys: a picture each)
        for (u64 k = 0; k < 24; ++k) pack.add_file(k, path);
        texture_pack::pictures_in_hand();
        std::atomic<int> right{0};
        parallel_for(3, 3, [&](size_t caller) { // (cars are built on several threads)
            texture_pack::for_each_picture(8, [&](size_t k) {
                const auto image = pack.find(caller * 8 + k);
                if (image && image->width == 4096 && image->rgba.back() == 0xFF102030u) ++right;
            });
        });
        CHECK(right == 24);
        const texture_pack::PicturesInHand hand = texture_pack::pictures_in_hand();
        const u64 one = 8ull * 4096 * height + (1 << 20);
        CHECK(hand.most <= 3 * one + (height == 2048 ? hand.limit : 0));
        CHECK(texture_pack::pictures_in_hand().most == 0); // (all given back)
    }
}

// Every picture is tried, even when all helpers give up for want of room before the caller has had a turn.
TEST(texture_pack_for_each_picture_leaves_none_out) {
    if (!texture_pack::pictures_in_hand().helpers) return;
    const u8 head[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 16, 0, 0, 0, 16, 0};
    const std::string path = (test::temp_dir("tp-no-room") / "4096x4096.png").string(); // (nothing after its size)
    CHECK(write_host_file(path, Bytes(std::begin(head), std::end(head))));
    texture_pack::Pack pack;
    for (u64 k = 0; k < 24; ++k) pack.add_file(k, path);
    int left_out = 0;
    for (int round = 0; round < 500; ++round) {
        std::vector<std::atomic<int>> tries(24);
        texture_pack::for_each_picture(tries.size(), [&](size_t k) {
            if (tries[k]++) return;
            try {
                pack.find(k);
            } catch (const std::exception&) { // (too short; a helper without room throws something else)
            }
        });
        for (const auto& t : tries) left_out += t == 0;
    }
    CHECK(left_out == 0);
}

// What fails beside helpers is done again by the caller alone; an error there is the caller's.
TEST(texture_pack_for_each_picture_does_failures_again) {
    const unsigned helpers = texture_pack::pictures_in_hand().helpers;
    const std::thread::id caller = std::this_thread::get_id();
    std::vector<std::atomic<int>> tries(20);
    std::atomic<bool> alone{true};
    if (helpers) {
        texture_pack::for_each_picture(tries.size(), [&](size_t k) {
            if (++tries[k] == 1 && k % 3 != 1) throw std::bad_alloc();
            if (tries[k] == 2 && std::this_thread::get_id() != caller) alone = false;
        });
        for (size_t k = 0; k < tries.size(); ++k) CHECK(tries[k] == (k % 3 != 1 ? 2 : 1));
        CHECK(alone);
    }
    std::string error;
    try {
        texture_pack::for_each_picture(20, [&](size_t k) {
            if (k == 7 || k == 12) throw FormatError("picture " + std::to_string(k));
        });
    } catch (const FormatError& e) {
        error = e.what();
    }
    CHECK(error == "picture 7");
    CHECK(texture_pack::pictures_in_hand().helpers == helpers); // (all given back)
    // However many ask at once, the threads at work are the callers and the helpers they share.
    std::atomic<int> now{0}, most{0};
    parallel_for(6, 6, [&](size_t) {
        texture_pack::for_each_picture(30, [&](size_t) {
            const int n = ++now;
            for (int m = most; n > m && !most.compare_exchange_weak(m, n);) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            --now;
        });
    });
    CHECK(most <= 6 + int(helpers) && helpers <= 4);
}

TEST(texture_set_mip_levels_follow_tex1) {
    Bytes set = synthetic_set(false);
    std::vector<scene::Texture> t;
    gtm1::decode_texture_set(set, t, "t", 0, nullptr, false, nullptr, nullptr, true);
    CHECK(t.size() == 1 && t[0].no_mips); // (TEX1 0: MXL 0)
    t.clear();
    gtm1::decode_texture_set(set, t, "t", 0, nullptr, false);
    CHECK(t.size() == 1 && !t[0].no_mips); // courses: unchanged
    put64(set, 0x38, 2ull << 2);           // MXL 2
    t.clear();
    gtm1::decode_texture_set(set, t, "t", 0, nullptr, false, nullptr, nullptr, true);
    CHECK(t.size() == 1 && !t[0].no_mips);

    const Bytes plain = synthetic_set(false);
    const auto dir = test::temp_dir("tp-mips");
    auto pack = std::make_shared<texture_pack::Pack>();
    const u64 key = texture_pack::keys_of_set(plain)[0];
    pack->add_file(key, write_png(dir / (texture_pack::key_name(key) + ".png"), 8, 8, ramp(8, 8)));
    PackScope scope(pack);
    t.clear();
    gtm1::decode_texture_set(plain, t, "t", 0, nullptr, true, nullptr, nullptr, true);
    CHECK(t.size() == 1 && t[0].width == 8 && !t[0].no_mips);
}

TEST(texture_pack_cuts_region_clamped_textures) {
    // REGION_CLAMP u 1..2, v 0..3: Tex1::decode keeps a 2x4 part of the 4x4 texture.
    const u64 clamp = 2 | (0ull << 2) | (1ull << 4) | (2ull << 14);
    const Bytes set = synthetic_set(false, clamp);
    Tex1 t = Tex1::parse(set);
    GsMemory gs;
    t.upload(set, gs);
    Tex1::Image img = t.decode(gs, 0);
    CHECK(img.width == 2 && img.height == 4);
    const std::vector<u64> keys = texture_pack::keys_of_set(set); // the whole texture's key
    const auto dir = test::temp_dir("tp-cut");
    auto pack = std::make_shared<texture_pack::Pack>();
    pack->add_file(keys[0], write_png(dir / "cut-x.png", 8, 8, ramp(8, 8))); // 2x the texture
    PackScope scope(pack);
    CHECK(texture_pack::replace_decoded(set, 0, img));
    CHECK(img.width == 4 && img.height == 8);
    CHECK(img.rgba.size() == 32 && img.rgba[0] == (2u | 0xFF000000u) && img.rgba[31] == (5u | 7u << 8 | 0xFF000000u));
}

TEST(texture_pack_dump_names_by_key) {
    // A container with a still set 16 bytes in, then a set whose CLUT animation recolours its texture.
    Bytes file(16, 0);
    const Bytes still = synthetic_set(false), animated = synthetic_set(true);
    file.insert(file.end(), still.begin(), still.end());
    file.insert(file.end(), animated.begin(), animated.end());
    const auto root = test::temp_dir("tp-dump");
    texture_pack::Dump dump(root.string());
    bool ok = true;
    CHECK(dump.add_file("courses/US/x", file, &ok) == 2 && ok);
    CHECK(dump.add_file("courses/US/y", file, &ok) == 0); // the same textures again: not saved twice
    CHECK(dump.finish());
    const u64 key = texture_pack::keys_of_set(still)[0], anim_key = texture_pack::keys_of_set(animated)[0];
    CHECK(key != anim_key);
    for (const auto& [name, k] : {std::pair{std::string("set0-0-"), key}, std::pair{std::string("set1-0-anim-"), anim_key}}) {
        std::optional<Bytes> data = read_host_file((root / "courses/US/x" / (name + texture_pack::key_name(k) + ".png")).string());
        CHECK(data.has_value());
        if (data) {
            PngImage img = decode_png(*data);
            CHECK(texture_pack::key_of(img.width, img.height, img.rgba.data()) == k);
        }
    }
    std::optional<Bytes> index = read_host_file((root / "textures.txt").string());
    CHECK(index.has_value());
    if (index) {
        const std::string text(index->begin(), index->end());
        CHECK(text.find(texture_pack::key_name(key) + "\tcourses/US/x\tset0-0\n") != std::string::npos);
        CHECK(text.find(texture_pack::key_name(key) + "\tcourses/US/y\tset0-0\n") != std::string::npos);
        CHECK(text.find(texture_pack::key_name(anim_key) + "\tcourses/US/x\tset1-0-anim\n") != std::string::npos);
    }
    // for_each_texture says which textures animate; the names it gives (PCSX2 pack imports) stay plain.
    std::vector<std::pair<std::string, bool>> seen;
    texture_pack::for_each_texture("courses/US/x", file, [&](const texture_pack::FileTexture& ft) { seen.emplace_back(ft.name, ft.animated); });
    CHECK(seen.size() == 2);
    if (seen.size() == 2) {
        CHECK(seen[0].first == "set0-0" && !seen[0].second);
        CHECK(seen[1].first == "set1-0" && seen[1].second);
    }
    // The same pixels still in one file and animated in a later one: the saved file is marked.
    Bytes look_alike = synthetic_set(false);
    put32(look_alike, 0x104, 0x80102030u), put32(look_alike, 0x108, 0x80405060u); // frame 0's colours
    CHECK(texture_pack::keys_of_set(look_alike)[0] == anim_key);
    const auto root2 = test::temp_dir("tp-dump-mixed");
    texture_pack::Dump mixed(root2.string());
    CHECK(mixed.add_file("courses/US/still", look_alike, &ok) == 1 && ok);
    CHECK(mixed.add_file("courses/US/lit", animated, &ok) == 0 && ok);
    CHECK(mixed.finish());
    const std::string base = "set0-0", tail = "-" + texture_pack::key_name(anim_key) + ".png";
    CHECK(!read_host_file((root2 / "courses/US/still" / (base + tail)).string()).has_value());
    CHECK(read_host_file((root2 / "courses/US/still" / (base + "-anim" + tail)).string()).has_value());
    CHECK(texture_pack::dump_reads("cars/day/am0006"));
    CHECK(!texture_pack::dump_reads("stream/akasaka_full.pss"));
    CHECK(!texture_pack::dump_reads("bgm/demo_a01.ads"));
}

TEST(texture_pack_dump_is_the_same_with_helpers) {
    const std::vector<std::pair<std::string, Bytes>> files = dump_files();
    const u64 anim_key = texture_pack::keys_of_set(synthetic_set(true))[0], blocked = texture_pack::keys_of_set(square_set(8, 33))[0];
    // Whole; with a picture that cannot be written; with the still picture that cannot be; stopped before the end.
    for (int run = 0; run < 4; ++run) {
        std::unordered_map<std::string, Bytes> expected;
        size_t saved = 0;
        for (unsigned helpers : {0u, 1u, 3u}) {
            const auto root = test::temp_dir("tp-dump-helpers");
            if (run == 1) std::filesystem::create_directories(root / "cars/2" / ("set2-0-" + texture_pack::key_name(blocked) + ".png"));
            if (run == 2) std::filesystem::create_directories(root / "cars/3" / ("set11-0-" + texture_pack::key_name(anim_key) + ".png"));
            bool ok = true;
            size_t total = 0;
            {
                texture_pack::Dump dump(root.string(), helpers);
                for (size_t f = 0; f < (run == 3 ? 5 : files.size()); ++f) total += dump.add_file(files[f].first, files[f].second, &ok);
                if (run != 3) ok = dump.finish() && ok, total = dump.saved();
            }
            const std::unordered_map<std::string, Bytes> got = tree(root);
            CHECK(ok == (run == 0 || run == 3));
            CHECK(got.count("textures.txt") == (run != 3));
            CHECK(got.size() == total + (run != 3));
            CHECK(got.count("cars/3/set11-0-anim-" + texture_pack::key_name(anim_key) + ".png") == (run != 2));
            if (!helpers) expected = got, saved = total;
            CHECK(got == expected && total == saved);
        }
        CHECK(saved == (run == 0 ? 121u : run == 3 ? 51u : 120u));
    }
}

TEST(texture_pack_dump_says_when_nothing_can_be_written) {
    const std::vector<std::pair<std::string, Bytes>> files = dump_files();
    const std::string file = (test::temp_dir("tp-dump-refused") / "a file").string();
    CHECK(write_host_file(file, ByteSpan()));
    for (unsigned helpers : {0u, 3u}) {
        texture_pack::Dump dump(file, helpers); // (its folders would be inside a file)
        bool ok = true;
        for (const auto& [path, data] : files) dump.add_file(path, data, &ok);
        CHECK(!ok); // (known before the end)
        CHECK(!dump.finish() && dump.saved() == 0);
    }
}

TEST(glb_export_round_trip) {
    scene::Model m;
    m.name = "test";
    scene::Texture tex;
    tex.width = tex.height = 2;
    tex.rgba = ramp(2, 2);
    m.textures.push_back(tex);
    scene::Mesh mesh;
    mesh.name = "body";
    mesh.transform[12] = 0.5f; // x + 0.5
    const float pos[4][3] = {{0, 0, -1}, {1, 0, -1}, {0, 1, -1}, {1, 1, -1}};
    for (const auto& p : pos) {
        scene::Vertex v;
        std::memcpy(v.pos, p, sizeof v.pos);
        v.normal[2] = -1;
        v.uv[0] = p[0], v.uv[1] = p[1];
        mesh.vertices.push_back(v);
    }
    mesh.indices = {0, 1, 2, 2, 1, 3};
    scene::Primitive prim;
    prim.index_count = 6;
    prim.texture = 0;
    mesh.primitives.push_back(prim);
    scene::Primitive env = prim; // a reflection pass: left out
    env.flags = scene::kEnvironmentMap;
    mesh.primitives.push_back(env);
    m.meshes.push_back(mesh);
    scene::Mesh lod1 = mesh;
    lod1.lod = 1;
    m.meshes.push_back(lod1);

    const Bytes glb = export_glb(m);
    CHECK(glb.size() > 20 && std::memcmp(glb.data(), "glTF", 4) == 0);
    const std::string json(glb.begin() + 20, glb.begin() + 20 + rd32(glb, 12));
    CHECK(json.find("\"LOD") == std::string::npos); // one LOD: no LOD nodes
    scene::Model back = load_glb(glb, {}, "back");
    size_t tris = 0;
    for (const scene::Mesh& bm : back.meshes) tris += bm.indices.size() / 3;
    CHECK(tris == 2);
    CHECK(back.textures.size() == 2 && back.textures[1].rgba == tex.rgba); // after load_glb's white
    // load_glb turns the file back into GT3's frame, the node transform applied.
    bool found = false;
    for (const scene::Mesh& bm : back.meshes)
        for (const scene::Vertex& v : bm.vertices) {
            float x = v.pos[0], y = v.pos[1], z = v.pos[2];
            const float* t = bm.transform.data();
            const float wx = t[0] * x + t[4] * y + t[8] * z + t[12], wz = t[2] * x + t[6] * y + t[10] * z + t[14];
            if (std::fabs(wx - 1.5f) < 1e-5f && std::fabs(y - 1) < 1e-5f && std::fabs(wz + 1) < 1e-5f) found = true;
        }
    CHECK(found); // the vertex (1, 1, -1) moved 0.5 along x
    GlbExportOptions all;
    all.lod = -1;
    const Bytes both = export_glb(m, all);
    const std::string json2(both.begin() + 20, both.begin() + 20 + rd32(both, 12));
    CHECK(json2.find("\"LOD 0\"") != std::string::npos && json2.find("\"LOD 1\"") != std::string::npos);
}

// A tyre's picture is in the car's race file and, larger, in its menu file: a picture for either
// one shows on both (issue 457), and each one's own picture comes first.
TEST(texture_pack_disc_tyres) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto read = [&](const std::string& path) -> std::optional<Bytes> {
        const Volume::Entry* e = disc->volume().find(path);
        return e ? std::optional<Bytes>(disc->volume().read(*e)) : std::nullopt;
    };
    // The disc's first car with both files (Gran Turismo Concept's are others than GT3's).
    std::string model;
    for (const std::string& name : disc->volume().list_dir("cars/day/"))
        if (model.empty() && race_tyre(read, name) && menu_tyre(read, name)) model = name;
    const std::optional<Bytes> race = read("cars/day/" + model), menu = read("menu/cars/" + model);
    const std::optional<Bytes> race_gttr = race_tyre(read, model), menu_gttr = menu_tyre(read, model);
    CHECK(race && menu && race_gttr && menu_gttr);
    if (!race || !menu || !race_gttr || !menu_gttr) return;
    const auto key = [](const Bytes& gttr) { return texture_pack::keys_of_set(ByteSpan(gttr).subspan(rd32(gttr, 0x1C))).at(0); };
    const u64 race_key = key(*race_gttr), menu_key = key(*menu_gttr);
    CHECK(race_key != menu_key);

    const auto dir = test::temp_dir("tp-tyres");
    const std::vector<u32> green(32 * 16, 0xFF00FF00u), blue(32 * 16, 0xFFFF0000u);
    const std::string green_png = write_png(dir / "green.png", 32, 16, green), blue_png = write_png(dir / "blue.png", 32, 16, blue);

    // The tyre texture the front left wheel of a LOD draws.
    const auto tyre = [](const scene::Model& m, int lod) {
        for (const scene::Mesh& mesh : m.meshes)
            if (mesh.lod == lod && mesh.name.rfind("wheel_fl_tyre", 0) == 0)
                for (const scene::Primitive& p : mesh.primitives)
                    if (p.texture >= 0) return m.textures.at(size_t(p.texture)).rgba.vec();
        return std::vector<u32>();
    };
    int asked = 0;
    CarModelOptions menu_opt, race_opt, showroom_opt;
    menu_opt.menu_tyres = true;
    menu_opt.other_tyre = [&] { return ++asked, race_tyre(read, model); };
    race_opt.lod = -1;
    showroom_opt = race_opt;
    race_opt.other_tyre = [&] { return ++asked, menu_tyre(read, model); };
    showroom_opt.showroom_car = *menu;
    struct Shown {
        std::vector<u32> menu, race, near, far; // near, far: levels 0 and 1 of the race with showroom wheels
    };
    const auto shown = [&] {
        const scene::Model r = load_car_model(*race, race_opt, model), s = load_car_model(*race, showroom_opt, model);
        return Shown{tyre(load_car_model(*menu, menu_opt, model), 0), tyre(r, 0), tyre(s, 0), tyre(s, 1)};
    };
    const Shown disc_own = shown();
    CHECK(!disc_own.menu.empty() && !disc_own.race.empty() && disc_own.menu == disc_own.near && disc_own.race == disc_own.far);
    CHECK(asked == 0); // no pack: the other file is not read
    {
        auto pack = std::make_shared<texture_pack::Pack>();
        pack->add_file(race_key, green_png);
        PackScope scope(pack);
        const Shown s = shown();
        CHECK(s.menu == green && s.race == green && s.near == green && s.far == green);
    }
    {
        auto pack = std::make_shared<texture_pack::Pack>();
        pack->add_file(menu_key, blue_png);
        PackScope scope(pack);
        const Shown s = shown();
        CHECK(s.menu == blue && s.race == blue && s.near == blue && s.far == blue);
    }
    {
        auto pack = std::make_shared<texture_pack::Pack>();
        pack->add_file(race_key, green_png);
        pack->add_file(menu_key, blue_png);
        PackScope scope(pack);
        asked = 0;
        const Shown s = shown();
        CHECK(s.menu == blue && s.race == green && s.near == blue && s.far == green);
        CHECK(asked == 0); // each has its own
    }
    {
        auto pack = std::make_shared<texture_pack::Pack>();
        pack->add_file(race_key ^ menu_key, green_png); // some other texture's
        PackScope scope(pack);
        const Shown s = shown();
        CHECK(s.menu == disc_own.menu && s.race == disc_own.race && s.near == disc_own.near && s.far == disc_own.far);
    }
}

TEST(texture_pack_disc_car) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const Volume::Entry* e = disc->volume().find("cars/day/am0006");
    CHECK(e);
    if (!e) return;
    const Bytes data = disc->volume().read(*e);
    std::vector<size_t> sets = find_tex1_sets(data);
    CHECK(!sets.empty());
    const std::vector<u64> keys = texture_pack::keys_of_set(ByteSpan(data).subspan(sets[0]));
    CHECK(!keys.empty());
    CarModelOptions opt;
    const scene::Model before = load_car_model(data, opt, "am0006");
    const auto dir = test::temp_dir("tp-car");
    std::vector<u32> px(64 * 64, 0xFF00FF00u);
    auto pack = std::make_shared<texture_pack::Pack>();
    pack->add_file(keys[0], write_png(dir / "green.png", 64, 64, px));
    PackScope scope(pack);
    const scene::Model after = load_car_model(data, opt, "am0006");
    CHECK(after.textures.size() == before.textures.size());
    size_t replaced = 0;
    for (const scene::Texture& t : after.textures) replaced += t.width == 64 && t.rgba == px ? 1 : 0;
    CHECK(replaced >= 1);
    // The car exports and loads back with every exported triangle.
    texture_pack::set_pack(nullptr);
    const Bytes glb = export_glb(before);
    size_t exported = 0;
    for (const scene::Mesh& m : before.meshes)
        if (m.lod == 0)
            for (const scene::Primitive& p : m.primitives)
                if (!(p.flags & (scene::kEnvironmentMap | scene::kAlphaOnly | scene::kDepthOnly | scene::kMultiplyDest)) &&
                    p.env_kind == 0)
                    exported += p.index_count / 3;
    GlbOptions go;
    go.reflections = false;
    const scene::Model back = load_glb(glb, go, "back");
    size_t tris = 0;
    for (const scene::Mesh& m : back.meshes) tris += m.indices.size() / 3;
    CHECK(exported > 0 && tris == exported);
}

TEST(texture_pack_pcsx2_pack_import) {
    // The game file: a container with a REGION_CLAMP set (u 1..2): PCSX2 dumps a 2x4 part.
    const u64 clamp = 2 | (1ull << 4) | (2ull << 14);
    const Bytes set = synthetic_set(false, clamp);
    Bytes file(16, 0);
    file.insert(file.end(), set.begin(), set.end());
    texture_pack::Pcsx2Index index;
    index.add_file("menu/x", file);
    std::vector<scene::Texture> full;
    gtm1::decode_texture_set(set, full, "", 0, nullptr, false);
    const u64 key = texture_pack::key_of(4, 4, full[0].rgba.data());
    // PCSX2's dump: the part, its alpha as the console keeps it (0x80 = opaque).
    std::vector<u32> part;
    for (u32 y = 0; y < 4; ++y)
        for (u32 x = 1; x < 3; ++x) part.push_back((full[0].rgba[y * 4 + x] & 0x00FFFFFFu) | 0x80000000u);
    std::optional<texture_pack::Pcsx2Index::Match> m = index.find(2, 4, part);
    CHECK(m && m->key == key && m->part.x == 1 && m->part.width == 2);
    CHECK(!index.find(2, 4, ramp(2, 4)));

    const auto pack = test::temp_dir("tp-pcsx2");
    const std::string name = "0123456789abcdef-fedcba9876543210-r2x4-00001234.png";
    write_png(pack / "dumps" / name, 2, 4, part);
    std::vector<u32> hd(4 * 8, 0x80112233u); // the artist's picture: 2x, half alpha as PCSX2 reads it
    write_png(pack / "replacements" / "cars" / name, 4, 8, hd);
    write_png(pack / "replacements" / "other-0000000000000001.png", 2, 2, ramp(2, 2)); // no dump
    const auto out = pack / "out";
    auto read = [&](const std::string& p) { return p == "menu/x" ? std::optional<Bytes>(file) : std::nullopt; };
    texture_pack::Pcsx2Import r = texture_pack::import_pcsx2_pack(pack.string(), index, out.string(), read);
    CHECK(r.pictures == 2 && r.converted == 1 && r.no_dump.size() == 1 && r.unmatched.empty() && r.failed.empty());
    const std::string stem = name.substr(0, name.size() - 4);
    const std::string written = (out / (stem + "-" + texture_pack::key_name(key) + ".png")).string();
    std::optional<Bytes> data = read_host_file(written);
    CHECK(data.has_value());
    if (data) {
        // The whole texture at the picture's scale (8x8), the picture at u 2..5, the rest the game's own.
        PngImage img = decode_png(*data);
        CHECK(img.width == 8 && img.height == 8);
        CHECK(img.rgba.size() == 64 && img.rgba[2] == 0xFF112233u && img.rgba[5] == 0xFF112233u);
        CHECK(img.rgba.size() == 64 && img.rgba[0] == full[0].rgba[0] && img.rgba[7] == full[0].rgba[3]);
        CHECK(texture_pack::key_in_file_name(written.substr(written.find_last_of('/') + 1)) == key);
    }
}

TEST(texture_pack_pcsx2_pack_import_parts) {
    // A game whose files have parts names them itself: the index and the whole textures by that name.
    const u64 clamp = 2 | (1ull << 4) | (2ull << 14);
    const Bytes set = synthetic_set(false, clamp);
    Bytes file(16, 0);
    file.insert(file.end(), set.begin(), set.end());
    const std::string part_name = "car/x/paint01";
    texture_pack::Pcsx2Index index;
    texture_pack::for_each_texture(part_name, file, [&](const texture_pack::FileTexture& ft) { index.add_texture(part_name, ft); });
    std::vector<scene::Texture> full;
    gtm1::decode_texture_set(set, full, "", 0, nullptr, false);
    const u64 key = texture_pack::key_of(4, 4, full[0].rgba.data());
    std::vector<u32> part;
    for (u32 y = 0; y < 4; ++y)
        for (u32 x = 1; x < 3; ++x) part.push_back((full[0].rgba[y * 4 + x] & 0x00FFFFFFu) | 0x80000000u);
    std::optional<texture_pack::Pcsx2Index::Match> m = index.find(2, 4, part);
    CHECK(m && m->key == key && m->path == part_name && m->part.x == 1);

    const auto pack = test::temp_dir("tp-pcsx2-parts");
    const std::string name = "0123456789abcdef-fedcba9876543210-r2x4-00001234.png";
    write_png(pack / "dumps" / name, 2, 4, part);
    write_png(pack / "replacements" / name, 4, 8, std::vector<u32>(4 * 8, 0x80112233u));
    const auto out = pack / "out";
    std::vector<std::string> asked;
    texture_pack::Pcsx2Import r = texture_pack::import_pcsx2_pack(
        pack.string(), index, out.string(), [&](const std::string& p, const std::function<void(const texture_pack::FileTexture&)>& each) {
            asked.push_back(p);
            if (p == part_name) texture_pack::for_each_texture(p, file, each);
        });
    CHECK(r.converted == 1 && r.failed.empty() && asked.size() == 1 && asked[0] == part_name);
    const std::optional<Bytes> data = read_host_file((out / (name.substr(0, name.size() - 4) + "-" + texture_pack::key_name(key) + ".png")).string());
    CHECK(data.has_value());
    if (data) {
        PngImage img = decode_png(*data);
        CHECK(img.width == 8 && img.height == 8 && img.rgba[2] == 0xFF112233u && img.rgba[0] == full[0].rgba[0]);
    }
}

namespace {

std::string xxh_hex(const void* data, size_t size) {
    char b[24];
    std::snprintf(b, sizeof b, "%" PRIx64, u64(XXH3_64bits(data, size)));
    return b;
}

// synthetic_set's palette as the CLUT holds it: entry e = 0x80000000 | e * 0x10101.
std::string synthetic_palette_hash() {
    u32 pal[16];
    for (u32 e = 0; e < 16; ++e) pal[e] = 0x80000000u | (e * 0x10101u);
    return xxh_hex(pal, sizeof pal);
}

} // namespace

TEST(texture_pack_pcsx2_names) {
    // The 4x4 T4 texture is smaller than a T4 block (32x16): its texels, one byte each, row by row.
    {
        const Bytes data = synthetic_set(false);
        const Tex1 set = Tex1::parse(data);
        GsMemory gs;
        set.upload(data, gs);
        u8 texels[16];
        for (u32 y = 0; y < 4; ++y)
            for (u32 x = 0; x < 4; ++x) texels[y * 4 + x] = u8((x + y) & 3);
        const texture_pack::Pcsx2Name n = texture_pack::pcsx2_name(set, gs, 0);
        // T4 (0x14), TW 2, TH 2.
        CHECK(n.name == xxh_hex(texels, 16) + "-" + synthetic_palette_hash() + "-00000894");
        CHECK(n.part.x == 0 && n.part.width == 4 && n.part.height == 4);
    }
    // A REGION_CLAMP that cuts the width (u 1..2): the region's texels, and its size in the name.
    {
        const Bytes data = synthetic_set(false, 2 | (1ull << 4) | (2ull << 14));
        const Tex1 set = Tex1::parse(data);
        GsMemory gs;
        set.upload(data, gs);
        u8 texels[8];
        for (u32 y = 0; y < 4; ++y)
            for (u32 x = 1; x < 3; ++x) texels[y * 2 + x - 1] = u8((x + y) & 3);
        const texture_pack::Pcsx2Name n = texture_pack::pcsx2_name(set, gs, 0);
        CHECK(n.name == xxh_hex(texels, 8) + "-" + synthetic_palette_hash() + "-r2x0-00000894");
        CHECK(n.part.x == 1 && n.part.width == 2 && n.part.height == 4);
    }
    // A region over the whole texture is no region.
    {
        const Bytes data = synthetic_set(false, 2 | (2ull << 2) | (3ull << 14) | (3ull << 34));
        const Tex1 set = Tex1::parse(data);
        GsMemory gs;
        set.upload(data, gs);
        const std::string name = texture_pack::pcsx2_name(set, gs, 0).name;
        CHECK(name.find("-r") == std::string::npos && name.size() > 9 && name.compare(name.size() - 9, 9, "-00000894") == 0);
    }
    // A 16x16 CT32 texture fills four 8x8 blocks: the blocks a row at a time, as memory holds them.
    {
        Bytes d(0x500, 0);
        std::memcpy(&d[0], "Tex1", 4);
        put32(d, 0x0C, u32(d.size()));
        put16(d, 0x14, 1), put16(d, 0x16, 1);
        put32(d, 0x18, 0x30), put32(d, 0x1C, 0x60);
        put64(d, 0x30, 0 | (1ull << 14) | (0ull << 20) | (4ull << 26) | (4ull << 30) | (1ull << 34));
        put32(d, 0x60, 0x100), put16(d, 0x64, 0), d[0x66] = 1, d[0x67] = 0x00, put16(d, 0x68, 16), put16(d, 0x6A, 16);
        for (u32 i = 0; i < 256; ++i) put32(d, 0x100 + 4 * i, 0x80000000u | i * 0x010203u);
        const Tex1 set = Tex1::parse(d);
        GsMemory gs;
        set.upload(d, gs);
        // The page's blocks: (0,0) 0, (8,0) 1, (0,8) 2, (8,8) 3.
        CHECK(GsMemory::block_of(0, 1, 0x00, 8, 0) == 1 && GsMemory::block_of(0, 1, 0x00, 0, 8) == 2 && GsMemory::block_of(0, 1, 0x00, 8, 8) == 3);
        CHECK(GsMemory::block_of(0, 2, 0x14, 32, 0) == 2 && GsMemory::block_of(0, 2, 0x14, 0, 16) == 1);
        Bytes blocks;
        for (u32 b : {0u, 1u, 2u, 3u}) blocks.insert(blocks.end(), gs.block(b), gs.block(b) + 256);
        CHECK(std::memcmp(gs.block(0), &d[0x100], 4) == 0); // texel (0, 0) leads block 0
        CHECK(gs.block(100)[0] == 0 && gs.block(100)[255] == 0); // a block never written reads as zeros
        // CT32 (0), TW 4, TH 4; no palette.
        CHECK(texture_pack::pcsx2_name(set, gs, 0).name == xxh_hex(blocks.data(), blocks.size()) + "-00001100");
    }
}

TEST(texture_pack_pcsx2_pack_import_by_name) {
    // A pack with replacements/ only: the picture is recognised by the name PCSX2 gives the texture.
    const u64 clamp = 2 | (1ull << 4) | (2ull << 14); // u 1..2: PCSX2's picture is a 2x4 part
    const Bytes set = synthetic_set(false, clamp);
    Bytes file(16, 0);
    file.insert(file.end(), set.begin(), set.end());
    texture_pack::Pcsx2Index index;
    index.add_file("menu/x", file);
    const Tex1 parsed = Tex1::parse(set);
    GsMemory gs;
    parsed.upload(set, gs);
    const std::string name = texture_pack::pcsx2_name(parsed, gs, 0).name;
    CHECK(index.names() == 1);
    std::vector<scene::Texture> full;
    gtm1::decode_texture_set(set, full, "", 0, nullptr, false);
    const u64 key = texture_pack::key_of(4, 4, full[0].rgba.data());
    std::optional<texture_pack::Pcsx2Index::Match> m = index.find_name(name);
    CHECK(m && m->key == key && m->part.x == 1 && m->part.width == 2 && m->path == "menu/x");
    CHECK(!index.find_name("0123456789abcdef-00000894"));

    const auto pack = test::temp_dir("tp-pcsx2-names");
    write_png(pack / "replacements" / "sub" / (name + ".png"), 4, 8, std::vector<u32>(4 * 8, 0x80112233u));
    write_png(pack / "replacements" / "0123456789abcdef-00000894.png", 2, 2, ramp(2, 2)); // no such texture, no dump
    const auto out = pack / "out";
    auto read = [&](const std::string& p) { return p == "menu/x" ? std::optional<Bytes>(file) : std::nullopt; };
    texture_pack::Pcsx2Import r = texture_pack::import_pcsx2_pack(pack.string(), index, out.string(), read);
    CHECK(r.pictures == 2 && r.converted == 1 && r.named == 1 && r.no_dump.size() == 1 && r.unmatched.empty() && r.failed.empty());
    const std::optional<Bytes> data = read_host_file((out / (name + "-" + texture_pack::key_name(key) + ".png")).string());
    CHECK(data.has_value());
    if (data) {
        // The whole texture at the picture's scale, the picture at u 2..5 (PCSX2's alpha 0x80 = opaque).
        PngImage img = decode_png(*data);
        CHECK(img.width == 8 && img.height == 8 && img.rgba[2] == 0xFF112233u && img.rgba[0] == full[0].rgba[0]);
    }
    // The region covers half the width. Its imported texture can reach the full side limit.
    write_png(pack / "replacements" / "sub" / (name + ".png"), 4096, 8, ramp(4096, 8));
    const auto wide = texture_pack::import_pcsx2_pack(pack.string(), index, out.string(), read);
    CHECK(wide.converted == 1 && wide.failed.empty());
    texture_pack::Pack imported;
    imported.add_folder(out.string());
    const auto image = imported.find(key);
    CHECK(image && image->width == 8192 && image->height == 8);
}

TEST(texture_pack_pcsx2_direct_legacy_region) {
    const auto canonical = texture_pack::pcsx2_lookup_name(
        "24cb212751442f2f-40bd1faa9755982b-r600000-000059d4.png");
    CHECK(canonical && *canonical == "24cb212751442f2f-40bd1faa9755982b-r96x0-000019d4");
    CHECK(!texture_pack::pcsx2_lookup_name("24cb212751442f2f-000019d4-mip1.png"));

    const u64 clamp = 2 | (1ull << 4) | (2ull << 14); // u 1..2 within a 4x4 texture
    const Bytes set = synthetic_set(false, clamp);
    const Tex1 parsed = Tex1::parse(set);
    GsMemory gs;
    parsed.upload(set, gs);
    const std::string name = texture_pack::pcsx2_name(parsed, gs, 0).name;
    const size_t region = name.find("-r2x0-");
    CHECK(region != std::string::npos);
    if (region == std::string::npos) return;
    std::string legacy = name.substr(0, region) + "-r30001-";
    const u32 format = u32(std::stoul(name.substr(name.rfind('-') + 1), nullptr, 16));
    char suffix[16];
    std::snprintf(suffix, sizeof suffix, "%08x.png", unsigned(format | 0x4000));
    legacy += suffix;

    const auto mods = test::temp_dir("tp-pcsx2-direct");
    write_png(mods / "legacy" / "replacements" / "sub" / legacy, 4, 8, std::vector<u32>(32, 0x80112233u));
    Vfs vfs(nullptr);
    vfs.scan_mods(mods.string(), nullptr);
    const auto pack = vfs.textures();
    CHECK(pack && pack->has_pcsx2());
    std::vector<scene::Texture> original, replaced, disabled;
    gtm1::decode_texture_set(set, original, "", 0, nullptr, false);
    texture_pack::set_pack(pack);
    gtm1::decode_texture_set(set, replaced, "", 0, nullptr, true);
    texture_pack::set_pack(nullptr);
    CHECK(replaced.size() == 1);
    if (replaced.size() == 1) {
        CHECK(replaced[0].width == 8 && replaced[0].height == 8);
        CHECK(replaced[0].rgba[2] == 0xff112233u && replaced[0].rgba[0] == original[0].rgba[0]);
    }
    vfs.set_mod_enabled("legacy", false);
    CHECK(!vfs.textures());
    gtm1::decode_texture_set(set, disabled, "", 0, nullptr, true);
    CHECK(disabled.size() == 1 && disabled[0].width == original[0].width);

    const auto oversized = mods / "oversized.png";
    write_png(oversized, 4100, 8, std::vector<u32>(4100 * 8, 0x80112233u));
    auto ui = std::make_shared<texture_pack::Pack>();
    ui->add_pcsx2_file(name, oversized.string(), "legacy");
    CHECK(!texture_pack::pcsx2_ui_picture(parsed, gs, 0));
    texture_pack::set_pack(ui);
    const auto picture = texture_pack::pcsx2_ui_picture(parsed, gs, 0);
    texture_pack::set_pack(nullptr);
    CHECK(picture && picture->width == 4096 && picture->height == 7);
    CHECK(picture && picture->layout_width() == 2 && picture->layout_height() == 4);
    CHECK(picture && picture->rgba.front() == 0xff112233u);
}

TEST(texture_pack_panorama_limits) {
    using texture_pack::Pack;
    CHECK(Pack::fits_replacement(8192, 2048));
    CHECK(Pack::fits_replacement(2048, 8192));
    CHECK(Pack::fits_replacement(4096, 4096));
    CHECK(!Pack::fits_replacement(8192, 2049));
    CHECK(!Pack::fits_replacement(1, 8193));

    const auto dir = test::temp_dir("tp-panorama");
    Pack native;
    native.add_file(1, write_png(dir / "wide.png", 8192, 8, ramp(8192, 8)));
    const auto wide = native.find(1);
    CHECK(wide && wide->width == 8192 && wide->height == 8);

    // A small pixel limit exercises the PNG decoder without allocating a full-size image.
    const Bytes png = encode_png(8, 4, ramp(8, 4));
    CHECK(decode_png(png, 8, 32).width == 8);
    bool refused = false;
    try {
        decode_png(png, 8, 31);
    } catch (const FormatError&) {
        refused = true;
    }
    CHECK(refused);

    // A 1x1 region of a 4x4 texture. The PNG fits, but its 4100x4096 canvas exceeds the pixel budget.
    const Bytes bytes = synthetic_set(false, 2 | (2ull << 2));
    const Tex1 set = Tex1::parse(bytes);
    GsMemory gs;
    set.upload(bytes, gs);
    const auto name = texture_pack::pcsx2_name(set, gs, 0);
    CHECK(name.part.width == 1 && name.part.height == 1);
    Pack pack;
    pack.add_pcsx2_file(name.name, write_png(dir / "part.png", 1025, 1024, ramp(1025, 1024)), "test");
    CHECK(pack.find_pcsx2(name.name));
    const auto base = gs.decode_rgba(set.textures[0].tex0, 4, 4);
    CHECK(!texture_pack::replacement_for_set(pack, set, 0, &gs, base.data(), 0));
}

TEST(texture_pack_pcsx2_registration_and_priority) {
    const auto root = test::temp_dir("tp-pcsx2-priority");
    const auto mods = root / "mods";
    const auto external = root / "external" / "textures" / "SCUS-97328";
    const Bytes bytes = synthetic_set(false);
    const Tex1 set = Tex1::parse(bytes);
    GsMemory gs;
    set.upload(bytes, gs);
    const std::string name = texture_pack::pcsx2_name(set, gs, 0).name;
    write_png(external / "replacements" / (name + ".png"), 8, 8, std::vector<u32>(64, 0x80112233u));

    std::string error;
    const std::string id = texture_pack::register_pcsx2_pack(mods.string(), (root / "external").string(), "SCUS-97328", error);
    CHECK(!id.empty() && error.empty());
    if (id.empty()) return;
    CHECK(texture_pack::register_pcsx2_pack(mods.string(), (root / "external").string(), "SCUS-97328", error) == id);
    CHECK(!host_is_directory((mods / id / "replacements").string()));

    const auto base = set.decode(gs, 0);
    const u64 key = texture_pack::key_of(base.width, base.height, base.rgba.data());
    write_png(mods / "native" / "textures" / (texture_pack::key_name(key) + ".png"), 8, 8,
              std::vector<u32>(64, 0xff556677u));
    Vfs vfs(nullptr);
    auto check = [&](u32 expected, u32 width = 8) {
        vfs.scan_mods(mods.string(), nullptr);
        texture_pack::set_pack(vfs.textures());
        auto image = base;
        CHECK(texture_pack::replace_decoded(bytes, 0, image));
        CHECK(image.width == width && image.rgba.front() == expected);
        std::vector<scene::Texture> model;
        gtm1::decode_texture_set(bytes, model, "", 0, nullptr, true);
        CHECK(model.size() == 1 && model[0].width == width && model[0].rgba[0] == expected);
        texture_pack::set_pack(nullptr);
    };
    check(0xff112233u); // IDs break equal mod priorities, so pcsx2_external wins.
    const std::string order = "[mod]\npriority = 1\n";
    CHECK(write_host_file((mods / "native" / "mod.ini").string(),
                          ByteSpan(reinterpret_cast<const u8*>(order.data()), order.size())));
    check(0xff556677u);

    // A panorama at the limit wins. Oversized pictures fall back to the native one below it.
    const std::string lower = "[mod]\npriority = -1\n";
    CHECK(write_host_file((mods / "native" / "mod.ini").string(),
                          ByteSpan(reinterpret_cast<const u8*>(lower.data()), lower.size())));
    write_png(external / "replacements" / (name + ".png"), 8192, 8, std::vector<u32>(8192 * 8, 0x80112233u));
    check(0xff112233u, 8192);
    write_png(external / "replacements" / (name + ".png"), 8193, 8, std::vector<u32>(8193 * 8, 0x80112233u));
    check(0xff556677u);

    // A pack keeps its picture count while it is off.
    vfs.scan_mods(mods.string(), nullptr);
    vfs.set_mod_enabled(id, false);
    const auto off = std::find_if(vfs.mods().begin(), vfs.mods().end(), [&](const ModInfo& m) { return m.id == id; });
    CHECK(off != vfs.mods().end() && off->texture_count() == 1);
}

TEST(texture_pack_pcsx2_saved_listing) {
    const auto root = test::temp_dir("tp-pcsx2-listing");
    const auto mods = root / "mods";
    const auto replacements = root / "external" / "textures" / "SCUS-97328" / "replacements";
    const std::vector<u32> pixels(64, 0x80112233u);
    write_png(replacements / "1a2b-00000014.png", 8, 8, pixels);
    write_png(mods / "own" / "replacements" / "3c4d-00000014.png", 8, 8, pixels);
    std::string error;
    const std::string id = texture_pack::register_pcsx2_pack(mods.string(), (root / "external").string(), "SCUS-97328", error);
    CHECK(!id.empty());
    if (id.empty()) return;
    const std::string mod_root = (mods / id).string(), folder = (root / "external").string() + "/textures/SCUS-97328/replacements";
    auto mod = [&](const Vfs& v, const std::string& which) -> const ModInfo* {
        for (const ModInfo& m : v.mods())
            if (m.id == which) return &m;
        return nullptr;
    };

    // The first scan lists the pack and keeps the list; a mod's own replacements folder keeps none.
    Vfs vfs(nullptr);
    vfs.scan_mods(mods.string(), nullptr);
    const ModInfo* m = mod(vfs, id);
    CHECK(m && m->pcsx2_folder == folder && m->pcsx2_pictures.size() == 1 && !m->pcsx2_from_listing);
    const auto kept = texture_pack::read_pcsx2_listing(mod_root, folder);
    CHECK(kept && m && *kept == m->pcsx2_pictures);
    CHECK(!texture_pack::read_pcsx2_listing(mod_root, folder + "/other"));
    CHECK(!host_path_exists((mods / "own" / texture_pack::kPcsx2ListingFile).string()));
    CHECK(mod(vfs, "own") && mod(vfs, "own")->pcsx2_pictures.size() == 1 && !mod(vfs, "own")->pcsx2_from_listing);

    // A picture added: the next scan uses the list; the pack listed again brings it in and keeps the new list.
    write_png(replacements / "sub" / "5e6f-00000014.png", 8, 8, pixels);
    vfs.scan_mods(mods.string(), nullptr);
    m = mod(vfs, id);
    CHECK(m && m->pcsx2_pictures.size() == 1 && m->pcsx2_from_listing);
    Pcsx2Relister relister;
    relister.start(vfs);
    relister.wait();
    CHECK(relister.finish(vfs));
    m = mod(vfs, id);
    CHECK(m && m->pcsx2_pictures.size() == 2 && !m->pcsx2_from_listing);
    CHECK(m && m->pcsx2_pictures.back().second == folder + "/sub/5e6f-00000014.png");
    CHECK(vfs.textures() && vfs.textures()->size() == 3);
    const auto again = texture_pack::read_pcsx2_listing(mod_root, folder);
    CHECK(again && again->size() == 2);
    CHECK(!relister.finish(vfs) && !relister.running());

    // Unchanged: nothing to hand over.
    vfs.scan_mods(mods.string(), nullptr);
    relister.start(vfs);
    relister.wait();
    CHECK(!relister.finish(vfs));
    CHECK(mod(vfs, id) && !mod(vfs, id)->pcsx2_from_listing);

    // A list cut short is not used: the pack is listed in full.
    const std::string cut = "gt3r-pcsx2-pictures 1\n" + folder + "\n1a2b-00000014\t1a2b-00000014.png\n";
    CHECK(write_host_file(mod_root + "/" + texture_pack::kPcsx2ListingFile, ByteSpan(reinterpret_cast<const u8*>(cut.data()), cut.size())));
    CHECK(!texture_pack::read_pcsx2_listing(mod_root, folder));
    vfs.scan_mods(mods.string(), nullptr);
    m = mod(vfs, id);
    CHECK(m && m->pcsx2_pictures.size() == 2 && !m->pcsx2_from_listing);
    CHECK(texture_pack::read_pcsx2_listing(mod_root, folder));
}

TEST(texture_pack_mod_off_listed_when_turned_on) {
    const auto root = test::temp_dir("tp-off-mods");
    const auto mods = root / "mods";
    const std::vector<u32> pixels(64, 0x80112233u);
    write_png(mods / "own" / "textures" / "00000000000000aa.png", 8, 8, pixels);
    write_png(mods / "own" / "replacements" / "3c4d-00000014.png", 8, 8, pixels);
    write_png(root / "external" / "textures" / "SCUS-97328" / "replacements" / "1a2b-00000014.png", 8, 8, pixels);
    std::string error;
    const std::string id = texture_pack::register_pcsx2_pack(mods.string(), (root / "external").string(), "SCUS-97328", error);
    CHECK(!id.empty());
    if (id.empty()) return;
    auto mod = [&](const Vfs& v, const std::string& which) -> const ModInfo* {
        for (const ModInfo& m : v.mods())
            if (m.id == which) return &m;
        return nullptr;
    };
    IniDocument config;
    config.set("mods", "own", "off");
    config.set("mods", id, "off");

    // Off at the start: neither is listed, and the registered pack keeps no listing yet.
    Vfs vfs(nullptr);
    vfs.scan_mods(mods.string(), &config);
    CHECK(!vfs.textures());
    CHECK(mod(vfs, "own") && !mod(vfs, "own")->textures_listed && mod(vfs, "own")->texture_count() == 0);
    CHECK(mod(vfs, id) && !mod(vfs, id)->textures_listed && !mod(vfs, id)->pcsx2_from_listing);
    CHECK(!host_path_exists((mods / id / texture_pack::kPcsx2ListingFile).string()));

    // Turned on: its textures are in the pack at once.
    vfs.set_mod_enabled("own", true);
    CHECK(mod(vfs, "own") && mod(vfs, "own")->textures_listed && mod(vfs, "own")->texture_count() == 2);
    CHECK(vfs.textures() && vfs.textures()->size() == 2 && vfs.textures()->has_pcsx2());
    vfs.set_mod_enabled(id, true);
    CHECK(mod(vfs, id) && mod(vfs, id)->texture_count() == 1 && !mod(vfs, id)->pcsx2_from_listing);
    CHECK(texture_pack::read_pcsx2_listing((mods / id).string(), mod(vfs, id)->pcsx2_folder));

    // Off again, then on after a new start: from the listing it keeps, listed again in the background.
    config.set("mods", id, "off");
    vfs.scan_mods(mods.string(), &config);
    CHECK(mod(vfs, id) && !mod(vfs, id)->textures_listed);
    Pcsx2Relister relister;
    relister.start(vfs);
    CHECK(!relister.running()); // (nothing to list while it is off)
    vfs.set_mod_enabled(id, true);
    CHECK(mod(vfs, id) && mod(vfs, id)->texture_count() == 1 && mod(vfs, id)->pcsx2_from_listing);
    relister.start(vfs);
    relister.wait();
    CHECK(!relister.finish(vfs)); // (unchanged)
    CHECK(mod(vfs, id) && !mod(vfs, id)->pcsx2_from_listing);

    // The mods page counts the ones that are off.
    config.set("mods", "own", "off");
    vfs.scan_mods(mods.string(), &config);
    CHECK(mod(vfs, "own") && mod(vfs, "own")->texture_count() == 0);
    vfs.list_textures();
    CHECK(mod(vfs, "own") && mod(vfs, "own")->texture_count() == 2 && mod(vfs, "own")->textures_listed);
    CHECK(mod(vfs, id) && mod(vfs, id)->texture_count() == 1);
}
