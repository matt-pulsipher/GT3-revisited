#include "achievements/memory.h"

#include <algorithm>
#include <cstring>

namespace gt3r::ra {

void Memory::clear() {
    for (auto& page : pages_) page.reset();
}

void Memory::write(u32 address, ByteSpan data) {
    if (address >= size || data.size() > size - address) return;
    while (!data.empty()) {
        auto& page = pages_[address / page_size];
        if (!page) page = std::make_unique<Page>();
        const u32 offset = address % page_size;
        const u32 count = std::min(u32(data.size()), page_size - offset);
        std::memcpy(page->data.data() + offset, data.data(), count);
        if (count == page_size) page->mapped.set();
        else for (u32 i = 0; i < count; ++i) page->mapped.set(offset + i);
        address += count;
        data = data.subspan(count);
    }
}

void Memory::text(u32 address, std::string_view value, size_t field_size) {
    if (!field_size || address >= size || field_size > size - address) return;
    const size_t length = std::min(value.size(), field_size - 1);
    write(address, {reinterpret_cast<const u8*>(value.data()), length});
    static constexpr u8 zeros[64]{};
    for (size_t i = length; i < field_size; i += sizeof zeros)
        write(address + u32(i), {zeros, std::min(field_size - i, sizeof zeros)});
}

u32 Memory::read(u32 address, u8* out, u32 count) const {
    if (!out || address >= size || count > size - address) return 0;
    for (u32 i = 0; i < count; ++i) {
        const auto& page = pages_[(address + i) / page_size];
        const u32 offset = (address + i) % page_size;
        if (!page || !page->mapped[offset]) return 0;
    }
    for (u32 i = 0; i < count; ++i) {
        const auto& page = pages_[(address + i) / page_size];
        out[i] = page->data[(address + i) % page_size];
    }
    return count;
}

} // namespace gt3r::ra
