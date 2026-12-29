#include "base/benchmark_core.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>

namespace gt3r::benchmark {

namespace {

bool option_value(const std::vector<std::string>& args, size_t i) {
    return i + 1 < args.size() && !args[i + 1].starts_with("--");
}

bool valid_pace(const std::string& value) {
    if (value == "off" || value == "display") return true;
    if (value.empty() || value.size() > 15) return false;
    char* end = nullptr;
    const double fps = std::strtod(value.c_str(), &end);
    return end == value.c_str() + value.size() && fps >= 1 && fps <= 1000;
}

} // namespace

bool benchmark_requested(const std::vector<std::string>& args) {
    for (const std::string& a : args)
        if (a == "--benchmark") return true;
    return false;
}

std::optional<RunConfig> parse_run_config(const std::vector<std::string>& args, std::string* error) {
    if (error) error->clear();
    if (!benchmark_requested(args)) return std::nullopt;
    for (const std::string& a : args) {
        const bool conflict = a == "--shot" || a == "--screen" || a == "--browse" || a == "--host" || a == "--join" ||
                              a.starts_with("gt3r://join/");
        if (conflict) {
            if (error) *error = "--benchmark cannot be combined with " + a;
            return std::nullopt;
        }
    }
    RunConfig c;
    bool bad = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const bool value = option_value(args, i);
        if (a == "--benchmark") {
            if (value) c.replay_path = args[++i];
            else bad = true;
        } else if (a == "--benchmark-out") {
            if (value) c.output_path = args[++i];
            else bad = true;
        } else if (a == "--benchmark-warmup") {
            if (value) {
                const std::string& s = args[++i];
                char* end = nullptr;
                errno = 0;
                const long n = std::strtol(s.c_str(), &end, 10);
                if (errno || end == s.c_str() || *end || n < 0) bad = true;
                else c.warmup_frames = static_cast<size_t>(n);
            } else {
                bad = true;
            }
        } else if (a == "--benchmark-timeout") {
            if (value) {
                const std::string& s = args[++i];
                char* end = nullptr;
                errno = 0;
                const double n = std::strtod(s.c_str(), &end);
                if (errno || end == s.c_str() || *end || !(n >= 0)) bad = true;
                else c.timeout_s = n;
            } else {
                bad = true;
            }
        } else if (a == "--benchmark-settings") {
            if (value) {
                const std::string& v = args[++i];
                if (v == "canonical") c.settings_profile = SettingsProfile::Canonical;
                else if (v == "inherit") c.settings_profile = SettingsProfile::Inherit;
                else bad = true;
            } else bad = true;
        } else if (a == "--benchmark-music") {
            if (value) {
                const std::string& v = args[++i];
                if (v == "fixed") c.music_mode = MusicMode::Fixed;
                else if (v == "off") c.music_mode = MusicMode::Off;
                else if (v == "inherit") c.music_mode = MusicMode::Inherit;
                else bad = true;
            } else bad = true;
        } else if (a == "--msaa") {
            if (value) c.msaa_override = true, c.msaa = args[++i];
            else bad = true;
        } else if (a == "--render-scale") {
            if (value) c.render_scale_override = true, c.render_scale = args[++i];
            else bad = true;
        } else if (a == "--gles") {
            c.renderer_override = "gles";
        } else if (a == "--gles-driver") {
            c.renderer_override = "gles_driver";
        } else if (a == "--no-gpu") {
            c.renderer_override = "0";
        } else if (a == "--pace") {
            if (value && valid_pace(args[i + 1])) {
                c.explicit_pace = true;
                c.pace = args[i + 1];
            } else {
                bad = true;
            }
        }
    }
    if (bad) {
        if (error) *error = "invalid benchmark arguments";
        return std::nullopt;
    }
    if (c.replay_path.empty() || c.output_path.empty()) {
        if (error) *error = "--benchmark requires a replay path and --benchmark-out <json>";
        return std::nullopt;
    }
    if (c.replay_path == c.output_path) {
        if (error) *error = "--benchmark-out must not overwrite the replay being benchmarked";
        return std::nullopt;
    }
    return c;
}

const char* settings_profile_name(SettingsProfile profile) {
    return profile == SettingsProfile::Canonical ? "canonical" : "inherit";
}

