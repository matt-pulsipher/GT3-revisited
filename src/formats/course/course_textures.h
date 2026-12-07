#pragma once

// A course layer's texture sets with the pictures of its model textures: a texture whose picture differs from what its
// Tex1 record decodes to (gtm1::decode_texture_set, "set<blob>_<record>") is made again from it, at the record's size
// and in its format, an indexed one with palettes of its own (quantized from the picture); a picture bigger than its
// record is kept as a texture pack picture for the texture it became (docs/MODDING.md "Texture packs").

#include "base/bytes.h"
#include "scene/model.h"

#include <string>
#include <vector>

namespace gt3r::course {

// A texture pack picture: what replaces the texture of key `key` (texture_pack::key_of).
struct Picture {
    u64 key = 0;
    std::string texture; // the model texture it came from
    u32 width = 0, height = 0;
    std::vector<u32> rgba;
};

// Set `set` (the block's texture set `blob`; any other data is returned as it is) with the pictures of `model`'s
// textures; the set's own bytes when none differs. Pictures bigger than their textures go to `pictures`.
Bytes edit_texture_set(ByteSpan set, u32 blob, const scene::Model& model, std::vector<Picture>* pictures);

// An image resampled to `w` x `h`: each texel the mean of the texels it covers (color weighted by alpha), or the
// nearest one when it grows.
std::vector<u32> resample(const std::vector<u32>& rgba, u32 width, u32 height, u32 w, u32 h);

// Up to `n` colors for `rgba` (RGBA8): median cut, then refined.
std::vector<u32> quantize(const std::vector<u32>& rgba, size_t n);

} // namespace gt3r::course
