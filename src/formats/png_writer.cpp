#include "formats/png_writer.h"

#include "base/gzip.h"

#include <zlib.h>

#include <algorithm>

namespace gt3r {

namespace {

void put32be(Bytes& b, u32 v) {
    b.push_back(u8(v >> 24));
    b.push_back(u8(v >> 16));
    b.push_back(u8(v >> 8));
    b.push_back(u8(v));
}
void put32le(Bytes& b, u32 v) {
    for (int i = 0; i < 4; ++i) b.push_back(u8(v >> (8 * i)));
}
void put16le(Bytes& b, u16 v) {
    b.push_back(u8(v));
    b.push_back(u8(v >> 8));
}

void chunk(Bytes& out, const char* type, const Bytes& data) {
    put32be(out, u32(data.size()));
    size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32be(out, u32(crc32(0, out.data() + start, uInt(out.size() - start))));
}

} // namespace

namespace {

size_t rgb_rows_bytes(u32 width, u32 height) { return size_t(height) * (size_t(width) * 3 + 1); }

constexpr size_t kBeforeData = 8 + 25 + 8; // the signature, the IHDR chunk, the IDAT chunk's length and type
constexpr size_t kAfterData = 4 + 12;      // its CRC, the IEND chunk

void put(u8*& at, const Bytes& b) { at = std::copy(b.begin(), b.end(), at); }

} // namespace

size_t RgbPngEncoder::bytes(u32 width, u32 height) {
    const size_t rows = rgb_rows_bytes(width, height);
    return rows + kBeforeData + compressBound(uLong(rows)) + kAfterData;
}

void RgbPngEncoder::take(u32 width, u32 height, const std::vector<u32>& rgba) {
    if (rgba.size() < size_t(width) * height) throw FormatError("a picture smaller than its size");
    w_ = width, h_ = height;
    rows_.resize(rgb_rows_bytes(width, height));
    u8* o = rows_.data();
    for (u32 y = 0; y < height; ++y) {
        *o++ = 1; // filter: Sub
        const u8* row = reinterpret_cast<const u8*>(rgba.data() + size_t(y) * width);
        u8 left[3] = {0, 0, 0};
        for (u32 x = 0; x < width; ++x, row += 4)
            for (int c = 0; c < 3; ++c) *o++ = u8(row[c] - left[c]), left[c] = row[c];
    }
}

ByteSpan RgbPngEncoder::encode(int level) {
    uLongf size = compressBound(uLong(rows_.size()));
    if (const size_t need = kBeforeData + size + kAfterData; need > png_bytes_) {
        png_.reset(), png_bytes_ = 0; // (the old one first: never both)
        png_.reset(new u8[need]); // (not cleared: only what is written takes memory)
        png_bytes_ = need;
    }
    u8* const data = png_.get() + kBeforeData;
    if (compress2(data, &size, rows_.data(), uLong(rows_.size()), level) != Z_OK) throw FormatError("deflate failed");
    Bytes head = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Bytes ihdr;
    put32be(ihdr, w_);
    put32be(ihdr, h_);
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0}); // 8-bit RGB
    chunk(head, "IHDR", ihdr);
    put32be(head, u32(size));
    head.insert(head.end(), {'I', 'D', 'A', 'T'});
    u8* at = png_.get();
    put(at, head);
    at += size;
    Bytes tail;
    put32be(tail, u32(crc32(0, data - 4, uInt(size + 4)))); // (the type and the data)
    chunk(tail, "IEND", {});
    put(at, tail);
    return {png_.get(), size_t(at - png_.get())};
}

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
    Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Bytes ihdr;
    put32be(ihdr, width);
    put32be(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0}); // 8-bit RGB
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", deflate_zlib(raw, level));
    chunk(out, "IEND", {});
    return out;
}

Bytes encode_png(u32 width, u32 height, const std::vector<u32>& rgba) {
    Bytes raw;
    raw.reserve(size_t(height) * (width * 4 + 1));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0); // filter: none
        const u8* row = reinterpret_cast<const u8*>(rgba.data() + size_t(y) * width);
        raw.insert(raw.end(), row, row + size_t(width) * 4);
    }
    Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Bytes ihdr;
    put32be(ihdr, width);
    put32be(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0}); // 8-bit RGBA
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", deflate_zlib(raw));
    chunk(out, "IEND", {});
    return out;
}

Bytes encode_wav(u32 sample_rate, u32 channels, const std::vector<s16>& pcm) {
    Bytes out;
    u32 data_bytes = u32(pcm.size() * 2);
    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    put32le(out, 36 + data_bytes);
    out.insert(out.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32le(out, 16);
    put16le(out, 1);
    put16le(out, u16(channels));
    put32le(out, sample_rate);
    put32le(out, sample_rate * channels * 2);
    put16le(out, u16(channels * 2));
    put16le(out, 16);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    put32le(out, data_bytes);
    const u8* p = reinterpret_cast<const u8*>(pcm.data());
    out.insert(out.end(), p, p + data_bytes);
    return out;
}

} // namespace gt3r
