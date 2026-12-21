// Which suspended races are kept and offered (race/suspend_saves.h): the player's own save beside the background one, the
// runs they belong to, and what goes when a run ends.

#include "test_framework.h"

#include "base/file.h"
#include "race/suspend_saves.h"
#include "sim/exact/race_inputs.h"
#include "sim/exact/suspend_container.h"

using namespace gt3r;
using race::suspend::SaveKind;
using race::suspend::SuspendSaves;
namespace xs = sim::exact::suspend;

namespace {

Bytes save_of(u64 run_id, u64 saved_at, u64 generation, bool launch = true) {
    xs::Identity id;
    id.created_unix_seconds = saved_at;
    id.tick_hz = 60;
    xs::Context c;
    c.checkpoint_tick = c.snapshot_tick = 1;
    c.race_clock = 60;
    c.steps_per_second = 60;
    c.conductor = u8(sim::exact::Conductor::SinglePlayer);
    c.course_label = "course";
    c.player_car_label = "car";
    c.car_count = 1;
    c.laps = -1;
    c.checkpoint_hash = 42;
    c.input_prefix_frame_count = 1;
    c.creation_reason = 1;
    c.generation = generation;
    xs::ResumeMetadata resume;
    resume.origin = 1;
    resume.run_id = run_id;
    std::vector<xs::WriteChunk> chunks = {
        {xs::tag("GTID"), 1, true, false, xs::encode_identity(id)},
        {xs::tag("GCTX"), 1, true, false, xs::encode_context(c)},
        {xs::tag("GRCP"), 1, true, true, Bytes(256)},
        {xs::tag("GSNP"), 1, true, true, Bytes(384)},
        {xs::tag("GRTX"), 1, true, false, xs::encode_resume_metadata(resume)},
    };
    if (launch) {
        xs::LaunchMetadata l;
        l.mode = "single_race";
        l.practice = 1;
        chunks.push_back({xs::tag("GLCH"), 1, true, false, xs::encode_launch_metadata(l)});
    }
    return xs::write_container(chunks);
}

bool save(const SuspendSaves& s, SaveKind kind, u64 run_id, u64 saved_at, bool launch = true) {
    const std::optional<u64> generation = s.store(kind).next_generation();
    return generation && s.store(kind).write(save_of(run_id, saved_at, *generation, launch));
}

u64 run_of(const race::suspend::SuspendedRun& r) { return r.probe.resume->run_id; }

} // namespace

TEST(suspend_saves_keep_a_background_save_apart) {
    const std::string dir = test::temp_dir("suspend_saves_apart").string();
    const SuspendSaves s(dir, "us110");
    CHECK(s.runs().empty() && !s.manual_holds_other(0));
    const std::string empty = s.stamp();
    CHECK(save(s, SaveKind::Manual, 11, 1000));
    CHECK(s.stamp() != empty);
    CHECK(save(s, SaveKind::Background, 22, 2000));
    const auto runs = s.runs();
    CHECK(runs.size() == 2);
    if (runs.size() != 2) return;
    CHECK(run_of(runs[0]) == 22 && runs[0].kind == SaveKind::Background); // the newest first
    CHECK(run_of(runs[1]) == 11 && runs[1].kind == SaveKind::Manual);
    CHECK(s.manual_holds_other(0) && s.manual_holds_other(22) && !s.manual_holds_other(11));
    // Another disc has saves of its own.
    CHECK(SuspendSaves(dir, "pal").runs().empty());
}

TEST(suspend_saves_offer_a_run_once_and_drop_it_when_it_ends) {
    const SuspendSaves s(test::temp_dir("suspend_saves_run").string(), "us110");
    CHECK(save(s, SaveKind::Manual, 11, 1000));
    CHECK(save(s, SaveKind::Background, 11, 2000)); // resumed, then put in the background later on
    auto runs = s.runs();
    CHECK(runs.size() == 1 && runs[0].kind == SaveKind::Background);
    CHECK(save(s, SaveKind::Manual, 11, 3000)); // suspended by hand again: the background save is behind
    s.remove_background_of(11);
    runs = s.runs();
    CHECK(runs.size() == 1 && runs[0].kind == SaveKind::Manual);

    CHECK(save(s, SaveKind::Background, 22, 4000));
    s.remove_background_of(11); // another run's stays
    CHECK(s.runs().size() == 2);
    CHECK(s.remove_run(11)); // it ended (its older backup goes as well)
    runs = s.runs();
    CHECK(runs.size() == 1 && run_of(runs[0]) == 22);
    CHECK(s.remove_run(22) && s.runs().empty());
}

TEST(suspend_saves_without_a_launch_are_not_offered) {
    const SuspendSaves s(test::temp_dir("suspend_saves_launch").string(), "");
    CHECK(save(s, SaveKind::Manual, 11, 1000, false));
    CHECK(s.runs().empty());
}

TEST(suspend_saves_new_run_ids) {
    const u64 a = race::suspend::new_run_id(), b = race::suspend::new_run_id();
    CHECK(a && b && a != b);
}
