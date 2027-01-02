#pragma once

// "GTM1" model container: the PS2 geometry format shared by car bodies
// (cars/<tod>/<id>), wheels (wheel/<id>, "GTTW" wrapper) and course meshes.
// See docs/formats/car_model.md for the full layout. All offsets below are
// relative to the "GTM1" magic.
//
//   0x10 u16 node count          0x20 u32 node program offsets[node count]
//   0x12 u16 chunk count         0x24 u32 chunk offsets[chunk count]
//   0x14 u16 material count      0x28 u32 material block (0x50 bytes each)
//   0x16 u16 texture set count   0x2C u32 Tex1 set offsets[texture set count]
//   0x18 u16 texture LOD count   0x30 u32 bounding spheres (16 bytes per node)
//                                0x34 u32 per-texture-LOD set tables (or 0)
//                                0x3C u32 texture animation list (or 0)
//
// Node programs are a small bytecode (draw chunk, LOD switch, bbox culling,
// matrix stack, render state, texture set select). Chunks are lists of VIF
// packets that feed the VU1 renderer: float positions, strip lengths,
// normals or colours, float ST coordinates, plus a GIF tag.

#include "formats/clut_animation.h"
#include "formats/ps2/vif.h"
#include "scene/model.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::texture_pack {
struct Image;
class Pack;
} // namespace gt3r::texture_pack

