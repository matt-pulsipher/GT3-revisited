#include "formats/pcsx2_textures.h"

#include "base/file.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"

#include <SDL3/SDL.h>

#define XXH_INLINE_ALL
#include "../../third_party/xxhash/xxhash.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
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

bool ends_with_png(const std::string& name) {
    return name.size() > 4 && name[name.size() - 4] == '.' && (name[name.size() - 3] | 0x20) == 'p' &&
           (name[name.size() - 2] | 0x20) == 'n' && (name[name.size() - 1] | 0x20) == 'g';
}

} // namespace

Pcsx2Name pcsx2_name(const Tex1& set, const GsMemory& gs, size_t i) {
    Pcsx2Name out;
    if (i >= set.textures.size()) return out;
    const Tex0& t = set.textures[i].tex0;
    const Clamp& c = set.textures[i].clamp;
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
    std::string lower = name;
    for (char& ch : lower) ch = char(std::tolower(u8(ch)));
    if (auto it = by_name_.find(lower); it != by_name_.end()) return it->second;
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
            pic = decode_png(*r, Pack::kMaxSide);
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
            if (cw > Pack::kMaxSide || ch > Pack::kMaxSide) {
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
