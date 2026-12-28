#include "formats/png_reader.h"

#include "base/gzip.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace gt3r {

namespace {
u32 be32(ByteSpan d, size_t o) { return u32(d[o]) << 24 | u32(d[o + 1]) << 16 | u32(d[o + 2]) << 8 | d[o + 3]; }

// Undoes a row's filter where the row is. `B`: the bytes a pixel takes (what the filters call "left" is B bytes back);
// `up`: the row above, already undone.
template <size_t B>
void unfilter(u8 filter, u8* row, const u8* up, size_t n) {
    const size_t first = std::min(B, n); // (the first pixel has none to its left)
    switch (filter) {
    case 0: break;
    case 1:
        for (size_t x = first; x < n; ++x) row[x] = u8(row[x] + row[x - B]);
        break;
    case 2:
        for (size_t x = 0; x < n; ++x) row[x] = u8(row[x] + up[x]);
        break;
    case 3:
        for (size_t x = 0; x < first; ++x) row[x] = u8(row[x] + up[x] / 2);
        for (size_t x = first; x < n; ++x) row[x] = u8(row[x] + (row[x - B] + up[x]) / 2);
        break;
    case 4: { // Paeth: whichever of left, up and up-left is nearest to left + up - up-left, in that order
        int left[B] = {}, corner[B] = {};
        for (size_t x = 0; x < n; x += B) // (a row is whole pixels)
            for (size_t k = 0; k < B; ++k) {
                const int above = up[x + k], pa = std::abs(above - corner[k]), pb = std::abs(left[k] - corner[k]),
                          pc = std::abs(left[k] + above - 2 * corner[k]);
                const int up_or_corner = pb <= pc ? above : corner[k];
                left[k] = row[x + k] = u8(row[x + k] + (pa <= pb && pa <= pc ? left[k] : up_or_corner));
                corner[k] = above;
            }
        break;
    }
    default: throw FormatError("PNG: bad filter");
    }
}

u32 rgba8(u32 r, u32 g, u32 b, u32 a) { return r | g << 8 | b << 16 | a << 24; }
} // namespace

PngImage decode_png(ByteSpan d, u32 max_dim) {
    return decode_png(d, max_dim, u64(max_dim) * max_dim);
}

PngImage decode_png(ByteSpan d, u32 max_dim, u64 max_pixels) {
    static const u8 kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (d.size() < 33 || std::memcmp(d.data(), kSig, 8) != 0) throw FormatError("PNG: bad signature");
    u32 w = 0, h = 0;
    int depth = 0, ctype = 0, interlace = 0;
    Bytes idat, palette;
    std::vector<u8> trns;
    for (size_t o = 8; o + 12 <= d.size();) {
        u32 len = be32(d, o);
        if (o + 12 + len > d.size()) throw FormatError("PNG: truncated chunk");
        const char* type = reinterpret_cast<const char*>(d.data() + o + 4);
        ByteSpan body = d.subspan(o + 8, len);
        if (!std::memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(body, 0), h = be32(body, 4);
            depth = body[8], ctype = body[9], interlace = body[12];
        } else if (!std::memcmp(type, "PLTE", 4)) {
            palette.assign(body.begin(), body.end());
        } else if (!std::memcmp(type, "tRNS", 4)) {
            trns.assign(body.begin(), body.end());
        } else if (!std::memcmp(type, "IDAT", 4)) {
            idat.insert(idat.end(), body.begin(), body.end());
        } else if (!std::memcmp(type, "IEND", 4)) {
            break;
        }
        o += 12 + len;
    }
    if (!w || !h || w > max_dim || h > max_dim || u64(w) * h > max_pixels) throw FormatError("PNG: bad size");
    if (interlace) throw FormatError("PNG: interlaced images are not supported");
    int channels = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!channels) throw FormatError("PNG: unknown colour type");
    if (depth != 8 && !(ctype == 3 && (depth == 1 || depth == 2 || depth == 4)))
        throw FormatError("PNG: only 8-bit images (and 1/2/4-bit palettes) are supported");
    if (idat.size() < 2) throw FormatError("PNG: no image data");
    const size_t stride = (size_t(w) * channels * depth + 7) / 8, bpp = std::max<size_t>(1, size_t(channels) * depth / 8);
    Bytes raw = inflate_raw(ByteSpan(idat).subspan(2), (stride + 1) * h); // skip the zlib header
    Bytes().swap(idat); // (a large picture's is tens of megabytes)
    PngImage img;
    img.width = w, img.height = h;
    img.rgba.resize(size_t(w) * h);
    const Bytes above_first(stride, 0);
    const u8* up = above_first.data();
    for (u32 y = 0; y < h; ++y) {
        u8* row = raw.data() + y * (stride + 1) + 1;
        const u8 filter = row[-1];
        switch (bpp) {
        case 1: unfilter<1>(filter, row, up, stride); break;
        case 2: unfilter<2>(filter, row, up, stride); break;
        case 3: unfilter<3>(filter, row, up, stride); break;
        default: unfilter<4>(filter, row, up, stride); break;
        }
        up = row;
        u32* out = img.rgba.data() + size_t(y) * w;
        switch (ctype) {
        case 0:
            for (u32 x = 0; x < w; ++x) out[x] = rgba8(row[x], row[x], row[x], 255);
            break;
        case 2:
            for (u32 x = 0; x < w; ++x) out[x] = rgba8(row[3 * x], row[3 * x + 1], row[3 * x + 2], 255);
            break;
        case 3:
            for (u32 x = 0; x < w; ++x) {
                const u32 per = 8 / u32(depth), shift = (per - 1 - x % per) * u32(depth);
                const size_t idx = (row[x / per] >> shift) & ((1u << depth) - 1);
                if (idx * 3 + 2 >= palette.size()) throw FormatError("PNG: palette index out of range");
                out[x] = rgba8(palette[idx * 3], palette[idx * 3 + 1], palette[idx * 3 + 2], idx < trns.size() ? trns[idx] : 255);
            }
            break;
        case 4:
            for (u32 x = 0; x < w; ++x) out[x] = rgba8(row[2 * x], row[2 * x], row[2 * x], row[2 * x + 1]);
            break;
        default:
            for (u32 x = 0; x < w; ++x) out[x] = rgba8(row[4 * x], row[4 * x + 1], row[4 * x + 2], row[4 * x + 3]);
        }
    }
    return img;
}

std::optional<std::pair<u32, u32>> png_size(ByteSpan d) {
    static const u8 kPng[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (d.size() < 24 || std::memcmp(d.data(), kPng, 8) != 0 || std::memcmp(d.data() + 12, "IHDR", 4) != 0) return std::nullopt;
    auto be = [&](size_t o) { return u32(d[o]) << 24 | u32(d[o + 1]) << 16 | u32(d[o + 2]) << 8 | d[o + 3]; };
    return std::make_pair(be(16), be(20));
}

} // namespace gt3r
