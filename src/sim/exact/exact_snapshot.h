#pragma once

// Explicit persistent exact-race state and its GSNP codec. The in-memory representation
// is detached: no host pointers, callbacks, course references, output vectors or playback/app state. Encoding is logical,
// fixed-width and deterministic; it is not a copy of ExactRace object memory.

#include "sim/exact/car_fields.h"
#include "sim/exact/race.h"
#include "sim/exact/sparks.h"
#include "sim/exact/suspend_chunks.h"

#include <optional>

namespace gt3r::sim::exact {

struct ExactRaceSnapshot {
    RaceInfoStart info;
    u8 flow_byte = 0;
    F time_scale;
    u32 x70 = 0, ghost_switch = 0;
    Conductor kind = Conductor::SinglePlayer;
    u8 category = 0;
    bool effects = true;
    bool section = false;

    std::vector<Car> cars;
    std::vector<gt3r::rules::Steward> stewards;
    std::vector<collide::exact::Body> bodies;
    std::vector<u8> posed;
    RaceOrder order{};
    RaceFlow flow;
    GapMatrix gaps;
    Proximity prox;
    PassByState pass;
    Vu0Random rng, rng_before_sparks;

    std::optional<SoloRecorders> recorders;
    int ghost_car = -1;
    bool external_ghost = false;
    u32 recorder_events_applied = 0;
    std::array<u32, kMaxCars> logger_frame{};
    std::array<u8, kMaxCars> logger_relative{};

    bool sparks_on = false;
    SparksPersistentState sparks;
};

struct ExactSnapshotPackage {
    u64 checkpoint_tick = 0;
    u64 race_hash = 0;
    u32 car_count = 0;
    u32 feature_flags = 0;
    ExactRaceSnapshot state;
};

u32 exact_snapshot_features(const ExactRaceSnapshot& state);
Bytes encode_exact_snapshot(const ExactRaceSnapshot& state, u64 checkpoint_tick, u64 race_hash);
ExactSnapshotPackage parse_exact_snapshot(ByteSpan bytes);

// Friends of ExactRace (race.h): capture only deterministic state after a completed tick, and install validated state into
// a race freshly constructed from the same canonical setup. Install is internal to checkpoint validation/instantiation.
ExactRaceSnapshot capture_exact_snapshot(const ExactRace& race);
void install_exact_snapshot(ExactRace& race, const ExactRaceSnapshot& state);

} // namespace gt3r::sim::exact
