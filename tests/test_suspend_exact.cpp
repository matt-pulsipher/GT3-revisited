// The exact suspend/resume proof: a checkpoint restores the same detached exact state as canonical input-prefix
// reconstruction, then continues bit-for-bit under identical post-checkpoint inputs. Disc-backed (GT3R_DISC).

#include "test_framework.h"
#include "exact_drive.h"

#include "base/file.h"
#include "base/gzip.h"
#include "base/zstd.h"
#include "disc/core_image.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "game/data/mod_cars.h"
#include "race/exact_demo.h"
#include "race/exact_setup.h"
#include "race/license.h"
#include "race/suspend_checkpoint.h"
#include "race/suspend_store.h"
#include "sim/exact/car_fields.h"
#include "sim/exact/race_record.h"
#include "sim/exact/suspend_container.h"

#include <chrono>
#include <cmath>
#include <cstdlib>

using namespace gt3r;
namespace ex = gt3r::sim::exact;

namespace {

data::CarDatabase* database() {
    static data::CarDatabase db;
    static bool tried = false, ok = false;
    if (!tried) {
        tried = true;
        if (Disc* d = test::any_region_disc()) ok = db.load(d->volume());
    }
    return ok ? &db : nullptr;
}

std::shared_ptr<const ex::ProgramData> program() {
    static std::shared_ptr<const ex::ProgramData> d;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (Disc* disc = test::any_region_disc())
            if (std::optional<Bytes> core = disc->volume().read_program())
                d = std::make_shared<const ex::ProgramData>(ex::ProgramData::load(CoreImage::decode(*core)));
    }
    return d;
}

std::optional<Bytes> course_file(const std::string& label) {
    Disc* d = test::any_region_disc();
    const Volume::Entry* e = d ? d->volume().find(test::course_dir(d) + label) : nullptr;
    if (!e) return std::nullopt;
    return d->volume().read(*e);
}

ex::PadFrame throttle_frame() {
    ex::PadFrame f;
    f.flags = 0x1F;
    f.kind = 2;
    f.throttle = 4096;
    return f;
}

ex::PadFrame neutral_frame() {
    ex::PadFrame f;
    f.flags = 0x1F;
    f.kind = 2;
    return f;
}

ex::PadFrame line_driver(const ex::Car& c, const ex::RaceCourse& course) {
    ex::PadFrame f;
    f.flags = 0x1F;
    f.kind = 2;
    ex::F dx, dy;
    const int line = c.ai.line ? c.ai.line : 6;
    ex::ai_target(c, course.ai, line, c.ai.next, ex::F(12.0f) + ex::F(0.6f) * c.speed, dx, dy);
    const ex::F angle = test::heading_angle(c, dx, dy);
    f.steer = s16(std::lround(std::clamp(angle.host() * 2.5f, -1.0f, 1.0f) * 4096.0f));
    if (c.speed * ex::F(3.6f) < ex::F(150.0f) - ex::F(280.0f) * ee::abs(angle)) f.throttle = 4096;
    else f.brake = 2048;
    return f;
}

sim::ControlInputs inputs_of(const ex::PadFrame& f) {
    sim::ControlInputs in;
    in.steer = -float(f.steer) / 4096.0f;
    in.throttle = float(f.throttle) / 4096.0f;
    in.brake = float(f.brake) / 4096.0f;
    in.controller_kind = 2;
    return in;
}

struct DirectFixture {
    ex::RaceSetup setup;
    std::shared_ptr<const ex::RaceCourse> course;
    std::string course_label;
    std::string car_label;
    Bytes course_bytes;
    std::shared_ptr<data::CarDatabase> owned_db;
};

const data::CarDatabase& fixture_db(const DirectFixture& fx) {
    return fx.owned_db ? *fx.owned_db : *database();
}

DirectFixture machine_test_fixture(data::CarDatabase* use_db = nullptr) {
    DirectFixture out;
    data::CarDatabase& db = use_db ? *use_db : *database();
    const data::Event* ev = db.event("M1000");
    CHECK(ev != nullptr);
    if (!ev) return out;
    auto file = course_file(ev->course);
    CHECK(file.has_value());
    if (!file) return out;
    out.course_bytes = *file;
    out.course_label = ev->course;
    out.car_label = ev->entries.empty() ? "r34_gtr_v_99" : ev->entries[0];
    out.course = ex::RaceCourse::load(*file, *program());
    ex::RaceSetup rs;
    rs.data = program().get();
    rs.db = &db;
    rs.course = out.course;
    rs.event = ev->bytes;
    rs.course_category = race::exact_course_category(db, ev->course);
    rs.kind = ex::Conductor::MachineTest;
    rs.laps = ev->laps;
    rs.start_type = race::demo_start_type(*ev, rs.kind);
    rs.countdown = ev->bytes[0x1F2];
    ex::StartEntry e;
    auto eq = race::exact_equipment(db, {out.car_label});
    CHECK(eq.has_value());
    if (!eq) return out;
    e.eq = *eq;
    ex::course_tires(db, e.eq, rs.course_category);
    e.human = 1;
    e.player = true;
    e.grid_slot = 0;
    e.best_lap = ex::kNoTime;
    rs.entries.push_back(e);
    rs.recorders = std::make_shared<const ex::SoloRecorders>(false, ex::later_store(program()->behaviour()));
    out.setup = rs;
    return out;
}

DirectFixture electric_machine_fixture() {
    auto db = std::make_shared<data::CarDatabase>();
    CHECK(db->load(test::any_region_disc()->volume()));
    static constexpr std::string_view kElectric = R"(
[car]
label = test_ev
name = Test EV
donor = legacy_gtb_96
year = 2026

[powertrain]
type = electric
power_kw = 300
torque_nm = 600
max_rpm = 16000

[drivetrain]
drive = AWD
front_torque_pct = 35
gears = 9.04

[tires]
front = 255/35R21
rear = 275/35R21
)";
    std::string err;
    auto def = data::parse_mod_car(kElectric, &err);
    CHECK(def.has_value());
    if (!def) return {};
    CHECK(data::add_mod_car(*db, *def, &err));
    db->rebuild();
    DirectFixture out = machine_test_fixture(db.get());
    out.owned_db = db;
    if (!out.course) return out;
    auto eq = race::exact_equipment(*db, {"test_ev"});
    CHECK(eq.has_value());
    if (!eq) return {};
    out.car_label = "test_ev";
    out.setup.entries[0].eq = *eq;
    ex::course_tires(*db, out.setup.entries[0].eq, out.setup.course_category);
    return out;
}

DirectFixture time_trial_fixture() {
    DirectFixture out;
    data::CarDatabase& db = *database();
    const data::Event* ev = db.event("AT020001");
    CHECK(ev != nullptr && !ev->entries.empty());
    if (!ev || ev->entries.empty()) return out;
    auto file = course_file(ev->course);
    CHECK(file.has_value());
    if (!file) return out;
    out.course_bytes = *file;
    out.course_label = ev->course;
    out.car_label = ev->entries[0];
    out.course = ex::RaceCourse::load(*file, *program());
    ex::RaceSetup rs;
    rs.data = program().get();
    rs.db = &db;
    rs.course = out.course;
    rs.event = ev->bytes;
    rs.course_category = race::exact_course_category(db, ev->course);
    rs.kind = ex::Conductor::TimeTrial;
    rs.laps = ev->laps;
    rs.start_type = race::demo_start_type(*ev, rs.kind);
    rs.countdown = ev->bytes[0x1F2];
    ex::StartEntry e;
    auto eq = race::exact_equipment(db, {out.car_label});
    CHECK(eq.has_value());
    if (!eq) return out;
    e.eq = *eq;
    ex::course_tires(db, e.eq, rs.course_category);
    e.human = 1;
    e.player = true;
    e.grid_slot = 0;
    e.best_lap = ex::kNoTime;
    rs.entries.push_back(e);
    rs.recorders = std::make_shared<const ex::SoloRecorders>(false, ex::later_store(program()->behaviour()));
    out.setup = rs;
    return out;
}

DirectFixture single_race_fixture() {
    DirectFixture out;
    data::CarDatabase& db = *database();
    const data::Event* ev = db.event("Gsunday_e_0001");
    CHECK(ev != nullptr && !ev->entries.empty());
    if (!ev || ev->entries.empty()) return out;
    auto file = course_file(ev->course);
    CHECK(file.has_value());
    if (!file) return out;
    out.course_bytes = *file;
    out.course_label = ev->course;
    out.car_label = ev->entries[0];
    out.course = ex::RaceCourse::load(*file, *program());
    ex::RaceSetup rs;
    rs.data = program().get();
    rs.db = &db;
    rs.course = out.course;
    rs.event = ev->bytes;
    rs.course_category = race::exact_course_category(db, ev->course);
    rs.kind = ex::Conductor::SinglePlayer;
    rs.laps = ev->laps;
    rs.start_type = ev->bytes[0x1F3];
    rs.countdown = ev->bytes[0x1F2];
    std::vector<std::string> opponents;
    for (size_t k = 1; k < ev->entries.size() && opponents.size() < 5; ++k)
        if (!ev->entries[k].empty() && ev->entries[k] != "-") opponents.push_back(ev->entries[k]);
    ex::StartEntry player;
    auto eq = race::exact_equipment(db, {out.car_label});
    CHECK(eq.has_value());
    if (!eq) return out;
    player.eq = *eq;
    ex::course_tires(db, player.eq, rs.course_category);
    player.human = 1;
    player.player = true;
    player.grid_slot = int(opponents.size());
    player.best_lap = ex::kNoTime;
    rs.entries.push_back(player);
    for (size_t k = 0; k < opponents.size(); ++k) {
        ex::StartEntry e;
        auto oeq = race::exact_equipment(db, {opponents[k]});
        CHECK(oeq.has_value());
        if (!oeq) return out;
        e.eq = *oeq;
        ex::course_tires(db, e.eq, rs.course_category);
        e.grid_slot = int(k);
        e.best_lap = ex::kNoTime;
        rs.entries.push_back(e);
    }
    out.setup = rs;
    return out;
}

DirectFixture license_fixture() {
    DirectFixture out;
    data::CarDatabase& db = *database();
    const data::Event* ev = db.event("L0A0001");
    CHECK(ev != nullptr && !ev->entries.empty());
    if (!ev || ev->entries.empty()) return out;
    auto file = course_file(ev->course);
    CHECK(file.has_value());
    if (!file) return out;
    out.course_bytes = *file;
    out.course_label = ev->course;
    out.car_label = ev->entries[0];
    out.course = ex::RaceCourse::load(*file, *program());
    ex::RaceSetup rs;
    rs.data = program().get();
    rs.db = &db;
    rs.course = out.course;
    rs.event = ev->bytes;
    rs.course_category = race::exact_course_category(db, ev->course);
    rs.kind = ex::Conductor::License;
    rs.laps = ev->laps;
    rs.start_type = race::demo_start_type(*ev, rs.kind);
    rs.countdown = ev->bytes[0x1F2];
    const race::LicenseTimes lt = race::license_times(*ev);
    for (size_t k = 0; k < 3; ++k) rs.licence_times[k] = u32(std::max(0, lt.ms[k]));
    ex::StartEntry e;
    auto eq = race::exact_equipment(db, {out.car_label});
    CHECK(eq.has_value());
    if (!eq) return out;
    e.eq = *eq;
    ex::course_tires(db, e.eq, rs.course_category);
    e.human = 1;
    e.player = true;
    e.grid_slot = 0;
    e.best_lap = ex::kNoTime;
    rs.entries.push_back(e);
    rs.recorders = std::make_shared<const ex::SoloRecorders>(false, ex::later_store(program()->behaviour()));
    out.setup = rs;
    return out;
}

DirectFixture free_practice_fixture() {
    DirectFixture out = single_race_fixture();
    if (!out.course) return out;
    const data::Event* ev = database()->event("Gsunday_e_0001");
    out.setup.kind = ex::Conductor::FreePractice;
    out.setup.laps = 0;
    if (ev) out.setup.start_type = race::demo_start_type(*ev, out.setup.kind);
    return out;
}

DirectFixture battle_contact_fixture() {
    DirectFixture out = single_race_fixture();
    if (!out.course) return out;
    ex::RaceSetup rs = out.setup;
    rs.kind = ex::Conductor::Battle2P;
    rs.entries.clear();
    rs.laps = -1;
    rs.battle_laps = 2;
    rs.handicap = -20;
    rs.start_type = -1;
    rs.countdown = 0;
    auto eq = race::exact_equipment(*database(), {out.car_label});
    CHECK(eq.has_value());
    if (!eq) return {};
    for (int k = 0; k < 2; ++k) {
        ex::StartEntry e;
        e.eq = *eq;
        ex::course_tires(*database(), e.eq, rs.course_category);
        e.human = 1;
        e.player = true;
        e.grid_slot = k;
        e.best_lap = ex::kNoTime;
        rs.entries.push_back(e);
    }
    out.setup = rs;
    return out;
}

