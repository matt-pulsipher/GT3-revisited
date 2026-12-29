#pragma once

#include "base/bytes.h"

#include <array>
#include <bit>
#include <bitset>
#include <memory>
#include <string_view>

namespace gt3r::ra {

// Sparse, little-endian view of PS2 main RAM. A game publishes only the bytes
// it knows. A pointer in this view is a guest address, never a host pointer.
class Memory {
public:
    static constexpr u32 size = 32 * 1024 * 1024;

    // An unmapped read fails as a whole. rc_client uses this to mark
    // achievements that require unavailable addresses as unsupported.
    u32 read(u32 address, u8* out, u32 count) const;
    void write(u32 address, ByteSpan data);
    void byte(u32 address, u8 value) { write(address, {&value, 1}); }
    void half(u32 address, u16 value) {
        const u8 data[] = {u8(value), u8(value >> 8)};
        write(address, data);
    }
    void word(u32 address, u32 value) {
        const u8 data[] = {u8(value), u8(value >> 8), u8(value >> 16), u8(value >> 24)};
        write(address, data);
    }
    void wide(u32 address, u64 value) {
        if (address > size - 8) return;
        word(address, u32(value));
        word(address + 4, u32(value >> 32));
    }
    void real(u32 address, float value) { word(address, std::bit_cast<u32>(value)); }
    void text(u32 address, std::string_view value, size_t field_size);
    void clear();

private:
    static constexpr u32 page_size = 4096;
    struct Page {
        std::array<u8, page_size> data{};
        std::bitset<page_size> mapped;
    };
    std::array<std::unique_ptr<Page>, size / page_size> pages_;
};

} // namespace gt3r::ra
