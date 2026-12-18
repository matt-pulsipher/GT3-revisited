#include "app/suspend_ux.h"

#include "game/data/car_database.h"
#include "gt3r_git.h"
#include "gt3r_version.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <ctime>

namespace gt3r::suspend_ux {

std::array<u8, 32> sha256_array(const std::string& hex) {
    std::array<u8, 32> out{};
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    for (size_t i = 0; i < out.size() && i * 2 + 1 < hex.size(); ++i) out[i] = u8(nib(hex[i * 2]) * 16 + nib(hex[i * 2 + 1]));
    return out;
}

sim::exact::suspend::Identity identity(App& app, const sim::exact::ProgramData& program, u64 data_fingerprint) {
    sim::exact::suspend::Identity id;
    id.app_version = GT3R_VERSION;
    id.git_commit = GT3R_GIT_COMMIT;
    id.git_dirty = GT3R_GIT_DIRTY ? 1 : 0;
    id.platform = SDL_GetPlatform();
    id.created_unix_seconds = u64(std::time(nullptr));
    id.tick_hz = u32(sim::exact::steps_per_second(program.behaviour()));
    const DiscInfo* disc = app.disc() ? &app.disc()->info() : nullptr;
    if (disc) {
        id.disc_key = disc_key(*disc);
        for (size_t i = 0; i < id.disc_digest.size(); ++i) {
            const size_t at = i * 2;
            if (at + 1 < disc->digest.size()) id.disc_digest[i] = u8(std::stoul(disc->digest.substr(at, 2), nullptr, 16));
        }
        id.disc_serial = disc->serial;
        id.disc_version = disc->version;
        id.video_mode = disc->video.find("PAL") != std::string::npos ? 2 : disc->video.find("NTSC") != std::string::npos ? 1 : 0;
        id.region_key = region_key(disc->region);
        id.disc_modified = disc->modified;
    } else if (app.vfs()) {
        id.disc_key = app.vfs()->disc_key();
        id.region_key = region_key(app.vfs()->region().region);
    }
    id.program_fingerprint = program.fingerprint();
    id.data_fingerprint = data_fingerprint;
    id.program_ordinal = u8(program.behaviour().rules);
    if (app.vfs()) {
        const vfs::StructuralModManifest manifest = vfs::structural_mod_manifest(app.vfs()->mods());
        id.mod_manifest_kind = vfs::StructuralModManifest::kKind;
        id.mod_manifest_sha256 = sha256_array(manifest.sha256);
        for (const vfs::StructuralModManifestEntry& m : manifest.active)
            id.mods.push_back({m.id, m.version, m.priority});
    }
    return id;
}

std::string time_text_u64(u64 ms) {
    const u64 minutes = ms / 60000, seconds = (ms / 1000) % 60, milli = ms % 1000;
    char b[48];
    std::snprintf(b, sizeof b, "%llu:%02llu.%03llu", (unsigned long long)minutes, (unsigned long long)seconds,
                  (unsigned long long)milli);
    return b;
}

std::string clock_text_u64(u64 unix_seconds) {
    std::time_t t = std::time_t(unix_seconds);
    std::tm tm{};
#ifdef SDL_PLATFORM_WINDOWS
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[40];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min);
    return b;
}

bool valid_launch_context(const data::CarDatabase& db, const race::suspend::RestoredCheckpoint& checkpoint, std::string* error) {
    const std::string& label = checkpoint.context.event_label;
    if (label.empty()) {
        if (checkpoint.record.kind == sim::exact::Conductor::MachineTest) {
            if (error) *error = "checkpoint machine-test event context is missing";
            return false;
        }
        return true;
    }
    const data::Event* ev = db.event(label);
    if (!ev) {
        if (error) *error = "checkpoint event is not in the current game data";
        return false;
    }
    if (checkpoint.context.event_record_fingerprint != 0 && record_hash(ev->bytes) != checkpoint.context.event_record_fingerprint) {
        if (error) *error = "checkpoint event record differs from the current game data";
        return false;
    }
    const bool course_bound = checkpoint.record.kind == sim::exact::Conductor::TimeTrial ||
                              checkpoint.record.kind == sim::exact::Conductor::MachineTest;
    if (course_bound && !checkpoint.record.course.empty() && ev->course != checkpoint.record.course) {
        if (error) *error = "checkpoint event course differs from the canonical race course";
        return false;
    }
    if (checkpoint.record.kind == sim::exact::Conductor::MachineTest && (ev->laps < 1 || ev->laps > 3)) {
        if (error) *error = "checkpoint machine-test type cannot be reconstructed";
        return false;
    }
    return true;
}

std::string card_help(const race::suspend::xs::Context& context, const race::suspend::xs::ResumeMetadata& meta,
                      bool backup) {
    const std::string course = !meta.course_display_label.empty() ? meta.course_display_label : context.course_label;
    const std::string car = !meta.player_car_display_label.empty() ? meta.player_car_display_label : context.player_car_label;
    std::string out = course;
    if (!car.empty()) out += " — " + car;
    out += " — " + time_text_u64(meta.race_elapsed_ms) + " (" + std::to_string(context.checkpoint_tick) + " ticks)";
    if (meta.origin == 1) out += " — manual";
    else if (meta.origin == 2) out += " — background";
    if (backup) out += " — backup";
    return out;
}

} // namespace gt3r::suspend_ux