DirectFixture free_run_fixture(const ex::SoloRecorders* visit = nullptr) {
    DirectFixture out;
    data::CarDatabase& db = *database();
    const data::Event* ev = db.event("AT040001"); // Deep Forest free run: solo recorders, ghost playback and nested steps.
    CHECK(ev != nullptr && !ev->entries.empty());
    if (!ev || ev->entries.empty()) return out;
    auto file = course_file(ev->course);
    CHECK(file.has_value());
    if (!file) return out;
    out.course_bytes = *file;
    out.course_label = ev->course;
    out.car_label = "r34_gtr_v_99";
    out.course = ex::RaceCourse::load(*file, *program());
    ex::RaceSetup rs;
    rs.data = program().get();
    rs.db = &db;
    rs.course = out.course;
    rs.event = ev->bytes;
    rs.course_category = race::exact_course_category(db, ev->course);
    rs.kind = ex::Conductor::FreeRun;
    rs.laps = -1;
    rs.start_type = race::demo_start_type(*ev, rs.kind);
    rs.countdown = ev->bytes[0x1F2];
    auto eq = race::exact_equipment(db, {out.car_label});
    CHECK(eq.has_value());
    if (!eq) return out;
    for (int k = 0; k < 2; ++k) {
        ex::StartEntry e;
        e.eq = *eq;
        ex::course_tires(db, e.eq, rs.course_category);
        e.human = 1;
        e.player = k == 0;
        e.grid_slot = k;
        e.best_lap = ex::kNoTime;
        rs.entries.push_back(e);
    }
    ex::SoloRecorders rec = visit ? *visit : ex::SoloRecorders(true, ex::later_store(program()->behaviour()));
    rec.ghost_option = true;
    rec.start();
    rs.recorders = std::make_shared<const ex::SoloRecorders>(rec);
    rs.ghost_car = 1;
    out.setup = rs;
    return out;
}

race::suspend::Environment environment(const DirectFixture& fx, const ex::RaceRecord& rec) {
    race::suspend::Environment env;
    env.program = program();
    env.db = &fixture_db(fx);
    env.course = fx.course;
    env.identity.app_version = "suspend-test";
    env.identity.platform = "test";
    env.identity.tick_hz = u32(ex::steps_per_second(program()->behaviour()));
    env.identity.disc_key = "test-disc";
    for (size_t k = 0; k < env.identity.disc_digest.size(); ++k) env.identity.disc_digest[k] = u8(0x40 + k);
    env.identity.disc_serial = "TEST-000.00";
    env.identity.disc_version = "1";
    env.identity.video_mode = 1;
    env.identity.region_key = "test";
    env.identity.program_fingerprint = program()->fingerprint();
    env.identity.data_fingerprint = rec.data;
    env.identity.program_ordinal = u8(program()->behaviour().rules);
    env.identity.mod_manifest_kind = "structural-v1";
    return env;
}

struct CheckpointRun {
    DirectFixture fx;
    ex::RaceRecord record;
    Bytes checkpoint;
    u64 hash = 0;
    u32 tick = 0;
    size_t snapshot_bytes = 0;
    double encode_ms = 0;
};

