#pragma once

// CPU encoders for hardware GPU block-compressed textures (16 bytes per block):
//   - BC7 Mode 6, 4x4 (desktop Vulkan / Metal): 4x smaller than RGBA8
//   - ASTC LDR (Android Vulkan/GLES3, Quest VR, iOS, Apple Silicon), by Arm's astcenc (third_party/astcenc):
//     4x4 blocks (8 bits a texel, 4x smaller) or 6x6 (3.56 bits a texel, 9x smaller)
//   - BC3 / DXT5, 4x4 (fallback for older desktop GPUs)

#include "base/bytes.h"

#include <vector>

namespace gt3r::render {

enum class BlockFormat : u8 {
    None = 0,
    BC7,
    ASTC_4x4,
    BC3,
    ASTC_6x6,
};

// A block's side in texels: 6 for ASTC 6x6, 4 for the others.
inline u32 block_side(BlockFormat fmt) { return fmt == BlockFormat::ASTC_6x6 ? 6u : 4u; }
inline bool is_astc(BlockFormat fmt) { return fmt == BlockFormat::ASTC_4x4 || fmt == BlockFormat::ASTC_6x6; }

// Byte size of a w x h image (including mip tail levels smaller than a block) encoded in `fmt`.
inline size_t block_compressed_size(BlockFormat fmt, u32 w, u32 h) {
    const u32 s = block_side(fmt);
    return size_t((w + s - 1) / s) * size_t((h + s - 1) / s) * 16;
}
// The same in a 4x4 format.
inline size_t block_compressed_size(u32 w, u32 h) { return block_compressed_size(BlockFormat::BC7, w, h); }

// Encodes an RGBA8 image (u32 packed R | G<<8 | B<<16 | A<<24, matching scene::Texture::rgba)
// into 16-byte blocks in `out`, rows of blocks top to bottom. Edge pixels are clamped for partial blocks.
void compress_rgba_blocks(BlockFormat fmt, const u32* rgba, u32 w, u32 h, std::vector<u8>& out);

// ASTC: astcenc's effort, 0 (fastest) .. 100 (exhaustive); its presets: fast 10, medium 60, thorough 98. The encoded
// blocks differ with it (the disk cache's key holds it: astc_cache_tag). GT3R_ASTC_QUALITY (a number) overrides it.
inline constexpr float kAstcDefaultQuality = 10.0f;
void set_astc_quality(float quality);
float astc_quality();
// What decides the blocks an ASTC encode gives, other than its texels and format (the encoder's version and effort).
u32 astc_cache_tag();

// Decodes `fmt` blocks (an ASTC format) into w x h RGBA8 texels as an LDR unorm GPU reads them (to within one step,
// whether it decodes through 16-bit floats or not): tests and tools. False if `fmt` is not ASTC or the blocks are short.
bool decompress_astc_blocks(BlockFormat fmt, const u8* blocks, size_t size, u32 w, u32 h, std::vector<u32>& out);

const char* block_format_name(BlockFormat fmt); // "BC7", "ASTC 4x4", "ASTC 6x6", "BC3", "none"

// Whether every texel is opaque: the pictures worth compressing. Alpha is cut-outs, decal edges and reflectivity, which the
// renderer compares with exact values; a block holding clear and solid texels keeps neither exact.
bool opaque_texels(const u32* rgba, size_t count);
// Whether a picture may be block-compressed in `format` for its alpha: opaque ones in any; a texture pack's (`pack`:
// scene::Texture::pack, its alpha resampled already) in ASTC too, unless its alpha is all 0 and 255 (a cut-out, whose
// mip levels keep its coverage: GpuContext's cut_coverage). On Gran Turismo 4's Tsukuba pack (499 pictures) astcenc
// kept their alpha at 49.2 dB, 0.015% of the texels more than 16 levels off, none more than 32.
bool block_encodable(BlockFormat format, const u32* rgba, size_t count, bool pack);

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
void encode_bc3_block(const u32 block[16], u8 out[16]);

} // namespace gt3r::render
