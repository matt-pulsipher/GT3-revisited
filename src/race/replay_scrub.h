#pragma once

// Replay scrubbing and periodic deterministic keyframe snapshots:
// - KeyframeStore<State>: bounded-memory snapshot cache sorted by frame index. Always retains
//   frame 0 and thins by doubling its stride when a long replay exceeds max_entries, so seeking
//   backward or forward to any frame only steps from the nearest cached keyframe.
// - ReplayTransport: SDL-free playback speed, scrub-pause, timeline visibility and seek-target
//   state machine for interactive replay scrubbing.

#include "base/bytes.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace gt3r::race {

template <typename State>
class KeyframeStore {
public:
    static constexpr u32 kDefaultStride = 300;       // 5 s at 60 Hz
    static constexpr size_t kDefaultMaxEntries = 120; // ~10 min at 5 s stride before thinning

    struct Entry {
        u32 frame = 0;
        State state;
    };

    explicit KeyframeStore(u32 stride = kDefaultStride, size_t max_entries = kDefaultMaxEntries)
        : stride_(std::max<u32>(1, stride)), max_entries_(std::max<size_t>(2, max_entries)) {}

    void reset(u32 stride = kDefaultStride, size_t max_entries = kDefaultMaxEntries) {
        entries_.clear();
        stride_ = std::max<u32>(1, stride);
        max_entries_ = std::max<size_t>(2, max_entries);
    }

    // Reconfigures cadence/cap on an existing cache, thinning existing entries if needed (frame 0 stays).
    void configure(u32 stride, size_t max_entries) {
        stride_ = std::max<u32>(1, stride);
        max_entries_ = std::max<size_t>(2, max_entries);
        thin_to_stride();
        while (entries_.size() > max_entries_) {
            stride_ *= 2;
            thin_to_stride();
        }
    }

    bool should_capture(u32 frame) const {
        if (frame != 0 && (frame % stride_) != 0) return false;
        return !has_frame(frame);
    }

    bool has_frame(u32 frame) const {
        auto it = std::lower_bound(entries_.begin(), entries_.end(), frame,
                                   [](const Entry& e, u32 f) { return e.frame < f; });
        return it != entries_.end() && it->frame == frame;
    }

    void put(u32 frame, State state) {
        auto it = std::lower_bound(entries_.begin(), entries_.end(), frame,
                                   [](const Entry& e, u32 f) { return e.frame < f; });
        if (it != entries_.end() && it->frame == frame) {
            it->state = std::move(state);
        } else {
            entries_.insert(it, Entry{frame, std::move(state)});
        }
        while (entries_.size() > max_entries_) {
            stride_ *= 2;
            thin_to_stride();
        }
    }

    // Largest cached entry with entry.frame <= target (nullptr when empty or none <= target).
    const Entry* at_or_before(u32 target) const {
        auto it = std::upper_bound(entries_.begin(), entries_.end(), target,
                                   [](u32 f, const Entry& e) { return f < e.frame; });
        if (it == entries_.begin()) return nullptr;
        return &*std::prev(it);
    }

    std::vector<u32> frames() const {
        std::vector<u32> out;
        out.reserve(entries_.size());
        for (const Entry& e : entries_) out.push_back(e.frame);
        return out;
    }

    size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    u32 stride() const { return stride_; }
    size_t max_entries() const { return max_entries_; }
    const std::vector<Entry>& entries() const { return entries_; }

private:
    void thin_to_stride() {
        std::erase_if(entries_, [this](const Entry& e) { return e.frame != 0 && (e.frame % stride_) != 0; });
    }

    u32 stride_ = kDefaultStride;
    size_t max_entries_ = kDefaultMaxEntries;
    std::vector<Entry> entries_;
};

// Interactive replay playback controls: speed multiplier, scrub-pause, timeline visibility and seek math.
class ReplayTransport {
public:
    static constexpr std::array<double, 5> kSpeeds{0.25, 0.5, 1.0, 2.0, 4.0};
    static constexpr size_t kNormalSpeedIndex = 2; // 1.0x
    static constexpr u32 kJumpTicks = 300;         // 5 s at 60 Hz
    static constexpr double kAutoHideSeconds = 3.0;

    void reset();

    bool bar_pinned() const { return bar_pinned_; }
    bool bar_visible() const { return bar_pinned_ || paused_ || dragging_ || bar_timer_ > 0.0; }
    bool paused() const { return paused_; }
    bool dragging() const { return dragging_; }
    double speed() const { return kSpeeds[speed_index_]; }
    size_t speed_index() const { return speed_index_; }
    std::string speed_label() const;

    void toggle_bar();
    void reveal(double seconds = kAutoHideSeconds);
    void toggle_pause();
    void set_paused(bool paused);
    // Cycles 1x -> 2x -> 4x -> 0.25x -> 0.5x -> 1x and briefly reveals the timeline bar.
    void cycle_speed();
    void step_speed(int delta);

    // Dragging the timeline pauses playback while dragging and restores the prior pause state on release.
    void begin_drag();
    void end_drag();

    void tick_ui(double dt);

    static u32 clamp_target(s64 target, u32 total_ticks);
    static u32 relative_target(u32 current, s64 delta, u32 total_ticks);
    static u32 fraction_to_tick(float fraction, u32 total_ticks);
    static std::string format_time(u32 tick, double hz);

private:
    bool bar_pinned_ = false;
    bool paused_ = false;
    bool dragging_ = false;
    bool paused_before_drag_ = false;
    size_t speed_index_ = kNormalSpeedIndex;
    double bar_timer_ = 0.0;
};

} // namespace gt3r::race
