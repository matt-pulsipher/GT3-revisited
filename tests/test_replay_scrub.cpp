// Replay scrubbing (race/replay_scrub.h, exact_snapshot / exact_restore): the keyframe store, the seek
// spread over frames, the transport and pad controls, and (with GT3R_DISC) seeks backward and forward
// on a recorded race that land on the same race (race_hash) and the same laps as playing it through.

#include "test_framework.h"

#include "base/log.h"
#include "disc/core_image.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "race/replay_scrub.h"
#include "sim/exact/race.h"
#include "sim/exact/race_record.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <vector>

using namespace gt3r;
using namespace gt3r::race;
namespace ex = gt3r::sim::exact;

TEST(replay_keyframes_capture_and_lookup) {
    KeyframeStore<u64> store(300, 120);
    CHECK(store.empty());
    CHECK(store.stride() == 300);
    CHECK(store.should_capture(0));
    CHECK(!store.should_capture(1));
    CHECK(!store.should_capture(299));
    CHECK(store.should_capture(300));
    CHECK(store.at_or_before(0) == nullptr);

    store.put(0, 1000);
    store.put(600, 1600);
    store.put(300, 1300); // out-of-order insert stays sorted
    CHECK(store.size() == 3);
    CHECK(!store.should_capture(0));
    CHECK(!store.should_capture(300));
    CHECK(store.should_capture(900));

    const auto* e0 = store.at_or_before(0);
    const auto* e1 = store.at_or_before(299);
    const auto* e2 = store.at_or_before(300);
    const auto* e3 = store.at_or_before(599);
    const auto* e4 = store.at_or_before(9999);
    CHECK(e0 && e0->frame == 0 && e0->state == 1000);
    CHECK(e1 && e1->frame == 0 && e1->state == 1000);
    CHECK(e2 && e2->frame == 300 && e2->state == 1300);
    CHECK(e3 && e3->frame == 300 && e3->state == 1300);
    CHECK(e4 && e4->frame == 600 && e4->state == 1600);

    // Duplicate frame overwrites in place without duplicating entries.
    store.put(300, 9999);
    CHECK(store.size() == 3);
    CHECK(store.at_or_before(300)->state == 9999);
}

TEST(replay_keyframes_power_of_two_thinning) {
    KeyframeStore<u32> store(10, 8);
    for (u32 f = 0; f <= 400; f += 10) {
        if (store.should_capture(f)) store.put(f, f * 7u);
    }

    CHECK(store.size() <= 8);
    CHECK(store.stride() > 10);
    CHECK((store.stride() % 10) == 0);

    // Frame 0 is always retained, and every other entry sits on the thinned stride.
    const auto frames = store.frames();
    CHECK(!frames.empty() && frames.front() == 0);
    for (size_t i = 0; i < frames.size(); ++i) {
        CHECK(frames[i] == 0 || (frames[i] % store.stride()) == 0);
        if (i > 0) CHECK(frames[i] > frames[i - 1]);
    }
    CHECK(store.at_or_before(0) && store.at_or_before(0)->frame == 0);
}

TEST(replay_keyframes_byte_cap) {
    KeyframeStore<u32> store(10, 1000, 5000);
    for (u32 f = 0; f <= 400; f += 10)
        if (store.should_capture(f)) store.put(f, f, 1000);
    CHECK(store.bytes() <= 5000);
    CHECK(store.size() <= 5);
    CHECK(store.at_or_before(0) && store.at_or_before(0)->frame == 0);
    size_t sum = 0;
    for (const auto& e : store.entries()) sum += e.bytes;
    CHECK(sum == store.bytes());
    store.put(store.entries().back().frame, 7, 10); // (replacing an entry counts its new size)
    sum = 0;
    for (const auto& e : store.entries()) sum += e.bytes;
    CHECK(sum == store.bytes());
}

