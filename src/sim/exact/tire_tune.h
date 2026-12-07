#pragma once

// Ours (Quick race's wear rates and compounds, not in GT3): a tyre set's tune, as a race entry carries it
// (StartEntry::tire_tune) and the race applies it to the car's parameter block (tune_tires, start.h).

namespace gt3r::sim::exact {

// The set's tyre records' wear rate and grip (every surface's) scaled, and its worn grip's floor (mu[11]; 0: the scaled
// grip's, the same worn grip as before). `load_ref` (0: none): the wear rate also x load_ref / the car's own load term
// (tire_load_term, start.h), so that a heavy car on narrow tyres wears its set over the same distance as a light one.
struct TireTune {
    float wear = 1, grip = 1, floor = 0, load_ref = 0;
    bool identity() const { return wear == 1 && grip == 1 && floor == 0 && load_ref == 0; }
    bool operator==(const TireTune&) const = default;
};

} // namespace gt3r::sim::exact
