#include "formats/wav_writer.h"

#include "base/file.h"

#include <SDL3/SDL_iostream.h>

#include <algorithm>
#include <cstring>

namespace gt3r {

namespace {

void put32(u8* p, u32 v) {
    for (int i = 0; i < 4; ++i) p[i] = u8(v >> (8 * i));
}
void put16(u8* p, u16 v) { p[0] = u8(v), p[1] = u8(v >> 8); }

} // namespace

void wav_header(u8* h, u32 rate, u32 channels, u64 bytes) {
    const u32 data = u32(std::min<u64>(bytes, 0xFFFFFFFFull - 36));
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + data);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1); // PCM
    put16(h + 22, u16(channels));
    put32(h + 24, rate);
    put32(h + 28, rate * channels * 2);
    put16(h + 32, u16(channels * 2));
    put16(h + 34, 16);
    std::memcpy(h + 36, "data", 4);
    put32(h + 40, data);
}

bool WavWriter::open(const std::string& path, u32 rate, u32 channels) {
    close();
    io_ = host_open_read_write(path);
    if (!io_) return false;
    rate_ = rate, channels_ = channels, bytes_ = 0, failed_ = false;
    u8 h[44];
    wav_header(h, rate_, channels_, 0);
    if (SDL_WriteIO(io_, h, sizeof h) != sizeof h) failed_ = true;
    return !failed_;
}

bool WavWriter::write(const s16* samples, size_t count) {
    if (!io_ || failed_) return false;
    const size_t n = count * sizeof(s16);
    // (little-endian on every platform the game runs on, as the file is)
    if (SDL_WriteIO(io_, samples, n) != n) return !(failed_ = true);
    bytes_ += n;
    return true;
}

bool WavWriter::close() {
    if (!io_) return true;
    u8 h[44];
    wav_header(h, rate_, channels_, bytes_);
    bool ok = !failed_ && SDL_SeekIO(io_, 0, SDL_IO_SEEK_SET) == 0 && SDL_WriteIO(io_, h, sizeof h) == sizeof h;
    ok = SDL_CloseIO(io_) && ok;
    io_ = nullptr;
    return ok;
}

} // namespace gt3r
