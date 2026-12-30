#pragma once

#include "base/bytes.h"

#include <memory>
#include <string>
#include <vector>

namespace gt3r {

// Encodes RGBA8 pixels (memory order R,G,B,A) as a PNG file.
Bytes encode_png(u32 width, u32 height, const std::vector<u32>& rgba);
// GTCRS1 package identity includes the compressed bytes. Use its pinned encoder.
Bytes encode_course_png(u32 width, u32 height, const std::vector<u32>& rgba);
// Ours (the video export's frames): RGBA8 pixels as an opaque RGB PNG (alpha dropped), each row
// filtered by Sub (the difference from the pixel to its left) and deflated at zlib `level`: quick
// to write, and smaller than encode_png's.
Bytes encode_png_rgb(u32 width, u32 height, const std::vector<u32>& rgba, int level = 1);

// The same file as encode_png_rgb's, byte for byte, made in two steps and in memory kept from one picture to the next.
class RgbPngEncoder {
public:
    // The memory it holds for a picture of this size, at most.
    static size_t bytes(u32 width, u32 height);
    // Takes the picture; `rgba` is not needed after it. Throws FormatError when it has fewer pixels than its size.
    void take(u32 width, u32 height, const std::vector<u32>& rgba);
    // The PNG of the picture taken: good until the next take.
    ByteSpan encode(int level);

private:
    u32 w_ = 0, h_ = 0;
    Bytes rows_; // filtered
    std::unique_ptr<u8[]> png_;
    size_t png_bytes_ = 0;
};

// Encodes interleaved s16 PCM as a WAV file.
Bytes encode_wav(u32 sample_rate, u32 channels, const std::vector<s16>& pcm);

} // namespace gt3r
