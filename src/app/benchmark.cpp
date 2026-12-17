#include "app/benchmark.h"

#include "app/app.h"
#include "base/file.h"
#include "base/sha256.h"
#include "disc/disc.h"
#include "formats/json.h"
#include "gt3r_git.h"
#include "gt3r_version.h"
#include "platform/render_scale.h"
#include "render/gpu_context.h"
#include "render/video_settings.h"
#include "vfs/vfs.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace gt3r {
namespace {

json::Value num(double v) { return json::Value::of_number(v); }
json::Value str(std::string v) { return json::Value::of_string(std::move(v)); }
json::Value boolean(bool v) {
    // The JSON builder has no bool/array factory; parse is small and exact here.
    return json::Value::parse(v ? "true" : "false");
}

json::Value empty_array() { return json::Value::parse("[]"); }

json::Value stats_json(const benchmark::TimingStats& s) {
    json::Value o = json::Value::empty_object();
    o.set("samples", num(double(s.samples)));
    o.set("mean_ms", num(s.mean_ms));
    o.set("min_ms", num(s.min_ms));
    o.set("max_ms", num(s.max_ms));
    o.set("p50_ms", num(s.p50_ms));
    o.set("p95_ms", num(s.p95_ms));
    o.set("p99_ms", num(s.p99_ms));
    o.set("one_percent_low_ms", num(s.one_percent_low_ms));
    o.set("over_16_7ms", num(double(s.over_16_7ms)));
    o.set("over_33_3ms", num(double(s.over_33_3ms)));
    return o;
}


json::Value video_json(const render::VideoSettings& v) {
    json::Value o = json::Value::empty_object();
    o.set("fullscreen", boolean(v.fullscreen));
    o.set("vsync", boolean(v.vsync));
    o.set("limit_60fps", boolean(v.limit_60fps));
    o.set("msaa", num(double(v.msaa)));
    o.set("anisotropy", num(double(v.anisotropy)));
    o.set("texture_compression", boolean(v.texture_compression));
    o.set("render_scale", num(v.render_scale));
    o.set("render_scale_auto", boolean(v.render_scale_auto));
    o.set("dynamic_resolution", boolean(v.dynamic_resolution));
    o.set("aspect", str(v.aspect));
    o.set("gamma", num(v.gamma));
    o.set("car_detail", str(v.car_detail));
    o.set("generate_mod_lods", boolean(v.generate_mod_lods));
    o.set("showroom_wheels", boolean(v.showroom_wheels));
    o.set("sharp_menu_models", boolean(v.sharp_menu_models));
    o.set("car_reflections", boolean(v.car_reflections));
    o.set("car_reflection_method", str(v.car_reflection_method));
    o.set("scenery_sort", str(v.scenery_sort));
    o.set("car_shadows", boolean(v.car_shadows));
    o.set("heat_haze", boolean(v.heat_haze));
    o.set("replay_vignette", boolean(v.replay_vignette));
    o.set("replay_trail", boolean(v.replay_trail));
    o.set("depth_of_field", str(v.depth_of_field));
    o.set("super_sampled_ps2", str(v.super_sampled_ps2));
    o.set("original_res", boolean(v.original_res));
    o.set("original_filter", str(v.original_filter));
    o.set("gpu", str(v.gpu));
    o.set("gpu_debug", boolean(v.gpu_debug));
    o.set("lighting_shading", str(v.lighting_shading));
    o.set("tire_spray", str(v.tire_spray));
    o.set("weather_effects", str(v.weather_effects));
    return o;
}

bool env_active(const char* name) {
    const char* e = SDL_getenv(name);
    return e && *e && std::strcmp(e, "0") != 0;
}

json::Value environment_json(bool canonical) {
    json::Value o = json::Value::empty_object();
    const char* names[] = {"GT3R_PROFILE", "GT3R_HITCH", "GT3R_RACE_TRACE", "GT3R_EXACT_DEBUG", "GT3R_VISIBLE",
                           "GT3R_NO_ENV", "GT3R_ORIGINAL_RES", "GT3R_DYN_CYCLE", "GT3R_RACE",
                           "SDL_RENDER_DRIVER", "SDL_GPU_DRIVER", "SDL_AUDIO_DRIVER"};
    json::Value ignored_benchmark = empty_array();
    json::Value ignored_canonical = empty_array();
    for (const char* name : names) {
        const bool active = env_active(name);
        o.set(name, boolean(active));
        if (active && std::strcmp(name, "GT3R_RACE") == 0) ignored_benchmark.push(str(name));
        if (canonical && active &&
            (std::strcmp(name, "GT3R_NO_ENV") == 0 || std::strcmp(name, "GT3R_ORIGINAL_RES") == 0 ||
             std::strcmp(name, "GT3R_DYN_CYCLE") == 0))
            ignored_canonical.push(str(name));
    }
    o.set("ignored_in_benchmark", std::move(ignored_benchmark));
    o.set("ignored_in_canonical", std::move(ignored_canonical));
    return o;
}

// A mod file's path inside its mod, with '/' on every platform, so the manifest's hash is the same
// on every machine and the result names no folder of the player's own.
std::string mod_relative(std::string root, std::string path) {
    std::replace(root.begin(), root.end(), '\\', '/');
    std::replace(path.begin(), path.end(), '\\', '/');
    while (!root.empty() && root.back() == '/') root.pop_back();
    return path.rfind(root + "/", 0) == 0 ? path.substr(root.size() + 1) : path;
}

json::Value mods_json(App& app) {
    json::Value out = json::Value::empty_object();
    const std::string empty_manifest = "gt3r-benchmark-mod-manifest-v1\n";
    const std::string empty_hash = sha256_hex(ByteSpan(reinterpret_cast<const u8*>(empty_manifest.data()), empty_manifest.size()));
    if (!app.vfs()) {
        out.set("active_count", num(0));
        out.set("manifest_sha256", str(empty_hash));
        out.set("manifest_kind", str("structural-v1"));
        out.set("active", empty_array());
        return out;
    }
    size_t active_count = 0;
    std::string manifest = "gt3r-benchmark-mod-manifest-v1\n";
    json::Value active = empty_array();
    for (const ModInfo& m : app.vfs()->mods()) {
        if (!m.active()) continue;
        ++active_count;
        json::Value item = json::Value::empty_object();
        item.set("id", str(m.id));
        item.set("name", str(m.name));
        item.set("version", str(m.version));
        item.set("priority", num(double(m.priority)));
        item.set("files", num(double(m.files.size())));
        item.set("cars", num(double(m.cars.size())));
        item.set("makers", num(double(m.makers.size())));
        item.set("courses", num(double(m.courses.size())));
        item.set("events", num(double(m.events.size())));
        item.set("liveries", num(double(m.liveries.size())));
        item.set("textures", num(double(m.textures.size())));
        item.set("pcsx2_textures", num(double(m.pcsx2_pictures.size())));
        item.set("wheels", num(double(m.wheels.size())));
        active.push(std::move(item));
        manifest += m.id + '\n' + m.version + '\n' + std::to_string(m.priority) + '\n';
        auto add_list = [&](const char* kind, const std::vector<std::string>& list, bool host_relative) {
            manifest += std::string(kind) + '\n';
            for (const std::string& f : list) manifest += (host_relative ? mod_relative(m.root, f) : f) + '\n';
        };
        add_list("files", m.files, false);
        add_list("cars", m.cars, true);
        add_list("makers", m.makers, true);
        add_list("courses", m.courses, true);
        add_list("events", m.events, true);
        add_list("liveries", m.liveries, true);
        add_list("wheels", m.wheels, true);
        manifest += "textures\n";
        for (const auto& [key, path] : m.textures) manifest += benchmark::hex64(key) + '\t' + mod_relative(m.root, path) + '\n';
        manifest += "pcsx2\n";
        for (const auto& [name, path] : m.pcsx2_pictures) manifest += name + '\t' + mod_relative(m.root, path) + '\n';
    }
    out.set("active_count", num(double(active_count)));
    out.set("manifest_sha256", str(active_count ? sha256_hex(ByteSpan(reinterpret_cast<const u8*>(manifest.data()), manifest.size())) : empty_hash));
    out.set("manifest_kind", str("structural-v1"));
    out.set("active", std::move(active));
    return out;
}

} // namespace