namespace gt3r::gtm1 {

using Matrix = std::array<float, 16>; // row-vector convention: v' = v * M (rows r0..r3)

struct Packet {
    u32 offset = 0; // relative to the GTM1 start
    u32 qwc = 0;
    u16 mat = 0;    // bits 0-8: texture index + 1 in the current set (0 = none, 0x1FF = runtime slot);
                    // bits 9-15: material index + 1 (0 = none, 0x7F = runtime slot)
};

// 0x50-byte material record: rows ambient, diffuse, specular, emission (vec4 each),
// +0x40 shininess, +0x44 flags (bit 0 = lamp: the car scales its rows by a global
// tint, emission x lamps on / 4).
struct Material {
    float rows[4][4] = {};
    float shininess = 0;
    u32 flags = 0;
};

// Primitive flag set by build_model on packets whose material has flag bit 0
// (tinted at run time by the car colour).
constexpr u32 kTintable = scene::kTintable;

struct Chunk {
    u32 offset = 0;
    u16 flags = 0;  // low byte: vertex layout / pass type, high byte: flags (see docs)
    u16 vertex_count = 0;
    u16 triangle_count = 0;
    std::vector<Packet> packets;
};

// A car model's callback (the game's car model callback: the values the car code sets every frame, read by op 0x06 ids
// 1-10; id 0 is the brake pedal, RunParams::brake). Ids 1-8 set the phase of the next op 0x35 (clamped to 0..1); every
// id takes a branch (out of range: none). GT3's ids: 1-4 the wheels' flap pendulums (FL, FR, RL, RR: rally cars' mud
// flaps, race cars' aerials), 5 the steering (formula cars' driver's arms and wheel), each with branch 0. The later builds'
// (Gran Turismo Concept): 6 the active wing (branch 0); 7 the pod's tail, branch 0 with its lean as the phase, or, while
// the lean is level (0.5), branch 1 with its nod; 8 the pod's lamps, the branch their class and the phase their fade's
// weight; 9 and 10 the pod's mood, as the branch (10 also picks the model's CLUT animations of that group).
inline constexpr u32 kCallbackIds = 11;
struct CarCallback {
    std::array<float, kCallbackIds> phase{};
    std::array<int, kCallbackIds> branch{};
    bool operator==(const CarCallback&) const = default;
};
constexpr bool callback_sets_phase(u32 id) { return id >= 1 && id <= 8; }
// The ids whose branch the values pick (the others take branch 0).
constexpr bool callback_branches(u32 id) { return id >= 7 && id < kCallbackIds; }
// The values before the race sets any (the menus): flaps 0, steering 0.5, wing in, tail level (branch 1, nod 0.5), lamps
// class 0, mood 0.
constexpr CarCallback car_callback_defaults() {
    CarCallback c;
    c.phase[5] = 0.5f;
    c.phase[7] = 0.5f, c.branch[7] = 1;
    return c;
}
inline constexpr CarCallback kCarCallbackDefaults = car_callback_defaults();
// Per callback id the branch a draw is under (RunParams::every_branch), -1 none.
using CallbackBranches = std::array<s8, kCallbackIds>;
inline constexpr CallbackBranches kNoBranches{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};

// One draw issued by a node program.
struct Draw {
    u32 chunk = 0;
    u32 texset = 0;      // index into Gtm1::texsets
    Matrix matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    bool has_matrix = false;
    u32 op = 0;          // offset of the draw op (0x04 / 0x05 / 0x35) in the block
    // Op 0x35 u16 base, u16 count: an animated chunk range. The phase op 0x34 set (f32, clamped
    // to 0..1) picks chunk base + min(phase x count, count - 1) (truncated) and the weight of its
    // second key frame, phase x count - that index (morph chunks: (1 - w) key 0 + w key 1).
    u32 range_base = 0, range_count = 0;
    float morph = 0;
    // Car models: the op 0x06 callback id (1-8, RunParams::callback) that set that phase; 0 = op 0x34
    // (or nothing).
    u8 phase_id = 0;
    // RunParams::every_branch: the branch of each callback id (7-10) the draw is under, -1 none.
    CallbackBranches when = kNoBranches;
    // Render state at the time of the draw (node program ops):
    //   op 0x20 u8 mode, u8 fix: GS ALPHA register (A|B<<2|C<<4|D<<6, FIX).
    //     0x44 = (Cs-Cd)*As+Cd (normal), 0x58 = Cs*Ad+Cd (additive, weighted by
    //     the frame buffer's alpha; used by the course road sheen passes).
    //   op 0x24 u32: GS FBMSK (frame buffer write mask, bit set = not written).
    //     0x00FFFFFF = alpha-only pass (course shadow masks that only feed the
    //     sheen weighting), 0xFF000000 = colour-only (decals keep the alpha).
    u8 alpha_mode = 0x44;
    u8 alpha_fix = 0; // op 0x20's second byte: ALPHA.FIX
    u32 fb_mask = 0;
    //   ops 0x36 f / 0x37 vec4: reflection row C0 (f -> (f, f, f, 1)); 0x32 f / 0x33 vec4:
    //   row C1 (f -> (f, f, f, 0)). Reflection (env-normal) packets are weighted per vertex
    //   by C0 + C1 min(V.N, 0) (V the unit view vector). C0 = 1, C1 = 0 on node entry here.
    std::array<float, 4> env_c0{1, 1, 1, 1}, env_c1{0, 0, 0, 0};
    //   op 0x31 vec3: the point chunk kind 3 (the panoramic environment lookup) is yawed towards
    //   (from the camera); it stays set for the rest of the run.
    bool pano_set = false;
    std::array<float, 3> pano{0, 0, 0};
    //   op 0x21 u32: the GS fog colour (FOGCOL: R | G << 8 | B << 16) for the draws after it, in
    //   place of the scene's; op 0x22 keeps the colour in force, op 0x23 puts the kept one back (a
    //   node keeps the one it was entered with). Unset: the scene's (render::DrawOptions::fog_color).
    std::optional<u32> fog_rgb;
    //   ops 0x1A / 0x1B: alpha test on / off (GS TEST.ATE; render flag 4).
    //   op 0x1C u8 method, u8 ref: TEST.ATST / AREF (ref in GS units, 0x80 = 1.0).
    //   ops 0x1D / 0x1E: destination alpha test on / off (TEST.DATE; render flag 3).
    // State on entry to a node: ATE on, (ATST 6 = GREATER, AREF 0x20), DATE off (the
    // car and wheel programs restore exactly this before they end).
    bool alpha_test = true;
    u8 alpha_test_method = 6;
    u8 alpha_test_ref = 0x20;
    bool dest_alpha_test = false;
    //   op 0x2F u8: TEST.AFAIL, what a pixel failing the alpha test still writes:
    //     0 KEEP (nothing), 1 FB_ONLY (RGBA), 2 ZB_ONLY (depth), 3 RGB_ONLY (colour,
    //     no alpha, no depth). Course foliage: ABE + GREATER 0x7F + RGB_ONLY, i.e. the
    //     opaque texels write depth, the translucent edges blend without it.
    u8 alpha_fail = 0;
    //   ops 0x25 / 0x26: depth write off / on (ZBUF.ZMSK).
    bool depth_write = true;
    //   ops 0x17 / 0x18: depth test on / off (render state 5; 0x17 only when the global
    //     depth-test flag is set).
    bool depth_test = true;
    //   ops 0x2D / 0x2E: back-face culling on / off (render state 0xF; on at stream entry).
    //     Course flags and banners turn it off around their animated chunks.
    bool cull = true;
    bool operator==(const Draw&) const = default;
};

struct RunParams {
    int lod = 0;          // op 0x07 LOD switch branch (clamped to the branch count)
    int selector = 0;     // op 0x06 switch value (out-of-range = take no branch)
    // Op 0x06 switches with selector id 0 (the u16 after the opcode) read the car's
    // "brake pressed now" state instead: branch 1 = brake lamps lit (GT3's lens swap).
    bool brake = false;
    int texture_lod = 0;  // per-texture-LOD set table (0x34), clamped
    // Operand values written by the +0x3C animators (AnimatedNodes), by operand offset in the
    // block, as raw bits: f32 for ops 0x14 / 0x15 / 0x16 / 0x34, u16 for op 0x05.
    const std::map<u32, u32>* operands = nullptr;
    // Told which of `operands` the run reads, with their values, in order (null: not wanted).
    std::vector<std::pair<u32, u32>>* operands_read = nullptr;
    // Car models: the car's callback values for op 0x06 ids 1-10 (CarCallback). nullptr: they are
    // plain switches (selector).
    const CarCallback* callback = nullptr;
    // With `callback`: every branch of ids 7-10 is run, each draw knowing the branches it is under (Draw::when), instead
    // of the one the values pick (Options::morphs keeps those draws apart).
    bool every_branch = false;
};

// Skinned models (the riders of the bike/ folder on later discs of this engine). Header +0x40
// points at the skeleton: one 4x4 matrix per bone, model space -> the bone's space in the
// stored pose (the inverse bind matrices; they run up to the next block). The packets of such
// a model unpack a GIF tag, strip lengths and S,T only; the vertices follow the VIF data:
//
//   u16 vertex count (the strips' total)   u16 0x80 | 0x40: where the normals go (0x80 lit,
//                                              0x40 the reflection pass's normal in the UV slot)
//   groups until the count is reached:
//     u16 vertices in the group | 0x8000 when another group follows
//     u16 4                      u8 bone[4]
//     per vertex 40 bytes: f32 position[3], f32 normal[3], f32 weight[4] (one per bone; 1 in sum,
//     or a little less: a vertex on more than four bones keeps its four largest)
//
// Positions and normals are in model space in the stored pose, so the packet decodes to that
// pose as it is; a pose is the weighted sum over the bones of vertex x inverse bind x bone.
struct SkinWeights {
    std::array<u8, 4> bones{};
    std::array<float, 4> weights{};
};

// A decoded VIF packet, vertices in strip order.
struct DecodedPacket {
    std::vector<scene::Vertex> vertices;
    std::vector<SkinWeights> skin; // skinned packets: one per vertex; empty otherwise
    std::vector<u32> strips;       // vertex count per triangle strip
    ps2::GifTag tag;
    ps2::Prim prim;
    // Morph packets: key frame 1 (positions V3-32 @0x20, S,T @0x60, normals V3-32 or colours
    // V4-8 @0xA0; other attributes as key 0); empty otherwise.
    std::vector<scene::Vertex> key1;
    bool has_normals = false;      // V3-32 at 0x80 (lit)
    bool has_colors = false;       // V4-8 at 0x80 (pre-lit)
    bool has_uv = false;           // V2-32 at 0x40
    bool env_normals = false;      // V3-32 at 0x40 (reflection pass: normal used for the env map)
    bool morph = false;            // a second key frame is present (key1)
    u32 raw_rgb_max = 0;           // largest raw vertex colour channel (0x80 = 1.0; up to 0xFF = 2.0)
    // A colour factor past 0x80 (raw_rgb_max): the vertices' RGB are the GS bytes as they are,
    // for the renderer to scale by 255/128 (scene::kVertexColor2x); untextured pre-lit packets,
    // shown as they are, never.
    bool rgb_2x = false;
};

// A texture set table's empty slot (Gtm1::texset_tables).
inline constexpr u32 kNoTexset = 0xFFFFFFFFu;

// The operand bytes after node program op `op`: -1 for ops whose operands vary (0x00 end, 0x06, 0x07, 0x08, 0x09,
// 0x0A), -2 for an op no model has.
int fixed_operand_bytes(u8 op);

class Gtm1 {
public:
    static bool is_gtm1(ByteSpan data);
    // `data` must start at the "GTM1" magic and cover the whole block.
    static Gtm1 parse(ByteSpan data);

