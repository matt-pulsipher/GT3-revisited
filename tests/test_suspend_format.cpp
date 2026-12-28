// Strict transport and metadata schema tests for the suspend checkpoint container.

#include "test_framework.h"

#include "sim/exact/car_fields.h"
#include "sim/exact/car_record.h"
#include "sim/exact/exact_snapshot.h"
#include "sim/exact/suspend_chunks.h"
#include "sim/exact/suspend_container.h"
#include "race/suspend_gt_mode.h"
#include "race/suspend_modes.h"
#include "game/gt_save.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <type_traits>

using namespace gt3r;
namespace xs = sim::exact::suspend;

namespace {

bool throws_format(const std::function<void()>& f) {
    try {
        f();
    } catch (const FormatError&) {
        return true;
    }
    return false;
}

xs::Identity identity_fixture() {
    xs::Identity id;
    id.app_version = "test-app";
    id.git_commit = "0123456789abcdef";
    id.git_dirty = 1;
    id.platform = "Linux";
    id.created_unix_seconds = 1234567890;
    id.tick_hz = 60;
    id.disc_key = "us";
    for (size_t k = 0; k < id.disc_digest.size(); ++k) id.disc_digest[k] = u8(0xA0 + k);
    id.disc_serial = "PBPX-955.03";
    id.disc_version = "1.00";
    id.video_mode = 1;
    id.region_key = "us";
    id.disc_modified = true;
    id.program_fingerprint = 0x1122334455667788ull;
    id.data_fingerprint = 0x8877665544332211ull;
    id.program_ordinal = 0;
    id.mod_manifest_kind = "structural-v1";
    for (size_t k = 0; k < id.mod_manifest_sha256.size(); ++k) id.mod_manifest_sha256[k] = u8(k);
    id.mods.push_back({"mod-one", "1.2", -3});
    id.mods.push_back({"mod-two", "", 0});
    return id;
}

xs::Context context_fixture() {
    xs::Context c;
    c.checkpoint_tick = 1234;
    c.race_clock = 567890;
    c.steps_per_second = 60;
    c.conductor = 0;
    c.course_category = 1;
    c.course_label = "trialmountain";
    c.course_content_fingerprint = 0xAAAABBBBCCCCDDDDull;
    c.event_label = "AT020001";
    c.event_record_fingerprint = 0x1111222233334444ull;
    c.player_car_label = "r34_gtr_v_99";
    c.player_entry_index = 0;
    c.car_count = 6;
    c.laps = 3;
    c.checkpoint_hash = 0xFFEEDDCCBBAA9988ull;
    c.input_prefix_frame_count = c.checkpoint_tick;
    c.snapshot_tick = c.checkpoint_tick;
    c.creation_reason = 3;
    c.generation = 9;
    c.feature_flags = xs::kFeatureSoloRecorders | xs::kFeatureGhostCar;
    return c;
}


u32 le32_at(ByteSpan b, size_t at) {
    return u32(b[at]) | u32(b[at + 1]) << 8 | u32(b[at + 2]) << 16 | u32(b[at + 3]) << 24;
}

void put32(Bytes& b, size_t at, u32 v) {
    for (unsigned k = 0; k < 4; ++k) b[at + k] = u8(v >> (8 * k));
}

void put64(Bytes& b, size_t at, u64 v) {
    for (unsigned k = 0; k < 8; ++k) b[at + k] = u8(v >> (8 * k));
}

void repair_container_crcs(Bytes& file) {
    const u32 count = le32_at(file, 24);
    put32(file, 32, xs::crc32_ieee(ByteSpan(file.data() + xs::kHeaderFixedBytes, xs::kDirectoryEntryBytes * count)));
    put32(file, 36, xs::crc32_ieee(ByteSpan(file.data(), 36)));
}

Bytes patched_entry32(const Bytes& file, size_t entry, size_t field, u32 value) {
    Bytes out = file;
    put32(out, xs::kHeaderFixedBytes + xs::kDirectoryEntryBytes * entry + field, value);
    repair_container_crcs(out);
    return out;
}

Bytes patched_entry64(const Bytes& file, size_t entry, size_t field, u64 value) {
    Bytes out = file;
    put64(out, xs::kHeaderFixedBytes + xs::kDirectoryEntryBytes * entry + field, value);
    repair_container_crcs(out);
    return out;
}

Bytes sample_container() {
    const xs::Identity id = identity_fixture();
    const xs::Context ctx = context_fixture();
    xs::ResumeMetadata rt;
    rt.display_title = "Sunday Cup";
    rt.course_display_label = "Trial Mountain";
    rt.player_car_display_label = "Skyline";
    rt.race_elapsed_ms = 123456;
    rt.origin = 3;
    std::array<xs::WriteChunk,5> chunks = {{
        {xs::tag("GTID"),1,true,false,xs::encode_identity(id)},
        {xs::tag("GCTX"),1,true,false,xs::encode_context(ctx)},
        {xs::tag("GRCP"),1,true,true,Bytes(2048,0x5A)},
        {xs::tag("GSNP"),1,true,true,Bytes(4096,0xA5)},
        {xs::tag("GRTX"),1,true,false,xs::encode_resume_metadata(rt)},
    }};
    return xs::write_container(chunks);
}

} // namespace

