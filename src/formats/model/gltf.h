#pragma once

// Binary glTF 2.0 (.glb) import for mod car bodies and rims (docs/MODDING.md "Car
// models", "Adding wheels"). Triangle meshes with positions, normals (computed when missing),
// one UV set, vertex colours, node transforms, and materials with a base
// colour factor, an embedded PNG base colour texture and an alpha mode (BLEND
// blended, MASK cut out at alphaCutoff).
//
// Axes: glTF's convention (+Y up, the model faces +Z, metres) is turned into
// GT3's (+Y up, nose towards -Z, +X to the car's right) by a half turn about
// Y. The origin should be the wheelbase midpoint on the ground, like GT3's
// own car models.
//
// A material with export_glb's draw state (its "gt3r" extras, docs/formats/gltf.md) is drawn with that state
// exactly; KHR_materials_unlit makes a primitive unlit (vertex colours only).
//
// A material without that state is lit as its role's (GlbRoleLooks), and its colours (base colour factor, vertex
// colours, emissive factor) are glTF's linear ones, shown sRGB-encoded as a 3D program shows them.
//
// Materials are recognised by name (case-insensitive substring):
//   paint, body        car paint: takes the chosen paint colour, reflective
//   glass, window      tinted glass (alpha blended when its alpha < 1), reflective
//   chrome, metal      its base colour, reflective (not where cut out)
//   brake, tail        rear lamps: light up while braking
//   head, lamp, light  lamps: self-lit
//   anything else      lit with its base colour (trim, tyres, grille...)

#include "base/reader.h"
#include "formats/json.h"
#include "formats/model/gltf_export.h"
#include "scene/model.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gt3r {

namespace texture_pack {
class Pack;
}
namespace gtm1 {
class MovingParts;
struct ClutSet;
} // namespace gtm1

// A material's lighting and reflection, set by name (a mod car's [material.<name>] sections, docs/MODDING.md
// "Material settings"): the values a car model of the game's own holds for each of its materials, in place of
// the ones load_glb gives a material by its role or reads from its "gt3r" extras. Unset fields keep those.
struct GlbMaterialSettings {
    std::string name; // matches each material whose name contains it, ignoring case; the longest match wins
    // Lighting (scene::Material), RGB 0.. : ambient and diffuse weight the base colour, specular adds the
    // highlight, emission glows. shininess picks the highlight's exponent: GT3 has three, under 6 (4),
    // under 12 (8) and 12 or more (16).
    std::optional<std::array<float, 3>> ambient, diffuse, specular, emission;
    std::optional<float> shininess;
    // The reflection pass over the material: its weight (0..1, the pass's vertex colours; 0: none, so any
    // material can reflect or stop reflecting) and its weight rows, weight = c0 + c1 min(V.N, 0) per colour
    // (scene::Primitive::env_c0, env_c1). On a pass the file holds itself (an export's "env" materials), the
    // settings matching that pass's own name apply to it.
    std::optional<float> reflection;
    std::optional<std::array<float, 3>> reflection_c0, reflection_c1;
};

// Reads one key of a material's settings: 1 known, 0 not a key of a material, -1 a bad value (`error` says why).
int parse_glb_material_key(GlbMaterialSettings& s, const std::string& key, const std::string& value, std::string* error);
// The settings for a material name: the entry with the longest name contained in it (ignoring case), or null.
const GlbMaterialSettings* glb_material_settings(const std::vector<GlbMaterialSettings>& all, const std::string& material);

// How a material that holds no draw state of its own (no "gt3r" extras: a model made in a 3D program) is lit and
// reflects, by the role its name gives it (above). Its base colour is weighted as a car model of the game's own
// weights its colours: lit colour = emission + ambient x the light's ambient + diffuse x the lights' diffuse x
// max(N.L, 0) + specular x their specular x max(N.H, 0)^(shininess's exponent) (scene::Material).
struct GlbRoleLook {
    float ambient = 1, diffuse = 1, specular = 0, shininess = 0;
    float emission = 0;   // a glow of its own; on brake lamps, while braking (scene::Material::lamp_emission)
    float reflection = 0; // the weight of the reflection pass made over it (0..1; 0: none)
};
// The defaults are Gran Turismo 3's own cars (US 1.10, all 242 car models, each paint's set of materials: the test
// glb_body_role_looks_disc measures them): ambient 1, diffuse 1 and no highlight is the most common state of every
// kind of surface, the painted body (the triangles under a reflection pass), the windows, the reflective rims and
// the rest of the body; the paint's and the windows' reflection passes are at full weight (vertex colour 255), the
// rims' at 153 / 255; the lamps' materials that glow have an emission of 1, as the brake lamps' (their lamp
// emission). Gran Turismo 4 Revisited gives its own game's.
struct GlbRoleLooks {
    GlbRoleLook paint{1, 1, 0, 0, 0, 1};
    GlbRoleLook glass{1, 1, 0, 0, 0, 1};
    GlbRoleLook metal{1, 1, 0, 0, 0, 153.0f / 255.0f};
    GlbRoleLook brake_lamp{1, 1, 0, 0, 1, 0};
    GlbRoleLook lamp{1, 1, 0, 0, 1, 0};
    GlbRoleLook plain{1, 1, 0, 0, 0, 0};
};

