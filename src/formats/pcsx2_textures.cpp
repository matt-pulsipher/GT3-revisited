#include "formats/pcsx2_textures.h"

#include "base/file.h"
#include "base/config.h"
#include "platform/document_tree.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"

#include <SDL3/SDL.h>

#define XXH_INLINE_ALL
#include "../../third_party/xxhash/xxhash.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

namespace gt3r::texture_pack {

namespace {

std::vector<u32> cut(const scene::Texture& t, const Tex1::Region& r) {
    std::vector<u32> out(size_t(r.width) * r.height);
    for (u32 y = 0; y < r.height; ++y)
        std::memcpy(&out[size_t(y) * r.width], &t.rgba[size_t(r.y + y) * t.width + r.x], size_t(r.width) * 4);
    return out;
}

// Files under `dir` (any depth), by name.
void files_in(const std::string& dir, int depth, std::vector<std::pair<std::string, std::string>>& out) {
    if (depth > 16) return;
    std::vector<std::string> names;
    SDL_EnumerateDirectory(
        dir.c_str(),
        [](void* user, const char*, const char* name) {
            static_cast<std::vector<std::string>*>(user)->push_back(name);
            return SDL_ENUM_CONTINUE;
        },
        &names);
    std::sort(names.begin(), names.end());
    for (const std::string& name : names) {
        const std::string path = dir + "/" + name;
        if (host_is_directory(path)) files_in(path, depth + 1, out);
        else out.emplace_back(name, path);
    }
}

bool indexed4(u32 psm) { return psm == 0x14 || psm == 0x24 || psm == 0x2C; }
bool indexed(u32 psm) { return psm == 0x13 || psm == 0x1B || indexed4(psm); }

// A block's size in texels (0 for a format with no layout here).
void block_size(u32 psm, u32& w, u32& h) {
    switch (psm) {
    case 0x00: case 0x01: case 0x1B: case 0x24: case 0x2C: w = 8, h = 8; break;
    case 0x02: w = 16, h = 8; break;
    case 0x13: w = 16, h = 16; break;
    case 0x14: w = 32, h = 16; break;
    default: w = h = 0; break;
    }
}

std::string hex64(u64 v) {
    char b[24];
    std::snprintf(b, sizeof b, "%" PRIx64, v);
    return b;
}

// The palette of an indexed texture as the CLUT holds it (CSM1), from CSA on: CT32 / CT24 colors,
// or CT16 ones in the low 16 bits.
std::vector<u32> raw_palette(const Tex0& t, const GsMemory& gs) {
    const u32 n = indexed4(t.psm) ? 16 : 256;
    const u32 cpsm = t.cpsm == 0x02 || t.cpsm == 0x0A ? 0x02 : 0x00;
    std::vector<u32> out(n);
    for (u32 i = 0; i < n; ++i) {
        u32 x, y;
        csm1_position(n == 16 ? (t.csa & 0x0F) * 16 + i : i, x, y);
        out[i] = gs.read_texel(t.cbp, 1, cpsm, x, y);
    }
    return out;
}

// A color as PCSX2 saves it: RGBA8 with the GS alpha (0x80 = opaque).
u32 pcsx2_color(u32 c, u32 psm) {
    if (psm == 0x02 || psm == 0x0A)
        return ((c & 0x1F) << 3) | (((c >> 5) & 0x1F) << 11) | (((c >> 10) & 0x1F) << 19) | ((c & 0x8000) ? 0x80000000u : 0u);
    return psm == 0x01 ? (c & 0x00FFFFFFu) | 0x80000000u : c;
}

// Part `r` of a texture as PCSX2 saves its picture.
std::vector<u32> pcsx2_pixels(const Tex0& t, const GsMemory& gs, const Tex1::Region& r) {
    std::vector<u32> px(size_t(r.width) * r.height);
    gs.read_texels(t.tbp, t.tbw, t.psm, r.x, r.y, r.width, r.height, px.data());
    if (indexed(t.psm)) {
        std::vector<u32> pal = raw_palette(t, gs);
        for (u32& c : pal) c = pcsx2_color(c, t.cpsm);
        for (u32& v : px) v = pal[v % pal.size()];
    } else {
        for (u32& v : px) v = pcsx2_color(v, t.psm);
    }
    return px;
}

bool ends_with_png(std::string_view name) {
    return name.size() > 4 && name[name.size() - 4] == '.' && (name[name.size() - 3] | 0x20) == 'p' &&
           (name[name.size() - 2] | 0x20) == 'n' && (name[name.size() - 1] | 0x20) == 'g';
}

} // namespace

namespace {

Pcsx2Name name_of(const Tex0& t, const Clamp& c, const GsMemory& gs) {
    Pcsx2Name out;
    u32 bw, bh;
    block_size(t.psm, bw, bh);
    if (!bw || t.tw > 10 || t.th > 10 || (indexed(t.psm) && t.csm != 0)) return out;
    const u32 w = t.width(), h = t.height();
    // An axis its REGION_CLAMP cuts.
    const bool cut_u = c.wms == 2 && c.minu <= c.maxu && c.maxu < w && (c.minu > 0 || c.maxu + 1 < w);
    const bool cut_v = c.wmt == 2 && c.minv <= c.maxv && c.maxv < h && (c.minv > 0 || c.maxv + 1 < h);
    out.part = {cut_u ? c.minu : 0, cut_v ? c.minv : 0, cut_u ? c.maxu - c.minu + 1 : w, cut_v ? c.maxv - c.minv + 1 : h};
    const Tex1::Region& r = out.part;

    XXH3_state_t* state = XXH3_createState();
    XXH3_64bits_reset(state);
    if (cut_u || w < bw || h < bh || t.psm == 0x1B || t.psm == 0x24 || t.psm == 0x2C) {
        std::vector<u32> texels(size_t(r.width) * r.height);
        gs.read_texels(t.tbp, t.tbw, t.psm, r.x, r.y, r.width, r.height, texels.data());
        const size_t size = indexed(t.psm) ? 1 : t.psm == 0x02 ? 2 : 4;
        std::vector<u8> bytes(texels.size() * size);
        for (size_t k = 0; k < texels.size(); ++k)
            for (size_t b = 0; b < size; ++b) bytes[k * size + b] = u8(texels[k] >> (8 * b));
        XXH3_64bits_update(state, bytes.data(), bytes.size());
    } else {
        for (u32 by = r.y / bh; by < (r.y + r.height + bh - 1) / bh; ++by)
            for (u32 bx = 0; bx < w / bw; ++bx) XXH3_64bits_update(state, gs.block(GsMemory::block_of(t.tbp, t.tbw, t.psm, bx * bw, by * bh)), 256);
    }
    out.name = hex64(XXH3_64bits_digest(state));
    XXH3_freeState(state);

    if (indexed(t.psm)) {
        const std::vector<u32> pal = raw_palette(t, gs);
        if (t.cpsm == 0x02 || t.cpsm == 0x0A) {
            std::vector<u16> pal16(pal.begin(), pal.end());
            out.name += "-" + hex64(XXH3_64bits(pal16.data(), pal16.size() * 2));
        } else {
            out.name += "-" + hex64(XXH3_64bits(pal.data(), pal.size() * 4));
        }
    }
    char tail[40];
    if (cut_u || cut_v) {
        std::snprintf(tail, sizeof tail, "-r%ux%u", cut_u ? r.width : 0u, cut_v ? r.height : 0u);
        out.name += tail;
    }
    std::snprintf(tail, sizeof tail, "-%08x", t.psm | t.tw << 6 | t.th << 10);
    out.name += tail;
    return out;
}

} // namespace

Pcsx2Name pcsx2_name(const Tex1& set, const GsMemory& gs, size_t i) {
    if (i >= set.textures.size()) return {};
    return name_of(set.textures[i].tex0, set.textures[i].clamp, gs);
}

std::optional<std::string> pcsx2_lookup_name(std::string_view filename) {
    if (!ends_with_png(filename)) return std::nullopt;
    filename.remove_suffix(4);
    const auto number = [](std::string_view field, int radix) -> std::optional<u64> {
        u64 value = 0;
        const auto [last, error] = std::from_chars(field.data(), field.data() + field.size(), value, radix);
        if (error != std::errc{} || last != field.data() + field.size()) return std::nullopt;
        return value;
    };
    const size_t last_dash = filename.rfind('-');
    if (last_dash == std::string_view::npos || filename.size() - last_dash != 9) return std::nullopt;
    const auto format = number(filename.substr(last_dash + 1), 16);
    if (!format) return std::nullopt;
    std::string_view hashes = filename.substr(0, last_dash);
    std::string region;
    if (const size_t at = hashes.find("-r"); at != std::string_view::npos) {
        const std::string_view field = hashes.substr(at + 2);
        hashes = hashes.substr(0, at);
        u64 w, h;
        if (const size_t x = field.find('x'); x != std::string_view::npos) {
            const auto width = number(field.substr(0, x), 10), height = number(field.substr(x + 1), 10);
            if (!width || !height) return std::nullopt;
            w = *width, h = *height;
        } else {
            const auto packed = number(field, 16);
            if (!packed) return std::nullopt;
            const int x0 = int(*packed & 0xffff), x1 = int((*packed >> 16) & 0xffff);
            const int y0 = int((*packed >> 32) & 0xffff), y1 = int(*packed >> 48);
            if (x1 < x0 || y1 < y0) return std::nullopt;
            w = u64(x1 - x0), h = u64(y1 - y0);
        }
        if (w > 1024 || h > 1024) return std::nullopt;
        if (w || h) region = "-r" + std::to_string(w) + "x" + std::to_string(h);
    }
    const size_t dash = hashes.find('-');
    const auto texels = number(hashes.substr(0, dash), 16);
    if (!texels) return std::nullopt;
    std::string key = hex64(*texels);
    if (dash != std::string_view::npos) {
        const auto palette = number(hashes.substr(dash + 1), 16);
        if (!palette) return std::nullopt;
        key += "-" + hex64(*palette);
    }
    char tail[12];
    // Old files carried TCC in bit 14. Keep the other bits distinct.
    std::snprintf(tail, sizeof tail, "-%08x", unsigned(*format & ~0x4000u));
    return key + region + tail;
}

namespace {
void collect_pictures(const std::string& dir, int depth, std::vector<std::pair<std::string, std::string>>& out) {
    if (depth > 16) return;
#if defined(SDL_PLATFORM_ANDROID)
    if (platform::is_document_tree_path(dir)) {
        // The whole folder in one call (a folder at a time costs a provider round trip each).
        for (const auto& entry : platform::document_files(dir, 16 - depth)) {
            const size_t slash = entry.name.find_last_of('/');
            if (auto name = pcsx2_lookup_name(slash == std::string::npos ? entry.name : entry.name.substr(slash + 1)))
                out.emplace_back(std::move(*name), dir + "/" + entry.name);
        }
        return;
    }
#endif
    std::vector<std::string> names;
    SDL_EnumerateDirectory(dir.c_str(), [](void* out, const char*, const char* name) {
        static_cast<std::vector<std::string>*>(out)->emplace_back(name);
        return SDL_ENUM_CONTINUE;
    }, &names);
    std::sort(names.begin(), names.end());
    for (const auto& filename : names) {
        if (ends_with_png(filename)) {
            if (auto name = pcsx2_lookup_name(filename)) out.emplace_back(std::move(*name), dir + "/" + filename);
        } else {
            const std::string path = dir + "/" + filename;
            if (host_is_directory(path)) collect_pictures(path, depth + 1, out);
        }
    }
}
} // namespace

std::vector<std::pair<std::string, std::string>> pcsx2_pictures_in(const std::string& dir) {
    std::vector<std::pair<std::string, std::string>> found;
    collect_pictures(dir, 0, found);
    return found;
}

// kPcsx2ListingFile: "gt3r-pcsx2-pictures 1", the pack folder, then "<name>\t<path below the folder>" a picture, and
// "end <pictures>" (a file cut short has none).
namespace {
constexpr std::string_view kListingHeader = "gt3r-pcsx2-pictures 1";
}

std::optional<std::vector<std::pair<std::string, std::string>>> read_pcsx2_listing(const std::string& root,
                                                                                    const std::string& dir) {
    const std::optional<Bytes> data = read_host_file(root + "/" + kPcsx2ListingFile);
    if (!data) return std::nullopt;
    const std::string_view text(reinterpret_cast<const char*>(data->data()), data->size());
    std::vector<std::pair<std::string, std::string>> out;
    size_t at = 0, line_no = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos) return std::nullopt; // (cut short)
        const std::string_view line = text.substr(at, end - at);
        at = end + 1;
        if (line_no++ == 0) {
            if (line != kListingHeader) return std::nullopt;
        } else if (line_no == 2) {
            if (line != dir) return std::nullopt;
        } else if (line.substr(0, 4) == "end ") {
            const auto count = std::string(line.substr(4));
            if (count != std::to_string(out.size()) || at != text.size()) return std::nullopt;
            return out;
        } else {
            const size_t tab = line.find('\t');
            if (tab == 0 || tab == std::string_view::npos || tab + 1 == line.size()) return std::nullopt;
            out.emplace_back(std::string(line.substr(0, tab)), dir + "/" + std::string(line.substr(tab + 1)));
        }
    }
    return std::nullopt;
}

