#pragma once

// A course file fitted to what the game loads (docs/formats/gltf.md "Fitting to the PS2"): no texture set, no layer's
// sets together and no course's sets together taking more GS memory than the disc's largest, and the file no larger
// than the disc's largest course file. Textures are shrunk, the largest first, until it fits; what textures cannot
// make fit is reported. Each texture made smaller than its picture keeps the picture as a texture pack picture
// (docs/MODDING.md "Texture packs"), under the key of the texture as written.

#include "base/bytes.h"
#include "formats/course/course_file.h"
#include "scene/model.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r::course {

// The limits, measured from the disc's own courses.
struct Ps2Limits {
    u32 set_blocks = 0;                        // GS blocks of the largest texture set
    std::array<u32, kSlotCount> slot_blocks{}; // per slot, the most its sets take together (0: no course has it)
    u32 course_blocks = 0;                     // the most a course's sets take together
    size_t file_size = 0;                      // the largest course file
    // Widened to hold `course`.
    void add(ByteSpan course);
};

// A texture pack picture: what replaces the texture of key `key` (texture_pack::key_of).
struct Picture {
    u64 key = 0;
    std::string texture; // the layer and texture it came from, for messages
    u32 width = 0, height = 0;
    std::vector<u32> rgba;
};

struct Fit {
    size_t shrunk = 0;                 // textures made smaller
    std::vector<std::string> warnings; // limits the course still passes
    std::vector<Picture> pictures;     // one per key
};

// Fits `sections` (a course file's, as sections_of gives them) to `limits`. `sources` gives per slot the model its
// layer was read from (null: none): a texture's picture there is what it is shrunk from and kept as, else the
// texture as the file holds it.
Fit fit_to_ps2(std::array<Bytes, kSlotCount>& sections, const Ps2Limits& limits,
               const std::array<const scene::Model*, kSlotCount>& sources);

} // namespace gt3r::course
