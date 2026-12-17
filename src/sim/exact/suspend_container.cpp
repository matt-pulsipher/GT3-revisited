#include "sim/exact/suspend_container.h"

#include "base/gzip.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace gt3r::sim::exact::suspend {
namespace {

void put16(Bytes& out, u16 v) {
    out.push_back(u8(v));
    out.push_back(u8(v >> 8));
}

void put32(Bytes& out, u32 v) {
    for (unsigned k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
}

void put64(Bytes& out, u64 v) {
    for (unsigned k = 0; k < 8; ++k) out.push_back(u8(v >> (8 * k)));
}

u16 get16(ByteSpan in, size_t at) { return u16(in[at]) | u16(u16(in[at + 1]) << 8); }

u32 get32(ByteSpan in, size_t at) {
    u32 v = 0;
    for (unsigned k = 0; k < 4; ++k) v |= u32(in[at + k]) << (8 * k);
    return v;
}

u64 get64(ByteSpan in, size_t at) {
    u64 v = 0;
    for (unsigned k = 0; k < 8; ++k) v |= u64(in[at + k]) << (8 * k);
    return v;
}

bool ascii_tag(ChunkTag t) {
    for (char c : t)
        if (c < 0x20 || c > 0x7e) return false;
    return true;
}

bool large_chunk(ChunkTag t) { return t == tag("GRCP") || t == tag("GSNP"); }

struct Entry {
    ChunkTag type{};
    u16 version = 0;
    u16 compression = 0;
    u32 flags = 0;
    u64 offset = 0, stored = 0, decoded = 0;
    u32 crc = 0;
    size_t ordinal = 0;
};

void require(bool ok, const char* message) {
    if (!ok) throw FormatError(message);
}

} // namespace

std::string tag_string(ChunkTag t) { return std::string(t.data(), t.size()); }

u32 crc32_ieee(ByteSpan bytes) {
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, bytes.data(), static_cast<uInt>(bytes.size()));
    return u32(crc);
}

const ReadChunk* Container::find(ChunkTag type) const {
    for (const ReadChunk& c : chunks)
        if (c.type == type) return &c;
    return nullptr;
}

const ReadChunk& Container::require(ChunkTag type) const {
    if (const ReadChunk* c = find(type)) return *c;
    throw FormatError("missing suspend chunk " + tag_string(type));
}

Bytes write_container(std::span<const WriteChunk> chunks) {
    require(!chunks.empty(), "suspend container needs chunks");
    require(chunks.size() <= kMaxChunks, "too many suspend chunks");
    const u64 header_bytes = kHeaderFixedBytes + kDirectoryEntryBytes * u64(chunks.size());
    std::vector<std::pair<const WriteChunk*, Bytes>> payloads;
    payloads.reserve(chunks.size());
    u64 total = header_bytes + kTrailerBytes;
    for (const WriteChunk& c : chunks) {
        require(ascii_tag(c.type), "non-ASCII suspend chunk tag");
        require(c.decoded.size() <= (large_chunk(c.type) ? kMaxLargeChunkBytes : kMaxSmallChunkBytes),
                "suspend chunk decoded payload too large");
        Bytes stored = c.compress ? deflate_zlib(c.decoded, 6) : c.decoded;
        total += stored.size();
        require(total <= kMaxContainerBytes, "suspend container too large");
        payloads.emplace_back(&c, std::move(stored));
    }

    Bytes out;
    out.reserve(size_t(total));
    out.insert(out.end(), kHeaderFixedBytes, 0);
    for (size_t k = 0; k < chunks.size(); ++k) out.insert(out.end(), kDirectoryEntryBytes, 0);

    u64 offset = header_bytes;
    for (size_t k = 0; k < payloads.size(); ++k) {
        const WriteChunk& c = *payloads[k].first;
        const Bytes& stored = payloads[k].second;
        const size_t e = kHeaderFixedBytes + kDirectoryEntryBytes * k;
        std::memcpy(out.data() + e, c.type.data(), 4);
        wr16(out, e + 4, c.version);
        wr16(out, e + 6, c.compress ? 1 : 0);
        wr32(out, e + 8, c.mandatory ? 1u : 0u);
        wr32(out, e + 12, 0);
        wr64(out, e + 16, offset);
        wr64(out, e + 24, stored.size());
        wr64(out, e + 32, c.decoded.size());
        wr32(out, e + 40, crc32_ieee(c.decoded));
        wr32(out, e + 44, 0);
        out.insert(out.end(), stored.begin(), stored.end());
        offset += stored.size();
    }
    put64(out, total);
    out.insert(out.end(), {'G', 'T', '3', 'S', 'E', 'N', 'D', '1'});
    require(out.size() == total, "suspend container size mismatch");

    // Header after all sizes are known. The first 36 bytes include the directory CRC but not the header CRC itself.
    std::memcpy(out.data(), "GT3SUSP1", 8);
    wr32(out, 8, kContainerVersion);
    wr32(out, 12, u32(header_bytes));
    wr64(out, 16, total);
    wr32(out, 24, u32(chunks.size()));
    wr32(out, 28, 0);
    const u32 dir_crc = crc32_ieee(ByteSpan(out.data() + kHeaderFixedBytes, kDirectoryEntryBytes * chunks.size()));
    wr32(out, 32, dir_crc);
    wr32(out, 36, crc32_ieee(ByteSpan(out.data(), 36)));
    return out;
}

