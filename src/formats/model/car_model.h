#pragma once

// Car model files: cars/day/<id>, cars/eve/<id>, cars/night/<id> (gzip in the
// VOL; ids listed in cars/.list). Layout (all little endian):
//
//   0x00 u32 section offsets[5] (0x00 is the header itself), u32 end
//        [1] "GTCI" car info: lamp, camera and spark point placements
//        [2] "GTM1" body model (node 0 = body with 3 LODs, others = effects/shadows)
//        [3] "GTTR" tyre: header + Tex1 tread/sidewall texture
//        [4] "GTTW" wheel model (byte-identical to wheel/<id>)
//   end: 64 bytes "dummy" padding
//
// Units are metres, +Y up, nose towards -Z, +X to the car's right; the origin
// is the wheelbase midpoint on the ground (body is symmetric in X). See docs/formats/car_model.md.

#include "formats/model/gtm1.h"
#include "scene/model.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gt3r {
struct GlbMaterialSettings;
}
namespace gt3r::race {
struct ModLamps;
}

namespace gt3r {

struct CarFile {
    ByteSpan info;  // GTCI
    ByteSpan body;  // GTM1
    ByteSpan tire;  // GTTR
    ByteSpan wheel; // GTTW

    static bool is_car(ByteSpan data);
    static CarFile parse(ByteSpan data);
};

// The car's underbody spark points from its GTCI block (+0x58 count, +0x5C offset of 16-byte records: x, y, z floats in the
// model frame, a fourth word unused), as the file's words; where the race's sparks start (docs/formats/car_model.md "GTCI").
// Empty when the block has none (or the list runs past the block).
std::vector<std::array<u32, 3>> car_spark_points(ByteSpan gtci);

// Wheel and tyre dimensions (metres). Not stored in the car file: they come
// from the car parameter database (see wheel_spec.h). Axle 0 = front, 1 = rear.
struct WheelSpec {
    float wheelbase = 2.5f;
    float track[2] = {1.5f, 1.5f};    // hub to hub: the tread less twice its per-side offset
    float width[2] = {0.2f, 0.2f};    // tyre section width
    float radius[2] = {0.3f, 0.3f};   // tyre outer radius
    float sidewall[2] = {0.1f, 0.1f}; // sidewall height
};

// Stretches a borrowed body shell to another car's dimensions (mod cars,
// game/data/mod_cars.h), in mm. Between the axles z scales by the wheelbase
// ratio, so the wheel arches land on the new wheel positions; the overhangs
// scale so the total length matches; x and y scale by width and height.
// Wheels are not touched (they are placed from the WheelSpec).
struct BodyFit {
    float from_length = 0, from_wheelbase = 0, from_width = 0, from_height = 0;
    float to_length = 0, to_wheelbase = 0, to_width = 0, to_height = 0;
};
void fit_body(scene::Model& m, const BodyFit& f);

// A car standing on the ground, as the game's menus show it: its body (every mesh but the wheels) raised by its stock
// ride height (wheel_spec.h body_frame_height), the wheels left on the ground. A glTF body's origin is on the ground, so
// a car exported so loads back as a mod car's body where it was (CarBodyMod::glb_ground lowers it by the same height).
void stand_on_ground(scene::Model& m, float ride_height);

// How a mod car's body differs from the car file it borrows (game/data/mod_cars.h).
struct CarBodyMod {
    std::optional<BodyFit> fit;                // stretch the borrowed body (and its shadows)
    std::shared_ptr<const Bytes> glb;          // a body of its own (binary glTF); shadows, lamps,
                                               // wheels and camera points stay the car file's
    // glTF bodies have their origin on the ground; GT3's body frame sits at the
    // stock ride height (the race lifts the body by the current ride height),
    // so the glTF body is moved down by this much (metres).
    float glb_ground = 0;
    std::optional<std::array<float, 3>> paint; // colour of the glTF paint materials (0..1)
    // A mod car's paints are its own (race::paint_key: "mod:<label>"): the name load_car_model asks the paint
    // resolver under, in place of the body's. Empty: not a mod car.
    std::string paint_key;
    // A livery on the glTF body (GlbOptions::livery, livery_paint); a body from the disc's files takes its own
    // from the resolver, as a disc car does.
    std::shared_ptr<const texture_pack::Pack> livery;
    std::optional<std::array<float, 3>> livery_paint;
    std::string wheel;                         // a rim to fit by default (wheel/<label>), empty = the car file's
    // The rear axle's rim when it is not `wheel` ([model] wheel_front, wheel_rear; empty = the car file's). The callers
    // that read `wheel`'s file read this one's into `rear_rim` (wheel/<label>) and, for showroom wheels, `rear_menu_rim`
    // (menu/wheel/<label>); load_car_model fits them to the rear wheels.
    std::string wheel_rear;
    std::shared_ptr<const Bytes> rear_rim, rear_menu_rim;
    bool own_rear_wheel() const { return wheel_rear != wheel; }
    // Races: each axle's turning rim (a mod wheel's [wheel] race_blur, a .glb: front, rear), read by the race's callers
    // for the rim each axle wears and drawn in place of a glTF race rim while the wheel turns fast; null: none.
    // load_car_model leaves them aside.
    std::array<std::shared_ptr<const Bytes>, 2> rim_blur;
    // Another rim on all four wheels (a garage car's fitted wheel, another player's): the car's own rims set aside.
    void fit_wheel(const std::string& label) {
        wheel = wheel_rear = label;
        rear_rim.reset(), rear_menu_rim.reset();
        rim_blur = {};
    }
    // The tires' picture ([model] tire, tire_picture) in place of the car file's (its GTTR's), on every tire the car
    // draws, in the menus and races alike; null: the car file's. `tire_front` and `tire_rear` ([model] tire_front,
    // tire_rear): one axle's own, in place of `tire` there.
    std::shared_ptr<const scene::Texture> tire, tire_front, tire_rear;
    const std::shared_ptr<const scene::Texture>& tire_of(int axle) const {
        const std::shared_ptr<const scene::Texture>& own = axle ? tire_rear : tire_front;
        return own ? own : tire;
    }
    std::shared_ptr<const race::ModLamps> lamps; // a glTF body's lamp glows in place of the car file's ([lamps])
    // A glTF body's lighting and reflections per material ([material.<name>], GlbOptions::materials)
    std::shared_ptr<const std::vector<GlbMaterialSettings>> materials;
    bool active() const { return fit || glb; }
};

struct CarModelOptions {
    int lod = 0;               // 0..2 body detail; -1 = every LOD (Mesh::lod set, textures per LOD)
    bool effects = false;      // include the extra nodes (ground shadow, glow shells)
    bool floor_shadow = false; // include node 6 (mesh "node6"): in menu/cars files the showroom's floor shadow
    bool reflection = true;    // include the environment-map (reflection) passes
    // The reflection passes weighted by the frame alpha, per pixel (gtm1::Options::frame_alpha_reflection): drawn
    // where the renderer has a stencil (render::GpuContext::stencil()).
    bool frame_alpha_reflection = false;
    int paint = 0;             // colour index into the car's list in database/carcolor.db (past it: computed paints)
    // A computed colour in place of `paint` (gtm1::ComputedPaint). Unset: load_car_model asks the
    // paint resolver (set_paint_resolver) about `paint`.
    std::optional<gtm1::ComputedPaint> computed_paint;
    // A livery's pictures over the paint (gtm1::Options::livery); unset: as the resolver says.
    std::shared_ptr<const texture_pack::Pack> livery;
    bool resolve_paint = true; // false: `paint` is a disc (or mod car's own) paint, whatever the resolver says
    bool wheels = true;        // add wheels + generated tyres
    bool menu_tyres = false;   // the menus' tyres (30 segments) and brake parts; else the race's tyres for each LOD (tyre_model.h)
    // Another wheel to fit instead of the car's own: the contents of a wheel/<label>
    // file (GTTW or glTF, optionally reshaped). Empty = stock.
    ByteSpan wheel_override;
    // Showroom wheels in races ([video] showroom_wheels): LOD 0's rims and tyres as the menus
    // draw them, from the car's menu/cars file (its GTTW and GTTR) with the menus' tyres. A
    // fitted wheel's rim is `showroom_wheel` (its menu/wheel/<label>), else `wheel_override`.
    // Empty = the car file's own at every LOD.
    ByteSpan showroom_car;
    ByteSpan showroom_wheel;
    // A rim drawn at its full detail at every LOD when the model's own draws nothing
    // at its full detail (a modified game's wheel that only its other kind of model has), read
    // only then: in races the menus' (menu_rim), in the menus the race's (race_rim).
    std::function<std::optional<Bytes>()> stand_in_rim;
    // The unwrapped file of each race rim that draws, after any substitution, for each axle (0 front, 1 rear: the same
    // file unless body_mod gives the rear its own). Showroom LOD 0 has its own spin effect and is omitted. The bytes
    // belong to the inputs or the build cache.
    std::function<void(int lod, int axle, ByteSpan rim)> on_race_rim;
    // The tyre (a GTTR section) of the car's other file: in races the menus' (menu_tyre), in the
    // menus the race's (race_tyre). Both hold the same picture, at two sizes: a texture pack's
    // picture for either one shows on both, unless each has its own. Read only when a pack is set
    // that has none for the tyre drawn (and `showroom_car`, when given, does not answer it).
    std::function<std::optional<Bytes>()> other_tyre;
    // Races (ours, issue 272): the rims turn with the wheels, so a menus' rim (showroom wheels, or
    // one standing in) has the light painted into its images evened out round its axis
    // (formats/model/rim_light.h). The menus never turn their rims and leave them as they are.
    bool even_menu_rim_light = false;
    std::optional<WheelSpec> wheel_spec; // placement; estimated from the body when absent
    bool brake = false;        // the brake-lamp branch of the node programs (lit lenses)
    // When set, also receives the body with the brake lamps lit, as a second load with `brake` and without `wheels` and
    // `effects` would build it: the draws the two share are made once (gtm1::Options::brake_variant).
    scene::Model* brake_body = nullptr;
    bool body = true;          // false (with `wheel_spec`): the wheels alone
    // Shared by the loads of one car (its buffers must outlive it); null: the load has its own.
    gtm1::BuildCache* cache = nullptr;
    CarBodyMod body_mod;       // mod cars: stretched or replaced body
    // GlbOptions::generate_lods for a glTF mod body: a race's cars with [video] generate_mod_lods (menus draw LOD 0 alone).
    bool generate_mod_lods = false;
    // When set, the draws the car's callback morphs (mud flaps, aerials, steering, the later
    // builds' wings) and the draws under the callback's branches (the pod's tail, lamps and faces)
    // are left out of the body and built into these, one per LOD that has any (texture indices:
    // the returned model's). Without it they are drawn with the callback's defaults
    // (gtm1::kCarCallbackDefaults). Not for mod bodies.
    std::vector<gtm1::MorphDraws>* morphs = nullptr;
    // When set, receives the texture sets with CLUT animations the model uses (the pod's faces: the
    // callback's id 10 plays the group of its mood), `first` the returned model's texture index.
    std::vector<gtm1::ClutSet>* clut_sets = nullptr;
};

// Flags a car body's windows scene::kGlass, for a view from inside without them. GT3 glass is a
// plain alpha-blended pass with a dark grey texture (mostly ~90 % dark) whose lowest corner is in
// the upper 55 % of the body; the reflection, alpha-only and depth-only passes whose every corner
// lies on it go with it, and so do the flat black alpha-tested panes GT3 sets just behind it to
// black the windows out from outside: their triangles within 15 cm of the glass, below its top
// and not below its bottom, 0.05 m2 or more in a part (so a mirror stays); a part holding some is
// split in two. The cars' simple interiors stay (dashboards, seats and steering wheels painted
// on panels behind the glass: shaded textures, not flat black), as do lamp lenses, badges and
// decals (coloured, bright or low) and the roof.
// load_car_model does this for GT3 bodies.
void mark_car_glass(scene::Model& model);

// Number of distinct LOD branches node `node` takes (1 when it has no LOD switch).
int gtm1_lod_count(const gtm1::Gtm1& g, u32 node);

// Paint indices past a model's disc colours (a mod car's own paints) name the custom colours installed for it
// (race/custom_paints.h, docs/dev/CUSTOM_PAINTS.md). The app sets the resolver that turns
// (model, paint) into one; none set, or none for that index: the index as it is.
struct ResolvedPaint {
    int paint = 0;                                   // the disc paint underneath (material set; a livery's keys)
    std::optional<gtm1::ComputedPaint> computed;     // a computed colour
    std::shared_ptr<const texture_pack::Pack> livery; // a livery's pictures
};
using PaintResolver = std::function<std::optional<ResolvedPaint>(const std::string& model, int paint)>;
void set_paint_resolver(PaintResolver resolver);
std::optional<ResolvedPaint> resolve_paint(const std::string& model, int paint);

// Decodes a whole car file into a Model: mesh "body" (+ "node<N>" effects,
// + "wheel_fl/fr/rl/rr"). Textures of every set used are included.
scene::Model load_car_model(ByteSpan data, const CarModelOptions& opt = {}, const std::string& name = {});
// A car's rims as CarModelOptions::stand_in_rim takes them: the race's (a fitted wheel's
// wheel/<wheel>, else the GTTW section of cars/day/<model>) and the menus' (menu/wheel/<wheel>,
// else menu/cars/<model>'s); none when `read` has neither.
using FileReader = std::function<std::optional<Bytes>(const std::string&)>;
std::optional<Bytes> race_rim(const FileReader& read, const std::string& model, const std::string& wheel = {});
std::optional<Bytes> menu_rim(const FileReader& read, const std::string& model, const std::string& wheel = {});
// The tyre (GTTR section) of a car's race file (cars/day/<model>) and of its menu file
// (menu/cars/<model>); none when `read` has no such car.
std::optional<Bytes> race_tyre(const FileReader& read, const std::string& model);
std::optional<Bytes> menu_tyre(const FileReader& read, const std::string& model);

// A mod car's tire picture (CarBodyMod::tire) from its PNG file: at most kMaxTirePicture pixels a side, laid out as
// the car file's tire texture is (docs/formats/car_model.md "Tyres": the tread in the top half, the sidewall at the
// bottom, from its outer edge down to the rim) and sampled as it is (repeating round the tire, clamped across, without
// mipmaps). Throws FormatError when it is no such PNG.
constexpr u32 kMaxTirePicture = 2048;
scene::Texture tire_picture(ByteSpan png);

} // namespace gt3r
