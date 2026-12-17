#pragma once

// Deterministic replay benchmark (--benchmark, docs/dev/TESTING.md). The app
// owns one session; the race screen marks playback start/end, and the main
// loop feeds it wall-time frame samples.

#include "base/benchmark_core.h"
#include "base/frame_stats.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {
class App;

class BenchmarkSession {
public:
    using Config = benchmark::RunConfig;

    // Nullopt when the arguments have no --benchmark. Throws std::invalid_argument
    // for a malformed benchmark request.
    static std::optional<Config> parse(const std::vector<std::string>& args);
    explicit BenchmarkSession(Config c) : config_(std::move(c)) {}

    const Config& config() const { return config_; }
    bool playback_started() const { return started_; }
    bool complete() const { return complete_; }

    void note_input_lock(bool subsystems_disabled, bool filter_installed);
    void note_replay_settings(const benchmark::ReplaySettingsFacts& settings);
    void note_music_selection(const benchmark::MusicFacts& music);
    void note_music_observed(std::string song, std::string title, std::string artist, bool custom);
    void note_playback_start(const benchmark::ReplayFacts& facts);
    void note_sim_ticks(int ticks);
    void note_frame(std::uint64_t frame_start_ns, std::uint64_t frame_end_ns,
                    double frame_ms, double update_ms, double render_ms, double present_ms, float render_scale);
    void finish(std::optional<bool> exact_match, unsigned playback_frames, std::optional<u64> record_end_hash);
    void fail(std::string error);
    // Past --benchmark-timeout since the first frame, unfinished: fails the run. True when it did.
    bool check_timeout(std::uint64_t now_ns);
    // Whether the result write_result writes is valid (its "valid").
    bool valid() const;

    // Writes the schema-versioned result through a temporary file renamed over
    // the destination. False when the file cannot be installed.
    bool write_result(App& app) const;

private:
    std::pair<bool, std::string> verdict(const benchmark::FrameTimingSummary& sum) const;

    Config config_;
    benchmark::ReplayFacts replay_;
    benchmark::ReplaySettingsFacts replay_settings_;
    benchmark::MusicFacts music_;
    std::vector<benchmark::FrameTimingSample> samples_;
    std::string error_;
    unsigned playback_frames_ = 0;
    int pending_sim_ticks_ = 0;
    bool started_ = false, skip_start_frame_ = false, complete_ = false;
    bool exact_match_known_ = false, exact_match_ = false;
    bool input_subsystems_disabled_ = false, input_filter_installed_ = false;
    bool render_scale_seen_ = false, render_scale_held_ = true;
    float render_scale_first_ = 0, render_scale_last_ = 0, render_scale_min_ = 0, render_scale_max_ = 0;
    std::optional<u64> record_end_hash_;
    std::uint64_t first_frame_ns_ = 0;
};

} // namespace gt3r
