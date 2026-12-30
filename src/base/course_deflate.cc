// Compiled with the pinned encoder, separate from the engine's system zlib.
#include "base/gzip.h"

#include <zlib.h>

namespace gt3r {

Bytes deflate_course_png(ByteSpan src) {
    const auto size = static_cast<uLong>(src.size());
    uLongf len = compressBound(size);
    Bytes out(len);
    if (compress2(out.data(), &len, src.data(), size, 6) != Z_OK) throw FormatError("course PNG deflate failed");
    out.resize(len);
    return out;
}

} // namespace gt3r
