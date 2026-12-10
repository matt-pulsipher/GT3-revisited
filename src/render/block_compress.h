#pragma once

// Fast, self-contained CPU encoders for hardware GPU block-compressed textures (4x4 blocks,
// 16 bytes per block = 4x smaller VRAM and texture fetch bandwidth than uncompressed RGBA8):
//   - BC7 Mode 6 (desktop Vulkan / D3D12 / Metal)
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

// Single-block encoders (16 RGBA8 pixels in row-major 4x4 order -> 16-byte block).
void encode_bc7_mode6_block(const u32 block[16], u8 out[16]);
void encode_astc_4x4_block(const u32 block[16], u8 out[16]);
void encode_bc3_block(const u32 block[16], u8 out[16]);

} // namespace gt3r::render
