#include "race/photo_history.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gt3r::race {

void PhotoHistory::push(u32 tick, const std::vector<sim::VehicleState>& cars) {
    if (count_ > 0) {
        const Tick& last = state(count_ - 1);
        if (tick != last.tick + 1 || cars.size() != last.cars.size()) count_ = 0;
    }
    if (count_ == 0) first_ = 0;
    if (count_ == kStates) first_ = (first_ + 1) % kStates, --count_; // (the oldest goes)
    Tick& t = ring_[(first_ + count_) % kStates];
    t.tick = tick;
    t.cars.assign(cars.begin(), cars.end()); // (the slot's capacity kept)
    ++count_;
}

std::optional<sim::VehicleState> PhotoHistory::at(size_t car, float t) const {
    if (count_ == 0 || car >= state(count_ - 1).cars.size()) return std::nullopt;
    const int n = int(count_);
    if (n == 1) return state(0).cars[car];
    // From the oldest state: x in 0..n-1.
    const float x = std::clamp(t + float(n - 1), 0.0f, float(n - 1));
    const int i = std::min(int(std::floor(x)), n - 2);
    return interpolate(state(size_t(i)).cars[car], state(size_t(i) + 1).cars[car], x - float(i));
}

} // namespace gt3r::race
