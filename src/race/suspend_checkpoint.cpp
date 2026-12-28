#include "race/suspend_checkpoint.h"

#include "game/data/car_database.h"

#include "race/suspend_paint.h"
#include "sim/course_collision.h"

#include "sim/exact/suspend_container.h"

#include <algorithm>
#include <utility>

namespace gt3r::race::suspend {
namespace {

namespace ex = sim::exact;

void need(bool ok, const std::string& message) {
    if (!ok) throw FormatError(message);
}

const ex::suspend::ReadChunk& one(const ex::suspend::Container& c, ex::suspend::ChunkTag tag) {
    unsigned count = 0;
    const ex::suspend::ReadChunk* out = nullptr;
    for (const auto& x : c.chunks)
        if (x.type == tag) ++count, out = &x;
    need(count == 1, "checkpoint chunk " + ex::suspend::tag_string(tag) + " must appear exactly once");
    return *out;
}

void check_identity(const xs::Identity& saved, const xs::Identity& now) {
    need(saved.tick_hz == now.tick_hz, "checkpoint tick rate does not match this environment");
    need(saved.disc_key == now.disc_key, "checkpoint belongs to another disc key");
    need(saved.disc_digest == now.disc_digest, "checkpoint belongs to another disc image");
    need(saved.disc_serial == now.disc_serial && saved.disc_version == now.disc_version, "checkpoint belongs to another disc release");
    need(saved.video_mode == now.video_mode && saved.region_key == now.region_key, "checkpoint disc video/region identity differs");
    need(saved.disc_modified == now.disc_modified, "checkpoint modified-disc flag differs");
    need(saved.program_fingerprint == now.program_fingerprint, "checkpoint exact-program fingerprint differs");
    need(saved.data_fingerprint == now.data_fingerprint, "checkpoint car/course data fingerprint differs");
    need(saved.program_ordinal == now.program_ordinal, "checkpoint exact-program rules differ");
    // The structural mod manifest is diagnostic in v1: consumed program/data/course fingerprints above are the hard gate.
}

std::shared_ptr<const ex::ProgramData> checkpoint_program(const Environment& env, const ex::RaceRecord& record) {
    auto d = record_program_data(env.program, record.program);
    need(d != nullptr, "checkpoint was recorded with another exact program");
    if (!(d->behaviour() == record.behaviour)) {
        need(d->can_behave(record.behaviour), "checkpoint exact-program behaviour is not supported here");
        auto copy = std::make_shared<ex::ProgramData>(*d);
        copy->set_behaviour(record.behaviour);
        d = copy;
    }
    return d;
}

void validate_record_shape(const ex::RaceRecord& r) {
    need(!r.entries.empty() && r.entries.size() <= ex::kMaxCars, "checkpoint race entry count out of range");
    need(r.pads.size() <= r.entries.size(), "checkpoint pad stream count exceeds entries");
    u32 last_change = 0;
    for (size_t k = 0; k < r.changes.size(); ++k) {
        need(k == 0 || r.changes[k].frame >= last_change, "checkpoint race changes out of frame order");
        last_change = r.changes[k].frame;
        need(r.changes[k].frame <= r.frames, "checkpoint race change beyond prefix end");
    }
    u32 last_nested = 0;
    for (size_t k = 0; k < r.nested.size(); ++k) {
        need(k == 0 || r.nested[k].frame >= last_nested, "checkpoint nested pads out of frame order");
        last_nested = r.nested[k].frame;
        need(r.nested[k].frame < r.frames, "checkpoint nested step beyond completed frames");
    }
}

void validate_collision_state(const ex::ExactRaceSnapshot& state, size_t wall_count) {
    for (size_t k = 0; k < state.bodies.size(); ++k) {
        const sim::collide::exact::Body& b = state.bodies[k];
        const std::string at = "snapshot collision body " + std::to_string(k) + " ";
        need(b.car == int(k), at + "car index mismatch");
        need(b.other >= 0 && b.other < int(state.bodies.size()), at + "other body out of range");
        need(b.hit_edge >= 0 && b.hit_edge < 8 && b.vertex >= 0 && b.vertex < 8 && b.wk >= 0 && b.wk < 8 && b.we >= 0 && b.we < 8,
             at + "hit feature out of range");
        need(b.wseg < 0 || size_t(b.wseg) < wall_count, at + "wall segment out of range");
        for (unsigned j = 0; j < 8; ++j) {
            const sim::collide::exact::Point& q = b.p[j];
            need((q.flags & ~u32(3)) == 0, at + "point flags out of range");
            need(q.wall < 0 || size_t(q.wall) < wall_count, at + "wall reference out of range");
            need(q.other >= 0 && q.other < int(state.bodies.size()), at + "point body reference out of range");
            need(q.edge >= 0 && q.edge < 8, at + "point edge reference out of range");
            if ((q.flags & 1) != 0) need(q.wall >= 0, at + "held wall point has no wall");
            if ((q.flags & 2) != 0) need(q.other != int(k), at + "held body point references itself");
            const sim::collide::exact::Edge& e = b.e[j];
            need(e.wall < 0 || size_t(e.wall) < wall_count, at + "edge wall reference out of range");
        }
    }
}

void validate_recorder_manager(const ex::ControlManager& m, bool later, const char* name) {
    const std::string at = std::string("snapshot recorder ") + name + " ";
    need(m.mode <= 2, at + "mode out of range");
    need(m.later == later, at + "store layout mismatch");
    if (m.pool < 0) {
        need(!m.rec.bound, at + "recorder bound without a pool");
        return;
    }
    need(m.pool <= 1, at + "pool out of range");
    const ex::ControlRecorder& r = m.rec;
    need(r.bound, at + "recorder not bound to its pool");
    need(r.base == r.block + 8, at + "stream base disagrees with block");
    need(u64(r.block) + 8 + r.capacity <= ex::kRecordPool, at + "block outside its pool");
    if (m.mode == 0) {
        need(r.block == 0 && r.capacity == ex::kRecordPool - 8, at + "whole-pool block mismatch");
    } else {
        need(m.store % ex::kRecordStore == 0 && m.store < ex::kRecordPool, at + "store offset out of range");
        need(r.block == m.store + ex::store_snapshot(later) && r.capacity == ex::store_block(later), at + "store block mismatch");
    }
    need(r.ptr >= r.base && r.ptr <= r.base + r.capacity, at + "stream cursor outside block");
    need(r.bits <= 8, at + "bit cursor out of range");
}

void validate_recorders(const ex::SoloRecorders& r) {
    need(r.pool0.size() == ex::kRecordPool && r.pool1.size() == ex::kRecordPool, "snapshot recorder pool size mismatch");
    validate_recorder_manager(r.player, r.later, "player");
    validate_recorder_manager(r.ghost, r.later, "ghost");
    validate_recorder_manager(r.lap, r.later, "lap");
    validate_recorder_manager(r.best, r.later, "best");
    const ex::ControlManager* managers[] = {&r.player, &r.ghost, &r.lap, &r.best};
    const char* names[] = {"player", "ghost", "lap", "best"};
    for (size_t a = 0; a < 4; ++a)
        for (size_t b = a + 1; b < 4; ++b) {
            const ex::ControlManager& x = *managers[a];
            const ex::ControlManager& y = *managers[b];
            need(x.mode == 0 || y.mode == 0 || x.pool != y.pool || x.store != y.store,
                 std::string("snapshot recorders ") + names[a] + "/" + names[b] + " share a store");
        }
}

void validate_detached_state(const ex::ExactRaceSnapshot& state, const ex::RaceRecord& record, size_t wall_count) {
    need(state.cars.size() == record.entries.size(), "snapshot/canonical car-count disagreement");
    need(state.stewards.size() == (record.behavior ? record.entries.size() : 0), "snapshot/canonical event disagreement");
    for (u8 posed : state.posed) need(posed == 0, "online/posed-car checkpoints are outside v1 restore scope");
    for (const auto& table : state.flow.logger) need(table.size() <= 20000, "snapshot logger table too large");
    if (state.recorders) {
        need(state.recorders->later == ex::later_store(record.behaviour), "snapshot recorder store layout disagrees with behaviour");
        validate_recorders(*state.recorders);
    }
    need(state.recorder_events_applied <= state.flow.recorder.size(), "snapshot recorder-event cursor beyond queue");
    validate_collision_state(state, wall_count);
}

void validate_derived_state(const ex::ExactRace& fresh, const ex::ExactRaceSnapshot& state) {
    const ex::ExactRaceSnapshot initial = ex::capture_exact_snapshot(fresh);
    need(initial.cars.size() == state.cars.size() && initial.bodies.size() == state.bodies.size(), "snapshot construction shape mismatch");
    for (size_t k = 0; k < state.cars.size(); ++k) {
        const ex::Car& a = initial.cars[k];
        const ex::Car& b = state.cars[k];
        need(a.ev.on == b.ev.on && a.ev.regen_torque.bits == b.ev.regen_torque.bits &&
             a.ev.regen_power.bits == b.ev.regen_power.bits, "snapshot electric-drive setup constants differ");
    }
    for (size_t k = 0; k < state.bodies.size(); ++k) {
        const sim::collide::exact::Body& a = initial.bodies[k];
        const sim::collide::exact::Body& b = state.bodies[k];
        need(a.im.bits == b.im.bits && a.ii.bits == b.ii.bits && a.mass.bits == b.mass.bits && a.radius.bits == b.radius.bits,
             "snapshot collision-body derived mass/radius differs");
        for (size_t j = 0; j < 8; ++j) {
            need(a.p[j].lx.bits == b.p[j].lx.bits && a.p[j].ly.bits == b.p[j].ly.bits &&
                 a.p[j].ux.bits == b.p[j].ux.bits && a.p[j].uy.bits == b.p[j].uy.bits,
                 "snapshot collision-point local geometry differs");
            const sim::collide::exact::Edge& ea = a.e[j];
            const sim::collide::exact::Edge& eb = b.e[j];
            need(ea.sx.bits == eb.sx.bits && ea.sy.bits == eb.sy.bits && ea.ex.bits == eb.ex.bits && ea.ey.bits == eb.ey.bits &&
                 ea.nx.bits == eb.nx.bits && ea.ny.bits == eb.ny.bits && ea.d.bits == eb.d.bits,
                 "snapshot collision-edge local geometry differs");
        }
    }
}

} // namespace

Bytes write_checkpoint(const ex::ExactRace& race, const ex::RaceRecord& record, const WriteMetadata& meta) {
    const u64 hash = ex::race_hash(race);
    need(record.frames != 0, "cannot checkpoint before the first completed exact-race tick");
    need(record.final_hash == hash, "canonical prefix final hash does not match the live race");
    need(!record.entries.empty() && record.entries.size() == size_t(race.size()), "canonical prefix entry count does not match race");
    validate_record_shape(record);

    const ex::ExactRaceSnapshot snapshot = ex::capture_exact_snapshot(race);
    const u32 features = ex::exact_snapshot_features(snapshot);
    need((features & xs::kFeatureLaterBuild) == 0, "later-build checkpoint state is outside GT3 v1 suspend scope");
    Bytes gsn = ex::encode_exact_snapshot(snapshot, record.frames, hash);
    need(gsn.size() <= ex::suspend::kMaxLargeChunkBytes, "exact snapshot payload too large");
    Bytes grc = record.serialize();
    need(grc.size() <= ex::suspend::kMaxLargeChunkBytes, "canonical input prefix too large");

    xs::Context ctx;
    ctx.checkpoint_tick = record.frames;
    ctx.race_clock = race.flow().clock;
    ctx.steps_per_second = u32(ex::steps_per_second(record.behaviour));
    ctx.conductor = u8(record.kind);
    ctx.course_category = record.course_category;
    ctx.course_label = record.course;
    ctx.course_content_fingerprint = meta.course_content_fingerprint;
    ctx.event_label = meta.event_label;
    ctx.event_record_fingerprint = meta.event_record_fingerprint;
    ctx.player_car_label = meta.player_car_label;
    ctx.player_entry_index = meta.player_entry_index;
    ctx.car_count = u32(record.entries.size());
    ctx.laps = record.laps;
    ctx.checkpoint_hash = hash;
    ctx.input_prefix_frame_count = record.frames;
    ctx.snapshot_tick = record.frames;
    ctx.creation_reason = meta.creation_reason;
    ctx.generation = meta.generation;
    ctx.feature_flags = features;

    xs::ResumeMetadata resume = meta.resume;
    if (resume.origin == 3) resume.origin = meta.creation_reason;
    // A vector initializer list would copy the prefix and snapshot out of its const elements.
    std::vector<xs::WriteChunk> chunks;
    chunks.reserve(9);
    chunks.push_back({xs::tag("GTID"),1,true,false,xs::encode_identity(meta.identity)});
    chunks.push_back({xs::tag("GCTX"),1,true,false,xs::encode_context(ctx)});
    chunks.push_back({xs::tag("GRCP"),1,true,true,std::move(grc)});
    chunks.push_back({xs::tag("GSNP"),1,true,true,std::move(gsn)});
    chunks.push_back({xs::tag("GRTX"),1,true,false,xs::encode_resume_metadata(resume)});
    if (meta.paint) {
        need(meta.paint->entries.size() == record.entries.size(), "checkpoint paint count does not match canonical entries");
        chunks.push_back({ex::suspend::tag("GPNT"),1,false,false,xs::encode_paint_metadata(*meta.paint)});
    }
    if (meta.launch) {
        // GLCH is mandatory by design: a reader that does not understand career context must reject the
        // checkpoint rather than silently resume it as a contextless arcade run.
        chunks.push_back({ex::suspend::tag("GLCH"),xs::launch_metadata_version(*meta.launch),true,false,
                          xs::encode_launch_metadata(*meta.launch)});
    }
    if (!meta.best_run.empty()) chunks.push_back({ex::suspend::tag("GBRN"),1,false,true,meta.best_run});
    if (!meta.ghost.empty()) chunks.push_back({ex::suspend::tag("GGHO"),1,false,true,meta.ghost});
    return ex::suspend::write_container(chunks, meta.compression_level, meta.compression_codec);
}

RestoredCheckpoint restore_checkpoint(ByteSpan file, const Environment& env) {
    need(env.program != nullptr, "checkpoint restore needs exact program data");
    need(env.db != nullptr, "checkpoint restore needs the car database");
    need(env.course != nullptr, "checkpoint restore needs the exact course");
    ex::suspend::Container box = ex::suspend::parse_container(file);
    for (const auto& chunk : box.chunks) {
        const bool known = chunk.type == ex::suspend::tag("GTID") || chunk.type == ex::suspend::tag("GCTX") ||
                           chunk.type == ex::suspend::tag("GRCP") || chunk.type == ex::suspend::tag("GSNP") ||
                           chunk.type == ex::suspend::tag("GRTX") || chunk.type == ex::suspend::tag("GLCH") ||
                           chunk.type == ex::suspend::tag("GPNT") || chunk.type == ex::suspend::tag("GBRN") ||
                           chunk.type == ex::suspend::tag("GGHO");
        if (chunk.mandatory) need(known, "unknown mandatory checkpoint chunk");
        if (known) need(chunk.version == 1 || (chunk.type == ex::suspend::tag("GLCH") && chunk.version == 2),
                        "unsupported checkpoint chunk schema");
    }
    const auto& gtid = one(box,ex::suspend::tag("GTID"));
    const auto& gctx = one(box,ex::suspend::tag("GCTX"));
    const auto& grcp = one(box,ex::suspend::tag("GRCP"));
    const auto& gsnp = one(box,ex::suspend::tag("GSNP"));
    const auto& grtx = one(box,ex::suspend::tag("GRTX"));

    RestoredCheckpoint out;
    out.identity = xs::parse_identity(gtid.payload);
    out.context = xs::parse_context(gctx.payload);
    out.paint = parse_paint_chunk(box, out.context.car_count);
    if (const xs::ReadChunk* glch = box.find(xs::tag("GLCH"))) out.launch = xs::parse_launch_metadata(glch->payload, glch->version);
    if (const xs::ReadChunk* run = box.find(xs::tag("GBRN"))) out.best_run = run->payload;
    if (const xs::ReadChunk* run = box.find(xs::tag("GGHO"))) out.ghost = run->payload;
    out.resume = xs::parse_resume_metadata(grtx.payload);
    out.record = ex::RaceRecord::parse(grcp.payload);
    out.snapshot = ex::parse_exact_snapshot(gsnp.payload);
    validate_record_shape(out.record);

    // The current consumed-data fingerprint is derived from the canonical entries and the loaded course here, not
    // supplied by the caller or copied from the checkpoint. Only after it is computed is identity compatibility checked.
    const u64 current_data_fp = exact_data_fingerprint(*env.db, out.record.entries, {}, env.course);
    xs::Identity current_identity = env.identity;
    current_identity.data_fingerprint = current_data_fp;
    check_identity(out.identity, current_identity);
    need(out.identity.program_fingerprint == out.record.program, "GTID/GRCP program fingerprint disagreement");
    need(out.identity.data_fingerprint == out.record.data, "GTID/GRCP data fingerprint disagreement");
    need(out.identity.tick_hz == u32(ex::steps_per_second(out.record.behaviour)), "GTID/GRCP tick-rate disagreement");
    need(out.identity.program_ordinal == u8(out.record.behaviour.rules), "GTID/GRCP program-rules disagreement");
    need(out.context.checkpoint_tick == out.context.input_prefix_frame_count &&
         out.context.checkpoint_tick == out.context.snapshot_tick, "checkpoint tick facts disagree");
    need(out.context.input_prefix_frame_count == out.record.frames, "GCTX/GRCP frame-count disagreement");
    need(out.context.snapshot_tick == out.snapshot.checkpoint_tick, "GCTX/GSNP tick disagreement");
    need(out.context.checkpoint_hash == out.record.final_hash, "GCTX/GRCP race-hash disagreement");
    need(out.context.checkpoint_hash == out.snapshot.race_hash, "GCTX/GSNP race-hash disagreement");
    need(out.context.steps_per_second == u32(ex::steps_per_second(out.record.behaviour)), "GCTX/GRCP rate disagreement");
    need(out.context.conductor == u8(out.record.kind), "GCTX/GRCP conductor disagreement");
    need(out.context.course_category == out.record.course_category, "GCTX/GRCP course-category disagreement");
    need(out.context.course_label == out.record.course, "GCTX/GRCP course-label disagreement");
    need(out.context.car_count == out.record.entries.size(), "GCTX/GRCP car-count disagreement");
    need(out.context.player_entry_index < out.context.car_count, "checkpoint player entry index out of range");
    need(out.context.player_entry_index < out.record.entries.size() && out.record.entries[out.context.player_entry_index].player,
         "checkpoint player entry index disagrees with canonical entries");
    need(out.context.laps == out.record.laps, "GCTX/GRCP laps disagreement");
    if (out.launch) {
        need((out.launch->phase == 1) == (out.record.kind == sim::exact::Conductor::FreePractice),
             "GLCH free-practice phase disagrees with exact conductor");
        // Facts GT Mode's requests name as the race does (the arcade's are the menus' own ids, a challenge's "tt01" or a car
        // page's entry: there the race itself decides).
        const bool gt = out.launch->mode.rfind("go_", 0) == 0;
        need(!gt || out.launch->course == out.context.course_label || out.launch->course.empty(), "GLCH/GCTX course disagreement");
        // Event facts are exact duplicates for event-bound career launches. GT free run is course-bound:
        // its menu request carries a race-code shell even though the exact race has no event record.
        if (gt && out.launch->mode != "go_free_run") {
            need(out.launch->event == out.context.event_label || out.launch->event.empty(), "GLCH/GCTX event disagreement");
            need(out.launch->race_code == out.context.event_label || out.launch->race_code.empty(), "GLCH/GCTX race-code disagreement");
        }
        if (!out.launch->opponents.empty() &&
            (out.record.kind == sim::exact::Conductor::SinglePlayer || out.record.kind == sim::exact::Conductor::FreePractice)) {
            std::vector<std::string> canonical;
            for (size_t i = 0; i < out.record.entries.size(); ++i) {
                if (i == out.context.player_entry_index) continue;
                canonical.push_back(env.db && i < out.record.entries.size() ? env.db->label(out.record.entries[i].eq.car) : std::string());
            }
            std::vector<std::string> launch_opponents;
            for (const std::string& label : out.launch->opponents) {
                const std::string base = env.db ? exact_base_car(*env.db, label) : std::string();
                launch_opponents.push_back(!base.empty() ? base : label);
            }
            std::sort(launch_opponents.begin(), launch_opponents.end());
            std::sort(canonical.begin(), canonical.end());
            need(launch_opponents == canonical, "GLCH/GRCP opponent-set disagreement");
        }
        if (gt && !out.launch->car.empty()) { // (a license test's request names the test's own car: its base car here)
            const std::string base = exact_base_car(*env.db, out.launch->car);
            need((base.empty() ? out.launch->car : base) == out.context.player_car_label, "GLCH/GCTX player-car disagreement");
        }
        need(out.launch->laps == 0 || out.launch->laps == out.context.laps, "GLCH/GCTX laps disagreement");
    }
    need(out.context.feature_flags == out.snapshot.feature_flags, "GCTX/GSNP feature disagreement");
    need((out.context.feature_flags & xs::kFeatureLaterBuild) == 0, "later-build checkpoint state is outside GT3 v1 suspend scope");
    need(out.context.course_content_fingerprint == env.course->file_hash, "checkpoint course content differs");
    need(out.snapshot.car_count == out.record.entries.size(), "GSNP/GRCP car-count disagreement");
    need(out.snapshot.state.kind == out.record.kind, "snapshot conductor disagrees with canonical setup");
    need(out.snapshot.state.category == out.record.course_category, "snapshot course category disagrees with canonical setup");
    need(out.snapshot.state.effects == out.record.effects, "snapshot effects flag disagrees with canonical setup");
    need(out.snapshot.state.section == out.record.section, "snapshot section flag disagrees with canonical setup");
    need(out.snapshot.state.ghost_car == out.record.ghost_car, "snapshot ghost car disagrees with canonical setup");
    need(out.snapshot.state.external_ghost == out.record.external_ghost, "snapshot external-ghost flag disagrees with canonical setup");

    std::shared_ptr<const ex::ProgramData> program = checkpoint_program(env, out.record);
    need(out.record.data == current_data_fp, "checkpoint car/course data fingerprint is not reproducible here");

    const size_t wall_count = env.course->collision ? env.course->collision->wall_count() : 0;
    validate_detached_state(out.snapshot.state, out.record, wall_count);
    ex::RaceSetup setup = out.record.setup(*program, *env.db, env.course);
    auto race = std::make_unique<ex::ExactRace>(setup);
    validate_derived_state(*race, out.snapshot.state);
    ex::install_exact_snapshot(*race, out.snapshot.state);
    need(ex::race_hash(*race) == out.context.checkpoint_hash, "snapshot does not reproduce the checkpoint race hash");
    out.race = std::move(race);
    return out;
}

u64 prefix_reconstruction_hash(const ex::RaceRecord& record, const Environment& env) {
    std::shared_ptr<const ex::ProgramData> program = checkpoint_program(env, record);
    ex::RaceSetup setup = record.setup(*program, *env.db, env.course);
    ex::ExactRace race(setup);
    ex::RacePlayback playback(&record);
    while (!playback.done()) playback.step(race);
    return ex::race_hash(race);
}

} // namespace gt3r::race::suspend