CheckpointRun run_machine_test_checkpoint(u32 ticks) {
    CheckpointRun out;
    out.fx = machine_test_fixture();
    if (!out.fx.course) return out;
    ex::ExactRace race(out.fx.setup);
    out.record = ex::RaceRecord::of(out.fx.setup, out.fx.course_label);
    out.record.data = race::exact_data_fingerprint(fixture_db(out.fx), out.fx.setup.entries, out.fx.course_bytes, out.fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    out.record.add_change(start);
    for (u32 t = 0; t < ticks; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = throttle_frame();
        out.record.add_frame(frames);
        race.step(frames);
    }
    out.hash = ex::race_hash(race);
    out.record.final_hash = out.hash;
    out.tick = out.record.frames;

    race::suspend::WriteMetadata meta;
    meta.identity = environment(out.fx, out.record).identity;
    meta.player_car_label = out.fx.car_label;
    meta.player_entry_index = 0;
    meta.event_label = "M1000";
    meta.course_content_fingerprint = out.fx.course->file_hash;
    meta.creation_reason = 3;
    meta.resume.display_title = "M1000 suspend test";
    meta.resume.course_display_label = out.fx.course_label;
    meta.resume.player_car_display_label = out.fx.car_label;
    meta.resume.race_elapsed_ms = race.flow().clock / 3;
    const auto t0 = std::chrono::steady_clock::now();
    out.checkpoint = race::suspend::write_checkpoint(race, out.record, meta);
    const auto t1 = std::chrono::steady_clock::now();
    out.encode_ms = std::chrono::duration<double,std::milli>(t1 - t0).count();
    out.snapshot_bytes = ex::encode_exact_snapshot(ex::capture_exact_snapshot(race), out.tick, out.hash).size();
    return out;
}

bool same_encoded_state(const ex::ExactRace& a, const ex::ExactRace& b, u64 tick) {
    const Bytes ea = ex::encode_exact_snapshot(ex::capture_exact_snapshot(a), tick, ex::race_hash(a));
    const Bytes eb = ex::encode_exact_snapshot(ex::capture_exact_snapshot(b), tick, ex::race_hash(b));
    return ea == eb;
}

bool wall_contact_held(const ex::ExactRace& race) {
    for (const auto& b : race.bodies())
        for (const auto& q : b.p)
            if ((q.flags & 1) != 0) return true;
    return false;
}

bool car_contact_held(const ex::ExactRace& race) {
    for (const auto& b : race.bodies())
        for (const auto& q : b.p)
            if ((q.flags & 2) != 0) return true;
    return false;
}

bool prove_checkpoint_forward(const DirectFixture& fx, const ex::RaceRecord& prefix_record, const Bytes& checkpoint,
                              u64 checkpoint_hash, u32 checkpoint_tick,
                              const std::vector<std::vector<ex::PadFrame>>& future, const std::vector<u64>& future_hashes,
                              const ex::ExactRace* live, const char* label) {
    bool ok = true;
    race::suspend::Environment env = environment(fx, prefix_record);
    std::unique_ptr<ex::ExactRace> restored;
    try {
        race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
        restored = std::move(box.race);
    } catch (const std::exception& e) {
        std::printf("  %s restore failed: %s\n", label, e.what());
        ok = false;
    }
    CHECK(restored != nullptr);
    if (!restored) return false;
    if (ex::race_hash(*restored) != checkpoint_hash) ok = false;
    if (race::suspend::prefix_reconstruction_hash(prefix_record, env) != checkpoint_hash) ok = false;

    std::shared_ptr<const ex::ProgramData> resolved = race::record_program_data(env.program, prefix_record.program);
    CHECK(resolved != nullptr);
    if (!resolved) return false;
    ex::ExactRace prefix(prefix_record.setup(*resolved, *env.db, env.course));
    ex::RacePlayback playback(&prefix_record);
    while (!playback.done()) playback.step(prefix);
    if (ex::race_hash(prefix) != checkpoint_hash) ok = false;
    if (!same_encoded_state(prefix, *restored, checkpoint_tick)) ok = false;

    int first = -1;
    for (size_t k = 0; k < future.size(); ++k) {
        std::vector<ex::PadFrame> frames = future[k];
        frames.resize(size_t(prefix.size()), ex::PadFrame{});
        prefix.step(frames);
        restored->step(frames);
        if (ex::race_hash(prefix) != future_hashes[k] || ex::race_hash(*restored) != future_hashes[k]) {
            ok = false;
            first = int(k);
            break;
        }
    }
    if (first >= 0) std::printf("  %s first forward difference at suffix step %d\n", label, first);
    if (!same_encoded_state(prefix, *restored, checkpoint_tick + u32(future.size()))) ok = false;
    if (live && !same_encoded_state(*live, *restored, checkpoint_tick + u32(future.size()))) ok = false;
    CHECK(ok);
    return ok;
}

double milliseconds_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

struct MeasurementCase {
    std::string label;
    DirectFixture fx;
    ex::RaceRecord record;
    Bytes checkpoint;
};

race::suspend::WriteMetadata measurement_meta(const MeasurementCase& c) {
    race::suspend::WriteMetadata meta;
    meta.identity = environment(c.fx, c.record).identity;
    meta.player_car_label = c.fx.car_label;
    meta.player_entry_index = 0;
    meta.event_label = c.label;
    meta.course_content_fingerprint = c.fx.course->file_hash;
    meta.creation_reason = 3;
    return meta;
}

MeasurementCase single_measurement_case() {
    MeasurementCase out;
    out.label = "six-car-single";
    out.fx = single_race_fixture();
    if (!out.fx.course) return out;
    ex::ExactRace race(out.fx.setup);
    out.record = ex::RaceRecord::of(out.fx.setup, out.fx.course_label);
    out.record.data = race::exact_data_fingerprint(fixture_db(out.fx), out.fx.setup.entries, out.fx.course_bytes, out.fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    out.record.add_change(start);
    for (u32 t = 0; t < 660; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = t < 600 ? line_driver(race.cars()[0], race.course()) : throttle_frame();
        out.record.add_frame(frames);
        race.step(frames);
    }
    out.record.final_hash = ex::race_hash(race);
    out.checkpoint = race::suspend::write_checkpoint(race, out.record, measurement_meta(out));
    return out;
}

MeasurementCase free_measurement_case() {
    MeasurementCase out;
    out.label = "free-run-recorders";
    out.fx = free_run_fixture();
    if (!out.fx.course) return out;
    ex::ExactRace race(out.fx.setup);
    out.record = ex::RaceRecord::of(out.fx.setup, out.fx.course_label);
    out.record.data = race::exact_data_fingerprint(fixture_db(out.fx), out.fx.setup.entries, out.fx.course_bytes, out.fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    out.record.add_change(start);
    race.set_nested_pads([&](std::span<ex::PadFrame> pads) { out.record.add_nested(pads); });
    for (u32 t = 0; t < 360; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = line_driver(race.cars()[0], race.course());
        out.record.add_frame(frames);
        race.step(frames);
    }
    out.record.final_hash = ex::race_hash(race);
    out.checkpoint = race::suspend::write_checkpoint(race, out.record, measurement_meta(out));
    return out;
}

struct CheckpointMeasurement {
    size_t compressed = 0, snapshot = 0;
    double encode = 0, restore = 0, snapshot_parse = 0, file_write = 0, file_read = 0;
    double prefix = 0, suffix60 = 0, suffix300 = 0, suffix600 = 0;
};

CheckpointMeasurement measure_checkpoint(const MeasurementCase& c) {
    CheckpointMeasurement m;
    m.compressed = c.checkpoint.size();
    race::suspend::Environment env = environment(c.fx, c.record);
    race::suspend::RestoredCheckpoint first = race::suspend::restore_checkpoint(c.checkpoint, env);
    m.snapshot = ex::encode_exact_snapshot(ex::capture_exact_snapshot(*first.race), c.record.frames, c.record.final_hash).size();
    const race::suspend::WriteMetadata meta = measurement_meta(c);

    m.encode = std::numeric_limits<double>::max();
    for (unsigned k = 0; k < 5; ++k) {
        const auto t0 = std::chrono::steady_clock::now();
        const Bytes again = race::suspend::write_checkpoint(*first.race, c.record, meta);
        m.encode = std::min(m.encode, milliseconds_since(t0));
        CHECK(!again.empty());
    }
    m.restore = std::numeric_limits<double>::max();
    for (unsigned k = 0; k < 3; ++k) {
        const auto t0 = std::chrono::steady_clock::now();
        race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(c.checkpoint, env);
        m.restore = std::min(m.restore, milliseconds_since(t0));
        CHECK(box.race != nullptr);
    }
    const ex::suspend::Container box = ex::suspend::parse_container(c.checkpoint);
    const Bytes gsnp = box.require(ex::suspend::tag("GSNP")).payload;
    m.snapshot_parse = std::numeric_limits<double>::max();
    for (unsigned k = 0; k < 10; ++k) {
        const auto t0 = std::chrono::steady_clock::now();
        const ex::ExactSnapshotPackage snap = ex::parse_exact_snapshot(gsnp);
        m.snapshot_parse = std::min(m.snapshot_parse, milliseconds_since(t0));
        CHECK(snap.car_count == c.record.entries.size());
    }
    const std::string path = test::temp_path("suspend-measure.chk").string();
    const auto w0 = std::chrono::steady_clock::now();
    CHECK(write_host_file(path, c.checkpoint));
    m.file_write = milliseconds_since(w0);
    const auto r0 = std::chrono::steady_clock::now();
    const std::optional<Bytes> read = read_host_file(path);
    m.file_read = milliseconds_since(r0);
    CHECK(read && *read == c.checkpoint);
    (void)host_remove(path);

    std::shared_ptr<const ex::ProgramData> resolved = race::record_program_data(env.program, c.record.program);
    CHECK(resolved != nullptr);
    if (!resolved) return m;
    const auto p0 = std::chrono::steady_clock::now();
    ex::ExactRace prefix(c.record.setup(*resolved, *env.db, env.course));
    ex::RacePlayback playback(&c.record);
    while (!playback.done()) playback.step(prefix);
    m.prefix = milliseconds_since(p0);
    CHECK(ex::race_hash(prefix) == c.record.final_hash);
    std::vector<ex::PadFrame> frames(size_t(prefix.size()), ex::PadFrame{});
    if (!frames.empty()) frames[0] = throttle_frame();
    auto suffix = [&](u32 steps) {
        const auto t0 = std::chrono::steady_clock::now();
        for (u32 k = 0; k < steps; ++k) prefix.step(frames);
        return milliseconds_since(t0);
    };
    m.suffix60 = suffix(60);
    m.suffix300 = m.suffix60 + suffix(240);
    m.suffix600 = m.suffix300 + suffix(300);
    return m;
}

Bytes synthetic_record_bytes(const DirectFixture& fx, u32 frames) {
    ex::RaceRecord r = ex::RaceRecord::of(fx.setup, fx.course_label);
    r.add_change({0, ex::RaceChange::StartCountdown});
    std::vector<ex::PadFrame> pads(fx.setup.entries.size());
    for (u32 t = 0; t < frames; ++t) {
        for (size_t i = 0; i < pads.size(); ++i) {
            pads[i] = ex::PadFrame{};
            if (i != 0) continue; // ordinary exact-race records carry external input for the player's car
            const u32 phase = (t + u32(37 * i)) % 240;
            u32 noise = t + 0x9E3779B9u * u32(i + 1);
            noise ^= noise << 13, noise ^= noise >> 17, noise ^= noise << 5;
            const int jitter = int(noise % 65) - 32;
            pads[i] = neutral_frame();
            pads[i].steer = s16(std::clamp((int(phase) - 120) * 21 + jitter, -4096, 4095));
            const int throttle = 2400 + (phase < 120 ? int(phase) * 10 : (240 - int(phase)) * 10) + jitter / 2;
            pads[i].throttle = u16(std::clamp(throttle, 0, 4095));
            if ((t + u32(11 * i)) % 600 > 540) pads[i].brake = u16(1600 + (noise >> 8) % 700), pads[i].throttle = 0;
        }
        r.add_frame(pads);
    }
    return r.serialize();
}

bool restore_throws(const Bytes& file, const race::suspend::Environment& env) {
    try {
        (void)race::suspend::restore_checkpoint(file, env);
    } catch (const FormatError&) {
        return true;
    }
    return false;
}

Bytes rebuild_checkpoint(const Bytes& file, const std::function<void(ex::suspend::WriteChunk&)>& mutate,
                         const std::vector<ex::suspend::WriteChunk>& append = {}) {
    const ex::suspend::Container box = ex::suspend::parse_container(file);
    std::vector<ex::suspend::WriteChunk> chunks;
    for (const ex::suspend::ReadChunk& r : box.chunks) {
        ex::suspend::WriteChunk w{r.type, r.version, r.mandatory, r.compressed, r.payload};
        mutate(w);
        chunks.push_back(std::move(w));
    }
    chunks.insert(chunks.end(), append.begin(), append.end());
    return ex::suspend::write_container(chunks);
}

Bytes replace_chunk(const Bytes& file, ex::suspend::ChunkTag type, const Bytes& payload) {
    return rebuild_checkpoint(file, [&](ex::suspend::WriteChunk& w) {
        if (w.type == type) w.decoded = payload;
    });
}

Bytes context_mutated(const Bytes& file, const std::function<void(ex::suspend::Context&)>& mutate) {
    const ex::suspend::Container box = ex::suspend::parse_container(file);
    ex::suspend::Context ctx = ex::suspend::parse_context(box.require(ex::suspend::tag("GCTX")).payload);
    mutate(ctx);
    return replace_chunk(file, ex::suspend::tag("GCTX"), ex::suspend::encode_context(ctx));
}

Bytes snapshot_mutated(const Bytes& file, const std::function<void(ex::ExactSnapshotPackage&)>& mutate) {
    const ex::suspend::Container box = ex::suspend::parse_container(file);
    ex::ExactSnapshotPackage snap = ex::parse_exact_snapshot(box.require(ex::suspend::tag("GSNP")).payload);
    mutate(snap);
    return replace_chunk(file, ex::suspend::tag("GSNP"),
                         ex::encode_exact_snapshot(snap.state, snap.checkpoint_tick, snap.race_hash));
}


struct LiveMachineCheckpoint {
    test::StraightRun live;
    DirectFixture fx;
    std::shared_ptr<const ex::RaceRecord> prefix;
    Bytes checkpoint;
    race::suspend::Environment env;
    race::suspend::WriteMetadata meta;
    sim::ControlInputs input;
};

LiveMachineCheckpoint live_machine_checkpoint(u32 ticks, bool canonical_hit = false) {
    LiveMachineCheckpoint out;
    out.live = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    out.fx = machine_test_fixture();
    if (!out.live.field || !out.fx.course) return out;
    out.input.controller_kind = 2;
    out.input.throttle = 1.0f;
    out.input.automatic = true;
    for (u32 k = 0; k < ticks; ++k) out.live.step(out.input);
    if (canonical_hit) CHECK(race::exact_report_hit(*out.live.field, 0, 2));
    out.prefix = race::exact_recording(*out.live.field);
    if (!out.prefix) return out;
    out.meta.identity = environment(out.fx, *out.prefix).identity;
    out.meta.player_car_label = "r34_gtr_v_99";
    out.meta.player_entry_index = 0;
    out.meta.event_label = "M1000";
    out.meta.course_content_fingerprint = out.fx.course->file_hash;
    out.meta.creation_reason = 3;
    out.checkpoint = race::suspend::write_checkpoint(*race::exact_race_of(*out.live.field), *out.prefix, out.meta);
    out.env = environment(out.fx, *out.prefix);
    return out;
}

void check_failed_install_atomic(test::StraightRun& target, test::StraightRun& control, ex::ExactRace race_copy,
                                 const ex::RaceRecord& rec, u32 player_index, const char* label) {
    const ex::ExactRace* before = race::exact_race_of(*target.field);
    const u64 hash_before = ex::race_hash(*before);
    const Bytes record_before = race::exact_recording(*target.field)->serialize();
    std::string err;
    CHECK(!race::exact_install_suspended_race(*target.field, std::make_unique<ex::ExactRace>(race_copy), rec, player_index, &err));
    if (err.empty()) std::printf("  %s: refused without an error message\n", label);
    CHECK(race::exact_race_of(*target.field) == before);
    CHECK(ex::race_hash(*race::exact_race_of(*target.field)) == hash_before);
    CHECK(race::exact_recording(*target.field)->serialize() == record_before);
    sim::ControlInputs in;
    in.controller_kind = 2;
    in.throttle = 1.0f;
    in.automatic = true;
    target.step(in);
    control.step(in);
    CHECK(ex::race_hash(*race::exact_race_of(*target.field)) == ex::race_hash(*race::exact_race_of(*control.field)));
}

} // namespace

TEST(suspend_exact_machine_test_restore_and_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    constexpr u32 kTicks = 600;
    CheckpointRun run = run_machine_test_checkpoint(kTicks);
    CHECK(!run.checkpoint.empty());
    if (run.checkpoint.empty()) return;
    race::suspend::Environment env = environment(run.fx, run.record);

    const auto t0 = std::chrono::steady_clock::now();
    race::suspend::RestoredCheckpoint restored = race::suspend::restore_checkpoint(run.checkpoint, env);
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(restored.race != nullptr);
    if (!restored.race) return;
    CHECK(ex::race_hash(*restored.race) == run.hash);
    CHECK(restored.context.checkpoint_tick == kTicks);
    CHECK(restored.snapshot.state.recorders.has_value());

    const u64 prefix_hash = race::suspend::prefix_reconstruction_hash(run.record, env);
    CHECK(prefix_hash == run.hash);

    // Stronger than race_hash: deterministic encoded persistent state matches canonical prefix reconstruction at once.
    std::shared_ptr<const ex::ProgramData> resolved = race::record_program_data(env.program, run.record.program);
    CHECK(resolved != nullptr);
    if (!resolved) return;
    ex::RaceSetup replay_setup = run.record.setup(*resolved, *env.db, env.course);
    ex::ExactRace prefix(replay_setup);
    ex::RacePlayback playback(&run.record);
    while (!playback.done()) playback.step(prefix);
    CHECK(ex::race_hash(prefix) == run.hash);
    CHECK(same_encoded_state(prefix, *restored.race, kTicks));

    // Continue both independently constructed races on the same post-checkpoint inputs. The byte-encoded snapshots must
    // agree too, because race_hash deliberately does not cover every logger/recorder/matrix/collision field.
    bool forward_ok = true;
    int first_difference = -1;
    for (u32 k = 0; k < 180; ++k) {
        std::vector<ex::PadFrame> frames(size_t(prefix.size()), ex::PadFrame{});
        frames[0] = throttle_frame();
        prefix.step(frames);
        restored.race->step(frames);
        if (ex::race_hash(prefix) != ex::race_hash(*restored.race)) {
            forward_ok = false;
            first_difference = int(k);
            break;
        }
    }
    CHECK(forward_ok);
    if (!forward_ok) std::printf("  first forward difference at suffix step %d\n", first_difference);
    CHECK(same_encoded_state(prefix, *restored.race, kTicks + 180));

    const auto t2 = std::chrono::steady_clock::now();
    std::printf("  suspend measure: checkpoint %zu bytes (snapshot schema %zu), encode %.3f ms, validate+restore %.3f ms, 180-step verification %.3f ms\n",
                run.checkpoint.size(), run.snapshot_bytes, run.encode_ms,
                std::chrono::duration<double,std::milli>(t1 - t0).count(),
                std::chrono::duration<double,std::milli>(t2 - t1).count());
}

TEST(suspend_exact_paint_chunk_optional_and_strict) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    CheckpointRun run = run_machine_test_checkpoint(90);
    CHECK(!run.checkpoint.empty());
    if (run.checkpoint.empty()) return;
    race::suspend::Environment env = environment(run.fx, run.record);

    // A checkpoint without GPNT remains valid and simply has no paint metadata.
    race::suspend::RestoredCheckpoint old = race::suspend::restore_checkpoint(run.checkpoint, env);
    CHECK(old.race != nullptr && !old.paint);
    CHECK(race::suspend::probe_checkpoint_bytes(run.checkpoint).state == race::suspend::CheckpointFileState::StructurallyValid);

    sim::exact::suspend::PaintMetadata paint;
    paint.entries.resize(run.record.entries.size());
    for (size_t i = 0; i < paint.entries.size(); ++i) paint.entries[i] = {u32(i), u32(0x1000 + i)};
    const sim::exact::suspend::WriteChunk gpnt{sim::exact::suspend::tag("GPNT"),1,false,false,
                                               sim::exact::suspend::encode_paint_metadata(paint)};
    race::suspend::WriteMetadata write_meta;
    write_meta.identity = env.identity;
    write_meta.player_car_label = run.fx.car_label;
    write_meta.player_entry_index = 0;
    write_meta.event_label = "M1000";
    write_meta.course_content_fingerprint = run.fx.course->file_hash;
    write_meta.creation_reason = 3;
    write_meta.paint = paint;
    const Bytes with_paint = race::suspend::write_checkpoint(*old.race, run.record, write_meta);
    race::suspend::RestoredCheckpoint restored = race::suspend::restore_checkpoint(with_paint, env);
    CHECK(restored.race != nullptr && restored.paint && *restored.paint == paint);
    CHECK(ex::race_hash(*restored.race) == run.hash);
    CHECK(race::suspend::probe_checkpoint_bytes(with_paint).state == race::suspend::CheckpointFileState::StructurallyValid);

    // The visit's best run and ghost (GBRN, GGHO): carried as they are, none without them.
    CHECK(restored.best_run.empty() && restored.ghost.empty());
    write_meta.best_run = Bytes(5000, 0x42), write_meta.ghost = run.record.serialize();
    const Bytes with_ghost = race::suspend::write_checkpoint(*old.race, run.record, write_meta);
    const race::suspend::RestoredCheckpoint ghosted = race::suspend::restore_checkpoint(with_ghost, env);
    CHECK(ghosted.best_run == write_meta.best_run && ghosted.ghost == write_meta.ghost);
    CHECK(race::suspend::probe_checkpoint_bytes(with_ghost).state == race::suspend::CheckpointFileState::StructurallyValid);

    // GPNT is presentation metadata only: identical post-checkpoint inputs keep the no-GPNT and GPNT
    // restorations bit-for-bit identical through both the hash and the stronger encoded-state image.
    bool forward_ok = true;
    for (u32 k = 0; k < 60; ++k) {
        std::vector<ex::PadFrame> frames(size_t(old.race->size()), ex::PadFrame{});
        frames[0] = throttle_frame();
        old.race->step(frames);
        restored.race->step(frames);
        if (ex::race_hash(*old.race) != ex::race_hash(*restored.race)) {
            forward_ok = false;
            break;
        }
    }
    CHECK(forward_ok);
    CHECK(same_encoded_state(*old.race, *restored.race, 150));

    auto rejects_both = [&](const Bytes& file) {
        CHECK(restore_throws(file, env));
        CHECK(race::suspend::probe_checkpoint_bytes(file).state == race::suspend::CheckpointFileState::Invalid);
    };
    sim::exact::suspend::PaintMetadata wrong_count;
    const sim::exact::suspend::WriteChunk bad_count{sim::exact::suspend::tag("GPNT"),1,false,false,
                                                    sim::exact::suspend::encode_paint_metadata(wrong_count)};
    rejects_both(rebuild_checkpoint(run.checkpoint, [](sim::exact::suspend::WriteChunk&) {}, {bad_count}));

    sim::exact::suspend::WriteChunk mandatory = gpnt;
    mandatory.mandatory = true;
    rejects_both(rebuild_checkpoint(run.checkpoint, [](sim::exact::suspend::WriteChunk&) {}, {mandatory}));
    sim::exact::suspend::WriteChunk compressed = gpnt;
    compressed.compress = true;
    rejects_both(rebuild_checkpoint(run.checkpoint, [](sim::exact::suspend::WriteChunk&) {}, {compressed}));
    sim::exact::suspend::WriteChunk newer = gpnt;
    newer.version = 2;
    rejects_both(rebuild_checkpoint(run.checkpoint, [](sim::exact::suspend::WriteChunk&) {}, {newer}));
    const sim::exact::suspend::WriteChunk malformed{sim::exact::suspend::tag("GPNT"),1,false,false,Bytes(3,0)};
    rejects_both(rebuild_checkpoint(run.checkpoint, [](sim::exact::suspend::WriteChunk&) {}, {malformed}));
    rejects_both(rebuild_checkpoint(run.checkpoint, [](sim::exact::suspend::WriteChunk&) {}, {gpnt, gpnt}));
}

TEST(suspend_exact_rejects_hash_and_fact_corruption) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    CheckpointRun run = run_machine_test_checkpoint(90);
    CHECK(!run.checkpoint.empty());
    if (run.checkpoint.empty()) return;
    race::suspend::Environment env = environment(run.fx, run.record);
    bool rejected = false;
    Bytes bad = run.checkpoint;
    // Corrupt one byte in the stored GSNP payload. Transport catches this before semantics.
    const ex::suspend::Container box = ex::suspend::parse_container(run.checkpoint);
    bad[size_t(box.require(ex::suspend::tag("GSNP")).payload_offset) + 2] ^= 1;
    try {
        (void)race::suspend::restore_checkpoint(bad, env);
    } catch (const FormatError&) {
        rejected = true;
    }
    CHECK(rejected);

    // The caller's data-fingerprint field is not the independent oracle: restore derives it from the canonical
    // entries and loaded course. Likewise the structural mod manifest is diagnostic, so a moved/changed mod folder does
    // not reject a checkpoint when the consumed program/data/course bytes still match.
    race::suspend::Environment caller_stale = env;
    caller_stale.identity.data_fingerprint ^= 1;
    caller_stale.identity.mod_manifest_kind = "moved-mod-set";
    for (u8& b : caller_stale.identity.mod_manifest_sha256) b ^= 0x5A;
    CHECK(!restore_throws(run.checkpoint, caller_stale));

    race::suspend::Environment wrong_course = env;
    DirectFixture other = free_run_fixture();
    CHECK(other.course != nullptr);
    if (!other.course) return;
    wrong_course.course = other.course;
    CHECK(restore_throws(run.checkpoint, wrong_course));

    CHECK(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.checkpoint_hash ^= 1; }) != run.checkpoint);
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.checkpoint_hash ^= 1; }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { ++c.input_prefix_frame_count; }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { ++c.car_count; }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.conductor = u8(ex::Conductor::SinglePlayer); }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.course_label += "x"; }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.course_content_fingerprint ^= 1; }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.player_entry_index = c.car_count; }), env));
    CHECK(restore_throws(context_mutated(run.checkpoint, [](ex::suspend::Context& c) { c.feature_flags ^= ex::suspend::kFeatureLeafParticles; }), env));

    const Bytes bad_version = rebuild_checkpoint(run.checkpoint, [](ex::suspend::WriteChunk& w) {
        if (w.type == ex::suspend::tag("GSNP")) w.version = 2;
    });
    CHECK(restore_throws(bad_version, env));
    const ex::suspend::WriteChunk unknown{ex::suspend::tag("GXU1"), 1, true, false, Bytes{1, 2, 3}};
    const Bytes unknown_mandatory = rebuild_checkpoint(run.checkpoint, [](ex::suspend::WriteChunk&) {}, {unknown});
    CHECK(restore_throws(unknown_mandatory, env));
    CHECK(restore_throws(snapshot_mutated(run.checkpoint, [](ex::ExactSnapshotPackage& s) { s.state.posed[0] = 1; }), env));
    CHECK(restore_throws(snapshot_mutated(run.checkpoint, [](ex::ExactSnapshotPackage& s) {
        s.state.recorder_events_applied = u32(s.state.flow.recorder.size()) + 1;
    }), env));
    CHECK(restore_throws(snapshot_mutated(run.checkpoint, [](ex::ExactSnapshotPackage& s) {
        s.state.bodies[0].p[0].wall = 1000000;
    }), env));
    CHECK(restore_throws(snapshot_mutated(run.checkpoint, [](ex::ExactSnapshotPackage& s) {
        s.state.bodies[0].p[0].flags = 4;
    }), env));
    CHECK(restore_throws(snapshot_mutated(run.checkpoint, [](ex::ExactSnapshotPackage& s) {
        s.state.recorders->player.rec.ptr = ex::kRecordPool + 1;
    }), env));

    Bytes later = snapshot_mutated(run.checkpoint, [](ex::ExactSnapshotPackage& s) {
        s.state.cars[0].later.ratio.bits = 1;
    });
    later = context_mutated(later, [](ex::suspend::Context& c) { c.feature_flags |= ex::suspend::kFeatureLaterBuild; });
    CHECK(restore_throws(later, env));
}

