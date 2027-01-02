#include "base/diagnostics.h"

#include "base/app_identity.h"
#include "base/build_info.h"
#include "base/config.h"
#include "base/file.h"
#include "base/log_file.h"
#include "platform/document_tree.h"
#include "vfs/mod_archive.h"
#include "vfs/vfs.h"

#include <SDL3/SDL.h>
#include <cerrno>
#include <cstdio>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif
#include <chrono>
#include <filesystem>
#include <sstream>

namespace gt3r {
namespace {
namespace fs = std::filesystem;

bool plain_file(const std::string& path) {
#if defined(SDL_PLATFORM_ANDROID)
    if (platform::is_document_tree_path(path)) return true; // provider, no native filesystem links
#endif
    std::error_code ec;
    const fs::path p(std::u8string(path.begin(), path.end()));
    if (!fs::is_regular_file(fs::symlink_status(p, ec)) || fs::hard_link_count(p, ec) != 1) return false;
    for (auto dir = p.parent_path(); dir != dir.root_path(); dir = dir.parent_path()) {
#ifdef __APPLE__
        if (dir == "/var" || dir == "/tmp") break; // macOS system aliases under /private
#endif
        if (!fs::is_directory(fs::symlink_status(dir, ec))) return false;
    }
    return true;
}

std::optional<Bytes> read_limited(const std::string& path, size_t limit) {
    if (!plain_file(path)) return {};
    try {
        auto f = File::open(path);
        if (f && f->size() && f->size() <= limit) return f->read_at(0, size_t(f->size()));
    } catch (const FormatError&) {}
    return {};
}

// Reconstruct only known events. Even a warning or a crash line can contain
// arbitrary paths, player names, server addresses or pasted credentials.
std::string timeline(const Bytes& bytes) {
    std::string_view rest(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::string out = "Elapsed seconds / severity / subsystem (message text omitted)\n";
    while (!rest.empty() && out.size() < 128 * 1024) {
        const auto end = rest.find('\n');
        auto line = rest.substr(0, end);
        rest.remove_prefix(end == rest.npos ? rest.size() : end + 1);
        if (line.starts_with("Crashed:") || line.starts_with("Closed by ")) {
            out += "Abnormal termination\n";
            continue;
        }
        line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
        const auto space = line.find(' ');
        if (space < 5 || space > 12 || line[space - 4] != '.' ||
            line.substr(0, space).find_first_not_of("0123456789.") != line.npos) continue;
        const auto message = line.substr(space + 1);
        if (!message.starts_with("WARN  ") && !message.starts_with("ERROR ")) continue;
        out.append(line.substr(0, space + 6));
        std::string_view group = "Other";
        for (auto word : {"GPU", "Vulkan", "Metal", "Shader", "Texture", "Audio", "Replay", "Disc", "Save",
                          "Mod", "Network", "Controller", "SDL", "Renderer", "Online", "Course", "Camera"})
            if (message.find(word) != message.npos) { group = word; break; }
        out += " ";
        out += group;
        out += '\n';
    }
    return out;
}

std::string identifier(const std::string& value) {
    if (value.size() > 80 || value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ._+-") != value.npos)
        return "(omitted)";
    return value;
}
} // namespace

Diagnostics::Diagnostics(std::string data, const IniDocument& config, const Vfs* vfs,
                         const std::string& serial, const std::string& version, const std::string& app_revision) : data_(std::move(data)) {
    auto add = [&](const char* name, const std::string& text) {
        reports_.emplace_back(name, Bytes(text.begin(), text.end()));
    };
    const auto& build = build_info();
    std::ostringstream report;
    report << app_identity().name << " " << app_identity().version << "\n";
    if (!app_revision.empty()) report << app_revision << "\nBase ";
    report << build.source.revision_text()
           << "\n" << build.configuration << " " << build.platform << " " << build.compiler << "\n";
    if (build.has_engine) report << "Engine " << build.engine.revision_text() << "\n";
    report << "Disc " << (serial.empty() ? "none" : identifier(serial) + " v" + identifier(version)) << "\nActive mods\n";
    if (vfs) for (const auto& mod : vfs->mods())
        if (mod.active()) report << identifier(mod.id) << " " << identifier(mod.version) << " priority " << mod.priority << "\n";
    add("system.txt", report.str());

    IniDocument settings;
    for (const char* key : {"vsync", "anisotropy", "render_scale", "heat_haze", "replay_vignette", "replay_trail",
                            "lighting_shading", "ray_tracing", "tire_spray", "depth_of_field"}) {
        auto value = config.get("video", key);
        if (!value) continue;
        if (*value == "on" || *value == "off" || *value == "auto" || *value == "standard" || *value == "high" ||
            (value->size() <= 6 && value->find_first_not_of("0123456789.") == value->npos))
            settings.set("video", key, *value);
    }
    add("settings.ini", "; Explicit video overrides only\n" + settings.serialize());
    for (bool previous : {false, true})
        if (auto log = read_limited(data_ + log_file::file_name(previous), 5 << 20))
            add(previous ? "previous.log" : "current.log", timeline(*log));
}

void Diagnostics::scan(std::string folder, Kind kind) {
    if (folder.empty()) return;
    if (folder.back() != '/' && folder.back() != '\\') folder += '/';
    std::string ext, magic, type = "Replay";
    switch (kind) {
    case Kind::GT3Save: ext = ".sav"; magic = "GT3R-GTMODE "; type = "Save"; break;
    case Kind::GT3Replay: ext = ".gt3replay"; magic = "GT3RRPL1"; break;
    case Kind::GT4Replay: ext = ".gt4rrep"; magic = "GT4RRPL"; break;
    case Kind::Rider: ext = ".ttr"; magic = "[tt]\nversion = 1"; type = "Rider"; break;
    case Kind::Ride: ext = ".ttrp"; magic = "GT4RRPL"; break;
    }
    for (const auto& e : host_dir_entries(folder)) {
        if (e.dir || !e.name.ends_with(ext) || e.name.find_first_of("/\\:") != e.name.npos ||
            (kind == Kind::Rider && !e.name.starts_with("rider-"))) continue;
        choices.push_back(type + " - " + e.name);
        attachments_.push_back({{folder + e.name, type + ext, magic}});
    }
}

void Diagnostics::add_card(const std::string& file, const std::string& label) {
    const auto at = file.find_last_of("/\\");
    const auto product = file.substr(at + 1);
    if (at == file.npos || !product.starts_with("B") || !product.ends_with("GAMEDATA") ||
        product.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != product.npos || !host_path_exists(file)) return;
    const auto name = product + "/" + product;
    std::vector<Part> parts{{file, name, {}}};
    const auto garage = file.substr(0, at + 1) + "garage";
    if (host_path_exists(garage)) parts.push_back({garage, product + "/garage", {}});
    if (host_path_exists(file + ".campaign")) parts.push_back({file + ".campaign", name + ".campaign", {}});
    choices.push_back("Save - " + label);
    attachments_.push_back(std::move(parts));
}

std::string Diagnostics::contents() const {
    std::string list;
    for (const auto& file : reports_) list += (list.empty() ? "" : ", ") + file.first;
    if (selected < attachments_.size())
        for (const auto& part : attachments_[selected]) list += ", " + part.name;
    return list;
}

std::string Diagnostics::write() const {
    if (data_.empty() || selected >= attachments_.size()) return {};
    auto files = reports_;
    size_t remaining = 64 << 20;
    for (const auto& part : attachments_[selected]) {
        auto bytes = read_limited(part.path, remaining);
        if (!bytes || bytes->size() < 128 ||
            !std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()).starts_with(part.magic)) return {};
        remaining -= bytes->size();
        files.emplace_back(part.name, std::move(*bytes));
    }
    const auto zip = write_zip(files);
    if (zip.empty()) return {};
    const std::string folder = data_ + "diagnostics";
    if (!host_make_dir(folder)) return {};
    const auto stamp = std::chrono::system_clock::now().time_since_epoch();
    const auto base = folder + "/" + app_identity().file_stem + "-" +
                      std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(stamp).count());
    // Two successive exports can share a timestamp. Never overwrite another
    // archive or follow a link placed at the destination.
    for (int i = 0; i < 100; ++i) {
        const auto path = base + (i ? "-" + std::to_string(i) : "") + ".zip";
#ifdef _WIN32
        auto out = _wfopen(fs::path(std::u8string(path.begin(), path.end())).c_str(), L"wbx");
        if (!out && errno == EEXIST) continue;
#else
        int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0 && errno == EEXIST) continue;
        if (fd < 0) return {};
        auto out = fdopen(fd, "wb");
        if (!out) {
            ::close(fd);
            host_remove(path);
        }
#endif
        if (!out) return {};
        const bool complete = std::fwrite(zip.data(), 1, zip.size(), out) == zip.size();
        if (std::fclose(out) == 0 && complete) return path;
        host_remove(path);
        return {};
    }
    return {};
}
} // namespace gt3r
