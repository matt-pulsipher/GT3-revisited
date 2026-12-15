#pragma once

// The replay timeline (race/replay_scrub.h's ReplayTransport): a small panel at the foot of the
// screen while a replay is paused, dragged or seeking, and a speed tag while it plays at another
// speed than 1x. Game independent: each game gives the numbers and its button prompts, and reads
// back what a pointer hit.
//
//   Paused  1/4x                                   0:42.3 / 3:05.0
//   ━━━━━━━━━━━━━━━━━━━━●──────────────────────────────────────────
//   {L2}/{R2} Frame   {L1}/{R1} 5 s   {Square} Play   {Triangle} Speed
//
// On a touch screen the prompt row is a row of buttons instead (-5 s, -1 frame, Play, +1 frame,
// +5 s, the speed).

#include "app/ui.h"
#include "base/bytes.h"

#include <string>

namespace gt3r {

struct ReplayTimelineView {
    u32 frame = 0, frames = 0; // where the replay is, and its length (steps)
    double hz = 60.0;          // its steps per second
    bool paused = false;
    std::string speed;         // the speed's label ("1/4x"); empty at 1x
    bool seeking = false;      // a seek is in flight
    u32 seek_target = 0;
    float seek_progress = 0;   // 0 .. 1
    std::string hint;          // the pad's prompts (Ui::expand_prompts tokens), shown without a touch screen
};

class ReplayTimeline {
public:
    enum class Hit : u8 { None, Track, Play, Speed, BackJump, BackFrame, FwdFrame, FwdJump, Panel };

    // The panel; remembers where its parts are for hit().
    void draw(Ui& ui, const ReplayTimelineView& v);
    // The speed tag alone (playing at another speed than 1x, the panel hidden).
    void draw_speed(Ui& ui, std::string_view speed);
    // What a pointer at (x, y) is on, by the last draw (`fraction`: along the track, 0 .. 1).
    Hit hit(float x, float y, float* fraction = nullptr) const;
    // Along the track at x (0 .. 1), by the last draw.
    float fraction_at(float x) const;
    void forget() { shown_ = false; }
    bool shown() const { return shown_; }

private:
    bool shown_ = false;
    bool touch_ = false;
    UiRect panel_, track_, play_, speed_, back_jump_, back_frame_, fwd_frame_, fwd_jump_;
};

} // namespace gt3r
