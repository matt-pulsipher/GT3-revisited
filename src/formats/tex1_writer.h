#pragma once

// Writing Tex1 texture sets (docs/FORMATS.md "Tex1 texture sets"): textures, their palettes and the palettes' CLUT
// animations, laid out in GS memory and written as the disc's sets are: the used blocks uploaded as 32-bit pages
// (PSMCT32, buffer width 1) and smaller power-of-two runs of blocks, the blocks holding animated palettes each in an
// 8 x 8 piece of their own, so that an animation's colours are consecutive words of the upload data. source_of()
// takes a set apart into the same parts.

#include "base/bytes.h"
#include "formats/tex1.h" // Tex1, Psm

#include <array>
#include <optional>
#include <vector>

namespace gt3r::tex1 {

// 16 colours of a CLUT (CSM1): what one 4-bit texture reads, and a sixteenth of an 8-bit texture's. Textures whose
// CLUTs overlap in GS memory share these.
struct Palette {
    u32 psm = u32(Psm::CT32);     // how it is stored: CT32 (which CT24 textures read too), CT16 or CT16S
    std::array<u32, 16> colors{}; // GS values (CT32: RGBA8, alpha 0x80 = 1.0)
    bool operator==(const Palette&) const = default;
};

struct Texture {
    u32 psm = 0;                         // T4, T8, the high-bit indexed formats, or a CT format
    u32 width = 0, height = 0;           // its power-of-two size (TEX0 TW / TH)
    std::vector<u32> texels;             // raw values row by row: indices, or colours (CT24: 24 bits)
    std::vector<std::vector<u32>> mips;  // levels 1..TEX1 MXL, each half the size of the one before (at least 1)
    std::vector<u32> palettes;           // indexed formats: 1 (4-bit) or 16 (8-bit, entries 16 k..16 k + 15)
    u32 cpsm = 0;                        // how the CLUT reads (CT32, CT24, CT16)
    u64 tex0 = 0;  // TCC, TFX, CSM and CLD as written (the layout fields: TBP, TBW, PSM, TW, TH, CBP, CPSM, CSA)
    u64 tex1 = 0, clamp = 0, miptbp2 = 0; // record +0x08, +0x20, +0x18
    // Where the disc's set holds it (source_of); a set whose textures all have one is written there.
    struct Place {
        u32 tbp = 0, tbw = 0, cbp = 0, csa = 0;
        std::array<u32, 3> mip_tbp{}, mip_tbw{};
        bool operator==(const Place&) const = default;
    };
    std::optional<Place> place;
    bool operator==(const Texture&) const = default;
};

// A CLUT animation (Tex1::ClutAnimation) over one palette: the entries its words rewrite (0..15), and each frame's
// colours for them. An animation of the disc over more than one palette is taken as one per palette, each with the
// same timing: they play as the one did.
struct Animation {
    u16 group = 0, mode = 0;
    u32 palette = 0;
    std::vector<u32> entries;
    std::vector<float> seconds;            // per frame
    std::vector<std::vector<u32>> colours; // per frame, one per entry
    bool operator==(const Animation&) const = default;
};

struct Source {
    std::vector<Texture> textures;
    std::vector<Palette> palettes;
    std::vector<Animation> animations;
    bool operator==(const Source&) const = default;
};

// The parts of the set `tex1` (begins with its "Tex1" header). Paint tables (cars) are not taken.
Source source_of(ByteSpan tex1);

// The set for `s`: at the places the textures hold when every one has one, else laid out afresh.
Bytes write_tex1(const Source& s);

// The GS blocks (256 bytes each) the set occupies (Tex1 header +0x12).
u32 set_blocks(ByteSpan tex1);

} // namespace gt3r::tex1
