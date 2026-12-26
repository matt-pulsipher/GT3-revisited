#pragma once

// Binary glTF 2.0 (.glb) export of a decoded model, for 3D software such as Blender (car and
// course viewers, `gt3tool model --gltf`, `gt3tool course-obj ... glb`).
//
// The file follows glTF's conventions: +Y up, the model facing +Z, metres. That is GT3's frame
// turned half a turn about Y, the turn load_glb undoes, so an exported car body loads back as a
// mod car's body (docs/MODDING.md "Car models"). Each mesh is a node with its transform; each
// texture is an embedded PNG; vertex colours are COLOR_0, the bytes as the model holds them
// (prelit course scenery is lit by them, with KHR_materials_unlit). Materials are named for
// load_glb's recognition: "paint_..." for primitives that take the car colour, "brake_..." and
// "lamp_..." for lamps, "glass_..." for a car's blended lit surfaces.
//
// Every primitive's draw state goes into its material: glTF's own fields where glTF has one
// (alphaMode, alphaCutoff, doubleSided, KHR_materials_unlit, the sampler's filters and wraps,
// roughness and KHR_materials_specular from the lighting), the rest in the material's extras
// ("gt3r": flags, lighting, environment pass, fog...). load_glb_model reads a file back into the
// same model; docs/formats/gltf.md lists the mapping.
//
// Passes drawn over other geometry are left out unless asked for (`passes`): reflection
// (environment-map) passes unless `reflections`, and the frame-alpha, depth-only and multiply
// passes.

#include "scene/model.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r {

namespace gtm1 {
class MovingParts;
struct ClutSet;
} // namespace gtm1

struct GlbExportOptions {
    int lod = 0;              // the meshes of this LOD; -1: every LOD, each under a node "LOD <n>"
    bool reflections = false; // keep the reflection passes (they repeat the surfaces they shine on)
    // Keep every primitive, passes over other surfaces included (reflections, road sheen, frame-alpha masks, depth-only
    // and multiply passes), each in the place it is drawn: the file holds the whole model (course export).
    bool passes = false;
    // A wheel's rim, named for the rim loader (wheel_model.h): no "glass_" (a rim's blended surfaces are see-through
    // spokes, not windows), and when the rim draws reflection passes, its opaque surfaces "chrome_", which loads them
    // back with a shine and reflections of their own (the passes themselves are left out, as above).
    bool rim = false;
    // For files that go back into the game's own data (courses), attributes of our own that load_glb_model reads: the
    // vertex colors (_RGB, _ALPHA: floats, 0xFF as 1), taken where COLOR_0 still holds them within 3 / 255 (a 3D program
    // that stores colors as 8-bit sRGB, as Blender does, gives COLOR_0 back up to 2 / 255 off); the texture coordinates
    // (_TEXCOORD), taken where TEXCOORD_0 is within 1e-5 (stored as 1 - v, small ones come back a little off); the
    // normals (_NORMAL), taken where NORMAL is within 0.02; which of those are -0 (_NEGATIVE_ZERO: a 3D program keeps no
    // -0); and each vertex's number (_VERTEX), which welds the copies a 3D program splits a vertex into (its corners'
    // normals kept a little apart).
    bool exact_colors = false;
};

Bytes export_glb(const scene::Model& model, const GlbExportOptions& opt = {});

// Several models in one file, each under a root node named `name` (extras "gt3r": {"layer": name}):
// a course's scenery, backdrop, sky and road-reflection models (formats/course/course_glb.h).
// load_glb_model reads one layer back; load_glb, by default, only the "scenery" layer and nodes
// outside any layer.
struct GlbLayer {
    const scene::Model* model = nullptr;
    std::string name;
    // The layer's moving parts (left out of `model`): nodes whose draws the animators move, each as glTF
    // animations a 3D program plays and with the exact data in extras (docs/formats/gltf.md "Moving parts").
    const gtm1::MovingParts* moving = nullptr;
    // The color (CLUT) animations of the model's textures (ClutSet::first indexes `model`'s textures): their
    // timing and texels in extras, each animation's colors as a picture (docs/formats/gltf.md "Color animations").
    const std::vector<gtm1::ClutSet>* clut_sets = nullptr;
    // The native data the model was built from, as JSON (docs/formats/gltf.md "Native data"): per
    // scene::Primitive::recipe, an object for the material's extras ("native"), and one for the layer's.
    const std::vector<std::string>* native = nullptr;
    std::string native_layer{};
};
// `blobs`: data carried as it is (a course file's other sections), in the extras of a root node "course data"
// ("gt3r": {"blobs": [{"name", "data" (base64)}]}); glb_blobs reads them back.
struct GlbBlob {
    std::string name;
    ByteSpan data;
};
// A layer of plain triangles or lines: no textures and no draw state, each primitive drawn with a flat, unlit material
// of its own name and extras, the vertices with attributes of the caller's own (names starting with "_", float
// components): a course's road surface (formats/course/road_glb.h), its walls and lines (formats/course/road_layout.h).
// Each mesh is a node under the layer's root, and so is each empty (a node without a mesh: a place and a heading).
// load_glb and load_glb_model read none of it; glb_plain_layer reads it back.
struct GlbPlainMaterial {
    std::string name;
    std::array<float, 3> color{1, 1, 1}; // baseColorFactor (linear)
    std::string extras;                  // a JSON object, the material's extras "gt3r" (empty: none)
};
struct GlbPlainAttribute {
    std::string name;   // "_..."
    int components = 1; // 1 to 4: SCALAR, VEC2, VEC3, VEC4
    std::vector<float> values; // components per vertex
};
struct GlbPlainPrimitive {
    int material = 0;          // in GlbPlainLayer::materials
    std::vector<u32> indices;  // triangles (or with `lines`, pairs), into the mesh's vertices
    bool lines = false;        // glTF mode LINES (Blender keeps them as edges)
};
struct GlbPlainMesh {
    std::string name;
    std::vector<float> positions; // x, y, z per vertex, GT3's axes (written turned into glTF's, as every model is)
    std::vector<GlbPlainAttribute> attributes;
    std::vector<GlbPlainPrimitive> primitives;
};
// An empty: its place (GT3's axes) and its turn about the vertical (radians; 0 faces GT3's +z, glTF's -z, the axis
// Blender shows as +y), and extras "gt3r" of its own.
struct GlbPlainEmpty {
    std::string name;
    std::array<float, 3> position{};
    float yaw = 0;
    std::string extras; // a JSON object (empty: none)
};
struct GlbPlainLayer {
    std::string name;
    std::vector<GlbPlainMaterial> materials;
    std::vector<GlbPlainMesh> meshes;
    std::vector<GlbPlainEmpty> empties;
    std::string extras; // a JSON object's members for the root's extras "gt3r" besides "layer" (empty: none)
};

Bytes export_glb_layers(const std::vector<GlbLayer>& layers, const GlbExportOptions& opt = {},
                        const std::vector<GlbBlob>& blobs = {}, const std::vector<GlbPlainLayer>& plain = {});

} // namespace gt3r