TEST(suspend_metadata_round_trip) {
    const xs::Identity id = identity_fixture();
    const xs::Identity id2 = xs::parse_identity(xs::encode_identity(id));
    CHECK(id2.app_version == id.app_version && id2.git_commit == id.git_commit && id2.git_dirty == id.git_dirty);
    CHECK(id2.platform == id.platform && id2.created_unix_seconds == id.created_unix_seconds && id2.tick_hz == id.tick_hz);
    CHECK(id2.disc_key == id.disc_key && id2.disc_digest == id.disc_digest && id2.disc_serial == id.disc_serial);
    CHECK(id2.disc_version == id.disc_version && id2.video_mode == id.video_mode && id2.region_key == id.region_key);
    CHECK(id2.disc_modified == id.disc_modified && id2.program_fingerprint == id.program_fingerprint);
    CHECK(id2.data_fingerprint == id.data_fingerprint && id2.program_ordinal == id.program_ordinal);
    CHECK(id2.mod_manifest_kind == id.mod_manifest_kind && id2.mod_manifest_sha256 == id.mod_manifest_sha256);
    CHECK(id2.mods.size() == 2 && id2.mods[0].id == "mod-one" && id2.mods[0].priority == -3);

    const xs::Context ctx = context_fixture();
    const xs::Context c2 = xs::parse_context(xs::encode_context(ctx));
    CHECK(c2.checkpoint_tick == ctx.checkpoint_tick && c2.race_clock == ctx.race_clock);
    CHECK(c2.steps_per_second == ctx.steps_per_second && c2.conductor == ctx.conductor);
    CHECK(c2.course_label == ctx.course_label && c2.course_content_fingerprint == ctx.course_content_fingerprint);
    CHECK(c2.event_label == ctx.event_label && c2.event_record_fingerprint == ctx.event_record_fingerprint);
    CHECK(c2.player_car_label == ctx.player_car_label && c2.player_entry_index == ctx.player_entry_index);
    CHECK(c2.car_count == ctx.car_count && c2.laps == ctx.laps && c2.checkpoint_hash == ctx.checkpoint_hash);
    CHECK(c2.input_prefix_frame_count == ctx.input_prefix_frame_count && c2.snapshot_tick == ctx.snapshot_tick);
    CHECK(c2.creation_reason == ctx.creation_reason && c2.generation == ctx.generation && c2.feature_flags == ctx.feature_flags);

    xs::ResumeMetadata rt;
    rt.display_title = "t", rt.course_display_label = "c", rt.player_car_display_label = "p";
    rt.race_elapsed_ms = 42, rt.origin = 2, rt.camera_view = 3, rt.gearbox_ui = 1, rt.presentation_flags = 77;
    const xs::ResumeMetadata r2 = xs::parse_resume_metadata(xs::encode_resume_metadata(rt));
    CHECK(r2.display_title == rt.display_title && r2.course_display_label == rt.course_display_label);
    CHECK(r2.player_car_display_label == rt.player_car_display_label && r2.race_elapsed_ms == rt.race_elapsed_ms);
    CHECK(r2.origin == rt.origin && r2.camera_view == rt.camera_view && r2.gearbox_ui == rt.gearbox_ui);
    CHECK(r2.presentation_flags == rt.presentation_flags);

    xs::PaintMetadata paint;
    paint.entries = {{0, 0x12345678}, {3, 0x90ABCDEF}, {xs::kPaintUnset, xs::kPaintUnset}};
    const xs::PaintMetadata p2 = xs::parse_paint_metadata(xs::encode_paint_metadata(paint));
    CHECK(p2 == paint);
}

TEST(suspend_metadata_strict_scalars) {
    xs::Identity id = identity_fixture();
    Bytes encoded = xs::encode_identity(id);
    encoded.push_back(0);
    CHECK(throws_format([&] { xs::parse_identity(encoded); }));
    encoded = xs::encode_identity(id);
    // git_dirty is after two length-prefixed strings: locate the value written as 1.
    size_t at = 4 + id.app_version.size() + 4 + id.git_commit.size();
    encoded[at] = 9;
    CHECK(throws_format([&] { xs::parse_identity(encoded); }));
    xs::Context ctx = context_fixture();
    ctx.feature_flags = xs::kFeatureEventRules;
    CHECK(xs::parse_context(xs::encode_context(ctx)).feature_flags == xs::kFeatureEventRules);
    ctx.feature_flags = xs::kKnownFeatureFlags + 1;
    CHECK(throws_format([&] { xs::encode_context(ctx); }));
    Bytes bad = xs::encode_context(context_fixture());
    bad.back() = 1;
    CHECK(throws_format([&] { xs::parse_context(bad); }));
    id.app_version = std::string(1, char(0xC0));
    CHECK(throws_format([&] { xs::encode_identity(id); }));
    encoded = xs::encode_identity(identity_fixture());
    encoded[4] = 0xC0;
    CHECK(throws_format([&] { xs::parse_identity(encoded); }));
    encoded = xs::encode_identity(identity_fixture());
    encoded[4] = 0xE0, encoded[5] = 0x80, encoded[6] = 0x80;
    CHECK(throws_format([&] { xs::parse_identity(encoded); }));
    ctx = context_fixture();
    ctx.conductor = 9;
    CHECK(throws_format([&] { xs::encode_context(ctx); }));
    bad = xs::encode_context(context_fixture());
    bad[16] = 9;
    CHECK(throws_format([&] { xs::parse_context(bad); }));

    xs::PaintMetadata paint;
    paint.entries = {{1, 2}};
    Bytes paint_bytes = xs::encode_paint_metadata(paint);
    CHECK(paint_bytes.size() == 12);
    paint_bytes.push_back(0);
    CHECK(throws_format([&] { xs::parse_paint_metadata(paint_bytes); }));
    paint_bytes = xs::encode_paint_metadata(paint);
    paint_bytes.pop_back();
    CHECK(throws_format([&] { xs::parse_paint_metadata(paint_bytes); }));
    paint.entries.resize(sim::exact::kMaxCars + 1);
    CHECK(throws_format([&] { xs::encode_paint_metadata(paint); }));
    paint_bytes = {2, 0, 0, 0, 1, 0, 0, 0};
    CHECK(throws_format([&] { xs::parse_paint_metadata(paint_bytes); }));
}

