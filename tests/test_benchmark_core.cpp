#include "base/benchmark_core.h"
#include "test_framework.h"

#include <string>
#include <vector>

using namespace gt3r::benchmark;

static CompletionInput valid_input() {
    CompletionInput in;
    in.started = true;
    in.exact_match_known = true;
    in.exact_match = true;
    in.input_frames = in.consumed_frames = in.exact_record_frames = 100;
    in.samples = 100;
    in.warmup_frames = 10;
    in.measured_frames = in.measured_sim_ticks = 90;
    in.input_subsystems_disabled = true;
    in.input_filter_installed = true;
    in.render_scale_held = true;
    in.one_tick_per_frame = true;
    return in;
}

TEST(benchmark_core_parse_valid) {
    std::string error;
    std::optional<RunConfig> c = parse_run_config({"--benchmark", "in.gt3replay", "--benchmark-out", "out.json",
                                                   "--benchmark-warmup", "12", "--pace", "60"}, &error);
    CHECK(c.has_value() && error.empty());
    CHECK(c->replay_path == "in.gt3replay" && c->output_path == "out.json");
    CHECK(c->warmup_frames == 12 && c->explicit_pace && c->pace == "60");
    CHECK(c->settings_profile == SettingsProfile::Canonical && c->music_mode == MusicMode::Fixed);
}

TEST(benchmark_core_parse_modes) {
    std::string error;
    std::optional<RunConfig> c = parse_run_config({"--benchmark", "in", "--benchmark-out", "out",
                                                   "--benchmark-settings", "inherit", "--benchmark-music", "off"}, &error);
    CHECK(c.has_value() && c->settings_profile == SettingsProfile::Inherit && c->music_mode == MusicMode::Off);
    c = parse_run_config({"--benchmark", "in", "--benchmark-out", "out", "--benchmark-music", "inherit"}, &error);
    CHECK(c.has_value() && c->music_mode == MusicMode::Inherit);
}

TEST(benchmark_core_parse_absent_and_defaults) {
    std::string error = "unchanged";
    CHECK(!parse_run_config({"gt3r"}, &error).has_value() && error.empty());
    std::optional<RunConfig> c = parse_run_config({"--benchmark", "in", "--benchmark-out", "out"}, &error);
    CHECK(c.has_value() && c->warmup_frames == 120 && !c->explicit_pace && c->pace == "off");
    CHECK(c->timeout_s == 1800);
}

TEST(benchmark_core_parse_timeout) {
    std::string error;
    std::optional<RunConfig> c = parse_run_config({"--benchmark", "in", "--benchmark-out", "out", "--benchmark-timeout", "90.5"}, &error);
    CHECK(c.has_value() && c->timeout_s == 90.5);
    c = parse_run_config({"--benchmark", "in", "--benchmark-out", "out", "--benchmark-timeout", "0"}, &error);
    CHECK(c.has_value() && c->timeout_s == 0);
    for (const char* v : {"-1", "x", "5s", "nan"})
        CHECK(!parse_run_config({"--benchmark", "in", "--benchmark-out", "out", "--benchmark-timeout", v}, &error).has_value());
    CHECK(!parse_run_config({"--benchmark", "in", "--benchmark-out", "out", "--benchmark-timeout"}, &error).has_value());
}

TEST(benchmark_core_parse_rejects_missing_or_option_like_values) {
    const std::vector<std::vector<std::string>> bad = {
        {"--benchmark", "--benchmark-out", "out"},
        {"--benchmark", "in", "--benchmark-out", "--pace", "60"},
        {"--benchmark", "in", "--benchmark-out", "out", "--benchmark-warmup"},
        {"--benchmark", "in", "--benchmark-out", "out", "--benchmark-warmup", "x"},
        {"--benchmark", "same", "--benchmark-out", "same"},
        {"--benchmark", "in", "--benchmark-out", "out", "--pace"},
        {"--benchmark", "in", "--benchmark-out", "out", "--pace", "bogus"},
        {"--benchmark", "in", "--benchmark-out", "out", "--shot", "shot.png"},
        {"--benchmark", "in", "--benchmark-out", "out", "--screen", "race"},
        {"--benchmark", "in", "--benchmark-out", "out", "--browse", "gt3.vol"},
        {"--benchmark", "in", "--benchmark-out", "out", "--join", "CODE"},
        {"--benchmark", "in", "--benchmark-out", "out", "--benchmark-settings", "sometimes"},
        {"--benchmark", "in", "--benchmark-out", "out", "--benchmark-music", "random"},
    };
    for (const auto& args : bad) {
        std::string error;
        CHECK(!parse_run_config(args, &error).has_value() && !error.empty());
    }
}

