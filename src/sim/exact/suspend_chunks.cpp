#include "sim/exact/suspend_chunks.h"

#include "sim/exact/car_record.h"
#include "sim/exact/race_inputs.h"
#include "sim/program.h"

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

} // namespace gt3r::sim::exact::suspend