TEST(suspend_container_round_trip) {
    const Bytes file = sample_container();
    CHECK(file == sample_container());
    const xs::Container box = xs::parse_container(file);
    CHECK(box.chunks.size() == 5);
    CHECK(box.require(xs::tag("GTID")).payload == xs::encode_identity(identity_fixture()));
    CHECK(box.require(xs::tag("GCTX")).payload == xs::encode_context(context_fixture()));
    CHECK(box.require(xs::tag("GRCP")).compressed);
    CHECK(box.require(xs::tag("GRCP")).payload == Bytes(2048,0x5A));
    CHECK(box.require(xs::tag("GSNP")).payload == Bytes(4096,0xA5));
    std::array<xs::WriteChunk,2> with_optional = {{
        {xs::tag("GTID"),1,true,false,xs::encode_identity(identity_fixture())},
        {xs::tag("XOPT"),1,false,true,Bytes(32,7)},
    }};
    CHECK(xs::parse_container(xs::write_container(with_optional)).chunks.size() == 2);
    std::array<xs::WriteChunk,3> duplicate_optional = {{
        {xs::tag("GTID"),1,true,false,xs::encode_identity(identity_fixture())},
        {xs::tag("XOPT"),1,false,true,Bytes(32,7)},
        {xs::tag("XOPT"),1,false,true,Bytes(16,9)},
    }};
    CHECK(xs::parse_container(xs::write_container(duplicate_optional)).chunks.size() == 3);
}

TEST(suspend_container_compression_levels) {
    // The wire format records only zlib-wrapped deflate, never the effort level: a checkpoint written
    // at any level parses identically, and writers may pick per checkpoint (the background save's is faster).
    std::array<xs::WriteChunk,2> chunks = {{
        {xs::tag("GRCP"),1,true,true,Bytes(2048,0x5A)},
        {xs::tag("GSNP"),1,true,true,Bytes(4096,0xA5)},
    }};
    const Bytes level1 = xs::write_container(chunks, 1);
    const Bytes level6 = xs::write_container(chunks, 6);
    const Bytes level9 = xs::write_container(chunks, 9);
    CHECK(level1 != level6); // same payload, different deflate effort
    for (const Bytes& file : {level1, level6, level9}) {
        const xs::Container box = xs::parse_container(file);
        CHECK(box.require(xs::tag("GRCP")).payload == Bytes(2048,0x5A));
        CHECK(box.require(xs::tag("GSNP")).payload == Bytes(4096,0xA5));
        CHECK(box.require(xs::tag("GRCP")).compressed);
    }
    CHECK(throws_format([&] { xs::write_container(chunks, 0); }));
    CHECK(throws_format([&] { xs::write_container(chunks, 10); }));
}

TEST(suspend_container_rejects_corruption) {
    const Bytes good = sample_container();
    auto corrupt = [&](size_t at) {
        Bytes bad = good;
        bad[at] ^= 0x40;
        return bad;
    };
    CHECK(throws_format([&] { xs::parse_container(corrupt(0)); }));       // magic
    CHECK(throws_format([&] { xs::parse_container(corrupt(8)); }));       // version
    CHECK(throws_format([&] { xs::parse_container(corrupt(20)); }));      // total size
    CHECK(throws_format([&] { xs::parse_container(corrupt(28)); }));      // flags
    CHECK(throws_format([&] { xs::parse_container(corrupt(32)); }));      // directory CRC
    CHECK(throws_format([&] { xs::parse_container(corrupt(36)); }));      // header CRC
    CHECK(throws_format([&] { xs::parse_container(corrupt(45)); }));      // directory/schema bytes
    CHECK(throws_format([&] { xs::parse_container(corrupt(good.size() - 4)); })); // trailer magic
    for (size_t n : {size_t(0), size_t(10), size_t(39), good.size() - 17, good.size() - 1})
        CHECK(throws_format([&] { xs::parse_container(ByteSpan(good.data(), n)); }));
    // A compressed payload bit is caught by zlib's size/CRC validation.
    const xs::Container box = xs::parse_container(good);
    CHECK(throws_format([&] { xs::parse_container(corrupt(size_t(box.require(xs::tag("GRCP")).payload_offset) + 3)); }));
}

TEST(suspend_container_rejects_semantic_directory_corruption) {
    const Bytes good = sample_container();
    const xs::Container box = xs::parse_container(good);
    CHECK(throws_format([&] { xs::parse_container(patched_entry64(good, 1, 16, box.chunks[0].payload_offset)); })); // overlap
    CHECK(throws_format([&] { xs::parse_container(patched_entry32(good, 0, 12, 1)); }));                         // reserved word
    CHECK(throws_format([&] { xs::parse_container(patched_entry32(good, 0, 44, 1)); }));                         // reserved tail
    CHECK(throws_format([&] { xs::parse_container(patched_entry64(good, 4, 24, box.chunks[4].stored_bytes + 1)); })); // raw length
    CHECK(throws_format([&] { xs::parse_container(patched_entry64(good, 0, 32, xs::kMaxSmallChunkBytes + 1)); })); // decoded cap
    CHECK(throws_format([&] { xs::parse_container(patched_entry64(good, 0, 16, xs::kHeaderFixedBytes - 1)); }));   // header overlap
    CHECK(throws_format([&] { xs::parse_container(patched_entry64(good, 0, 16, good.size())); }));                 // outside payload
    CHECK(throws_format([&] { xs::parse_container(patched_entry32(good, 0, 8, 2)); }));                          // unknown flags
    Bytes compression = patched_entry32(good, 0, 8, 1);
    compression[xs::kHeaderFixedBytes + xs::kDirectoryEntryBytes * 0 + 6] = 3;
    repair_container_crcs(compression);
    CHECK(throws_format([&] { xs::parse_container(compression); }));
}

