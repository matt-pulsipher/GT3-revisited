#pragma once

// Writing GTM1 blocks (docs/formats/car_model.md "GTM1 model", course.md "GTM1 scenery"): a model as its parts
// (node programs, chunks of VIF packets, materials, texture sets, the +0x3C animators), assembled into a block the
// game loads. source_of() takes a block apart into the same parts, so a block written from them decodes as the
// original does.
//
// Layout written (as the disc's course blocks): the 0x50-byte header, materials, node table, chunk table, bounding
// spheres, node programs, chunks (16-byte aligned; each its header, packet entries, packets), the animator list,
// the texture-LOD tables, the texture set table and the Tex1 sets (64-byte aligned).

#include "base/bytes.h"
#include "formats/model/gtm1.h"

#include <array>
#include <vector>

namespace gt3r::gtm1 {

// A VIF packet's contents. Each attribute is empty or has one entry per vertex; the vertices are in strip order.
// Written as the disc's course packets are: the GIF tag (V3-32 at 0xC0), positions (V3-32 at 0x00), key frame 1
// positions (0x20), the strip table (S-8 at 0x40), normals (V3-32) or colours (V4-8) at 0x80 and key frame 1's at
// 0xA0, S,T (V2-32 masked at 0x40) or the environment normal (V3-32 masked at 0x40), key frame 1's S,T (0x60).
struct SourcePacket {
    u16 mat = 0;                       // Packet::mat
    std::array<u32, 3> gif{};          // the GIF tag's first three words, NLOOP 0 (written from the vertex count)
    std::vector<u32> strips;           // vertices per strip (3..87)
    std::vector<std::array<float, 3>> pos, pos1;
    std::vector<std::array<float, 3>> normals, normals1; // V3-32 at 0x80 / 0xA0
    std::vector<std::array<u8, 4>> colors, colors1;      // V4-8 at 0x80 / 0xA0 (GS bytes, 0x80 = 1.0)
    std::vector<std::array<float, 2>> uv, uv1;           // V2-32 masked at 0x40 / 0x60
    std::vector<std::array<float, 3>> env_normals;       // V3-32 masked at 0x40
    size_t vertex_count() const { return pos.size(); }
    bool operator==(const SourcePacket&) const = default;
};

struct SourceChunk {
    u16 flags = 0; // Chunk::flags
    std::vector<SourcePacket> packets;
    bool operator==(const SourceChunk&) const = default;
};

// One op of a node program: its code and operand bytes as stored. Op 0x0A (the box cull) keeps its points; its skip
// is written from `skip_to`, the op it jumps to (an index into the program; the op after the end: its size).
struct SourceOp {
    u8 code = 0;
    Bytes operands;
    size_t skip_to = 0;
    bool operator==(const SourceOp&) const = default;
};

struct SourceNode {
    std::array<float, 4> sphere{}; // centre xyz, radius
    std::vector<SourceOp> program; // ends with op 0x00
    bool operator==(const SourceNode&) const = default;
};

// A +0x3C animator: its targets as the op whose operand it writes (node, op index).
struct SourceAnimator {
    Gtm1::Animator animator; // targets unused
    std::vector<std::pair<u32, u32>> targets;
    bool operator==(const SourceAnimator&) const = default;
};

struct Source {
    std::vector<SourceNode> nodes;
    std::vector<SourceChunk> chunks;
    std::vector<Bytes> materials;         // 0x50-byte records
    std::vector<Bytes> texsets;           // Tex1 sets (or other data the table names: a set without textures)
    std::vector<u32> texset_table;        // +0x2C: index into texsets per set number
    std::vector<std::vector<u32>> lod_tables; // +0x34 per texture LOD (empty: none)
    std::vector<SourceAnimator> animators;
    bool operator==(const Source&) const = default;
};

// The parts of a GTM1 block (not skinned or painted models: courses, and the car blocks without paint sets).
Source source_of(const Gtm1& g);

// The block for `s`.
Bytes write_gtm1(const Source& s);

// The program bytes of one op as written (with `skip` for op 0x0A).
void append_op(Bytes& out, const SourceOp& op, s16 skip = 0);

} // namespace gt3r::gtm1
