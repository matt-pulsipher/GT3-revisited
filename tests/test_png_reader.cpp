// The PNG decoder (formats/png_reader.h): every colour type, depth and row filter it takes gives the picture's texels,
// and the files it refuses are refused. Synthetic pictures.

#include "test_framework.h"

#include "base/gzip.h"
#include "formats/png_reader.h"

#include <cstdlib>
#include <string>

using namespace gt3r;

namespace {

void chunk(Bytes& out, const char* type, const Bytes& body) {
    for (int k = 3; k >= 0; --k) out.push_back(u8(body.size() >> (8 * k)));
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
    out.insert(out.end(), 4, 0); // (the checksum is not read)
}

struct Png {
    u32 w = 0, h = 0;
    u8 depth = 8, type = 6, interlace = 0;
    Bytes rows; // unfiltered, h of them
    Bytes palette, trns;

    size_t channels() const { return type == 2 ? 3 : type == 4 ? 2 : type == 6 ? 4 : 1; }
    size_t stride() const { return (w * channels() * depth + 7) / 8; }

    // The file, row y filtered by filters[y % size].
    Bytes file(const std::vector<u8>& filters) const {
        const size_t n = stride(), bpp = std::max<size_t>(1, channels() * depth / 8);
        Bytes raw;
        for (size_t y = 0; y < h; ++y) {
            const u8 f = filters[y % filters.size()];
            raw.push_back(f);
            for (size_t x = 0; x < n; ++x) {
                const int a = x >= bpp ? rows[y * n + x - bpp] : 0, b = y ? rows[(y - 1) * n + x] : 0,
                          c = y && x >= bpp ? rows[(y - 1) * n + x - bpp] : 0;
                const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                const int from[5] = {0, a, b, (a + b) / 2, pa <= pb && pa <= pc ? a : pb <= pc ? b : c};
                raw.push_back(u8(rows[y * n + x] - (f < 5 ? from[f] : 0)));
            }
        }
        Bytes out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}, header;
        for (u32 v : {w, h})
            for (int k = 3; k >= 0; --k) header.push_back(u8(v >> (8 * k)));
        header.insert(header.end(), {depth, type, 0, 0, interlace});
        chunk(out, "IHDR", header);
        if (!palette.empty()) chunk(out, "PLTE", palette);
        if (!trns.empty()) chunk(out, "tRNS", trns);
        chunk(out, "IDAT", deflate_zlib(raw, 6));
        chunk(out, "IEND", {});
        return out;
    }

    u32 texel(u32 x, u32 y) const {
        const u8* row = rows.data() + y * stride();
        if (type == 3) {
            const u32 bit = x * depth, at = u32(row[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
            return palette[3 * at] | u32(palette[3 * at + 1]) << 8 | u32(palette[3 * at + 2]) << 16 |
                   (at < trns.size() ? u32(trns[at]) : 255u) << 24;
        }
        const u8* p = row + x * channels();
        const bool grey = type == 0 || type == 4;
        const u32 alpha = type == 4 ? p[1] : type == 6 ? p[3] : 255;
        return p[0] | u32(p[grey ? 0 : 1]) << 8 | u32(p[grey ? 0 : 2]) << 16 | alpha << 24;
    }
};

Png picture(u8 type, u8 depth, u32 w, u32 h) {
    Png p;
    p.w = w, p.h = h, p.type = type, p.depth = depth;
    u32 seed = 1 + type * 16 + depth;
    const auto next = [&] { return u8((seed = seed * 1664525 + 1013904223) >> 24); };
    p.rows.resize(p.stride() * h);
    for (u8& b : p.rows) b = next();
    if (type == 3) {
        p.palette.resize((size_t(3) << depth));
        for (u8& b : p.palette) b = next();
        p.trns.resize((size_t(1) << depth) / 2); // (the other half opaque)
        for (u8& b : p.trns) b = next();
    }
    return p;
}

std::string refusal(const Bytes& file) {
    try {
        decode_png(file);
    } catch (const FormatError& e) {
        return e.what();
    }
    return {};
}

} // namespace

TEST(png_reader_types_and_filters) {
    const u8 kinds[][2] = {{0, 8}, {2, 8}, {3, 1}, {3, 2}, {3, 4}, {3, 8}, {4, 8}, {6, 8}}; // type, depth
    for (const auto& kind : kinds)
        for (u32 w : {1u, 2u, 7u, 33u})
            for (const std::vector<u8>& filters : {std::vector<u8>{0}, {1}, {2}, {3}, {4}, {4, 3, 2, 1, 0}, {0, 4, 1, 3}}) {
                const Png p = picture(kind[0], kind[1], w, 11);
                const PngImage img = decode_png(p.file(filters));
                CHECK(img.width == w && img.height == 11 && img.rgba.size() == w * 11);
                u32 wrong = 0;
                for (u32 y = 0; y < 11; ++y)
                    for (u32 x = 0; x < w; ++x) wrong += img.rgba[y * w + x] != p.texel(x, y);
                CHECK(wrong == 0);
            }
}

TEST(png_reader_refusals) {
    const Png p = picture(6, 8, 5, 4);
    CHECK(refusal(p.file({4})).empty());
    CHECK(refusal(p.file({0, 1, 5})) == "PNG: bad filter");
    Png q = p;
    q.interlace = 1;
    CHECK(refusal(q.file({0})) == "PNG: interlaced images are not supported");
    q = picture(2, 16, 5, 4);
    CHECK(refusal(q.file({0})) == "PNG: only 8-bit images (and 1/2/4-bit palettes) are supported");
    q = picture(3, 4, 5, 4);
    q.palette.resize(3); // (one colour)
    CHECK(refusal(q.file({0})) == "PNG: palette index out of range");
    // The first bad row decides, whichever fault it has.
    q.rows.assign(q.rows.size(), 0);
    CHECK(refusal(q.file({0})).empty());
    q.rows[q.stride()] = 0x10;
    CHECK(refusal(q.file({0, 0, 9, 0})) == "PNG: palette index out of range");
    CHECK(refusal(q.file({0, 9, 0, 0})) == "PNG: bad filter");
    Bytes cut = p.file({0});
    cut.resize(cut.size() / 2);
    CHECK(refusal(cut) == "PNG: truncated chunk");
}
