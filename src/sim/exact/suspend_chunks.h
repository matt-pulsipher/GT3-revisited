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

constexpr u32 kFeatureSoloRecorders = 1u << 0;
constexpr u32 kFeatureGhostCar = 1u << 1;
constexpr u32 kFeatureDataLogger = 1u << 2;
constexpr u32 kFeaturePointToPoint = 1u << 3;
constexpr u32 kFeatureLaterBuild = 1u << 4;
constexpr u32 kFeatureElectricDrive = 1u << 5;
constexpr u32 kFeatureLeafParticles = 1u << 6;
constexpr u32 kKnownFeatureFlags = 0x7f;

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