TEST(suspend_exact_single_race_matrix_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    DirectFixture fx = single_race_fixture();
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    constexpr u32 kMaxSteps = 2200;
    constexpr u32 kSuffix = 180;
    ex::ExactRace race(fx.setup);
    ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
    live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    live.add_change(start);

    ex::RaceRecord prefix_record;
    Bytes checkpoint;
    u64 checkpoint_hash = 0;
    u32 checkpoint_tick = 0;
    s32 checkpoint_start_count = 0;
    float checkpoint_speed = 0;
    std::vector<std::vector<ex::PadFrame>> future;
    std::vector<u64> future_hashes;
    size_t contact_steps = 0, held_steps = 0, checkpoint_held_steps = 0;
    for (u32 t = 0; t < kMaxSteps && future.size() < kSuffix; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = line_driver(race.cars()[0], race.course());
        if (t >= 600) { // after this event's ten-second countdown: build speed, then hold a wall grind
            frames[0].throttle = 4096;
            frames[0].brake = 0;
            frames[0].steer = wall_contact_held(race) ? 768 : (t < 950 ? 0 : 512);
        }
        live.add_frame(frames);
        race.step(frames);
        const bool contact = wall_contact_held(race);
        held_steps = contact ? held_steps + 1 : 0;
        if (contact) ++contact_steps;
        if (checkpoint_tick == 0 && live.frames > 620 && contact && held_steps >= 30 && race.cars()[0].speed.host() > 5.0f) {
            checkpoint_tick = live.frames;
            checkpoint_start_count = race.start_count();
            checkpoint_speed = race.cars()[0].speed.host();
            checkpoint_held_steps = held_steps;
            prefix_record = live;
            checkpoint_hash = ex::race_hash(race);
            prefix_record.final_hash = checkpoint_hash;
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, prefix_record).identity;
            meta.player_car_label = fx.car_label;
            meta.player_entry_index = 0;
            meta.event_label = "Gsunday_e_0001";
            meta.course_content_fingerprint = fx.course->file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(race, prefix_record, meta);
        } else if (checkpoint_tick != 0 && live.frames > checkpoint_tick) {
            future.push_back(frames);
            future_hashes.push_back(ex::race_hash(race));
        }
    }
    CHECK(checkpoint_tick != 0);
    CHECK(checkpoint_start_count <= 0);
    CHECK(checkpoint_speed > 5.0f);
    CHECK(checkpoint_held_steps >= 30);
    CHECK(!checkpoint.empty() && future.size() == kSuffix);
    if (checkpoint.empty() || future.size() != kSuffix) return;

    race::suspend::Environment env = environment(fx, prefix_record);
    race::suspend::RestoredCheckpoint restored = race::suspend::restore_checkpoint(checkpoint, env);
    CHECK(restored.race != nullptr);
    if (!restored.race) return;
    CHECK(ex::race_hash(*restored.race) == checkpoint_hash);
    CHECK(wall_contact_held(*restored.race));
    CHECK(race::suspend::prefix_reconstruction_hash(prefix_record, env) == checkpoint_hash);

    std::shared_ptr<const ex::ProgramData> resolved = race::record_program_data(env.program, prefix_record.program);
    CHECK(resolved != nullptr);
    if (!resolved) return;
    ex::ExactRace prefix(prefix_record.setup(*resolved, *env.db, env.course));
    ex::RacePlayback playback(&prefix_record);
    while (!playback.done()) playback.step(prefix);
    CHECK(ex::race_hash(prefix) == checkpoint_hash);
    CHECK(wall_contact_held(prefix));
    CHECK(same_encoded_state(prefix, *restored.race, checkpoint_tick));

    bool ok = true;
    int first = -1;
    for (size_t k = 0; k < future.size(); ++k) {
        prefix.step(future[k]);
        restored.race->step(future[k]);
        if (ex::race_hash(prefix) != future_hashes[k] || ex::race_hash(*restored.race) != future_hashes[k]) {
            ok = false;
            first = int(k);
            break;
        }
    }
    CHECK(ok);
    if (!ok) std::printf("  single-race first forward difference at suffix step %d\n", first);
    CHECK(same_encoded_state(prefix, *restored.race, checkpoint_tick + kSuffix));
    CHECK(same_encoded_state(race, *restored.race, checkpoint_tick + kSuffix));
    std::printf("  suspend single race: %d cars, checkpoint tick %u, %.1f m/s, %zu consecutive held wall steps before checkpoint (%zu total), checkpoint %zu bytes, final hash %016llx\n",
                race.size(), checkpoint_tick, checkpoint_speed, checkpoint_held_steps, contact_steps, checkpoint.size(),
                (unsigned long long)ex::race_hash(race));
}

TEST(suspend_exact_car_contact_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    DirectFixture fx = battle_contact_fixture();
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    constexpr u32 kMaxSteps = 900;
    constexpr u32 kSuffix = 120;
    ex::ExactRace race(fx.setup);
    ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
    live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    live.add_change(start);

    ex::RaceRecord prefix_record;
    Bytes checkpoint;
    u64 checkpoint_hash = 0;
    u32 checkpoint_tick = 0;
    float checkpoint_speed = 0;
    std::vector<std::vector<ex::PadFrame>> future;
    std::vector<u64> future_hashes;
    size_t contact_steps = 0, held_steps = 0, checkpoint_held_steps = 0;
    for (u32 t = 0; t < kMaxSteps && future.size() < kSuffix; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = throttle_frame();
        frames[1] = neutral_frame();
        if (car_contact_held(race)) frames[0].throttle = 1500, frames[1].throttle = 2000;
        live.add_frame(frames);
        race.step(frames);
        const bool contact = car_contact_held(race);
        held_steps = contact ? held_steps + 1 : 0;
        if (contact) ++contact_steps;
        if (checkpoint_tick == 0 && contact && held_steps >= 20 && race.cars()[0].speed.host() > 5.0f) {
            checkpoint_tick = live.frames;
            checkpoint_speed = race.cars()[0].speed.host();
            checkpoint_held_steps = held_steps;
            prefix_record = live;
            checkpoint_hash = ex::race_hash(race);
            prefix_record.final_hash = checkpoint_hash;
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, prefix_record).identity;
            meta.player_car_label = fx.car_label;
            meta.player_entry_index = 0;
            meta.event_label = "battle-contact";
            meta.course_content_fingerprint = fx.course->file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(race, prefix_record, meta);
        } else if (checkpoint_tick != 0 && live.frames > checkpoint_tick) {
            future.push_back(frames);
            future_hashes.push_back(ex::race_hash(race));
        }
    }
    CHECK(checkpoint_tick != 0 && checkpoint_speed > 5.0f && checkpoint_held_steps >= 20);
    CHECK(!checkpoint.empty() && future.size() == kSuffix);
    if (checkpoint.empty() || future.size() != kSuffix) return;
    race::suspend::Environment env = environment(fx, prefix_record);
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
    CHECK(box.race != nullptr && car_contact_held(*box.race));
    box.race.reset();
    CHECK(prove_checkpoint_forward(fx, prefix_record, checkpoint, checkpoint_hash, checkpoint_tick, future, future_hashes,
                                   &race, "car-contact"));
    std::printf("  suspend car contact: checkpoint tick %u, %.1f m/s, %zu consecutive held car steps before checkpoint (%zu total), checkpoint %zu bytes\n",
                checkpoint_tick, checkpoint_speed, checkpoint_held_steps, contact_steps, checkpoint.size());
}

TEST(suspend_exact_point_to_point_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    DirectFixture fx = single_race_fixture();
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    fx.setup.section = true;
    fx.setup.section_start = 0.10f;
    fx.setup.section_finish = 0.82f;
    fx.setup.start_type = 1;
    constexpr u32 kCheckpoint = 420;
    constexpr u32 kSuffix = 120;
    ex::ExactRace race(fx.setup);
    ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
    live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    live.add_change(start);

    ex::RaceRecord prefix_record;
    Bytes checkpoint;
    u64 checkpoint_hash = 0;
    s32 checkpoint_start_count = 0;
    float checkpoint_speed = 0;
    std::vector<std::vector<ex::PadFrame>> future;
    std::vector<u64> future_hashes;
    for (u32 t = 0; t < kCheckpoint + kSuffix; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = line_driver(race.cars()[0], race.course());
        if (race.cars()[0].speed.host() < 3.0f) frames[0] = throttle_frame();
        live.add_frame(frames);
        race.step(frames);
        if (live.frames == kCheckpoint) {
            checkpoint_start_count = race.start_count();
            checkpoint_speed = race.cars()[0].speed.host();
            prefix_record = live;
            checkpoint_hash = ex::race_hash(race);
            prefix_record.final_hash = checkpoint_hash;
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, prefix_record).identity;
            meta.player_car_label = fx.car_label;
            meta.player_entry_index = 0;
            meta.event_label = "point-to-point";
            meta.course_content_fingerprint = fx.course->file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(race, prefix_record, meta);
        } else if (live.frames > kCheckpoint) {
            future.push_back(frames);
            future_hashes.push_back(ex::race_hash(race));
        }
    }
    CHECK(checkpoint_start_count <= 0 && checkpoint_speed > 5.0f);
    CHECK(!checkpoint.empty() && future.size() == kSuffix);
    if (checkpoint.empty() || future.size() != kSuffix) return;
    const ex::suspend::Container box = ex::suspend::parse_container(checkpoint);
    const ex::suspend::Context ctx = ex::suspend::parse_context(box.require(ex::suspend::tag("GCTX")).payload);
    CHECK((ctx.feature_flags & ex::suspend::kFeaturePointToPoint) != 0);
    CHECK(prove_checkpoint_forward(fx, prefix_record, checkpoint, checkpoint_hash, kCheckpoint, future, future_hashes,
                                   &race, "point-to-point"));
    std::printf("  suspend point-to-point: checkpoint %zu bytes, tick %u\n", checkpoint.size(), kCheckpoint);
}

