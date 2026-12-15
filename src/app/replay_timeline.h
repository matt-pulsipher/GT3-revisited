#pragma once

// The replay timeline (race/replay_scrub.h's ReplayTransport): a thin line low on the screen while
// a replay is paused, dragged or seeking, and a speed tag while it plays at another speed than 1x.
// Game independent: each game gives the numbers and its button prompts, and reads back what a
// pointer hit.
//
//   {L2}{R2} Step a frame   {L1} -10 s  {R1} +5 s     (only for a while after a scrub control)
//   Paused  Speed 1/4x                       0:42.3 / 3:05.0
//   ━━━━━━━━━━━━━━━━━━━━●──────────────────────────────────────
//
// Nothing but the line and its text has a background (a faint one behind the text). The prompts
// show from the first scrub control (a step, a jump, the speed, a drag) and fade out kHintSeconds
// after the last. On a touch screen a tap on the line opens a row of buttons instead (-10 s,
// -1 frame, Play, +1 frame, +5 s, the speed), which closes kButtonSeconds after the last tap.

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
    float width = 360.0f;      // the line's width at most (UI units; a game's own marks beside it stay clear)
    bool short_labels = false; // a touch screen's buttons "-1 f", "+1 f" and the speed alone ("1x"), for a narrow line
    std::string back_jump = "-10 s", fwd_jump = "+5 s"; // the jump buttons' labels (ReplayTransport's jumps)
};

class ReplayTimeline {
public:
    static constexpr float kHintSeconds = 3.0f;   // the prompts stay this long after the last scrub control
    static constexpr float kFadeSeconds = 0.5f;   // and fade out over the last of it
    static constexpr float kButtonSeconds = 4.0f; // a touch screen's buttons stay this long after the last tap

    // Open: a tap on the line opened the touch buttons (it seeks nowhere).
    enum class Hit : u8 { None, Track, Open, Play, Speed, BackJump, BackFrame, FwdFrame, FwdJump, Panel };

    // The line; remembers where its parts are for hit().
    void draw(Ui& ui, const ReplayTimelineView& v);
    // The speed tag alone (playing at another speed than 1x, the line hidden).
    void draw_speed(Ui& ui, std::string_view speed);
    // The prompts' and buttons' clocks.
    void tick(float dt);
    // A scrub control was used: the prompts show (or the touch buttons stay open) a while.
    void poke();
    void open_buttons() { buttons_t_ = kButtonSeconds; }
    // The prompts and buttons hidden at once (the replay plays on).
    void close() { hint_t_ = buttons_t_ = 0; }
    bool buttons_open() const { return buttons_t_ > 0; }
    bool hints_shown() const { return hint_t_ > 0; }
    // What a pointer at (x, y) is on, by the last draw (`fraction`: along the track, 0 .. 1).
    Hit hit(float x, float y, float* fraction = nullptr) const;
    // A click or tap at (x, y): hit(), but a tap on the line while a touch screen's buttons are
    // closed opens them (Open); anything else hit counts as a scrub control (poke()).
    Hit tap(float x, float y, float* fraction = nullptr);
    // Along the track at x (0 .. 1), by the last draw.
    float fraction_at(float x) const;
    void forget() { shown_ = false; }
    bool shown() const { return shown_; }

private:
    bool shown_ = false;
    bool touch_ = false;
    float hint_t_ = 0, buttons_t_ = 0;
    UiRect panel_, track_, play_, speed_, back_jump_, back_frame_, fwd_frame_, fwd_jump_;
};

} // namespace gt3r