std::optional<BenchmarkSession::Config> BenchmarkSession::parse(const std::vector<std::string>& args) {
    std::string error;
    std::optional<Config> c = benchmark::parse_run_config(args, &error);
    if (!error.empty()) throw std::invalid_argument(error);
    return c;
}

void BenchmarkSession::note_input_lock(bool subsystems_disabled, bool filter_installed) {
    input_subsystems_disabled_ = subsystems_disabled;
    input_filter_installed_ = filter_installed;
}

void BenchmarkSession::note_replay_settings(const benchmark::ReplaySettingsFacts& settings) {
    replay_settings_ = settings;
}

void BenchmarkSession::note_music_selection(const benchmark::MusicFacts& music) {
    music_ = music;
}

void BenchmarkSession::note_music_observed(std::string song, std::string title, std::string artist, bool custom) {
    const bool first = music_.observed_song.empty();
    if (first) {
        music_.observed_song = song;
        music_.title = title;
        music_.artist = artist;
        music_.custom = custom;
    }
    if (music_.observed_songs.empty() || music_.observed_songs.back().song != song) {
        if (music_.observed_songs.size() < 64) music_.observed_songs.push_back({song, title, artist, custom});
        else music_.observed_songs_truncated = true;
    }
    if (!music_.id.empty()) {
        std::string hex = music_.id;
        const size_t first_zero = hex.find_first_not_of('0');
        hex = first_zero == std::string::npos ? "0" : hex.substr(first_zero);
        const std::string expected = std::string(custom ? "yours:" : "disc:") + hex;
        music_.observed_playing = song == expected;
    } else {
        music_.observed_playing = true;
    }
}