struct GlbOptions {
    std::optional<std::array<float, 3>> paint; // replaces the paint materials' colour (0..1)
    bool reflections = true;                   // environment-map passes on paint and glass
    u32 max_texture_dim = 8192;                // larger embedded images are rejected (downloads: 2048)
    // A livery (race/custom_paints.h): its pictures over the textures, keyed by the embedded images as they
    // decode (glb_livery_textures). A texture one covers shows the picture as painted: the base colour (the
    // paint) of its material goes into the texture under the picture instead of the vertex colours.
    const texture_pack::Pack* livery = nullptr;
    // The paint colour the pictures were painted over (the livery's paint; unset: the materials' own).
    std::optional<std::array<float, 3>> livery_paint;
    // The layer of a file of several (export_glb_layers) whose nodes are loaded; empty: the nodes outside any layer
    // and the "scenery" layer (a course's other layers, such as the road reflection, are not part of its scenery).
    std::string layer;
    // A car's body: the nodes an export wrote for the car's wheels (extras "gt3r" carWheel) are left out, as the car
    // draws its own wheels.
    bool car_body = false;
    // Lighting and reflections set per material by name (GlbMaterialSettings).
    std::vector<GlbMaterialSettings> materials;
    // How the materials without draw state of their own are lit and reflect, by role (under `materials`).
    GlbRoleLooks looks;
    // The weight rows (c0, c1) of every reflection pass whose material settings give none: the passes the loader makes
    // (default 1, 0.8) and those the file holds. Gran Turismo 4 Revisited gives (1, 0), the rows its course's factors
    // replace, as Gran Turismo 4 weighs a car's reflections; a material's own rows stay, like a draw's own factors.
    std::optional<std::array<float, 2>> reflection_rows;
    // Generate LOD 1 and LOD 2 meshes when an external .glb only provides LOD 0 and exceeds the
    // high-poly threshold. Never alters LOD 0; skipped if the file already authors LOD 1 or LOD 2,
    // and a level that stays near the size of the one before it is left out.
    bool generate_lods = false;
};

// Mesh "body" (all materials), plus "body_env" (reflection passes) when
// enabled. Throws FormatError on malformed files.
scene::Model load_glb(ByteSpan file, const GlbOptions& opt = {}, const std::string& name = {});

// A file export_glb wrote, read back as the model it was written from (docs/formats/gltf.md): one mesh per mesh
// node (its name, transform, LOD and GTM1 node), every primitive's draw state from its material, the vertex
// colours' bytes as they are, the textures in the model's order with their sampling flags. Nodes and materials
// without the exported state load with glTF's own fields. `layer`: the layer of a file of several (empty: the
// nodes outside any layer). Throws FormatError on malformed files and when the layer is missing.
// `surfaces` (when given) receives each primitive's glTF roughness, per mesh and primitive of the model.
struct GlbSurface {
    float roughness = 1;                                  // roughnessFactor
    std::shared_ptr<const scene::Texture> roughness_map; // metallicRoughnessTexture (roughness in green), null for none
};
// `moving` (when given) receives the layer's moving parts (GlbLayer::moving), left out of the model; without it
// they are in the model as they stand at the start, after its other meshes. `clut_sets` (when given) receives its
// color animations (GlbLayer::clut_sets).
// `native` (when given) receives the native data the layer was exported with (GlbLayer::native): the layer's, and
// each material's that has one, which its primitives' scene::Primitive::recipe indexes.
struct GlbNative {
    json::Value layer;
    std::vector<json::Value> recipes;
};
scene::Model load_glb_model(ByteSpan file, const std::string& layer = {}, u32 max_texture_dim = 8192,
                            std::vector<std::vector<GlbSurface>>* surfaces = nullptr, gtm1::MovingParts* moving = nullptr,
                            std::vector<gtm1::ClutSet>* clut_sets = nullptr, GlbNative* native = nullptr);

// The data export_glb_layers carried as it is (GlbBlob), by name, in its order.
std::vector<std::pair<std::string, Bytes>> glb_blobs(ByteSpan file);