TEST(benchmark_core_canonical_profile) {
    gt3r::IniDocument c = gt3r::IniDocument::parse("[video]\nrender_scale = 3.5\ndynamic_resolution = on\nframe_rate_target = 30\n"
                                       "[options]\nmusic_source = both\nreplay_bgm = off\n"
                                       "[music]\nnext_race = same\nrace_song = disc:123\n");
    apply_canonical_profile(c, MusicMode::Fixed);
    CHECK(c.get("video", "frame_rate_target").value_or("") == "unlimited");
    CHECK(c.get("video", "render_scale").value_or("") == "1.00");
    CHECK(c.get("video", "dynamic_resolution").value_or("") == "off");
    CHECK(c.get("video", "lighting_shading").value_or("") == "original");
    CHECK(c.get("video", "tire_spray").value_or("") == "original");
    CHECK(c.get("options", "music_source").value_or("") == "original");
    CHECK(c.get("options", "replay_mode").value_or("") == "0");
    CHECK(c.get("options", "replay_bgm").value_or("") == "on");
    CHECK(c.get("music", "next_race").value_or("missing") == "");

    c = gt3r::IniDocument::parse("[options]\nmusic_source = both\nmusic_mix = order\n[music]\nnext_race = same\nrace_song = disc:123\n");
    apply_canonical_profile(c, MusicMode::Inherit);
    CHECK(c.get("options", "music_source").value_or("") == "both");
    CHECK(c.get("music", "next_race").value_or("") == "same");
    CHECK(c.get("music", "race_song").value_or("") == "disc:123");

    c = gt3r::IniDocument::parse("[options]\nreplay_bgm = on\n");
    apply_canonical_profile(c, MusicMode::Off);
    CHECK(c.get("options", "replay_bgm").value_or("") == "off");
}

TEST(benchmark_core_validate_valid) {
    CompletionResult r = validate_completion(valid_input());
    CHECK(r.valid && r.error.empty());
}

TEST(benchmark_core_validate_exact_mismatch_has_error) {
    CompletionInput in = valid_input();
    in.exact_match = false;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("exact playback") != std::string::npos);
}

TEST(benchmark_core_validate_missing_exact_evidence) {
    CompletionInput in = valid_input();
    in.exact_match_known = false;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("end-state evidence") != std::string::npos);
}

TEST(benchmark_core_validate_length_mismatch) {
    for (int delta : {-1, 1}) {
        CompletionInput in = valid_input();
        in.input_frames = static_cast<gt3r::u32>(int(in.exact_record_frames) + delta);
        CompletionResult r = validate_completion(in);
        CHECK(!r.valid && r.error.find("lengths differ") != std::string::npos);
    }
}

TEST(benchmark_core_validate_never_started_and_no_measured_frames) {
    CompletionInput in = valid_input();
    in.started = false;
    CompletionResult never_started = validate_completion(in);
    CHECK(!never_started.valid && never_started.error.find("did not start") != std::string::npos);
    in = valid_input();
    in.input_frames = in.consumed_frames = in.exact_record_frames = 10;
    in.samples = in.warmup_frames = 10;
    in.measured_frames = in.measured_sim_ticks = 0;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("no frames") != std::string::npos);
}

TEST(benchmark_core_validate_rendered_tick_invariant) {
    CompletionInput in = valid_input();
    in.samples = in.consumed_frames + 1;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("rendered playback frames") != std::string::npos);
}

TEST(benchmark_core_validate_measured_tick_invariant) {
    CompletionInput in = valid_input();
    in.measured_sim_ticks = in.measured_frames + 1;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("one replay tick") != std::string::npos);
}

TEST(benchmark_core_validate_existing_failure_wins) {
    CompletionInput in = valid_input();
    in.error = "cannot load replay";
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error == "cannot load replay");
}

TEST(benchmark_core_validate_one_tick_per_frame_invariant) {
    CompletionInput in = valid_input();
    in.one_tick_per_frame = false;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("every rendered playback frame") != std::string::npos);
}

TEST(benchmark_core_validate_observed_input_and_scale_invariants) {
    CompletionInput in = valid_input();
    in.input_filter_installed = false;
    CHECK(!validate_completion(in).valid);
    in = valid_input();
    in.input_subsystems_disabled = false;
    CHECK(!validate_completion(in).valid);
    in = valid_input();
    in.render_scale_held = false;
    CompletionResult r = validate_completion(in);
    CHECK(!r.valid && r.error.find("render scale") != std::string::npos);
}
