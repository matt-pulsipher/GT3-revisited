#pragma once

#include "base/bytes.h"

namespace gt3r {

// Raw DEFLATE stream (no zlib/gzip header). Used by CORE.GT3.
Bytes inflate_raw(ByteSpan src, size_t expected_size);

// gzip member (RFC 1952). Used by compressed GT3.VOL entries.
Bytes inflate_gzip(ByteSpan src, size_t expected_size);

// zlib-wrapped deflate (RFC 1950). Used by suspend-checkpoint chunks.
Bytes inflate_zlib(ByteSpan src, size_t expected_size);

// zlib-wrapped deflate, for writing PNGs (`level` zlib's 1 fastest .. 9 smallest).
Bytes deflate_zlib(ByteSpan src, int level = 6);

// The GTCRS1 encoder has its own pinned zlib when the system supplies another.
Bytes deflate_course_png(ByteSpan src);

} // namespace gt3r
