#pragma once

// The car's parameter block P (car + 0x10 .. car + 0xEC0) built the way the race's initialisation builds it [physics §6]:
// the packed integer spec from the race entry's equipment (0x1DA308 with the builder 0x2325B8), then the converter 0x1DBFD8
// that turns it into P, both in GT3's own arithmetic (EE singles, the program's soft doubles), so P comes out byte
// for byte as the program's.
//
// P is a byte image of the record (offsets from P): the converter reads its own earlier writes back and also reads a few words
// before it writes them (the record is cleared before), and its curve tables hold absolute addresses into P, so the image is
// built in place from the record's previous content with P's address given.

#include "base/ee_float.h"
#include "sim/exact/program_data.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r::data {
class CarDatabase;
struct CarVariant;
}
namespace gt3r::sim {
struct CarSettings;
}

namespace gt3r::sim::exact {

using ee::F;

// A race entry's CarEquipments (EQ = entry + 0x20): the car, one part per parts table and the user settings.
struct Equipment {
    u64 car = 0;                     // EQ +0x00 the car's id (table 30)
    std::array<u64, 30> part{};      // by data::TableId (EQ +0x18 + 8 k in the slot order of race_setup's eq_slot_for); 0 = none
    std::array<s32, 0x37> setting{}; // EQ +0xF0 + 4 k: the settings words [physics §6.6]
    s32 word(u32 eq_offset) const { return setting[(eq_offset - 0xF0) / 4]; }
};

// The equipment of a car (table 30 label) with these parts (Car::parts order) and settings (our CarSettings; EQ +0x1B4 and
// +0x1B8 = 0).
Equipment make_equipment(const data::CarDatabase& db, const std::string& car_label, const std::array<u64, 27>& parts,
                         const CarSettings& settings);
// The equipment set-car (0x231DB0) gives a car with these parts: the defaults of sim::stock_settings clamped to the records'
// ranges as its part setters (0x231FC8 .. 0x232570) clamp them [physics §6.6].
Equipment stock_equipment(const data::CarDatabase& db, const std::string& car_label, const std::array<u64, 27>& parts);
// The equipment of a variant record: an arcade car (table 35, which the equipment set-car's 0x231F60 looks up first) or an
// event's entry (table 31, the race information's 0x238550: a licence test's car, every drawn opponent). Its parts as they are
// and the part setters (0x231C50), the base car's id from the record's +0x08, then the record's own settings bytes +0xE8 ..
// +0x10D over the setters' (0x234150; +0x10A the engine output factor, EQ +0x1B8).
Equipment variant_equipment(const data::CarDatabase& db, const data::CarVariant& v);
// A variant record (table 31, 272 bytes) of car `car` with these parts whose settings bytes are the ones stock_equipment
// gives it: variant_equipment reads it back as stock_equipment(db, car, parts) (mod events' tuned opponents,
// game/data/mod_events.h). Label and car ids by their hashes.
Bytes variant_record(const data::CarDatabase& db, const std::string& label, const std::string& car,
                     const std::array<u64, 27>& parts);
// The course's tyres, as every race mode fits them to each entry before the race (0x17CC80): on a wet course
// (category 1) the tyres of the front tyre's stage + 13 unless both are wet ones (stages 13 .. 24) already, on a dirt course
// (category 2) the stage 12 (dirt) tyres unless both are; the car's front and rear records of that stage, both or neither. True
// when it changed them.
bool course_tires(const data::CarDatabase& db, Equipment& eq, u8 category);
// Both tyres to the car's front and rear records of tyre stage `stage` (the records' +0x10, found as the course's tyres are),
// both or neither. True when the database has both for `eq.car`.
bool force_tire_stage(const data::CarDatabase& db, Equipment& eq, s32 stage);
// The dry tyre stages (0 .. 12) car `car` has a front and a rear record of, lowest first.
std::vector<s32> tire_stages(const data::CarDatabase& db, u64 car);
// The equipment a CarEquipments image holds as it is (the memory card's 0x1D0-byte car layout: a saved car, a replay's car
// record, the disc's demo runs'): the car id EQ +0x00, the part ids EQ +0x18 + 8 k by slot, the settings words EQ +0xF0 ...
constexpr u32 kEquipmentImageSize = 0x1D0;
Equipment equipment_image(ByteSpan eq);

constexpr u32 kSpecSize = 0x3E2;
using Spec = std::array<u8, kSpecSize>;

// 0x1DA308: the spec from the equipment [physics §6.2-6.3], with the program's default curves and surface classes from `d`. `mode` is the conductor's game mode byte (2 = the mode without
// stability / traction aids); with `tire_override` (the program's t0) the tyre parts are replaced by the car's stage 11 (`flag`
// set) or stage 12 (mode 2) tyres when the database has them, written back into `eq` as the program does. The race passes
// tire_override = false.
void build_spec(const data::CarDatabase& db, const ProgramData& d, Equipment& eq, int flag, int mode, bool tire_override, Spec& spec);

constexpr u32 kParamsSize = 0xEB0; // P + 0x000 .. P + 0xEAF (car + 0x10 .. car + 0xEBF)
using ParamImage = std::array<u8, kParamsSize>;

// What the converter reads besides the spec and P.
struct ConvertInputs {
    // The program's static physics block (the mass every car gets, the pitch-tyre byte, the power cap's soft share, the load
    // curve knees, the wet surfaces' grip caps), the engine-condition limits (0x1DAB50's table from it) and the
    // differential type letters.
    const ProgramData* data = nullptr;
    u32 base = 0;                 // P's address (car + 0x10): the curve tables store base + offset
    s32 control = 0;              // a2: the car's control source F+0x3E9 (2 = CPU)
    std::array<u8, 12> rules{};   // t0: the race-rule block K+0xE340 bytes 0..0xB (event record +0x198..)
    // t1: the entry's 0x20-byte block at entry + 0x2104 (null = zeros); the top-speed walk scales the engine torque by its +4 /
    // +8 words against the limits of 0x2D2B00 (an engine-condition state, by its use).
    std::array<u32, 8> condition{};
    // Physics globals: the air density 0x352920 and the tarmac rolling-resistance curve 0x2D2CE0 (n, x 0x2D2CA0, y 0x2D2CC0) and
    // scale 0x2D2CF0, as the program last left them. The race's initialisation recomputes them before it builds the cars
    // (0x1F3628 -> virtual 21 -> 0x1DAE70 / 0x1DB020), so in a race they are what physics_globals() gives.
    F air_density{};
    s16 roll_n = 0;
    std::array<F, 8> roll_x{}, roll_y{};
    F roll_scale{};
    // The physics globals as 0x1DAE70 / 0x1DB020 compute them from data's static block (the program image starts with other
    // curve values and no scale).
    void physics_globals();
};

// 0x1DBFD8: P from the spec (which it also edits: drive type >= 5 reads as 0, the tyre blocks' curve origins), in place over
// the record's previous content `p` (the race clears the record first). Returns the program's return value (0). Its a3 (0 in
// the race) is read only by the computed-gearbox generator 0x1E28A8, which runs when spec 0xCA is set; the spec builder never
// sets it, so that path is not ported.
s32 convert_params(Spec& spec, const ConvertInputs& in, ParamImage& p);

// What the race's initialisation does for one car up to P (0x1F3628 per car): the spec from the equipment (0x1DA308 with the
// conductor's mode byte, no tyre override), 0x1DDAD0's aid switches (the entry's ASM word +0x20F0 and TCS word +0x20F4: 0 clears
// spec 0x109 / 0x110), then the converter over the cleared record with the race's physics globals. `in` gives the control
// source, the rule block, the condition block and P's address; its globals are replaced by physics_globals().
ParamImage race_params(const data::CarDatabase& db, const ProgramData& d, Equipment eq, int mode, bool asm_on, bool tcs_on, ConvertInputs in);

// 0x1E14E8: the peak power and torque of P's engine (E = P + 0x138) as the menus' figures: from the curve's first point
// (rounded to 100 rpm) every 100 rpm up to the higher of the rev limit and the last point, the full-throttle torque x the
// condition factor of in.condition (0x1E0BC0) under the power cap (0x1E0C38), kgf m = T / 9.8 and PS = kgf m x rpm / 716.2;
// only speeds up to the rev limit count, the first strictly greater value wins. The program writes {ps, kgfm, power rpm,
// torque rpm} at its out pointer (the showroom's + 0x1294).
struct EnginePeak {
    F ps, kgfm;
    s32 power_rpm = 0, torque_rpm = 0;
};
EnginePeak engine_peak(const ParamImage& p, const ConvertInputs& in);

// The settings menu's gear chart (gt_mode §14): its data routine 0x1E2538 builds the spec from the
// equipment (the builder 0x2325B8), the engine block (0x1E10E8, no power cap) and the driveline block (0x1E1C98) from it,
// then 0x1E2450 gives each gear 0 .. n a line: from rpm_lo (1000 rpm for reverse and 1st, else the driveline's rpm after
// the shift into that gear, D+0x30) to rpm_hi (the upshift rpm D+0x2E, the rev limit E+0x8C for reverse and the top gear),
// each at its road speed in m/s (rpm x 2 pi / 60 over the gear's speed factor D+0x5C: ratio x final / driven tyre radius).
struct GearChart {
    s32 n = 0; // forward gears (D+2)
    std::array<u16, 8> rpm_lo{}, rpm_hi{};
    std::array<F, 8> speed_lo{}, speed_hi{};
};
// The program tables the builders read (the default curves, the surface classes, the differential letters, the static
// block) feed nothing the chart reads, so this needs none.
GearChart gear_chart(const data::CarDatabase& db, Equipment eq);

// The showroom build 0x1D93C0 (the menus' car, and GT Mode's grid: race/field.h): the spec (0x1DA308 with flag, mode and
// tyre override 0), P from it (0x1DBFD8: control source 0, the program's showroom rule record 0x2D2988 (no power cap), the
// condition words `condition`; zeros: a fresh engine) and the peak (0x1E14E8). The spec's mass (+0x2A, s16 kg) is the
// catalogue weight with the weight parts, before the converter's added mass.
struct Showroom {
    Spec spec{};
    ParamImage p{};
    EnginePeak peak;
    s16 mass() const { return s16(spec[0x2A] | (spec[0x2B] << 8)); }
};
Showroom showroom_build(const data::CarDatabase& db, const ProgramData& d, Equipment eq, const std::array<u32, 8>& condition = {});

// The whole power the menus show for a built car's peak of `ps` PS (0x1D9680): converted to the language's unit by 0x245A58
// (HP, BHP and CV: x 0.98619, `hp`; PS as is), truncated; NTSC-J's 0x1D70C8 has no conversion (its language shows PS).
s32 shown_power(F ps, bool hp);

} // namespace gt3r::sim::exact
