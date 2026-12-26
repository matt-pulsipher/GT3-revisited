#include "race/occlusion_history.h"

#include <iterator>

namespace gt3r::race {

namespace {

// The grid's places inside its cells, in sixteenths of a cell from its centre: one per row and
// column of an 8 x 8 split, ordered so that any run of frames spreads over the cell.
constexpr int kShift[OcclusionHistory::kCycle][2] = {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}};

} // namespace

void OcclusionHistory::begin(const render::Vec3& eye, const render::Mat4& view) {
    const render::Vec3 fwd{-view.at(2, 0), -view.at(2, 1), -view.at(2, 2)};
    const render::Vec3 d = eye - eye_;
    const bool cut = !started_ || dot(d, d) > 10.0f * 10.0f || dot(fwd, forward_) < 0.866f;
    eye_ = eye, forward_ = fwd, started_ = true;
    ++frame_, ahead_ = 0;
    if (cut) lights_.clear();
    else if (frame_ % kCycle == 0) // the lights out of the test a while
        for (auto it = lights_.begin(); it != lights_.end();)
            it = frame_ - it->second.seen > uint32_t(kCycle) ? lights_.erase(it) : std::next(it);
}

std::array<float, 2> OcclusionHistory::shift(int ahead) const {
    const int* s = kShift[(frame_ + uint32_t(ahead)) % kCycle];
    return {float(s[0]) / 16.0f, float(s[1]) / 16.0f};
}

float OcclusionHistory::add(const void* key, float open, int car) {
    Entry& e = lights_[{key, car}];
    if (e.count > 0 && e.seen + 1 != frame_) e.count = 0; // out of the test since: starts over
    if (e.count > 0 && e.seen == frame_) { // a second test this frame (one view drawn twice): its latest
        e.open[(e.count - 1) % kCycle] = open;
    } else {
        e.open[e.count % kCycle] = open;
        ++e.count;
    }
    e.seen = frame_;
    const int n = e.count < kCycle ? e.count : kCycle;
    float sum = 0;
    for (int i = 0; i < n; ++i) sum += e.open[i];
    return sum / float(n);
}

} // namespace gt3r::race