TEST(suspend_exact_electric_drive_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    DirectFixture fx = electric_machine_fixture();
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    constexpr u32 kCheckpoint = 600;
    constexpr u32 kSuffix = 120;
    ex::ExactRace race(fx.setup);
    ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
    live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    live.add_change(start);

    ex::RaceRecord prefix_record;
    Bytes checkpoint;
    u64 checkpoint_hash = 0;
    std::vector<std::vector<ex::PadFrame>> future;
    std::vector<u64> future_hashes;
    for (u32 t = 0; t < kCheckpoint + kSuffix; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = t < 540 ? throttle_frame() : neutral_frame();
        live.add_frame(frames);
        race.step(frames);
        if (live.frames == kCheckpoint) {
            prefix_record = live;
            checkpoint_hash = ex::race_hash(race);
            prefix_record.final_hash = checkpoint_hash;
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, prefix_record).identity;
            meta.player_car_label = fx.car_label;
            meta.player_entry_index = 0;
            meta.event_label = "M1000 electric";
            meta.course_content_fingerprint = fx.course->file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(race, prefix_record, meta);
        } else if (live.frames > kCheckpoint) {
            future.push_back(frames);
            future_hashes.push_back(ex::race_hash(race));
        }
    }
    CHECK(!checkpoint.empty() && future.size() == kSuffix);
    if (checkpoint.empty() || future.size() != kSuffix) return;
    const ex::suspend::Container box = ex::suspend::parse_container(checkpoint);
    const ex::suspend::Context ctx = ex::suspend::parse_context(box.require(ex::suspend::tag("GCTX")).payload);
    const ex::ExactSnapshotPackage snap = ex::parse_exact_snapshot(box.require(ex::suspend::tag("GSNP")).payload);
    CHECK((ctx.feature_flags & ex::suspend::kFeatureElectricDrive) != 0);
    CHECK(!snap.state.cars.empty() && snap.state.cars[0].ev.on);
    CHECK(snap.state.cars[0].ev.regen_torque.bits != 0 || snap.state.cars[0].ev.regen_power.bits != 0);
    CHECK(prove_checkpoint_forward(fx, prefix_record, checkpoint, checkpoint_hash, kCheckpoint, future, future_hashes,
                                   &race, "electric-drive"));
    std::printf("  suspend electric drive: checkpoint %zu bytes, speed %.1f m/s, tick %u\n",
                checkpoint.size(), race.cars()[0].speed.host(), kCheckpoint);
}

TEST(suspend_exact_logger_rows_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    DirectFixture fx = time_trial_fixture();
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    fx.setup.logger = 1;
    fx.setup.logger_record = 1;
    constexpr u32 kMaxSteps = 12000;
    constexpr u32 kSuffix = 120;
    ex::ExactRace race(fx.setup);
    ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
    live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    live.add_change(start);

    ex::RaceRecord prefix_record;
    Bytes checkpoint;
    u64 checkpoint_hash = 0;
    u32 checkpoint_tick = 0, first_rows_tick = 0;
    size_t checkpoint_rows = 0;
    std::vector<std::vector<ex::PadFrame>> future;
    std::vector<u64> future_hashes;
    for (u32 t = 0; t < kMaxSteps && future.size() < kSuffix; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = line_driver(race.cars()[0], race.course());
        live.add_frame(frames);
        race.step(frames);
        size_t rows = 0;
        for (const auto& table : race.flow().logger) rows += table.size();
        if (rows != 0 && first_rows_tick == 0) first_rows_tick = live.frames;
        if (checkpoint_tick == 0 && rows >= 2 && live.frames >= first_rows_tick + 30) {
            checkpoint_tick = live.frames;
            checkpoint_rows = rows;
            prefix_record = live;
            checkpoint_hash = ex::race_hash(race);
            prefix_record.final_hash = checkpoint_hash;
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, prefix_record).identity;
            meta.player_car_label = fx.car_label;
            meta.player_entry_index = 0;
            meta.event_label = "AT020001 logger";
            meta.course_content_fingerprint = fx.course->file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(race, prefix_record, meta);
        } else if (checkpoint_tick != 0 && live.frames > checkpoint_tick) {
            future.push_back(frames);
            future_hashes.push_back(ex::race_hash(race));
        }
    }
    CHECK(checkpoint_tick != 0 && checkpoint_rows != 0);
    CHECK(!checkpoint.empty() && future.size() == kSuffix);
    if (checkpoint.empty() || future.size() != kSuffix) return;
    const ex::suspend::Container box = ex::suspend::parse_container(checkpoint);
    const ex::suspend::Context ctx = ex::suspend::parse_context(box.require(ex::suspend::tag("GCTX")).payload);
    const ex::ExactSnapshotPackage snap = ex::parse_exact_snapshot(box.require(ex::suspend::tag("GSNP")).payload);
    size_t rows = 0;
    for (const auto& table : snap.state.flow.logger) rows += table.size();
    CHECK((ctx.feature_flags & ex::suspend::kFeatureDataLogger) != 0);
    CHECK(rows == checkpoint_rows);
    CHECK(prove_checkpoint_forward(fx, prefix_record, checkpoint, checkpoint_hash, checkpoint_tick, future, future_hashes,
                                   &race, "logger-rows"));
    std::printf("  suspend logger: checkpoint tick %u, %zu rows, checkpoint %zu bytes\n",
                checkpoint_tick, checkpoint_rows, checkpoint.size());
}

TEST(suspend_exact_free_run_recorders_ghost_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");

    DirectFixture firstfx = free_run_fixture();
    CHECK(firstfx.course != nullptr);
    if (!firstfx.course) return;
    ex::ExactRace first(firstfx.setup);
    bool best = false, ghost = false;
    int first_steps = 0;
    for (u32 t = 0; t < 20000 && !ghost; ++t) {
        std::vector<ex::PadFrame> frames(size_t(first.size()), ex::PadFrame{});
        frames[0] = line_driver(first.cars()[0], first.course());
        first.step(frames);
        ++first_steps;
        for (const ex::RecorderEvent& e : first.flow().recorder) {
            best = best || e.kind == ex::RecorderEvent::best;
            ghost = ghost || e.kind == ex::RecorderEvent::ghost;
        }
    }
    CHECK(best && ghost);
    if (!best || !ghost) return;
    CHECK(first.recorders() != nullptr);
    if (!first.recorders()) return;
    ex::SoloRecorders visit = *first.recorders();
    visit.end();
    CHECK(!visit.ghost_empty && visit.best_time() != ex::kNoTime);

    DirectFixture fx = free_run_fixture(&visit);
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    ex::ExactRace race(fx.setup);
    ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
    live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
    ex::RaceChange start{0, ex::RaceChange::StartCountdown};
    ex::apply_change(race, start);
    live.add_change(start);
    race.set_nested_pads([&](std::span<ex::PadFrame> pads) { live.add_nested(pads); });

    constexpr u32 kMaxSteps = 15000;
    constexpr u32 kSuffix = 180;
    ex::RaceRecord prefix_record;
    Bytes checkpoint;
    u64 checkpoint_hash = 0;
    u32 checkpoint_tick = 0;
    int ghost_restarts = 0;
    u32 steps_since_restart = 0;
    float checkpoint_ghost_speed = 0, checkpoint_ghost_throttle = 0;
    bool saw_driven_ghost = false;
    std::vector<std::vector<ex::PadFrame>> future;
    std::vector<u64> future_hashes;
    for (u32 t = 0; t < kMaxSteps && future.size() < kSuffix; ++t) {
        std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
        frames[0] = line_driver(race.cars()[0], race.course());
        live.add_frame(frames);
        race.step(frames);
        bool restarted_now = false;
        for (const ex::RecorderEvent& e : race.flow().recorder)
            if (e.kind == ex::RecorderEvent::ghost_restart) restarted_now = true;
        if (restarted_now) ++ghost_restarts, steps_since_restart = 0;
        else if (ghost_restarts > 0) ++steps_since_restart;
        const bool driven = ghost_restarts > 0 && race.cars()[1].speed.host() > 5.0f &&
                            race.cars()[1].throttle_pedal.host() > 0.1f;
        saw_driven_ghost = saw_driven_ghost || driven;
        if (checkpoint_tick == 0 && ghost_restarts > 0 && steps_since_restart >= 90 && driven) {
            checkpoint_tick = live.frames;
            checkpoint_ghost_speed = race.cars()[1].speed.host();
            checkpoint_ghost_throttle = race.cars()[1].throttle_pedal.host();
            prefix_record = live;
            checkpoint_hash = ex::race_hash(race);
            prefix_record.final_hash = checkpoint_hash;
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, prefix_record).identity;
            meta.player_car_label = fx.car_label;
            meta.player_entry_index = 0;
            meta.event_label = "AT040001";
            meta.course_content_fingerprint = fx.course->file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(race, prefix_record, meta);
        } else if (checkpoint_tick != 0 && live.frames > checkpoint_tick) {
            future.push_back(frames);
            future_hashes.push_back(ex::race_hash(race));
        }
    }
    CHECK(ghost_restarts > 0 && saw_driven_ghost);
    CHECK(checkpoint_tick != 0 && checkpoint_ghost_speed > 5.0f && checkpoint_ghost_throttle > 0.1f);
    CHECK(!checkpoint.empty() && future.size() == kSuffix);
    if (checkpoint.empty() || future.size() != kSuffix) return;

    race::suspend::Environment env = environment(fx, prefix_record);
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
    CHECK(box.race != nullptr);
    if (!box.race) return;
    CHECK(box.context.feature_flags & ex::suspend::kFeatureSoloRecorders);
    CHECK(box.context.feature_flags & ex::suspend::kFeatureGhostCar);
    CHECK(box.snapshot.state.recorders.has_value());
    CHECK(!box.snapshot.state.recorders->ghost_empty);
    CHECK(box.snapshot.state.recorders->ghost.rec.count > 0);
    CHECK(!box.snapshot.state.flow.recorder.empty() || box.snapshot.state.recorder_events_applied == 0);
    box.race.reset();
    CHECK(prove_checkpoint_forward(fx, prefix_record, checkpoint, checkpoint_hash, checkpoint_tick, future, future_hashes,
                                   &race, "free-run"));
    std::printf("  suspend free run: first %d steps, restart %d, checkpoint tick %u, ghost %.1f m/s throttle %.2f, checkpoint %zu bytes\n",
                first_steps, ghost_restarts, checkpoint_tick, checkpoint_ghost_speed, checkpoint_ghost_throttle, checkpoint.size());
}

TEST(suspend_live_machine_test_capture_restore_continue) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    test::StraightRun live = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    CHECK(live.field != nullptr);
    if (!live.field) return;
    DirectFixture fx = machine_test_fixture();
    CHECK(fx.course != nullptr);
    if (!fx.course) return;
    sim::ControlInputs in;
    in.controller_kind = 2;
    in.throttle = 1.0f;
    in.automatic = true;
    constexpr u32 kCheckpoint = 420, kSuffix = 180;
    for (u32 k = 0; k < kCheckpoint; ++k) live.step(in);
    CHECK(race::exact_report_hit(*live.field, 0, 2)); // canonical frame-T change: in GRCP, still unapplied
    CHECK(race::exact_suspendable(*live.field));
    std::shared_ptr<const ex::RaceRecord> prefix = race::exact_recording(*live.field);
    CHECK(prefix != nullptr && prefix->frames == kCheckpoint);
    if (!prefix) return;
    race::suspend::WriteMetadata meta;
    meta.identity = environment(fx, *prefix).identity;
    meta.player_car_label = "r34_gtr_v_99";
    meta.player_entry_index = 0;
    meta.event_label = "M1000";
    meta.course_content_fingerprint = fx.course->file_hash;
    meta.creation_reason = 3;
    const Bytes checkpoint = race::suspend::write_checkpoint(*race::exact_race_of(*live.field), *prefix, meta);
    live.field->player().set_engine_condition({123456, 2500.0f, 900.0f}); // post-capture frame-T change in the control
    std::vector<u64> hashes;
    for (u32 k = 0; k < kSuffix; ++k) {
        live.step(in);
        hashes.push_back(ex::race_hash(*race::exact_race_of(*live.field)));
    }
    const Bytes live_record = race::exact_recording(*live.field)->serialize();

    race::suspend::Environment env = environment(fx, *prefix);
    race::suspend::RestoredCheckpoint restored = race::suspend::restore_checkpoint(checkpoint, env);
    test::StraightRun resumed = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    CHECK(resumed.field != nullptr);
    if (!resumed.field) return;
    std::string err;
    CHECK(race::exact_install_suspended_race(*resumed.field, std::move(restored.race), restored.record,
                                             restored.context.player_entry_index, &err));
    resumed.field->player().set_engine_condition({123456, 2500.0f, 900.0f}); // paused post-capture frame-T change
    if (!err.empty()) std::printf("  install: %s\n", err.c_str());
    const ex::ExactRace* a = race::exact_race_of(*live.field);
    const ex::ExactRace* b = race::exact_race_of(*resumed.field);
    CHECK(ex::race_hash(*b) == prefix->final_hash);
    bool same = true;
    for (u32 k = 0; k < kSuffix; ++k) {
        resumed.step(in);
        if (ex::race_hash(*b) != hashes[k]) same = false;
    }
    CHECK(same);
    CHECK(same_encoded_state(*a, *b, kCheckpoint + kSuffix));
    const std::shared_ptr<const ex::RaceRecord> continued = race::exact_recording(*resumed.field);
    CHECK(continued->changes.size() == 3); // start countdown, canonical hit, paused condition: no drop or duplication
    if (continued->changes.size() == 3) {
        CHECK(continued->changes[0].kind == ex::RaceChange::StartCountdown && continued->changes[0].frame == 0);
        CHECK(continued->changes[1].kind == ex::RaceChange::Hit && continued->changes[1].frame == kCheckpoint);
        CHECK(continued->changes[2].kind == ex::RaceChange::Condition && continued->changes[2].frame == kCheckpoint);
    }
    CHECK(continued->serialize() == live_record);
}