    ByteSpan data;
    std::vector<u32> nodes;                 // program offsets
    std::vector<std::array<float, 4>> spheres; // per node: centre xyz, radius
    std::vector<Chunk> chunks;
    std::vector<Material> materials;        // base set (+0x28): used when no paint set applies
    std::vector<std::vector<Material>> paint_materials; // +0x38[colour] (count +0x1A): the set for each paint
    // The material set for paint colour `paint` (the base set when the model has none for it).
    const std::vector<Material>& materials_for(int paint) const {
        return paint >= 0 && size_t(paint) < paint_materials.size() ? paint_materials[size_t(paint)] : materials;
    }
    std::vector<u32> texsets;               // Tex1 offsets (distinct, in table order; data that is not a Tex1 = a set
                                            // without textures); 0xFFFFFFFF in tables = empty slot
    std::vector<std::vector<u32>> texset_tables; // [texture LOD][set index] -> index into texsets

    // The +0x3C animation list (docs/formats/course.md): values the game advances every frame
    // and writes into node program operands (`targets`, offsets in the block).
    struct Animator {
        u16 type = 0;     // 1..4 an angle (degrees; 2 / 3 / 4: ops 0x14 / 0x15 / 0x16), 5 a chunk
                          // number (op 0x05), 7 a phase (op 0x34)
        float speed = 0;  // per second
        float start = 0;  // the value at reset (type 5: its initial phase)
        u16 first = 0, end = 0; // type 5: chunk numbers first..end-1
        std::vector<u32> targets;
        bool operator==(const Animator&) const = default;
    };
    std::vector<Animator> animators;
    // +0x40 skeleton of a skinned model (see SkinWeights): model space -> bone space; empty otherwise.
    std::vector<Matrix> inverse_bind;
    // Nodes whose programs hold animator targets, ascending.
    std::vector<u32> animated_nodes() const;

