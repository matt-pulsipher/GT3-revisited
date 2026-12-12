#pragma once

// A body of its own's lamps as a mod car's [lamps] section writes them (docs/MODDING.md "Lamps"),
// and the same text for any car's lamps.
//
// Each of `head`, `tail` and `brake` is a list of lamps, a comma between them. A lamp is its point
// (x y z) in the glTF body's frame (metres, +Y up, the car facing +Z, the origin on the ground),
// then any of these fields, in any order:
//
//   faces x y z      the way it shines; its length weighs a beam with a power (1: full, shorter: dimmer)
//   across x y z     its width's direction (a bar lamp's long side; its length scales the bar's width)
//   scale a [b]      its glow's size against the course's (1 = as the course draws a lamp); a and b
//                    apart: a bar, a wide and b high
//   test x y z       the point tested for being in sight (on or a little outside its lens)
//   color r g b      its own color (0..1), which the course's lamp color and strength multiply
//   power n          the sharpness of its beam (0: the same from every side)
//   fade 0|1         a brake lamp that fades with the brake (1) or is lit only while braking (0)
//   flash n phase    a flashing lamp: pattern 1 or 2, its phase in seconds (Gran Turismo 4)
//   spoiler 0|1      a lamp on the stock spoiler, out when a wing is fitted (Gran Turismo 4)
//   ring r [n]       a ring of n bar lamps (3..32, 12 if left out) of radius r metres about the point, square to
//                    `faces` (which a ring needs), each along the ring; its other fields are each segment's, a test
//                    point carried along with it. Read as its segments, which count against the 32
//   glow 0|1         a tail lamp drawn with a glow as a head or brake lamp is (1), not only its halo (side
//                    markers, running lights); an extension: the original draws a tail lamp's halo only. Round
//                    lamps only: a bar (a ring's too) has its halo only, as head and brake bars do
//
// A field left out comes from the nearest lamp of the body car's same list, turned to the point's
// side of the car. `<list>_scale = a [b]` sets the scale of a list's lamps that give none. A list
// left out keeps the body car's lamps, but `brake` left out takes `tail`'s; a list written empty is
// no lamps. format_lamps writes every field, so its text read back gives the same lamps (but for a
// test point that is no place, which it leaves out).

#include "race/lamp_glows.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gt3r::race {

// A lamp as a car file holds it: the record, and Gran Turismo 4's flashing and spoiler fields.
struct LampDef {
    CarLampRecord rec; // rgb: the lamp's own color; exponent: its power
    int flash = 0;     // its flashing pattern (1, 2), 0 none
    float flash_phase = 0;
    bool spoiler = false;
};
// The head (lit with the lights), tail and brake lists.
using LampDefs = std::array<std::vector<LampDef>, 3>;
LampDefs lamp_defs(const CarLampSet& set);
void to_lamp_set(const LampDefs& defs, CarLampSet& set);

// One lamp as written: its point and the fields it gives (in the glTF frame).
struct LampSpec {
    std::array<float, 3> pos{};
    std::optional<std::array<float, 3>> faces, across, test, color;
    std::optional<std::array<float, 2>> scale;
    std::optional<int> power;
    std::optional<bool> fade, spoiler, glow;
    std::optional<std::pair<int, float>> flash;
    std::optional<std::pair<float, int>> ring; // radius, segments (expanded by parse_lamps_key: never set in a list read)
};
struct ModLamps {
    std::array<std::optional<std::vector<LampSpec>>, 3> lists; // unset: not written
    std::array<std::optional<std::array<float, 2>>, 3> scale;  // <list>_scale
    bool any() const { return lists[0] || lists[1] || lists[2]; }
};

constexpr const char* kLampListNames[3] = {"head", "tail", "brake"};

// Reads one [lamps] key into `out`: 1 read, 0 not a [lamps] key, -1 a bad value (`error` says why).
int parse_lamps_key(ModLamps& out, std::string_view key, std::string_view value, std::string* error);

// A body of its own's lamps: each list written in place of `donor`'s, in the car's frame (the glTF's
// turned half a turn about +Y and moved down by `ground` metres, as the body is). A lamp that has no
// lamp of the body car to take a field it leaves out from is left out, and `warnings` says so.
LampDefs resolve_lamps(const ModLamps& lamps, const LampDefs& donor, float ground, std::vector<std::string>* warnings = nullptr);

// `defs` as [lamps] lines (every field; flash and spoiler only where set), in the frame of a glTF
// body `ground` metres below the car's frame.
std::string format_lamps(const LampDefs& defs, float ground);

} // namespace gt3r::race