TEST(replay_keyframes_memory_limit) {
    constexpr size_t kMib = size_t(1) << 20;
    // Phones, computers with little memory and those whose memory is not known have the smaller limit.
    CHECK(KeyframeLimit::of(true, 16384).bytes == 64 * kMib && KeyframeLimit::of(true, 0).bytes == 64 * kMib);
    CHECK(KeyframeLimit::of(false, 4096).bytes == 64 * kMib && KeyframeLimit::of(false, 0).bytes == 64 * kMib);
    CHECK(KeyframeLimit::of(false, KeyframeLimit::kSmallComputer).bytes == 192 * kMib);
    // Small to huge keyframes, played for five hours: never fewer than 120 keyframes would leave, the memory within the limit
    // unless 121 of them pass it, and frame 0 kept.
    for (const size_t limit_mib : {size_t(64), size_t(192)})
        for (const size_t size : {size_t(90) << 10, size_t(130) << 10, size_t(350) << 10, size_t(900) << 10, 3 * kMib}) {
            const KeyframeLimit limit{limit_mib * kMib};
            KeyframeStore<u32> store(300, std::numeric_limits<size_t>::max(), limit.bytes), entries(300, 120);
            size_t finer = 0, most = 0;
            for (u32 f = 0; f <= 1080000; f += 300) {
                if (store.should_capture(f)) store.put(f, f, limit.counted(size));
                if (entries.should_capture(f)) entries.put(f, f);
                CHECK(store.stride() <= entries.stride());
                finer += store.stride() < entries.stride(), most = std::max(most, store.size());
            }
            CHECK(store.at_or_before(0) && store.at_or_before(299)->frame == 0);
            CHECK(most * size <= std::max(limit.bytes, (KeyframeLimit::kAlways + 1) * size));
            if (size < 200 << 10) CHECK(finer > 0 && store.stride() < entries.stride());
        }
}

// Thinning a long replay's keyframes frees them one a step, none of them early.
TEST(replay_keyframes_dropped_one_at_a_time) {
    using State = std::shared_ptr<int>;
    KeyframeStore<State> store(300, std::numeric_limits<size_t>::max(), 800);
    DroppedKeyframes<State> dropped;
    std::vector<std::weak_ptr<int>> all;
    auto alive = [&] { return size_t(std::count_if(all.begin(), all.end(), [](const auto& w) { return !w.expired(); })); };
    size_t most_freed = 0, most_over = 0, before = 0;
    for (u32 f = 0; f <= 300 * 5000; ++f) {
        dropped.release();
        if (store.should_capture(f)) {
            State s = std::make_shared<int>(int(f));
            all.push_back(s);
            dropped.before_put(store, f, 1);
            store.put(f, std::move(s), 1);
        } else if (dropped.size() == 0) continue;
        const size_t now = alive();
        if (now < before) most_freed = std::max(most_freed, before - now);
        most_over = std::max(most_over, now > store.max_bytes() ? now - store.max_bytes() : 0);
        before = now;
        for (const auto& e : store.entries()) CHECK(e.state && *e.state == int(e.frame));
    }
    CHECK(store.stride() > 300 && most_freed == 1);
    CHECK(most_over <= 4); // (the few kept while the dropped ones go)
    for (int i = 0; i < 1000; ++i) dropped.release();
    CHECK(dropped.size() == 0 && alive() == store.size());
}

TEST(replay_keyframes_reconfigure) {
    KeyframeStore<u32> store(50, 32);
    for (u32 f = 0; f <= 500; f += 50) store.put(f, f);
    CHECK(store.size() == 11);

    store.configure(100, 4);
    CHECK(store.size() <= 4);
    CHECK(store.stride() >= 100);
    CHECK(store.at_or_before(0) && store.at_or_before(0)->frame == 0);
}

TEST(replay_keyframes_seek_equivalence_synthetic) {
    // Non-linear deterministic simulation stepped tick-by-tick; seeking via KeyframeStore must
    // match straight linear playback bit-for-bit at every target tick.
    struct SimState {
        u32 tick = 0;
        u64 rng = 0x123456789ABCDEF0ull;
        s64 pos = 0;
        s64 vel = 0;
        bool operator==(const SimState&) const = default;
    };
    auto step_sim = [](SimState& s) {
        s.rng = s.rng * 6364136223846793005ull + 1442695040888963407ull;
        const s64 accel = s64((s.rng >> 33) % 21) - 10;
        s.vel += accel;
        s.pos += s.vel;
        ++s.tick;
    };

    constexpr u32 kTotal = 1800;
    std::vector<SimState> ref(kTotal + 1);
    SimState cur;
    ref[0] = cur;
    for (u32 t = 1; t <= kTotal; ++t) {
        step_sim(cur);
        ref[t] = cur;
    }

    // Interactive playback + seek engine using KeyframeStore (stride 150, cap 16).
    KeyframeStore<SimState> store(150, 16);
    SimState live;
    store.put(0, live);

    auto seek = [&](u32 target) {
        u32 steps_taken = 0;
        if (target == live.tick) return steps_taken;
        const auto* kf = store.at_or_before(target);
        if (target < live.tick || (kf && kf->frame > live.tick)) {
            CHECK(kf != nullptr);
            live = kf->state;
        }
        while (live.tick < target) {
            step_sim(live);
            ++steps_taken;
            if (store.should_capture(live.tick)) store.put(live.tick, live);
        }
        return steps_taken;
    };

    // First jump near the end populates keyframes; subsequent backward/forward seeks are bounded by stride.
    seek(1750);
    CHECK(live == ref[1750]);

    const u32 targets[] = {1749, 1200, 455, 0, 900, 899, 1800, 150, 151, 750, 300, 1620, 42, 0};
    for (u32 t : targets) {
        const u32 cost = seek(t);
        CHECK(live == ref[t]);
        if (t <= 1750) CHECK(cost < store.stride());
    }
}

