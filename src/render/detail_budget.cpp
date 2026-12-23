#include "render/detail_budget.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace gt3r::render {

const char* car_detail_word(CarDetail d) { return d == CarDetail::Full ? "full" : d == CarDetail::High ? "high" : "original"; }

std::optional<CarDetail> parse_car_detail(std::string_view word) {
    while (!word.empty() && std::isspace(static_cast<unsigned char>(word.front()))) word.remove_prefix(1);
    while (!word.empty() && std::isspace(static_cast<unsigned char>(word.back()))) word.remove_suffix(1);
    for (CarDetail d : {CarDetail::Original, CarDetail::High, CarDetail::Full}) {
        const std::string_view w = car_detail_word(d);
        if (word.size() == w.size() && std::equal(word.begin(), word.end(), w.begin(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == b;
            }))
            return d;
    }
    return std::nullopt;
}

CarDetail default_car_detail(bool mobile) { return mobile ? CarDetail::High : CarDetail::Full; }

namespace {
constexpr size_t kLeastStep = 8000; // triangles
constexpr int kLongestHold = 120;   // windows (seconds)
} // namespace

void DetailBudget::reset(float refresh_hz) {
    *this = DetailBudget{};
    set_refresh(refresh_hz);
}

void DetailBudget::set_refresh(float refresh_hz, float cap_fps) {
    const double previous = target_ms_;
    if (refresh_hz > 1) refresh_ms_ = 1000.0 / refresh_hz;
    target_ms_ = std::ceil(1000.0 / 60.0 / refresh_ms_ - 0.05) * refresh_ms_;
    if (cap_fps > 1) target_ms_ = std::max(target_ms_, 1000.0 / cap_fps);
    if (target_ms_ != previous) { // A partial second at the old cap says nothing about misses at the new one.
        start_window();
        late_ms_ = 0, since_miss_ms_ = 1e9, slow_ = 0;
    }
}

size_t DetailBudget::room(size_t last_total) {
    total_ = last_total;
    const size_t fixed = last_total > extra_ ? last_total - extra_ : 0; // the course, and the cars at the game's detail
    uncapped_ = budget_ > fixed && last_total > 0 ? budget_ - fixed : 0;
    return std::min(uncapped_, cap_);
}

void DetailBudget::planned(size_t extra, bool wants_more) {
    extra_ = extra, wants_more_ = wants_more, fed_ = true;
}

void DetailBudget::start_window() {
    window_ms_ = totals_ = 0;
    frames_ = missed_ = wanting_ = 0;
}

// Frames miss one after the other: half of the added detail goes now. The budget stays, as what came into view may be gone in
// a moment (a wheel close to a replay's camera), unless it was just raised or this keeps happening.
void DetailBudget::cut_at_once() {
    if (since_cut_ms_ > 10000) sudden_ = 0;
    if (since_cut_ms_ > 1000) ++sudden_;
    cap_hold_ms_ = since_cut_ms_ > 5000 ? 1000 : since_cut_ms_ > 1000 ? std::min(cap_hold_ms_ * 2, 4000.0) : cap_hold_ms_;
    if (std::exchange(probed_, false) || sudden_ >= 3) {
        ceiling_ = budget_, ceiling_windows_ = hold_;
        hold_ = std::min(hold_ * 2, kLongestHold);
        budget_ = sudden_ >= 3 ? size_t(double(budget_) * 0.9) : before_probe_;
        sudden_ = 0, quick_ = false;
    }
    cap_ = extra_ / 2 >= kLeastStep ? extra_ / 2 : 0;
    cap_wait_ms_ = cap_hold_ms_;
    since_cut_ms_ = 0, clean_ = 0;
    start_window();
    late_ms_ = 0;
}

void DetailBudget::ease(double frame_ms) {
    if (cap_ == kNoCap || (cap_wait_ms_ -= frame_ms) > 0) return;
    cap_ += std::max(cap_ / 2, kLeastStep);
    cap_wait_ms_ = 250;
    if (cap_ >= uncapped_) cap_ = kNoCap;
}