// The layers of a file export_glb_layers wrote, in its order (empty for a file of one model), then the other root
// nodes by their names: in such a file a root without a layer of its own (an object made in a 3D program) is the layer
// its name says when no exported one is.
std::vector<std::string> glb_layers(ByteSpan file);

// What in the file's extras a 3D program's custom properties cannot hold as written (Blender then keeps that object's
// whole "gt3r" as text, which every reader here refuses): a list mixing kinds (numbers, texts, true/false, objects,
// lists), null in a list, a whole number outside 32 bits, a name over 63 bytes. Each problem as "<where>: <what>"; empty
// when there is none. Every file the exporters write has none (docs/formats/gltf.md "Through Blender").
std::vector<std::string> glb_extras_problems(ByteSpan file);

// A plain layer (gltf_export.h GlbPlainLayer) as the file holds it now, a 3D program's edits included: a mesh per
// node with a mesh, its world transform applied and back in GT3's axes; per mesh the vertices of its primitives (a
// primitive using the same POSITION accessor as an earlier one shares its vertices), every attribute whose name
// starts with "_" (as floats; a primitive without one gives its vertices NaN), and per primitive its material (in
// `materials`: every material the layer's primitives use, each with its name, base color and extras "gt3r" as JSON
// text) and its triangles, or its lines (LINES, LINE_STRIP and LINE_LOOP primitives, as pairs); and every node without
// a mesh as an empty, its world place and the turn about the vertical of its -z axis (GlbPlainEmpty). The layer's
// extras are not read back. Throws FormatError on malformed files and when
// the layer is missing.
GlbPlainLayer glb_plain_layer(ByteSpan file, const std::string& layer);

// Several reads of one file (for example, a course's models, road and layout).
// Parse and validate its JSON once. The file's bytes must stay alive and unchanged
// for the lifetime of the document. Decoded models and blobs own their data.
class GlbDocument {
public:
    explicit GlbDocument(ByteSpan file);
    explicit GlbDocument(const Bytes&&) = delete;
    ~GlbDocument();

    // As load_glb_model, glb_blobs, glb_layers and glb_plain_layer above.
    scene::Model model(const std::string& layer = {}, u32 max_texture_dim = 8192,
                       std::vector<std::vector<GlbSurface>>* surfaces = nullptr, gtm1::MovingParts* moving = nullptr,
                       std::vector<gtm1::ClutSet>* clut_sets = nullptr, GlbNative* native = nullptr) const;
    std::vector<std::pair<std::string, Bytes>> blobs() const;
    std::vector<std::string> layers() const;
    GlbPlainLayer plain_layer(const std::string& layer) const;

private:
    struct Data;
    std::unique_ptr<const Data> data_;
};

// A texture a livery can cover, as its template shows it: the picture a primitive's material draws in `paint`
// (unset: the materials' own base colours), and where the body uses it.
struct GlbLiveryTexture {
    u64 key = 0;        // of the embedded image as it decodes (texture_pack::key_of), whatever the paint
    std::string name;   // the image's name, or its material's
    u32 width = 0, height = 0;
    std::vector<u32> rgba; // times the base colour: the first paint material's drawing it, else the first material's
    bool paint = false;    // a paint material draws it
    bool blank = false;    // no image: paint materials without a texture (1x1; their UVs still place a picture)
    struct Triangle {
        float uv[3][2];
        float normal[3]; // GT3 axes, the three corners' sum
    };
    std::vector<Triangle> triangles;
};
// The textures of a .glb's triangles with UVs: every embedded PNG drawn, one per key, and the paint materials
// that have none. Throws FormatError on malformed files.
std::vector<GlbLiveryTexture> glb_livery_textures(ByteSpan file, const std::optional<std::array<float, 3>>& paint,
                                                  u32 max_texture_dim = 8192);

// The same .glb with every image our own: each embedded PNG decoded and encoded again by our
// PNG encoder, every other image (JPEG, or a file beside it) a 1x1 white PNG (what load_glb
// draws for them anyway), the sender's image bytes zeroed in the binary buffer where no
// accessor reads them. For a downloaded car (game/mod_package.h), so whatever else opens the
// file reads only what our encoder wrote. Throws FormatError on malformed files.
Bytes reencode_glb_images(ByteSpan file, u32 max_texture_dim);

// The images of a .glb that load_glb does not read and draws white: a JPEG (or any type but PNG)
// and an image in a file beside it, one line each for the modder ("texture \"door\": JPEG,
// shows white (use PNG)"). Reads only the JSON chunk; empty when the file is
// no .glb.
std::vector<std::string> glb_image_warnings(ByteSpan file);
// The same from an open file, of which it reads the start and the JSON chunk; all of it only when another
// chunk comes first. Throws FormatError when the file cannot be read.
std::vector<std::string> glb_image_warnings(Reader& file);

} // namespace gt3r