TEST(replay_transport_controls_and_math) {
    ReplayTransport tr;
    CHECK(!tr.bar_visible());
    CHECK(!tr.paused());
    CHECK(!tr.dragging());
    CHECK(tr.speed() == 1.0 && tr.normal_speed());
    CHECK(tr.speed_label() == "1x");

    // Speed: 1x -> 2x -> 4x -> 1/4x -> 1/2x -> 1x; a change shows the timeline for a moment.
    tr.cycle_speed();
    CHECK(tr.speed() == 2.0 && tr.speed_label() == "2x" && tr.bar_visible() && !tr.normal_speed());
    tr.cycle_speed();
    CHECK(tr.speed() == 4.0 && tr.speed_label() == "4x");
    tr.cycle_speed();
    CHECK(tr.speed() == 0.25 && tr.speed_label() == "1/4x");
    tr.cycle_speed();
    CHECK(tr.speed() == 0.5 && tr.speed_label() == "1/2x");
    tr.cycle_speed();
    CHECK(tr.speed() == 1.0 && tr.speed_label() == "1x");
    tr.tick_ui(1.0);
    CHECK(tr.bar_visible());
    tr.tick_ui(1.0);
    CHECK(!tr.bar_visible()); // (plain playback: no timeline)

    // Paused: the timeline shows for as long as the pause.
    tr.toggle_pause();
    CHECK(tr.paused() && tr.bar_visible());
    tr.tick_ui(60.0);
    CHECK(tr.bar_visible());
    tr.toggle_pause();
    CHECK(!tr.paused() && !tr.bar_visible());

    // Dragging holds the replay and restores playing on release.
    tr.begin_drag();
    CHECK(tr.dragging() && tr.paused() && tr.bar_visible());
    tr.end_drag();
    CHECK(!tr.dragging() && !tr.paused());

    // Dragging while already paused stays paused after release.
    tr.toggle_pause();
    tr.begin_drag();
    CHECK(tr.dragging() && tr.paused());
    tr.end_drag();
    CHECK(!tr.dragging() && tr.paused());

    // Clamping, relative seek, fraction mapping, and time formatting.
    CHECK(ReplayTransport::clamp_target(-50, 1000) == 0);
    CHECK(ReplayTransport::clamp_target(1500, 1000) == 1000);
    CHECK(ReplayTransport::relative_target(100, -300, 1000) == 0);
    CHECK(ReplayTransport::relative_target(900, 300, 1000) == 1000);
    CHECK(ReplayTransport::relative_target(500, -1, 1000) == 499);
    CHECK(ReplayTransport::fraction_to_tick(-0.2f, 600) == 0);
    CHECK(ReplayTransport::fraction_to_tick(0.5f, 600) == 300);
    CHECK(ReplayTransport::fraction_to_tick(1.5f, 600) == 600);
    CHECK(ReplayTransport::format_time(0, 60.0) == "0:00.0");
    CHECK(ReplayTransport::format_time(4344, 60.0) == "1:12.4");
    CHECK(ReplayTransport::format_time(36300, 60.0) == "10:05.0");
}

