#pragma once

// Fast, self-contained CPU encoders for hardware GPU block-compressed textures (4x4 blocks,
// 16 bytes per block = 4x smaller VRAM and texture fetch bandwidth than uncompressed RGBA8):
//   - BC7 Mode 6 (desktop Vulkan / Metal)
//   - ASTC 4x4 LDR (Quest VR, Android Vulkan/GLES3, iOS, Apple Silicon)
//   - BC3 / DXT5 (fallback for older desktop GPUs)

#include "base/bytes.h"

#include <vector>

namespace gt3r::render {

enum class BlockFormat : u8 {
    None = 0,
    BC7,
    ASTC_4x4,
    BC3,
};

// Byte size of a w x h image (including < 4x4 mip tail levels) encoded in any 16-byte 4x4 format.
inline size_t block_compressed_size(u32 w, u32 h) {
    return size_t((w + 3) / 4) * size_t((h + 3) / 4) * 16;
}

// Encodes an RGBA8 image (u32 packed R | G<<8 | B<<16 | A<<24, matching scene::Texture::rgba)
// into 16-byte 4x4 blocks in `out`. Edge pixels are clamped for < 4x4 mip levels.
void compress_rgba_blocks(BlockFormat fmt, const u32* rgba, u32 w, u32 h, std::vector<u8>& out);

const char* block_format_name(BlockFormat fmt); // "BC7", "ASTC 4x4", "BC3", "none"

// Whether every texel is opaque: the pictures worth compressing. Alpha is cut-outs, decal edges and reflectivity, which the
// renderer compares with exact values; a block holding clear and solid texels keeps neither exact.
bool opaque_texels(const u32* rgba, size_t count);

// The picture a GPU is tried with before its compressed textures are used (GpuContext::check_block_format): cells of two
// colors in an irregular pattern, so that every mip level's texels lie between the two and a block drawn from the wrong
// place, level or channel order shows.
inline constexpr u32 kCheckSide = 512, kCheckTile = 64;
std::vector<u32> check_picture();
// The texel shaders/texture_check.frag draws at a tile's pixel for a level of that side.
inline u32 check_texel(u32 pixel, u32 side) {
    const u32 stride = side / kCheckTile;
    return side > kCheckTile ? pixel * stride + pixel % stride : pixel % side;
}
struct CheckResult {
    int worst = 0, worst_level = 0; // the largest difference of a channel, and where
    bool ok = false;
};
// Compares the tiles drawn (kCheckTile wide, one under another, a level each) with the picture's levels.
CheckResult check_drawn(const std::vector<u32>& drawn, const std::vector<std::vector<u32>>& levels);

// Single-block encoders (16 RGBA8 pixels in row-major 4x4 order -> 16-byte block).
void encode_bc7_mode6_block(const u32 block[16], u8 out[16]);
void encode_astc_4x4_block(const u32 block[16], u8 out[16]);
void encode_bc3_block(const u32 block[16], u8 out[16]);

} // namespace gt3r::render
