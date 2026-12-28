#pragma once

// Courses as glTF (docs/formats/gltf.md "Courses"): a course file's models exported into one .glb, a layer per
// model, with the road reflection's settings in an INI file beside it; and the road reflection of a course made
// from a .glb: its own road_reflection layers, or the scenery mirrored about its smooth surfaces (glTF roughness).
//
// The road reflection (docs/dev/RACE.md "Wet-road reflection"): a model of the scenery mirrored below the road
// (course slot 9) is drawn into a small picture, blurred, and laid over the frame where a mask model (slot 13,
// alpha-only: texel alpha x vertex alpha) lets it, with the settings of RoadReflectionSettings (Env0 +0xC10..+0xE7C).
// The models made here are the native ones' kind, so they convert into slots 9 and 13 and the settings into Env0.

#include "base/bytes.h"
#include "base/config.h"
#include "formats/course/course_file.h"
#include "formats/model/gltf.h"
#include "scene/model.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r::course {

// A course file's models, by layer (gltf_export.h GlbLayer), the slot each comes from. Every primitive is kept,
// the passes drawn over the scenery included (road sheen, environment passes, frame-alpha masks).
struct CourseLayer {
    int slot;
    const char* name;
};
inline constexpr CourseLayer kCourseLayers[] = {
    {1, "scenery"},  {5, "scenery2"},   {27, "course_line"}, {22, "backdrop"},          {21, "sky"},
    {24, "sky_low"}, {23, "sky_object"}, {9, "road_reflection"}, {13, "road_reflection_mask"},
};

// The road reflection pass's settings: Env0 +0x10 bits 16 and 17, +0xC10..+0xC54 and +0xE60..+0xE7C.
struct RoadReflectionSettings {
    int mode = 0x54;              // +0xC20 composite ALPHA mode: 0x54 (Cs - Cd) Ad + Cd ("mix"), 0x58 Cs Ad + Cd ("add")
    int width = 64, height = 128; // +0xC24 / +0xC28: the picture's size
    int blur = 1;                 // +0xC2C: blur passes
    // +0xC10..+0xC1C: the composite's colour and gain (Gran Turismo 4's pass multiplies the picture by them; Gran
    // Turismo 3's reads neither: 1 there).
    std::array<float, 3> tint{1, 1, 1};
    float gain = 1;
    std::array<float, 3> fog_rgb{}; // +0xC40 block: RGB, +0xC50 distance A, +0xC54 minimum visibility b (1: none)
    float fog_a = 0, fog_b = 1;
    bool cars = false, streaks = false; // Env0 +0x10 bits 0x10000 / 0x20000: mirrored cars, lamp streaks
    std::array<float, 3> streak_rgb{1, 1, 1}; // +0xE60..+0xE68
    float streak_gain = 0, width_head_on = 0, width_side = 0, cap = 0, length = 0; // E6C, E70, E74, E78, E7C

    // From a course's Env0 (slot 32); `tinted`: read the composite's colour and gain (+0xC10..+0xC1C).
    static RoadReflectionSettings from_env0(ByteSpan env0, bool tinted = false);
    // The [road_reflection] section of a course's settings file (docs/formats/gltf.md); keys it lacks keep their
    // default. Values out of range are clamped as from_env0 clamps them.
    static RoadReflectionSettings from_ini(const IniDocument::Section& section);
    // The section's lines (`tinted`: with the colour and gain), every value as it reads back exactly.
    std::string to_ini(bool tinted = false) const;
};

// A course file as one .glb (kCourseLayers that it has, and its road's triangles as the layer "road": road_glb.h) and,
// when it has the road reflection (slot 9), the INI text of its settings (`ini`: "[road_reflection]\n..."; empty
// without).
Bytes export_course_glb(ByteSpan course, const std::string& name, std::string* ini = nullptr);

// The sections of the course file a course .glb holds (`gt3tool course-import`): the sections it carries as they are,
// the road (slot 28) with the surfaces and light values of its road layer (road_glb.h), and each kCourseLayers layer
// it has made again from its meshes and native data (course_native.h). `slots`: only these sections (empty: every
// one); `models`: where the models the layers were made from go, by slot. A layer without native data (a model made
// in a 3D program) is made by plain_source (course_native.h) with the draw settings of GTM1 block `plain_like` (a
// course's scenery), and the sections that name the nodes of the model it replaces (node_list_slots) are left out, so
// the race draws it whole; without `plain_like` such a layer throws. Throws FormatError on malformed files.
std::array<Bytes, kSlotCount> course_sections_from_glb(ByteSpan glb, const std::vector<int>& slots = {},
                                                       std::array<scene::Model, kSlotCount>* models = nullptr,
                                                       ByteSpan plain_like = {});

// The sections naming model `model_slot`'s nodes: its visibility lists (slot 1: 2, 3, 4, 7, and the lamp glows' lists,
// 29; slot 5: 6; slot 9: 10; slot 13: 14).
std::vector<int> node_list_slots(int model_slot);

// How strongly a surface of glTF roughness `r` reflects: 1 at 0 (smooth), falling linearly to none at 0.5 and above
// (rough; Blender's default material is 0.5).
float road_reflectivity(float roughness);

struct RoadReflectionModels {
    scene::Model mirror; // the scenery mirrored below the road (slot 9's kind)
    scene::Model mask;   // the reflective surfaces, alpha-only: texel alpha x vertex alpha (slot 13's kind)
    bool empty() const { return mirror.meshes.empty() || mask.meshes.empty(); }
};

// The road reflection of a course .glb, in the frame load_glb_model gives its scenery: the file's road_reflection
// and road_reflection_mask layers when it has them, else made from its scenery (make_road_reflection). Empty when
// nothing in it reflects. Throws FormatError on malformed files.
RoadReflectionModels glb_road_reflection(ByteSpan glb);
RoadReflectionModels glb_road_reflection(const GlbDocument& glb);

// The road reflection of a scenery model whose surfaces have glTF roughness (`roughness`: per mesh, per primitive,
// the roughness and the texture of its texels' roughness, null for none: gltf.h GlbSurface):
// - the mask: every surface that reflects (road_reflectivity > 0), its vertex alpha the material's reflectivity, or
//   with a roughness texture a texture whose alpha is each texel's;
// - the mirror: every other surface (not the passes drawn over the scenery) mirrored about the height of the
//   reflective surface under it (the nearest one where none is under it), triangles wholly below it left out.
RoadReflectionModels make_road_reflection(const scene::Model& scenery, const std::vector<std::vector<GlbSurface>>& roughness);

} // namespace gt3r::course