TEST(replay_scrub_controls_repeat) {
    ReplayScrubControls c;
    ReplayScrubPad p;
    // Playing: a press of forward jumps 5 s; held, it repeats after the delay, then every kRepeatPlaying.
    p.fwd = p.fwd_pressed = true;
    CHECK(c.update(p, false, 0.016).seek == s64(ReplayTransport::kFwdJumpTicks));
    p.fwd_pressed = false;
    CHECK(c.update(p, false, 0.2).seek == 0);
    CHECK(c.update(p, false, 0.2).seek == s64(ReplayTransport::kFwdJumpTicks));
    CHECK(c.update(p, false, 0.1).seek == 0);
    CHECK(c.update(p, false, 0.2).seek == s64(ReplayTransport::kFwdJumpTicks));
    // Playing, back: a jump of 10 s.
    p = {};
    p.back = p.back_pressed = true;
    CHECK(c.update(p, false, 0.016).seek == -s64(ReplayTransport::kBackJumpTicks));
    // Paused: back steps a frame; L1 / R1's jumps (back 10 s, on 5 s) only while paused.
    p = {};
    p.back = p.back_pressed = true;
    CHECK(c.update(p, true, 0.016).seek == -1);
    p = {};
    p.jump_fwd = true;
    CHECK(c.update(p, true, 0.016).seek == s64(ReplayTransport::kFwdJumpTicks));
    CHECK(c.update(p, false, 0.016).seek == 0);
    p = {};
    p.jump_back = true;
    CHECK(c.update(p, true, 0.016).seek == -s64(ReplayTransport::kBackJumpTicks));
    CHECK(ReplayTransport::kBackJumpTicks == 600 && ReplayTransport::kFwdJumpTicks == 300);
    p = {};
    p.pause = p.speed = true;
    const ReplayScrubAction a = c.update(p, false, 0.016);
    CHECK(a.toggle_pause && a.cycle_speed && a.seek == 0);
}

TEST(replay_seek_spread_over_frames) {
    // A replay of a counter with keyframes every 100 steps; each step costs time, so a long seek takes several runs.
    struct Host {
        u32 at = 0, restores = 0, steps = 0;
        KeyframeStore<u32> keys{100, 64};
        u32 frame() const { return at; }
        u32 restore_for(u32 target) {
            const auto* k = keys.at_or_before(target);
            if (k && (target < at || k->frame > at)) at = k->state, ++restores;
            return at;
        }
        bool step() {
            ++at, ++steps;
            if (keys.should_capture(at)) keys.put(at, at);
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - t0 < std::chrono::microseconds(50)) {
            }
            return true;
        }
    } h;
    h.keys.put(0, 0);
    ReplaySeek seek;
    CHECK(seek.run(h) == ReplaySeek::Result::Idle);
    seek.request(2000);
    int runs = 0;
    ReplaySeek::Result r = ReplaySeek::Result::Working;
    while (r == ReplaySeek::Result::Working && runs < 10000) r = seek.run(h, 0.002), ++runs;
    CHECK(r == ReplaySeek::Result::Landed && h.at == 2000 && runs > 1 && !seek.active());
    // Backward: from the keyframe at or before it, at most a stride of steps.
    h.steps = 0;
    seek.request(1234);
    CHECK(seek.run(h, 1.0) == ReplaySeek::Result::Landed);
    CHECK(h.at == 1234 && h.steps == 34 && h.restores == 1);
    // A newer target replaces the one in flight: the replay goes on from where it is when that is closer.
    seek.request(1290);
    CHECK(seek.run(h, 0.0) == ReplaySeek::Result::Working); // (one step)
    CHECK(h.at == 1235 && seek.progress(h.at) > 0.0f && seek.progress(h.at) < 1.0f);
    seek.request(1260);
    CHECK(seek.run(h, 1.0) == ReplaySeek::Result::Landed && h.at == 1260 && h.restores == 1);
    CHECK(seek.progress(1260) == 1.0f);
}

TEST(replay_keyframe_seek_host) {
    // A game whose replay is a counter, its state the counter, every step kept in a log; keyframes every 100 steps.
    struct Game {
        u32 at = 0, restores = 0, restarts = 0, steps = 0;
        bool restore_works = true;
        KeyframeStore<u32>* keys = nullptr;
        u32 frame() const { return at; }
        bool step() {
            if (at >= 5000) return false;
            ++at, ++steps;
            return true;
        }
        void capture() { keys->put(at, at); }
        bool restore(const u32& s) {
            if (!restore_works) return false;
            at = s, ++restores;
            return true;
        }
        void restart() { at = 0, ++restarts; }
    } g;
    KeyframeStore<u32> keys(100, 64);
    g.keys = &keys;
    KeyframeSeekHost<u32, Game> host{g, keys};
    // No keyframe: going back starts the replay again; stepping keeps a keyframe wherever one is due.
    g.at = 250;
    ReplaySeek seek;
    seek.request(120);
    CHECK(seek.run(host, 1.0) == ReplaySeek::Result::Landed);
    CHECK(g.at == 120 && g.restarts == 1 && g.steps == 120 && keys.has_frame(100) && !keys.has_frame(0));
    keys.put(0, 0);
    seek.request(2050);
    CHECK(seek.run(host, 1.0) == ReplaySeek::Result::Landed && g.at == 2050 && keys.has_frame(2000));
    // Back a frame: from the keyframe at or before it, at most a stride of steps.
    g.steps = 0;
    seek.request(2049);
    CHECK(seek.run(host, 1.0) == ReplaySeek::Result::Landed && g.at == 2049 && g.restores == 1 && g.steps == 49);
    // Forward past a keyframe ahead: from it, not from where the replay is.
    g.steps = 0;
    seek.request(1990), seek.run(host, 1.0);
    g.steps = 0;
    seek.request(2010);
    CHECK(seek.run(host, 1.0) == ReplaySeek::Result::Landed && g.at == 2010 && g.steps == 10 && g.restores == 3);
    // A keyframe that cannot be put back: back from the start.
    g.restore_works = false;
    seek.request(300);
    CHECK(seek.run(host, 1.0) == ReplaySeek::Result::Landed && g.at == 300 && g.restarts == 2);
    // The replay's end: the seek fails where it stopped.
    g.restore_works = true;
    seek.request(6000);
    CHECK(seek.run(host, 1.0) == ReplaySeek::Result::Failed && g.at == 5000 && !seek.active());
}

