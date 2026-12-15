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

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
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
    struct Host {
        RaceField& f;
        RaceTrack& t;
        Laps laps;
        KeyframeStore<Key> keys{240, 64};
        size_t bytes = 0;
        u32 frame() const { return exact_playback_frame(f); }
        void capture() {
            Key k{exact_snapshot(f), t.lap_state(), laps};
            bytes = exact_snapshot_bytes(*k.field);
            keys.put(frame(), std::move(k), bytes);
        }
        u32 restore_for(u32 target) {
            const auto* e = keys.at_or_before(target);
            if (e && (target < frame() || e->frame > frame())) {
                exact_restore(f, *e->state.field);
                t.set_lap_state(*e->state.lap);
                laps = e->state.laps;
            }
            return frame();
        }
        bool step() {
            const u32 before = frame();
            f.player().step({}, 1.0 / f.tick_hz());
            laps.step(t, f);
            if (keys.should_capture(frame())) capture();
            return frame() > before;
        }
    } h{*play, *track, {}};
    CHECK(exact_snapshot(*live) == nullptr); // (a live race keeps none)
    h.capture();
    CHECK(h.bytes > sizeof(ex::ExactRace));
    LOG_INFO("replay_exact_seek_disc: %u steps, a keyframe %.2f MiB", total, double(h.bytes) / 1048576.0);

    ReplaySeek seek;
    auto seek_to = [&](u32 target) {
        seek.request(target);
        ReplaySeek::Result r;
        do r = seek.run(h, 0.004);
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
    CHECK(exact_playback_matches(*play).value_or(false));
}
