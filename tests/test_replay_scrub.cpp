// Replay keyframe snapshots and scrubbing (race/replay_scrub.h, exact_seek):
// keyframe capture/lookup/thinning, deterministic seek equivalence, transport state machine,
// and (with GT3R_DISC) bit-exact race_hash verification across backward and forward seeks.

#include "test_framework.h"

#include "disc/core_image.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "race/replay_scrub.h"
#include "sim/exact/race.h"
#include "sim/exact/race_record.h"
#include "vfs/vfs.h"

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
    CHECK(tr.speed() == 1.0);
    CHECK(tr.speed_label() == "1x");

    // Speed cycling: 1x -> 2x -> 4x -> 0.25x -> 0.5x -> 1x.
    tr.cycle_speed();
    CHECK(tr.speed() == 2.0 && tr.speed_label() == "2x" && tr.bar_visible());
    tr.cycle_speed();
    CHECK(tr.speed() == 4.0 && tr.speed_label() == "4x");
    tr.cycle_speed();
    CHECK(tr.speed() == 0.25 && tr.speed_label() == "0.25x");
    tr.cycle_speed();
    CHECK(tr.speed() == 0.5 && tr.speed_label() == "0.5x");
    tr.cycle_speed();
    CHECK(tr.speed() == 1.0 && tr.speed_label() == "1x");

    // Auto-hide timer fades the unpinned bar after kAutoHideSeconds.
    tr.tick_ui(1.0);
    CHECK(tr.bar_visible());
    tr.tick_ui(3.0);
    CHECK(!tr.bar_visible());

    // Pinning keeps bar visible regardless of timer; toggling again hides it.
    tr.toggle_bar();
    CHECK(tr.bar_pinned() && tr.bar_visible());
    tr.tick_ui(10.0);
    CHECK(tr.bar_visible());
    tr.toggle_bar();
    CHECK(!tr.bar_pinned() && !tr.bar_visible());

    // Dragging pauses while dragging and restores playing state on release.
    CHECK(!tr.paused());
    tr.begin_drag();
    CHECK(tr.dragging() && tr.paused() && tr.bar_visible());
    tr.end_drag();
    CHECK(!tr.dragging() && !tr.paused());

    // Dragging while already paused stays paused after release.
    tr.toggle_pause();
    CHECK(tr.paused());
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
    std::unique_ptr<RaceTrack> track = make_track(vfs, *cbytes, ev->course);

    FieldConfig cfg;
    cfg.event = ev->label;
    cfg.max_opponents = 2;
    ExactFieldOptions o;
    o.data = prog;
    o.course_file = std::make_shared<const Bytes>(*cbytes);
    o.course = ev->course;
    o.kind = ex::Conductor::SinglePlayer;
    o.laps = 1;
    o.player.car = {ev->entries.empty() ? std::string("r34_gtr_v_99") : ev->entries[0]};
    cfg.exact = o;

    std::string err;
    std::unique_ptr<RaceField> live = RaceField::create(*track, db, cfg, &err);
    CHECK(live != nullptr);
    if (!live) return;

    // Record 900 ticks (15 s) and collect reference race_hash at every tick.
    constexpr u32 kSteps = 900;
    std::vector<u64> ref_hash(kSteps + 1);
    ref_hash[0] = ex::race_hash(*exact_race_of(*live));
    sim::ControlInputs in;
    in.throttle = 1.0f;
    for (u32 k = 1; k <= kSteps; ++k) {
        in.steer = (k / 120) % 2 == 0 ? 0.1f : -0.1f;
        live->player().step(in, 1.0 / live->tick_hz());
        ref_hash[k] = ex::race_hash(*exact_race_of(*live));
    }

    // Build playback field from the recording with stride 180 (3 s).
    FieldConfig pcfg = cfg;
    pcfg.exact.playback = exact_recording(*live);
    std::unique_ptr<RaceField> play = RaceField::create(*track, db, pcfg, &err);
    CHECK(play != nullptr);
    if (!play) return;
    exact_configure_keyframes(*play, 180, 16);

    CHECK(exact_playback_frames(*play) == kSteps);
    CHECK(exact_playback_frame(*play) == 0);

    // Seek forward, backward, to keyframes, mid-intervals, tick 0, and end; hash must match bit-for-bit.
    const u32 targets[] = {750, 540, 321, 0, 180, 179, 899, 412, 900, 12, 900};
    for (u32 t : targets) {
        CHECK(exact_seek(*play, t));
        CHECK(exact_playback_frame(*play) == t);
        CHECK(ex::race_hash(*exact_race_of(*play)) == ref_hash[t]);
    }
    // Even after arbitrary backward/forward scrubbing, reaching the end still matches final_hash bit-for-bit.
    const std::optional<bool> matched = exact_playback_matches(*play);
    CHECK(matched.has_value() && *matched);
}