namespace {
// A game whose replay is a counter with a state of 1000 bytes; the steps it ran and the most of them one seek took.
struct CountedReplay {
    KeyframeStore<u32> keys;
    u32 at = 0, last, steps = 0, most = 0, restores = 0;
    CountedReplay(u32 last_frame, u32 stride, size_t near_bytes) : keys(stride, 64, size_t(1) << 30, near_bytes), last(last_frame) {
        capture();
    }
    u32 frame() const { return at; }
    bool step() {
        if (at >= last) return false;
        ++at, ++steps;
        return true;
    }
    void capture() { keys.put(at, at, 1000); }
    bool restore(const u32& s) {
        at = s, ++restores;
        return true;
    }
    void restart() { at = 0; }
    void to(u32 target) {
        KeyframeSeekHost<u32, CountedReplay> host{*this, keys};
        const u32 before = steps;
        ReplaySeek seek;
        seek.request(target);
        CHECK(seek.run(host, 1e9) == ReplaySeek::Result::Landed && at == target);
        most = std::max(most, steps - before);
        // Every state is its own frame's, and the near states' memory is within its limit.
        const auto* s = keys.start_for(target);
        CHECK(s && s->state == s->frame && s->frame <= target);
        CHECK(keys.near_bytes() == keys.near_size() * 1000 && keys.near_bytes() <= keys.max_near_bytes());
    }
};
} // namespace

TEST(replay_near_states_step_back) {
    CountedReplay g(5000, 300, 100 * 1000);
    g.to(2999);
    CHECK(g.keys.near_size() > 0 && g.keys.near_size() < 60 && g.keys.size() == 10);
    // Back a frame at a time through a stride: never more than a few steps, about two a frame in all.
    g.steps = g.most = 0;
    for (u32 t = 2998; t > 2700; --t) g.to(t);
    CHECK(g.most <= 8 && g.steps < 298 * 3);
    // Onto the keyframe, then into the stride before it: once from its keyframe, then a few steps again.
    g.most = 0;
    g.to(2700);
    CHECK(g.most == 0);
    g.to(2699);
    CHECK(g.most == 299);
    g.steps = g.most = 0;
    for (u32 t = 2698; t > 2600; --t) g.to(t);
    CHECK(g.most <= 8);
    // On and back by turns, one step each.
    g.steps = g.most = 0;
    for (int i = 0; i < 20; ++i) g.to(2602), g.to(2601);
    CHECK(g.most == 1);
    // Jumps back 10 s and on 5 s, then steps back from there.
    g.to(2001), g.to(2301), g.most = 0;
    for (u32 t = 2300; t > 2290; --t) g.to(t);
    CHECK(g.most <= 8);
    // The replay's first and last frames.
    g.to(40);
    g.most = 0;
    for (u32 t = 40; t-- > 0;) g.to(t);
    CHECK(g.at == 0 && g.most <= 8);
    g.to(5000), g.most = 0;
    for (u32 t = 5000; t-- > 4950;) g.to(t);
    CHECK(g.most <= 8);
    // Playing on from where the seek landed keeps keyframes only.
    CHECK(!g.keys.should_capture(4951) && !g.keys.should_capture(4952));
    // A new replay forgets them.
    g.keys.reset(300, 64, size_t(1) << 30, 100 * 1000);
    CHECK(g.keys.near_size() == 0 && g.keys.near_bytes() == 0 && !g.keys.should_capture(4950));
}