    // Executes node `node`'s program and returns its draws (calls 0x02/0x03
    // are followed recursively, each called node starting from the default state).
    // With `state` (only its render-state fields are used) the program starts from
    // that state instead of the default and leaves its own final state there.
    std::vector<Draw> run(u32 node, const RunParams& params = {}, Draw* state = nullptr) const;

    // `prelit`: the packet's chunk is kind 0 (the VU passes the vertex colour through), so an
    // untextured packet's RGB is kept as the GS shows it (gtm1.cpp expand_color).
    DecodedPacket decode_packet(const Packet& p, bool prelit = false) const;

private:
    void run_at(u32 node, const RunParams& p, std::vector<Matrix>& stack, std::vector<Draw>& out, int depth,
                Draw* state, const CallbackBranches& when) const;
};

// A texture set with CLUT animations that a built model uses: its textures start in the
// animations' reset state; the caller plays them (race: per frame, and the start signal).
struct ClutSet {
    int first = 0;          // Model::textures index of the set's texture record 0
    ClutTextures textures;  // the animations and the records they recolour
};

class AnimatedNodes;
class MorphDraws;
struct ComputedPaint;
class BuildCache; // formats/model/build_cache.h
class SharedBuilds;

struct PacketRecipe;

struct Options {
    RunParams run;
    int node = -1;            // -1 = every node
    // Car bodies: when set, receives node 0 built with the brake switch pressed (RunParams::brake), as a build of its
    // own with `node` 0 would make it: the draws before the first one the switch changes are emitted once for both.
    scene::Model* brake_variant = nullptr;
    // What the builds sharing it have worked out before (a car's: its LODs and wheels use the same texture sets again).
    BuildCache* cache = nullptr;
    bool reflection = true;   // include environment-map packets (normal in the UV slot)
    bool textures = true;     // decode texture sets into Model::textures
    int paint = 0;            // car colour index (Tex1 paint variant), 0 = default
    // A computed colour in place of `paint` (its finish selects the material set); see ComputedPaint.
    const ComputedPaint* computed_paint = nullptr;
    // A livery (race/custom_paints.h): pictures over the paint, keyed as a texture pack's by the
    // textures in the livery's paint (`paint`, or the computed colour's finish). See overlay_livery.
    const texture_pack::Pack* livery = nullptr;
    std::optional<std::array<float, 3>> tint; // multiply vertex colours of tintable packets (RGB 0..1)
    // Course road "sheen": chunks of kind 4 (flag bits 0-4) are a second, lit pass
    // over the same vertices as the node's base pass, drawn with ALPHA 0x58
    // (Cs*Ad + Cd): masked by the base pass's alpha in the frame buffer. With this
    // set, they and other blended ALPHA 0x58 packets get the base vertex's alpha
    // copied in (matched by position) and are flagged kAdditive | kDestAlphaAdd |
    // kNoDepthWrite; the sheen keeps its material with
    // scene::Material::specular_local (see docs/formats/course.md "Lighting").
    // Without it, they are drawn like any other packet (an opaque-looking noisy layer).
    bool road_sheen = false;
    // Flag kAlphaTest on textured packets whose texture has transparent texels
    // (alpha < 0x40 in PS2 units). Courses: tree/fence cut-outs. Not for cars,
    // whose glass uses low-alpha textures.
    bool alpha_test = false;
    // Apply the node program's GS alpha test (ops 0x1A/0x1B/0x1C) to opaque
    // textured packets: texels that fail it become transparent cut-outs
    // (kAlphaTest, on a derived copy of the texture with binary alpha). Car
    // bodies rely on this for wheel arches and grilles (texel alpha 0 = hole,
    // otherwise >= 0x21 = reflectivity). Blended packets whose failing texels
    // write no depth (soft_cutout_ref) get kAlphaTest | kAlphaFailBlend.
    bool program_alpha_test = false;
    // Car reflection passes (environment-map packets drawn with ALPHA 0x58 =
    // Cs*Ad + Cd): the game weights the reflection by the frame buffer alpha
    // that the underlying pass wrote, i.e. that pass's texel alpha. With this
    // set, such packets become kAdditive | kEnvironmentMap | kUnlit |
    // kNoDepthWrite primitives: triangles over a single textured base pass get
    // that pass's texture and UVs (texel alpha = per-pixel reflectivity, vertex
    // alpha = the base vertex alpha); the rest are untextured with the weight
    // in the vertex alpha. The env map itself is a runtime slot, so the
    // renderer supplies the reflection colour.
    bool weighted_reflection = false;
    // With weighted_reflection: the frame alpha left to the renderer, per pixel, as the GS keeps it,
    // instead of the decoder's estimate of it. Every primitive is scene::kFrameAlpha: the passes
    // write their alpha (texel x vertex alpha) unless write-masked (kKeepAlpha), the alpha-only
    // passes are kAlphaOnly primitives, and the reflection passes and the ALPHA 0x58 glints are
    // kAdditive | kDestAlphaAdd, untextured, weighted by the frame alpha (Cs * Ad + Cd).
    bool frame_alpha_reflection = false;
    // Textures whose Tex1 record's TEX1 has MXL 0 (the GS samples only the full-size image) get
    // Texture::no_mips: no generated mip levels blend a packed picture with its neighbours (the
    // 787B's far windshield took the orange paint around it, issue 418). Car bodies: every texture
    // on every disc has MXL 0. Off for courses, whose scenery keeps its mips.
    bool gs_mip_levels = false;
    // The runtime texture slot (0x1FF, op 0x29) on colour packets: the first texture of this
    // entry of the texture-LOD table in use. Wheels: 1, the rim image the game binds there
    // (docs/formats/car_model.md "GTTW (wheel)"). -1, or a table without the entry: the current
    // set's first texture, the closest static stand-in.
    int runtime_set = -1;
    // Prize scenes (.prm): environment-map packets reference a sphere map stored
    // in the file's own texture set. With this set they keep that texture
    // (Primitive::texture, flag kEnvironmentMap, UVs to be derived from the
    // view-space normal), and passes drawn with GS ALPHA 0x48 / 0x58 become
    // kAdditive | kNoDepthWrite. Alpha-only passes (FBMSK 0x00FFFFFF) are kept
    // as a destination-alpha mask: a later ALPHA 0x54 pass becomes an
    // alpha-blended primitive textured with a white copy of the mask texture
    // (name suffix "_mask", UVs from the mask quad's plane), coloured with the
    // mean colour of its own env map (see docs/formats/prm.md).
    bool static_env_maps = false;
    // Course environment passes of chunk kind 2: the VU sphere-maps the packet's own texture (not
    // a runtime slot) with the reflected view vector; with this set they keep that texture
    // (kEnvironmentMap with a texture: the renderer's DrawItem::sphere_map kernel).
    bool course_env_maps = false;
    // Courses: map the node program's GS state per packet instead of the generic
    // `alpha_test` guess. Culling off (op 0x2E) -> kDoubleSided; ZMSK (ops 0x25/0x26) -> kNoDepthWrite; an enabled alpha test
    // (TEST.ATE, ATST GREATER/GEQUAL, AREF) on a textured or an opaque pre-lit packet -> kAlphaTest with
    // Primitive::alpha_ref = the GS reference; on blended packets with AFAIL RGB_ONLY
    // also kAlphaFailBlend (the failing fragments still blend, without depth write).
    // Opaque packets with the test off are drawn whole (the GS writes every texel; their texel
    // alpha only reaches the frame alpha); blended ones keep `alpha_test`'s behaviour.
    bool gs_state = false;
    // Culling off (op 0x2E) -> kDoubleSided, without the rest of `gs_state` (a model drawn with the generic alpha
    // handling whose program draws thin parts, such as a wing's stays, with culling off).
    bool program_cull = false;
    // Receives the model's texture sets that have CLUT animations (when set).
    std::vector<ClutSet>* clut_sets = nullptr;
    // When set, the nodes the +0x3C animators move are left out of the model and built into
    // this instead (texture indices: the model's).
    AnimatedNodes* animated = nullptr;
    // When set, the draws whose phase a car callback id sets (Draw::phase_id, op 0x35 after op
    // 0x06 ids 1-8) and, with run.every_branch, the draws under the branches of ids 7-10 (Draw::when)
    // are left out of the model and built into this instead (texture indices: the model's). Needs
    // run.callback.
    MorphDraws* morphs = nullptr;
    // Courses drawn with the PS2's frame-buffer alpha (render::DrawItem::frame_alpha): alpha-only
    // passes (FBMSK 0x00FFFFFF, the shadow masks that switch the road sheen off) are kept as
    // scene::kAlphaOnly primitives, colour-only ones (FBMSK 0xFF000000) get scene::kKeepAlpha.
    bool frame_alpha = false;
    // Every node continues from the render state the node before it left, as the game's
    // whole-model draw runs them (the default state is set once, before node 0). Without
    // it each node starts from the default state. A node may only set state for the ones
    // after it: the licence course line (course slot 27) turns culling and depth writes
    // off and masks the frame alpha in node 0, then draws in node 1.
    bool carry_state = false;
    // The node programs' fog colour (op 0x21, Draw::fog_rgb) on the draws it is set for
    // (scene::Primitive::fog_own); without it every draw fogs to the scene's colour (and the road
    // sheen to black, as its program sets).
    bool node_fog = false;
    // Receives the native source of every primitive built from a packet (scene::Primitive::recipe indexes it).
    std::vector<PacketRecipe>* recipes = nullptr;
};

// A primitive's native source: the draw (its chunk, texture set and render state) and the packet of the chunk.
struct PacketRecipe {
    Draw draw;
    u32 packet = 0;
    bool operator==(const PacketRecipe&) const = default;
};

// A model's moving parts as data (the +0x3C animators and the draws they move, docs/formats/gltf.md
// "Moving parts"): what a file other than a GTM1 block carries, played as the game plays them. Each
// draw of a moving node takes one animator's value: a spin turns it (ops 0x14 / 0x15 / 0x16, the last
// turn before the draw), a flip-book picks the chunk it draws (op 0x05), a wave picks a chunk of its
// range and the weight of its second key frame (ops 0x34, 0x35); a draw no animator moves is fixed.
// meshes() gives what AnimatedNodes::meshes() gives for the same animator values.
class MovingParts {
public:
    struct Animator {
        u16 type = 0;           // as Gtm1::Animator: 2 / 3 / 4 a spin about X / Y / Z (degrees), 5 a
                                // flip-book (a chunk number), 7 a wave (a phase); 1 and 6 move nothing
        float speed = 0;        // per second
        float start = 0;        // the value at reset
        u16 first = 0, end = 0; // flip-book: chunk numbers first..end-1
        bool operator==(const Animator&) const = default;
    };
    // A chunk as a draw state draws it, in the chunk's own space: key frames 0 and 1.
    struct Piece {
        std::vector<scene::Vertex> key0, key1;
        std::vector<u32> indices;                 // into key0 / key1
        std::vector<scene::Primitive> primitives; // first_index into indices
    };
    struct Draw {
        int animator = -1;      // -1: fixed
        Matrix matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // a spin's: the one it turns
        bool has_matrix = false; // the vertices are placed by `matrix` (their normals made unit length)
        float morph = 0;        // a fixed draw's weight of key frame 1
        u32 base = 0;           // a flip-book's: the chunk number of pieces[0]
        std::vector<Piece> pieces; // fixed and spin: one; flip-book: chunk numbers base, base + 1...
                                   // (empty: draws nothing); wave: the chunks of its range
    };
    struct Node {
        u32 node = 0; // the GTM1 node
        int lod = 0;
        std::vector<Draw> draws;
    };
    std::vector<Animator> animators;
    std::vector<Node> nodes;

