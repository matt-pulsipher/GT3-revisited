#pragma once

// A course's road block (GTRW, docs/formats/course.md "GTRW: road surface") made again around a road of another shape:
// the road's vertices and triangles as a RoadMesh holds them, each triangle in its segment. Everything else the block
// holds (the header's values, the markers, the start grid, the wall points and their lookup grid, the checkpoints, the
// placements and the lamps) is kept as the original block has it. Rebuilt from the road (docs/formats/gltf.md "Road"):
//
// - each segment's vertices (those its triangles use, in the RoadMesh's order) and triangles (in the RoadMesh's order);
// - each segment's neighbor list: for two segments of the original road whose shape is the original's, the original
//   lists; for any other pair, the original list's entry, or the two sharing a vertex position (to 1 mm);
// - each segment's checkpoint list: the original list when its shape is the original's; else the original list (if
//   the segment had one) and every checkpoint whose stretch to the next checkpoint overlaps one of the segment's
//   triangles (seen from above), with the stretch before and after it;
// - the triangle lookup grid: its breakpoints as the original's, widened in 8 m steps where a reshaped segment reaches
//   past them; every triangle listed in each cell its bounds overlap (in none when they lie wholly past the
//   breakpoints).
//
// A segment's shape is the original's when its vertex positions and its triangles' corners are the original segment's.
// A road keeping none of the original's triangles (no triangle with its three corners at original vertex positions) is a
// new road: its segments are the RoadMesh's alone, their lists and the triangle grid made from it (the grid's breakpoints
// from the road's lowest x and z rounded down to 8 m to the highest rounded up), and the wall grid made again (each wall
// point under the segment of the road triangle nearest it).
// Segment numbers stay: a RoadMesh segment past the original's last makes a new segment (any number between with no
// triangles is a segment without triangles), and a segment whose triangles are all gone stays, without triangles.

#include "formats/course/road.h"
#include "formats/course/road_glb.h"

#include <optional>

#include <vector>

namespace gt3r::course {

struct RoadBuildReport {
    size_t segments = 0;          // in the block made
    size_t new_segments = 0;      // past the original's last
    size_t reshaped_segments = 0; // of the original's, not in their original shape
    bool grid_widened = false;    // the triangle grid's breakpoints reach further than the original's
    bool new_road = false;        // none of the original's triangles: segments, lists and grids made from the road alone
};

// The layout of the block made anew (road_layout.h): each part given replaces the original's.
struct RoadLayoutEdit {
    // The wall point table (tags as the block holds them: road_layout.h wall_tags) and, per point, the road segment
    // the wall grid lists it under. The wall grid is made again over them (on the triangle grid's breakpoints).
    std::optional<std::vector<WallPoint>> walls;
    std::vector<u16> wall_segments;
    // The checkpoints (a ring when the block's +0x20 low byte is set) and the lap length (+0x18). Every segment's
    // checkpoint list is made again by the rule (the overlapping stretches with the one before and after).
    std::optional<std::vector<Checkpoint>> checkpoints;
    float length = 0;
    // The start grid's places, written over the table (the table grows before the segment table when they do not fit).
    std::optional<std::vector<GridSlot>> grid;
};

struct RoadBuildOptions {
    // Every segment taken as reshaped (the rules measured on a road of its own shape).
    bool every_segment_reshaped = false;
    const RoadLayoutEdit* layout = nullptr;
};

// The GTRW block `original` made again around `road` (vertices and triangles as gtrw_road_mesh gives them, with
// another shape). A block without lookup grids gets a triangle grid over the road (breakpoints every 8 m) and no wall
// grid. Throws FormatError when the block is malformed or a segment holds more than the block's records allow (65,535
// vertices or triangles, 20 neighbors).
Bytes gtrw_build(ByteSpan original, const RoadMesh& road, RoadBuildReport* report = nullptr, const RoadBuildOptions& options = {});

// The rules on their own, per segment of `road` (ascending lists): the segments sharing one of its vertex positions
// (to 1 mm); the checkpoints of block `gtrw` whose stretch to the next one overlaps one of its triangles seen from
// above, with the stretches before and after them (`either_side`) or alone.
std::vector<std::vector<u16>> road_segments_sharing_vertices(const RoadMesh& road);
// The squared distance from p to the triangle (a, b, c) (its nearest point: inside, on an edge or a corner).
double point_triangle_distance2(const std::array<float, 3>& p, const std::array<float, 3>& a, const std::array<float, 3>& b,
                                const std::array<float, 3>& c);
std::vector<std::vector<u16>> road_checkpoints_over(ByteSpan gtrw, const RoadMesh& road, bool either_side = true);

} // namespace gt3r::course