TEST(suspend_container_zstd_round_trip) {
    std::array<xs::WriteChunk,2> chunks = {{
        {xs::tag("GTID"),1,true,false,xs::encode_identity(identity_fixture())},
        {xs::tag("GRCP"),1,true,true,Bytes(8192,0)},
    }};
    for (size_t k = 0; k < chunks[1].decoded.size(); ++k) chunks[1].decoded[k] = u8((k * 31 + k / 17) & 0xff);
    const Bytes file = xs::write_container(chunks, 3, xs::Compression::Zstd);
    const std::vector<xs::DirectoryEntry> dir = xs::parse_container_directory(file);
    CHECK(dir.size() == 2);
    if (dir.size() != 2) return;
    CHECK(dir[1].compression == u16(xs::Compression::Zstd));
    const xs::Container box = xs::parse_container(file);
    CHECK(box.require(xs::tag("GRCP")).payload == chunks[1].decoded);
    CHECK(box.require(xs::tag("GRCP")).compression == u16(xs::Compression::Zstd));
    const Bytes again = xs::write_container(chunks, 3, xs::Compression::Zstd);
    CHECK(again == file);
}



TEST(suspend_mode_matrix) {
    using race::suspend::UiKind;
    CHECK(race::suspend::ui_kind_for_launch_mode("single_race") == UiKind::SingleRace);
    CHECK(race::suspend::ui_kind_for_launch_mode("time_trial") == UiKind::TimeTrial);
    CHECK(race::suspend::ui_kind_for_launch_mode("free_run") == UiKind::FreeRun);
    CHECK(race::suspend::ui_kind_for_launch_mode("go_machine_test") == UiKind::MachineTest);
    CHECK(race::suspend::ui_kind_for_launch_mode("go_race") == UiKind::GtRace);
    CHECK(race::suspend::ui_kind_for_launch_mode("go_free_run") == UiKind::GtFreeRun);
    CHECK(race::suspend::ui_kind_for_launch_mode("go_license") == UiKind::License);
    CHECK(race::suspend::ui_kind_for_launch_mode("go_preview") == UiKind::Unsupported);
    CHECK(race::suspend::ui_kind_launch_mode(UiKind::GtRace) == std::string("go_race"));
    CHECK(race::suspend::ui_kind_launch_mode(UiKind::GtFreeRun) == std::string("go_free_run"));
    CHECK(race::suspend::ui_kind_launch_mode(UiKind::License) == std::string("go_license"));
}

TEST(suspend_glch_round_trip_and_strict_mode) {
    xs::LaunchMetadata v;
    v.mode = "go_race";
    v.race_code = "GRVLM1";
    v.event = v.race_code;
    v.course = "trialmt";
    v.car = "r34_gtr_v_99";
    v.resume_set = "gt_mode";
    v.resume_page = "race/syn";
    v.page = "race/entry";
    v.resume_set = "gt_mode";
    v.resume_page = "root";
    v.laps = 3;
    v.player_slot = 2;
    v.opponents = {"a", "b"};
    v.opponent_paints = {1, 2};
    v.opponent_skills = {"normal", "fast"};
    v.base_save_existed = 1;
    v.base_save_state_sha256.fill(0x11);
    v.capture_live_state_sha256.fill(0x22);
    v.career_delta_lines = {"S day 12", "S ride 0"};
    v.practice_best = {61234, 62000, 63000};
    v.practice_grid = {0, 3, 1};
    v.practice_entry_best = {60222, 61111, 62333};
    v.shuffle_grid_seed_valid = 1;
    v.shuffle_grid_seed = 123456789;
    v.best_run_time_bits = std::bit_cast<u64>(61.5), v.ghost_time_bits = std::bit_cast<u64>(60.25);
    v.session_best_ms = {20000, 41000, -1, -1, 61500, 60900};
    const Bytes encoded = xs::encode_launch_metadata(v);
    const xs::LaunchMetadata out = xs::parse_launch_metadata(encoded);
    CHECK(out.mode == v.mode);
    CHECK(out.opponents == v.opponents);
    CHECK(out.practice_grid == v.practice_grid);
    CHECK(out.career_delta_lines == v.career_delta_lines);
    CHECK(out.shuffle_grid_seed == v.shuffle_grid_seed);
    CHECK(out.best_run_time_bits == v.best_run_time_bits && out.ghost_time_bits == v.ghost_time_bits);
    CHECK(out.session_best_ms == v.session_best_ms);
    xs::LaunchMetadata bad_best = v;
    bad_best.session_best_ms[4] = -2;
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad_best)); }));
    xs::LaunchMetadata no_time = v;
    no_time.ghost_time_bits = 0x7FF0000000000000ull;
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(no_time)); }));
    Bytes trailing = encoded;
    trailing.push_back(0);
    CHECK(throws_format([&] { xs::parse_launch_metadata(trailing); }));
    xs::LaunchMetadata bad = v;
    bad.mode = "go_preview";
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad = v;
    bad.practice = 1;
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));

    xs::LaunchMetadata event_defaulted = v;
    event_defaulted.course.clear();
    CHECK(xs::parse_launch_metadata(xs::encode_launch_metadata(event_defaulted)).course.empty());
    event_defaulted.mode = "go_free_run";
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(event_defaulted)); }));
}

