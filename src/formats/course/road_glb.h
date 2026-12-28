#pragma once

// A course's road surface as a layer of its .glb (docs/formats/gltf.md "Road"): the road's triangles, a glTF material
// per (surface material, flags) combination named readably ("surface tarmac", "surface grass wet"...), each vertex's
// light values and its index in the road as attributes of its own. Reading the layer back gives the road's own
// triangles with the materials, flags and light values the file now holds; the rest of the road section stays as it
// was. A road of another format turns into a RoadMesh, with names of its own (RoadSurfaceNames), the same way.

#include "base/bytes.h"
#include "formats/model/gltf_export.h"

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {
class GlbDocument;
}

namespace gt3r::course {

// The road's triangles: every vertex of the road in order (a segment's after the one before), and every triangle,
// its corners indices into `vertices`.
struct RoadMesh {
    struct Vertex {
        std::array<float, 3> pos{}; // GT3's axes, metres
        std::array<u16, 2> light{}; // the two per-vertex values (GTRW: attribute A and B)
    };
    struct Triangle {
        std::array<u32, 3> v{};
        u16 material = 0, flags = 0;
        u32 segment = 0; // the glTF mesh it goes into ("segment <n>")
    };
    std::vector<Vertex> vertices;
    std::vector<Triangle> triangles;
};

// The words of a road's surface names: a material value or a flag bit, its word and its color in a 3D program.
struct RoadSurfaceWord {
    u32 value = 0;
    const char* word = "";
    std::array<float, 3> color{};
};
struct RoadSurfaceNames {
    std::vector<RoadSurfaceWord> materials;           // by material value; others are named by their number
    std::vector<RoadSurfaceWord> flags;               // by bit; other bits are named "0x<bit>"
    std::vector<std::pair<const char*, u32>> aliases; // other words read for a material ("kerb")
    std::array<float, 3> unknown_color{0.6f, 0.1f, 0.6f};
};
// Gran Turismo 3's GTRW (docs/formats/course.md "GTRW: road surface").
const RoadSurfaceNames& gt3_road_surfaces();

// "surface <material>[ <flag>...]": "surface tarmac", "surface grass wet", "surface 8 0x4".
std::string road_surface_name(u16 material, u16 flags, const RoadSurfaceNames& names);
// A name road_surface_name writes, read back: case aside, words apart by spaces or underscores, a 3D program's
// ".001" suffix ignored. Empty when it is not one.
std::optional<std::pair<u16, u16>> parse_road_surface_name(const std::string& name, const RoadSurfaceNames& names);
// The flat color a surface shows in a 3D program: its material's, mixed toward each flag's.
std::array<float, 3> road_surface_color(u16 material, u16 flags, const RoadSurfaceNames& names);

// The layer: a mesh per segment ("segment <n>"), a primitive per surface in it, the vertices' attributes
// `_GT3R_VERTEX` (its index in RoadMesh::vertices) and `_GT3R_LIGHT` (its two light values, 0 to 65535), as floats.
GlbPlainLayer road_glb_layer(const RoadMesh& road, const RoadSurfaceNames& names, const std::string& layer = "road");

// The road of `original` with the materials, flags and light values of the .glb's road layer (a copy of `original`
// when the file has none). Each surface is read from its material's name when the name is one road_surface_name
// writes, else from the material's extras. The layer's triangles must be the road's own: the same corners
// (by `_GT3R_VERTEX`; without it, by position) in the same places. Throws FormatError otherwise, and on malformed
// files.
RoadMesh road_mesh_from_glb(ByteSpan glb, const RoadMesh& original, const RoadSurfaceNames& names,
                            const std::string& layer = "road");

// The road a .glb's road layer holds, its shape the layer's: `original` with the layer's surfaces and light values
// (reshaped false) when the layer's triangles are the road's own, as road_mesh_from_glb reads them; else the road of
// the layer's shape (docs/formats/gltf.md "Road"): the road's own vertices where the file puts them, new vertices after
// them (their light values the file's, else the nearest original vertex's), the road's own triangles the file still
// holds in their order, then the file's new ones, each in the segment its mesh is named for ("segment <n>"; numbers past
// the road's last make new segments, numbered on from it), a triangle in a mesh of another name in its own segment, a
// new one in the segment of the original vertex nearest its centre. `always_reshaped`: read the layer the second way even
// when its triangles are the road's own. Throws FormatError on malformed files.
struct RoadFromGlb {
    RoadMesh road;
    bool reshaped = false;
};
RoadFromGlb road_from_glb(ByteSpan glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer = "road",
                          bool always_reshaped = false);
RoadFromGlb road_from_glb(const GlbDocument& glb, const RoadMesh& original, const RoadSurfaceNames& names, const std::string& layer = "road",
                          bool always_reshaped = false);

// Gran Turismo 3: a GTRW block's triangles (each segment's vertices, then its triangles), and the block with
// another RoadMesh's materials, flags and light values written into it, every other byte as it was (the
// RoadMesh must have the block's own vertex and triangle counts).
RoadMesh gtrw_road_mesh(ByteSpan gtrw);
Bytes gtrw_with_road_mesh(ByteSpan gtrw, const RoadMesh& road);
// A GTRW block with what a course .glb's road layer holds (as it is when the file has no road layer): written in place
// when the layer's triangles are the road's own, else the block made again around the layer's road (gtrw_build).
Bytes gtrw_from_glb(ByteSpan glb, ByteSpan gtrw);
Bytes gtrw_from_glb(const GlbDocument& glb, ByteSpan gtrw);

} // namespace gt3r::course
