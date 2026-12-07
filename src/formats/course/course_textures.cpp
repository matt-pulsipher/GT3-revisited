#include "formats/course/course_textures.h"

#include "formats/model/gtm1.h"
#include "formats/tex1.h"
#include "formats/tex1_writer.h"

#include <algorithm>
#include <array>
#include <map>
#include <unordered_map>

namespace gt3r::course {

namespace {

bool four_bit(u32 psm) { return psm == u32(Psm::T4) || psm == u32(Psm::T4HL) || psm == u32(Psm::T4HH); }
bool eight_bit(u32 psm) { return psm == u32(Psm::T8) || psm == u32(Psm::T8H); }

u32 channel(u32 c, int k) { return c >> (8 * k) & 0xFF; }

u32 distance(u32 a, u32 b) {
    u32 d = 0;
    for (int k = 0; k < 4; ++k) {
        const int x = int(channel(a, k)) - int(channel(b, k));
        d += u32(x * x);
    }
    return d;
}

// The GS alpha (0x80 = 1.0) nearest to alpha byte `a` as the decoder widens it (min(255, (v * 255 + 64) / 128)).
u32 gs_alpha(u32 a) {
    u32 best = 0, err = ~0u;
    for (u32 v = 0; v <= 0x80; ++v) {
        const u32 x = std::min<u32>(255, (v * 255 + 64) / 128), e = x > a ? x - a : a - x;
        if (e < err) best = v, err = e;
    }
    return best;
}
u32 wide_alpha(u32 v) { return std::min<u32>(255, (v * 255 + 64) / 128); }

u32 five(u32 c) { return std::min<u32>(31, (c + 4) >> 3); }

// A color stored as `psm` (CT32, CT24, CT16, CT16S) and what the GS shows of it, alpha kept or `opaque`.
struct Stored {
    u32 value, shown;
};
Stored store(u32 rgba, u32 psm, bool opaque) {
    const u32 r = channel(rgba, 0), g = channel(rgba, 1), b = channel(rgba, 2), a = opaque ? 255 : channel(rgba, 3);
    if (psm == u32(Psm::CT16) || psm == u32(Psm::CT16S)) {
        const u32 bit = a >= 128;
        const u32 v = five(r) | five(g) << 5 | five(b) << 10 | bit << 15;
        const u32 shown = five(r) << 3 | five(g) << 11 | five(b) << 19 | (opaque ? 0xFFu : bit ? 0xFFu : 0u) << 24;
        return {v, shown};
    }
    const u32 rgb = rgba & 0xFFFFFF;
    if (psm == u32(Psm::CT24)) return {rgb, rgb | 0xFF000000u};
    const u32 ga = opaque ? 0x80 : gs_alpha(a);
    return {rgb | ga << 24, rgb | (opaque ? 0xFFu : wide_alpha(ga)) << 24};
}

// The nearest of `shown` to each texel of `rgba` (by color: one search per distinct color).
std::vector<u32> indices_of(const std::vector<u32>& rgba, const std::vector<u32>& shown) {
    std::unordered_map<u32, u32> memo;
    std::vector<u32> out(rgba.size());
    for (size_t i = 0; i < rgba.size(); ++i) {
        auto [it, fresh] = memo.try_emplace(rgba[i], 0);
        if (fresh) {
            u32 best = ~0u;
            for (u32 k = 0; k < shown.size(); ++k)
                if (const u32 d = distance(rgba[i], shown[k]); d < best) best = d, it->second = k;
        }
        out[i] = it->second;
    }
    return out;
}

// What the GS shows of palette colour `v` stored as `psm`.
u32 shown_of(u32 v, u32 psm, bool opaque) {
    if (psm == u32(Psm::CT16) || psm == u32(Psm::CT16S))
        return (v & 0x1F) << 3 | ((v >> 5) & 0x1F) << 11 | ((v >> 10) & 0x1F) << 19 | (opaque || (v & 0x8000) ? 0xFFu : 0u) << 24;
    return (v & 0xFFFFFF) | (opaque ? 0xFFu : wide_alpha(v >> 24)) << 24;
}

// A CLAMP register's region (REGION_CLAMP's rectangle, REGION_REPEAT's mask and fix) for a texture `num / den` times
// the size.
u64 scale_clamp(u64 c, u32 num_u, u32 den_u, u32 num_v, u32 den_v) {
    auto field = [&](int at) { return u32(c >> at) & 0x3FF; };
    auto scaled = [](u32 v, u32 num, u32 den, bool last) {
        return std::min<u32>(0x3FF, last ? u32((u64(v) + 1) * num / den) - (((u64(v) + 1) * num / den) > 0 ? 1 : 0) : u32(u64(v) * num / den));
    };
    u64 out = c & ~((u64(0xFFFFF) << 4) | (u64(0xFFFFF) << 24));
    const u32 wms = c & 3, wmt = (c >> 2) & 3;
    const bool ru = wms >= 2, rv = wmt >= 2;
    const u32 minu = ru ? scaled(field(4), num_u, den_u, wms == 3) : field(4), maxu = ru ? scaled(field(14), num_u, den_u, wms == 2) : field(14);
    const u32 minv = rv ? scaled(field(24), num_v, den_v, wmt == 3) : field(24), maxv = rv ? scaled(field(34), num_v, den_v, wmt == 2) : field(34);
    return out | u64(minu) << 4 | u64(maxu) << 14 | u64(minv) << 24 | u64(maxv) << 34;
}

} // namespace

void encode_texture(tex1::Texture& t, tex1::Source& s, const std::vector<u32>& rgba, u32 width, u32 height, u32 tw, u32 th,
                    bool new_palettes) {
    const bool tcc = (t.tex0 >> 34) & 1;
    if (tw != t.width || th != t.height) t.clamp = scale_clamp(t.clamp, tw, t.width, th, t.height);
    t.width = tw, t.height = th;
    std::vector<std::vector<u32>> levels; // level 0 and each mip, as pictures
    levels.push_back(resample(rgba, width, height, tw, th));
    for (size_t l = 1; l <= t.mips.size(); ++l)
        levels.push_back(resample(rgba, width, height, std::max<u32>(1, tw >> l), std::max<u32>(1, th >> l)));
    const bool indexed = four_bit(t.psm) || eight_bit(t.psm);
    if (!indexed) {
        const bool opaque = !tcc || t.psm == u32(Psm::CT24);
        for (std::vector<u32>& level : levels)
            for (u32& c : level) c = store(c, t.psm, opaque).value;
    } else {
        const u32 storage = t.cpsm == u32(Psm::CT24) ? u32(Psm::CT32) : t.cpsm;
        const bool opaque = !tcc || t.cpsm == u32(Psm::CT24);
        const size_t n = four_bit(t.psm) ? 16 : 256;
        std::vector<u32> shown(n);
        if (new_palettes || t.palettes.size() != n / 16) {
            std::vector<u32> all;
            for (const std::vector<u32>& level : levels)
                for (u32 c : level) all.push_back(opaque ? c | 0xFF000000u : c);
            std::vector<u32> colors = quantize(all, n);
            colors.resize(n, colors.empty() ? 0xFF000000u : colors.back());
            t.palettes.clear();
            for (size_t p = 0; p < n / 16; ++p) {
                tex1::Palette pal;
                pal.psm = storage;
                for (size_t e = 0; e < 16; ++e) {
                    const Stored st = store(colors[16 * p + e], storage, opaque);
                    pal.colors[e] = st.value, shown[16 * p + e] = st.shown;
                }
                t.palettes.push_back(u32(s.palettes.size()));
                s.palettes.push_back(pal);
            }
        } else {
            for (size_t p = 0; p < n / 16; ++p)
                for (size_t e = 0; e < 16; ++e) {
                    const tex1::Palette& pal = s.palettes.at(t.palettes[p]);
                    shown[16 * p + e] = shown_of(pal.colors[e], pal.psm, opaque);
                }
        }
        for (std::vector<u32>& level : levels) {
            if (opaque)
                for (u32& c : level) c |= 0xFF000000u;
            level = indices_of(level, shown);
        }
    }
    t.texels = std::move(levels[0]);
    for (size_t l = 1; l < levels.size(); ++l) t.mips[l - 1] = std::move(levels[l]);
}

namespace {

// Palettes no texture reads are dropped (with their animations).
void drop_unused_palettes(tex1::Source& s) {
    std::vector<u32> to(s.palettes.size(), ~0u);
    std::vector<tex1::Palette> kept;
    for (const tex1::Texture& t : s.textures)
        for (u32 p : t.palettes)
            if (to[p] == ~0u) to[p] = 0;
    for (size_t p = 0; p < s.palettes.size(); ++p)
        if (to[p] != ~0u) to[p] = u32(kept.size()), kept.push_back(s.palettes[p]);
    for (tex1::Texture& t : s.textures)
        for (u32& p : t.palettes) p = to[p];
    std::vector<tex1::Animation> anims;
    for (tex1::Animation& a : s.animations)
        if (a.palette < to.size() && to[a.palette] != ~0u) a.palette = to[a.palette], anims.push_back(std::move(a));
    s.palettes = std::move(kept), s.animations = std::move(anims);
}

} // namespace

std::vector<u32> resample(const std::vector<u32>& rgba, u32 width, u32 height, u32 w, u32 h) {
    if (w == width && h == height) return rgba;
    std::vector<u32> out(size_t(w) * h);
    for (u32 y = 0; y < h; ++y) {
        const u32 y0 = u32(u64(y) * height / h), y1 = std::max(y0 + 1, u32(u64(y + 1) * height / h));
        for (u32 x = 0; x < w; ++x) {
            const u32 x0 = u32(u64(x) * width / w), x1 = std::max(x0 + 1, u32(u64(x + 1) * width / w));
            u64 sum[4] = {}, weighted[3] = {}, count = 0;
            for (u32 sy = y0; sy < y1; ++sy)
                for (u32 sx = x0; sx < x1; ++sx) {
                    const u32 c = rgba[size_t(sy) * width + sx], a = channel(c, 3);
                    for (int k = 0; k < 4; ++k) sum[k] += channel(c, k);
                    for (int k = 0; k < 3; ++k) weighted[k] += u64(channel(c, k)) * a;
                    ++count;
                }
            const u64 asum = sum[3];
            u32 c = 0;
            for (int k = 0; k < 3; ++k) c |= u32(asum ? (weighted[k] + asum / 2) / asum : (sum[k] + count / 2) / count) << (8 * k);
            out[size_t(y) * w + x] = c | u32((asum + count / 2) / count) << 24;
        }
    }
    return out;
}

std::vector<u32> quantize(const std::vector<u32>& rgba, size_t n) {
    std::map<u32, u64> counts;
    for (u32 c : rgba) ++counts[c];
    struct Entry {
        u32 color;
        u64 count;
    };
    std::vector<Entry> all;
    for (const auto& [c, k] : counts) all.push_back({c, k});
    if (all.size() <= n) {
        std::vector<u32> out;
        for (const Entry& e : all) out.push_back(e.color);
        return out;
    }
    // Median cut: the box with the widest channel (times its weight) split at its weighted median.
    std::vector<std::vector<Entry>> boxes{all};
    while (boxes.size() < n) {
        size_t pick = boxes.size(), axis = 0;
        u64 score = 0;
        for (size_t b = 0; b < boxes.size(); ++b) {
            if (boxes[b].size() < 2) continue;
            u64 weight = 0;
            for (const Entry& e : boxes[b]) weight += e.count;
            for (int k = 0; k < 4; ++k) {
                u32 lo = 255, hi = 0;
                for (const Entry& e : boxes[b]) lo = std::min(lo, channel(e.color, k)), hi = std::max(hi, channel(e.color, k));
                const u64 sc = u64(hi - lo) * u64(hi - lo) * weight;
                if (hi > lo && sc >= score) score = sc, pick = b, axis = size_t(k);
            }
        }
        if (pick == boxes.size()) break;
        std::vector<Entry>& box = boxes[pick];
        std::sort(box.begin(), box.end(), [&](const Entry& a, const Entry& b) { return channel(a.color, int(axis)) < channel(b.color, int(axis)); });
        u64 total = 0, run = 0;
        for (const Entry& e : box) total += e.count;
        size_t cut = 1;
        for (; cut < box.size(); ++cut) {
            run += box[cut - 1].count;
            if (run * 2 >= total) break;
        }
        cut = std::clamp<size_t>(cut, 1, box.size() - 1);
        std::vector<Entry> second(box.begin() + std::ptrdiff_t(cut), box.end());
        box.resize(cut);
        boxes.push_back(std::move(second));
    }
    auto mean = [](const std::vector<const Entry*>& es) {
        u64 sum[4] = {}, w = 0;
        for (const Entry* e : es) {
            for (int k = 0; k < 4; ++k) sum[k] += u64(channel(e->color, k)) * e->count;
            w += e->count;
        }
        u32 c = 0;
        for (int k = 0; k < 4; ++k) c |= u32(w ? (sum[k] + w / 2) / w : 0) << (8 * k);
        return c;
    };
    std::vector<u32> palette;
    for (const std::vector<Entry>& box : boxes) {
        std::vector<const Entry*> es;
        for (const Entry& e : box) es.push_back(&e);
        palette.push_back(mean(es));
    }
    // Refined: each color to its nearest, each palette color the mean of its own.
    for (int pass = 0; pass < 4; ++pass) {
        std::vector<std::vector<const Entry*>> mine(palette.size());
        for (const Entry& e : all) {
            size_t best = 0;
            u32 d = ~0u;
            for (size_t k = 0; k < palette.size(); ++k)
                if (const u32 x = distance(e.color, palette[k]); x < d) d = x, best = k;
            mine[best].push_back(&e);
        }
        for (size_t k = 0; k < palette.size(); ++k)
            if (!mine[k].empty()) palette[k] = mean(mine[k]);
    }
    return palette;
}

u32 ps2_side(u32 side) {
    u32 p = 1;
    while (p * 2 <= side && p < kMaxSide) p *= 2;
    return p;
}

Bytes edit_texture_set(ByteSpan set, u32 blob, const scene::Model& model) {
    if (!Tex1::is_tex1(set)) return Bytes(set.begin(), set.end());
    const std::string prefix = "set" + std::to_string(blob) + "_";
    std::vector<scene::Texture> decoded;
    gtm1::decode_texture_set(set, decoded, prefix, 0, nullptr, false);
    std::map<std::string, const scene::Texture*> by_name;
    for (const scene::Texture& t : model.textures)
        if (t.name.rfind(prefix, 0) == 0) by_name.emplace(t.name, &t);
    tex1::Source s = tex1::source_of(set);
    bool changed = false;
    for (size_t r = 0; r < s.textures.size() && r < decoded.size(); ++r) {
        auto it = by_name.find(decoded[r].name);
        if (it == by_name.end()) continue;
        const scene::Texture& pic = *it->second;
        if (pic.width == decoded[r].width && pic.height == decoded[r].height && pic.rgba == decoded[r].rgba) continue;
        if (pic.width == 0 || pic.height == 0 || pic.rgba.size() != size_t(pic.width) * pic.height) continue;
        encode_texture(s.textures[r], s, pic.rgba.vec(), pic.width, pic.height, ps2_side(pic.width), ps2_side(pic.height), true);
        changed = true;
    }
    if (!changed) return Bytes(set.begin(), set.end());
    drop_unused_palettes(s);
    for (tex1::Texture& t : s.textures) t.place.reset();
    return tex1::write_tex1(s);
}

} // namespace gt3r::course