const char* music_mode_name(MusicMode mode) {
    return mode == MusicMode::Fixed ? "fixed" : mode == MusicMode::Off ? "off" : "inherit";
}

void apply_canonical_profile(IniDocument& config, MusicMode music) {
    config.set("video", "fullscreen", "off");
    config.set("video", "vsync", "0");
    config.set("video", "frame_rate_target", "unlimited");
    config.set("video", "msaa", "4");
    config.set("video", "anisotropy", "4");
    config.set("video", "texture_compression", "off");
    config.set("video", "render_scale", "1.00");
    config.set("video", "dynamic_resolution", "off");
    config.set("video", "dynamic_start", "");
    config.set("video", "aspect", "16:9");
    config.set("video", "gamma", "1.00");
    config.set("video", "car_detail", "full");
    config.set("video", "generate_mod_lods", "off");
    config.set("video", "showroom_wheels", "on");
    config.set("video", "sharp_menu_models", "on");
    config.set("video", "car_reflections", "on");
    config.set("video", "car_shadows", "on");
    config.set("video", "heat_haze", "off");
    config.set("video", "replay_vignette", "on");
    config.set("video", "replay_trail", "on");
    config.set("video", "depth_of_field", "high");
    config.set("video", "super_sampled_ps2", "off");
    config.set("video", "original_res", "off");
    config.set("video", "original_filter", "nearest");
    config.set("video", "gpu", "auto");
    config.set("video", "gpu_debug", "0");
    config.set("video", "lighting_shading", "original");
    config.set("video", "tire_spray", "original");
    config.set("race", "views", "all");
    config.set("race", "camera_shake", "on");
    if (music != MusicMode::Inherit) {
        config.set("music", "next_race", "");
        config.set("music", "race_song", "");
        config.set("options", "music_source", "original");
    }
    config.set("options", "race_bgm", "on");
    config.set("options", "replay_mode", "0");
    config.set("options", "replay_targets", "0,2,2,0");
    config.set("options", "replay_items", "0");
    config.set("options", "replay_bgm", music == MusicMode::Off ? "off" : "on");
    config.set("options", "replay_se", "on");
    config.set("options", "replay_screen", "split");
    config.set("options", "replay_level", "0.1");
    config.set("options", "replay_music_cuts", "off");
}

CompletionResult validate_completion(const CompletionInput& input) {
    CompletionResult r;
    if (!input.error.empty()) {
        r.error = input.error;
        return r;
    }
    if (!input.started) {
        r.error = "benchmark playback did not start";
        return r;
    }
    if (input.exact_record_frames == 0) {
        r.error = "replay has no exact race recording";
        return r;
    }
    if (input.input_frames != input.exact_record_frames || input.consumed_frames != input.exact_record_frames) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "replay input and race recording lengths differ (input %u, consumed %u, recording %u)",
                      input.input_frames, input.consumed_frames, input.exact_record_frames);
        r.error = buf;
        return r;
    }
    if (input.samples != input.consumed_frames) {
        r.error = "benchmark rendered playback frames and consumed replay ticks differ";
        return r;
    }
    if (!input.exact_match_known) {
        r.error = "exact playback did not produce end-state evidence";
        return r;
    }
    if (!input.exact_match) {
        r.error = "exact playback does not match the race recording";
        return r;
    }
    if (input.samples <= input.warmup_frames) {
        r.error = "benchmark measured no frames after warmup";
        return r;
    }
    if (input.measured_sim_ticks != input.measured_frames) {
        r.error = "benchmark did not step exactly one replay tick per measured frame";
        return r;
    }
    if (!input.input_subsystems_disabled || !input.input_filter_installed) {
        r.error = "benchmark input was not fully locked";
        return r;
    }
    if (!input.render_scale_held) {
        r.error = "benchmark render scale changed during measured playback";
        return r;
    }
    if (!input.one_tick_per_frame) {
        r.error = "benchmark did not step exactly one replay tick on every rendered playback frame";
        return r;
    }
    r.valid = true;
    return r;
}

std::string hex64(u64 value) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(value));
    return buf;
}

} // namespace gt3r::benchmark
