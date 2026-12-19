#pragma once

#include "base/bytes.h"

namespace gt3r {

// zstd frame (RFC 8878), used by suspend-checkpoint chunks. Decompression must
// produce exactly `expected_size` bytes; malformed frames and trailing data fail.
Bytes inflate_zstd(ByteSpan src, size_t expected_size);

// One-shot zstd compression. `level` is zstd's regular positive compression level.
Bytes deflate_zstd(ByteSpan src, int level = 3);

} // namespace gt3r
