// The video export's frames (formats/png_stream.h, encode_png_rgb): opaque RGB PNGs that decode
// to the picture, written back to back into segment files that read as the frames in order.

#include "test_framework.h"

#include "base/file.h"
#include "formats/png_reader.h"
#include "formats/png_stream.h"
#include "formats/png_writer.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <thread>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

using namespace gt3r;
using namespace std::chrono_literals;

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

// Pixels no filter or compression makes smaller: the slowest picture of its size to encode.
std::vector<u32> noise(u32 w, u32 h, u32 seed) {
    std::vector<u32> px(size_t(w) * h);
    for (u32& p : px) seed = seed * 1664525u + 1013904223u, p = seed ^ seed >> 15;
    return px;
}

// An empty folder for one test.
std::string folder(const char* name) {
    const std::filesystem::path d = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(d);
    std::filesystem::create_directories(d);
    return d.generic_string();
}

// The segment files of `frames` written one after another by encode_png_rgb.
std::vector<Bytes> segments_of(const std::vector<std::vector<u32>>& frames, u32 w, u32 h, u32 per_file) {
    std::vector<Bytes> out;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (i % per_file == 0) out.emplace_back();
        const Bytes png = encode_png_rgb(w, h, frames[i]);
        out.back().insert(out.back().end(), png.begin(), png.end());
    }
    return out;
}

