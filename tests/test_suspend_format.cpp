// Strict transport and metadata schema tests for the PR1 suspend checkpoint container.

#include "test_framework.h"

#include "sim/exact/car_fields.h"
#include "sim/exact/car_record.h"
#include "sim/exact/suspend_chunks.h"
#include "sim/exact/suspend_container.h"

#include <cstring>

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
    ctx.feature_flags = 0x80;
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
        {xs::tag("GTHU"),1,false,true,Bytes(32,7)},
    }};
    CHECK(xs::parse_container(xs::write_container(with_optional)).chunks.size() == 2);
    std::array<xs::WriteChunk,3> duplicate_optional = {{
        {xs::tag("GTID"),1,true,false,xs::encode_identity(identity_fixture())},
        {xs::tag("GTHU"),1,false,true,Bytes(32,7)},
        {xs::tag("GTHU"),1,false,true,Bytes(16,9)},
    }};
    CHECK(xs::parse_container(xs::write_container(duplicate_optional)).chunks.size() == 3);
}

TEST(suspend_container_compression_levels) {
    // The wire format records only zlib-wrapped deflate, never the effort level: a checkpoint written
    // at any level parses identically, and writers may pick per checkpoint (C5 background capture).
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
    compression[xs::kHeaderFixedBytes + xs::kDirectoryEntryBytes * 0 + 6] = 2;
    repair_container_crcs(compression);
    CHECK(throws_format([&] { xs::parse_container(compression); }));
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