Container parse_container(ByteSpan file) {
    require(file.size() >= kHeaderFixedBytes + kTrailerBytes, "suspend file too short");
    require(file.size() <= kMaxContainerBytes, "suspend file too large");
    require(std::memcmp(file.data(), "GT3SUSP1", 8) == 0, "bad suspend magic");
    require(get32(file, 8) == kContainerVersion, "unsupported suspend container version");
    const u32 header_bytes = get32(file, 12);
    const u64 total_bytes = get64(file, 16);
    const u32 count = get32(file, 24);
    require(count <= kMaxChunks, "too many suspend chunks");
    require(header_bytes == kHeaderFixedBytes + kDirectoryEntryBytes * u64(count), "bad suspend header size");
    require(total_bytes == file.size(), "suspend size mismatch");
    require(total_bytes >= u64(header_bytes) + kTrailerBytes, "suspend header overlaps trailer");
    require(get32(file, 28) == 0, "suspend container flags must be zero");
    require(crc32_ieee(file.first(36)) == get32(file, 36), "bad suspend header CRC");
    const ByteSpan directory(file.data() + kHeaderFixedBytes, kDirectoryEntryBytes * count);
    require(crc32_ieee(directory) == get32(file, 32), "bad suspend directory CRC");

    std::vector<Entry> entries;
    entries.reserve(count);
    for (size_t k = 0; k < count; ++k) {
        const size_t e = kDirectoryEntryBytes * k;
        Entry x;
        std::memcpy(x.type.data(), directory.data() + e, 4);
        x.version = get16(directory, e + 4);
        x.compression = get16(directory, e + 6);
        x.flags = get32(directory, e + 8);
        x.offset = get64(directory, e + 16);
        x.stored = get64(directory, e + 24);
        x.decoded = get64(directory, e + 32);
        x.crc = get32(directory, e + 40);
        x.ordinal = k;
        require(ascii_tag(x.type), "non-ASCII suspend chunk tag");
        require(x.compression <= 1, "unknown suspend chunk compression");
        require((x.flags & ~1u) == 0, "unknown suspend chunk flags");
        require(get32(directory, e + 12) == 0 && get32(directory, e + 44) == 0, "suspend reserved directory field nonzero");
        require(x.compression != 0 || x.stored == x.decoded, "uncompressed suspend chunk length mismatch");
        require(x.decoded <= (large_chunk(x.type) ? kMaxLargeChunkBytes : kMaxSmallChunkBytes),
                "suspend decoded chunk too large");
        require(x.offset >= header_bytes, "suspend chunk overlaps header");
        require(x.stored <= total_bytes, "suspend chunk length wraps");
        require(x.offset <= total_bytes - kTrailerBytes && x.stored <= total_bytes - kTrailerBytes - x.offset,
                "suspend chunk outside payload area");
        entries.push_back(x);
    }
    std::vector<Entry> sorted = entries;
    std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) { return a.offset < b.offset; });
    for (size_t k = 1; k < sorted.size(); ++k)
        require(sorted[k].offset >= sorted[k - 1].offset + sorted[k - 1].stored, "suspend chunks overlap");
    for (size_t k = 0; k < count; ++k)
        for (size_t j = k + 1; j < count; ++j)
            require(!(entries[k].type == entries[j].type && (entries[k].flags & 1) && (entries[j].flags & 1)),
                    "duplicate mandatory suspend chunk");

    const u64 trailer_at = total_bytes - kTrailerBytes;
    require(get64(file, size_t(trailer_at)) == total_bytes, "bad suspend trailer size");
    require(std::memcmp(file.data() + trailer_at + 8, "GT3SEND1", 8) == 0, "bad suspend trailer magic");

    Container out;
    out.chunks.reserve(count);
    for (const Entry& x : entries) {
        const ByteSpan stored(file.data() + x.offset, size_t(x.stored));
        Bytes decoded = x.compression ? inflate_zlib(stored, size_t(x.decoded)) : Bytes(stored.begin(), stored.end());
        require(decoded.size() == x.decoded, "suspend decoded size mismatch");
        require(crc32_ieee(decoded) == x.crc, "suspend chunk CRC mismatch");
        ReadChunk c;
        c.type = x.type;
        c.version = x.version;
        c.mandatory = (x.flags & 1) != 0;
        c.compressed = x.compression != 0;
        c.payload_offset = x.offset;
        c.stored_bytes = x.stored;
        c.crc = x.crc;
        c.payload = std::move(decoded);
        out.chunks.push_back(std::move(c));
    }
    return out;
}

} // namespace gt3r::sim::exact::suspend
