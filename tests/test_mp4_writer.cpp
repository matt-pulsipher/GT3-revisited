// The video export's MP4 frames (formats/mp4_writer.h): RGBA to NV12 at BT.709 limited range,
// and the bitrate it asks for.

#include "test_framework.h"

#include "formats/mp4_writer.h"

#include <cstdlib>

using namespace gt3r;

namespace {
u32 rgb(u32 r, u32 g, u32 b) { return r | g << 8 | b << 16 | 0xFFu << 24; }
bool near(int a, int b) { return std::abs(a - b) <= 1; }
} // namespace

TEST(mp4_nv12_levels) {
    // Black, white, a grey, and pure red, green, blue as 2 x 2 blocks (their own chroma each).
    const u32 colours[] = {rgb(0, 0, 0), rgb(255, 255, 255), rgb(128, 128, 128), rgb(255, 0, 0), rgb(0, 255, 0), rgb(0, 0, 255)};
    // Y, Cb, Cr (BT.709, limited range).
    const int want[][3] = {{16, 128, 128}, {235, 128, 128}, {126, 128, 128}, {63, 102, 240}, {173, 42, 26}, {32, 240, 118}};
    const u32 n = u32(std::size(colours)), w = 2 * n, h = 2;
    std::vector<u32> px(size_t(w) * h);
    for (u32 i = 0; i < n; ++i)
        for (u32 y = 0; y < 2; ++y)
            for (u32 x = 0; x < 2; ++x) px[size_t(y) * w + 2 * i + x] = colours[i];
    std::vector<u8> nv12(size_t(w) * h * 3 / 2);
    rgba_to_nv12(w, h, px.data(), nv12.data());
    for (u32 i = 0; i < n; ++i) {
        CHECK(near(nv12[2 * i], want[i][0]));
        CHECK(near(nv12[w + 2 * i + 1], want[i][0]));
        CHECK(near(nv12[size_t(w) * h + 2 * i], want[i][1]));
        CHECK(near(nv12[size_t(w) * h + 2 * i + 1], want[i][2]));
    }
}

TEST(mp4_bitrate_range) {
    CHECK(mp4_bitrate(1920, 1080, 60) > 20'000'000 && mp4_bitrate(1920, 1080, 60) < 40'000'000);
    CHECK(mp4_bitrate(640, 360, 30) == 4'000'000);    // (the floor)
    CHECK(mp4_bitrate(3840, 2160, 60) == 124'416'000); // (a quarter bit a pixel)
    CHECK(mp4_bitrate(7680, 4320, 60) == 150'000'000); // (the ceiling)
}

TEST(mp4_writer_without_encoder) {
    if (Mp4Writer::available()) return; // (Windows: encodes; not run here)
    Mp4Writer w;
    CHECK(!w.start("x.mp4", 64, 64, 60, 4'000'000));
    CHECK(!w.error_text().empty());
    CHECK(!w.push(64, 64, std::vector<u32>(64 * 64)));
}
