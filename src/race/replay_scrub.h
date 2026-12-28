#pragma once

// Replay scrubbing, independent of the game that plays the replay:
// - KeyframeStore<State>: snapshots of a replay's whole state, by frame, in bounded memory. Frame 0 is
//   always kept; past its entry or byte cap the store doubles its stride and drops the frames off it. With a
//   budget for them it also keeps near states: frames before a seek's target, kept as the seek steps past them, so
//   that stepping back a frame at a time runs a few steps and not up to a stride of them.
// - ReplaySeek: a seek spread over display frames. It restores the nearest keyframe when that is
//   closer than stepping on, then steps forward within a time budget each frame; a newer target
//   replaces the one in flight.
// - KeyframeSeekHost: ReplaySeek's host over a game's KeyframeStore: the latest keyframe at or before
//   the target put back (else the replay from its start, going back), then the game's steps, a
//   keyframe kept wherever one is due.
// - ReplayTransport: pause, playback speed, the timeline's visibility and the seek arithmetic.
// - ReplayScrubControls: the pad's scrub buttons turned into transport actions (held buttons repeat).
// A game supplies the snapshot of its race (simulation and screen state), the restore and the step.

#include "base/bytes.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace gt3r::race {

// How much memory a replay's keyframes may take, for a KeyframeStore limited by it alone (no entry cap).
struct KeyframeLimit {
    static constexpr size_t kAlways = 120;          // this many are kept however large each one is
    static constexpr int kSmallComputer = 6 * 1024; // the system memory (MiB) under which a computer has a phone's limit

    size_t bytes = size_t(64) << 20;

    // `system_mib`: SDL_GetSystemRAM (0 or less: not known).
    static KeyframeLimit of(bool phone, int system_mib) {
        return {size_t(phone || system_mib < kSmallComputer ? 64 : 192) << 20};
    }
    // What a keyframe of `size` bytes counts for: never so much that kAlways of them pass the limit.
    size_t counted(size_t size) const { return std::min(size, bytes / (kAlways + 1)); }
};

template <typename State>
class KeyframeStore {
public:
    static constexpr u32 kDefaultStride = 300;                  // 5 s at 60 Hz
    static constexpr size_t kDefaultMaxEntries = 120;            // 10 min at the default stride before thinning
    static constexpr size_t kDefaultMaxBytes = size_t(256) << 20; // 256 MiB

    struct Entry {
        u32 frame = 0;
        size_t bytes = 0;
        State state;
    };

    explicit KeyframeStore(u32 stride = kDefaultStride, size_t max_entries = kDefaultMaxEntries,
                           size_t max_bytes = kDefaultMaxBytes, size_t near_bytes = 0) {
        reset(stride, max_entries, max_bytes, near_bytes);
    }

    // `near_bytes`: the near states' memory at most, beside the keyframes' `max_bytes` (0: none are kept).
    void reset(u32 stride = kDefaultStride, size_t max_entries = kDefaultMaxEntries, size_t max_bytes = kDefaultMaxBytes,
               size_t near_bytes = 0) {
        entries_.clear();
        near_.clear();
        bytes_ = near_bytes_ = state_bytes_ = 0;
        near_grid_ = near_run_ = 0;
        max_near_bytes_ = near_bytes;
        stride_ = std::max<u32>(1, stride);
        max_entries_ = std::max<size_t>(2, max_entries);
        max_bytes_ = max_bytes;
    }

    // A new cadence and caps for the store as it is (its entries thinned to fit; frame 0 stays).
    void configure(u32 stride, size_t max_entries, size_t max_bytes = kDefaultMaxBytes) {
        stride_ = std::max<u32>(1, stride);
        max_entries_ = std::max<size_t>(2, max_entries);
        max_bytes_ = max_bytes;
        thin_to_stride();
        fit();
    }

    bool should_capture(u32 frame) const {
        if (frame != 0 && (frame % stride_) != 0) return near_due(frame) && !has_near(frame);
        return !has_frame(frame);
    }

    bool has_frame(u32 frame) const {
        auto it = lower(entries_, frame);
        return it != entries_.end() && it->frame == frame;
    }

    bool has_near(u32 frame) const {
        auto it = lower(near_, frame);
        return it != near_.end() && it->frame == frame;
    }

