#pragma once

// Fast, seam- and material-preserving Quadric Error Metric (QEM) mesh simplifier for generating
// LOD 1 / LOD 2 meshes on high-poly .glb mod cars.

#include "scene/model.h"

#include <cstddef>

namespace gt3r::scene {

struct SimplifyOptions {
    // Maximum allowed normalized collapse error in unit-extent space (0 = unbounded). Stops
    // collapsing before glossy body panels distort when small locked parts remain.
    float max_error = 0.0f;
    // Drop disconnected micro-parts whose bounding-box diagonal is smaller than this fraction
    // of the mesh's overall extent (e.g. 0.015 drops <7 cm bolts/switches on a 4.5 m car).
    float min_part_fraction = 0.0f;
    // Minimum dot product between source and target vertex normals for a collapse to be allowed
    // (-1 = disabled; e.g. 0.75 preserves smooth shading across glossy curved car bodywork).
    float min_normal_dot = -1.0f;
};

// Returns a simplified copy of `src` reduced toward `target_triangles` triangles while keeping
// primitive boundaries, UV seams, open borders, smooth shading, and silhouettes intact.
// If `src` already has <= `target_triangles` triangles, returns `src` unchanged.
// If `out_prim_map` is non-null, fills it with the source primitive index for each output primitive.
Mesh simplify_mesh(const Mesh& src, size_t target_triangles, std::vector<u32>* out_prim_map = nullptr,
                   const SimplifyOptions& opt = {});

} // namespace gt3r::scene
