#include "formats/png_writer.h"

#include "base/gzip.h"
#include "formats/wav_writer.h"

#include <zlib.h>

namespace gt3r {

namespace {

void put32be(Bytes& b, u32 v) {
    b.push_back(u8(v >> 24));
    b.push_back(u8(v >> 16));
    b.push_back(u8(v >> 8));
    b.push_back(u8(v));
}

void chunk(Bytes& out, const char* type, const Bytes& data) {
    put32be(out, u32(data.size()));
    size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32be(out, u32(crc32(0, out.data() + start, uInt(out.size() - start))));
}

// A PNG file of 8-bit samples: colour type 2 (RGB) or 6 (RGBA), its filtered rows deflated in `idat`.
Bytes png_file(u32 width, u32 height, u8 colour_type, const Bytes& idat) {
    Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Bytes ihdr;
    put32be(ihdr, width);
    put32be(ihdr, height);
    ihdr.insert(ihdr.end(), {8, colour_type, 0, 0, 0});
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", idat);
    chunk(out, "IEND", {});
    return out;
}

} // namespace

Bytes encode_png_rgb(u32 width, u32 height, const std::vector<u32>& rgba, int level) {
    Bytes raw(size_t(height) * (size_t(width) * 3 + 1));
    u8* o = raw.data();
    for (u32 y = 0; y < height; ++y) {
        *o++ = 1; // filter: Sub
        const u8* row = reinterpret_cast<const u8*>(rgba.data() + size_t(y) * width);
        u8 left[3] = {0, 0, 0};
        for (u32 x = 0; x < width; ++x, row += 4)
            for (int c = 0; c < 3; ++c) *o++ = u8(row[c] - left[c]), left[c] = row[c];
    }
    return png_file(width, height, 2, deflate_zlib(raw, level));
}

Bytes encode_png(u32 width, u32 height, const std::vector<u32>& rgba) {
    Bytes raw;
    raw.reserve(size_t(height) * (width * 4 + 1));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0); // filter: none
        const u8* row = reinterpret_cast<const u8*>(rgba.data() + size_t(y) * width);
        raw.insert(raw.end(), row, row + size_t(width) * 4);
    }
    return png_file(width, height, 6, deflate_zlib(raw));
}

Bytes encode_wav(u32 sample_rate, u32 channels, const std::vector<s16>& pcm) {
    Bytes out(44);
    wav_header(out.data(), sample_rate, channels, pcm.size() * 2);
    const u8* p = reinterpret_cast<const u8*>(pcm.data());
    out.insert(out.end(), p, p + pcm.size() * 2);
    return out;
}

} // namespace gt3r
