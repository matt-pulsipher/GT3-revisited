#include "formats/tex1_writer.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

namespace gt3r::tex1 {

namespace {

constexpr u32 kGsBlocks = GsMemory::kBytes / 256;

bool four_bit(u32 psm) { return psm == u32(Psm::T4) || psm == u32(Psm::T4HL) || psm == u32(Psm::T4HH); }
bool eight_bit(u32 psm) { return psm == u32(Psm::T8) || psm == u32(Psm::T8H); }
bool indexed(u32 psm) { return four_bit(psm) || eight_bit(psm); }

// A texel block's size in the format (the H formats are laid out as CT32).
std::array<u32, 2> block_size(u32 psm) {
    switch (psm) {
    case 0x02:
    case 0x0A: return {16, 8};
    case 0x13: return {16, 16};
    case 0x14: return {32, 16};
    default: return {8, 8};
    }
}

// The blocks a w x h rect at bp / bw in format psm covers.
std::vector<u32> footprint(u32 bp, u32 bw, u32 psm, u32 w, u32 h) {
    const auto [bx, by] = block_size(psm);
    std::vector<u32> out;
    for (u32 y = 0; y < h; y += by)
        for (u32 x = 0; x < w; x += bx) out.push_back(GsMemory::block_of(bp, bw, psm, x, y));
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// The GS place of palette entry `e` (CSM1: a 16 x 16 rect at CBP, buffer width 1).
std::array<u32, 2> entry_xy(u32 e) {
    u32 x, y;
    csm1_position(e, x, y);
    return {x, y};
}

// How a CLUT read as `cpsm` is stored.
u32 storage_of(u32 cpsm) { return cpsm == u32(Psm::CT24) ? u32(Psm::CT32) : cpsm; }
bool clut_format(u32 cpsm) {
    return cpsm == u32(Psm::CT32) || cpsm == u32(Psm::CT24) || cpsm == u32(Psm::CT16) || cpsm == u32(Psm::CT16S);
}

// The CLUT entry a texture's first palette begins at (TEX0.CSA counts 16 entries; an 8-bit texture's begin at 0).
u32 first_entry(u32 psm, u32 csa) { return four_bit(psm) ? csa * 16 : 0; }

void put16(Bytes& b, size_t o, u32 v) { b[o] = u8(v), b[o + 1] = u8(v >> 8); }
void put32(Bytes& b, size_t o, u32 v) {
    for (int k = 0; k < 4; ++k) b[o + size_t(k)] = u8(v >> (8 * k));
}
void put64(Bytes& b, size_t o, u64 v) { put32(b, o, u32(v)), put32(b, o + 4, u32(v >> 32)); }

// The fields of TEX0 kept from the source (the others are the layout): TCC, TFX, CSM, CLD.
constexpr u64 kTex0Kept = 1ull << 34 | 3ull << 35 | 1ull << 55 | 7ull << 61;

u32 log2_of(u32 v) {
    u32 n = 0;
    while ((1u << n) < v) ++n;
    return n;
}

} // namespace

u32 set_blocks(ByteSpan tex1) { return rd16(tex1, 0x12); }

Source source_of(ByteSpan d) {
    const Tex1 t = Tex1::parse(d);
    GsMemory gs;
    t.upload(d, gs);
    Source s;
    // Palettes by where they are in GS memory: CT32 ones by the word of their entry 0 (CLUTs at different CBPs may
    // overlap), the others by CBP and entry.
    std::map<std::tuple<u32, u32, u32>, u32> palette_at;
    std::map<u32, std::pair<u32, u32>> word_entry; // GS word -> (palette, entry): CT32 palettes
    const u32 tab = rd32(d, 0x18);
    for (size_t i = 0; i < t.textures.size(); ++i) {
        const Tex0& z = t.textures[i].tex0;
        const size_t r = tab + 0x28 * i;
        Texture x;
        x.psm = z.psm;
        x.width = z.width(), x.height = z.height();
        x.texels.resize(size_t(x.width) * x.height);
        gs.read_texels(z.tbp, z.tbw, z.psm, 0, 0, x.width, x.height, x.texels.data());
        // A CT24 texel is the word's low 24 bits: the high 8 may belong to T8H / T4HL / T4HH textures in the same words.
        const u32 mask = z.psm == u32(Psm::CT24) ? 0x00FFFFFFu : ~0u;
        for (u32& v : x.texels) v &= mask;
        x.tex0 = rd64(d, r) & kTex0Kept;
        x.tex1 = rd64(d, r + 0x08);
        x.miptbp2 = rd64(d, r + 0x18);
        x.clamp = rd64(d, r + 0x20);
        Texture::Place p;
        p.tbp = z.tbp, p.tbw = z.tbw, p.cbp = z.cbp, p.csa = z.csa;
        const u64 mip1 = rd64(d, r + 0x10);
        const u32 levels = std::min<u32>(u32(x.tex1 >> 2) & 7, 3);
        for (u32 l = 1; l <= levels; ++l) {
            p.mip_tbp[l - 1] = u32(mip1 >> (20 * (l - 1))) & 0x3FFF;
            p.mip_tbw[l - 1] = u32(mip1 >> (20 * (l - 1) + 14)) & 0x3F;
            const u32 w = std::max(1u, x.width >> l), h = std::max(1u, x.height >> l);
            std::vector<u32> m(size_t(w) * h);
            gs.read_texels(p.mip_tbp[l - 1], p.mip_tbw[l - 1], z.psm, 0, 0, w, h, m.data());
            for (u32& v : m) v &= mask;
            x.mips.push_back(std::move(m));
        }
        x.place = p;
        if (indexed(z.psm)) {
            if (!clut_format(z.cpsm)) throw FormatError("Tex1 texture: an unknown CLUT format");
            x.cpsm = z.cpsm;
            const u32 sp = storage_of(z.cpsm), first = first_entry(z.psm, z.csa);
            for (u32 k = 0; k < (four_bit(z.psm) ? 1u : 16u); ++k) {
                const u32 e0 = first + 16 * k;
                const auto [x0, y0] = entry_xy(e0);
                const auto key = sp == u32(Psm::CT32) ? std::make_tuple(sp, GsMemory::word_of(z.cbp, 1, x0, y0), 0u)
                                                      : std::make_tuple(sp, z.cbp, e0);
                auto it = palette_at.find(key);
                if (it == palette_at.end()) {
                    Palette pal;
                    pal.psm = sp;
                    for (u32 e = 0; e < 16; ++e) {
                        const auto [px, py] = entry_xy(e0 + e);
                        pal.colors[e] = gs.read_texel(z.cbp, 1, sp, px, py);
                        if (sp == u32(Psm::CT32))
                            word_entry.emplace(GsMemory::word_of(z.cbp, 1, px, py), std::make_pair(u32(s.palettes.size()), e));
                    }
                    it = palette_at.emplace(key, u32(s.palettes.size())).first;
                    s.palettes.push_back(pal);
                }
                x.palettes.push_back(it->second);
            }
        }
        s.textures.push_back(std::move(x));
    }
    for (const Tex1::ClutAnimation& a : t.clut_animations) {
        // One animation per palette its words rewrite, in the order they first appear.
        std::vector<Animation> part;
        std::vector<std::vector<u32>> words; // per part: the animation's word indices
        for (u32 k = 0; k < a.words; ++k) {
            const u32 off = a.target + 4 * k;
            const Tex1::Buffer* b = nullptr;
            for (const Tex1::Buffer& x : t.buffers)
                if (x.dpsm == u32(Psm::CT32) && off >= x.offset && off < x.offset + 4 * x.width * x.height) b = &x;
            if (!b) throw FormatError("Tex1 CLUT animation outside the 32-bit uploads");
            const u32 i = (off - b->offset) / 4;
            auto it = word_entry.find(GsMemory::word_of(b->dbp, b->dbw, i % b->width, i / b->width));
            if (it == word_entry.end()) throw FormatError("Tex1 CLUT animation recolours no palette");
            size_t n = 0;
            while (n < part.size() && part[n].palette != it->second.first) ++n;
            if (n == part.size()) {
                Animation an;
                an.group = a.group, an.mode = a.mode, an.palette = it->second.first;
                part.push_back(an), words.emplace_back();
            }
            part[n].entries.push_back(it->second.second);
            words[n].push_back(k);
        }
        for (size_t n = 0; n < part.size(); ++n) {
            for (size_t f = 0; f < a.frames.size(); ++f) {
                part[n].seconds.push_back(a.frames[f].seconds);
                std::vector<u32> c;
                for (u32 k : words[n]) c.push_back(a.colours[f * a.words + k]);
                part[n].colours.push_back(std::move(c));
            }
            s.animations.push_back(std::move(part[n]));
        }
    }
    return s;
}

Bytes write_tex1(const Source& s) {
    const bool placed = !s.textures.empty() &&
                        std::all_of(s.textures.begin(), s.textures.end(), [](const Texture& t) { return t.place.has_value(); });
    for (const Texture& t : s.textures) {
        if (t.width == 0 || t.height == 0 || t.width > 1024 || t.height > 1024 || (t.width & (t.width - 1)) ||
            (t.height & (t.height - 1)))
            throw FormatError("Tex1 texture: power-of-two sizes up to 1024");
        if (t.texels.size() != size_t(t.width) * t.height) throw FormatError("Tex1 texture: one value per texel");
        if (t.palettes.size() != (four_bit(t.psm) ? 1u : eight_bit(t.psm) ? 16u : 0u))
            throw FormatError("Tex1 texture: a 4-bit format takes 1 palette, an 8-bit one 16, the others none");
        if (indexed(t.psm) && !clut_format(t.cpsm)) throw FormatError("Tex1 texture: an unknown CLUT format");
        for (u32 p : t.palettes)
            if (p >= s.palettes.size() || s.palettes[p].psm != storage_of(t.cpsm))
                throw FormatError("Tex1 texture: its palettes stored as its CLUT format reads them");
    }
    std::vector<Texture::Place> place(s.textures.size());
    std::vector<std::array<u32, 2>> palette_place(s.palettes.size(), {~0u, 0}); // cbp, first entry
    std::vector<u8> used(kGsBlocks, 0);
    if (placed) {
        for (size_t i = 0; i < s.textures.size(); ++i) {
            const Texture& t = s.textures[i];
            place[i] = *t.place;
            for (size_t k = 0; k < t.palettes.size(); ++k)
                if (palette_place[t.palettes[k]][0] == ~0u)
                    palette_place[t.palettes[k]] = {place[i].cbp, first_entry(t.psm, place[i].csa) + 16 * u32(k)};
        }
    } else {
        auto take = [&](u32 psm, u32 w, u32 h, u32 bw, u32 align) -> u32 {
            for (u32 bp = 0; bp < kGsBlocks; bp += align) {
                const std::vector<u32> f = footprint(bp, bw, psm, w, h);
                if (f.back() >= kGsBlocks) break;
                if (std::any_of(f.begin(), f.end(), [&](u32 b) { return used[b] != 0; })) continue;
                for (u32 b : f) used[b] = 1;
                return bp;
            }
            throw FormatError("Tex1: the textures do not fit GS memory");
        };
        auto width_of = [](u32 psm, u32 w) { return std::max(indexed(psm) ? 2u : 1u, w / 64); };
        // The largest first; the same picture once.
        std::vector<size_t> order(s.textures.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return u64(s.textures[a].width) * s.textures[a].height > u64(s.textures[b].width) * s.textures[b].height;
        });
        std::map<std::tuple<u32, u32, u32, const std::vector<u32>*>, size_t> seen;
        for (size_t i : order) {
            const Texture& t = s.textures[i];
            size_t same = i;
            for (size_t j : order) {
                if (j == i) break;
                const Texture& u = s.textures[j];
                if (u.psm == t.psm && u.width == t.width && u.height == t.height && u.texels == t.texels && u.mips == t.mips) {
                    same = j;
                    break;
                }
            }
            Texture::Place& p = place[i];
            if (same != i) {
                p = place[same];
                continue;
            }
            p.tbw = width_of(t.psm, t.width);
            p.tbp = take(t.psm, t.width, t.height, p.tbw, 1);
            for (size_t l = 0; l < t.mips.size() && l < 3; ++l) {
                const u32 w = std::max(1u, t.width >> (l + 1)), h = std::max(1u, t.height >> (l + 1));
                p.mip_tbw[l] = width_of(t.psm, w);
                p.mip_tbp[l] = take(t.psm, w, h, p.mip_tbw[l], 1);
            }
        }
        // CLUTs (16 x 16 at a CBP, CSM1): an 8-bit texture's 16 palettes fill one; 4-bit CT32 palettes share them, 16
        // to a CLUT (CSA 0..15); the others take one each.
        auto clut = [&](u32 sp) { return take(sp, 16, 16, 1, 4); };
        for (size_t i = 0; i < s.textures.size(); ++i) {
            const Texture& t = s.textures[i];
            if (!eight_bit(t.psm)) continue;
            size_t placed_ones = 0;
            for (u32 k = 0; k < 16; ++k) placed_ones += palette_place[t.palettes[k]][0] != ~0u;
            u32 cbp;
            if (placed_ones == 0) {
                cbp = clut(storage_of(t.cpsm));
                for (u32 k = 0; k < 16; ++k) palette_place[t.palettes[k]] = {cbp, 16 * k};
            } else {
                cbp = palette_place[t.palettes[0]][0];
                for (u32 k = 0; k < 16; ++k)
                    if (palette_place[t.palettes[k]] != std::array<u32, 2>{cbp, 16 * k})
                        throw FormatError("Tex1: 8-bit textures share some of their palettes, not all");
            }
            place[i].cbp = cbp, place[i].csa = 0;
        }
        u32 group = ~0u, slot = 16;
        for (size_t i = 0; i < s.textures.size(); ++i) {
            const Texture& t = s.textures[i];
            if (!four_bit(t.psm)) continue;
            std::array<u32, 2>& pp = palette_place[t.palettes[0]];
            if (pp[0] == ~0u) {
                if (s.palettes[t.palettes[0]].psm == u32(Psm::CT32)) {
                    if (slot == 16) group = clut(u32(Psm::CT32)), slot = 0;
                    pp = {group, 16 * slot++};
                } else {
                    pp = {clut(s.palettes[t.palettes[0]].psm), 0};
                }
            }
            place[i].cbp = pp[0], place[i].csa = pp[1] / 16;
        }
    }
    // GS memory as the set leaves it, and the blocks it covers.
    GsMemory gs;
    u32 total = 0;
    auto cover = [&](const std::vector<u32>& f) {
        for (u32 b : f) {
            if (b >= kGsBlocks) throw FormatError("Tex1: the textures do not fit GS memory");
            total = std::max(total, b + 1);
        }
    };
    auto write_image = [&](u32 bp, u32 bw, u32 psm, u32 w, u32 h, const std::vector<u32>& v) {
        cover(footprint(bp, bw, psm, w, h));
        for (u32 y = 0; y < h; ++y)
            for (u32 x = 0; x < w; ++x) gs.write_texel(bp, bw, psm, x, y, v[size_t(y) * w + x]);
    };
    for (size_t i = 0; i < s.textures.size(); ++i) {
        const Texture& t = s.textures[i];
        const Texture::Place& p = place[i];
        write_image(p.tbp, p.tbw, t.psm, t.width, t.height, t.texels);
        for (size_t l = 0; l < t.mips.size() && l < 3; ++l) {
            const u32 w = std::max(1u, t.width >> (l + 1)), h = std::max(1u, t.height >> (l + 1));
            if (t.mips[l].size() != size_t(w) * h) throw FormatError("Tex1 texture: a mip level of the wrong size");
            write_image(p.mip_tbp[l], p.mip_tbw[l], t.psm, w, h, t.mips[l]);
        }
    }
    std::set<u32> single; // blocks of animated palettes: uploaded in pieces of their own
    for (size_t k = 0; k < s.palettes.size(); ++k) {
        const auto [cbp, first] = palette_place[k];
        if (cbp == ~0u) continue; // (no texture uses it)
        const Palette& pal = s.palettes[k];
        bool animated = false;
        for (const Animation& a : s.animations) animated |= a.palette == k;
        if (animated && pal.psm != u32(Psm::CT32)) throw FormatError("Tex1 CLUT animation: a 32-bit palette");
        for (u32 e = 0; e < 16; ++e) {
            const auto [x, y] = entry_xy(first + e);
            gs.write_texel(cbp, 1, pal.psm, x, y, pal.colors[e]);
            const u32 b = GsMemory::block_of(cbp, 1, pal.psm, x, y);
            cover({b});
            if (animated) single.insert(b);
        }
    }
    // The uploads: CT32, buffer width 1; whole pages, then aligned power-of-two runs of blocks.
    struct Piece {
        u32 dbp, w, h;
    };
    std::vector<Piece> pieces;
    auto special = [&](u32 from, u32 n) {
        for (u32 b = from; b < from + n; ++b)
            if (single.count(b)) return true;
        return false;
    };
    static const std::array<std::array<u32, 3>, 5> kRuns{{{16, 32, 32}, {8, 32, 16}, {4, 16, 16}, {2, 16, 8}, {1, 8, 8}}};
    for (u32 b = 0; b < total;) {
        if (b % 32 == 0 && b + 32 <= total && !special(b, 32)) {
            u32 pages = 1;
            while (b + 32 * (pages + 1) <= total && !special(b + 32 * pages, 32)) ++pages;
            pieces.push_back({b, 64, 32 * pages});
            b += 32 * pages;
            continue;
        }
        if (single.count(b)) {
            pieces.push_back({b, 8, 8});
            b += 1;
            continue;
        }
        for (const auto& [n, w, h] : kRuns)
            if (b % n == 0 && b + n <= total && !special(b, n)) {
                pieces.push_back({b, w, h});
                b += n;
                break;
            }
    }
    // The file: header, texture records, animations, buffer table, upload data.
    Bytes out(0x30 + 0x28 * s.textures.size(), 0);
    std::memcpy(out.data(), "Tex1", 4);
    put16(out, 0x10, 0);
    put16(out, 0x12, total);
    put16(out, 0x14, u32(s.textures.size()));
    put16(out, 0x16, u32(pieces.size()));
    put32(out, 0x18, 0x30);
    for (size_t i = 0; i < s.textures.size(); ++i) {
        const Texture& t = s.textures[i];
        const Texture::Place& p = place[i];
        const u32 cpsm = indexed(t.psm) ? t.cpsm : 0;
        const u64 tex0 = (t.tex0 & kTex0Kept) | u64(p.tbp) | u64(p.tbw) << 14 | u64(t.psm) << 20 | u64(log2_of(t.width)) << 26 |
                         u64(log2_of(t.height)) << 30 | u64(p.cbp) << 37 | u64(cpsm) << 51 | u64(p.csa) << 56;
        u64 mip1 = 0;
        for (size_t l = 0; l < t.mips.size() && l < 3; ++l)
            mip1 |= (u64(p.mip_tbp[l]) | u64(p.mip_tbw[l]) << 14) << (20 * l);
        const size_t r = 0x30 + 0x28 * i;
        put64(out, r, tex0);
        put64(out, r + 0x08, t.tex1);
        put64(out, r + 0x10, mip1);
        put64(out, r + 0x18, t.miptbp2);
        put64(out, r + 0x20, t.clamp);
    }
    // Data offsets are known once the tables are placed: the animations' targets point into it.
    const size_t anim_colours = out.size();
    size_t anim_size = 0;
    for (const Animation& a : s.animations) anim_size += 4 * a.entries.size() * a.colours.size() + 8 * a.colours.size() + 0x20;
    const size_t anim_table = anim_colours + anim_size;
    const size_t buf_table = anim_table + (s.animations.empty() ? 0 : 16);
    size_t data = (buf_table + 12 * pieces.size() + 15) / 16 * 16;
    std::vector<size_t> piece_at;
    for (const Piece& p : pieces) piece_at.push_back(data), data += size_t(p.w) * p.h * 4;
    out.resize(data, 0);
    put32(out, 0x0C, u32(data));
    put32(out, 0x1C, u32(buf_table));
    for (size_t k = 0; k < pieces.size(); ++k) {
        const Piece& p = pieces[k];
        const size_t e = buf_table + 12 * k;
        put32(out, e, u32(piece_at[k]));
        put16(out, e + 4, p.dbp);
        out[e + 6] = 1, out[e + 7] = u8(Psm::CT32);
        put16(out, e + 8, p.w), put16(out, e + 10, p.h);
        std::vector<u32> words(size_t(p.w) * p.h);
        gs.read_texels(p.dbp, 1, u32(Psm::CT32), 0, 0, p.w, p.h, words.data());
        for (size_t i = 0; i < words.size(); ++i) put32(out, piece_at[k] + 4 * i, words[i]);
    }
    if (!s.animations.empty()) {
        // Each animation: its colours, its frame table, then the 0x20-byte entries and the table.
        size_t at = anim_colours;
        std::vector<std::array<size_t, 2>> frame_tables;
        for (const Animation& a : s.animations) {
            if (a.palette >= s.palettes.size() || a.entries.empty() || a.colours.empty() || a.seconds.size() != a.colours.size())
                throw FormatError("Tex1 CLUT animation: a palette, entries and frames");
            std::vector<size_t> sources;
            for (const std::vector<u32>& f : a.colours) {
                if (f.size() != a.entries.size()) throw FormatError("Tex1 CLUT animation: a colour per entry per frame");
                sources.push_back(at);
                for (u32 c : f) put32(out, at, c), at += 4;
            }
            frame_tables.push_back({at, a.colours.size()});
            for (size_t f = 0; f < a.colours.size(); ++f) {
                u32 bits;
                std::memcpy(&bits, &a.seconds[f], 4);
                put32(out, at, bits), put32(out, at + 4, u32(sources[f]));
                at += 8;
            }
        }
        const size_t entries = at;
        for (size_t i = 0; i < s.animations.size(); ++i) {
            const Animation& a = s.animations[i];
            const auto [cbp, first] = palette_place[a.palette];
            if (cbp == ~0u) throw FormatError("Tex1 CLUT animation: a palette no texture uses");
            // The upload word of each entry: consecutive in one piece.
            std::vector<size_t> words;
            for (u32 e : a.entries) {
                if (e >= 16) throw FormatError("Tex1 CLUT animation: an entry past the palette");
                const auto [x, y] = entry_xy(first + e);
                const u32 w = GsMemory::word_of(cbp, 1, x, y);
                size_t found = SIZE_MAX;
                for (size_t k = 0; k < pieces.size() && found == SIZE_MAX; ++k) {
                    const Piece& p = pieces[k];
                    if (p.w > 16) continue;
                    for (u32 py = 0; py < p.h && found == SIZE_MAX; ++py)
                        for (u32 px = 0; px < p.w; ++px)
                            if (GsMemory::word_of(p.dbp, 1, px, py) == w) {
                                found = piece_at[k] + 4 * (size_t(py) * p.w + px);
                                break;
                            }
                }
                if (found == SIZE_MAX) throw FormatError("Tex1 CLUT animation: its palette is not in a piece of its own");
                words.push_back(found);
            }
            for (size_t k = 1; k < words.size(); ++k)
                if (words[k] != words[0] + 4 * k) throw FormatError("Tex1 CLUT animation: entries not consecutive in the upload");
            const size_t e = entries + 0x20 * i;
            put16(out, e, a.group), put16(out, e + 2, a.mode);
            put16(out, e + 4, u32(a.entries.size())), put16(out, e + 6, u32(a.colours.size()));
            put32(out, e + 8, u32(words[0]));
            put32(out, e + 12, u32(frame_tables[i][0]));
        }
        put32(out, anim_table, u32(s.animations.size()));
        put32(out, anim_table + 4, u32(entries));
        put32(out, 0x24, u32(anim_table));
    }
    return out;
}

} // namespace gt3r::tex1
