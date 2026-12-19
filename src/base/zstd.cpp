#include "base/zstd.h"

#include <zstd.h>

namespace gt3r {

Bytes inflate_zstd(ByteSpan src, size_t expected_size) {
    Bytes out(expected_size + 1); // one spare byte: exact output is resized below, and empty input still has a buffer
    const size_t produced = ZSTD_decompress(out.data(), expected_size, src.data(), src.size());
    if (ZSTD_isError(produced) || produced != expected_size) throw FormatError("zstd inflate failed or size mismatch");
    out.resize(expected_size);
    return out;
}

Bytes deflate_zstd(ByteSpan src, int level) {
    const size_t bound = ZSTD_compressBound(src.size());
    Bytes out(bound);
    const size_t stored = ZSTD_compress(out.data(), out.size(), src.data(), src.size(), level);
    if (ZSTD_isError(stored)) throw FormatError("zstd deflate failed");
    out.resize(stored);
    return out;
}

} // namespace gt3r