DetailBudget::State DetailBudget::frame(double frame_ms) {
    const bool resolution_up = resolution_ms_ > 0;
    resolution_ms_ = std::max(resolution_ms_ - frame_ms, 0.0);
    if (!std::exchange(fed_, false)) { // no race picture in it
        start_window();
        late_ms_ = 0, probed_ = false;
        cap_ = kNoCap, since_miss_ms_ = since_cut_ms_ = 1e9, sudden_ = 0;
        hold_ = kShortestHold, ceiling_windows_ = std::min(ceiling_windows_, hold_), clean_ = 0, slow_ = 0; // (the next race may be lighter)
        return state_ = State::Idle;
    }
    if (frame_ms <= 0) return state_;
    if (frame_ms > 250) { // a load or a pause
        start_window();
        late_ms_ = 0, settle_ = 5, cut_ = false, probed_ = false, slow_ = 0;
        since_miss_ms_ = 1e9;
        return state_ = wants_more_ ? State::Growing : State::Cushion;
    }
    const State steady = extra_ > 0 ? State::Cushion : State::Idle;
    if (resolution_up) {
        start_window();
        late_ms_ = 0, probed_ = false;
        return state_ = State::Idle;
    }
    window_ms_ += frame_ms, totals_ += double(total_), ++frames_, wanting_ += wants_more_;
    since_miss_ms_ += frame_ms, since_cut_ms_ += frame_ms;
    const bool miss = late_ms_ > 0 && late_ms_ + frame_ms > 2 * target_ms_ + 0.75 * refresh_ms_;
    late_ms_ = frame_ms > target_ms_ * 1.25 ? frame_ms : 0;
    if (miss) {
        ++missed_;
        // (the frames already on their way when it was last cut do not count, nor the first seconds after a load)
        const bool again = std::exchange(since_miss_ms_, 0.0) <= 250 && since_cut_ms_ > 100;
        if (again && extra_ > 0 && (settle_ == 0 || cut_)) {
            cut_at_once();
            return state_ = State::Growing;
        }
    }
    ease(frame_ms);
    if (window_ms_ < 1000) return state_ = state_ == State::Growing || (quick_ && wants_more_) ? State::Growing : steady;

    const double avg = window_ms_ / frames_;
    const size_t total = size_t(totals_ / frames_);
    const int missed = missed_;
    const bool wanting = wanting_ * 2 > frames_;
    start_window();
    if (settle_ > 0) {
        --settle_;
        return state_; // (the seconds after a change or a load: not judged)
    }
    if (ceiling_windows_ > 0 && --ceiling_windows_ == 0) ceiling_ = 0;
    clean_ = missed == 0 && avg <= target_ms_ * 1.05 && ceiling_ == 0 ? clean_ + 1 : 0;
    if (clean_ >= 60) hold_ = kShortestHold;
    const bool probed = std::exchange(probed_, false);
    const bool too_much = probed && (missed > 1 || avg > target_ms_ * 1.05);
    if (too_much || avg > target_ms_ * 1.1 || missed >= 3) {
        // The game's own detail too slow already: the resolution's turn. No quick growth from now on (it held the resolution
        // back in each of its seconds, and there is no room to grow into).
        if (extra_ == 0 && !probed) return slow_ = 0, quick_ = false, state_ = State::Idle;
        // A second second too slow with the added detail cut: it was not what held the frames back, or too little of it.
        // All of it goes for a while (the cuts at once and the budget's steps would keep a little that costs next to
        // nothing, and the resolution would wait behind it), and the resolution judges the frames.
        if (++slow_ >= 2 && !too_much) {
            ceiling_ = std::max(budget_, kLeastStep), ceiling_windows_ = hold_;
            hold_ = std::min(hold_ * 2, kLongestHold);
            budget_ = 0, cap_ = kNoCap, slow_ = 0;
            settle_ = 1, cut_ = true;
            quick_ = false;
            return state_ = State::Growing;
        }
        if (cap_ != kNoCap) { // (the picture is under the budget already)
            cut_at_once();
            return state_ = State::Growing;
        }
        ceiling_ = probed ? budget_ : std::max(std::min(budget_, total), kLeastStep);
        ceiling_windows_ = hold_;
        hold_ = std::min(hold_ * 2, kLongestHold);
        if (too_much && avg <= target_ms_ * 1.1) budget_ = before_probe_;
        else budget_ = size_t(double(std::min(budget_, std::max(total, kLeastStep))) * std::min(target_ms_ / avg, 0.9));
        settle_ = 1, cut_ = true;
        quick_ = false;
        return state_ = State::Growing;
    }
    slow_ = 0;
    if (missed > 0) return state_ = steady; // the odd miss: as it is
    if (!wanting || cap_ != kNoCap) return state_ = steady;
    const size_t from = std::max(budget_, total);
    const size_t up = from + std::max(size_t(double(from) * (quick_ ? 0.15 : 0.05)), kLeastStep);
    if (ceiling_ > 0 && up >= ceiling_) return state_ = steady;
    before_probe_ = budget_;
    budget_ = up;
    probed_ = true;
    return state_ = State::Growing;
}

double DetailBudget::for_resolution(double frame_ms) const {
    if (state_ == State::Growing) return -1;
    return state_ == State::Cushion && frame_ms <= 250 ? std::min(frame_ms, target_ms_) : frame_ms;
}

} // namespace gt3r::render
