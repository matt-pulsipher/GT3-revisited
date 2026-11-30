// The video export's sound beside PNG frames (formats/wav_writer.h): a 16-bit PCM WAV whose
// header gives the sizes of what was written.

#include "test_framework.h"

#include "formats/wav_writer.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

using namespace gt3r;

TEST(wav_writer_header_and_data) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "gt3r_test_wav_writer.wav";
    std::vector<s16> a(800 * 2), b(1600 * 2);
    for (size_t i = 0; i < a.size(); ++i) a[i] = s16(i * 7);
    for (size_t i = 0; i < b.size(); ++i) b[i] = s16(-int(i));
    {
        WavWriter w;
        CHECK(w.open(path.string(), 48000, 2));
        CHECK(w.write(a.data(), a.size()));
        CHECK(w.write(b.data(), b.size()));
        CHECK(w.frames() == 2400);
        CHECK(w.close());
    }
    std::ifstream f(path, std::ios::binary);
    const std::vector<u8> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::filesystem::remove(path);
    auto u32_at = [&](size_t o) { return u32(d[o]) | u32(d[o + 1]) << 8 | u32(d[o + 2]) << 16 | u32(d[o + 3]) << 24; };
    const size_t bytes = (a.size() + b.size()) * 2;
    CHECK(d.size() == 44 + bytes);
    CHECK(std::memcmp(d.data(), "RIFF", 4) == 0 && std::memcmp(d.data() + 8, "WAVE", 4) == 0);
    CHECK(u32_at(4) == 36 + bytes);
    CHECK(u32_at(24) == 48000);
    CHECK(u32_at(40) == bytes);
    s16 first = 0, last = 0;
    std::memcpy(&first, d.data() + 44 + 2, 2);
    std::memcpy(&last, d.data() + d.size() - 2, 2);
    CHECK(first == 7 && last == s16(-int(b.size() - 1)));
}
