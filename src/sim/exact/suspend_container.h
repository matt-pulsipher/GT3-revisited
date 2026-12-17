#pragma once

// The strict outer container of a suspend checkpoint. It owns only chunk transport
// concerns: fixed little-endian layout, bounds, overlap, compression and CRCs. Semantic chunk compatibility belongs to
// race/suspend_checkpoint.

#include "base/bytes.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace gt3r::sim::exact::suspend {

constexpr size_t kMaxChunks = 64;
constexpr u64 kMaxContainerBytes = 256ull << 20;
constexpr u64 kMaxLargeChunkBytes = 64ull << 20;
constexpr u64 kMaxSmallChunkBytes = 1ull << 20;
constexpr u32 kContainerVersion = 1;
constexpr size_t kHeaderFixedBytes = 40;
constexpr size_t kDirectoryEntryBytes = 48;
constexpr size_t kTrailerBytes = 16;

using ChunkTag = std::array<char, 4>;
constexpr ChunkTag tag(const char (&s)[5]) { return {s[0], s[1], s[2], s[3]}; }
std::string tag_string(ChunkTag t);

// One chunk to write. `decoded` is the semantic payload; compression is chosen by `compress`.
struct WriteChunk {
    ChunkTag type{};
    u16 version = 1;
    bool mandatory = true;
    bool compress = false;
    Bytes decoded;
};

// One validated chunk read from a container. `payload` is always decoded bytes.
struct ReadChunk {
    ChunkTag type{};
    u16 version = 0;
    bool mandatory = false;
    bool compressed = false;
    u64 payload_offset = 0;
    u64 stored_bytes = 0;
    u32 crc = 0;
    Bytes payload;
};

struct Container {
    std::vector<ReadChunk> chunks;
    const ReadChunk* find(ChunkTag type) const;
    const ReadChunk& require(ChunkTag type) const;
};

// zlib's conventional IEEE CRC-32, exposed here so the container and tests use exactly one definition.
u32 crc32_ieee(ByteSpan bytes);

// Serializes chunks contiguously in the order given. Throws FormatError for structural cap violations.
Bytes write_container(std::span<const WriteChunk> chunks);

// Fully validates the transport structure and decodes payload bytes. Unknown optional chunks are retained here after
// validation; semantic readers decide whether to use or ignore them. Throws FormatError on any malformed input.
Container parse_container(ByteSpan file);

} // namespace gt3r::sim::exact::suspend
