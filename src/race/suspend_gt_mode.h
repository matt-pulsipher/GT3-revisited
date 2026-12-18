#pragma once

// GT Mode launch/career shell support for suspend checkpoints. The exact checkpoint core stays
// mode-neutral; this module converts GLCH to and from menu requests and proves the scoped career
// delta against canonical save-text hashes before any live session is changed.

#include "game/gt_mode.h"
#include "menu/flow/game_hooks.h"
#include "sim/exact/suspend_chunks.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::race::suspend {

struct ShellState {
    bool pre_race_free_practice = false;
    std::vector<u32> practice_best, practice_entry_best;
    std::vector<int> practice_grid;
    bool license_best_valid = false;
    int license_best_medal = -1;
    double license_best_time = -1;
    std::optional<u32> shuffle_grid_seed;
    bool run_recorded = false, any_run_recorded = false;
};

sim::exact::suspend::LaunchMetadata launch_metadata_from_request(const menu::flow::GameRequest& r, const ShellState& shell);
menu::flow::GameRequest request_from_launch_metadata(const sim::exact::suspend::LaunchMetadata& v);

std::array<u8, 32> canonical_state_sha256(const game::GameState& state);
std::array<u8, 32> canonical_text_sha256(const std::string& text);

// Fills the career hashes/delta of `launch` from the running session and its save file. Returns false with `error`
// when the delta cannot reconstruct the live state exactly (including the nondeterministic no-save new-game case);
// capture must then be skipped. `read_save_file` reads the current save bytes through the ordinary save helpers.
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