TEST(replay_near_states_long_replay) {
    // Keyframes 4800 frames apart (a two-hour replay): the grid's spacing follows the room there is.
    for (const size_t room : {size_t(150), size_t(40), size_t(16), size_t(4)}) {
        CountedReplay g(9599, 4800, room * 1000);
        g.to(9599);
        g.most = g.steps = 0;
        for (u32 t = 9598; t > 8000; --t) g.to(t);
        CHECK(g.most <= 4800 / (room / 2) + 1);
    }
    // No room for a few of them, or none given: from the keyframe, as many steps as there are.
    for (const size_t room : {size_t(3), size_t(0)}) {
        CountedReplay g(1000, 300, room * 1000);
        g.to(1000);
        CHECK(g.keys.near_size() == 0);
        g.steps = 0;
        g.to(999);
        CHECK(g.steps == 99);
    }
}

TEST(replay_near_states_seek_in_flight) {
    // A target moved while the seek runs (the button held): one step a frame, the target another frame back each time.
    CountedReplay g(3000, 300, 100 * 1000);
    g.to(3000);
    KeyframeSeekHost<u32, CountedReplay> host{g, g.keys};
    ReplaySeek seek;
    u32 target = 2999;
    for (seek.request(target); target > 2950; seek.request(--target)) seek.run(host, 0.0);
    while (seek.run(host, 0.0) == ReplaySeek::Result::Working) {
    }
    CHECK(g.at == 2950);
    g.most = 0;
    for (u32 t = 2949; t > 2900; --t) g.to(t);
    CHECK(g.most <= 8);
}

TEST(replay_near_states_random_use) {
    // Random use of a replay whose state depends on every step before it, with states of changing sizes: it must always be the
    // state of the replay played through, as without near states, and the memory must keep to its limit.
    std::vector<u64> want(6001, 1);
    for (u32 t = 1; t < want.size(); ++t) want[t] = (want[t - 1] ^ t) * 0x100000001B3ull;
    struct Game {
        const std::vector<u64>& want;
        KeyframeStore<u64> keys;
        u32 at = 0;
        u64 state = 1;
        u32 frame() const { return at; }
        bool step() {
            if (at + 1 >= want.size()) return false;
            state = (state ^ ++at) * 0x100000001B3ull;
            return true;
        }
        void capture() { keys.put(at, state, 500 + at % 700); }
        bool restore(const u64& s) {
            state = s;
            at = u32(std::find(want.begin(), want.end(), s) - want.begin());
            return true;
        }
        void restart() { at = 0, state = 1; }
    };
    std::mt19937 rng(1);
    auto pick = [&](u32 n) { return u32(rng() % n); };
    for (const size_t near_bytes : {0, 900, 3000, 9000, 60000, 1000000}) {
        Game g{want, KeyframeStore<u64>{}};
        ReplaySeek seek;
        KeyframeSeekHost<u64, Game> host{g, g.keys};
        auto forget = [&] { g.keys.reset(1 + pick(400), 2 + pick(40), 20000 + pick(100000), near_bytes), g.restart(), g.capture(); };
        forget();
        for (int i = 0; i < 4000; ++i) {
            const u32 what = pick(100);
            s64 to = g.at;
            if (what < 50) to -= 1;
            else if (what < 65) to += 1;
            else if (what < 75) to += s64(pick(40)) - 20;
            else if (what < 80) to -= 600;
            else if (what < 85) to += 300;
            else if (what < 88) to = pick(6001);
            else if (what < 90) forget(), to = g.at;
            if (what >= 90) { // (played on, keeping what the screen keeps)
                seek.cancel();
                for (u32 k = pick(60); k-- > 0 && g.step();)
                    if (g.keys.should_capture(g.at)) g.capture();
            } else {
                seek.request(u32(std::clamp<s64>(to, 0, 6000)));
                // Some are replaced by the next while they run.
                const bool whole = pick(4) != 0;
                if (whole) while (seek.run(host, 0.0) == ReplaySeek::Result::Working) {}
                else for (u32 k = pick(6); k-- > 0;) seek.run(host, 0.0);
                if (whole && what < 88) CHECK(g.at == u32(std::clamp<s64>(to, 0, 6000)));
            }
            CHECK(g.state == want[g.at]);
            CHECK(g.keys.near_bytes() <= near_bytes);
        }
    }
}

