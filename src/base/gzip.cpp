#include "base/gzip.h"

#include <zlib.h>

#include <algorithm>

namespace gt3r {

// The declared size comes from the data. Bound the initial allocation by the compressed input and only
// grow beyond that as the stream fills the output.
static Bytes inflate_with(ByteSpan src, size_t expected_size, int window_bits) {
    // One byte past the expected size: a stream that runs longer fills it, and an empty file (some VOL entries are gzip
    // members of empty files) still gets the non-null buffer zlib needs.
    const size_t initial = std::min(expected_size, src.size() * 4) + 1;
    // When the next doubling would finish, reserve space for it now. This avoids holding two large
    // buffers while copying the first into the second. Still expose only the initial size to zlib.
    Bytes out;
    if (initial <= expected_size && expected_size - initial < initial) out.reserve(expected_size + 1);
    out.resize(initial);
    z_stream zs{};
    if (inflateInit2(&zs, window_bits) != Z_OK) throw FormatError("inflateInit2 failed");
    zs.next_in = const_cast<Bytef*>(src.data());
    zs.avail_in = static_cast<uInt>(src.size());
    size_t produced = 0;
    int rc;
    for (;;) {
        zs.next_out = out.data() + produced;
        zs.avail_out = static_cast<uInt>(out.size() - produced);
        rc = inflate(&zs, Z_FINISH); // Z_BUF_ERROR: out of input, or (buffer full) out of room
        produced = size_t(zs.next_out - out.data());
        if (rc != Z_BUF_ERROR || produced < out.size() || out.size() > expected_size) break;
        out.resize(std::min(expected_size + 1, out.size() * 2));
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END || produced != expected_size) throw FormatError("inflate failed or size mismatch");
    out.resize(expected_size);
    return out;
}

Bytes inflate_raw(ByteSpan src, size_t expected_size) { return inflate_with(src, expected_size, -MAX_WBITS); }

Bytes inflate_gzip(ByteSpan src, size_t expected_size) { return inflate_with(src, expected_size, MAX_WBITS + 16); }

Bytes inflate_zlib(ByteSpan src, size_t expected_size) { return inflate_with(src, expected_size, MAX_WBITS); }

Bytes deflate_zlib(ByteSpan src, int level) {
    uLongf len = compressBound(static_cast<uLong>(src.size()));
    Bytes out(len);
    if (compress2(out.data(), &len, src.data(), static_cast<uLong>(src.size()), level) != Z_OK)
        throw FormatError("deflate failed");
    out.resize(len);
    return out;
}

} // namespace gt3r
