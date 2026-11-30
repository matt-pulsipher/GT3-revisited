#pragma once

#include "base/bytes.h"

#include <string>
#include <vector>

namespace gt3r {

// Encodes RGBA8 pixels (memory order R,G,B,A) as a PNG file.
Bytes encode_png(u32 width, u32 height, const std::vector<u32>& rgba);
// Ours (the video export's frames): RGBA8 pixels as an opaque RGB PNG (alpha dropped), each row
// filtered by Sub (the difference from the pixel to its left) and deflated at zlib `level`: quick
// to write, and smaller than encode_png's.
Bytes encode_png_rgb(u32 width, u32 height, const std::vector<u32>& rgba, int level = 1);

// Encodes interleaved s16 PCM as a WAV file.
Bytes encode_wav(u32 sample_rate, u32 channels, const std::vector<s16>& pcm);

} // namespace gt3r
