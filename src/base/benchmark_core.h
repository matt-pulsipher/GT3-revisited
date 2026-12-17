#pragma once

// SDL/app-independent pieces of the deterministic replay benchmark: argument
// parsing and the completion rules that decide whether a run is valid. Kept in
// base/ so the correctness rules are unit-testable without the app screens.

#include "base/bytes.h"
#include "base/config.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::benchmark {

enum class SettingsProfile { Canonical, Inherit };
enum class MusicMode { Fixed, Off, Inherit };

struct RunConfig {
    std::string replay_path, output_path;
    size_t warmup_frames = 120;
    double timeout_s = 1800; // wall time from the first frame before the run ends as invalid; 0: none
    bool explicit_pace = false;
    std::string pace = "off";
    bool msaa_override = false, render_scale_override = false;
    std::string msaa, render_scale, renderer_override;
    SettingsProfile settings_profile = SettingsProfile::Canonical;
    MusicMode music_mode = MusicMode::Fixed;
};

bool benchmark_requested(const std::vector<std::string>& args);
// Nullopt when there is no --benchmark. On a malformed benchmark request,
// returns nullopt and sets `error`.
std::optional<RunConfig> parse_run_config(const std::vector<std::string>& args, std::string* error);
const char* settings_profile_name(SettingsProfile profile);
const char* music_mode_name(MusicMode mode);
// The documented fixed benchmark workload, written to the process's in-memory
// configuration only. Command-line renderer overrides are reapplied by the app.
void apply_canonical_profile(IniDocument& config, MusicMode music);

struct ReplayFacts {
    std::string course, car;
    u32 input_frames = 0;
    u32 exact_record_frames = 0;
    double tick_hz = 0;
    u64 program_fingerprint = 0;
    u64 data_fingerprint = 0;
    u64 final_hash = 0;
};

struct ReplaySettingsFacts {
    int mode = 0;
    int target[4] = {0, 2, 2, 0};
    int current_target = 0;
    int items = 0;
    bool bgm = true, se = true, split = true;
    double level = 0.1;
    bool music_cuts = false;
};

struct MusicFacts {
    struct ObservedSong {
        std::string song, title, artist;
        bool custom = false;
    };
    std::string mode = "inherit";
    std::string file, source, id, title, artist, observed_song;
    std::string music_source, music_mix;
    std::vector<ObservedSong> observed_songs;
    bool observed_songs_truncated = false;
    bool custom = false;
    bool pinned_playlist = false;
    bool observed_playing = false;
    bool write_suppressed = true;
};

struct CompletionInput {
    bool started = false;
    bool exact_match_known = false;
    bool exact_match = false;
    u32 input_frames = 0;
    u32 consumed_frames = 0;
    u32 exact_record_frames = 0;
    size_t samples = 0;
    size_t warmup_frames = 0;
    size_t measured_frames = 0;
    size_t measured_sim_ticks = 0;
    bool input_subsystems_disabled = false;
    bool input_filter_installed = false;
    bool render_scale_held = false;
    bool one_tick_per_frame = false;
    std::string error;
};

struct CompletionResult {
    bool valid = false;
    std::string error;
};

CompletionResult validate_completion(const CompletionInput& input);
std::string hex64(u64 value);

} // namespace gt3r::benchmark
