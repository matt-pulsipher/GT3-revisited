#include "sim/exact/suspend_container.h"

#include "base/gzip.h"
#include "base/zstd.h"

#include <zstd.h>

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace gt3r::sim::exact::suspend {
namespace {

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

Bytes write_container(std::span<const WriteChunk> chunks, int compression_level, Compression compression,
                      const ContainerFormat& format) {
    require(!chunks.empty(), "suspend container needs chunks");
    require(chunks.size() <= kMaxChunks, "too many suspend chunks");
    require(compression == Compression::Zlib || compression == Compression::Zstd, "suspend chunks need a compression codec");
    if (compression == Compression::Zlib)
        require(compression_level >= 1 && compression_level <= 9, "suspend compression level outside zlib's 1..9");
    else
        require(compression_level >= 1 && compression_level <= ZSTD_maxCLevel(), "suspend compression level outside zstd's range");
    const u64 header_bytes = kHeaderFixedBytes + kDirectoryEntryBytes * u64(chunks.size());
    std::vector<std::pair<const WriteChunk*, Bytes>> payloads;
    payloads.reserve(chunks.size());
    u64 total = header_bytes + kTrailerBytes;
    for (const WriteChunk& c : chunks) {
        require(ascii_tag(c.type), "non-ASCII suspend chunk tag");
        require(c.decoded.size() <= (format.large(c.type) ? kMaxLargeChunkBytes : kMaxSmallChunkBytes),
                "suspend chunk decoded payload too large");
        Bytes stored;
        if (!c.compress) stored = c.decoded;
        else if (compression == Compression::Zlib) stored = deflate_zlib(c.decoded, compression_level);
        else stored = deflate_zstd(c.decoded, compression_level);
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
        wr16(out, e + 6, c.compress ? u16(compression) : 0);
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
    out.insert(out.end(), format.end_magic.begin(), format.end_magic.end());
    require(out.size() == total, "suspend container size mismatch");

    // Header after all sizes are known. The first 36 bytes include the directory CRC but not the header CRC itself.
    std::memcpy(out.data(), format.magic.data(), 8);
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

std::vector<DirectoryEntry> parse_container_directory(ByteSpan file, const ContainerFormat& format) {
    require(file.size() >= kHeaderFixedBytes + kTrailerBytes, "suspend file too short");
    require(file.size() <= kMaxContainerBytes, "suspend file too large");
    require(std::memcmp(file.data(), format.magic.data(), 8) == 0, "bad suspend magic");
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

    std::vector<DirectoryEntry> entries;
    entries.reserve(count);
    for (size_t k = 0; k < count; ++k) {
        const size_t e = kDirectoryEntryBytes * k;
        DirectoryEntry x;
        std::memcpy(x.type.data(), directory.data() + e, 4);
        x.version = get16(directory, e + 4);
        const u16 compression = get16(directory, e + 6);
        const u32 flags = get32(directory, e + 8);
        x.mandatory = (flags & 1) != 0;
        x.compressed = compression != 0;
        x.compression = compression;
        x.payload_offset = get64(directory, e + 16);
        x.stored_bytes = get64(directory, e + 24);
        x.decoded_bytes = get64(directory, e + 32);
        x.crc = get32(directory, e + 40);
        require(ascii_tag(x.type), "non-ASCII suspend chunk tag");
        require(compression <= u16(Compression::Zstd), "unknown suspend chunk compression");
        require((flags & ~1u) == 0, "unknown suspend chunk flags");
        require(get32(directory, e + 12) == 0 && get32(directory, e + 44) == 0, "suspend reserved directory field nonzero");
        require(compression != 0 || x.stored_bytes == x.decoded_bytes, "uncompressed suspend chunk length mismatch");
        require(x.decoded_bytes <= (format.large(x.type) ? kMaxLargeChunkBytes : kMaxSmallChunkBytes),
                "suspend decoded chunk too large");
        require(x.payload_offset >= header_bytes, "suspend chunk overlaps header");
        require(x.stored_bytes <= total_bytes, "suspend chunk length wraps");
        require(x.payload_offset <= total_bytes - kTrailerBytes &&
                    x.stored_bytes <= total_bytes - kTrailerBytes - x.payload_offset,
                "suspend chunk outside payload area");
        entries.push_back(x);
    }
    std::vector<DirectoryEntry> sorted = entries;
    std::sort(sorted.begin(), sorted.end(), [](const DirectoryEntry& a, const DirectoryEntry& b) {
        return a.payload_offset < b.payload_offset;
    });
    for (size_t k = 1; k < sorted.size(); ++k)
        require(sorted[k].payload_offset >= sorted[k - 1].payload_offset + sorted[k - 1].stored_bytes,
                "suspend chunks overlap");
    for (size_t k = 0; k < count; ++k)
        for (size_t j = k + 1; j < count; ++j)
            require(!(entries[k].type == entries[j].type && entries[k].mandatory && entries[j].mandatory),
                    "duplicate mandatory suspend chunk");

    const u64 trailer_at = total_bytes - kTrailerBytes;
    require(get64(file, size_t(trailer_at)) == total_bytes, "bad suspend trailer size");
    require(std::memcmp(file.data() + trailer_at + 8, format.end_magic.data(), 8) == 0, "bad suspend trailer magic");
    return entries;
}

Bytes decode_container_chunk(ByteSpan file, const DirectoryEntry& x, const ContainerFormat& format) {
    require(ascii_tag(x.type), "non-ASCII suspend chunk tag");
    require(x.decoded_bytes <= (format.large(x.type) ? kMaxLargeChunkBytes : kMaxSmallChunkBytes),
            "suspend decoded chunk too large");
    require(x.compressed || x.stored_bytes == x.decoded_bytes, "uncompressed suspend chunk length mismatch");
    require(x.payload_offset <= file.size(), "suspend chunk outside file");
    require(x.stored_bytes <= file.size() - x.payload_offset, "suspend chunk outside file");
    const ByteSpan stored(file.data() + x.payload_offset, size_t(x.stored_bytes));
    Bytes decoded;
    if (!x.compressed) decoded = Bytes(stored.begin(), stored.end());
    else if (x.compression == u16(Compression::Zlib)) decoded = inflate_zlib(stored, size_t(x.decoded_bytes));
    else if (x.compression == u16(Compression::Zstd)) decoded = inflate_zstd(stored, size_t(x.decoded_bytes));
    else throw FormatError("unknown suspend chunk compression");
    require(decoded.size() == x.decoded_bytes, "suspend decoded size mismatch");
    require(crc32_ieee(decoded) == x.crc, "suspend chunk CRC mismatch");
    return decoded;
}

Container parse_container(ByteSpan file, const ContainerFormat& format) {
    const std::vector<DirectoryEntry> entries = parse_container_directory(file, format);
    Container out;
    out.chunks.reserve(entries.size());
    for (const DirectoryEntry& x : entries) {
        ReadChunk c;
        c.type = x.type;
        c.version = x.version;
        c.mandatory = x.mandatory;
        c.compressed = x.compressed;
        c.compression = x.compression;
        c.payload_offset = x.payload_offset;
        c.stored_bytes = x.stored_bytes;
        c.crc = x.crc;
        c.payload = decode_container_chunk(file, x, format);
        out.chunks.push_back(std::move(c));
    }
    return out;
}

} // namespace gt3r::sim::exact::suspend
