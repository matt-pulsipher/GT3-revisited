#pragma once

// The launch side of a suspended race: GLCH to and from the menus' requests, and for the races that belong to a game in
// progress (GT Mode's, and the arcade's in a garage car) the game's state at the suspend, proven against canonical save-text
// hashes before any live session is changed.

#include "game/gt_mode.h"
#include "menu/flow/game_hooks.h"
#include "sim/exact/suspend_chunks.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::race::suspend {

// What the race screen knows beyond the request.
struct ShellState {
    bool pre_race_free_practice = false;
    std::vector<u32> practice_best, practice_entry_best;
    std::vector<int> practice_grid;
    bool license_best_valid = false;
    int license_best_medal = -1;
    double license_best_time = -1;
    std::optional<u32> shuffle_grid_seed;
    bool run_recorded = false, any_run_recorded = false;
    std::vector<std::string> field_opponents; // the field's car labels (an arcade race's are drawn at its launch)
    std::vector<u32> field_colors;
    sim::EngineCondition run_condition; // what this run started with
    // The run so far as the screen counted it (LaunchMetadata::laps_ms and on).
    std::vector<double> lap_times; // s
    u32 lap_begin_step = 0, lap_steps = 0, best_lap_begin = 0, best_lap_end = 0;
    double clock = 0, license_start = 0, flying_go = -1, trip_m = 0;
    float top_speed_kmh = 0, hud_top_kmh = 0;
    std::vector<double> opponent_trips_m;
    // The visit's best run and its ghost (s, < 0: none); the runs themselves: WriteMetadata::best_run, ghost.
    double best_run_time = -1, ghost_time = -1;
    std::array<s32, 6> session_best_ms{-1, -1, -1, -1, -1, -1}; // LaunchMetadata::session_best_ms
};

// Whether a launch belongs to the game in progress: its resume then needs that game as it was (fill_career_capture,
// restore_career). Quick race never; an arcade race only in a garage car, whose mileage and wear come back.
bool career_launch(const menu::flow::GameRequest& r);

// Whether a suspended race can still be resumed with this saved game: it is the game the race was suspended in, whatever
// the arcade has added to it since (its progress, cups and records, other garage cars' mileage). Always for a race that
// belongs to no saved game.
bool career_unchanged(const sim::exact::suspend::LaunchMetadata& launch, const game::GameState& saved);

// Whether running this request would move the game on past the suspended race (never for a practice launch): anything of
// GT Mode's, an arcade race in the garage car it is driven with or the car GT Mode rode at the suspend, and an arcade free
// run on the course of a suspended GT Mode free run (one ranking for both).
bool moves_career_on(const sim::exact::suspend::LaunchMetadata& launch, const menu::flow::GameRequest& r);

sim::exact::suspend::LaunchMetadata launch_metadata_from_request(const menu::flow::GameRequest& r, const ShellState& shell);
ShellState shell_from_launch_metadata(const sim::exact::suspend::LaunchMetadata& v);
menu::flow::GameRequest request_from_launch_metadata(const sim::exact::suspend::LaunchMetadata& v);

// Fills the career hashes/delta of `launch` from the running session and its save file. Returns false with `error`
// when the delta cannot reconstruct the live state exactly (including the nondeterministic no-save new-game case);
// capture must then be skipped. The current save is read with game::read_save.
bool fill_career_capture(sim::exact::suspend::LaunchMetadata& launch, const menu::flow::GameRequest& request,
                         std::string* error);

// Validates the disk-save fingerprint, reconstructs the capture-time live state on temporary state, verifies its
// hash, and only then installs it in the running GT Mode session (creating the session through `read` when needed).
bool restore_career(const sim::exact::suspend::LaunchMetadata& launch,
                    const std::function<std::optional<Bytes>(const std::string&)>& read, std::string* error);

// Test-visible canonical delta helpers. `apply_career_delta` returns canonical save text after the scoped patch.
std::vector<std::string> capture_career_delta(const std::string& base_text, const std::string& live_text,
                                               int ride, const std::vector<std::string>& ranking_keys,
                                               const std::vector<int>& license_slots);
std::string apply_career_delta(const std::string& base_text, const std::vector<std::string>& delta_lines);

} // namespace gt3r::race::suspend