bool same_files(const std::string& dir, const std::vector<Bytes>& want) {
    for (size_t i = 0; i < want.size(); ++i) {
        const std::optional<Bytes> b = read_host_file(dir + "/" + PngStreamWriter::segment_name(u32(i)));
        if (!b || *b != want[i]) return false;
    }
    return host_dir_entries(dir).size() == want.size();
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

// Slow frames among quick ones, so encoders finish out of order: the files are those of one encoder, byte for byte.
TEST(png_stream_keeps_the_order_of_the_frames) {
    const std::string dir = folder("gt3r_png_stream_order");
    constexpr u32 kW = 320, kH = 180;
    std::vector<std::vector<u32>> frames;
    for (u32 i = 0; i < 40; ++i) frames.push_back(i % 5 ? std::vector<u32>(size_t(kW) * kH, i * 0x010305u) : noise(kW, kH, i));
    const std::vector<Bytes> want = segments_of(frames, kW, kH, 7);
    for (unsigned encoders : {1u, 2u, 4u, 9u}) {
        std::filesystem::remove_all(dir);
        PngStreamWriter w;
        CHECK(w.start(dir, 7, 1, encoders));
        CHECK(w.encoders() == 0); // (none before a frame)
        for (const std::vector<u32>& f : frames) {
            std::vector<u32> px = w.frame_buffer(); // (an earlier frame's: its size, overwritten)
            px = f;
            CHECK(w.push(kW, kH, std::move(px)));
            CHECK(w.encoders() == encoders);
        }
        w.finish();
        CHECK(w.encoders() == 0 && w.bytes() == 0);
        CHECK(w.frames_written() == frames.size() && w.files() == want.size() && !w.error());
        CHECK(same_files(dir, want));
    }
    // Started and stopped with no frame: no file. Ended by its destructor: every frame is there.
    std::filesystem::remove_all(dir);
    {
        PngStreamWriter w;
        CHECK(w.start(dir, 7, 1, 4));
        w.finish();
        CHECK(host_dir_entries(dir).empty());
        CHECK(w.start(dir, 7, 1, 4));
        for (const std::vector<u32>& f : frames) CHECK(w.push(kW, kH, f));
    }
    CHECK(same_files(dir, want));
    std::filesystem::remove_all(dir);
}

TEST(png_stream_encoders_fit_the_device_and_the_memory) {
    CHECK(PngStreamWriter::encoders_for(0, 16384) == 1); // (cores not known)
    CHECK(PngStreamWriter::encoders_for(4, 16384) == 1);
    CHECK(PngStreamWriter::encoders_for(6, 16384) == 3);
    CHECK(PngStreamWriter::encoders_for(8, 6144) == 4);
    CHECK(PngStreamWriter::encoders_for(32, 65536) == 4);
    CHECK(PngStreamWriter::encoders_for(8, 6143) == 1);
    CHECK(PngStreamWriter::encoders_for(8, 0) == 1); // (memory not known)
    const std::string dir = folder("gt3r_png_stream_memory");
    constexpr u32 kW = 320, kH = 180;
    constexpr size_t kFrame = size_t(kW) * kH * 4;
    const size_t encoder = RgbPngEncoder::bytes(kW, kH);
    struct Case {
        size_t max_bytes;
        unsigned encoders;
        size_t frames; // waiting at most
    };
    for (const Case& c : {Case{4 * encoder + 3 * kFrame, 4, 3}, Case{4 * encoder + 2 * kFrame, 4, 2}, Case{4 * encoder + kFrame, 4, 1},
                          Case{4 * encoder + kFrame - 1, 3, 2}, Case{encoder, 1, 3}, Case{0, 1, 3}}) {
        PngStreamWriter w;
        CHECK(w.start(dir, 600, 1, 4, c.max_bytes));
        size_t peak = 0;
        for (u32 i = 0; i < 24; ++i) {
            CHECK(w.push(kW, kH, noise(kW, kH, i)));
            peak = std::max(peak, w.bytes());
        }
        CHECK(w.encoders() == c.encoders);
        CHECK(peak <= c.encoders * encoder + c.frames * kFrame);
        CHECK(c.encoders == 1 || peak <= c.max_bytes);
        w.finish();
        CHECK(w.frames_written() == 24 && !w.error());
    }
    // 3840 x 2160: every encoder, two frames waiting.
    const size_t uhd = size_t(3840) * 2160 * 4;
    CHECK(PngStreamWriter::kEncoders * RgbPngEncoder::bytes(3840, 2160) + 2 * uhd <= PngStreamWriter::kMaxBytes);
    std::filesystem::remove_all(dir);
}

// A file that cannot be made, a frame that cannot be encoded: the frames before it stay, none comes after it.
TEST(png_stream_stops_at_a_failure) {
    const std::string dir = folder("gt3r_png_stream_fail");
    constexpr u32 kW = 160, kH = 90;
    std::vector<std::vector<u32>> frames;
    for (u32 i = 0; i < 5; ++i) frames.push_back(noise(kW, kH, i));
    const std::vector<Bytes> want = segments_of(frames, kW, kH, 5);
    for (const bool blocked : {true, false}) {
        for (unsigned encoders : {1u, 4u}) {
            std::filesystem::remove_all(dir);
            if (blocked) std::filesystem::create_directories(dir + "/" + PngStreamWriter::segment_name(1)); // (a folder has its name)
            PngStreamWriter w;
            CHECK(w.start(dir, 5, 1, encoders));
            for (u32 i = 0; i < 5; ++i) CHECK(w.push(kW, kH, frames[i]));
            bool refused = false;
            for (u32 i = 0; i < 50 && !refused; ++i) refused = !w.push(kW, kH, blocked ? noise(kW, kH, i) : std::vector<u32>(3));
            CHECK(refused); // (a push that waits is let go)
            w.finish();
            CHECK(w.error() && w.frames_written() == 5 && w.files() == 1);
            const std::optional<Bytes> first = read_host_file(dir + "/" + PngStreamWriter::segment_name(0));
            CHECK(first && *first == want[0]);
            // It starts again.
            std::filesystem::remove_all(dir);
            CHECK(w.start(dir, 5, 1, encoders));
            for (const std::vector<u32>& f : frames) CHECK(w.push(kW, kH, f));
            w.finish();
            CHECK(!w.error() && same_files(dir, want));
        }
    }
    std::filesystem::remove_all(dir);
}

#if !defined(_WIN32)
// The file is a pipe nobody reads yet (a disk that stands still): the frames fill their room and the next push waits; all are
// written once it goes on.
TEST(png_stream_waits_for_a_slow_disk) {
    const std::string dir = folder("gt3r_png_stream_slow");
    constexpr u32 kW = 320, kH = 180;
    const std::string pipe = dir + "/" + PngStreamWriter::segment_name(0);
    CHECK(mkfifo(pipe.c_str(), 0600) == 0);
    std::vector<std::vector<u32>> frames;
    for (u32 i = 0; i < 9; ++i) frames.push_back(noise(kW, kH, i));
    const size_t limit = 4 * RgbPngEncoder::bytes(kW, kH) + 2 * size_t(kW) * kH * 4;
    PngStreamWriter w;
    CHECK(w.start(dir, 600, 1, 4, limit));
    for (u32 i = 0; i < 6; ++i) CHECK(w.push(kW, kH, frames[i])); // (four with the encoders, two waiting)
    std::future<bool> more = std::async(std::launch::async, [&] {
        bool ok = true;
        for (u32 i = 6; i < 9; ++i) ok &= w.push(kW, kH, frames[i]);
        w.finish();
        return ok;
    });
    CHECK(more.wait_for(100ms) == std::future_status::timeout);
    CHECK(w.frames_written() == 0 && w.bytes() == limit);
    const std::optional<Bytes> got = read_host_file(pipe);
    CHECK(more.get());
    CHECK(got && *got == segments_of(frames, kW, kH, 600)[0]);
    CHECK(w.frames_written() == 9 && !w.error());
    std::filesystem::remove_all(dir);
}
#endif
