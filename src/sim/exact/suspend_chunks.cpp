#include "sim/exact/suspend_chunks.h"

#include "sim/exact/car_record.h"
#include "sim/exact/race_inputs.h"
#include "sim/program.h"

#include <algorithm>
#include <cstring>

namespace gt3r::sim::exact::suspend {
namespace {

void need(bool ok, const char* message) {
    if (!ok) throw FormatError(message);
}

u8 boolean(Reader& r, const char* what) {
    const u8 v = r.u8v();
    if (v > 1) throw FormatError(std::string("invalid suspend boolean: ") + what);
    return v;
}

bool valid_utf8(const std::string& v) {
    const auto* p = reinterpret_cast<const unsigned char*>(v.data());
    const size_t n = v.size();
    for (size_t i = 0; i < n;) {
        const unsigned char c = p[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        unsigned need_bytes = 0;
        u32 cp = 0, minimum = 0;
        if (c >= 0xc2 && c <= 0xdf) need_bytes = 1, cp = c & 0x1f, minimum = 0x80;
        else if (c >= 0xe0 && c <= 0xef) need_bytes = 2, cp = c & 0x0f, minimum = 0x800;
        else if (c >= 0xf0 && c <= 0xf4) need_bytes = 3, cp = c & 0x07, minimum = 0x10000;
        else return false;
        if (i + need_bytes >= n) return false;
        for (unsigned k = 1; k <= need_bytes; ++k) {
            const unsigned char x = p[i + k];
            if ((x & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (x & 0x3f);
        }
        if (cp < minimum || (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return false;
        i += need_bytes + 1;
    }
    return true;
}

} // namespace

void Writer::u8v(u32 v) {
    if (v > 0xff) throw FormatError("suspend u8 overflow");
    out.push_back(gt3r::u8(v));
}

void Writer::u16v(u32 v) {
    if (v > 0xffff) throw FormatError("suspend u16 overflow");
    u8v(v & 0xff), u8v((v >> 8) & 0xff);
}

void Writer::u32v(u32 v) {
    for (unsigned k = 0; k < 4; ++k) u8v((v >> (8 * k)) & 0xff);
}

void Writer::u64v(u64 v) {
    for (unsigned k = 0; k < 8; ++k) u8v(u32((v >> (8 * k)) & 0xff));
}

void Writer::bytes(ByteSpan v) { out.insert(out.end(), v.begin(), v.end()); }

void Writer::str32(const std::string& v, size_t maximum) {
    if (v.size() > maximum) throw FormatError("suspend string too long");
    if (!valid_utf8(v)) throw FormatError("suspend string is not valid UTF-8");
    u32v(u32(v.size()));
    bytes(ByteSpan(reinterpret_cast<const gt3r::u8*>(v.data()), v.size()));
}

void Writer::bytes32(ByteSpan v, size_t maximum) {
    if (v.size() > maximum) throw FormatError("suspend bytes too long");
    u32v(u32(v.size()));
    bytes(v);
}

u8 Reader::u8v() {
    if (at >= input.size()) throw FormatError("suspend scalar read past end");
    return input[at++];
}

u16 Reader::u16v() { return gt3r::u16(u8v()) | gt3r::u16(gt3r::u16(u8v()) << 8); }

u32 Reader::u32v() {
    u32 v = 0;
    for (unsigned k = 0; k < 4; ++k) v |= u32(u8v()) << (8 * k);
    return v;
}

u64 Reader::u64v() {
    u64 v = 0;
    for (unsigned k = 0; k < 8; ++k) v |= u64(u8v()) << (8 * k);
    return v;
}

Bytes Reader::bytes(size_t n) {
    if (n > remaining()) throw FormatError("suspend byte field read past end");
    Bytes out(input.begin() + at, input.begin() + at + n);
    at += n;
    return out;
}

std::string Reader::str32(size_t maximum) {
    const u32 n = u32v();
    if (n > maximum) throw FormatError("suspend string too long");
    if (n > remaining()) throw FormatError("suspend string read past end");
    std::string out(reinterpret_cast<const char*>(input.data() + at), n);
    at += n;
    if (!valid_utf8(out)) throw FormatError("suspend string is not valid UTF-8");
    return out;
}

Bytes Reader::bytes32(size_t maximum) {
    const u32 n = u32v();
    if (n > maximum) throw FormatError("suspend bytes too long");
    return bytes(n);
}

void Reader::require_done(const char* what) const {
    if (!done()) throw FormatError(std::string("trailing bytes in ") + what);
}

Bytes encode_identity(const Identity& v) {
    Writer w;
    w.str32(v.app_version);
    w.str32(v.git_commit);
    if (v.git_dirty > 2) throw FormatError("invalid git dirty value");
    w.u8v(v.git_dirty);
    w.str32(v.platform);
    w.u64v(v.created_unix_seconds);
    w.u32v(v.tick_hz);
    w.str32(v.disc_key);
    w.bytes(ByteSpan(v.disc_digest.data(), v.disc_digest.size()));
    w.str32(v.disc_serial);
    w.str32(v.disc_version);
    if (v.video_mode > 2) throw FormatError("invalid disc video mode");
    w.u8v(v.video_mode);
    w.str32(v.region_key);
    w.u8v(v.disc_modified ? 1 : 0);
    w.u64v(v.program_fingerprint);
    w.u64v(v.data_fingerprint);
    if (v.program_ordinal >= sim::kPrograms) throw FormatError("invalid program ordinal");
    w.u8v(v.program_ordinal);
    w.u8v(0);
    w.str32(v.mod_manifest_kind);
    w.bytes(ByteSpan(v.mod_manifest_sha256.data(), v.mod_manifest_sha256.size()));
    if (v.mods.size() > kMaxModRows) throw FormatError("too many active mods");
    w.u32v(u32(v.mods.size()));
    for (const ModIdentity& m : v.mods) {
        w.str32(m.id);
        w.str32(m.version);
        w.s32v(m.priority);
    }
    return w.finish();
}

Identity parse_identity(ByteSpan bytes) {
    Reader r(bytes);
    Identity v;
    v.app_version = r.str32();
    v.git_commit = r.str32();
    v.git_dirty = r.u8v();
    need(v.git_dirty <= 2, "invalid git dirty value");
    v.platform = r.str32();
    v.created_unix_seconds = r.u64v();
    v.tick_hz = r.u32v();
    v.disc_key = r.str32();
    Bytes digest = r.bytes(8);
    std::copy(digest.begin(), digest.end(), v.disc_digest.begin());
    v.disc_serial = r.str32();
    v.disc_version = r.str32();
    v.video_mode = r.u8v();
    need(v.video_mode <= 2, "invalid disc video mode");
    v.region_key = r.str32();
    v.disc_modified = boolean(r, "disc modified");
    v.program_fingerprint = r.u64v();
    v.data_fingerprint = r.u64v();
    v.program_ordinal = r.u8v();
    need(v.program_ordinal < sim::kPrograms, "invalid program ordinal");
    need(r.u8v() == 0, "identity reserved byte nonzero");
    v.mod_manifest_kind = r.str32();
    Bytes sha = r.bytes(32);
    std::copy(sha.begin(), sha.end(), v.mod_manifest_sha256.begin());
    const u32 count = r.u32v();
    need(count <= kMaxModRows, "too many active mods");
    v.mods.reserve(count);
    for (u32 k = 0; k < count; ++k) {
        ModIdentity m;
        m.id = r.str32();
        m.version = r.str32();
        m.priority = r.s32v();
        v.mods.push_back(std::move(m));
    }
    r.require_done("GTID");
    return v;
}

Bytes encode_context(const Context& v) {
    Writer w;
    w.u64v(v.checkpoint_tick);
    w.u32v(v.race_clock);
    w.u32v(v.steps_per_second);
    if (v.conductor > u8(Conductor::Training)) throw FormatError("invalid conductor");
    w.u8v(v.conductor);
    w.u8v(v.course_category);
    w.u16v(0);
    w.str32(v.course_label);
    w.u64v(v.course_content_fingerprint);
    w.str32(v.event_label);
    w.u64v(v.event_record_fingerprint);
    w.str32(v.player_car_label);
    w.u32v(v.player_entry_index);
    w.u32v(v.car_count);
    w.s32v(v.laps);
    w.u64v(v.checkpoint_hash);
    w.u64v(v.input_prefix_frame_count);
    w.u64v(v.snapshot_tick);
    if (v.creation_reason < 1 || v.creation_reason > 3) throw FormatError("invalid checkpoint creation reason");
    w.u8v(v.creation_reason);
    for (unsigned k = 0; k < 7; ++k) w.u8v(0);
    w.u64v(v.generation);
    if (v.feature_flags & ~kKnownFeatureFlags) throw FormatError("unknown snapshot feature flag");
    w.u32v(v.feature_flags);
    w.u32v(0);
    return w.finish();
}

Context parse_context(ByteSpan bytes) {
    Reader r(bytes);
    Context v;
    v.checkpoint_tick = r.u64v();
    v.race_clock = r.u32v();
    v.steps_per_second = r.u32v();
    v.conductor = r.u8v();
    need(v.conductor <= u8(Conductor::Training), "invalid conductor");
    v.course_category = r.u8v();
    need(r.u16v() == 0, "context reserved bytes nonzero");
    v.course_label = r.str32();
    v.course_content_fingerprint = r.u64v();
    v.event_label = r.str32();
    v.event_record_fingerprint = r.u64v();
    v.player_car_label = r.str32();
    v.player_entry_index = r.u32v();
    v.car_count = r.u32v();
    v.laps = r.s32v();
    v.checkpoint_hash = r.u64v();
    v.input_prefix_frame_count = r.u64v();
    v.snapshot_tick = r.u64v();
    v.creation_reason = r.u8v();
    need(v.creation_reason >= 1 && v.creation_reason <= 3, "invalid checkpoint creation reason");
    for (unsigned k = 0; k < 7; ++k) need(r.u8v() == 0, "context reserved byte nonzero");
    v.generation = r.u64v();
    v.feature_flags = r.u32v();
    need((v.feature_flags & ~kKnownFeatureFlags) == 0, "unknown snapshot feature flag");
    need(r.u32v() == 0, "context reserved word nonzero");
    r.require_done("GCTX");
    return v;
}

Bytes encode_resume_metadata(const ResumeMetadata& v) {
    Writer w;
    w.str32(v.display_title);
    w.str32(v.course_display_label);
    w.str32(v.player_car_display_label);
    w.u64v(v.race_elapsed_ms);
    if (v.origin < 1 || v.origin > 3) throw FormatError("invalid resume origin");
    w.u8v(v.origin);
    w.u8v(v.camera_view);
    w.u8v(v.gearbox_ui);
    w.u8v(0);
    w.u32v(v.presentation_flags);
    w.u64v(v.run_id);
    return w.finish();
}

ResumeMetadata parse_resume_metadata(ByteSpan bytes) {
    Reader r(bytes);
    ResumeMetadata v;
    v.display_title = r.str32();
    v.course_display_label = r.str32();
    v.player_car_display_label = r.str32();
    v.race_elapsed_ms = r.u64v();
    v.origin = r.u8v();
    need(v.origin >= 1 && v.origin <= 3, "invalid resume origin");
    v.camera_view = r.u8v();
    v.gearbox_ui = r.u8v();
    need(r.u8v() == 0, "resume metadata reserved byte nonzero");
    v.presentation_flags = r.u32v();
    v.run_id = r.u64v();
    r.require_done("GRTX");
    return v;
}

Bytes encode_paint_metadata(const PaintMetadata& v) {
    if (v.entries.size() > kMaxCars) throw FormatError("too many suspend paint rows");
    Writer w;
    w.u32v(u32(v.entries.size()));
    for (const PaintRow& row : v.entries) {
        w.u32v(row.paint);
        w.u32v(row.color);
    }
    return w.finish();
}

PaintMetadata parse_paint_metadata(ByteSpan bytes) {
    Reader r(bytes);
    PaintMetadata v;
    const u32 count = r.u32v();
    need(count <= kMaxCars, "too many suspend paint rows");
    need(size_t(count) * 8 == r.remaining(), "suspend paint row count disagrees with payload size");
    v.entries.reserve(count);
    for (u32 k = 0; k < count; ++k) {
        PaintRow row;
        row.paint = r.u32v();
        row.color = r.u32v();
        v.entries.push_back(row);
    }
    r.require_done("GPNT");
    return v;
}


namespace {

void write_strings(Writer& w, const std::vector<std::string>& v, size_t maximum, size_t line_max = kMaxStringBytes) {
    if (v.size() > maximum) throw FormatError("too many GLCH rows");
    w.u32v(u32(v.size()));
    for (const std::string& x : v) w.str32(x, line_max);
}

std::vector<std::string> read_strings(Reader& r, size_t maximum, const char* what, size_t line_max = kMaxStringBytes) {
    const u32 count = r.u32v();
    need(count <= maximum, (std::string("too many GLCH rows: ") + what).c_str());
    std::vector<std::string> out;
    out.reserve(count);
    for (u32 k = 0; k < count; ++k) out.push_back(r.str32(line_max));
    return out;
}

void write_s32s(Writer& w, const std::vector<s32>& v, size_t maximum) {
    if (v.size() > maximum) throw FormatError("too many GLCH integer rows");
    w.u32v(u32(v.size()));
    for (s32 x : v) w.s32v(x);
}

std::vector<s32> read_s32s(Reader& r, size_t maximum, const char* what) {
    const u32 count = r.u32v();
    need(count <= maximum, (std::string("too many GLCH integer rows: ") + what).c_str());
    std::vector<s32> out;
    out.reserve(count);
    for (u32 k = 0; k < count; ++k) out.push_back(r.s32v());
    return out;
}

void write_u32s(Writer& w, const std::vector<u32>& v, size_t maximum) {
    if (v.size() > maximum) throw FormatError("too many GLCH integer rows");
    w.u32v(u32(v.size()));
    for (u32 x : v) w.u32v(x);
}

std::vector<u32> read_u32s(Reader& r, size_t maximum, const char* what) {
    const u32 count = r.u32v();
    need(count <= maximum, (std::string("too many GLCH integer rows: ") + what).c_str());
    std::vector<u32> out;
    out.reserve(count);
    for (u32 k = 0; k < count; ++k) out.push_back(r.u32v());
    return out;
}

u8 launch_bool(u32 v, const char* what) {
    if (v > 1) throw FormatError(std::string("invalid GLCH boolean: ") + what);
    return u8(v);
}

} // namespace

Bytes encode_launch_metadata(const LaunchMetadata& v) {
    Writer w;
    w.str32(v.mode, 64);
    w.str32(v.race_code, 128);
    w.str32(v.event, 128);
    w.str32(v.course, 128);
    w.str32(v.car, 256);
    w.str32(v.car_class, 128);
    w.str32(v.page, 256);
    w.str32(v.resume_set, 64);
    w.str32(v.resume_page, 256);
    w.s32v(v.resume_focus);
    w.u8v(launch_bool(v.practice, "practice"));
    if (v.phase > 1) throw FormatError("invalid GLCH phase");
    w.u8v(v.phase);
    w.u16v(0);
    w.s32v(v.difficulty), w.s32v(v.time_limit_s), w.s32v(v.transmission), w.s32v(v.tire_mode), w.s32v(v.assist);
    w.u8v(launch_bool(v.lead_car, "lead car"));
    w.u8v(launch_bool(v.racing_gearbox, "racing gearbox"));
    w.u8v(launch_bool(v.car_condition, "car condition"));
    w.u8v(0);
    w.u32v(v.car_odometer), w.u32v(v.car_wear_bits), w.u32v(v.car_oil_bits);
    w.s32v(v.garage_car);
    w.u8v(launch_bool(v.car_parts_present, "car parts present"));
    for (u64 x : v.car_parts) w.u64v(x);
    w.u8v(launch_bool(v.car_settings_present, "car settings present"));
    write_s32s(w, v.car_settings, 128);
    w.str32(v.car_model, 128), w.str32(v.car_wheel, 256);
    w.s32v(v.car_color);
    write_strings(w, v.opponents, kMaxLaunchRows, 256);
    write_s32s(w, v.opponent_paints, kMaxLaunchRows);
    write_strings(w, v.opponent_skills, kMaxLaunchRows, 128);
    w.u8v(launch_bool(v.no_rubber_band, "no rubber band"));
    w.u8v(launch_bool(v.grid_by_power, "grid by power"));
    w.u8v(launch_bool(v.listed_grid, "listed grid"));
    w.u8v(launch_bool(v.big_field, "big field"));
    w.s32v(v.laps), w.s32v(v.player_slot);
    w.s32v(v.expert_laps_x), w.s32v(v.expert_wear_x), w.s32v(v.expert_opponents);
    w.u8v(launch_bool(v.expert_catch_up, "expert catch up"));
    w.u8v(launch_bool(v.expert_shuffle_grid, "expert shuffle grid"));
    w.u16v(0);
    write_strings(w, v.field_opponents, kMaxLaunchRows, 256);
    write_u32s(w, v.field_colors, kMaxLaunchRows);
    w.u32v(v.run_odometer), w.u32v(v.run_wear_bits), w.u32v(v.run_oil_bits);
    w.s32v(v.champ_round), w.s32v(v.champ_rounds);
    w.u8v(launch_bool(v.champ_last, "championship last"));
    w.u8v(0), w.u16v(0);
    write_s32s(w, v.champ_points, kMaxLaunchRows + 1);
    write_s32s(w, v.champ_table, kMaxLaunchRows);
    w.u8v(launch_bool(v.base_save_existed, "base save existed"));
    for (unsigned k = 0; k < 7; ++k) w.u8v(0);
    w.bytes(ByteSpan(v.base_save_state_sha256.data(), 32));
    w.bytes(ByteSpan(v.capture_live_state_sha256.data(), 32));
    write_strings(w, v.career_delta_lines, kMaxCareerDeltaLines, 8192);
    write_u32s(w, v.practice_best, kMaxLaunchRows);
    write_s32s(w, v.practice_grid, kMaxLaunchRows);
    write_u32s(w, v.practice_entry_best, kMaxLaunchRows);
    w.u8v(launch_bool(v.license_best_valid, "license best valid"));
    w.s32v(v.license_best_medal);
    w.u64v(v.license_best_time_bits);
    w.u8v(launch_bool(v.shuffle_grid_seed_valid, "shuffle seed valid"));
    w.u32v(v.shuffle_grid_seed);
    w.u8v(launch_bool(v.run_recorded, "run recorded"));
    w.u8v(launch_bool(v.any_run_recorded, "any run recorded"));
    write_u32s(w, v.laps_ms, kMaxLaunchLaps);
    w.u32v(v.lap_begin_step), w.u32v(v.lap_steps), w.u32v(v.best_lap_begin), w.u32v(v.best_lap_end);
    w.u64v(v.clock_bits), w.u64v(v.license_start_bits), w.u64v(v.flying_go_bits), w.u64v(v.trip_bits);
    w.u32v(v.top_speed_bits), w.u32v(v.hud_top_speed_bits);
    write_u32s(w, v.opponent_trips_m, kMaxLaunchRows);
    w.u64v(v.best_run_time_bits), w.u64v(v.ghost_time_bits);
    for (s32 ms : v.session_best_ms) w.u32v(u32(ms));
    w.u16v(0), w.u32v(0);
    if (launch_metadata_version(v) >= 2) {
        w.s32v(v.tires);
        write_s32s(w, v.opponent_tires, kMaxLaunchRows);
    }
    return w.finish();
}

u16 launch_metadata_version(const LaunchMetadata& v) {
    const bool tires = v.tires >= 0 || std::any_of(v.opponent_tires.begin(), v.opponent_tires.end(), [](s32 t) { return t >= 0; });
    return tires ? 2 : 1;
}

LaunchMetadata parse_launch_metadata(ByteSpan bytes, u16 version) {
    need(version == 1 || version == 2, "unsupported GLCH version");
    Reader r(bytes);
    LaunchMetadata v;
    v.mode = r.str32(64), v.race_code = r.str32(128), v.event = r.str32(128), v.course = r.str32(128);
    v.car = r.str32(256), v.car_class = r.str32(128), v.page = r.str32(256), v.resume_set = r.str32(64), v.resume_page = r.str32(256);
    v.resume_focus = r.s32v();
    v.practice = boolean(r, "GLCH practice");
    v.phase = r.u8v();
    need(v.phase <= 1, "invalid GLCH phase");
    need(r.u16v() == 0, "GLCH reserved bytes nonzero");
    v.difficulty = r.s32v(), v.time_limit_s = r.s32v(), v.transmission = r.s32v(), v.tire_mode = r.s32v(), v.assist = r.s32v();
    v.lead_car = boolean(r, "GLCH lead car");
    v.racing_gearbox = boolean(r, "GLCH racing gearbox");
    v.car_condition = boolean(r, "GLCH car condition");
    need(r.u8v() == 0, "GLCH reserved byte nonzero");
    v.car_odometer = r.u32v(), v.car_wear_bits = r.u32v(), v.car_oil_bits = r.u32v();
    v.garage_car = r.s32v();
    v.car_parts_present = boolean(r, "GLCH car parts present");
    for (u64& x : v.car_parts) x = r.u64v();
    v.car_settings_present = boolean(r, "GLCH car settings present");
    v.car_settings = read_s32s(r, 128, "car settings");
    v.car_model = r.str32(128), v.car_wheel = r.str32(256);
    v.car_color = r.s32v();
    v.opponents = read_strings(r, kMaxLaunchRows, "opponents", 256);
    v.opponent_paints = read_s32s(r, kMaxLaunchRows, "opponent paints");
    v.opponent_skills = read_strings(r, kMaxLaunchRows, "opponent skills", 128);
    v.no_rubber_band = boolean(r, "GLCH no rubber band");
    v.grid_by_power = boolean(r, "GLCH grid by power");
    v.listed_grid = boolean(r, "GLCH listed grid");
    v.big_field = boolean(r, "GLCH big field");
    v.laps = r.s32v(), v.player_slot = r.s32v();
    v.expert_laps_x = r.s32v(), v.expert_wear_x = r.s32v(), v.expert_opponents = r.s32v();
    v.expert_catch_up = boolean(r, "GLCH expert catch up");
    v.expert_shuffle_grid = boolean(r, "GLCH expert shuffle grid");
    need(r.u16v() == 0, "GLCH reserved bytes nonzero");
    v.field_opponents = read_strings(r, kMaxLaunchRows, "field opponents", 256);
    v.field_colors = read_u32s(r, kMaxLaunchRows, "field colors");
    v.run_odometer = r.u32v(), v.run_wear_bits = r.u32v(), v.run_oil_bits = r.u32v();
    v.champ_round = r.s32v(), v.champ_rounds = r.s32v();
    v.champ_last = boolean(r, "GLCH championship last");
    need(r.u8v() == 0 && r.u16v() == 0, "GLCH reserved bytes nonzero");
    v.champ_points = read_s32s(r, kMaxLaunchRows + 1, "championship points");
    v.champ_table = read_s32s(r, kMaxLaunchRows, "championship table");
    v.base_save_existed = boolean(r, "GLCH base save existed");
    for (unsigned k = 0; k < 7; ++k) need(r.u8v() == 0, "GLCH reserved byte nonzero");
    Bytes base = r.bytes(32), live = r.bytes(32);
    std::copy(base.begin(), base.end(), v.base_save_state_sha256.begin());
    std::copy(live.begin(), live.end(), v.capture_live_state_sha256.begin());
    v.career_delta_lines = read_strings(r, kMaxCareerDeltaLines, "career delta", 8192);
    v.practice_best = read_u32s(r, kMaxLaunchRows, "practice best");
    v.practice_grid = read_s32s(r, kMaxLaunchRows, "practice grid");
    v.practice_entry_best = read_u32s(r, kMaxLaunchRows, "practice entry best");
    v.license_best_valid = boolean(r, "GLCH license best valid");
    v.license_best_medal = r.s32v();
    need(v.license_best_medal >= -1 && v.license_best_medal <= 2, "invalid GLCH license medal");
    v.license_best_time_bits = r.u64v();
    v.shuffle_grid_seed_valid = boolean(r, "GLCH shuffle seed valid");
    v.shuffle_grid_seed = r.u32v();
    v.run_recorded = boolean(r, "GLCH run recorded");
    v.any_run_recorded = boolean(r, "GLCH any run recorded");
    v.laps_ms = read_u32s(r, kMaxLaunchLaps, "laps");
    v.lap_begin_step = r.u32v(), v.lap_steps = r.u32v(), v.best_lap_begin = r.u32v(), v.best_lap_end = r.u32v();
    need(v.best_lap_begin <= v.best_lap_end, "GLCH best lap range is reversed");
    v.clock_bits = r.u64v(), v.license_start_bits = r.u64v(), v.flying_go_bits = r.u64v(), v.trip_bits = r.u64v();
    for (u64 bits : {v.clock_bits, v.license_start_bits, v.flying_go_bits, v.trip_bits})
        need((bits >> 52 & 0x7FF) != 0x7FF, "GLCH run clock is not finite");
    v.top_speed_bits = r.u32v(), v.hud_top_speed_bits = r.u32v();
    for (u32 bits : {v.top_speed_bits, v.hud_top_speed_bits}) need((bits >> 23 & 0xFF) != 0xFF, "GLCH run speed is not finite");
    v.opponent_trips_m = read_u32s(r, kMaxLaunchRows, "opponent trips");
    v.best_run_time_bits = r.u64v(), v.ghost_time_bits = r.u64v();
    for (u64 bits : {v.best_run_time_bits, v.ghost_time_bits}) need((bits >> 52 & 0x7FF) != 0x7FF, "GLCH run time is not finite");
    for (s32& ms : v.session_best_ms) ms = s32(r.u32v()), need(ms >= -1, "GLCH session best is negative");
    need(r.u16v() == 0 && r.u32v() == 0, "GLCH reserved tail nonzero");
    if (version >= 2) {
        v.tires = r.s32v();
        v.opponent_tires = read_s32s(r, kMaxLaunchRows, "opponent tires");
    }
    r.require_done("GLCH");
    auto tire_stage = [](s32 t) { return t >= -1 && t <= 12; };
    need(tire_stage(v.tires) && std::all_of(v.opponent_tires.begin(), v.opponent_tires.end(), tire_stage), "invalid GLCH tire stage");
    need(v.opponent_tires.empty() || v.opponent_tires.size() == v.opponents.size(), "GLCH opponent tire count mismatch");
    const bool gt = v.mode == "go_race" || v.mode == "go_free_run" || v.mode == "go_license";
    need(gt || v.mode == "go_machine_test" || v.mode == "single_race" || v.mode == "time_trial" || v.mode == "free_run",
         "unsupported GLCH launch mode");
    need(v.mode != "go_free_run" || !v.course.empty(), "GLCH free run without its course");
    need((v.mode != "go_race" && v.mode != "go_license") || (!v.race_code.empty() && !v.event.empty()),
         "GLCH event identity is incomplete");
    // Quick race comes back to the main menu; every other launch to the menu page it came from, with its result.
    need(v.practice != 0 || (!v.resume_set.empty() && !v.resume_page.empty()), "GLCH launch navigation facts are incomplete");
    need(v.opponent_paints.empty() || v.opponent_paints.size() == v.opponents.size(), "GLCH opponent paint count mismatch");
    need(v.opponent_skills.empty() || v.opponent_skills.size() == v.opponents.size(), "GLCH opponent skill count mismatch");
    need(!v.car_parts_present || v.car_settings_present, "GLCH garage car parts without settings");
    // GLCH v1 pins the current CarSettings field vector exactly (52 words). If CarSettings grows,
    // bump the GLCH chunk version rather than silently dropping launch facts.
    need(!v.car_settings_present || v.car_settings.size() == 52, "GLCH car settings field count mismatch");
    need(v.practice != 0 || v.mode != "go_machine_test", "GLCH career machine test is not supported");
    need(v.practice == 0 || v.base_save_existed == 0, "GLCH practice launch with a career");
    need(v.practice != 0 || !gt || v.base_save_existed != 0, "GLCH career launch without a deterministic base save");
    need(v.base_save_existed != 0 || v.career_delta_lines.empty(), "GLCH career delta without its base save");
    if (v.champ_round > 0) {
        need(v.champ_rounds >= v.champ_round && !v.opponents.empty(), "invalid GLCH championship round facts");
        need(v.champ_points.size() == v.opponents.size() + 1, "GLCH championship points count mismatch");
    } else {
        need(v.champ_rounds == 0 && !v.champ_last && v.champ_points.empty(), "GLCH championship facts without a round");
    }
    const size_t field_rows = (v.field_opponents.empty() ? v.opponents.size() : v.field_opponents.size()) + 1;
    need(v.practice_best.empty() || v.practice_best.size() == field_rows, "GLCH practice best count mismatch");
    need(v.practice_entry_best.empty() || v.practice_entry_best.size() == field_rows, "GLCH practice entry best count mismatch");
    need(v.practice_grid.empty() || v.practice_grid.size() == field_rows, "GLCH practice grid count mismatch");
    need(v.player_slot >= -1 && v.player_slot < s32(field_rows), "GLCH player slot out of range");
    return v;
}

} // namespace gt3r::sim::exact::suspend
