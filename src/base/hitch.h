#pragma once

#include "base/bytes.h"

// Frame hitch probe: GT3R_HITCH=<ms> logs every frame longer than that, with where the time
// went (App::iterate phases; the race screen fills in its tick, reflection-cube and scene-draw
// times and the car's position). Written and read on the main thread only.
namespace gt3r::hitch {
inline double ticks_ms = 0, env_ms = 0, draw_ms = 0, collect_ms = 0;
inline int ticks = 0, smoke = 0, meshes = 0;
inline float x = 0, z = 0, race_t = 0;

// The automatic warning covers a single frame's work before presentation. The
// two apps share these counters. Only the game thread's reads belong to its
// frame, even while a worker is streaming from the same disc.
struct Work {
    double steps_ms = 0, feedback_ms = 0, sound_ms = 0, setup_ms = 0, draw_ms = 0;
    u64 disc_reads = 0, disc_ns = 0;
};
inline thread_local Work work;

constexpr u64 kSlowNs = 250'000'000;

// Start times in ns, in the order the frame loop reaches them.
struct Phases {
    u64 start, input, update, layout, render, present;
    bool slow() const { return present - start > kSlowNs; }
    std::string warning(u64 frame, const Work& times) const;
};

} // namespace gt3r::hitch