TEST(suspend_live_pedal_style_in_step_boundary) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    test::StraightRun live = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    test::StraightRun control = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    CHECK(live.field != nullptr && control.field != nullptr);
    if (!live.field || !control.field) return;
    PadState pad;
    pad.connected = true;
    pad.buttons = u16(1u << static_cast<unsigned>(PadButton::Cross));
    pad.pressure[size_t(PadButton::Cross)] = 255;
    sim::ControlInputs in;
    in.controller_kind = 2, in.automatic = true;

    constexpr u32 kCheckpoint = 150, kManualFrame = 80, kSuffix = 80;
    auto step_pair = [&](u32 frame) {
        in.automatic = frame < kManualFrame;
        live.field->player().set_pad(&pad), control.field->player().set_pad(&pad);
        live.step(in), control.step(in);
    };
    for (u32 t = 0; t < kCheckpoint; ++t) step_pair(t);

    std::shared_ptr<const ex::RaceRecord> prefix = race::exact_recording(*live.field);
    DirectFixture fx = machine_test_fixture();
    race::suspend::WriteMetadata meta;
    meta.identity = environment(fx, *prefix).identity;
    meta.player_car_label = "r34_gtr_v_99";
    meta.player_entry_index = 0;
    meta.event_label = "M1000";
    meta.course_content_fingerprint = fx.course->file_hash;
    meta.creation_reason = 3;
    const Bytes checkpoint = race::suspend::write_checkpoint(*race::exact_race_of(*live.field), *prefix, meta);
    race::suspend::Environment env = environment(fx, *prefix);
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
    test::StraightRun resumed = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    std::string err;
    CHECK(race::exact_install_suspended_race(*resumed.field, std::move(box.race), box.record,
                                             box.context.player_entry_index, &err));

    bool same = true;
    for (u32 k = 0; k < kSuffix; ++k) {
        in.automatic = false;
        control.field->player().set_pad(&pad), resumed.field->player().set_pad(&pad);
        control.step(in), resumed.step(in);
        same = same && ex::race_hash(*race::exact_race_of(*control.field)) == ex::race_hash(*race::exact_race_of(*resumed.field));
    }
    CHECK(same);
    const std::shared_ptr<const ex::RaceRecord> rec = race::exact_recording(*resumed.field);
    const auto pedals = std::count_if(rec->changes.begin(), rec->changes.end(),
                                      [](const ex::RaceChange& c) { return c.kind == ex::RaceChange::PedalStyle; });
    CHECK(pedals == 1);
    const auto it = std::find_if(rec->changes.begin(), rec->changes.end(),
                                 [](const ex::RaceChange& c) { return c.kind == ex::RaceChange::PedalStyle; });
    CHECK(it != rec->changes.end() && it->frame == kManualFrame); // applied in the step that made it, not deferred
    CHECK(rec->serialize() == race::exact_recording(*control.field)->serialize());
}

TEST(suspend_live_drive_on_success_ordering) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    LiveMachineCheckpoint c = live_machine_checkpoint(420, true); // canonical hit pending at frame T
    CHECK(c.live.field != nullptr && !c.checkpoint.empty());
    if (!c.live.field || c.checkpoint.empty()) return;
    CHECK(c.live.field->player().ai_take_over()); // post-capture uninterrupted control change at frame T
    constexpr u32 kSuffix = 120;
    std::vector<u64> hashes;
    for (u32 k = 0; k < kSuffix; ++k) {
        c.live.step(c.input);
        hashes.push_back(ex::race_hash(*race::exact_race_of(*c.live.field)));
    }
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(c.checkpoint, c.env);
    test::StraightRun resumed = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    std::string err;
    CHECK(race::exact_install_suspended_race(*resumed.field, std::move(box.race), box.record,
                                             box.context.player_entry_index, &err));
    CHECK(resumed.field->player().ai_take_over()); // probe must validate after the canonical hit, then queue once
    bool same = true;
    for (u32 k = 0; k < kSuffix; ++k) {
        resumed.step(c.input);
        same = same && ex::race_hash(*race::exact_race_of(*resumed.field)) == hashes[k];
    }
    CHECK(same);
    const std::shared_ptr<const ex::RaceRecord> rec = race::exact_recording(*resumed.field);
    CHECK(rec->changes.size() == 3);
    if (rec->changes.size() == 3) {
        CHECK(rec->changes[1].kind == ex::RaceChange::Hit && rec->changes[1].frame == 420);
        CHECK(rec->changes[2].kind == ex::RaceChange::DriveOn && rec->changes[2].frame == 420);
    }
    CHECK(rec->serialize() == race::exact_recording(*c.live.field)->serialize());
}

TEST(suspend_live_drive_on_failure_not_recorded) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    test::StraightRun run = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    run.step(sim::ControlInputs{}); // frames > 0: exercise the deferred probe path rather than immediate application
    const ex::ExactRace* race = race::exact_race_of(*run.field);
    CHECK(race != nullptr);
    if (!race) return;

    // No GT3 course lacks line 6, so make that deterministic synthetic course state in memory only for this probe.
    // The course object is restored before the field is used or destroyed again.
    ex::RaceCourse* course = const_cast<ex::RaceCourse*>(&race->course());
    auto lines = course->ai.lines;
    for (std::vector<ex::AiPoint>& line : course->ai.lines) line.clear();
    const bool taken = run.field->player().ai_take_over();
    course->ai.lines = std::move(lines);
    CHECK(!taken);

    const std::shared_ptr<const ex::RaceRecord> rec = race::exact_recording(*run.field);
    CHECK(rec->changes.size() == 1); // only the initial start-countdown change: a failed drive_on is not recorded
    CHECK(rec->frames == 1);
}

TEST(suspend_live_capture_guards) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    test::StraightRun fresh = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    CHECK(fresh.field != nullptr);
    if (!fresh.field) return;
    CHECK(!race::exact_suspendable(*fresh.field)); // no completed frame

    test::StraightRun closed = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    sim::ControlInputs in;
    in.controller_kind = 2, in.throttle = 1.0f, in.automatic = true;
    closed.step(in);
    CHECK(race::exact_close_recording(*closed.field));
    CHECK(!race::exact_suspendable(*closed.field));

    LiveMachineCheckpoint c = live_machine_checkpoint(90, true);
    CHECK(c.live.field != nullptr && !c.checkpoint.empty());
    if (!c.live.field || c.checkpoint.empty()) return;
    CHECK(race::exact_suspendable(*c.live.field));

    race::FieldConfig ac;
    ac.event = "M1000";
    ac.max_opponents = 0;
    ac.exact.data = program();
    ac.exact.course_file = std::make_shared<const Bytes>(c.fx.course_bytes);
    ac.exact.course = c.fx.course_label;
    ac.exact.kind = ex::Conductor::MachineTest;
    ac.exact.player.car = {"r34_gtr_v_99"};
    ac.exact.playback = c.prefix;
    ac.exact.analysis = true;
    std::string err;
    std::unique_ptr<race::RaceField> analysis = race::RaceField::create(*c.live.track, *database(), ac, &err);
    CHECK(analysis != nullptr);
    if (analysis) CHECK(!race::exact_suspendable(*analysis));

    race::FieldConfig oc;
    oc.max_opponents = 0;
    oc.player_slot = 0;
    race::FieldConfig::Remote rm;
    rm.car = "r34_gtr_v_99", rm.slot = 1, rm.source.label = rm.car;
    oc.remote.push_back(rm);
    oc.exact.data = program();
    oc.exact.course_file = std::make_shared<const Bytes>(c.fx.course_bytes);
    oc.exact.course = c.fx.course_label;
    oc.exact.kind = ex::Conductor::BattleMP;
    oc.exact.player.car = {"r34_gtr_v_99"};
    oc.exact.laps = 1;
    std::unique_ptr<race::RaceField> online = race::RaceField::create(*c.live.track, *database(), oc, &err);
    CHECK(online != nullptr);
    if (online) {
        sim::ControlInputs in0;
        in0.controller_kind = 2, in0.automatic = true;
        online->player().step(in0, 1.0 / online->tick_hz());
        CHECK(!race::exact_suspendable(*online));
    }

    race::FieldConfig pc;
    pc.event = "M1000";
    pc.max_opponents = 0;
    pc.exact.data = program();
    pc.exact.course_file = std::make_shared<const Bytes>(c.fx.course_bytes);
    pc.exact.course = c.fx.course_label;
    pc.exact.kind = ex::Conductor::MachineTest;
    pc.exact.player.car = {"r34_gtr_v_99"};
    pc.exact.playback = c.prefix;
    std::unique_ptr<race::RaceField> play = race::RaceField::create(*c.live.track, *database(), pc, &err);
    CHECK(play != nullptr);
    if (play) CHECK(!race::exact_suspendable(*play));

    race::FieldConfig bc = pc;
    bc.exact.playback = nullptr;
    bc.exact.kind = ex::Conductor::Battle2P;
    bc.exact.second.car = {"r34_gtr_v_99"};
    bc.exact.laps = 2;
    std::unique_ptr<race::RaceField> battle = race::RaceField::create(*c.live.track, *database(), bc, &err);
    CHECK(battle != nullptr);
    if (battle) CHECK(!race::exact_suspendable(*battle));

    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(c.checkpoint, c.env);
    bool saw_step = false, capture_in_step = true, install_in_step = true;
    race::exact_set_step_probe(*c.live.field, [&](race::RaceField& f) {
        saw_step = true;
        capture_in_step = race::exact_suspendable(f);
        std::string why;
        install_in_step = race::exact_install_suspended_race(f, std::make_unique<ex::ExactRace>(*box.race), box.record,
                                                             box.context.player_entry_index, &why);
    });
    c.live.step(c.input);
    race::exact_set_step_probe(*c.live.field, {});
    CHECK(saw_step);
    CHECK(!capture_in_step);
    CHECK(!install_in_step);
}

TEST(suspend_live_install_validation_atomicity) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    LiveMachineCheckpoint c = live_machine_checkpoint(90, true);
    CHECK(c.live.field != nullptr && !c.checkpoint.empty());
    if (!c.live.field || c.checkpoint.empty()) return;
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(c.checkpoint, c.env);

    auto fresh_pair = [] {
        return std::pair{test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99"),
                         test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99")};
    };
    // The unmutated install is the positive control for every refusal below.
    {
        auto fields = fresh_pair();
        std::string err;
        CHECK(race::exact_install_suspended_race(*fields.first.field, std::make_unique<ex::ExactRace>(*box.race), box.record,
                                                 box.context.player_entry_index, &err));
    }
    // A used target with a live mutation still waiting for its next pre-step boundary is not a clean shell.
    {
        auto fields = fresh_pair();
        sim::ControlInputs in;
        in.controller_kind = 2, in.throttle = 1.0f, in.automatic = true;
        fields.first.step(in), fields.second.step(in);
        CHECK(race::exact_report_hit(*fields.first.field, 0, 2));
        std::string err;
        CHECK(!race::exact_install_suspended_race(*fields.first.field, std::make_unique<ex::ExactRace>(*box.race), box.record,
                                                  box.context.player_entry_index, &err));
        CHECK(err.find("unapplied") != std::string::npos);
        for (int k = 0; k < 3; ++k) fields.first.step(in), fields.second.step(in);
        CHECK(ex::race_hash(*race::exact_race_of(*fields.first.field)) == ex::race_hash(*race::exact_race_of(*fields.second.field)));
    }
    // Playback and split-screen targets fail the structural shell predicate even when the checkpoint itself is valid.
    {
        race::FieldConfig pc;
        pc.event = "M1000";
        pc.max_opponents = 0;
        pc.exact.data = program();
        pc.exact.course_file = std::make_shared<const Bytes>(c.fx.course_bytes);
        pc.exact.course = c.fx.course_label;
        pc.exact.kind = ex::Conductor::MachineTest;
        pc.exact.player.car = {"r34_gtr_v_99"};
        pc.exact.playback = c.prefix;
        std::string err;
        std::unique_ptr<race::RaceField> play = race::RaceField::create(*c.live.track, *database(), pc, &err);
        CHECK(play != nullptr);
        if (play)
            CHECK(!race::exact_install_suspended_race(*play, std::make_unique<ex::ExactRace>(*box.race), box.record,
                                                      box.context.player_entry_index, &err));

        race::FieldConfig bc = pc;
        bc.exact.playback = nullptr;
        bc.exact.kind = ex::Conductor::Battle2P;
        bc.exact.second.car = {"r34_gtr_v_99"};
        bc.exact.laps = 2;
        std::unique_ptr<race::RaceField> battle = race::RaceField::create(*c.live.track, *database(), bc, &err);
        CHECK(battle != nullptr);
        if (battle)
            CHECK(!race::exact_install_suspended_race(*battle, std::make_unique<ex::ExactRace>(*box.race), box.record,
                                                      box.context.player_entry_index, &err));
    }
    auto expect_refused = [&](const char* label, ex::RaceRecord rec, u32 player_index = 0, bool posed = false) {
        auto fields = fresh_pair();
        ex::ExactRace race_copy(*box.race);
        if (posed) race_copy.set_posed(0, true);
        check_failed_install_atomic(fields.first, fields.second, std::move(race_copy), rec, player_index, label);
    };

    ex::RaceRecord rec = box.record;
    rec.final_hash ^= 1;
    expect_refused("hash", rec);
    rec = box.record;
    rec.course = "not-the-course";
    expect_refused("course", rec);
    rec = box.record;
    rec.kind = ex::Conductor::SinglePlayer;
    expect_refused("kind", rec);
    expect_refused("player-index", box.record, 1);
    rec = box.record;
    rec.data ^= 1;
    expect_refused("data", rec);
    rec = box.record;
    rec.program ^= 1;
    expect_refused("program", rec);
    rec = box.record;
    rec.behaviour.rate = 50;
    expect_refused("rate", rec);
    rec = box.record;
    rec.frames = 0;
    expect_refused("zero-frames", rec);
    rec = box.record;
    CHECK(!rec.changes.empty());
    rec.changes[0].frame = rec.frames + 1;
    expect_refused("change-outside-prefix", rec);
    rec = box.record;
    rec.nested.push_back({rec.frames, {}});
    expect_refused("nested-outside-prefix", rec);
    {
        auto fields = fresh_pair();
        ex::ExactRace race_copy(*box.race);
        const_cast<ex::Car&>(race_copy.cars()[0]).later.ratio = ex::F(1.0f);
        rec = box.record;
        rec.final_hash = ex::race_hash(race_copy); // reach the state-feature check rather than the hash check
        check_failed_install_atomic(fields.first, fields.second, std::move(race_copy), rec, 0, "later-build");
    }
    expect_refused("posed", box.record, 0, true);
}