TEST(replay_seek_progress_shown_after_a_moment) {
    ReplaySeek seek;
    const auto now = std::chrono::steady_clock::now();
    CHECK(!seek.show_progress(now) && seek.seconds(now) == 0.0);
    seek.request(100);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!seek.show_progress(t0));
    CHECK(seek.show_progress(t0 + std::chrono::milliseconds(400)));
    // A newer target keeps the clock (a drag across the line).
    seek.request(200);
    CHECK(seek.show_progress(t0 + std::chrono::milliseconds(400)));
    seek.cancel();
    CHECK(!seek.show_progress(t0 + std::chrono::milliseconds(400)));
}

namespace {
// The screen's per-step lap bookkeeping for the player's car, as the race screen keeps it (screen_race_drive.cpp tick()).
struct Laps {
    std::vector<double> times;
    bool was_started = false;
    u32 lap_ticks = 0;
    void step(RaceTrack& t, RaceField& f) {
        const bool done = t.lap_update(f.player().state().position, std::max(f.race_time(), 0.0));
        const bool started = t.lap_started();
        if (started && !was_started) lap_ticks = 0;
        was_started = started;
        if (started) ++lap_ticks;
        if (done) times.push_back(t.last_lap_time()), lap_ticks = 1;
    }
};
struct Look {
    u64 hash = 0;
    int camera_lap = 0;
    std::vector<double> times;
    double last = -1, best = -1;
    u32 lap_ticks = 0;
    bool operator==(const Look&) const = default;
};
Look look(const RaceField& f, const RaceTrack& t, const Laps& l) {
    return {ex::race_hash(*exact_race_of(f)), lap_counter(t.lap_started(), t.laps_completed()), l.times, t.last_lap_time(),
            t.best_lap_time(), l.lap_ticks};
}
} // namespace