void BenchmarkSession::note_playback_start(const benchmark::ReplayFacts& facts) {
    if (started_) return;
    started_ = true, skip_start_frame_ = true;
    replay_ = facts;
}

void BenchmarkSession::note_sim_ticks(int ticks) {
    if (started_ && ticks > 0) pending_sim_ticks_ += ticks;
}

void BenchmarkSession::note_frame(std::uint64_t frame_start_ns, std::uint64_t frame_end_ns,
                                  double frame_ms, double update_ms, double render_ms, double present_ms, float render_scale) {
    if (!started_) return;
    if (skip_start_frame_) { // the load/build frame: no replay tick was measured
        skip_start_frame_ = false;
        pending_sim_ticks_ = 0;
        return;
    }
    const int sim_ticks = pending_sim_ticks_;
    pending_sim_ticks_ = 0;
    if (!render_scale_seen_) {
        render_scale_seen_ = true;
        render_scale_first_ = render_scale_last_ = render_scale_min_ = render_scale_max_ = render_scale;
    } else {
        render_scale_last_ = render_scale;
        render_scale_min_ = std::min(render_scale_min_, render_scale);
        render_scale_max_ = std::max(render_scale_max_, render_scale);
        render_scale_held_ = render_scale_held_ && render_scale == render_scale_first_;
    }
    samples_.push_back({frame_ms, update_ms, render_ms, present_ms, sim_ticks, frame_start_ns, frame_end_ns});
}

void BenchmarkSession::finish(std::optional<bool> exact_match, unsigned playback_frames,
                              std::optional<u64> record_end_hash) {
    if (complete_) return;
    complete_ = true;
    exact_match_known_ = exact_match.has_value();
    exact_match_ = exact_match.value_or(false);
    playback_frames_ = playback_frames;
    record_end_hash_ = record_end_hash;
    // Validation happens in write_result: finish() runs during the final frame's update,
    // before App::iterate has added that frame's timing sample.
}

void BenchmarkSession::fail(std::string error) {
    if (error_.empty()) error_ = std::move(error);
    complete_ = true;
}

bool BenchmarkSession::check_timeout(std::uint64_t now_ns) {
    if (!first_frame_ns_) first_frame_ns_ = now_ns;
    if (complete_ || config_.timeout_s <= 0 || double(now_ns - first_frame_ns_) / 1e9 < config_.timeout_s) return false;
    char why[64];
    std::snprintf(why, sizeof why, "benchmark timed out after %.0f s", config_.timeout_s);
    fail(why);
    return true;
}