    // `bytes`: the snapshot's memory, for the byte caps and the store's totals. True: kept as a keyframe, false: as a near state.
    bool put(u32 frame, State state, size_t bytes = 0) {
        state_bytes_ = bytes;
        if (near_due(frame)) {
            put_in(near_, near_bytes_, frame, std::move(state), bytes);
            while (near_bytes_ > max_near_bytes_) near_bytes_ -= near_.front().bytes, near_.erase(near_.begin());
            return false;
        }
        put_in(entries_, bytes_, frame, std::move(state), bytes);
        fit();
        return true;
    }

    // A seek goes to `target`: the near states kept from here on are the ones before it, those of no use to it dropped. They
    // are the last few frames up to it, a run of `near_run_`, and every `near_grid_`th frame of its stride, so that going
    // back past the run steps on from the grid (and keeps the next run) rather than from the keyframe.
    void aim(u32 target) {
        aim_ = target;
        const u32 most = state_bytes_ > 0 ? u32(std::min<size_t>(max_near_bytes_ / state_bytes_, stride_)) : 0; // states that fit
        near_grid_ = most >= kMinNear ? std::max(kNearGrid, (stride_ + most / 2 - 1) / (most / 2)) : 0;
        near_run_ = std::min(near_grid_, most / 2);
        std::erase_if(near_, [this](const Entry& e) { return !near_due(e.frame); });
        near_bytes_ = 0;
        for (const Entry& e : near_) near_bytes_ += e.bytes;
    }

    // Where a seek to `target` steps on from: the latest near state before it when that is later than any keyframe, else the
    // latest keyframe at or before it. (Never the target's own near state: what a step leaves outside the states is then
    // always the target's.)
    const Entry* start_for(u32 target) const {
        const Entry* key = at_or_before(target);
        auto it = lower(near_, target);
        if (it == near_.begin() || (key && key->frame >= std::prev(it)->frame)) return key;
        return &*std::prev(it);
    }

    // The latest entry at or before `target` (nullptr when there is none).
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
    size_t max_bytes() const { return max_bytes_; }
    size_t bytes() const { return bytes_; } // the snapshots' memory, as put() was given it
    const std::vector<Entry>& entries() const { return entries_; }
    size_t near_size() const { return near_.size(); }
    size_t near_bytes() const { return near_bytes_; }
    size_t max_near_bytes() const { return max_near_bytes_; }

private:
    static constexpr u32 kNearGrid = 8; // the near states' grid at its finest (few enough steps for one display frame)
    static constexpr u32 kMinNear = 4;  // room for fewer near states than this keeps none

    static typename std::vector<Entry>::const_iterator lower(const std::vector<Entry>& v, u32 frame) {
        return std::lower_bound(v.begin(), v.end(), frame, [](const Entry& e, u32 f) { return e.frame < f; });
    }
    static void put_in(std::vector<Entry>& v, size_t& total, u32 frame, State&& state, size_t bytes) {
        auto it = v.begin() + (lower(v, frame) - v.cbegin());
        if (it != v.end() && it->frame == frame) {
            total = total - it->bytes + bytes;
            it->state = std::move(state);
            it->bytes = bytes;
        } else {
            v.insert(it, Entry{frame, bytes, std::move(state)});
            total += bytes;
        }
    }
    // A frame whose near state the seek to aim_ keeps: in its stride and not past it, on the grid or in the run up to it.
    bool near_due(u32 frame) const {
        return near_grid_ != 0 && frame <= aim_ && frame % stride_ != 0 && frame / stride_ == aim_ / stride_ &&
               (frame % near_grid_ == 0 || aim_ - frame < near_run_);
    }
    void thin_to_stride() {
        std::erase_if(entries_, [this](const Entry& e) { return e.frame != 0 && (e.frame % stride_) != 0; });
        bytes_ = 0;
        for (const Entry& e : entries_) bytes_ += e.bytes;
    }
    // Past a cap: double the stride until the store fits (frame 0 alone always fits).
    void fit() {
        while (entries_.size() > 1 && (entries_.size() > max_entries_ || bytes_ > max_bytes_)) {
            if (stride_ > (1u << 30)) {
                entries_.resize(1);
                thin_to_stride();
                break;
            }
            stride_ *= 2;
            thin_to_stride();
        }
    }

