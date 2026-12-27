#pragma once

// A course's layout as a layer of its .glb (docs/formats/gltf.md "Layout"): the walls, the start grid, the checkpoints
// (GTRW, course slot 28) and the AI lines (slot 31) as objects a 3D program edits, read back into the course's own
// sections. An object the file holds as it was exported gives its section's bytes back unchanged; an object changed,
// added or taken away is made again by the rules of docs/formats/course.md ("Layout rules"):
//
// - "wall <n>": a closed loop of lines through a wall's points, the road on the left of its direction. Each point's
//   `_GT3R_WALL_POINT` (its index in the wall table) and `_GT3R_WALL_FLAGS` (the tag's upper 16 bits).
// - "grid <n>": an empty per start grid place (1 = pole), its place and heading the car's; extras x, y, z, yaw.
// - "checkpoints": a line per checkpoint across the road, `_GT3R_CHECKPOINT` (its index), `_GT3R_END` (0 the line's
//   first end, 1 its second) and `_GT3R_DISTANCE` (its track distance) on each end.
// - "ai line <n>" (n = 0 to 6): the line's control points joined in order, `_GT3R_AI_POINT` (its index) and
//   `_GT3R_AI_RADIUS` (the radius of the arc starting there, metres; 0 a straight) on each.

#include "base/bytes.h"
#include "formats/course/road.h"
#include "formats/model/gltf_export.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r {
class GlbDocument;
}

namespace gt3r::course {

// The layout layer of a course's road block and AI lines (empty `ai`: none).
GlbPlainLayer layout_glb_layer(ByteSpan gtrw, ByteSpan ai, const std::string& layer = "layout");

struct LayoutFromGlbOptions {
    // Every object read as made anew in a 3D program: the points' and lines' own numbers (`_GT3R_*` indices, the
    // places' extras) ignored, so each part is made by the rules (how the rules reproduce the disc's data).
    bool always_rebuilt = false;
};
struct LayoutFromGlb {
    Bytes gtrw, ai;
    bool walls = false, grid = false, checkpoints = false; // made again
    std::array<bool, 7> ai_lines{};
};
// The road block `gtrw` (its road as the .glb's road layer left it) and AI lines `ai` with what the .glb's layout layer
// holds: as they are when the file has no layout layer. Throws FormatError on malformed files and objects the rules
// cannot make (a wall that is not a loop, a checkpoint that is not one line).
LayoutFromGlb layout_from_glb(ByteSpan glb, ByteSpan gtrw, ByteSpan ai, const LayoutFromGlbOptions& options = {});
LayoutFromGlb layout_from_glb(const GlbDocument& glb, ByteSpan gtrw, ByteSpan ai, const LayoutFromGlbOptions& options = {});

// The rules on their own.
// A wall of n points' tags: the first's low 16 bits n, the last's -n, the others' 0; each point's flags above.
std::vector<u32> wall_tags(const std::vector<u16>& flags);
// The road segment a wall point at `p` is listed under: the segment of the road triangle nearest it (ties: the lowest
// segment); 0 on a road without triangles.
u16 nearest_road_segment(const Road& road, const Vec3& p);
// A checkpoint across the road from (x0, z0) to (x1, z1) at `distance`: (dir_x, dir_z) the line's unit normal
// (-(z1 - z0), x1 - x0) / length, pointing against the direction of travel, and the last word the plane's offset
// -(dir . first end).
Checkpoint checkpoint_record(float x0, float z0, float x1, float z1, float distance);
// The track distance at each checkpoint of a ring (or a run, `ring` false): the distance between consecutive line
// middles summed from checkpoint `anchor`, which has distance `at`; `length` gets the whole ring's (the run's) length.
std::vector<float> checkpoint_distances(const std::vector<Checkpoint>& cps, bool ring, size_t anchor, float at, float* length);

// An AI lines section (slot 31) as its records: per line, the control points' ten words each.
struct AiSection {
    u32 version = 8;
    std::array<u8, 0x20> stamp{}; // +0x28..+0x47 (version 8)
    std::array<bool, 7> present{};
    std::array<std::vector<std::array<s32, 10>>, 7> lines;
};
AiSection ai_section(ByteSpan ai);
// The section written: the header, the stamp, each present line in order (an empty one its count alone), zeros to 64
// bytes; +0x00 the size before the padding.
Bytes write_ai_section(const AiSection& s);
// A control point's heading word: the direction the line arrives at it in (from the point before: a straight's, or
// the end of the arc from it), 4096 a turn, in the section's frame.
s32 ai_heading(double dx_world, double dz_world);

} // namespace gt3r::course
