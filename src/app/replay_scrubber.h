#pragma once

// A replay's scrubbing as a game's race screen runs it: the transport (pause, speed), the pad's scrub buttons, the pointer
// on the timeline and its buttons, the seek in flight and the timeline itself (race/replay_scrub.h, app/replay_timeline.h).
// Game independent: each game maps its pad (ReplayScrubPad), names its buttons in the prompts (ReplayScrubPrompts), owns
// what pausing means and gives the seek's host (KeyframeSeekHost over its keyframes, or its own).
//
// Options a game sets:
// - quiet_seeks: a seek's progress shows only once it has run a moment (ReplaySeek::show_progress); until then the line's
//   playhead stands at the seek's target, so a seek that lands within a frame or two never flashes it.
// - hold_picture: the picture held while a seek runs (the last one before it, frozen: picture_held, take_freeze), not the
//   frames the seek passes through.

#include "app/replay_timeline.h"
#include "app/ui.h"
#include "race/replay_scrub.h"

#include <optional>
#include <span>
#include <string>

namespace gt3r {

// The pad's buttons for each scrub control (Ui::expand_prompts tokens); an empty one has no prompt.
struct ReplayScrubPrompts {
    std::string back = "{L2}", fwd = "{R2}";           // a frame back / on while paused, else a jump
    std::string jump_back = "{L1}", jump_fwd = "{R1}"; // a jump back / on while paused
    std::string play;                                  // play / pause (empty: the game's own way to play on)
    std::string speed;                                 // the next speed
    std::string photo;                                 // Photo mode while paused (empty: none)
};

class ReplayScrubber {
public:
    struct Options {
        bool quiet_seeks = false;
        bool hold_picture = false;
        bool short_labels = false; // ReplayTimelineView::short_labels
    };
    void set_options(const Options& o) { options_ = o; }
    const Options& options() const { return options_; }

    race::ReplayTransport& transport() { return transport_; }
    const race::ReplayTransport& transport() const { return transport_; }
    race::ReplaySeek& seek() { return seek_; }
    const race::ReplaySeek& seek() const { return seek_; }
    ReplayTimeline& timeline() { return timeline_; }
    const ReplayTimeline& timeline() const { return timeline_; }

    // A new replay: the transport at 1x and playing, no seek, the controls' clocks and the preset's frames from 0.
    void reset();
    // A seek to `target` (at most `total`), replacing the one in flight.
    void request(u32 target, u32 total);
    // Where a relative move starts: the target in flight, else the frame shown.
    u32 base(u32 shown) const { return seek_.active() ? seek_.target() : shown; }

    // One display frame's controls: the pad's scrub buttons and the pointer's actions on the line (read only while it is
    // shown). `shown`: the replay's frame; `total`: its last. True when the player asked to play or pause (the game's to do).
    bool update(const race::ReplayScrubPad& pad, std::span<const PointerInput::Action> pointer, u32 shown, u32 total, double dt);
    // Screenshots: the `scrub=` preset's actions at this display frame (`<frame>:<action>` joined by '/': pause, play, speed,
    // touch, open, seek<frame>). A pause (true) or play (false) asked is the game's to do.
    std::optional<bool> preset(const std::string& spec, u32 total);
    bool preset_touch() const { return preset_touch_; } // the preset asked for the touch layout

    // The seek's share of this display frame.
    template <typename Host>
    race::ReplaySeek::Result run(Host& host, double budget_s = race::ReplaySeek::kDefaultBudget) {
        return seek_.run(host, budget_s);
    }
    // hold_picture: the picture is held (frozen) now; take_freeze is true once, at the frame a seek starts (that frame's draw
    // keeps the last picture to hold).
    bool picture_held() const { return options_.hold_picture && seek_.active(); }
    bool take_freeze();

    // The line as it stands: the replay at `shown` of `total` frames at `hz`, and the pad's prompts for its state.
    ReplayTimelineView view(u32 shown, u32 total, double hz, const ReplayScrubPrompts& prompts) const;
    // The prompts' line for the transport's state (Ui::expand_prompts tokens).
    std::string hint(const ReplayScrubPrompts& prompts) const;

private:
    Options options_;
    race::ReplayTransport transport_;
    race::ReplayScrubControls controls_;
    race::ReplaySeek seek_;
    ReplayTimeline timeline_;
    int preset_frames_ = 0;
    bool preset_touch_ = false;
    bool frozen_ = false; // the held picture was taken for the seek in flight
};

} // namespace gt3r
