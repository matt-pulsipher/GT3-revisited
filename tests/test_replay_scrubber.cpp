// A replay's scrubbing as the race screens run it (app/replay_scrubber.h): the pad's jumps (back 10 s, on 5 s), the
// prompts' line, the quiet seek's line and the picture held while a seek runs, the screenshot preset.

#include "test_framework.h"

#include "app/replay_scrubber.h"

#include <chrono>
#include <thread>

using namespace gt3r;
using race::ReplayTransport;

TEST(replay_scrubber_jumps) {
    ReplayScrubber s;
    race::ReplayScrubPad p;
    s.transport().set_paused(true);
    // L1 while paused: back 10 s; R1: on 5 s; L2: a frame back.
    p.jump_back = true;
    CHECK(!s.update(p, {}, 3000, 9000, 0.016));
    CHECK(s.seek().active() && s.seek().target() == 3000 - ReplayTransport::kBackJumpTicks);
    p = {};
    p.jump_fwd = true;
    s.update(p, {}, 3000, 9000, 0.016); // (from the target in flight)
    CHECK(s.seek().target() == 3000 - ReplayTransport::kBackJumpTicks + ReplayTransport::kFwdJumpTicks);
    s.seek().cancel();
    p = {};
    p.back = p.back_pressed = true;
    s.update(p, {}, 3000, 9000, 0.016);
    CHECK(s.seek().target() == 2999);
    // Near the start the jump back stops at 0; near the end the jump on at the last frame.
    s.seek().cancel();
    p = {};
    p.jump_back = true;
    s.update(p, {}, 100, 9000, 0.016);
    CHECK(s.seek().target() == 0);
    s.seek().cancel();
    p = {};
    p.jump_fwd = true;
    s.update(p, {}, 8900, 9000, 0.016);
    CHECK(s.seek().target() == 9000);
    // Play / pause asked: the game's to do.
    p = {};
    p.pause = true;
    CHECK(s.update(p, {}, 100, 9000, 0.016));
}

TEST(replay_scrubber_prompts) {
    ReplayScrubber s;
    ReplayScrubPrompts p;
    p.play = "{Square}", p.speed = "{Triangle}", p.photo = "{R3}";
    s.transport().set_paused(true);
    CHECK(s.hint(p) == "{L2}{R2} Step a frame   {L1} -10 s  {R1} +5 s   {Square} Play   {Triangle} Speed   {R3} Photo");
    s.transport().set_paused(false);
    CHECK(s.hint(p) == "{L2} -10 s  {R2} +5 s   {Square} Pause   {Triangle} Speed");
    // A game without a play button nor Photo mode.
    ReplayScrubPrompts q;
    q.speed = "{Circle}";
    s.transport().set_paused(true);
    CHECK(s.hint(q) == "{L2}{R2} Step a frame   {L1} -10 s  {R1} +5 s   {Circle} Speed");
    const ReplayTimelineView v = s.view(10, 100, 60.0, q);
    CHECK(v.back_jump == "-10 s" && v.fwd_jump == "+5 s" && v.hint == s.hint(q));
}

TEST(replay_scrubber_quiet_seek) {
    ReplayScrubber s;
    ReplayScrubPrompts p;
    // Without quiet_seeks the line shows a seek at once.
    s.request(500, 1000);
    ReplayTimelineView v = s.view(100, 1000, 60.0, p);
    CHECK(v.seeking && v.frame == 100 && v.seek_target == 500);
    CHECK(!s.picture_held() && !s.take_freeze());
    // With them: the playhead at the target and no progress until the seek has run a moment; the picture held, frozen once.
    s.set_options({true, true, true});
    s.seek().cancel();
    s.request(500, 1000);
    v = s.view(100, 1000, 60.0, p);
    CHECK(!v.seeking && v.frame == 500 && v.short_labels);
    CHECK(s.picture_held() && s.take_freeze() && !s.take_freeze());
    std::this_thread::sleep_for(std::chrono::duration<double>(race::ReplaySeek::kShowAfter + 0.05));
    v = s.view(100, 1000, 60.0, p);
    CHECK(v.seeking && v.frame == 100 && v.seek_progress >= 0.0f);
    // A seek past the end stops at it.
    s.request(5000, 1000);
    CHECK(s.seek().target() == 1000);
    s.seek().cancel();
    CHECK(!s.picture_held() && !s.take_freeze());
    // The next seek freezes the picture anew.
    s.request(10, 1000);
    CHECK(s.take_freeze());
}

TEST(replay_scrubber_preset) {
    ReplayScrubber s;
    const std::string spec = "2:pause/3:seek400/3:speed/4:touch/5:play";
    CHECK(!s.preset(spec, 1000));            // frame 1: nothing
    CHECK(s.preset(spec, 1000) == true);     // frame 2: pause asked
    CHECK(!s.preset(spec, 1000));            // frame 3: a seek and the next speed
    CHECK(s.seek().target() == 400 && s.transport().speed_label() == "2x");
    CHECK(!s.preset(spec, 1000) && s.preset_touch());
    CHECK(s.preset(spec, 1000) == false);    // frame 5: play asked
    CHECK(!s.preset("", 1000));
}
