#pragma once

// Photo mode's recent past (ours, race/photo_camera.h): the cars' states after each of a replay's
// last ticks, so a shutter longer than the paused tick can draw the cars where they were before
// it. The race screen pushes every car's state (the player's first, then the opponents') after
// each tick it plays; a tick that does not follow the last one pushed (a seek, a new replay)
// starts the past again.
//
// Times count in ticks from the newest state: 0 is the state after the last tick, -1 the one
// before it, and so on; between two states a car is interpolated as between frames.
//
// SDL-free (tests).

#include "base/bytes.h"
#include "race/interp.h"

#include <array>
#include <optional>
#include <vector>

namespace gt3r::race {

class PhotoHistory {
public:
    static constexpr int kStates = 12; // the newest and the 11 before it

    void clear() { count_ = 0; }
    // The cars after tick `tick` (copied into a kept slot: once warm, no allocation per tick).
    void push(u32 tick, const std::vector<sim::VehicleState>& cars);
    // How far back it reaches (ticks before the newest state; 0 with one state, -1 with none).
    int span() const { return int(count_) - 1; }
    // Car `car` at time `t` (clamped to the past kept); none without a state of it.
    std::optional<sim::VehicleState> at(size_t car, float t) const;

private:
    struct Tick {
        u32 tick = 0;
        std::vector<sim::VehicleState> cars;
    };
    // A ring of kStates slots: count_ of them in use, the oldest at first_.
    std::array<Tick, kStates> ring_;
    size_t first_ = 0, count_ = 0;
    const Tick& state(size_t i) const { return ring_[(first_ + i) % kStates]; } // i from the oldest
};

} // namespace gt3r::race
