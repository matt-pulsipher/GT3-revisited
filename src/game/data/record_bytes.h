#pragma once

// Writes into a database record held as bytes (little-endian, as the record is). A write past
// the record's end is skipped.

#include "base/bytes.h"

#include <cstring>

namespace gt3r::data {

inline void put8(Bytes& b, size_t o, u8 v) {
    if (o < b.size()) b[o] = v;
}
inline void put16(Bytes& b, size_t o, u16 v) {
    if (o + 2 <= b.size()) std::memcpy(b.data() + o, &v, 2);
}
inline void put32(Bytes& b, size_t o, u32 v) {
    if (o + 4 <= b.size()) std::memcpy(b.data() + o, &v, 4);
}
inline void put64(Bytes& b, size_t o, u64 v) {
    if (o + 8 <= b.size()) std::memcpy(b.data() + o, &v, 8);
}

} // namespace gt3r::data
