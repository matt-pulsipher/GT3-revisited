#pragma once

// A course layer's texture sets with the pictures of its model textures: a texture whose picture differs from what its
// Tex1 record decodes to (gtm1::decode_texture_set, "set<blob>_<record>") is made again from it, at the record's size
// in its format and at the picture's size (a power of two, at most kMaxSide), an indexed one with palettes of its own
// (quantized from the picture). Fitting the course to the PS2 (course_fit.h) shrinks them afterwards where needed.

#include "base/bytes.h"
#include "formats/tex1_writer.h"
#include "scene/model.h"

#include <string>
#include <vector>

namespace gt3r::course {

// The largest texture side the GS takes (TEX0 TW / TH 10).
constexpr u32 kMaxSide = 1024;

// A picture's side as a texture's: the power of two at or below it, at most kMaxSide.
u32 ps2_side(u32 side);

// Set `set` (the block's texture set `blob`; any other data is returned as it is) with the pictures of `model`'s
// textures; the set's own bytes when none differs.
Bytes edit_texture_set(ByteSpan set, u32 blob, const scene::Model& model);

// Texture `t` of `s` made again from `rgba` (`width` x `height`) at `tw` x `th` (powers of two): its texels and mips
// resampled from the picture, a REGION_CLAMP / REGION_REPEAT region scaled with it. An indexed one gets palettes of its
// own quantized from the picture (appended to `s`) when `new_palettes`, else keeps its palettes (each texel the
// nearest of their colors).
void encode_texture(tex1::Texture& t, tex1::Source& s, const std::vector<u32>& rgba, u32 width, u32 height, u32 tw, u32 th,
                    bool new_palettes);

// An image resampled to `w` x `h`: each texel the mean of the texels it covers (color weighted by alpha), or the
// nearest one when it grows.
std::vector<u32> resample(const std::vector<u32>& rgba, u32 width, u32 height, u32 w, u32 h);

// Up to `n` colors for `rgba` (RGBA8): median cut, then refined.
std::vector<u32> quantize(const std::vector<u32>& rgba, size_t n);

} // namespace gt3r::course