// Quick race's tire choices travel in GLCH version 2 (the player's and each opponent's stage); a launch without them is
// written as version 1, as before, and a version 1 chunk reads as none chosen.
TEST(suspend_glch_quick_race_tires) {
    menu::flow::GameRequest r;
    r.mode = "single_race";
    r.race_code = r.event = "ANST0001";
    r.course = "trialmt";
    r.car = "r34_gtr_v_99";
    r.practice = true;
    r.opponents = {"a", "b", "c"};
    r.opponent_skills = {"ANST0001", "ANST0001", "ANST0001"};
    race::suspend::ShellState shell;
    xs::LaunchMetadata v = race::suspend::launch_metadata_from_request(r, shell);
    CHECK(xs::launch_metadata_version(v) == 1);
    const Bytes plain = xs::encode_launch_metadata(v);
    CHECK(xs::parse_launch_metadata(plain, 1).tires == -1);
    r.tires = 9;
    r.opponent_tires = {-1, 7, 11};
    v = race::suspend::launch_metadata_from_request(r, shell);
    CHECK(xs::launch_metadata_version(v) == 2);
    const Bytes encoded = xs::encode_launch_metadata(v);
    const menu::flow::GameRequest back = race::suspend::request_from_launch_metadata(xs::parse_launch_metadata(encoded, 2));
    CHECK(back.tires == 9 && back.opponent_tires == r.opponent_tires);
    CHECK(throws_format([&] { xs::parse_launch_metadata(encoded, 1); })); // (the choices are no version 1 bytes)
    CHECK(throws_format([&] { xs::parse_launch_metadata(plain, 2); }));
    CHECK(throws_format([&] { xs::parse_launch_metadata(plain, 3); }));
    xs::LaunchMetadata bad = v;
    bad.opponent_tires = {9};
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad), 2); }));
    bad = v;
    bad.tires = 25;
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad), 2); }));
}

TEST(suspend_glch_request_shell_round_trip) {
    menu::flow::GameRequest r;
    r.mode = "go_race";
    r.race_code = "Gsyn_e_0001";
    r.event = r.race_code;
    r.course = "syn_ring";
    r.car = "syn_coupe_01";
    r.page = "race/syn_entry";
    r.menu_return_set = "gt_mode";
    r.menu_return_page = "race/syn";
    r.menu_return_focus = 2;
    r.transmission = 1;
    r.assist = 0;
    r.lead_car = true;
    r.car_condition = true;
    r.car_odometer = 123456;
    r.car_wear_m = 12.5f;
    r.car_oil_m = 2000.0f;
    r.garage_car = 0;
    sim::CarSettings settings;
    settings.gears[3] = 3210;
    settings.final_drive = 4567;
    settings.turbo[2] = 88;
    settings.camber[0] = -12;
    settings.lsd[4] = 44;
    settings.ascc[1] = 9;
    r.car_settings = settings;
    r.car_parts = std::array<u64, 27>{};
    (*r.car_parts)[3] = 0x123456789abcdef0ull;
    r.car_model = "sy0001";
    r.car_wheel = "wheel/syn";
    r.car_color = 2;
    r.opponents = {"opp_a", "opp_b"};
    r.opponent_paints = {3, 4};
    r.opponent_skills = {"fast", "slow"};
    r.no_rubber_band = true;
    r.grid_by_power = true;
    r.big_field = true;
    r.laps = 4;
    r.player_slot = 1;
    r.expert_laps_x = 2;
    r.expert_wear_x = 3;
    r.expert_opponents = 1;
    r.expert_catch_up = false;
    r.expert_shuffle_grid = true;
    r.champ_round = 2;
    r.champ_rounds = 3;
    r.champ_last = false;
    r.champ_points = {9, 7, 5};
    r.champ_table = {10, 6, 4, 3, 2, 1};

    race::suspend::ShellState shell;
    shell.pre_race_free_practice = true;
    shell.practice_best = {60000, 61000, 62000};
    shell.practice_entry_best = {59000, 61000, 62000};
    shell.practice_grid = {0, 2, 1};
    shell.license_best_valid = true;
    shell.license_best_medal = 1;
    shell.license_best_time = 42.5;
    shell.shuffle_grid_seed = 7654321;
    shell.run_recorded = true;
    shell.any_run_recorded = true;

    const sim::exact::suspend::LaunchMetadata lm = race::suspend::launch_metadata_from_request(r, shell);
    const menu::flow::GameRequest out = race::suspend::request_from_launch_metadata(lm);
    CHECK(out.mode == r.mode && out.race_code == r.race_code && out.course == r.course && out.car == r.car);
    CHECK(out.menu_return_set == r.menu_return_set && out.menu_return_page == r.menu_return_page &&
          out.menu_return_focus == r.menu_return_focus);
    CHECK(out.car_condition && out.car_odometer == r.car_odometer);
    CHECK(out.car_wear_m == r.car_wear_m && out.car_oil_m == r.car_oil_m);
    CHECK(out.car_parts && (*out.car_parts)[3] == (*r.car_parts)[3]);
    CHECK(out.car_settings.has_value());
    if (out.car_settings) {
        CHECK(out.car_settings->gears[3] == 3210);
        CHECK(out.car_settings->final_drive == 4567);
        CHECK(out.car_settings->turbo[2] == 88);
        CHECK(out.car_settings->camber[0] == -12);
        CHECK(out.car_settings->lsd[4] == 44);
        CHECK(out.car_settings->ascc[1] == 9);
    }
    CHECK(out.opponents == r.opponents && out.opponent_paints == r.opponent_paints &&
          out.opponent_skills == r.opponent_skills);
    CHECK(out.no_rubber_band && out.grid_by_power && out.big_field && out.laps == 4 && out.player_slot == 1);
    CHECK(out.expert_laps_x == 2 && out.expert_wear_x == 3 && !out.expert_catch_up && out.expert_shuffle_grid);
    CHECK(out.champ_round == 2 && out.champ_rounds == 3 && out.champ_points == r.champ_points &&
          out.champ_table == r.champ_table);

    // The inverse conversion is byte-stable for the launch facts, including the exact 52-word settings vector.
    const sim::exact::suspend::LaunchMetadata again = race::suspend::launch_metadata_from_request(out, shell);
    CHECK(again.car_settings == lm.car_settings);
    CHECK(again.practice_best == lm.practice_best && again.practice_grid == lm.practice_grid);
    CHECK(again.license_best_time_bits == lm.license_best_time_bits);
}