TEST(replay_exact_seek_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");

    data::CarDatabase db;
    CHECK(db.load(disc->volume()));
    std::optional<Bytes> core = disc->volume().read_program();
    CHECK(core.has_value());
    if (!core) return;
    auto prog = std::make_shared<const ex::ProgramData>(ex::ProgramData::load(CoreImage::decode(*core)));

    const data::Event* ev = db.event("Gsunday_e_0001");
    CHECK(ev != nullptr);
    if (!ev) return;
    const Volume::Entry* ce = disc->volume().find("courses/US/" + ev->course);
    CHECK(ce != nullptr);
    if (!ce) return;
    std::optional<Bytes> cbytes = disc->volume().read(*ce);
    CHECK(cbytes.has_value());
    if (!cbytes) return;

    Vfs vfs(&disc->volume());
    FieldConfig cfg;
    cfg.event = ev->label;
    cfg.max_opponents = 3;
    ExactFieldOptions o;
    o.data = prog;
    o.course_file = std::make_shared<const Bytes>(*cbytes);
    o.course = ev->course;
    o.kind = ex::Conductor::SinglePlayer;
    o.config = 3; // (the computer drives the player's car: laps are done)
    o.laps = 2;
    o.player.car = {ev->entries.empty() ? std::string("r34_gtr_v_99") : ev->entries[0]};
    cfg.exact = o;

    // The race, recorded until the player's car has done its laps.
    std::unique_ptr<RaceTrack> live_track = make_track(vfs, *cbytes, ev->course);
    std::string err;
    std::unique_ptr<RaceField> live = RaceField::create(*live_track, db, cfg, &err);
    CHECK(live != nullptr);
    if (!live) return;
    for (int k = 0; k < 20000 && live->player_finish() < 0; ++k) live->player().step({}, 1.0 / live->tick_hz());
    CHECK(live->player_finish() >= 0);
    for (int k = 0; k < 120; ++k) live->player().step({}, 1.0 / live->tick_hz());

    // Its replay played through: what every step leaves.
    FieldConfig pcfg = cfg;
    pcfg.exact.playback = exact_recording(*live);
    auto make_play = [&](std::unique_ptr<RaceTrack>& t) {
        t = make_track(vfs, *cbytes, ev->course);
        std::unique_ptr<RaceField> f = RaceField::create(*t, db, pcfg, &err);
        if (f) t->set_lap_source(exact_lap_source(*f));
        return f;
    };
    std::unique_ptr<RaceTrack> ref_track;
    std::unique_ptr<RaceField> ref = make_play(ref_track);
    CHECK(ref != nullptr);
    if (!ref) return;
    const u32 total = exact_playback_frames(*ref);
    CHECK(total > 1000);
    Laps ref_laps;
    std::vector<Look> want(size_t(total) + 1);
    want[0] = look(*ref, *ref_track, ref_laps);
    for (u32 t = 1; t <= total; ++t) {
        ref->player().step({}, 1.0 / ref->tick_hz());
        ref_laps.step(*ref_track, *ref);
        want[t] = look(*ref, *ref_track, ref_laps);
    }
    CHECK(want[total].times.size() >= 2);
    CHECK(exact_playback_matches(*ref).value_or(false));

    // The replay again, scrubbed as the screen scrubs it: keyframes of the race, the lap timer and the lap list.
    std::unique_ptr<RaceTrack> track;
    std::unique_ptr<RaceField> play = make_play(track);
    CHECK(play != nullptr);
    if (!play) return;
    struct Key {
        std::shared_ptr<const ExactFieldSnapshot> field;
        std::shared_ptr<const RaceTrack::LapState> lap;
        Laps laps;
    };
    struct Game {
        RaceField& f;
        RaceTrack& t;
        Laps laps;
        KeyframeStore<Key> keys{240, 64, size_t(64) << 20, size_t(16) << 20};
        size_t bytes = 0;
        u32 steps = 0;
        u32 frame() const { return exact_playback_frame(f); }
        void capture() {
            Key k{exact_snapshot(f), t.lap_state(), laps};
            bytes = exact_snapshot_bytes(*k.field);
            keys.put(frame(), std::move(k), bytes);
        }
        bool restore(const Key& k) {
            if (!exact_restore(f, *k.field)) return false;
            t.set_lap_state(*k.lap);
            laps = k.laps;
            return true;
        }
        void restart() {}
        bool step() {
            const u32 before = frame();
            f.player().step({}, 1.0 / f.tick_hz());
            laps.step(t, f);
            ++steps;
            return frame() > before;
        }
    } h{*play, *track, {}};
    CHECK(exact_snapshot(*live) == nullptr); // (a live race keeps none)
    h.capture();
    CHECK(h.bytes > sizeof(ex::ExactRace));
    LOG_INFO("replay_exact_seek_disc: %u steps, a keyframe %.2f MiB", total, double(h.bytes) / 1048576.0);

    ReplaySeek seek;
    KeyframeSeekHost<Key, Game> host{h, h.keys};
    auto seek_to = [&](u32 target) {
        seek.request(target);
        ReplaySeek::Result r;
        do r = seek.run(host, 0.004);
        while (r == ReplaySeek::Result::Working);
        CHECK(r == ReplaySeek::Result::Landed);
        CHECK(h.frame() == target);
        const Look got = look(*play, *track, h.laps);
        CHECK(got == want[target]);
        if (!(got == want[target]))
            LOG_INFO("  at %u: hash %d camera lap %d/%d laps %zu/%zu", target, int(got.hash == want[target].hash), got.camera_lap,
                     want[target].camera_lap, got.times.size(), want[target].times.size());
    };
    // Forward across both laps' ends in one seek, back before the first, forward again, to the frames around a keyframe and
    // the ends.
    const u32 lap1_end = [&] {
        for (u32 t = 1; t <= total; ++t)
            if (want[t].times.size() == 1) return t;
        return total / 2;
    }();
    for (u32 t : {total - 10, lap1_end - 5, 3u, lap1_end + 1, lap1_end, total / 3, 240u, 239u, total, 0u, total / 2, total})
        seek_to(std::min(t, total));
    // A frame at a time: back from the end, back over the first lap's end and a keyframe, on and back by turns, back to the start.
    for (u32 k = 1; k <= 40; ++k) seek_to(total - k);
    seek_to(lap1_end + 20);
    h.steps = 0;
    for (u32 t = lap1_end + 20; t-- > lap1_end - 260;) seek_to(t);
    CHECK(h.steps < 280 * 3 + 2 * 240); // (from a keyframe each: about 120 a frame)
    for (u32 k = 0; k < 10; ++k) seek_to(lap1_end - 259), seek_to(lap1_end - 260);
    seek_to(30);
    for (u32 t = 30; t-- > 0;) seek_to(t);
    // Steps, jumps and long seeks at random.
    std::mt19937 rng(1);
    s64 at = total / 2;
    for (int k = 0; k < 300; ++k) {
        const u32 what = u32(rng() % 20);
        at += what < 11 ? -1 : what < 14 ? 1 : what < 17 ? s64(rng() % 60) - 30 : what < 18 ? -600 : what < 19 ? 300 : s64(rng() % total) - at;
        at = std::clamp<s64>(at, 0, total);
        seek_to(u32(at));
    }
    seek_to(total);
    CHECK(exact_playback_matches(*play).value_or(false));
}