    bool empty() const { return nodes.empty(); }
    // The animators' start values; advances them by `seconds` (as AnimatedNodes).
    void reset();
    void update(float seconds);
    // The animators' values and what each writes now (a spin's angle and a wave's phase as f32 bits, a
    // flip-book's chunk number).
    struct State {
        std::vector<float> values;
        std::vector<u32> outputs;
    };
    State state() const { return {values_, outputs_}; }
    void set_state(const State& s) { values_ = s.values, outputs_ = s.outputs; }
    // The nodes as drawn now: one mesh per node ("node<N>"), in model space.
    std::vector<scene::Mesh> meshes() const;
    // Adds `base` to the pieces' texture indices.
    void rebase_textures(int base);

private:
    std::vector<float> values_;
    std::vector<u32> outputs_;
};

// The nodes the +0x3C animators move (flags, spinning parts, flip-book crowds and screens;
// docs/formats/course.md) drawn as the game draws them: every frame it advances the animators,
// writes their values into the node programs' operands and runs the programs again. Built by
// build_model (Options::animated) into parts, one per chunk and draw state the nodes can draw, in
// the chunk's own space with its key frames 0 and 1; meshes() places the parts the programs draw
// now (their matrices, the morph weights of op 0x35).
class AnimatedNodes {
public:
    bool empty() const { return nodes_.empty(); }
    const std::vector<u32>& nodes() const { return nodes_; }
    size_t part_count() const { return parts_.size(); }

