#pragma once

// File lifecycle of one race-suspend slot (no UI; which slots there are: race/suspend_saves.h): temp/write/close/rename
// replacement, one backup, generation-based recovery, unreadable-file quarantine and removal. How a file is read is the
// probe's business, so another game on the engine keeps its own checkpoints the same way with a probe of its own.
// "Structurally valid" here means transport/chunk integrity plus the checkpoint envelope and GCTX facts needed for file
// decisions. It is not environment or exact-state validation: resuming still requires race/suspend_checkpoint.h's
// restore_checkpoint. This is deliberately not a general save-state API.

#include "base/bytes.h"
#include "sim/exact/suspend_chunks.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace gt3r::race::suspend {

namespace xs = sim::exact::suspend;

struct SlotPaths {
    std::string dir;
    std::string main;
    std::string backup;
    std::string temp;
};

// `<dir>/<name>[.bak/.tmp]`.
SlotPaths slot_paths(const std::string& dir, const std::string& name);

// Host-file operations as one seam, so lifecycle failure tests can inject deterministic write/copy/rename faults.
struct FileOps {
    std::function<bool(const std::string&)> make_dir;
    std::function<bool(const std::string&)> path_exists;
    std::function<std::optional<Bytes>(const std::string&)> read_file;
    std::function<bool(const std::string&, ByteSpan)> write_file;
    std::function<bool(const std::string&, const std::string&)> rename_file;
    std::function<bool(const std::string&, const std::string&)> copy_file;
    std::function<bool(const std::string&)> remove_file;
};
FileOps host_file_ops();

enum class CheckpointFileState { Missing, StructurallyValid, Invalid };

struct CheckpointProbe {
    CheckpointFileState state = CheckpointFileState::Missing;
    // GCTX metadata when it can be recovered, including from a file whose large payload later fails integrity validation.
    // An invalid file's generation may floor the next generation, but never makes that file a recovery candidate.
    std::optional<xs::Context> context;
    std::optional<xs::Identity> identity;
    std::optional<xs::ResumeMetadata> resume;
    std::optional<xs::LaunchMetadata> launch;
    std::string error;
};

// Structural probe only; see the file comment. Never throws for malformed checkpoint bytes.
CheckpointProbe probe_checkpoint_bytes(ByteSpan bytes);
using Probe = std::function<CheckpointProbe(ByteSpan)>;

enum class SlotSource { Main, Backup };

struct SlotScan {
    CheckpointProbe main;
    CheckpointProbe backup;
    // The newer structurally valid candidate, main on a tie; null when neither is structurally valid.
    std::optional<SlotSource> best() const;
};

struct RecoveredCheckpoint {
    Bytes bytes;
    SlotSource source = SlotSource::Main;
    xs::Context context;
};

class CheckpointStore {
public:
    explicit CheckpointStore(SlotPaths paths, FileOps ops = host_file_ops(), Probe probe = probe_checkpoint_bytes);

    const SlotPaths& paths() const { return paths_; }
    SlotScan scan() const;
    std::optional<u64> next_generation() const;
    static std::optional<u64> next_generation(const SlotScan& scan);

    // The newest structurally valid checkpoint bytes. Backup recovery is identified through source; the files are not
    // mutated merely because one is unreadable.
    std::optional<RecoveredCheckpoint> read(std::string* error = nullptr) const;

    // Replaces the slot with an already serialized candidate whose GCTX generation must equal next_generation().
    // Writes and closes `.tmp` first, preserves/quarantines evidence, copies main to `.bak` when main is the current
    // best candidate (a newer valid backup is already the retained previous checkpoint), renames over main and verifies
    // the replacement by reading it back. False means the failure is reported and the strongest available prior evidence
    // has been preserved; it does not imply the new checkpoint is usable.
    bool write(ByteSpan checkpoint, std::string* error = nullptr) const;

    // Empties the slot: the checkpoint, its backup and a temporary file left over. (Unreadable files set aside stay.) The
    // backup goes first, so an interrupted removal never leaves an older checkpoint to come back. False when a file stayed.
    bool remove(std::string* error = nullptr) const;

private:
    SlotPaths paths_;
    FileOps ops_;
    Probe probe_;
    mutable std::mutex mutex_;
};

} // namespace gt3r::race::suspend
