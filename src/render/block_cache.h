#pragma once

// Block-compressed mip chains kept on disk between runs ([video] texture_compression): ASTC's encoder (astcenc) gives
// better pictures than the BC encoders but takes longer, a phone's CPU most. A texture is keyed by its texels' 128-bit
// hash (texel_hash), its size and format; a file holds every mip level's blocks and the encoder's tag
// (astc_cache_tag), so another encoder version or effort encodes it again.

#include "base/bytes.h"
#include "render/block_compress.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r::render {

// The folder (with its trailing separator; made when missing), empty: none. Kept to kBlockCacheBytes, the oldest files
// removed first (trim_block_cache).
void set_block_cache_dir(const std::string& dir);
inline constexpr u64 kBlockCacheBytes = 256ull << 20;
// Brings the folder under kBlockCacheBytes (to three quarters of it), the files written longest ago removed first.
void trim_block_cache();

// Whether the cache had `format` blocks of every mip level of a w x h picture of those texels (`levels`: level 0 first).
// Only formats worth keeping (ASTC) are kept.
bool load_cached_blocks(BlockFormat format, u32 w, u32 h, const std::array<u64, 2>& hash, std::vector<std::vector<u8>>& levels);
void store_cached_blocks(BlockFormat format, u32 w, u32 h, const std::array<u64, 2>& hash,
                         const std::vector<std::vector<u8>>& levels);

} // namespace gt3r::render
