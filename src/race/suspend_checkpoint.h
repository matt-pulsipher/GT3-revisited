#pragma once

// The suspend checkpoint core: canonical input prefix + explicit exact-race snapshot in one strict
// GT3SUSP1 container. This layer assembles metadata, validates duplicated facts and environment fingerprints, constructs
// a temporary race from the canonical setup, installs the snapshot and verifies its race hash before returning it. It is
// deliberately not a pause-menu, slot-lifecycle or general save-state API.

#include "race/exact_setup.h"
#include "sim/exact/exact_snapshot.h"
#include "sim/exact/race_record.h"
#include "sim/exact/suspend_chunks.h"
#include "sim/exact/suspend_container.h"

#include <memory>
#include <optional>

namespace gt3r::race::suspend {

namespace xs = sim::exact::suspend;

struct WriteMetadata {
    xs::Identity identity;
    std::string player_car_label;
    u32 player_entry_index = 0;
    std::string event_label;
    u64 event_record_fingerprint = 0;
    u64 course_content_fingerprint = 0;
    u8 creation_reason = 3; // 1 manual, 2 mobile background, 3 diagnostic/test
    u64 generation = 0;
    // Compressed chunks' frame codec and effort. Neither is semantic restore state: the container
    // records the codec but never the level, so mobile background captures may trade ratio for time
    // inside the lifecycle window while every reader stays level-agnostic.
    xs::Compression compression_codec = xs::Compression::Zlib;
    int compression_level = 6;
    xs::ResumeMetadata resume;
    // Optional GPNT presentation rows in canonical entry order. Absence writes an old-compatible v1 checkpoint.
    std::optional<xs::PaintMetadata> paint;
    // The GLCH launch/career shell (every suspend in the app writes one; mandatory for GT Mode's, whose
    // career it carries). Optional to write_checkpoint; a reader must understand it when present.
    std::optional<xs::LaunchMetadata> launch;
    // A solo visit's best run so far (a replay, race::Replay::serialize) and its ghost's run when that is another one (a race
    // record, RaceRecord::serialize): what the runs after this one race against. Optional GBRN and GGHO chunks; empty: none.
    Bytes best_run, ghost;
};

// Writes a checkpoint for `race` at a completed-tick boundary. `record` must be the canonical prefix through exactly
// that tick (its changes at frame T may be present but are not yet applied). Throws FormatError for inconsistent input.
Bytes write_checkpoint(const sim::exact::ExactRace& race, const sim::exact::RaceRecord& record, const WriteMetadata& meta);

struct Environment {
    // The open disc's exact program data (record_program_data resolves shared GT3-table variants), the car database and
    // the already loaded exact course. The identity is the current execution environment; app/git/platform/creation-time
    // fields are diagnostic and intentionally not compared. Its data_fingerprint field is not the restore oracle:
    // restore_checkpoint derives consumed data compatibility independently from the canonical entries and course.
    std::shared_ptr<const sim::exact::ProgramData> program;
    const data::CarDatabase* db = nullptr;
    std::shared_ptr<const sim::exact::RaceCourse> course;
    xs::Identity identity;
};

struct RestoredCheckpoint {
    xs::Identity identity;
    xs::Context context;
    xs::ResumeMetadata resume;
    std::optional<xs::PaintMetadata> paint;
    std::optional<xs::LaunchMetadata> launch;
    Bytes best_run, ghost; // WriteMetadata's, unparsed
    sim::exact::RaceRecord record;
    sim::exact::ExactSnapshotPackage snapshot;
    std::unique_ptr<sim::exact::ExactRace> race;
};

// Strictly parses and validates a checkpoint, then returns the restored exact race. No caller-owned race is mutated.
// Throws FormatError with a corruption/incompatibility message on failure.
RestoredCheckpoint restore_checkpoint(ByteSpan file, const Environment& env);

// Test/diagnostic helper: independently reconstruct the canonical prefix through its frame count and return its hash.
// Normal restore does not do this; it is the correctness baseline the tests compare with.
u64 prefix_reconstruction_hash(const sim::exact::RaceRecord& record, const Environment& env);

} // namespace gt3r::race::suspend