bool BenchmarkSession::valid() const {
    return verdict(benchmark::summarize_frame_times(samples_, config_.warmup_frames)).first;
}

std::pair<bool, std::string> BenchmarkSession::verdict(const benchmark::FrameTimingSummary& sum) const {
    bool valid = false;
    std::string error;
    if (!complete_) {
        error = error_.empty() ? "benchmark incomplete" : error_;
    } else {
        benchmark::CompletionInput in;
        in.started = started_;
        in.exact_match_known = exact_match_known_;
        in.exact_match = exact_match_;
        in.input_frames = replay_.input_frames;
        in.consumed_frames = playback_frames_;
        in.exact_record_frames = replay_.exact_record_frames;
        in.samples = samples_.size();
        in.warmup_frames = config_.warmup_frames;
        in.measured_frames = sum.measured_frames;
        in.measured_sim_ticks = sum.sim_ticks;
        in.input_subsystems_disabled = input_subsystems_disabled_;
        in.input_filter_installed = input_filter_installed_;
        in.render_scale_held = render_scale_seen_ && render_scale_held_;
        in.one_tick_per_frame = !samples_.empty() && std::all_of(samples_.begin(), samples_.end(),
                                                                 [](const benchmark::FrameTimingSample& s) { return s.sim_ticks == 1; });
        in.error = error_;
        const benchmark::CompletionResult result = benchmark::validate_completion(in);
        valid = result.valid;
        error = result.error;
    }
    return {valid, error};
}