// An arcade race: its field is drawn at the launch, so the shell keeps it, with the practice before it and the car's wear.
TEST(suspend_glch_arcade_shell_round_trip) {
    menu::flow::GameRequest r;
    r.mode = "single_race";
    r.race_code = r.event = "M1000";
    r.course = "syn_ring";
    r.car = "syn_coupe_01";
    r.car_class = "A";
    r.menu_return_set = "arcade", r.menu_return_page = "course", r.menu_return_focus = 3;
    CHECK(!race::suspend::career_launch(r));
    race::suspend::ShellState shell;
    shell.field_opponents = {"a", "b", "c"};
    shell.field_colors = {7, 8, 9};
    shell.practice_grid = {2, 0, 1, 3};
    shell.practice_best = {60000, 61000, 62000, 63000};
    shell.run_condition = {4321, 10.5f, 20.25f};
    shell.any_run_recorded = true;
    shell.lap_times = {64.441, 50.655};
    shell.lap_begin_step = 7000, shell.lap_steps = 120, shell.best_lap_begin = 4000, shell.best_lap_end = 7000;
    shell.clock = 75.25, shell.license_start = 1.5, shell.flying_go = -1, shell.trip_m = 4321.5;
    shell.top_speed_kmh = 181.5f, shell.hud_top_kmh = 182.5f;
    shell.opponent_trips_m = {1000, 2000, 3000};
    const xs::LaunchMetadata out =
        xs::parse_launch_metadata(xs::encode_launch_metadata(race::suspend::launch_metadata_from_request(r, shell)));
    const menu::flow::GameRequest back = race::suspend::request_from_launch_metadata(out);
    CHECK(back.mode == r.mode && back.car_class == "A" && back.opponents.empty());
    CHECK(back.menu_return_set == "arcade" && back.menu_return_page == "course" && back.menu_return_focus == 3);
    const race::suspend::ShellState s = race::suspend::shell_from_launch_metadata(out);
    CHECK(s.field_opponents == shell.field_opponents && s.field_colors == shell.field_colors);
    CHECK(s.practice_grid == shell.practice_grid && s.practice_best == shell.practice_best);
    CHECK(s.run_condition == shell.run_condition);
    CHECK(s.any_run_recorded && !s.run_recorded);
    CHECK(s.lap_times == shell.lap_times && s.opponent_trips_m == shell.opponent_trips_m);
    CHECK(s.lap_begin_step == 7000 && s.lap_steps == 120 && s.best_lap_begin == 4000 && s.best_lap_end == 7000);
    CHECK(s.clock == 75.25 && s.license_start == 1.5 && s.flying_go == -1 && s.trip_m == 4321.5);
    CHECK(s.top_speed_kmh == 181.5f && s.hud_top_kmh == 182.5f);
    r.garage_car = 0; // a garage car's miles go back to the game
    CHECK(race::suspend::career_launch(r));
    r.practice = true;
    CHECK(!race::suspend::career_launch(r));
}

