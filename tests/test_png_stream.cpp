// The video export's frames (formats/png_stream.h, encode_png_rgb): opaque RGB PNGs that decode
// to the picture, written back to back into segment files that read as the frames in order.

#include "test_framework.h"

#include "base/file.h"
#include "formats/png_reader.h"
#include "formats/png_stream.h"
#include "formats/png_writer.h"

#include <filesystem>

using namespace gt3r;

namespace {

std::vector<u32> picture(u32 w, u32 h, u32 seed) {
    std::vector<u32> px(size_t(w) * h);
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            const u32 r = (x * 7 + seed) & 0xFF, g = (y * 13 + seed * 3) & 0xFF, b = (x * y + seed) & 0xFF;
            px[size_t(y) * w + x] = r | g << 8 | b << 16 | 0x40u << 24; // (an alpha the frame drops)
        }
    return px;
}

// The PNG files in a stream, one after another: each runs to the end of its IEND chunk.
std::vector<Bytes> split_pngs(const Bytes& s) {
    std::vector<Bytes> out;
    size_t at = 0;
    while (at + 8 <= s.size()) {
        size_t p = at + 8;
        for (;;) {
            if (p + 12 > s.size()) return out;
            const u32 len = u32(s[p]) << 24 | u32(s[p + 1]) << 16 | u32(s[p + 2]) << 8 | s[p + 3];
            const bool end = std::memcmp(&s[p + 4], "IEND", 4) == 0;
            p += 12 + len;
            if (end) break;
        }
        out.emplace_back(s.begin() + std::ptrdiff_t(at), s.begin() + std::ptrdiff_t(p));
        at = p;
    }
    return out;
}

} // namespace

TEST(png_rgb_frame_round_trip) {
    const std::vector<u32> px = picture(37, 21, 5);
    const Bytes png = encode_png_rgb(37, 21, px);
    const PngImage img = decode_png(png);
    CHECK(img.width == 37 && img.height == 21);
    bool same = true;
    for (size_t i = 0; i < px.size(); ++i) same &= img.rgba[i] == ((px[i] & 0xFFFFFFu) | 0xFF000000u);
    CHECK(same); // (opaque: the alpha dropped)
}

TEST(png_stream_segments) {
    const std::string dir = (std::filesystem::temp_directory_path() / "gt3r-png-stream-test").string();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    {
        PngStreamWriter w;
        CHECK(w.start(dir, 4)); // 4 frames a file: 10 frames make 3 files
        for (u32 i = 0; i < 10; ++i) CHECK(w.push(16, 9, picture(16, 9, i)));
        w.finish();
        CHECK(w.frames_written() == 10);
        CHECK(w.files() == 3);
        CHECK(!w.error());
        CHECK(!w.push(16, 9, picture(16, 9, 0))); // (finished)
    }
    std::vector<Bytes> frames;
    for (u32 f = 0; f < 3; ++f) {
        const std::optional<Bytes> s = read_host_file(dir + "/" + PngStreamWriter::segment_name(f));
        CHECK(s.has_value());
        if (!s) continue;
        const std::vector<Bytes> in_file = split_pngs(*s);
        CHECK(in_file.size() == (f < 2 ? 4u : 2u));
        frames.insert(frames.end(), in_file.begin(), in_file.end());
    }
    CHECK(frames.size() == 10);
    for (u32 i = 0; i < frames.size(); ++i) { // in order, each its own picture
        const PngImage img = decode_png(frames[i]);
        const std::vector<u32> want = picture(16, 9, i);
        CHECK(img.width == 16 && img.height == 9 && img.rgba[5] == ((want[5] & 0xFFFFFFu) | 0xFF000000u));
    }
    CHECK(PngStreamWriter::segment_name(12) == "frames-012.pngs");
    std::filesystem::remove_all(dir, ec);
}
