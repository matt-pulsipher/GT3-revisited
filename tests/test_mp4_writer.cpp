// The video export's MP4 frames (formats/mp4_writer.h): RGBA to NV12 at BT.709 limited range,
// the bitrate it asks for, and (macOS) a short video with sound encoded and finished.

#include "test_framework.h"

#include "base/file.h"
#include "formats/mp4_writer.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>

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

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && TARGET_OS_OSX
// macOS's encoder (AVAssetWriter): a second of moving colour at 60 fps with a tone, every frame
// written and the file an MP4 (its ftyp box first) that holds both tracks. (Windows and Android
// encode on their own hardware: not run there.)
TEST(mp4_writer_encodes_on_macos) {
    const std::string path = (std::filesystem::temp_directory_path() / "gt3r-mp4-writer-test.mp4").string();
    Mp4Writer w;
    const u32 W = 320, H = 240;
    CHECK(w.start(path, W, H, 60, mp4_bitrate(W, H, 60), true));
    if (!w.error_text().empty()) std::printf("  %s\n", w.error_text().c_str());
    u64 a = 0;
    for (u32 f = 0; f < 60; ++f) {
        std::vector<s16> pcm(800 * 2);
        for (size_t i = 0; i < 800; ++i, ++a)
            pcm[i * 2] = pcm[i * 2 + 1] = s16(8000 * ((a / 55) % 2 ? 1 : -1)); // (a 436 Hz square)
        CHECK(w.push_audio(std::move(pcm)));
        std::vector<u32> px(size_t(W) * H);
        for (u32 y = 0; y < H; ++y)
            for (u32 x = 0; x < W; ++x) px[size_t(y) * W + x] = rgb((x + f * 4) & 0xFF, (y * 2) & 0xFF, (f * 4) & 0xFF);
        CHECK(w.push(W, H, std::move(px)));
    }
    w.finish();
    CHECK(!w.error());
    CHECK(w.frames_written() == 60);
    const std::optional<Bytes> file = read_host_file(path);
    CHECK(file && file->size() > 1000);
    if (file && file->size() > 8) CHECK(std::memcmp(file->data() + 4, "ftyp", 4) == 0);
    auto has = [&](const char* box) {
        return file && std::search(file->begin(), file->end(), box, box + 4) != file->end();
    };
    CHECK(has("avc1")); // (the H.264 track)
    CHECK(has("mp4a")); // (the AAC track)
    std::filesystem::remove(path);
}
#endif
