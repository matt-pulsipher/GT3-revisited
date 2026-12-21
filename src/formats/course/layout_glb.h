#pragma once

// Reading the objects of a course .glb's "layout" layer (docs/formats/gltf.md "Layout") as a 3D program left them: the
// walls' loops, the places (empties), the checkpoint lines and the AI lines' chains of points, with the numbers the
// export gave each point and line (`_GT3R_*` attributes, the places' extras). The rules that make a game's own records
// from them are each game's (road_layout.h for GTRW); these are the parts the games share.

#include "formats/model/gltf_export.h"

#include <array>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace gt3r::course {

// The number in a name "<word> <n>" ("grid 3", "wall 12.001"); -1 when it has none.
long layout_name_number(const std::string& name, const std::string& word);
// Whether a name is `word`, "<word> ..." or "<word>.<copy>".
bool layout_named(const std::string& name, const std::string& word);
// A layer's meshes named for `word`, numbered ones first in number order, then the others in name order.
std::vector<const GlbPlainMesh*> layout_meshes_named(const GlbPlainLayer& layer, const std::string& word);
// Throws FormatError when `exported` (the layer as the course exports it) has lines (walls, checkpoint lines, AI lines)
// and `layer` (as the file holds it now) has none at all: a 3D program that left every line out (Blender exports lines
// only with Data > Mesh > Loose Edges). Deleting some lines is an edit; every one gone, places kept, is that loss.
void layout_require_lines(const GlbPlainLayer& layer, const GlbPlainLayer& exported);
// A mesh's float attribute of one component; nullptr when it has none.
const GlbPlainAttribute* layout_attribute(const GlbPlainMesh& m, const char* name);
// A vertex's value of an attribute (NaN: none).
float layout_value(const GlbPlainAttribute* a, u32 vertex);
// A vertex's index attribute (-1: none or not a whole number).
long layout_index(const GlbPlainAttribute* a, u32 vertex);

// A wall as the layer draws it: its points in order (a closed loop), each one's number (`_GT3R_WALL_POINT`, -1 none)
// and flags (`_GT3R_WALL_FLAGS`, 0 none).
struct LayoutWall {
    std::vector<std::array<float, 3>> pos;
    std::vector<long> number;
    std::vector<u16> flags;
};
// The "wall <n>" meshes' walls: each connected piece (a loop or a chain of two or more points) a wall, started at its
// lowest number and turned the way the numbers run; a piece without numbers turned so the road is on its left
// (`road_at(x, z)`: a road under the point, asked 1 m to each side of every line), an island (road on both sides) kept in
// the file's order unless the road is clearly on its right. The walls in order of their lowest numbers, numberless ones
// after. `fresh`: every number ignored. Throws FormatError when a point joins more than two lines.
std::vector<LayoutWall> layout_walls(const GlbPlainLayer& layer, bool fresh, const std::function<bool(float x, float z)>& road_at);

// A place (an empty named "<word> <n>"): its number (-1 none), place, yaw (the car faces its -z) and extras.
struct LayoutPlace {
    long number = -1;
    std::array<float, 3> pos{};
    float yaw = 0;
    std::string extras;
};
// The layer's places named for `word`, numbered ones first in number order.
std::vector<LayoutPlace> layout_places(const GlbPlainLayer& layer, const std::string& word);
// A place's exact values: those of its extras ({"x", "y", "z", "yaw"}) when it stands within 1 mm of them (the place) and
// within 1e-4 radians (the yaw); `fresh`: the place as the file draws it.
void layout_place_exact(LayoutPlace& p, bool fresh);

// A checkpoint line: its ends (`_GT3R_END` 0 first; `ends_known` when the line has both), its number
// (`_GT3R_CHECKPOINT` of both ends, -1 none) and distance (`_GT3R_DISTANCE` of both ends, NaN none).
struct LayoutCheckpointLine {
    std::array<float, 3> a{}, b{};
    long index = -1;
    bool ends_known = false;
    float distance = NAN;
};
// The lines of the "checkpoints" meshes, in the file's order. `fresh`: the numbers ignored.
std::vector<LayoutCheckpointLine> layout_checkpoint_lines(const GlbPlainLayer& layer, bool fresh);
// The lines in course order: by number, lines without one where they fit (after the checkpoint whose stretch passes
// nearest their middle); with none numbered and every one with a distance, by distance; with none numbered, a chain of
// nearest middles from the line nearest the pole place (x, z) ahead of it along `heading` (x, z). `ring`: the course is
// a lap (the last stretch closes it).
std::vector<LayoutCheckpointLine> layout_checkpoint_order(const std::vector<LayoutCheckpointLine>& lines, bool ring,
                                                          std::array<float, 2> pole, std::array<float, 2> heading);

// An AI line's control points in order: place, number (`_GT3R_AI_POINT`, -1 none) and the radius of the arc from it
// (`_GT3R_AI_RADIUS`, NaN none). Started at the lowest number, turned the way the numbers run. `fresh`: numbers ignored.
// Throws FormatError when the mesh is not one chain.
struct LayoutAiLine {
    std::vector<std::array<float, 3>> pos;
    std::vector<long> number;
    std::vector<float> radius;
};
LayoutAiLine layout_ai_line(const GlbPlainMesh& m, bool fresh);

} // namespace gt3r::course