bool BenchmarkSession::write_result(App& app) const {
    const benchmark::FrameTimingSummary sum = benchmark::summarize_frame_times(samples_, config_.warmup_frames);
    const auto [valid, error] = verdict(sum);

    const bool input_locked = input_subsystems_disabled_ && input_filter_installed_;
    const bool scale_held = render_scale_seen_ && render_scale_held_;
    const bool one_tick_per_frame = !samples_.empty() && std::all_of(samples_.begin(), samples_.end(),
                                                                     [](const benchmark::FrameTimingSample& s) { return s.sim_ticks == 1; });
    const bool fixed_forward = started_ && exact_match_known_ && exact_match_ && one_tick_per_frame &&
                               replay_.input_frames == playback_frames_ && replay_.exact_record_frames == playback_frames_ &&
                               samples_.size() == playback_frames_ && sum.sim_ticks == sum.measured_frames;
    const bool canonical = config_.settings_profile == benchmark::SettingsProfile::Canonical;

    json::Value root = json::Value::empty_object();
    root.set("schema_version", num(1));
    root.set("valid", boolean(valid));
    root.set("error", str(error));

    json::Value b = json::Value::empty_object();
    b.set("replay_path", str(config_.replay_path));
    b.set("warmup_frames", num(double(config_.warmup_frames)));
    b.set("rendered_frames", num(double(sum.playback_frames)));
    b.set("measured_frames", num(double(sum.measured_frames)));
    b.set("measured_sim_ticks", num(double(sum.sim_ticks)));
    b.set("elapsed_wall_ms", num(sum.elapsed_wall_ms));
    b.set("mean_fps", num(sum.mean_fps));
    b.set("fixed_forward_playback", boolean(fixed_forward));
    b.set("input_locked", boolean(input_locked));
    b.set("dynamic_resolution_held", boolean(scale_held));
    b.set("pace", str(config_.pace));
    b.set("explicit_pace", boolean(config_.explicit_pace));
    b.set("settings_profile", str(benchmark::settings_profile_name(config_.settings_profile)));
    b.set("music_mode", str(benchmark::music_mode_name(config_.music_mode)));
    json::Value writes = json::Value::empty_object();
    writes.set("config", str("blocked"));
    writes.set("race_playlist", str("memory-only"));
    writes.set("custom_playlist", str("blocked"));
    writes.set("song_list", str("blocked"));
    b.set("profile_writes", std::move(writes));
    json::Value lock = json::Value::empty_object();
    lock.set("subsystems_disabled", boolean(input_subsystems_disabled_));
    lock.set("event_filter_installed", boolean(input_filter_installed_));
    b.set("input_lock", std::move(lock));
    json::Value scale = json::Value::empty_object();
    scale.set("held", boolean(scale_held));
    scale.set("first", num(render_scale_first_));
    scale.set("last", num(render_scale_last_));
    scale.set("min", num(render_scale_min_));
    scale.set("max", num(render_scale_max_));
    b.set("render_scale_evidence", std::move(scale));
    root.set("benchmark", std::move(b));

    json::Value timing = json::Value::empty_object();
    timing.set("frame", stats_json(sum.frame));
    timing.set("update", stats_json(sum.update));
    timing.set("render", stats_json(sum.render));
    timing.set("present", stats_json(sum.present));
    root.set("timing", std::move(timing));

    json::Value replay = json::Value::empty_object();
    replay.set("course", str(replay_.course));
    replay.set("car", str(replay_.car));
    replay.set("input_frames", num(double(replay_.input_frames)));
    replay.set("exact_record_frames", num(double(replay_.exact_record_frames)));
    replay.set("consumed_frames", num(double(playback_frames_)));
    replay.set("tick_hz", num(replay_.tick_hz));
    replay.set("exact_playback_matches", boolean(exact_match_));
    replay.set("program_fingerprint", str(benchmark::hex64(replay_.program_fingerprint)));
    replay.set("data_fingerprint", str(benchmark::hex64(replay_.data_fingerprint)));
    replay.set("final_hash_expected", str(benchmark::hex64(replay_.final_hash)));
    if (record_end_hash_) replay.set("final_hash_at_record_end", str(benchmark::hex64(*record_end_hash_)));
    root.set("replay", std::move(replay));

    json::Value configuration = json::Value::empty_object();
    configuration.set("profile", str(benchmark::settings_profile_name(config_.settings_profile)));
    configuration.set("pinned", boolean(canonical));
    const render::VideoSettings video = render::video_settings_snapshot(app.config(), platform::is_mobile());
    configuration.set("video", video_json(video));
    configuration.set("video_text", str(render::describe_video_settings(app.config(), platform::is_mobile())));
    json::Value sources = json::Value::empty_object();
    sources.set("video", str(canonical ? "canonical" : "inherited"));
    sources.set("msaa", str(config_.msaa_override ? "cli" : canonical ? "canonical" : "inherited"));
    sources.set("render_scale", str(config_.render_scale_override ? "cli" : canonical ? "canonical" : "inherited"));
    sources.set("renderer", str(!config_.renderer_override.empty() ? "cli" : canonical ? "canonical" : "inherited"));
    configuration.set("sources", std::move(sources));
    json::Value overrides = json::Value::empty_object();
    if (config_.msaa_override) overrides.set("msaa", str(config_.msaa));
    if (config_.render_scale_override) overrides.set("render_scale", str(config_.render_scale));
    if (!config_.renderer_override.empty()) overrides.set("renderer", str(config_.renderer_override));
    configuration.set("cli_overrides", std::move(overrides));

    json::Value rs = json::Value::empty_object();
    rs.set("mode", num(double(replay_settings_.mode)));
    json::Value targets;
    for (int target : replay_settings_.target) targets.push(num(double(target)));
    rs.set("targets", std::move(targets));
    rs.set("current_target", num(double(replay_settings_.current_target)));
    rs.set("items", num(double(replay_settings_.items)));
    rs.set("bgm", boolean(replay_settings_.bgm));
    rs.set("se", boolean(replay_settings_.se));
    rs.set("split_screen", boolean(replay_settings_.split));
    rs.set("level", num(replay_settings_.level));
    rs.set("music_cuts", boolean(replay_settings_.music_cuts));
    configuration.set("replay", std::move(rs));

    json::Value music = json::Value::empty_object();
    music.set("mode", str(music_.mode));
    music.set("file", str(music_.file));
    music.set("id", str(music_.id));
    music.set("source", str(music_.source));
    music.set("music_source", str(music_.music_source));
    music.set("music_mix", str(music_.music_mix));
    music.set("title", str(music_.title));
    music.set("artist", str(music_.artist));
    music.set("custom", boolean(music_.custom));
    music.set("pinned_playlist", boolean(music_.pinned_playlist));
    music.set("observed_song", str(music_.observed_song));
    json::Value observed = empty_array();
    for (const benchmark::MusicFacts::ObservedSong& song : music_.observed_songs) {
        json::Value item = json::Value::empty_object();
        item.set("song", str(song.song));
        item.set("title", str(song.title));
        item.set("artist", str(song.artist));
        item.set("custom", boolean(song.custom));
        observed.push(std::move(item));
    }
    music.set("observed_songs", std::move(observed));
    music.set("observed_songs_truncated", boolean(music_.observed_songs_truncated));
    music.set("observed_playing", boolean(music_.observed_playing));
    music.set("write_suppressed", boolean(music_.write_suppressed));
    configuration.set("music", std::move(music));

    json::Value race_cfg = json::Value::empty_object();
    race_cfg.set("views", str(app.config().get("race", "views").value_or("all")));
    race_cfg.set("camera_shake", boolean(to_lower(app.config().get("race", "camera_shake").value_or("on")) != "off"));
    configuration.set("race", std::move(race_cfg));

    json::Value audio = json::Value::empty_object();
    audio.set("device", str(app.audio().output_device().empty() ? "default" : app.audio().output_device()));
    audio.set("music_volume", num(app.audio().music_volume()));
    audio.set("sfx_volume", num(app.audio().sfx_volume()));
    audio.set("surround_cue", boolean(app.audio().voices().surround_cue()));
    const VoiceMixer::Interpolation interpolation = app.audio().voices().interpolation();
    audio.set("interpolation", str(interpolation == VoiceMixer::Interpolation::Sinc ? "sinc" :
                                   interpolation == VoiceMixer::Interpolation::Cubic ? "cubic" : "gaussian"));
    audio.set("voice_limit", num(double(app.audio().voices().voice_limit())));
    configuration.set("audio", std::move(audio));
    configuration.set("environment", environment_json(canonical));
    root.set("configuration", std::move(configuration));

    json::Value sys = json::Value::empty_object();
    sys.set("version", str(GT3R_VERSION));
    sys.set("git_commit", str(GT3R_GIT_COMMIT));
    sys.set("git_dirty", boolean(GT3R_GIT_DIRTY != 0));
    sys.set("git_dirty_known", boolean(GT3R_GIT_COMMIT[0] != '\0'));
    sys.set("platform", str(SDL_GetPlatform()));
    sys.set("windowless", boolean(app.windowless()));
    sys.set("renderer", str(app.renderer() ? SDL_GetRendererName(app.renderer()) : ""));
    sys.set("dynamic_resolution_configured", boolean(app.dynamic_resolution()));
    if (render::GpuContext* gpu = app.gpu()) {
        sys.set("render_scale", num(gpu->render_scale()));
        sys.set("msaa", num(gpu->msaa()));
        sys.set("anisotropy", num(gpu->sampler_anisotropy()));
        sys.set("gpu_backend", str(gpu->gles() ? "gles" : gpu->driver_name() ? gpu->driver_name() : ""));
        sys.set("texture_compression_active", boolean(gpu->texture_compression()));
    }
    sys.set("audio_device", str(app.audio().output_device().empty() ? "default" : app.audio().output_device()));
    root.set("system", std::move(sys));

    if (Disc* disc = app.disc()) {
        const DiscInfo& info = disc->info();
        json::Value d = json::Value::empty_object();
        d.set("serial", str(info.serial));
        d.set("version", str(info.version));
        d.set("video", str(info.video));
        d.set("region", str(region_key(info.region)));
        d.set("digest", str(info.digest));
        d.set("modified", boolean(info.modified));
        root.set("disc", std::move(d));
    }
    root.set("mods", mods_json(app));

    const std::string text = root.dump();
    const std::string tmp = config_.output_path + ".tmp";
    const bool ok = write_host_file(tmp, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size())) &&
                    host_rename(tmp, config_.output_path);
    if (!ok) host_remove(tmp);
    return ok;
}

} // namespace gt3r