TEST(suspend_live_repeated_restore_chain) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    LiveMachineCheckpoint first = live_machine_checkpoint(120, true);
    CHECK(first.live.field != nullptr && !first.checkpoint.empty());
    if (!first.live.field || first.checkpoint.empty()) return;

    race::suspend::RestoredCheckpoint box1 = race::suspend::restore_checkpoint(first.checkpoint, first.env);
    test::StraightRun resumed1 = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    std::string err;
    CHECK(race::exact_install_suspended_race(*resumed1.field, std::move(box1.race), box1.record,
                                             box1.context.player_entry_index, &err));
    constexpr u32 kMiddle = 60, kSuffix = 60;
    for (u32 k = 0; k < kMiddle; ++k) {
        first.live.step(first.input);
        resumed1.step(first.input);
    }
    CHECK(ex::race_hash(*race::exact_race_of(*first.live.field)) == ex::race_hash(*race::exact_race_of(*resumed1.field)));

    CHECK(race::exact_report_hit(*first.live.field, 0, 2));
    CHECK(race::exact_report_hit(*resumed1.field, 0, 2));
    std::shared_ptr<const ex::RaceRecord> prefix2 = race::exact_recording(*resumed1.field);
    race::suspend::WriteMetadata meta2 = first.meta;
    meta2.identity = environment(first.fx, *prefix2).identity;
    const Bytes checkpoint2 = race::suspend::write_checkpoint(*race::exact_race_of(*resumed1.field), *prefix2, meta2);
    race::suspend::Environment env2 = environment(first.fx, *prefix2);
    race::suspend::RestoredCheckpoint box2 = race::suspend::restore_checkpoint(checkpoint2, env2);
    test::StraightRun resumed2 = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    CHECK(race::exact_install_suspended_race(*resumed2.field, std::move(box2.race), box2.record,
                                             box2.context.player_entry_index, &err));

    bool same = true;
    for (u32 k = 0; k < kSuffix; ++k) {
        first.live.step(first.input);
        resumed1.step(first.input);
        resumed2.step(first.input);
        const u64 h = ex::race_hash(*race::exact_race_of(*first.live.field));
        same = same && h == ex::race_hash(*race::exact_race_of(*resumed1.field)) &&
               h == ex::race_hash(*race::exact_race_of(*resumed2.field));
    }
    CHECK(same);
    CHECK(same_encoded_state(*race::exact_race_of(*first.live.field), *race::exact_race_of(*resumed2.field), 120 + kMiddle + kSuffix));
    CHECK(race::exact_recording(*resumed2.field)->serialize() == race::exact_recording(*first.live.field)->serialize());
}

TEST(suspend_live_countdown_boundary_shell) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    LiveMachineCheckpoint c = live_machine_checkpoint(30);
    CHECK(c.live.field != nullptr && !c.checkpoint.empty());
    if (!c.live.field || c.checkpoint.empty()) return;
    CHECK(race::exact_race_of(*c.live.field)->start_count() > 0);
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(c.checkpoint, c.env);
    test::StraightRun resumed = test::straight_run(*test::any_region_disc(), *database(), "r34_gtr_v_99");
    std::string err;
    CHECK(race::exact_install_suspended_race(*resumed.field, std::move(box.race), box.record,
                                             box.context.player_entry_index, &err));
    CHECK(resumed.field->race_time() == c.live.field->race_time());
    CHECK(race::exact_race_of(*resumed.field)->start_count() == race::exact_race_of(*c.live.field)->start_count());
    for (u32 k = 0; k < 20; ++k) {
        c.live.step(c.input);
        resumed.step(c.input);
        CHECK(ex::race_hash(*race::exact_race_of(*c.live.field)) == ex::race_hash(*race::exact_race_of(*resumed.field)));
        CHECK(resumed.field->race_time() == c.live.field->race_time());
    }
}

TEST(suspend_live_single_race_production_shape) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    data::CarDatabase& db = *database();
    const data::Event* ev = db.event("Gsunday_e_0001");
    CHECK(ev != nullptr);
    if (!ev) return;
    std::optional<Bytes> file = course_file(ev->course);
    CHECK(file.has_value());
    if (!file) return;
    Vfs vfs(&test::any_region_disc()->volume());
    std::unique_ptr<race::RaceTrack> track = race::make_track(vfs, *file, ev->course);
    race::FieldConfig cfg;
    cfg.event = "Gsunday_e_0001";
    cfg.max_opponents = std::max(0, std::min(int(ev->cars_in_race) - 1, 5));
    cfg.exact.data = program();
    cfg.exact.course_file = std::make_shared<const Bytes>(*file);
    cfg.exact.course = ev->course;
    cfg.exact.kind = ex::Conductor::SinglePlayer;
    cfg.exact.laps = ev->laps;
    cfg.exact.player.car = {"r34_gtr_v_99"};
    std::string err;
    std::unique_ptr<race::RaceField> live = race::RaceField::create(*track, db, cfg, &err);
    CHECK(live != nullptr);
    if (!live) return;
    const ex::ExactRace* lr = race::exact_race_of(*live);
    constexpr u32 kCheckpoint = 360, kSuffix = 180;
    for (u32 k = 0; k < kCheckpoint; ++k)
        live->player().step(inputs_of(line_driver(lr->cars()[0], lr->course())), 1.0 / 60.0);
    CHECK(race::exact_suspendable(*live));
    std::shared_ptr<const ex::RaceRecord> prefix = race::exact_recording(*live);
    race::suspend::WriteMetadata meta;
    DirectFixture fx = machine_test_fixture(); // only the metadata environment shape differs; identity fingerprints come from the record
    meta.identity = environment(fx, *prefix).identity;
    meta.player_car_label = "r34_gtr_v_99";
    meta.player_entry_index = 0;
    meta.event_label = cfg.event;
    meta.course_content_fingerprint = lr->course().file_hash;
    meta.creation_reason = 3;
    const Bytes checkpoint = race::suspend::write_checkpoint(*lr, *prefix, meta);
    std::vector<sim::ControlInputs> inputs;
    std::vector<u64> hashes;
    for (u32 k = 0; k < kSuffix; ++k) {
        inputs.push_back(inputs_of(line_driver(lr->cars()[0], lr->course())));
        live->player().step(inputs.back(), 1.0 / 60.0);
        hashes.push_back(ex::race_hash(*lr));
    }

    // Restore with the real course/database environment, not the machine-test fixture used for identity convenience above.
    race::suspend::Environment env;
    env.program = program();
    env.db = &db;
    env.course = ex::RaceCourse::load(*file, *program());
    env.identity = meta.identity;
    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
    race::FieldConfig shell_cfg = cfg;
    shell_cfg.exact.suspended_shell = std::make_shared<ex::RaceRecord>(box.record);
    std::unique_ptr<race::RaceField> resumed = race::RaceField::create(*track, db, shell_cfg, &err);
    CHECK(resumed != nullptr);
    if (!resumed) return;
    CHECK(race::exact_install_suspended_race(*resumed, std::move(box.race), box.record, box.context.player_entry_index, &err));
    const ex::ExactRace* rr = race::exact_race_of(*resumed);
    bool same = true;
    for (u32 k = 0; k < kSuffix; ++k) {
        resumed->player().step(inputs[k], 1.0 / 60.0);
        same = same && ex::race_hash(*rr) == hashes[k];
    }
    CHECK(same);
    CHECK(same_encoded_state(*lr, *rr, kCheckpoint + kSuffix));
    CHECK(race::exact_recording(*resumed)->serialize() == race::exact_recording(*live)->serialize());
}

TEST(suspend_live_free_run_recorders_shell_handoff) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");

    // Seed a visit whose best lap is already the ghost, as a prior run of the same visit leaves it.
    DirectFixture firstfx = free_run_fixture();
    CHECK(firstfx.course != nullptr);
    if (!firstfx.course) return;
    ex::ExactRace first(firstfx.setup);
    bool ghost = false;
    for (u32 t = 0; t < 20000 && !ghost; ++t) {
        std::vector<ex::PadFrame> frames(size_t(first.size()), ex::PadFrame{});
        frames[0] = line_driver(first.cars()[0], first.course());
        first.step(frames);
        for (const ex::RecorderEvent& e : first.flow().recorder) ghost = ghost || e.kind == ex::RecorderEvent::ghost;
    }
    CHECK(ghost && first.recorders() != nullptr);
    if (!ghost || !first.recorders()) return;
    ex::SoloRecorders seeded = *first.recorders();
    seeded.end();
    CHECK(!seeded.ghost_empty && seeded.best_time() != ex::kNoTime);
    // A lap-start fraction near the end of a step is a valid recorder state and makes the ghost restart owe it one
    // extra step here, exercising the live nested-pad recording path deterministically.
    seeded.snapshot[0].frac = ex::F(0.99f);
    auto live_visit = std::make_shared<ex::SoloRecorders>(seeded);
    auto resumed_visit = std::make_shared<ex::SoloRecorders>(seeded);

    data::CarDatabase& db = *database();
    const data::Event* ev = db.event("AT040001");
    std::optional<Bytes> file = ev ? course_file(ev->course) : std::nullopt;
    CHECK(file.has_value());
    if (!file) return;
    Vfs vfs(&test::any_region_disc()->volume());
    std::unique_ptr<race::RaceTrack> track = race::make_track(vfs, *file, ev->course);
    race::FieldConfig cfg;
    cfg.event = "AT040001";
    cfg.exact.data = program();
    cfg.exact.course_file = std::make_shared<const Bytes>(*file);
    cfg.exact.course = ev->course;
    cfg.exact.kind = ex::Conductor::FreeRun;
    cfg.exact.player.car = {"r34_gtr_v_99"};
    cfg.exact.free_run = live_visit;
    std::string err;
    std::unique_ptr<race::RaceField> live = race::RaceField::create(*track, db, cfg, &err);
    CHECK(live != nullptr);
    if (!live) return;
    const ex::ExactRace* lr = race::exact_race_of(*live);

    constexpr u32 kMaxSteps = 15000, kSuffix = 180;
    int ghost_restarts = 0, steps_since_restart = 0;
    bool checkpointed = false, saw_driven_ghost = false, saw_extra_nested_step = false;
    double checkpoint_race_time = 0, checkpoint_race_distance = 0;
    float checkpoint_lap_progress = 0;
    int checkpoint_laps_completed = 0;
    bool checkpoint_lap_started = false;
    sim::VehicleState checkpoint_state;
    race::CarDisplay checkpoint_display;
    Bytes checkpoint;
    race::suspend::Environment env;
    std::vector<sim::ControlInputs> inputs;
    std::vector<u64> hashes;
    for (u32 t = 0; t < kMaxSteps && (!checkpointed || hashes.size() < kSuffix); ++t) {
        sim::ControlInputs in = inputs_of(line_driver(lr->cars()[0], lr->course()));
        if (checkpointed) inputs.push_back(in);
        live->player().step(in, 1.0 / 60.0);
        if (checkpointed) hashes.push_back(ex::race_hash(*lr));
        bool restarted_now = false;
        for (const ex::RecorderEvent& e : lr->flow().recorder)
            if (e.kind == ex::RecorderEvent::ghost_restart) restarted_now = true, saw_extra_nested_step = saw_extra_nested_step || e.extra;
        if (restarted_now) ++ghost_restarts, steps_since_restart = 0;
        else if (ghost_restarts > 0) ++steps_since_restart;
        const bool driven = ghost_restarts > 0 && lr->cars()[1].speed.host() > 5.0f && lr->cars()[1].throttle_pedal.host() > 0.1f;
        saw_driven_ghost = saw_driven_ghost || driven;
        if (!checkpointed && ghost_restarts > 0 && steps_since_restart >= 90 && driven) {
            checkpointed = true;
            std::shared_ptr<const ex::RaceRecord> prefix = race::exact_recording(*live);
            DirectFixture fx = free_run_fixture();
            race::suspend::WriteMetadata meta;
            meta.identity = environment(fx, *prefix).identity;
            meta.player_car_label = "r34_gtr_v_99";
            meta.player_entry_index = 0;
            meta.event_label = "AT040001";
            meta.course_content_fingerprint = lr->course().file_hash;
            meta.creation_reason = 3;
            checkpoint = race::suspend::write_checkpoint(*lr, *prefix, meta);
            checkpoint_race_time = live->race_time();
            checkpoint_state = live->player().state();
            CHECK(race::exact_car_display(*live, 0, 1.0f, checkpoint_display));
            if (const race::LapSource* laps = race::exact_lap_source(*live)) {
                checkpoint_laps_completed = laps->laps_completed(), checkpoint_lap_started = laps->lap_started();
                checkpoint_lap_progress = laps->lap_progress(), checkpoint_race_distance = laps->race_distance();
            }
            env = environment(fx, *prefix);
        }
    }
    CHECK(ghost_restarts > 0 && saw_driven_ghost);
    CHECK(checkpointed && !checkpoint.empty() && hashes.size() == kSuffix);
    if (!checkpointed || checkpoint.empty() || hashes.size() != kSuffix) return;

    race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
    race::FieldConfig rcfg = cfg;
    rcfg.exact.free_run = resumed_visit;
    rcfg.exact.suspended_shell = std::make_shared<ex::RaceRecord>(box.record);
    std::unique_ptr<race::RaceField> resumed = race::RaceField::create(*track, db, rcfg, &err);
    CHECK(resumed != nullptr);
    if (!resumed) return;
    CHECK(race::exact_install_suspended_race(*resumed, std::move(box.race), box.record, box.context.player_entry_index, &err));
    const ex::ExactRace* rr = race::exact_race_of(*resumed);

    CHECK(resumed->race_time() == checkpoint_race_time);
    CHECK(resumed->last_crossings().empty());
    race::CarDisplay d0, d1;
    CHECK(race::exact_car_display(*resumed, 0, 0.0f, d0));
    CHECK(race::exact_car_display(*resumed, 0, 1.0f, d1));
    CHECK(d0.speed_kmh == d1.speed_kmh && d0.rpm == d1.rpm && d0.gear == d1.gear && d0.steer == d1.steer);
    CHECK(d1.speed_kmh == checkpoint_display.speed_kmh && d1.rpm == checkpoint_display.rpm);
    CHECK(d1.gear == checkpoint_display.gear && d1.steer == checkpoint_display.steer);
    const sim::VehicleState& shell_state = resumed->player().state();
    CHECK(shell_state.position.x == checkpoint_state.position.x && shell_state.position.y == checkpoint_state.position.y &&
          shell_state.position.z == checkpoint_state.position.z);
    CHECK(shell_state.engine_rpm == checkpoint_state.engine_rpm && shell_state.gear == checkpoint_state.gear &&
          shell_state.speed_kmh == checkpoint_state.speed_kmh);
    if (const race::LapSource* laps = race::exact_lap_source(*resumed)) {
        CHECK(laps->laps_completed() == checkpoint_laps_completed && laps->lap_started() == checkpoint_lap_started);
        CHECK(laps->lap_progress() == checkpoint_lap_progress && laps->race_distance() == checkpoint_race_distance);
    }

    bool same = true;
    for (u32 k = 0; k < kSuffix; ++k) {
        resumed->player().step(inputs[k], 1.0 / 60.0);
        same = same && ex::race_hash(*rr) == hashes[k];
    }
    CHECK(same);
    CHECK(same_encoded_state(*lr, *rr, box.context.checkpoint_tick + kSuffix));
    std::shared_ptr<const ex::RaceRecord> live_rec = race::exact_recording(*live);
    std::shared_ptr<const ex::RaceRecord> resumed_rec = race::exact_recording(*resumed);
    if (saw_extra_nested_step) CHECK(!live_rec->nested.empty());
    CHECK(live_rec->nested.size() == resumed_rec->nested.size());
    std::printf("  live free run suspend: restarts %d, extra nested step %s, nested entries %zu\n",
                ghost_restarts, saw_extra_nested_step ? "yes" : "no", live_rec->nested.size());
    CHECK(resumed_rec->serialize() == live_rec->serialize());

    live.reset();
    resumed.reset();
    CHECK(live_visit->pool0 == resumed_visit->pool0);
    CHECK(live_visit->pool1 == resumed_visit->pool1);
    CHECK(live_visit->ghost_empty == resumed_visit->ghost_empty);
    CHECK(live_visit->best_time() == resumed_visit->best_time());
    auto same_manager = [](const ex::ControlManager& a, const ex::ControlManager& b) {
        return a.mode == b.mode && a.playing == b.playing && a.pool == b.pool && a.store == b.store && a.index == b.index &&
               a.used == b.used && a.rec.ptr == b.rec.ptr && a.rec.count == b.rec.count && a.rec.done == b.rec.done &&
               a.rec.written == b.rec.written && a.rec.run == b.rec.run;
    };
    CHECK(same_manager(live_visit->player, resumed_visit->player));
    CHECK(same_manager(live_visit->ghost, resumed_visit->ghost));
    CHECK(same_manager(live_visit->lap, resumed_visit->lap));
    CHECK(same_manager(live_visit->best, resumed_visit->best));
}