bool write_pcsx2_listing(const std::string& root, const std::string& dir,
                         const std::vector<std::pair<std::string, std::string>>& pictures) {
    const std::string path = root + "/" + kPcsx2ListingFile;
    if (pictures.empty()) return !host_path_exists(path) || host_remove(path);
    if (dir.find('\n') != std::string::npos) return false;
    std::string text = std::string(kListingHeader) + "\n" + dir + "\n";
    const std::string prefix = dir + "/";
    for (const auto& [name, picture] : pictures) {
        if (picture.compare(0, prefix.size(), prefix) != 0 || name.find_first_of("\t\n") != std::string::npos ||
            picture.find('\n') != std::string::npos)
            return false;
        text += name + "\t" + picture.substr(prefix.size()) + "\n";
    }
    text += "end " + std::to_string(pictures.size()) + "\n";
    return write_host_file(path, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

std::string register_pcsx2_pack(const std::string& mods, const std::string& picked, const std::string& serial,
                               std::string& error) {
    std::string root = picked;
    while (root.size() > 1 && (root.back() == '/' || root.back() == '\\')) root.pop_back();
    if (root.empty() || root.find_first_of("\r\n") != std::string::npos) {
        error = "The selected folder could not be registered.";
        return {};
    }
    std::string suffix;
    for (const auto& rel : {std::string(), serial + "/", "textures/" + serial + "/"})
        if (host_is_directory(root + "/" + rel + "replacements")) {
            suffix = rel + "replacements";
            break;
        }
    if (suffix.empty()) {
        const size_t slash = root.find_last_of("/\\");
        if (to_lower(root.substr(slash == std::string::npos ? 0 : slash + 1)) == "replacements" && host_is_directory(root))
            suffix = ".";
        else {
            error = "Choose a PCSX2 pack folder with a replacements folder.";
            return {};
        }
    }
    const auto end = root.find_last_of("/\\");
    const std::string name = root.substr(end == std::string::npos ? 0 : end + 1);
    std::string stem = "pcsx2_";
    for (unsigned char c : name)
        if (stem.size() < 60) stem += std::isalnum(c) ? char(std::tolower(c)) : '_';
    if (stem == "pcsx2_") stem += "pack";
    for (unsigned i = 1; ; ++i) {
        const std::string id = i == 1 ? stem : stem + "_" + std::to_string(i);
        const std::string dir = mods + "/" + id, ini_path = dir + "/mod.ini";
        if (host_path_exists(dir)) {
            const auto ini = IniDocument::load(ini_path);
            if (ini && ini->get("mod", "pcsx2_folder") == root && ini->get("mod", "pcsx2_replacements") == suffix)
                return id;
            continue;
        }
        IniDocument ini;
        ini.set("mod", "name", "PCSX2 texture pack (" + name + ")");
        ini.set("mod", "pcsx2_folder", root);
        ini.set("mod", "pcsx2_replacements", suffix);
        if (host_make_dir(dir) && ini.save(ini_path)) return id;
        error = "Could not write the texture pack registration.";
        return {};
    }
}

namespace {

std::shared_ptr<const Image> lookup_set_picture(const Pack& pack, const Tex0& tex0, const Clamp& clamp,
                                               const GsMemory* gs, u64 native_key, Pcsx2Name& name) {
    if (gs && pack.has_pcsx2()) name = name_of(tex0, clamp, *gs);
    bool pcsx2 = false;
    auto image = pack.find_best(native_key, name.name, pcsx2);
    if (!pcsx2) name = {};
    return image;
}

} // namespace

bool has_picture_for(const Pack& pack, const Tex1& set, size_t index, const GsMemory* gs, u64 native_key, const Tex0& tex0) {
    return pack.contains(native_key) ||
           (gs && pack.has_pcsx2() && pack.contains_pcsx2(name_of(tex0, set.textures[index].clamp, *gs).name));
}

std::shared_ptr<const Image> replacement_for_set(const Pack& pack, const Tex1& set, size_t index, const GsMemory* gs,
                                                const u32* base, u64 native_key, const Tex0* effective_tex0) {
    if (index >= set.textures.size()) return nullptr;
    const auto& texture = set.textures[index];
    const Tex0& tex0 = effective_tex0 ? *effective_tex0 : texture.tex0;
    const auto& clamp = texture.clamp;
    const u32 width = tex0.width(), height = tex0.height();
    Pcsx2Name n;
    const auto raw = lookup_set_picture(pack, tex0, clamp, gs, native_key, n);
    if (!raw || n.name.empty()) return raw;
    // A PCSX2 picture that does not fit the texture gives way to a native one of a lower priority.
    const auto native = [&] { return pack.find(native_key); };
    const Tex1::Region& region = n.part;
    if (!region.width || !region.height || region.x + region.width > width || region.y + region.height > height)
        return native();
    const auto reference = pcsx2_pixels(tex0, *gs, region);
    int alpha = 0;
    for (; alpha < 3; ++alpha) {
        bool matches = true;
        for (u32 y = 0; y < region.height && matches; ++y)
            for (u32 x = 0; x < region.width && matches; ++x)
                matches = widen_pcsx2_alpha(reference[size_t(y) * region.width + x], alpha) ==
                    base[size_t(y + region.y) * width + x + region.x];
        if (matches) break;
    }
    if (alpha == 3) return native();
    const double sx = double(raw->width) / region.width, sy = double(raw->height) / region.height;
    const auto w = std::max(1l, std::lround(width * sx)), h = std::max(1l, std::lround(height * sy));
    if (!Pack::fits_replacement(w, h)) return native();
    auto out = std::make_shared<Image>();
    out->width = u32(w), out->height = u32(h);
    const u32 ox = u32(std::lround(region.x * sx)), oy = u32(std::lround(region.y * sy));
    out->rgba.resize(size_t(w) * h);
    const bool clamp_u = clamp.wms == 2 && clamp.minu <= clamp.maxu && clamp.maxu < width;
    const bool clamp_v = clamp.wmt == 2 && clamp.minv <= clamp.maxv && clamp.maxv < height;
    for (u32 y = 0; y < out->height; ++y) {
        u32 v = std::min(height - 1, u32(y / sy));
        if (clamp_v) v = std::clamp(v, u32(clamp.minv), u32(clamp.maxv));
        for (u32 x = 0; x < out->width; ++x) {
            const bool inside = x >= ox && x - ox < raw->width && y >= oy && y - oy < raw->height;
            u32 u = std::min(width - 1, u32(x / sx));
            if (clamp_u) u = std::clamp(u, u32(clamp.minu), u32(clamp.maxu));
            out->rgba[size_t(y) * out->width + x] = inside
                ? widen_pcsx2_alpha(raw->rgba[size_t(y - oy) * raw->width + x - ox], alpha)
                : base[size_t(v) * width + u];
        }
    }
    return out;
}

std::optional<Tex1::Image> pcsx2_ui_picture(const Tex1& set, const GsMemory& gs, size_t i) {
    const auto pack = current_pack();
    if (!pack || i >= set.textures.size()) return std::nullopt;
    const Tex1::Region region = set.region(i);
    const auto& texture = set.textures[i];
    const u32 width = texture.tex0.width(), height = texture.tex0.height();
    const auto full = gs.decode_rgba(texture.tex0, width, height);
    const u64 native_key = key_of(width, height, full.data());
    const auto cropped = [&](const std::shared_ptr<const Image>& picture) -> std::optional<Tex1::Image> {
        if (!picture) return std::nullopt;
        auto part = crop_picture(*picture, width, height, region);
        if (!part) return std::nullopt;
        return Tex1::Image{part->width, part->height, std::move(part->rgba), region.width, region.height};
    };
    Pcsx2Name n;
    const auto raw = lookup_set_picture(*pack, texture.tex0, texture.clamp, &gs, native_key, n);
    if (!raw) return std::nullopt;
    if (n.name.empty()) return cropped(raw);
    // A PCSX2 picture that does not fit the texture gives way to a native one of a lower priority.
    if (n.part.x != region.x || n.part.y != region.y || n.part.width != region.width || n.part.height != region.height)
        return cropped(pack->find(native_key));
    const auto base = set.decode(gs, i);
    const auto reference = pcsx2_pixels(texture.tex0, gs, region);
    int alpha = 0;
    for (; alpha < 3; ++alpha) {
        if (std::equal(reference.begin(), reference.end(), base.rgba.begin(),
                       [&](u32 px, u32 orig) { return widen_pcsx2_alpha(px, alpha) == orig; }))
            break;
    }
    if (alpha == 3) return cropped(pack->find(native_key));
    Tex1::Image out;
    out.original_width = region.width;
    out.original_height = region.height;
    const u32 longest = std::max(raw->width, raw->height);
    const u32 limit = std::min(longest, Pack::kMaxSide);
    out.width = std::max(1u, raw->width * limit / longest);
    out.height = std::max(1u, raw->height * limit / longest);
    out.rgba.resize(size_t(out.width) * out.height);
    for (u32 y = 0; y < out.height; ++y)
        for (u32 x = 0; x < out.width; ++x) {
            const u32 sx = x * raw->width / out.width, sy = y * raw->height / out.height;
            out.rgba[size_t(y) * out.width + x] = widen_pcsx2_alpha(raw->rgba[size_t(sy) * raw->width + sx], alpha);
        }
    return out;
}

void Pcsx2Index::add_file(const std::string& path, ByteSpan data) {
    const u8* parsed_at = nullptr;
    Tex1 set;
    for_each_texture(path, data, [&](const FileTexture& ft) {
        if (ft.set.data() != parsed_at) set = Tex1::parse(ft.set), parsed_at = ft.set.data();
        add(path, ft, set);
    });
}

void Pcsx2Index::add_texture(const std::string& path, const FileTexture& ft) { add(path, ft, Tex1::parse(ft.set)); }

void Pcsx2Index::add(const std::string& path, const FileTexture& ft, const Tex1& set) {
    const scene::Texture& t = *ft.texture;
    Match m;
    m.key = ft.key, m.path = path, m.name = ft.name, m.width = t.width, m.height = t.height;
    m.part = {0, 0, t.width, t.height};
    by_part_.emplace(ft.key, m); // PCSX2 dumps a texture without a region whole
    const Tex1::Region r = set.region(ft.index);
    if (r.x + r.width <= t.width && r.y + r.height <= t.height && (r.width != t.width || r.height != t.height)) {
        Match p = m;
        p.part = r;
        const std::vector<u32> px = cut(t, r);
        by_part_.emplace(key_of(r.width, r.height, px.data()), p);
    }
    add_name(ft, set, m);
}

void Pcsx2Index::add_name(const FileTexture& ft, const Tex1& set, Match m) {
    // The memory the set's uploads make (the sets of a file come one after another, each texture of one).
    const u64 id = XXH3_64bits(ft.set.data(), ft.set.size());
    if (!gs_ || gs_set_ != id) {
        gs_ = std::make_unique<GsMemory>();
        try {
            set.upload(ft.set, *gs_);
        } catch (const std::exception&) {
            gs_.reset();
            return;
        }
        gs_set_ = id;
    }
    const Pcsx2Name n = pcsx2_name(set, *gs_, ft.index);
    if (n.name.empty() || by_name_.count(n.name)) return;
    // How PCSX2's alpha reads for it: its picture as PCSX2 would save it, recognized as the texture's part.
    const std::optional<Match> f = find(n.part.width, n.part.height, pcsx2_pixels(set.textures[ft.index].tex0, *gs_, n.part));
    if (!f) return;
    m.part = n.part;
    m.alpha = f->alpha;
    by_name_.emplace(n.name, m);
}

std::optional<Pcsx2Index::Match> Pcsx2Index::find_name(const std::string& name) const {
    const auto key = pcsx2_lookup_name(name + ".png");
    if (key)
        if (auto it = by_name_.find(*key); it != by_name_.end()) return it->second;
    return std::nullopt;
}

std::string pcsx2_serial(const std::string& serial) {
    std::string out;
    for (char c : serial)
        if (c != '.') out += c == '_' ? '-' : c;
    return out;
}

std::string dump_folder(const std::string& serial) {
    return "texture-dump/" + (serial.empty() ? std::string("disc") : pcsx2_serial(serial));
}

u32 widen_pcsx2_alpha(u32 c, int alpha) {
    const u32 a = c >> 24;
    const u32 w = alpha == 2 ? 255u : alpha == 1 ? std::min<u32>(255, (a * 255 + 64) / 128) : std::min<u32>(255, a * 2);
    return (c & 0x00FFFFFFu) | w << 24;
}

std::optional<Pcsx2Index::Match> Pcsx2Index::find(u32 width, u32 height, const std::vector<u32>& rgba) const {
    std::vector<u32> px(rgba.size());
    for (int alpha = 0; alpha < 3; ++alpha) {
        for (size_t i = 0; i < rgba.size(); ++i) px[i] = widen_pcsx2_alpha(rgba[i], alpha);
        if (auto it = by_part_.find(key_of(width, height, px.data())); it != by_part_.end()) {
            Match m = it->second;
            m.alpha = alpha;
            return m;
        }
    }
    return std::nullopt;
}

Pcsx2Import import_pcsx2_pack(const std::string& pack, const Pcsx2Index& index, const std::string& textures_dir,
                              const std::function<std::optional<Bytes>(const std::string&)>& read,
                              const std::function<void(size_t, size_t)>& progress) {
    return import_pcsx2_pack(
        pack, index, textures_dir,
        [&read](const std::string& path, const std::function<void(const FileTexture&)>& each) {
            if (std::optional<Bytes> d = read(path)) for_each_texture(path, *d, each);
        },
        progress);
}

Pcsx2Import import_pcsx2_pack(const std::string& pack, const Pcsx2Index& index, const std::string& textures_dir,
                              const TexturesOf& textures_of, const std::function<void(size_t, size_t)>& progress) {
    Pcsx2Import out;
    std::vector<std::pair<std::string, std::string>> dumps, pictures;
    files_in(pack + "/dumps", 0, dumps);
    files_in(pack + "/replacements", 0, pictures);
    std::map<std::string, std::string> dump_of(dumps.begin(), dumps.end());
    // Whole textures of the last game file used (pictures of part of a texture).
    std::string whole_path;
    std::map<std::string, scene::Texture> whole;
    size_t done = 0;
    for (const auto& [name, path] : pictures) {
        if (progress) progress(done, pictures.size());
        ++done;
        if (name.find("-mip") != std::string::npos) continue; // a mipmap level: the engine makes its own
        if (!ends_with_png(name)) {
            if (name[0] != '.') out.failed.push_back(name + " (not PNG)");
            continue;
        }
        ++out.pictures;
        // By its name; otherwise by its dump's pixels.
        std::optional<Pcsx2Index::Match> m = index.find_name(name.substr(0, name.size() - 4));
        const bool named = m.has_value();
        auto dump = dump_of.find(name);
        if (!m && dump == dump_of.end()) {
            out.no_dump.push_back(name);
            continue;
        }
        PngImage pic;
        try {
            if (!m) {
                std::optional<Bytes> d = read_host_file(dump->second);
                if (!d) throw FormatError("cannot read its dump");
                PngImage orig = decode_png(*d);
                m = index.find(orig.width, orig.height, orig.rgba);
                if (!m) {
                    out.unmatched.push_back(name);
                    continue;
                }
            }
            std::optional<Bytes> r = read_host_file(path);
            if (!r) throw FormatError("cannot read it");
            pic = decode_png(*r, Pack::kMaxReplacementSide, Pack::kMaxReplacementPixels);
        } catch (const std::exception& e) {
            out.failed.push_back(name + " (" + e.what() + ")");
            continue;
        }
        for (u32& c : pic.rgba) c = widen_pcsx2_alpha(c, m->alpha);
        // A picture of part of the texture: into a picture of the whole, at the same scale.
        if (m->part.width != m->width || m->part.height != m->height) {
            if (whole_path != m->path) {
                whole.clear();
                whole_path = m->path;
                textures_of(m->path, [&](const FileTexture& ft) { whole[ft.name] = *ft.texture; });
            }
            auto w = whole.find(m->name);
            if (w == whole.end()) {
                out.failed.push_back(name + " (cannot read " + m->path + ")");
                continue;
            }
            const scene::Texture& t = w->second;
            const double sx = double(pic.width) / m->part.width, sy = double(pic.height) / m->part.height;
            const u32 cw = u32(std::max(1.0, std::round(t.width * sx))), ch = u32(std::max(1.0, std::round(t.height * sy)));
            if (!Pack::fits_replacement(cw, ch)) {
                out.failed.push_back(name + " (too large for the whole texture)");
                continue;
            }
            std::vector<u32> canvas(size_t(cw) * ch);
            for (u32 y = 0; y < ch; ++y)
                for (u32 x = 0; x < cw; ++x)
                    canvas[size_t(y) * cw + x] = t.rgba[std::min<size_t>(t.height - 1, size_t(y / sy)) * t.width +
                                                        std::min<size_t>(t.width - 1, size_t(x / sx))];
            const u32 ox = u32(std::round(m->part.x * sx)), oy = u32(std::round(m->part.y * sy));
            for (u32 y = 0; y < pic.height && oy + y < ch; ++y)
                for (u32 x = 0; x < pic.width && ox + x < cw; ++x)
                    canvas[size_t(oy + y) * cw + ox + x] = pic.rgba[size_t(y) * pic.width + x];
            pic.width = cw, pic.height = ch, pic.rgba = std::move(canvas);
        }
        const std::string stem = name.substr(0, name.size() - 4);
        const std::string file = textures_dir + "/" + stem + "-" + key_name(m->key) + ".png";
        if (!host_make_dir(textures_dir) || !write_host_file(file, encode_png(pic.width, pic.height, pic.rgba))) {
            out.failed.push_back(name + " (could not be written)");
            continue;
        }
        ++out.converted;
        out.named += named;
    }
    if (progress) progress(pictures.size(), pictures.size());
    return out;
}

} // namespace gt3r::texture_pack