    // The animators' start values (the game: at load and with every run).
    void reset();
    // Advances the animators by `seconds` (the game: 1/60 s per frame).
    void update(float seconds);
    // The animators' state (ours: photo mode puts it back after drawing other times).
    struct State {
        std::vector<float> values;
        std::map<u32, u32> operands;
    };
    State state() const { return {values_, operands_}; }
    void set_state(const State& s) { values_ = s.values, operands_ = s.operands; }
    // The operand values the animators write now, by operand offset in the block.
    const std::map<u32, u32>& operands() const { return operands_; }

    // The nodes as drawn now: one mesh per node ("node<N>"), in model space.
    std::vector<scene::Mesh> meshes() const;
    // The same meshes, kept from one call to the next: a node is made again only when an operand its program read has
    // another value (a flip-book holds a chunk for many frames). Kept for one AnimatedNodes, its parts as they are.
    struct KeptNode {
        scene::Mesh mesh;                        // (no primitives: the node draws nothing now)
        std::vector<std::pair<u32, u32>> read;   // the operands and values it was made with
        size_t operands = 0;                     // how many there were, plus one (0: not made yet)
        bool changed = false;                    // made again by the last call
    };
    void update_meshes(std::vector<KeptNode>& kept) const;
    // Adds `base` to the parts' texture indices (their model's textures appended to others).
    void rebase_textures(int base);
    // The same nodes as data, at the animators' start values (throws FormatError for a draw two
    // animators move, which no disc model has).
    MovingParts moving_parts() const;

private:
    friend scene::Model build_model(const Gtm1& g, const Options& opt, const std::string& name);
    using Part = MovingParts::Piece;
    using Key = std::vector<u32>; // the chunk and the draw state its primitives depend on
    static Key key(const Draw& d);
    // Node `node` as drawn now, into `mesh` (its vectors reused).
    void node_mesh(u32 node, const RunParams& run, scene::Mesh& mesh) const;

