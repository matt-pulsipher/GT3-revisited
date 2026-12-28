#pragma once

// Strict fixed-order codecs for the small suspend metadata chunks. These
// structures are transport/schema representations: compatibility and duplicated-fact decisions are made by
// race/suspend_checkpoint.

#include "base/bytes.h"

#include <array>
#include <string>
#include <vector>

namespace gt3r::sim::exact::suspend {

constexpr size_t kMaxStringBytes = 4096;
constexpr size_t kMaxModRows = 256;

struct ModIdentity {
    std::string id;
    std::string version;
    s32 priority = 0;
};

struct Identity {
    std::string app_version;
    std::string git_commit;
    u8 git_dirty = 2; // 0 clean, 1 dirty, 2 unknown
    std::string platform;
    u64 created_unix_seconds = 0;
    u32 tick_hz = 0;
    std::string disc_key;
    std::array<u8, 8> disc_digest{};
    std::string disc_serial;
    std::string disc_version;
    u8 video_mode = 0; // 0 unknown, 1 NTSC, 2 PAL
    std::string region_key;
    bool disc_modified = false;
    u64 program_fingerprint = 0;
    u64 data_fingerprint = 0;
    u8 program_ordinal = 0;
    std::string mod_manifest_kind;
    std::array<u8, 32> mod_manifest_sha256{};
    std::vector<ModIdentity> mods;
};

struct Context {
    u64 checkpoint_tick = 0;
    u32 race_clock = 0;
    u32 steps_per_second = 0;
    u8 conductor = 0;
    u8 course_category = 0;
    std::string course_label;
    u64 course_content_fingerprint = 0;
    std::string event_label;
    u64 event_record_fingerprint = 0;
    std::string player_car_label;
    u32 player_entry_index = 0;
    u32 car_count = 0;
    s32 laps = 0;
    u64 checkpoint_hash = 0;
    u64 input_prefix_frame_count = 0;
    u64 snapshot_tick = 0;
    u8 creation_reason = 3; // 1 manual pause, 2 mobile background, 3 diagnostic/test
    u64 generation = 0;
    u32 feature_flags = 0;
};

struct ResumeMetadata {
    std::string display_title;
    std::string course_display_label;
    std::string player_car_display_label;
    u64 race_elapsed_ms = 0;
    u8 origin = 3;
    u8 camera_view = 255;
    u8 gearbox_ui = 255;
    u32 presentation_flags = 0;
    // Which run this is: drawn at its first suspend, kept through every later one, so the saves of one run are told from
    // another's (race::suspend::SuspendSaves).
    u64 run_id = 0;
};

// GPNT version 1: presentation-only paint rows in canonical GRCP entry order. `paint` is the final catalog paint
// index visible for that entry; `color` is the catalog color id at that index when the loaded color table has one.
// 0xFFFFFFFF means unset/default. No paint seed is stored: resume adopts these final rows and never redraws them.
constexpr u32 kPaintUnset = 0xFFFFFFFFu;
struct PaintRow {
    u32 paint = kPaintUnset;
    u32 color = kPaintUnset;
    bool operator==(const PaintRow&) const = default;
};
struct PaintMetadata {
    std::vector<PaintRow> entries;
    bool operator==(const PaintMetadata&) const = default;
};


constexpr size_t kMaxLaunchRows = 64;
constexpr size_t kMaxLaunchLaps = 65536;
constexpr size_t kMaxCareerDeltaLines = 2048;

// GLCH version 1: how the race was asked for and what its screen knew beyond the race itself, for every kind of launch (the
// arcade's, GT Mode's, Quick race's). A resume sets the race screen up from it as the menu's launch did, so a restart, the
// race after a free practice and the result are those of the race suspended. It is deliberately outside GRCP/GSNP, which
// remain exact-race truth. Numeric fields use the menu request's signed integer shapes; float and double facts are stored
// as their exact IEEE bit patterns.
struct LaunchMetadata {
    std::string mode, race_code, event, course, car, car_class, page;
    std::string resume_set, resume_page;
    s32 resume_focus = -1;
    u8 practice = 0; // a Quick race launch: nothing goes into the game's save
    u8 phase = 0;    // 0 race/test/run, 1 pre-race free practice
    s32 difficulty = -1, time_limit_s = 0, transmission = -1, tire_mode = -1, assist = -1;
    u8 lead_car = 0, racing_gearbox = 0;
    u8 car_condition = 0;
    u32 car_odometer = 0, car_wear_bits = 0, car_oil_bits = 0;
    s32 garage_car = -1;
    u8 car_parts_present = 0;
    std::array<u64, 27> car_parts{};
    u8 car_settings_present = 0;
    std::vector<s32> car_settings;
    std::string car_model, car_wheel;
    s32 car_color = 0;
    std::vector<std::string> opponents, opponent_skills;
    std::vector<s32> opponent_paints;
    u8 no_rubber_band = 0, grid_by_power = 0, listed_grid = 0, big_field = 0;
    s32 laps = 0, player_slot = -1;
    s32 expert_laps_x = 1, expert_wear_x = 0, expert_opponents = 0;
    u8 expert_catch_up = 1, expert_shuffle_grid = 0;
    // The field as the race screen has it, the opponents' car labels with their parts (an arcade race draws its own: no
    // `opponents` in its request), and the event's colors for them (empty: none).
    std::vector<std::string> field_opponents;
    std::vector<u32> field_colors;
    // The engine condition this run started with (a visit's later runs start where the one before ended).
    u32 run_odometer = 0, run_wear_bits = 0, run_oil_bits = 0;
    s32 champ_round = 0, champ_rounds = 0;
    u8 champ_last = 0;
    std::vector<s32> champ_points, champ_table;
    // The game's save the race belongs to: required for GT Mode's races and an arcade race in a garage car, absent else.
    u8 base_save_existed = 0;
    // The saved game at the suspend and the game in memory then, each without what the arcade changes by itself
    // (race/suspend_gt_mode.cpp, career_sha256).
    std::array<u8, 32> base_save_state_sha256{};
    std::array<u8, 32> capture_live_state_sha256{};
    // Canonical save-text records constituting the scoped in-memory delta (day/ride/player/expert/championship,
    // the ride garage-car group, and touched ranking rows). Never a whole GameState dump.
    std::vector<std::string> career_delta_lines;
    std::vector<u32> practice_best, practice_entry_best;
    std::vector<s32> practice_grid;
    u8 license_best_valid = 0;
    s32 license_best_medal = -1;
    u64 license_best_time_bits = 0;
    u8 shuffle_grid_seed_valid = 0;
    u32 shuffle_grid_seed = 0;
    u8 run_recorded = 0, any_run_recorded = 0;
    // What the race screen counted of the run so far: the player's laps (ms), the step its current lap began on and the
    // lap's steps, the recording's best lap (steps, [begin, end)), clocks in s and trips in m (double bits), speeds in km/h
    // (float bits), and the opponents' trips (m).
    std::vector<u32> laps_ms;
    u32 lap_begin_step = 0, lap_steps = 0, best_lap_begin = 0, best_lap_end = 0;
    u64 clock_bits = 0, license_start_bits = 0, flying_go_bits = 0, trip_bits = 0;
    u32 top_speed_bits = 0, hud_top_speed_bits = 0;
    std::vector<u32> opponent_trips_m;
    // A solo visit's best run and its ghost: their times (s, double bits; negative: none). Their runs are GBRN and GGHO.
    u64 best_run_time_bits = 0xBFF0000000000000ull, ghost_time_bits = 0xBFF0000000000000ull;
    // The visit's fastest times over its runs (ms, -1: none): the player's best lap's splits and that lap, and any car's
    // fastest lap.
    std::array<s32, 6> session_best_ms{-1, -1, -1, -1, -1, -1};
    // Version 2 (written only when a car has them): Quick race's tyre choices, the player's car's tyre stage and each
    // opponent's in `opponents` order (GameRequest::tires / opponent_tires; -1 the car's own).
    s32 tires = -1;
    std::vector<s32> opponent_tires;
};

// The GLCH chunk version `v` is written with: 2 when it holds tyre choices, else 1 (as builds without them write it).
u16 launch_metadata_version(const LaunchMetadata& v);
Bytes encode_launch_metadata(const LaunchMetadata& v);
LaunchMetadata parse_launch_metadata(ByteSpan bytes, u16 version = 1);

constexpr u32 kFeatureSoloRecorders = 1u << 0;
constexpr u32 kFeatureGhostCar = 1u << 1;
constexpr u32 kFeatureDataLogger = 1u << 2;
constexpr u32 kFeaturePointToPoint = 1u << 3;
constexpr u32 kFeatureLaterBuild = 1u << 4;
constexpr u32 kFeatureElectricDrive = 1u << 5;
constexpr u32 kFeatureLeafParticles = 1u << 6;
constexpr u32 kFeatureEventRules = 1u << 7;
constexpr u32 kKnownFeatureFlags = 0xff;

// Strict fixed-order chunk codecs. Every parse rejects trailing bytes and out-of-range enum/boolean/reserved values.
Bytes encode_identity(const Identity& v);
Identity parse_identity(ByteSpan bytes);
Bytes encode_context(const Context& v);
Context parse_context(ByteSpan bytes);
Bytes encode_resume_metadata(const ResumeMetadata& v);
ResumeMetadata parse_resume_metadata(ByteSpan bytes);
Bytes encode_paint_metadata(const PaintMetadata& v);
PaintMetadata parse_paint_metadata(ByteSpan bytes);

// Shared scalar helpers for these chunks and exact_snapshot's sections. Writer/Reader are deterministic little-endian
// bounded cursors; they throw FormatError rather than reading or writing past their bounds.
class Writer {
public:
    void u8v(u32 v);
    void u16v(u32 v);
    void u32v(u32 v);
    void u64v(u64 v);
    void s32v(s32 v) { u32v(u32(v)); }
    void bytes(ByteSpan v);
    void str32(const std::string& v, size_t maximum = kMaxStringBytes);
    void bytes32(ByteSpan v, size_t maximum = kMaxStringBytes);
    Bytes finish() const { return out; }
    size_t size() const { return out.size(); }
private:
    Bytes out;
};

class Reader {
public:
    explicit Reader(ByteSpan bytes) : input(bytes) {}
    u8 u8v();
    u16 u16v();
    u32 u32v();
    u64 u64v();
    s32 s32v() { return s32(u32v()); }
    Bytes bytes(size_t n);
    std::string str32(size_t maximum = kMaxStringBytes);
    Bytes bytes32(size_t maximum = kMaxStringBytes);
    bool done() const { return at == input.size(); }
    size_t remaining() const { return input.size() - at; }
    void require_done(const char* what) const;
private:
    ByteSpan input;
    size_t at = 0;
};

} // namespace gt3r::sim::exact::suspend
