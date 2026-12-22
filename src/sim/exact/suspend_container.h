#pragma once

// The strict outer container of a suspend checkpoint. It owns only chunk transport concerns: fixed little-endian layout,
// bounds, overlap, compression and CRCs. Semantic chunk compatibility belongs to race/suspend_checkpoint. What tells one
// game's files from another's is the ContainerFormat: a game on the engine with races of its own writes its own.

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

enum class Compression : u16 { None = 0, Zlib = 1, Zstd = 2 };
constexpr size_t kHeaderFixedBytes = 40;
constexpr size_t kDirectoryEntryBytes = 48;
constexpr size_t kTrailerBytes = 16;

using ChunkTag = std::array<char, 4>;
constexpr ChunkTag tag(const char (&s)[5]) { return {s[0], s[1], s[2], s[3]}; }
std::string tag_string(ChunkTag t);

// A game's container: its eight-byte marks at the file's start and end, the chunks that may be large, and how large they may
// be decoded (`large_bytes`; every other chunk is held to kMaxSmallChunkBytes). The file itself stays within kMaxContainerBytes.
struct ContainerFormat {
    std::array<char, 8> magic{};
    std::array<char, 8> end_magic{};
    std::span<const ChunkTag> large_chunks;
    u64 large_bytes = kMaxLargeChunkBytes;

    bool large(ChunkTag t) const {
        for (ChunkTag x : large_chunks)
            if (x == t) return true;
        return false;
    }
    u64 decoded_limit(ChunkTag t) const { return large(t) ? large_bytes : kMaxSmallChunkBytes; }
};
inline constexpr std::array<ChunkTag, 2> kGt3LargeChunks = {tag("GRCP"), tag("GSNP")};
inline constexpr ContainerFormat kGt3Container{{'G', 'T', '3', 'S', 'U', 'S', 'P', '1'},
                                               {'G', 'T', '3', 'S', 'E', 'N', 'D', '1'},
                                               kGt3LargeChunks};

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
    u16 compression = 0;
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

// One validated directory row. Inspecting the directory proves only the container's fixed structure: payload bytes are
// validated when decode_container_chunk (or parse_container for every chunk) inflates/decodes and CRC-checks them.
struct DirectoryEntry {
    ChunkTag type{};
    u16 version = 0;
    bool mandatory = false;
    bool compressed = false;
    u16 compression = 0;
    u64 payload_offset = 0;
    u64 stored_bytes = 0;
    u64 decoded_bytes = 0;
    u32 crc = 0;
};

// zlib's conventional IEEE CRC-32, exposed here so the container and tests use exactly one definition.
u32 crc32_ieee(ByteSpan bytes);

// Serializes chunks contiguously in the order given. Throws FormatError for structural cap violations.
// The wire format records the frame codec but not the effort level: writers choose the codec and
// level per checkpoint, readers are level-agnostic. Compression::Zlib is zlib-wrapped deflate.
Bytes write_container(std::span<const WriteChunk> chunks, int compression_level = 6,
                      Compression compression = Compression::Zlib, const ContainerFormat& format = kGt3Container);

// Validates the fixed container structure and directory rows without decoding chunk payloads. This is a metadata
// inspection primitive only; it does not prove payload integrity. Throws FormatError on malformed structure.
std::vector<DirectoryEntry> parse_container_directory(ByteSpan file, const ContainerFormat& format = kGt3Container);
// Decodes one directory entry's payload from `file`, enforcing decoded length and CRC. The entry must come from
// parse_container_directory for the same bytes; out-of-range or inconsistent entries are rejected.
Bytes decode_container_chunk(ByteSpan file, const DirectoryEntry& entry, const ContainerFormat& format = kGt3Container);

// Fully validates the transport structure and decodes payload bytes. Unknown optional chunks are retained here after
// validation; semantic readers decide whether to use or ignore them. Throws FormatError on any malformed input.
Container parse_container(ByteSpan file, const ContainerFormat& format = kGt3Container);

} // namespace gt3r::sim::exact::suspend
