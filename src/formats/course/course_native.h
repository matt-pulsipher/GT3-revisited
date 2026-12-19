#pragma once

// A course model's native data in a .glb (docs/formats/gltf.md "Native data"), and a GTM1 block made back from a
// layer read from one.
//
// Exported, each material carries the packet it was built from ("native": its chunk kind, the packet's material and
// texture field, GIF tag and vertex attributes, the texture set number and the render state its node program set),
// and the layer what is not geometry: the node count, the 0x50-byte material records, the texture sets and their
// tables. Read back, each mesh is the program of its node (mesh.node): every primitive one draw of a chunk of its
// own, after the ops that set its state, inside a box cull of the mesh; its triangles strips in packets laid out as
// the disc's course packets are.

#include "base/bytes.h"
#include "formats/json.h"
#include "formats/course/course_textures.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "scene/model.h"

#include <string>
#include <vector>

namespace gt3r::course {

// The native data of model block `block` built with `recipes` (gtm1::Options::recipes): per recipe, the material's
// "native" object; the layer's.
struct NativeJson {
    std::vector<std::string> recipes;
    std::string layer;
};
NativeJson native_json(ByteSpan block, const std::vector<gtm1::PacketRecipe>& recipes);

// The block's parts for `model` (load_glb_model of a layer) and its `moving` parts, whose primitives' recipes index
// `recipes` and whose layer data is `layer`. A primitive without a recipe, or a mesh without a node, throws
// FormatError (naming it). The moving parts' nodes keep their programs; each chunk they draw is made from its part,
// the chunks numbered in their order after the others. The texture sets take the model's textures' pictures
// (edit_texture_set).
gtm1::Source native_source(const scene::Model& model, const std::vector<json::Value>& recipes, const json::Value& layer,
                           const gtm1::MovingParts* moving = nullptr);

// Where a texture of a model made in a 3D program was written: texture `texture` of the model as record `record` of
// texture set `set` (a texture drawn both with and without its alpha is written twice).
struct PlainTexture {
    int texture = -1;
    u32 set = 0, record = 0;
};

// The block for a model made in a 3D program, without native data (a layer whose root carries none): a node per mesh,
// in the model's order, then one more for each mesh with blended faces, so they are drawn after everything solid. Each
// primitive is drawn pre-lit: its texture times its vertices' colors, or the colors alone (glTF: COLOR_0 times the
// material's base color); opaque, cut out at its alpha_ref (kAlphaTest) or blended without depth writes (kAlphaBlend;
// kAdditive added); both faces with kDoubleSided. Passes that work over the exported model's own draws (reflections,
// sheen, masks), copied with its faces, are left out.
// The textures are written as 16 or 256 colors, each side the power of two at or below the picture's, at most kMaxSide,
// in sets no larger than `like`'s largest (a texture that is larger has its own); `placed` gets where each went.
// Packet settings and material records are those of a pre-lit packet of block `like` (chunk kind 0, vertex colors, no
// normals or second key frame). Throws FormatError when `like` has no such packet.
gtm1::Source plain_source(const scene::Model& model, ByteSpan like, std::vector<PlainTexture>* placed = nullptr);

} // namespace gt3r::course
