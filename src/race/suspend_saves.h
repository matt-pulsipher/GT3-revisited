#pragma once

// The suspended races on disk, as the player knows them: one saved by hand (the pause menu's Suspend & exit) and one the
// game saved itself as a phone put it in the background. They are kept apart, so a background save never replaces the
// player's own, and each disc has its own pair, like its saves. A run keeps its id through every suspend and resume
// (ResumeMetadata::run_id), so its saves can be told from another race's: the newest save of a run is the one to offer, and
// when the run ends all of its saves go. A save of a run still going is left alone, so a race interrupted by a crash or a
// flat battery can be resumed from the last one again.

#include "race/suspend_store.h"

#include <string>
#include <vector>

namespace gt3r::race::suspend {

enum class SaveKind { Manual, Background };

// The files of one save: `<user data>/suspend/[<disc key>/]race.gt3suspend`, or background.gt3suspend.
SlotPaths suspend_slot_paths(const std::string& user_data_dir, const std::string& disc_key, SaveKind kind);

struct SuspendedRun {
    SaveKind kind = SaveKind::Manual;
    SlotSource source = SlotSource::Main;
    CheckpointProbe probe; // structurally valid, with its launch
};

class SuspendSaves {
public:
    SuspendSaves(const std::string& user_data_dir, const std::string& disc_key, FileOps ops = host_file_ops());

    const CheckpointStore& store(SaveKind kind) const { return kind == SaveKind::Manual ? manual_ : background_; }
    // The races that can be offered, newest first: one per run (its newest save).
    std::vector<SuspendedRun> runs() const;
    // Whether the player's own save holds another race than `run_id` (0: any race), which a new one would replace.
    bool manual_holds_other(u64 run_id) const;
    // Removes a run's saves: it ended, or the player deleted it. Saves of other runs stay. True when none is left.
    bool remove_run(u64 run_id) const;
    // After a manual save of the run: its older background save goes.
    void remove_background_of(u64 run_id) const;
    // Changes whenever a file of either save does (its presence and time), without reading any.
    std::string stamp() const;

private:
    CheckpointStore manual_, background_;
};

// A new run's id: random, never 0.
u64 new_run_id();

} // namespace gt3r::race::suspend