    u32 stride_ = kDefaultStride;
    size_t max_entries_ = kDefaultMaxEntries;
    size_t max_bytes_ = kDefaultMaxBytes;
    size_t bytes_ = 0;
    std::vector<Entry> entries_;
    // The near states of a seek to aim_ (aim).
    u32 aim_ = 0, near_grid_ = 0, near_run_ = 0; // (a grid of 0: none kept)
    size_t max_near_bytes_ = 0, near_bytes_ = 0;
    size_t state_bytes_ = 0; // the last snapshot's memory
    std::vector<Entry> near_;
};

// The keyframes a store drops, kept until release() frees them one at a time: half of a long replay's freed in one step would
// hold up a frame. (State: cheap to copy, its memory shared.)
template <typename State>
class DroppedKeyframes {
public:
    // Before `store` takes a keyframe of `bytes` at `frame`: past its limit it drops every other one.
    void before_put(const KeyframeStore<State>& store, u32 frame, size_t bytes) {
        if (frame % store.stride() != 0 || store.bytes() + bytes <= store.max_bytes()) return;
        for (const auto& e : store.entries())
            if (e.frame % (store.stride() * 2) != 0) states_.push_back(e.state);
    }
    void release() {
        if (!states_.empty()) states_.pop_back();
    }
    void clear() { states_.clear(); }
    size_t size() const { return states_.size(); }

private:
    std::vector<State> states_;
};

// A seek spread over display frames. The host (the game's replay) gives:
//   u32 frame()               the frame the replay is on
//   u32 restore_for(u32 t)    put back the keyframe to start stepping towards t from, when that is
//                             closer than going on from frame() (always when t < frame()); the frame
//                             the replay is on after it
//   bool step()               one replay step (false: the replay cannot go on)
class ReplaySeek {
public:
    enum class Result : u8 { Idle, Working, Landed, Failed };
    static constexpr double kDefaultBudget = 0.008; // seconds of stepping per display frame