    std::shared_ptr<const Bytes> programs_; // the block up to the end of the animated nodes' programs
    Gtm1 g_;                                // over programs_
    RunParams run_;
    std::vector<u32> nodes_;
    std::vector<float> values_; // per animator: the angle or phase
    std::map<u32, u32> operands_;
    std::map<Key, Part> parts_;
};

// A car model's morph draws (Options::morphs): the op 0x35 draws whose phase comes from the car's
// callback (mud flaps, aerials, formula cars' steering, the later builds' wings and pod tails), and the
// draws under the branches the callback picks (the pod's lamps and faces: RunParams::every_branch).
// Each draw keeps its matrix, the branches it is under and every chunk of its range, in the chunk's
// own space with key frames 0 and 1; meshes() draws those the values pick, morphed.
class MorphDraws {
public:
    bool empty() const { return draws_.empty(); }
    size_t size() const { return draws_.size(); }
    // The callback ids (1-8) whose phases the draws read, ascending; and the ids (7-10) whose branches they are under.
    std::vector<int> ids() const;
    std::vector<int> branch_ids() const;

    // The draws for the callback values `values`: those under the branches the values take, one mesh ("morph",
    // Mesh::lod = the LOD built), in model space.
    std::vector<scene::Mesh> meshes(const CarCallback& values) const;
    // Adds `base` to the parts' texture indices (their model's textures appended to others).
    void rebase_textures(int base);
    // The texture indices the parts use, ascending; and renumbering them (t -> map[t]).
    std::vector<int> textures() const;
    void map_textures(const std::vector<int>& map);

private:
    friend scene::Model build_model(const Gtm1& g, const Options& opt, const std::string& name);
    using Part = MovingParts::Piece;
    struct Entry {
        u8 id = 0;                       // the callback id whose phase picks the chunk (0: the draw's own chunk)
        CallbackBranches when = kNoBranches;
        float morph = 0;                 // id 0: the draw's own morph weight
        Matrix matrix{};
        bool has_matrix = false;
        std::vector<Part> chunks; // range_base + k (id 0: the one chunk)
    };
    std::vector<Entry> draws_;
    int lod_ = 0;
};

// A blended draw (ALPHA 0x44) with depth writes, the alpha test GREATER / GEQUAL and AFAIL RGB_ONLY:
// the texels that pass write depth, the failing ones only blend their colour. Returns the "fails at alpha
// <= ref" threshold (0..1), or -1 for any other draw and when nothing fails (`lowest_alpha`, 0..255).
float soft_cutout_ref(const Draw& d, u32 lowest_alpha);

// Turns a parsed GTM1 block into a scene::Model: one Mesh per node that draws
// something (named "node<N>"), matrices baked into the vertices, triangle
// lists with counter-clockwise front faces, UV origin at the texture's top
// left. Textures are decoded per (set, index) actually used.
scene::Model build_model(const Gtm1& g, const Options& opt, const std::string& name = {});

// Convenience: parse + build.
scene::Model decode_gtm1(ByteSpan gtm1, const Options& opt = {}, const std::string& name = {});

// Car paint colours: Tex1 header +0x20 is an offset (from the Tex1 start, 0 =
// none) to { u32 V; u32 variant_offsets[V] }, each variant { u32 n (low 16
// bits); n x u32 e }. Entry e patches three TEX0 fields of one texture record:
// bits 0-4 CSA, bits 5-18 CBP (relative to the set's base, u16 at Tex1 +0x10,
// 0 on disc), bits 19-22 CPSM, bits 23-31 the texture index (not the entry
// position: some variants skip textures). Variant 0 = the TEX0 values. V
// matches the car's colour count in database/carcolor.db. All CLUTs are already
// in the uploaded data.
struct PaintVariant {
    struct Entry {
        u32 texture = 0, cbp = 0, csa = 0, cpsm = 0;
    };
    std::vector<Entry> clut;
};
std::vector<PaintVariant> paint_variants(ByteSpan tex1);

// A paint colour the disc does not have (docs/dev/CUSTOM_PAINTS.md), computed from the car's own
// paints. A paint variant only changes which CLUT each texture reads, so every texel is the same
// palette entry under every paint, and each texel that changes with the paint is fitted against
// the paints' body colours (their mean over the set's changing texels): texel = s x body colour + h,
// one s and h for its three channels (the shading and a grey highlight), the paints nearer the new
// colour weighted more. Texels that never change (trim, lamps, glass) keep their value; alpha (the
// reflectivity and the cut-outs) is the finish paint's. carcolor.db's colours are only the paints'
// labels (the R34's paint labelled #D5D5D5 runs #444443 to #727270 on its body): the new colour is taken as
// such a label, its body colour the colour by the factor the car's own paints show on average.
struct ComputedPaint {
    u32 rgb = 0;                // bytes R, G, B
    int finish = 0;             // the car's paint whose material set and texel alpha it takes
    std::vector<u32> paint_rgb; // carcolor.db colour (bytes R, G, B) of each of the car's paints, in variant order
    bool operator==(const ComputedPaint&) const = default;
};
// Each paint's body colour: the mean of the texels that change with the paint, over a set's
// textures (`textures[t][v]`: texture t under paint v; textures with fewer entries are skipped).
std::vector<u32> paint_body_colours(const std::vector<std::vector<std::vector<u32>>>& textures);
// The body colour `p.rgb` is given (see ComputedPaint), from the paints' body colours.
u32 computed_body_colour(const ComputedPaint& p, const std::vector<u32>& body);
// The texels of one texture in body colour `target`, from the same texture under each paint
// (`by_paint[v]`, all the same size) and the paints' body colours; alpha from paint `finish`.
std::vector<u32> computed_paint_texels(const std::vector<std::vector<u32>>& by_paint, const std::vector<u32>& body, u32 target,
                                       int finish);

// A livery picture over a texture: out = mix(texture, picture, coverage) per texel, the
// texture's alpha kept (its reflectivity and cut-outs). The coverage is the picture's alpha,
// except where the picture still shows `templ` (the texture in the livery's paint, at its disc
// size, as the livery template enlarges it): a canvas painted over the template, opaque, covers
// only what was painted (fading in over 6 to 18 levels of difference per channel). The result
// has the larger of the two sizes per side: the texture is enlarged (its colour filtered unless
// it is point-sampled, its alpha by nearest texel), the picture fitted to it. A picture that
// covers nothing leaves the texture as it is.
struct TemplateTexels {
    const u32* rgba = nullptr;
    u32 width = 0, height = 0;
};
void overlay_livery(scene::Texture& texture, const texture_pack::Image& picture, TemplateTexels templ = {});
// The coverage overlay_livery gives each texel of `picture` (its size).
std::vector<u8> livery_coverage(const texture_pack::Image& picture, TemplateTexels templ = {});

// Appends the textures of one Tex1 set (all of them) to `out`; returns the
// index of the first one. `paint` > 0 selects a colour variant (when the set
// has one). Indexed textures honour TEX0.CSA. Textures fed by the set's CLUT
// animations show the animations' reset state; `clut` (when given) receives them
// (empty without animations). Shared by the car/wheel/course loaders.
// `use_pack`: textures the texture pack replaces (formats/texture_pack.h) take its pictures,
// and their CLUT animations stop; false gives the disc's textures (the keys are made from them).
// `computed` (when the set has a variant for each of its paints): that colour instead of `paint`,
// for the textures the paints recolour (no CLUT animations, like any paint but the first).
// `livery`: its pictures over the textures whose key (in `paint`, or the computed colour's
// finish) has one, over the texture pack's picture where there is one.
// `gs_mip_levels`: Options::gs_mip_levels (pack and livery pictures keep their mips).
int decode_texture_set(ByteSpan tex1, std::vector<scene::Texture>& out, const std::string& prefix, int paint = 0,
                       ClutTextures* clut = nullptr, bool use_pack = true, const ComputedPaint* computed = nullptr,
                       const texture_pack::Pack* livery = nullptr, bool gs_mip_levels = false);

// A cut-out copy (alpha 0 = cut away, else kept) of a texture the game samples point-filtered:
// gives every cut texel the mean colour of its nearest kept texels (ring by ring; across the
// edges unless the texture clamps). The GS never shows a cut texel's colour there, but filtering
// it (bilinear, mipmaps) would spread it over the kept edge: the Astra Touring Car's headlamp
// surrounds are keyed in pure red. Alpha is unchanged; no kept texel: no change.
void colour_cut_texels(scene::Texture& t);
// The same, across the edges on the axes given (build_model: where a face repeats the texture
// there). A texture its faces sample clamped takes no colour from its far side: the Astra Touring
// Car's grille, whose mirrored halves meet on its edge, took the far edge's chrome at the seam
// (issue 409).
void colour_cut_texels(scene::Texture& t, bool wrap_u, bool wrap_v);

// Marks the textured primitives of `mesh` whose UVs all lie inside the texture on an axis
// (scene::kClampU / kClampV): they never repeat it there, so sampling them clamped changes
// nothing the GS shows, and keeps our filtering (bilinear at the edge texels, MSAA samples past
// the triangle's edge, coarse mip levels) from blending in the texture's far side: Midfield's
// pines packed beside other pictures, the Astra Touring Car's grille drawn as two mirrored
// halves that meet on the texture's edge (issue 409). Environment passes (UVs made per frame)
// are left alone. With `textures` (the model's), a primitive whose UVs stop inside its texture
// beside different texels (a picture packed beside another, not the rest of a continuous one)
// also gets its region (scene::Primitive::uv_region). `key1`: a morph's second key frame,
// parallel to mesh.vertices. build_model marks every mesh and part it makes. Returns how many
// it marked.
int mark_inside_uvs(scene::Mesh& mesh, const std::vector<scene::Vertex>* key1 = nullptr,
                    const std::vector<scene::Texture>* textures = nullptr);

} // namespace gt3r::gtm1