TEST(suspend_exact_license_and_free_practice_forward) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    for (ex::Conductor kind : {ex::Conductor::License, ex::Conductor::FreePractice}) {
        DirectFixture fx = kind == ex::Conductor::License ? license_fixture() : free_practice_fixture();
        CHECK(fx.course != nullptr);
        if (!fx.course) continue;
        ex::ExactRace race(fx.setup);
        ex::RaceRecord live = ex::RaceRecord::of(fx.setup, fx.course_label);
        live.data = race::exact_data_fingerprint(fixture_db(fx), fx.setup.entries, fx.course_bytes, fx.course);
        ex::RaceChange start{0, ex::RaceChange::StartCountdown};
        ex::apply_change(race, start);
        live.add_change(start);
        constexpr u32 kCheckpoint = 420, kSuffix = 120;
        std::vector<std::vector<ex::PadFrame>> future;
        std::vector<u64> future_hashes;
        ex::RaceRecord prefix;
        Bytes checkpoint;
        u64 checkpoint_hash = 0;
        for (u32 t = 0; t < kCheckpoint + kSuffix; ++t) {
            std::vector<ex::PadFrame> frames(size_t(race.size()), ex::PadFrame{});
            frames[0] = line_driver(race.cars()[0], race.course());
            live.add_frame(frames);
            race.step(frames);
            if (t + 1 == kCheckpoint) {
                checkpoint_hash = ex::race_hash(race);
                prefix = live;
                prefix.final_hash = checkpoint_hash;
                race::suspend::WriteMetadata meta;
                meta.identity = environment(fx, prefix).identity;
                meta.player_car_label = fx.car_label;
                meta.player_entry_index = 0;
                meta.event_label = kind == ex::Conductor::License ? "L0A0001" : "Gsunday_e_0001";
                meta.course_content_fingerprint = fx.course->file_hash;
                meta.creation_reason = 3;
                checkpoint = race::suspend::write_checkpoint(race, prefix, meta);
            } else if (t + 1 > kCheckpoint) {
                future.push_back(frames);
                future_hashes.push_back(ex::race_hash(race));
            }
        }
        CHECK(!checkpoint.empty() && future.size() == kSuffix);
        if (checkpoint.empty() || future.size() != kSuffix) continue;
        race::suspend::Environment env = environment(fx, prefix);
        race::suspend::RestoredCheckpoint box = race::suspend::restore_checkpoint(checkpoint, env);
        CHECK(box.record.kind == kind && box.context.conductor == u8(kind));
        const char* label = kind == ex::Conductor::License ? "license" : "free-practice";
        CHECK(prove_checkpoint_forward(fx, prefix, checkpoint, checkpoint_hash, kCheckpoint, future, future_hashes, &race, label));
    }
}

TEST(suspend_exact_measurement) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    std::vector<MeasurementCase> cases;
    {
        CheckpointRun machine = run_machine_test_checkpoint(600);
        CHECK(!machine.checkpoint.empty());
        if (machine.checkpoint.empty()) return;
        MeasurementCase c;
        c.label = "machine-test";
        c.fx = std::move(machine.fx);
        c.record = std::move(machine.record);
        c.checkpoint = std::move(machine.checkpoint);
        cases.push_back(std::move(c));
    }
    cases.push_back(single_measurement_case());
    cases.push_back(free_measurement_case());
#ifdef NDEBUG
    std::printf("  SUSPEND_MEASURE build optimized\n");
#else
    std::printf("  SUSPEND_MEASURE build debug\n");
#endif
    std::printf("  SUSPEND_MEASURE restore_ms = container parse + metadata/record/snapshot validation + exact-race construct/install + race_hash verify; gsnp_parse_ms = detached snapshot decode\n");
    std::printf("  SUSPEND_MEASURE workload compressed snapshot encode_ms restore_ms gsnp_parse_ms file_write_ms file_read_ms prefix_ms suffix60_ms suffix300_ms suffix600_ms\n");
    for (const MeasurementCase& c : cases) {
        CHECK(!c.checkpoint.empty());
        if (c.checkpoint.empty()) continue;
        const CheckpointMeasurement m = measure_checkpoint(c);
        std::printf("  SUSPEND_MEASURE %s %zu %zu %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
                    c.label.c_str(), m.compressed, m.snapshot, m.encode, m.restore, m.snapshot_parse,
                    m.file_write, m.file_read, m.prefix, m.suffix60, m.suffix300, m.suffix600);
        std::printf("  SUSPEND_RESTORE_BUDGET %s validate_restore_ms %.3f budget_ms 2000 margin_ms %.3f\n",
                    c.label.c_str(), m.restore, 2000.0 - m.restore);
    }

    const MeasurementCase& machine = cases.front();
    const bool full = std::getenv("GT3R_SUSPEND_BENCH") && std::string(std::getenv("GT3R_SUSPEND_BENCH")) == "full";
    std::vector<u32> lengths{36000, 216000};
    if (full) lengths.insert(lengths.end(), {1728000, 5184000});
    std::printf("  SUSPEND_MEASURE synthetic workload frames record_raw record_zlib checkpoint_total\n");
    for (u32 frames : lengths) {
        const Bytes rec = synthetic_record_bytes(machine.fx, frames);
        Bytes box = replace_chunk(machine.checkpoint, ex::suspend::tag("GRCP"), rec);
        std::printf("  SUSPEND_MEASURE machine-prefix %u %zu %zu %zu\n",
                    frames, rec.size(), deflate_zlib(rec, 6).size(), box.size());
    }
    const MeasurementCase& single = cases[1];
    const MeasurementCase& free_case = cases[2];
    for (u32 frames : lengths) {
        const Bytes rec = synthetic_record_bytes(single.fx, frames);
        Bytes box = replace_chunk(single.checkpoint, ex::suspend::tag("GRCP"), rec);
        std::printf("  SUSPEND_MEASURE sixcar-prefix %u %zu %zu %zu\n",
                    frames, rec.size(), deflate_zlib(rec, 6).size(), box.size());
    }

    // The codecs compared: one-shot compression of the canonical GRCP payload. Decode is the
    // exact-size bounded container operation; writer determinism is checked by repeating one encode.
    std::printf("  SUSPEND_CODEC workload frames codec level compressed encode_ms decode_ms deterministic\n");
    auto codec_case = [&](const char* workload, const DirectFixture& fx, u32 frames) {
        const Bytes rec = synthetic_record_bytes(fx, frames);
        auto run = [&](const char* codec, int level, bool zstd) {
            const auto t0 = std::chrono::steady_clock::now();
            const Bytes packed = zstd ? deflate_zstd(rec, level) : deflate_zlib(rec, level);
            const auto t1 = std::chrono::steady_clock::now();
            const Bytes unpacked = zstd ? inflate_zstd(packed, rec.size()) : inflate_zlib(packed, rec.size());
            const auto t2 = std::chrono::steady_clock::now();
            CHECK(unpacked == rec);
            const Bytes repeat = zstd ? deflate_zstd(rec, level) : deflate_zlib(rec, level);
            std::printf("  SUSPEND_CODEC %s %u %s %d %zu %.3f %.3f %s\n", workload, frames, codec, level, packed.size(),
                        std::chrono::duration<double, std::milli>(t1 - t0).count(),
                        std::chrono::duration<double, std::milli>(t2 - t1).count(), repeat == packed ? "yes" : "no");
        };
        run("zlib", 1, false);
        run("zlib", 6, false);
        run("zstd", 1, true);
        run("zstd", 3, true);
        if (full) run("zstd", 6, true);
    };
    for (u32 frames : lengths) {
        codec_case("machine-prefix", machine.fx, frames);
        codec_case("sixcar-prefix", single.fx, frames);
        codec_case("free-run-prefix", free_case.fx, frames);
    }
}

TEST(suspend_exact_background_reason_level1_roundtrip) {
    if (!database() || !program()) SKIP("needs GT3R_DISC");
    LiveMachineCheckpoint live = live_machine_checkpoint(120);
    CHECK(live.prefix != nullptr && !live.checkpoint.empty());
    if (!live.prefix || live.checkpoint.empty()) return;
    // The mobile background shape: creation_reason 2, zlib level 1. Restore is level-agnostic and
    // the checkpoint keeps the background origin/reason through the strict round trip.
    race::suspend::WriteMetadata meta = live.meta;
    meta.creation_reason = 2;
    meta.compression_codec = sim::exact::suspend::Compression::Zlib;
    meta.compression_level = 1;
    meta.resume.origin = 2;
    const Bytes box = race::suspend::write_checkpoint(*race::exact_race_of(*live.live.field), *live.prefix, meta);
    race::suspend::RestoredCheckpoint restored = race::suspend::restore_checkpoint(box, live.env);
    CHECK(restored.race != nullptr);
    if (!restored.race) return;
    CHECK(ex::race_hash(*restored.race) == live.prefix->final_hash);
    CHECK(restored.context.creation_reason == 2);
    CHECK(restored.resume.origin == 2);
    CHECK(restored.context.checkpoint_tick == live.prefix->frames);
}