    // A seek to `target`, replacing any seek in flight.
    void request(u32 target) {
        if (!active_) began_ = std::chrono::steady_clock::now();
        target_ = target;
        active_ = true;
        planned_ = false;
    }
    void cancel() { active_ = planned_ = false; }
    bool active() const { return active_; }
    u32 target() const { return target_; }
    // How far the seek in flight has come (0 .. 1), from where its stepping began.
    float progress(u32 frame) const {
        if (!active_ || !planned_ || target_ <= from_) return active_ ? 0.0f : 1.0f;
        return std::clamp(float(frame - std::min(frame, from_)) / float(target_ - from_), 0.0f, 1.0f);
    }
    // Steps of the seek in flight still to run (0 before it is planned).
    u32 remaining(u32 frame) const { return active_ && planned_ && target_ > frame ? target_ - frame : 0; }
    // How long seeks have run one after another (a newer target replacing one in flight keeps the clock).
    double seconds(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const {
        return active_ ? std::chrono::duration<double>(now - began_).count() : 0.0;
    }
    // A seek's progress is worth showing once it has run kShowAfter (most land within a frame or two: no flash of it).
    static constexpr double kShowAfter = 0.25;
    bool show_progress(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const {
        return active_ && seconds(now) >= kShowAfter;
    }

    // This display frame's share of the seek: at least one step, then steps until `budget_s` seconds have passed.
    template <typename Host>
    Result run(Host& host, double budget_s = kDefaultBudget) {
        if (!active_) return Result::Idle;
        if (!planned_) {
            from_ = host.restore_for(target_);
            planned_ = true;
        }
        const auto t0 = std::chrono::steady_clock::now();
        int steps = 0;
        while (host.frame() < target_) {
            if (steps > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= budget_s)
                return Result::Working;
            if (!host.step()) {
                cancel();
                return Result::Failed;
            }
            ++steps;
        }
        cancel();
        return Result::Landed;
    }

private:
    u32 target_ = 0, from_ = 0;
    bool active_ = false, planned_ = false;
    std::chrono::steady_clock::time_point began_{};
};

// ReplaySeek's host over a game's keyframes. The game gives:
//   u32 frame() const        the frame the replay is on
//   bool step()              one replay step, unheard (false: the replay cannot go on)
//   void capture()           the state of the frame the replay is on put in the store
//   bool restore(const State&) the replay put back as a keyframe holds it (false: it could not be)
//   void restart()           the replay from its first frame (going back with no keyframe to start from)
// A seek puts back the store's latest state before its target (KeyframeStore::start_for) when that is nearer than
// stepping on from the frame shown (always going back), and keeps a state at each frame one is due as it steps.
template <typename State, typename Game>
struct KeyframeSeekHost {
    Game& game;
    KeyframeStore<State>& keys;
    u32 frame() const { return game.frame(); }
    u32 restore_for(u32 target) {
        const u32 at = game.frame();
        keys.aim(target);
        const auto* e = keys.start_for(target);
        if (e && (target < at || e->frame > at) && game.restore(e->state)) return game.frame();
        if (target < at) game.restart();
        return game.frame();
    }
    bool step() {
        const u32 before = game.frame();
        if (!game.step()) return false;
        if (keys.should_capture(game.frame())) game.capture();
        return game.frame() > before;
    }
};

// Replay playback controls: speed, pause and the timeline's visibility. The timeline shows while the
// replay is paused, while its timeline is dragged, while a seek runs and for a moment after a jump or a
// change of speed; never through plain playback.
class ReplayTransport {
public:
    static constexpr std::array<double, 5> kSpeeds{0.25, 0.5, 1.0, 2.0, 4.0};
    static constexpr size_t kNormalSpeedIndex = 2; // 1x
    static constexpr u32 kBackJumpTicks = 600;     // a jump back: 10 s at 60 Hz (room to step or play on to the moment wanted)
    static constexpr u32 kFwdJumpTicks = 300;      // a jump on: 5 s
    static constexpr double kRevealSeconds = 1.5;  // after a jump or a change of speed

    void reset();

    bool bar_visible() const { return paused_ || dragging_ || bar_timer_ > 0.0; }
    bool paused() const { return paused_; }
    bool dragging() const { return dragging_; }
    double speed() const { return kSpeeds[speed_index_]; }
    bool normal_speed() const { return speed_index_ == kNormalSpeedIndex; }
    size_t speed_index() const { return speed_index_; }
    std::string speed_label() const; // "1/4x", "1/2x", "1x", "2x", "4x"

    void reveal(double seconds = kRevealSeconds);
    void toggle_pause();
    void set_paused(bool paused);
    // 1x -> 2x -> 4x -> 1/4x -> 1/2x -> 1x.
    void cycle_speed();
    void step_speed(int delta);

    // Dragging the timeline holds the replay; letting go plays on as before the drag.
    void begin_drag();
    void end_drag();

    void tick_ui(double dt);

    static u32 clamp_target(s64 target, u32 total_ticks);
    static u32 relative_target(u32 current, s64 delta, u32 total_ticks);
    static u32 fraction_to_tick(float fraction, u32 total_ticks);
    static std::string format_time(u32 tick, double hz); // "m:ss.t"

private:
    bool paused_ = false;
    bool dragging_ = false;
    bool paused_before_drag_ = false;
    size_t speed_index_ = kNormalSpeedIndex;
    double bar_timer_ = 0.0;
};

// The pad's scrub buttons, as each game maps them, for one display frame.
struct ReplayScrubPad {
    bool pause = false;            // pressed: pause / play
    bool speed = false;            // pressed: next speed
    bool back = false, fwd = false; // held: step back / forward (a frame while paused, else a jump)
    bool back_pressed = false, fwd_pressed = false;
    bool jump_back = false, jump_fwd = false; // pressed: jump back 10 s / on 5 s while paused
};

// What the scrub buttons asked for this frame.
struct ReplayScrubAction {
    bool toggle_pause = false;
    bool cycle_speed = false;
    s64 seek = 0; // frames to move (0: none)
};

class ReplayScrubControls {
public:
    static constexpr double kRepeatDelay = 0.35;  // s before a held step repeats
    static constexpr double kRepeatPaused = 0.05; // s between repeated frame steps while paused
    static constexpr double kRepeatPlaying = 0.25; // s between repeated jumps while playing

    void reset() { hold_t_ = 0, hold_dir_ = 0; }
    ReplayScrubAction update(const ReplayScrubPad& pad, bool paused, double dt);

private:
    double hold_t_ = 0;
    int hold_dir_ = 0;
};

} // namespace gt3r::race
