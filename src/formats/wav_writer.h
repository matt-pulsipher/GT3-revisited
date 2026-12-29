#pragma once

// A WAV file written as it goes (ours: the video export's sound beside its PNG frames): 16-bit
// PCM, its header's sizes put right when it closes (also on destruction), so a stopped export
// still leaves a whole file of the sound so far.

#include "base/bytes.h"

#include <string>

struct SDL_IOStream;

namespace gt3r {

// The 44-byte header of a 16-bit PCM WAV file with `bytes` of samples (its sizes held to their 32 bits).
void wav_header(u8* h, u32 rate, u32 channels, u64 bytes);

class WavWriter {
public:
    bool open(const std::string& path, u32 rate, u32 channels);
    bool write(const s16* samples, size_t count); // interleaved samples
    bool close();
    ~WavWriter() { close(); }
    bool is_open() const { return io_ != nullptr; }
    u64 frames() const { return channels_ ? bytes_ / (2 * channels_) : 0; }

private:
    SDL_IOStream* io_ = nullptr;
    u32 rate_ = 0, channels_ = 0;
    u64 bytes_ = 0;
    bool failed_ = false;
};

} // namespace gt3r