TEST(suspend_glch_rejects_inconsistent_shell_shapes) {
    xs::LaunchMetadata v;
    v.mode = "go_race";
    v.race_code = "GRVLM1";
    v.event = v.race_code;
    v.course = "trialmt";
    v.resume_set = "gt_mode";
    v.resume_page = "race/syn";
    v.opponents = {"a", "b"};
    v.base_save_existed = 1;
    v.base_save_state_sha256.fill(0x11);
    v.capture_live_state_sha256.fill(0x22);
    v.career_delta_lines = {"S day 12"};

    xs::LaunchMetadata bad = v;
    bad.car_settings_present = 1;
    bad.car_settings.assign(51, 0);
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad = v;
    bad.practice_best = {60000};
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad = v;
    bad.champ_round = 1;
    bad.champ_rounds = 1;
    bad.champ_points = {0, 0}; // one missing: player plus two opponents
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad = v;
    bad.practice = 1;
    bad.mode = "go_license";
    bad.base_save_existed = 0;
    bad.career_delta_lines.clear();
    CHECK(!throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); })); // Quick race's license test
    bad.mode = "go_machine_test";
    CHECK(!throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad.practice = 0; // GT Mode's own machine tests are not suspended
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad.mode = "single_race"; // an arcade race needs no saved game, but a menu to return to
    CHECK(!throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad.resume_page.clear();
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad = v;
    bad.base_save_existed = 0; // a GT Mode race does need it
    bad.career_delta_lines.clear();
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
    bad = v;
    bad.resume_page.clear();
    CHECK(throws_format([&] { xs::parse_launch_metadata(xs::encode_launch_metadata(bad)); }));
}

TEST(suspend_gtmode_career_delta_reconstructs_scoped_live_state) {
    game::GameState base;
    base.credits = 10000;
    base.day = 4;
    base.player_name = "Driver";
    base.ride = 0;
    game::GarageCar car;
    car.serial = 1;
    car.car = "r34_gtr_v_99";
    car.color = 2;
    car.cond.odometer_m = 1234;
    base.garage.push_back(car);
    game::GameState live = base;
    live.day = 5;
    live.player_name = "Driver Two";
    live.garage[0].cond.dirt = 0.4f;
    game::RankEntry row;
    row.value = 61.25;
    row.car = car.car;
    row.day = 5;
    row.name = "Driver Two";
    row.stamp = 77;
    live.rankings["ct:trialmt"].push_back(row);
    const std::string base_text = game::save_to_text(base);
    const std::string live_text = game::save_to_text(live);
    const std::vector<std::string> delta = race::suspend::capture_career_delta(base_text, live_text, 0, {"ct:trialmt"}, {});
    CHECK(!delta.empty());
    CHECK(race::suspend::apply_career_delta(base_text, delta) == live_text);
    game::GameState divergent = live;
    divergent.credits += 10; // deliberately outside the scoped race-visit delta
    CHECK(race::suspend::apply_career_delta(base_text, delta) != game::save_to_text(divergent));
}


TEST(suspend_gtmode_career_delta_inserts_new_ride_car) {
    game::GameState base;
    base.credits = 10000;
    base.day = 4;
    base.player_name = "Driver";
    base.ride = 0;
    game::GarageCar oldcar;
    oldcar.serial = 1;
    oldcar.car = "integra_type_r_98";
    base.garage.push_back(oldcar);

    // GT Mode puts a newly bought/won car first. The scoped delta carries only that ride-car record;
    // reconstruction must insert it and shift the existing garage rather than overwrite index 0.
    game::GameState live = base;
    live.day = 5;
    live.ride = 0;
    game::GarageCar newcar;
    newcar.serial = 2;
    newcar.car = "r34_gtr_v_99";
    newcar.color = 3;
    newcar.cond.odometer_m = 321;
    live.garage.insert(live.garage.begin(), newcar);

    const std::string base_text = game::save_to_text(base);
    const std::string live_text = game::save_to_text(live);
    const std::vector<std::string> delta = race::suspend::capture_career_delta(base_text, live_text, 0, {}, {});
    CHECK(race::suspend::apply_career_delta(base_text, delta) == live_text);

    // If the same serial is already at the ride index, the record is a modification instead.
    game::GameState modified_base = live;
    game::GameState modified_live = live;
    modified_live.garage[0].cond.dirt = 0.5f;
    const std::vector<std::string> mod_delta = race::suspend::capture_career_delta(
        game::save_to_text(modified_base), game::save_to_text(modified_live), 0, {}, {});
    CHECK(race::suspend::apply_career_delta(game::save_to_text(modified_base), mod_delta) ==
          game::save_to_text(modified_live));
}


TEST(suspend_gtmode_career_delta_license_and_championship_rows) {
    game::GameState base;
    base.credits = 10000;
    base.day = 8;
    base.player_name = "Driver";
    base.ride = 0;
    game::GarageCar car;
    car.serial = 1;
    car.car = "r34_gtr_v_99";
    base.garage.push_back(car);
    base.championship.series = "champ";
    base.championship.next = 1;
    base.championship.races = {"one", "two"};
    base.championship.entrants = {"opp"};
    base.championship.points = {4, 2};
    base.championship.paints = {1};

    game::GameState live = base;
    live.license_tests[10] = {game::Medal::Gold, 42.5};
    game::RankEntry row;
    row.value = 42.5;
    row.car = car.car;
    row.day = 8;
    row.name = "Driver";
    row.stamp = 99;
    live.rankings["lic:L0A0003"].push_back(row);
    const std::string base_text = game::save_to_text(base);
    const std::string live_text = game::save_to_text(live);
    const std::vector<std::string> delta = race::suspend::capture_career_delta(base_text, live_text, 0,
                                                                               {"lic:L0A0003"}, {10});
    CHECK(race::suspend::apply_career_delta(base_text, delta) == live_text);

    // The finish of a career licence test writes the medal to the disk save at once, while the live
    // session still waits for the result pipeline. The delta must explicitly remove that disk-only
    // row in the reconstructed temporary state; finishing the resumed race records it again.
    game::GameState disk_after_finish = base;
    disk_after_finish.license_tests[10] = {game::Medal::Silver, 43.25};
    game::GameState live_before_result = base;
    const std::vector<std::string> finish_delta = race::suspend::capture_career_delta(
        game::save_to_text(disk_after_finish), game::save_to_text(live_before_result), 0, {"lic:L0A0003"}, {10});
    CHECK(race::suspend::apply_career_delta(game::save_to_text(disk_after_finish), finish_delta) ==
          game::save_to_text(live_before_result));
}

TEST(suspend_container_caps_and_duplicates) {
    xs::WriteChunk small{xs::tag("GTID"),1,true,false,Bytes((1u << 20) + 1,0)};
    CHECK(throws_format([&] { xs::write_container(std::span<const xs::WriteChunk>(&small,1)); }));
    std::array<xs::WriteChunk,2> dup = {{
        {xs::tag("GTID"),1,true,false,xs::encode_identity(identity_fixture())},
        {xs::tag("GTID"),1,true,false,xs::encode_identity(identity_fixture())},
    }};
    const Bytes file = xs::write_container(dup);
    CHECK(throws_format([&] { xs::parse_container(file); }));
    // A game's own cap on its large chunks (ContainerFormat::large_bytes), written and read.
    xs::ContainerFormat tight = xs::kGt3Container;
    tight.large_bytes = 4096;
    xs::WriteChunk record{xs::tag("GRCP"),1,true,true,Bytes(4096,0x5A)};
    CHECK(xs::parse_container(xs::write_container(std::span<const xs::WriteChunk>(&record,1), 6, xs::Compression::Zstd, tight), tight)
              .require(xs::tag("GRCP")).payload == record.decoded);
    record.decoded.push_back(0);
    CHECK(throws_format([&] { xs::write_container(std::span<const xs::WriteChunk>(&record,1), 6, xs::Compression::Zstd, tight); }));
    const Bytes over = xs::write_container(std::span<const xs::WriteChunk>(&record,1), 6, xs::Compression::Zstd);
    CHECK(xs::parse_container(over).chunks.size() == 1);
    CHECK(throws_format([&] { xs::parse_container(over, tight); }));
}

TEST(suspend_car_field_schema) {
    const auto& schema = sim::exact::car_field_schema();
    CHECK(!schema.empty());
    CHECK(schema.size() < 4096);
    for (size_t k = 1; k < schema.size(); ++k) CHECK(schema[k].ordinal == k);
    sim::exact::Car c;
    bool wrote = false;
    for (const auto& x : schema) {
        const u64 bits = x.width == 1 ? 0xA5 : x.width == 2 ? 0xBEEF : 0x89ABCDEF;
        CHECK(sim::exact::car_field_write(c,x.ordinal,bits));
        u64 got = 0;
        CHECK(sim::exact::car_field_read(c,x.ordinal,&got));
        const u64 mask = x.width == 4 ? 0xFFFFFFFFull : (1ull << (8 * x.width)) - 1;
        CHECK((got & mask) == (bits & mask));
        wrote = true;
    }
    CHECK(wrote);
    CHECK(!sim::exact::car_field_read(c,u16(schema.size()),nullptr));
    CHECK(sim::exact::car_field_schema_digest() == 0xb87ba42186386706ull);
    std::printf("  car field schema: %zu fields, digest %016llx\n", schema.size(),
                (unsigned long long)sim::exact::car_field_schema_digest());
}

namespace {

// A car whose every field holds bits of its own.
sim::exact::Car numbered_car(u32 seed) {
    sim::exact::Car c;
    u32 n = 0;
    sim::exact::fields(c, [&](const char*, int, u32, auto& m) {
        using T = std::remove_cvref_t<decltype(m)>;
        const u32 v = (seed + ++n) * 0x9E3779B1u;
        if constexpr (std::is_same_v<T, ee::F>) m.bits = v;
        else m = T(v >> (32 - 8 * sizeof(T)));
    });
    return c;
}

} // namespace

// An ordinal is the field's place in the table's walk: it reads and writes that member alone, zero-extended.
TEST(suspend_car_field_ordinals_follow_the_table) {
    const sim::exact::Car from = numbered_car(1);
    sim::exact::Car to;
    u16 n = 0;
    sim::exact::fields(from, [&](const char* name, int, u32, const auto& m) {
        using T = std::remove_cvref_t<decltype(m)>;
        u64 want = 0, got = ~0ull;
        if constexpr (std::is_same_v<T, ee::F>) want = m.bits;
        else want = u64(std::make_unsigned_t<T>(m));
        CHECK(sim::exact::car_field_read(from, n, &got));
        CHECK(got == want);
        if (got != want) std::printf("  ordinal %u, %s\n", unsigned(n), name);
        CHECK(sim::exact::car_field_write(to, n, got | 0xFFFFFFFF00000000ull)); // (bits past the field's width change nothing)
        ++n;
    });
    CHECK(n == sim::exact::car_field_schema().size());
    CHECK(sim::exact::first_difference(from, to).empty());
    sim::exact::Car same = to;
    CHECK(!sim::exact::car_field_write(same, n, 0));
    CHECK(!sim::exact::car_field_write(same, 0xFFFF, 0));
    CHECK(sim::exact::first_difference(same, to).empty());
}

// The bytes a race's cars are stored as, pinned: saves already on a player's disk are read by the same layout.
TEST(suspend_snapshot_car_bytes) {
    sim::exact::ExactRaceSnapshot s;
    s.cars = {numbered_car(1), numbered_car(5000)};
    s.bodies.resize(2);
    s.posed.assign(2, 0);
    s.sparks = sim::exact::capture_sparks_state(sim::exact::Sparks());
    const Bytes bytes = sim::exact::encode_exact_snapshot(s, 7, 9);
    u64 h = 14695981039346656037ull;
    for (u8 b : bytes) h = (h ^ b) * 1099511628211ull;
    std::printf("  snapshot of two cars: %zu bytes, digest %016llx\n", bytes.size(), (unsigned long long)h);
    CHECK(h == 0x8a769c0b5b6d398cull);
    const sim::exact::ExactSnapshotPackage back = sim::exact::parse_exact_snapshot(bytes);
    CHECK(back.state.cars.size() == 2);
    for (size_t k = 0; k < back.state.cars.size(); ++k)
        CHECK(sim::exact::first_difference(back.state.cars[k], s.cars[k]).empty());
    CHECK(sim::exact::encode_exact_snapshot(back.state, 7, 9) == bytes);

    // A car whose field list is damaged is refused: the count, then the second field's ordinal, type, width, reserved word.
    const u32 count = u32(sim::exact::car_field_schema().size());
    const std::array<u8, 8> head = {u8(count), u8(count >> 8), 0, 0, 0, 0, u8(sim::exact::CarScalarType::F), 4};
    const auto list = std::search(bytes.begin(), bytes.end(), head.begin(), head.end());
    CHECK(list != bytes.end());
    if (list == bytes.end()) return;
    const size_t second = size_t(list - bytes.begin()) + 4 + 12;
    for (size_t at : {second - 16, second, second + 1, second + 2, second + 3, second + 4}) {
        Bytes bad = bytes;
        bad[at] ^= 0x10;
        CHECK(throws_format([&] { sim::exact::parse_exact_snapshot(bad); }));
    }
    Bytes repeated = bytes; // (the first field twice)
    std::copy_n(bytes.begin() + std::ptrdiff_t(second) - 12, 12, repeated.begin() + std::ptrdiff_t(second));
    CHECK(throws_format([&] { sim::exact::parse_exact_snapshot(repeated); }));
}
